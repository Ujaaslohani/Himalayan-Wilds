#include "sunfx.h"
#include "../platform/platform.h"
#include "render.h"
#include "sky.h"
#include "../game/engine.h"
#include "../game/season.h"
#include <cmath>
#include <vector>
#include "../world/forest.h"
#include <algorithm>

namespace {

const char* FS_VS = "out vec2 v_uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";

const char* OCC_FS = R"(in vec2 v_uv;
uniform sampler2D u_depth;
uniform vec2 u_sun;
uniform vec2 u_rad;
out vec4 o;
void main(){
  float vis = 0.0;
  for (int i = 0; i < 48; i++) {
    float r = sqrt((float(i) + 0.5) / 48.0);
    float a = float(i) * 2.39996;
    vec2 uv = u_sun + vec2(cos(a), sin(a)) * r * u_rad;
    if (uv.x < 0.0 || uv.y < 0.0 || uv.x > 1.0 || uv.y > 1.0) { vis += 0.5; continue; }
    vis += step(0.99999, texture(u_depth, uv).r);
  }
  o = vec4(vis / 48.0);
}
)";

const char* SHAFT_FS = R"(in vec2 v_uv;
uniform sampler2D u_depth;
uniform vec2 u_sun;
uniform float u_aspect;
uniform int u_n;        // samples: 20 normal, 48 volumetric
uniform float u_shaftFall;
out vec4 o;
void main(){
  vec2 d = (u_sun - v_uv) / float(u_n);
  vec2 uv = v_uv + d * fract(sin(dot(v_uv, vec2(12.9898, 78.233))) * 43758.5);   // jittered start: no banding
  float acc = 0.0;
  float w = 1.0;
  float dcy = 0.94;
  if (u_n > 20) dcy = 0.972;
  float wsum = 0.0;
  for (int i = 0; i < 64; i++) {
    if (i >= u_n) break;
    acc += step(0.99999, texture(u_depth, uv).r) * w;
    wsum += w;
    w *= dcy;
    uv += d;
  }
  vec2 dd = (v_uv - u_sun) * vec2(u_aspect, 1.0);
  float fall = exp(-length(dd) * u_shaftFall);
  o = vec4(acc / wsum * 1.6 * fall);
}
)";

const char* COMP_FS = R"(in vec2 v_uv;
uniform sampler2D u_occ;
uniform sampler2D u_shaft;
uniform vec2 u_sun;
uniform float u_aspect;
uniform float u_k;
uniform float u_look;
uniform float u_time;
uniform vec3 u_col;
uniform float u_shaftK;
out vec4 o;
void main(){
  float vis = texture(u_occ, vec2(0.5)).r;
  vec2 dd = (v_uv - u_sun) * vec2(u_aspect, 1.0);
  float r = length(dd);
  float ang = atan(dd.y, dd.x);
  float core = exp(-r * 110.0) * 1.2 + exp(-r * 26.0) * 0.15 + exp(-r * 6.0) * 0.025;   // v0.9.91: tighter, less white haze round the sun
  float rays = pow(abs(cos(ang * 7.0 + u_time * 0.05)), 60.0) + 0.6 * pow(abs(cos(ang * 11.0 - u_time * 0.03 + 1.3)), 90.0);
  rays *= exp(-r * 8.0) * 0.22;
  float glare = (core + rays) * vis;
  float wash = vis * u_look * (exp(-r * 4.5) * 0.1 + 0.006);   // v0.9.91: was 0.24 + 0.03: looking toward the sun whitened half the screen
  float shaft = texture(u_shaft, v_uv).r * u_shaftK;
  shaft *= 1.0 - 0.65 * smoothstep(0.45, 1.0, v_uv.y);   // beams fade as they climb into the sky (v0.9.77)
  vec3 scol = mix(u_col, vec3(dot(u_col, vec3(0.299, 0.587, 0.114))), 0.55);   // shafts much less saturated than the sun glare
  vec3 c = (u_col * (glare + wash) + scol * shaft) * u_k;
  o = vec4(c, 1.0);
}
)";

struct RT {
  GLuint fbo = 0, tex = 0;
  int w = 0, h = 0;
  void ensure(int W, int H) {
    if (W == w && H == h && fbo) return;
    release();
    w = W; h = H;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
  }
  void release() {
    if (fbo) glDeleteFramebuffers(1, &fbo);
    if (tex) glDeleteTextures(1, &tex);
    fbo = tex = 0;
    w = h = 0;
  }
};

RT g_occ, g_shaft;
float g_sx = 0, g_sy = 0, g_k = 0, g_look = 0, g_aspect = 1, g_shaftK = 0.22f;
bool g_on = false;

bool volOn() { static const bool env = std::getenv("HW_VOL") != nullptr; return g_settings.volumetric || env; }
float sstep(float x, float a, float b) {
  float t = std::min(1.0f, std::max(0.0f, (x - a) / (b - a)));
  return t * t * (3 - 2 * t);
}

void computeState() {
  g_on = false;
  Vec3 sun = sky::sunDir();
  float up = sstep(sun.y, -0.03f, 0.08f);
  float day = sstep(E.daylight, 0.12f, 0.5f);
  if (up <= 0 || day <= 0) return;
  const Camera& cam = render::cam;
  Vec3 p = cam.pos + sun * 1000.0f;
  Vec4 c = cam.viewProj.transform4(p, 1.0f);
  if (c.w <= 0.01f) return;
  float nx = c.x / c.w, ny = c.y / c.w;
  if (std::fabs(nx) > 1.6f || std::fabs(ny) > 1.6f) return;
  g_sx = nx * 0.5f + 0.5f;
  g_sy = ny * 0.5f + 0.5f;
  float cover = 1 - 0.55f * std::min(1.0f, season.fall + 0.3f * season.autumn);
  float dk = 1.0f - sstep(sun.y, 0.02f, 0.42f);
  g_k = up * day * cover * (1.0f - 0.35f * dk * dk);
  float align = std::max(0.0f, cam.forward().dot(sun));
  g_look = std::min(1.0f, std::pow(align, 6.0f) * 1.15f);
  g_on = g_k > 0.01f;
  // canopy shafts: under trees with a low sun the light breaks through gaps in visible beams
  static std::vector<float> near;
  static int tick = 0;
  static float canopy = 0;
  if ((tick++ % 30) == 0) { near.clear(); forest::nearTrees(cam.pos.x, cam.pos.z, 16, near, 24); canopy = std::min(1.0f, (near.size() / 4) / 10.0f); }
  float low = 1.0f - sstep(sun.y, 0.15f, 0.6f);
  g_shaftK = 0.12f + 0.42f * canopy * (0.4f + 0.6f * low);   // v1.2: clearer beams between the trunks   // v0.9.94: about half: the forest beams washed the view toward the sun white
  if (volOn()) g_shaftK = 0.6f * (0.45f + 0.5f * canopy) * (0.55f + 0.75f * low);   // v0.9.77: 40% weaker   // beams in the open too, strongest at dawn / dusk
}

}  // namespace

namespace sunfx {
static float fxStep(float x, float a, float b) { float t = std::min(1.0f, std::max(0.0f, (x - a) / (b - a))); return t * t * (3 - 2 * t); }

bool wanted() {
  computeState();
  return g_on;
}

void occlusion(GLuint depthTex, int w, int h) {
  if (!g_on || !depthTex) return;
  g_aspect = (float)w / std::max(1, h);
  GLint prevFbo = 0, vp[4];
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glGetIntegerv(GL_VIEWPORT, vp);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_FALSE);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, depthTex);

  g_occ.ensure(1, 1);
  glBindFramebuffer(GL_FRAMEBUFFER, g_occ.fbo);
  glViewport(0, 0, 1, 1);
  Shader& oc = render::program("sunocc", FS_VS, OCC_FS);
  oc.set1i("u_depth", 0);
  oc.set2f("u_sun", g_sx, g_sy);
  float rad = 0.006f;
  oc.set2f("u_rad", rad, rad * g_aspect);
  glEnable(GL_BLEND);
  glBlendColor(0, 0, 0, 0.35f);
  glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
  render::drawFullscreen();
  glDisable(GL_BLEND);

  const int sd = volOn() ? 4 : 8;
  g_shaft.ensure(std::max(1, w / sd), std::max(1, h / sd));  // shafts are soft: 1/8 res is plenty (volumetric: 1/4)
  glBindFramebuffer(GL_FRAMEBUFFER, g_shaft.fbo);
  glViewport(0, 0, g_shaft.w, g_shaft.h);
  Shader& sh = render::program("sunshaft", FS_VS, SHAFT_FS);
  sh.set1i("u_depth", 0);
  sh.set2f("u_sun", g_sx, g_sy);
  sh.set1f("u_aspect", g_aspect);
  sh.set1i("u_n", volOn() ? 48 : 20);
  sh.set1f("u_shaftFall", volOn() ? 1.3f : 2.4f);
  render::drawFullscreen();

  glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
}

void composite(int W, int H) {
  if (!g_on || !g_occ.fbo) return;
  if (sky::rainAmount() > 0.25f) return;  // sun hidden behind rain clouds: no glare or shafts
  Shader& s = render::program("suncomp", FS_VS, COMP_FS);
  glDisable(GL_DEPTH_TEST);
  glEnable(GL_BLEND);
  glBlendFunc(GL_ONE, GL_ONE);
  glActiveTexture(GL_TEXTURE1);
  glBindTexture(GL_TEXTURE_2D, g_shaft.tex);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_occ.tex);
  s.set1i("u_occ", 0);
  s.set1i("u_shaft", 1);
  s.set2f("u_sun", g_sx, g_sy);
  s.set1f("u_aspect", (float)W / std::max(1, H));
  s.set1f("u_k", g_k * (1.0f - std::min(1.0f, sky::rainAmount() / 0.25f)));
  s.set1f("u_shaftK", g_shaftK * (1.0f - std::min(1.0f, sky::rainAmount() / 0.25f)));
  s.set1f("u_look", g_look);
  s.set1f("u_time", E.clock);
  float dusk = 1.0f - fxStep(sky::sunDir().y, 0.02f, 0.42f);
  Color col = Color::hex("fff3dc").lerp(Color::hex("ffc890"), fxStep(dusk, 0.0f, 0.55f)).lerp(Color::hex("ff8a3a"), fxStep(dusk, 0.45f, 1.0f));
  s.set3f("u_col", col.r, col.g, col.b);
  render::drawFullscreen();
  glDisable(GL_BLEND);
  glEnable(GL_DEPTH_TEST);
}

void shutdown() {
  g_occ.release();
  g_shaft.release();
}

}  // namespace sunfx
