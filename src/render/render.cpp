// render.cpp (folder: src/render)
#include <cstdlib>
#include "../assets/assets.h"
#include <cstdint>
#include <vector>
#include <cmath>
#include "render.h"
#include "envmap.h"
#include "glsl.h"
#include "../platform/platform.h"
#include <unordered_map>
#include <memory>
#include <cstring>
#include <cstdio>

Camera render::cam;
FrameUBO render::frame;
bool render::shadowPass = false;
int render::frameNo = 0;

namespace {
GLuint g_ubo = 0;
GLuint g_shadowFbo = 0, g_shadowTex = 0, g_staticFbo = 0, g_staticTex = 0, g_prevFbo = 0, g_prevTex = 0, g_static2Fbo = 0, g_static2Tex = 0;
int g_shadowSize = 0;
GLuint g_emptyVao = 0, g_quadVao = 0, g_quadVbo = 0;
std::unordered_map<uint32_t, std::unique_ptr<Shader>> g_objects;
std::unordered_map<std::string, std::unique_ptr<Shader>> g_programs;
int g_vp[4];
}

void Camera::update() {
  viewProj = proj * view;
  const float* m = viewProj.m;
  auto row = [&](int r) { return Vec4(m[r], m[4 + r], m[8 + r], m[12 + r]); };
  Vec4 r0 = row(0), r1 = row(1), r2 = row(2), r3 = row(3);
  planes[0] = Vec4(r3.x + r0.x, r3.y + r0.y, r3.z + r0.z, r3.w + r0.w);
  planes[1] = Vec4(r3.x - r0.x, r3.y - r0.y, r3.z - r0.z, r3.w - r0.w);
  planes[2] = Vec4(r3.x + r1.x, r3.y + r1.y, r3.z + r1.z, r3.w + r1.w);
  planes[3] = Vec4(r3.x - r1.x, r3.y - r1.y, r3.z - r1.z, r3.w - r1.w);
  planes[4] = Vec4(r3.x + r2.x, r3.y + r2.y, r3.z + r2.z, r3.w + r2.w);
  planes[5] = Vec4(r3.x - r2.x, r3.y - r2.y, r3.z - r2.z, r3.w - r2.w);
  for (auto& p : planes) {
    float l = std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z);
    p.x /= l; p.y /= l; p.z /= l; p.w /= l;
  }
}

bool Camera::sphere(const Vec3& c, float r) const {
  for (int i = 0; i < 5; i++) {
    const Vec4& p = planes[i];
    if (p.x * c.x + p.y * c.y + p.z * c.z + p.w < -r) return false;
  }
  return true;
}

bool Camera::box(const Vec3& mn, const Vec3& mx) const {
  for (int i = 0; i < 5; i++) {
    const Vec4& p = planes[i];
    Vec3 v(p.x >= 0 ? mx.x : mn.x, p.y >= 0 ? mx.y : mn.y, p.z >= 0 ? mx.z : mn.z);
    if (p.x * v.x + p.y * v.y + p.z * v.z + p.w < 0) return false;
  }
  return true;
}

namespace render {

std::string commonHeader() { return std::string(glsl::FRAME) + glsl::NOISE + glsl::SHADE; }

GLuint g_noiseTex = 0;
void init() {
  {
    std::vector<uint8_t> n(256 * 256);
    for (int y = 0; y < 256; y++)
      for (int x = 0; x < 256; x++) {
        float px = std::fmod(x * 123.34f, 1.0f), py = std::fmod(y * 456.21f, 1.0f);
        float d = px * (px + 45.32f) + py * (py + 45.32f);
        px += d; py += d;
        float v = px * py;
        v -= std::floor(v);
        n[y * 256 + x] = (uint8_t)(v * 255.0f + 0.5f);
      }
    glGenTextures(1, &g_noiseTex);
    glActiveTexture(GL_TEXTURE6);
    glBindTexture(GL_TEXTURE_2D, g_noiseTex);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, 256, 256, 0, GL_RED, GL_UNSIGNED_BYTE, n.data());
    glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glActiveTexture(GL_TEXTURE0);
  }
  glGenBuffers(1, &g_ubo);
  glBindBuffer(GL_UNIFORM_BUFFER, g_ubo);
  glBufferData(GL_UNIFORM_BUFFER, sizeof(FrameUBO), nullptr, GL_DYNAMIC_DRAW);
  glBindBufferBase(GL_UNIFORM_BUFFER, 0, g_ubo);
  glGenVertexArrays(1, &g_emptyVao);
  float quad[] = {-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1};
  glGenVertexArrays(1, &g_quadVao);
  glBindVertexArray(g_quadVao);
  glGenBuffers(1, &g_quadVbo);
  glBindBuffer(GL_ARRAY_BUFFER, g_quadVbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof quad, quad, GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
  glBindVertexArray(0);
  std::memset(&frame, 0, sizeof frame);
  frame.taa[2] = 2.0f;  // surface detail: high until the first frame sets it
  fbmTexture();  // bake the cloud noise up front (a few ms), not on the first sky frame
}

void shutdown() {
  for (auto& s : g_objects) glDeleteProgram(s.second->prog);
  for (auto& s : g_programs) glDeleteProgram(s.second->prog);
  g_objects.clear();
  g_programs.clear();
  if (g_shadowTex) glDeleteTextures(1, &g_shadowTex);
  if (g_shadowFbo) glDeleteFramebuffers(1, &g_shadowFbo);
  if (g_ubo) glDeleteBuffers(1, &g_ubo);
}

void uploadFrame() {
  glBindBuffer(GL_UNIFORM_BUFFER, g_ubo);
  glBufferSubData(GL_UNIFORM_BUFFER, 0, sizeof(FrameUBO), &frame);
}

GLuint quadVao() { return g_quadVao; }
GLuint quadVaoBuffer() { return g_quadVbo; }

bool sphereVisible(const Vec3& p, float r) {
  Vec4 c = cam.viewProj.transform4(p, 1.0f);
  if (c.w < -r) return false;
  float m = r * 2.0f + 0.5f;
  return std::fabs(c.x) <= c.w + m && std::fabs(c.y) <= c.w + m;
}

void drawFullscreen() {
  glBindVertexArray(g_emptyVao);
  glDrawArrays(GL_TRIANGLES, 0, 3);
  gfx::drawCalls++;
}

static const char* kindDefine(SeasonKind k) {
  switch (k) {
    case SeasonKind::Leaf: return "#define K_LEAF\n";
    case SeasonKind::Pine: return "#define K_PINE\n";
    case SeasonKind::Plant: return "#define K_PLANT\n";
    case SeasonKind::Grass: return "#define K_GRASS\n";
    case SeasonKind::Flower: return "#define K_FLOWER\n";
    case SeasonKind::Bark: return "#define K_BARK\n";
    case SeasonKind::Rock: return "#define K_ROCK\n";
    case SeasonKind::Build: return "#define K_BUILD\n";
    case SeasonKind::Mush: return "#define K_MUSH\n";
    default: return "";
  }
}

int dbgMode = std::getenv("HW_DBG") ? std::atoi(std::getenv("HW_DBG")) : 0;
bool velocityPass = false;
Shader& object(VFmt fmt, InstMode inst, SeasonKind kind, int flags) {
  bool sp = shadowPass;
  bool vel = velocityPass && (flags & OF_WIND) && !(flags & (OF_CAPTURE | OF_DEPTH)) && !sp;
  uint32_t key = (uint32_t)fmt | ((uint32_t)inst << 4) | ((uint32_t)kind << 8) | ((uint32_t)flags << 16) | (sp ? 1u << 26 : 0) | (vel ? 1u << 27 : 0);
  auto it = g_objects.find(key);
  Shader* s;
  if (it == g_objects.end()) {
    std::string def;
    def += fmt == VFmt::P3C4 ? "#define VF_FLAT\n" : fmt == VFmt::P3C4N4 ? "#define VF_SMOOTH\n" : "#define VF_GLB\n";
    if (inst == IM_LITE) def += "#define INST_LITE\n";
    if (inst == IM_FULL) def += "#define INST_FULL\n";
    def += kindDefine(kind);
    if (flags & OF_CUTOUT) def += "#define CUTOUT\n";
    if (flags & OF_DOUBLE) def += "#define DOUBLE_SIDED\n";
    if (flags & OF_WIND) def += "#define WIND\n";
    if (flags & OF_TINTWHITE) def += "#define TINT_WHITE\n";
    if (flags & OF_SOFT) def += "#define SOFT\n";
    if (flags & OF_CAPTURE) def += "#define CAPTURE\n";
    if (flags & OF_DEPTH) def += "#define DEPTH_ONLY\n";
    if (flags & OF_FUR) def += "#define FUR\n";
    if (flags & OF_DEFERRED) def += "#define DEFERRED\n";
    if (sp) def += "#define SHADOW_PASS\n";
    if (vel) def += "#define VELOCITY\n";
    auto sh = std::make_unique<Shader>();
    std::string head = commonHeader();
    if (!compileShader(*sh, head + glsl::OBJECT_VS, head + glsl::SEASON_FRAG + glsl::OBJECT_FS, def)) std::fprintf(stderr, "object shader failed: %s\n", def.c_str());
    sh->use();
    sh->set1i("u_shadowMap", 7);
    sh->set1i("u_noiseTex", 6);
    sh->set1i("u_tex", 0);
    sh->set1i("u_ptexA", 8);
    sh->set1i("u_ptexN", 9);
    sh->set1i("u_ptexW", 10);
    sh->set1i("u_shadowPrev", 11);
    sh->set1i("u_envMap", 13); sh->set1i("u_horA", 14); sh->set1i("u_horB", 15); sh->set1i("u_detailMap", 16); sh->set1i("u_rockB", 17); sh->set1i("u_rockC", 18); sh->set1i("u_litter", 19); sh->set1i("u_ground", 20); sh->set1i("u_waterLv", 21); sh->set1i("u_rockD", 41); sh->set1i("u_groundH", 40); sh->set1i("u_shadowRaw", 42); sh->set1f("u_pom", std::getenv("HW_NOPOM") ? 0.0f : 1.0f);
    s = sh.get();
    g_objects[key] = std::move(sh);
  } else s = it->second.get();
  s->use();
  static const Mat4 I;
  s->setMat4("u_model", I);
  s->set4f("u_tint", 1, 1, 1, 1);
  s->set4f("u_emissive", 0, 0, 0, 0);
  s->set1f("u_alpha", 1);
  s->set1f("u_recv", 1);
  s->set2f("u_fade", 0, 0);
  s->set2f("u_fadeIn", 0, 0);
  s->set1f("u_packed", 0);
  s->set1i("u_dbg", dbgMode);
  s->set1i("u_tier", 0);
  return *s;
}

Shader& objectFor(const AssetMaterial& m, InstMode inst, int extraFlags) {
  int flags = OF_WIND | OF_DOUBLE | extraFlags;
  if (m.cutout) flags |= OF_CUTOUT;
  Shader& s = object(VFmt::GLB, inst, m.kind, flags);
  bindMaterial(s, m);
  return s;
}

void bindMaterial(Shader& s, const AssetMaterial& m) {
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, m.tex ? m.tex->id : 0);
  s.set1i("u_hasTex", m.tex ? 1 : 0);
  s.set4f("u_tint", m.base.r, m.base.g, m.base.b, 1);
}

void setModel(Shader& s, const Mat4& m) { s.setMat4("u_model", m); }
void setTint(Shader& s, const Color& c, float a) { s.set4f("u_tint", c.r, c.g, c.b, a); }
void setEmissive(Shader& s, const Color& c, float glow) { s.set4f("u_emissive", c.r, c.g, c.b, glow); }

Shader& program(const std::string& name, const char* vs, const char* fs, const std::string& defines) {
  auto it = g_programs.find(name);
  if (it != g_programs.end()) {
    it->second->use();
    return *it->second;
  }
  auto sh = std::make_unique<Shader>();
  std::string head = commonHeader();
  if (!compileShader(*sh, head + vs, head + fs, defines)) std::fprintf(stderr, "program %s failed\n", name.c_str());
  sh->use();
  sh->set1i("u_shadowMap", 7);
  sh->set1i("u_noiseTex", 6);
  sh->set1i("u_ptexA", 8);
  sh->set1i("u_ptexN", 9);
  sh->set1i("u_ptexW", 10);
  sh->set1i("u_shadowPrev", 11);
  sh->set1i("u_envMap", 13); sh->set1i("u_horA", 14); sh->set1i("u_horB", 15); sh->set1i("u_detailMap", 16); sh->set1i("u_rockB", 17); sh->set1i("u_rockC", 18); sh->set1i("u_litter", 19); sh->set1i("u_ground", 20); sh->set1i("u_waterLv", 21); sh->set1i("u_rockD", 41); sh->set1i("u_groundH", 40); sh->set1i("u_shadowRaw", 42); sh->set1f("u_pom", std::getenv("HW_NOPOM") ? 0.0f : 1.0f);
  Shader& r = *sh;
  g_programs[name] = std::move(sh);
  return r;
}

GLuint shadowTexture() { return g_shadowTex; }

static void makeDepth(GLuint& tex, GLuint& fbo, int size, bool compare) {
  if (tex) glDeleteTextures(1, &tex);
  if (!fbo) glGenFramebuffers(1, &fbo);
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_DEPTH_COMPONENT24, size, size, 0, GL_DEPTH_COMPONENT, GL_UNSIGNED_INT, nullptr);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, compare ? GL_LINEAR : GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, compare ? GL_LINEAR : GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (compare) {
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_FUNC, GL_LEQUAL);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, tex, 0);
  glDrawBuffer(GL_NONE);
  glReadBuffer(GL_NONE);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void beginShadowPass(const Mat4& lightVP, int size, int target) {
  if (size != g_shadowSize) {
    makeDepth(g_shadowTex, g_shadowFbo, size, true);
    makeDepth(g_staticTex, g_staticFbo, size, false);
    makeDepth(g_prevTex, g_prevFbo, size, true);
    makeDepth(g_static2Tex, g_static2Fbo, size, false);
    g_shadowSize = size;
  }
  (void)lightVP;
  glGetIntegerv(GL_VIEWPORT, g_vp);
  if (target == 1 && g_prevFbo) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_shadowFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_prevFbo);
    glBlitFramebuffer(0, 0, size, size, 0, 0, size, size, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
  }
  if (target == 2) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_staticFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_shadowFbo);
    glBlitFramebuffer(0, 0, size, size, 0, 0, size, size, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, target == 1 || target == 3 ? g_staticFbo : g_shadowFbo);
  glViewport(0, 0, size, size);
  if (target != 2 && target != 3) glClear(GL_DEPTH_BUFFER_BIT);  // 3: scrolled static cache, only new strips drawn
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glDisable(GL_CULL_FACE);
  glEnable(GL_POLYGON_OFFSET_FILL);
  glPolygonOffset(1.5f, 2.0f);
  shadowPass = true;
}

// shift the cached static shadow depth by whole texels (and a constant depth offset): the uncovered strip is left
// empty (1.0) for the caller to redraw with a scissor
void scrollStaticShadow(int dx, int dy, float dz) {
  if (!g_staticTex || !g_static2Fbo) return;
  static const char* VS = "out vec2 v_uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
  static const char* FS = R"(in vec2 v_uv;
uniform sampler2D u_old;
uniform vec2 u_shift;
uniform float u_dz;
out vec4 fragColor;
void main(){
  ivec2 sz = textureSize(u_old, 0);
  ivec2 t = ivec2(gl_FragCoord.xy) + ivec2(u_shift);
  fragColor = vec4(0.0);
  if (t.x < 0 || t.y < 0 || t.x >= sz.x || t.y >= sz.y) { gl_FragDepth = 1.0; return; }
  float d = texelFetch(u_old, t, 0).r;
  gl_FragDepth = d >= 0.99999 ? 1.0 : clamp(d + u_dz, 0.0, 1.0);
}
)";
  GLint vp[4], df = GL_LESS;
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_DEPTH_FUNC, &df);
  glBindFramebuffer(GL_FRAMEBUFFER, g_static2Fbo);
  glViewport(0, 0, g_shadowSize, g_shadowSize);
  glEnable(GL_DEPTH_TEST);
  glDepthFunc(GL_ALWAYS);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  Shader& sh = program("shadowscroll", VS, FS);
  glActiveTexture(GL_TEXTURE31);
  glBindTexture(GL_TEXTURE_2D, g_staticTex);
  sh.set1i("u_old", 31);
  sh.set2f("u_shift", (float)dx, (float)dy);
  sh.set1f("u_dz", dz);
  drawFullscreen();
  glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glDepthFunc((GLenum)df);
  std::swap(g_staticTex, g_static2Tex);
  std::swap(g_staticFbo, g_static2Fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
}

void endShadowPass() {
  glDisable(GL_POLYGON_OFFSET_FILL);
  glBindFramebuffer(GL_FRAMEBUFFER, 0);
  glViewport(g_vp[0], g_vp[1], g_vp[2], g_vp[3]);
  shadowPass = false;
}

static GLuint g_ptexA = 0, g_ptexN = 0, g_ptexW = 0;
static GLuint g_rockB = 0, g_rockC = 0, g_rockD = 0, g_litter = 0, g_groundH = 0;
static GLuint g_groundArr = 0;  // photo ground layers: 0 forest floor, 1 wet meadow, 2 trail, 3 dirt, 4 scree, 5 leaf litter, 6 moss, 7-9 grass (lush, dry, meadow), 10 shore gravel, 11 granite slab ground, 12 snow, 13 thin snow  // extra photo materials (Rock030, Rock060, forest-floor litter)
static const char* PT_VS = "out vec2 v_uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
// Expensive, tileable rock generator: fractured plates (periodic Voronoi), domain-warped fbm, ridged erosion, strata, lichen.
static const char* PT_GEN = R"(in vec2 v_uv;
out vec4 o;
float hp(vec2 i, float P){ i = mod(i, P); return fract(sin(dot(i, vec2(127.1, 311.7))) * 43758.5453); }
vec2 hp2(vec2 i, float P){ i = mod(i, P); return fract(sin(vec2(dot(i, vec2(127.1, 311.7)), dot(i, vec2(269.5, 183.3)))) * 43758.5453); }
float vn(vec2 p, float P){ vec2 i = floor(p), f = fract(p); vec2 u = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
  return mix(mix(hp(i, P), hp(i + vec2(1, 0), P), u.x), mix(hp(i + vec2(0, 1), P), hp(i + vec2(1, 1), P), u.x), u.y); }
float fbm(vec2 p, float P, int oct){ float s = 0.0, a = 0.5; for (int i = 0; i < 8; i++) { if (i >= oct) break; s += a * vn(p, P); p *= 2.0; P *= 2.0; a *= 0.5; } return s; }
float ridged(vec2 p, float P, int oct){ float s = 0.0, a = 0.5; for (int i = 0; i < 8; i++) { if (i >= oct) break; s += a * (1.0 - abs(vn(p, P) * 2.0 - 1.0)); p *= 2.0; P *= 2.0; a *= 0.5; } return s; }
vec3 vor(vec2 p, float P){ vec2 i = floor(p), f = fract(p); float d1 = 9.0, d2 = 9.0; float id = 0.0;
  for (int y = -1; y <= 1; y++) for (int x = -1; x <= 1; x++) { vec2 g = vec2(x, y); vec2 c = g + hp2(i + g, P) * 0.85 + 0.075; float d = length(c - f);
    if (d < d1) { d2 = d1; d1 = d; id = hp(i + g + 17.0, P); } else if (d < d2) d2 = d; }
  return vec3(d1, d2, id); }
void main(){
  vec2 p = v_uv;
  vec2 warp = vec2(fbm(p * 4.0, 4.0, 5), fbm(p * 4.0 + 5.2, 4.0, 5)) - 0.5;
  vec3 v1 = vor(p * 6.0 + warp * 1.4, 6.0);
  vec3 v2 = vor(p * 17.0 + warp * 2.5, 17.0);
  float crack1 = smoothstep(0.0, 0.07, v1.y - v1.x);
  float crack2 = smoothstep(0.0, 0.045, v2.y - v2.x);
  float plates = v1.z;
  float grain = fbm(p * 32.0, 32.0, 6);
  float er = ridged(p * 8.0 + warp, 8.0, 5);
  float strata = 0.5 + 0.5 * sin((p.y + warp.y * 0.25 + fbm(p * 2.0, 2.0, 3) * 0.3) * 6.2831853 * 9.0);
  float h = plates * 0.32 + er * 0.28 + grain * 0.22 + strata * 0.06;
  h *= mix(0.25, 1.0, crack1) * mix(0.6, 1.0, crack2);
  float hue = fbm(p * 3.0 + 9.0, 3.0, 4);
  vec3 a = mix(vec3(0.44, 0.42, 0.40), vec3(0.58, 0.52, 0.45), hue);
  a = mix(a, vec3(0.62, 0.6, 0.57), smoothstep(0.55, 0.85, plates) * 0.5);
  a *= mix(0.78, 1.18, grain) * mix(0.9, 1.06, strata);
  a *= mix(0.45, 1.0, crack1) * mix(0.72, 1.0, crack2);
  a *= mix(0.85, 1.12, smoothstep(0.3, 0.8, h));
  float lich = smoothstep(0.7, 0.76, fbm(p * 24.0 + 3.0, 24.0, 4)) * smoothstep(0.4, 0.7, h);
  a = mix(a, vec3(0.55, 0.55, 0.32), lich * 0.6);
  float spk = step(0.985, hp(floor(p * 512.0), 512.0));
  a = mix(a, vec3(0.78), spk * 0.5);
  o = vec4(clamp(a, 0.0, 1.0), clamp(h, 0.0, 1.0));
}
)";
static const char* PT_NRM = R"(in vec2 v_uv;
uniform sampler2D u_src;
uniform float u_px;
out vec4 o;
float H(vec2 uv){ return texture(u_src, fract(uv)).a; }
void main(){
  float l = H(v_uv - vec2(u_px, 0)), r = H(v_uv + vec2(u_px, 0)), d = H(v_uv - vec2(0, u_px)), u = H(v_uv + vec2(0, u_px));
  float c = H(v_uv);
  vec2 g = vec2(l - r, d - u) * 6.0;
  float blur = 0.0;
  for (int k = 0; k < 8; k++) { float a = float(k) * 0.785398; blur += H(v_uv + vec2(cos(a), sin(a)) * u_px * 6.0); }
  blur /= 8.0;
  float cav = clamp(0.62 + (c - blur) * 4.0, 0.0, 1.0);
  o = vec4(clamp(g * 0.5 + 0.5, 0.0, 1.0), cav, 1.0);
}
)";
// Wood: stretched grain along u, growth rings, knots, plank seams, weathering. rgb = albedo mult*0.5, a = height.
static const char* PT_WOOD = R"(in vec2 v_uv;
out vec4 o;
float hp(vec2 i, float P){ i = mod(i, P); return fract(sin(dot(i, vec2(127.1, 311.7))) * 43758.5453); }
float vn(vec2 p, vec2 P){ vec2 i = floor(p), f = fract(p); vec2 u = f * f * (3.0 - 2.0 * f);
  vec2 a = mod(i, P), b = mod(i + vec2(1, 0), P), c = mod(i + vec2(0, 1), P), d = mod(i + 1.0, P);
  return mix(mix(hp(a, 1e4), hp(b, 1e4), u.x), mix(hp(c, 1e4), hp(d, 1e4), u.x), u.y); }
float fbm(vec2 p, vec2 P){ float s = 0.0, a = 0.5; for (int i = 0; i < 6; i++) { s += a * vn(p, P); p *= 2.0; P *= 2.0; a *= 0.5; } return s; }
void main(){
  vec2 p = v_uv;
  float plank = floor(p.y * 6.0);
  float py = fract(p.y * 6.0);
  float seam = smoothstep(0.0, 0.035, py) * smoothstep(1.0, 0.965, py);
  float off = hp(vec2(plank, 3.0), 64.0);
  vec2 q = vec2(p.x + off, p.y);
  float w = fbm(q * vec2(4.0, 24.0), vec2(4.0, 24.0));
  float rings = 0.5 + 0.5 * sin((py * 7.0 + w * 3.5 + off * 10.0) * 6.2831853);
  float fibre = fbm(q * vec2(6.0, 160.0), vec2(6.0, 160.0));
  vec2 kc = vec2(hp(vec2(plank, 7.0), 64.0), 0.5);
  float kd = length((vec2(fract(q.x * 2.0), py) - kc) * vec2(2.0, 1.0));
  float knot = smoothstep(0.12, 0.0, kd) * step(0.55, hp(vec2(plank, 11.0), 64.0));
  float tone = mix(0.82, 1.12, hp(vec2(plank, 5.0), 64.0));
  float m = tone * mix(0.8, 1.1, rings) * mix(0.85, 1.12, fibre) * (1.0 - 0.55 * knot) * mix(0.45, 1.0, seam);
  float weather = fbm(p * vec2(3.0, 3.0) + 9.0, vec2(3.0)) ;
  m *= mix(0.92, 1.08, weather);
  float h = clamp(fibre * 0.4 + rings * 0.2 + 0.4, 0.0, 1.0) * mix(0.2, 1.0, seam);
  o = vec4(m * 0.5, h, m * 0.5, 1.0);
}
)";
// wood slope bake: the grain bump used to be 6 extra texture reads per pixel (finite differences); store it once
static const char* PT_WGRAD = R"(in vec2 v_uv;
uniform sampler2D u_src;
out vec4 o;
float H(vec2 uv){ return textureLod(u_src, fract(uv), 0.0).g; }
void main(){
  const float e = 1.0 / 512.0;
  vec4 c = textureLod(u_src, v_uv, 0.0);
  vec2 g = vec2(H(v_uv + vec2(e, 0.0)) - c.g, H(v_uv + vec2(0.0, e)) - c.g);
  o = vec4(c.r, c.g, clamp(g * 2.0 + 0.5, 0.0, 1.0));
}
)";
static void ptexEnsure() {
  if (g_ptexA) return;
  const int N = 1024;
  auto mk = [&](GLuint& t) {
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, N, N, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    if (gfx::maxAniso() > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(4.0f, gfx::maxAniso()));
    gfx::addBufferBytes((long long)N * N * 4 * 4 / 3);
  };
  mk(g_ptexA);
  mk(g_ptexN);
  mk(g_ptexW);
  GLint vp[4], prev = 0;
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
  GLuint fbo;
  glGenFramebuffers(1, &fbo);
  glBindFramebuffer(GL_FRAMEBUFFER, fbo);
  glDisable(GL_DEPTH_TEST);
  glDisable(GL_BLEND);
  glViewport(0, 0, N, N);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_ptexA, 0);
  program("ptexgen", PT_VS, PT_GEN);
  drawFullscreen();
  glBindTexture(GL_TEXTURE_2D, g_ptexA);
  glGenerateMipmap(GL_TEXTURE_2D);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_ptexW, 0);
  program("ptexwood", PT_VS, PT_WOOD);
  drawFullscreen();
  {
    GLuint w2 = 0;
    mk(w2);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, w2, 0);
    Shader& g = program("ptexwgrad", PT_VS, PT_WGRAD);
    g.set1i("u_src", 0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, g_ptexW);
    glGenerateMipmap(GL_TEXTURE_2D);  // complete the texture, or it samples as black
    drawFullscreen();
    glDeleteTextures(1, &g_ptexW);
    gfx::addBufferBytes(-(long long)N * N * 4 * 4 / 3);
    g_ptexW = w2;
  }
  glBindTexture(GL_TEXTURE_2D, g_ptexW);
  glGenerateMipmap(GL_TEXTURE_2D);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_ptexN, 0);
  Shader& n = program("ptexnrm", PT_VS, PT_NRM);
  n.set1i("u_src", 0);
  n.set1f("u_px", 1.0f / N);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, g_ptexA);
  drawFullscreen();
  glBindTexture(GL_TEXTURE_2D, g_ptexN);
  glGenerateMipmap(GL_TEXTURE_2D);
  glBindFramebuffer(GL_FRAMEBUFFER, prev);
  glDeleteFramebuffers(1, &fbo);
  // compress colour textures to DXT1 (0.5 byte/px); normal/cavity texture stays RGBA8 for clean bumps
  // photo rock (CC0, ambientCG Rock030) replaces the generated albedo and normals when present
  int rw = 0, rh = 0, nw = 0, nh = 0;
  std::vector<uint8_t> rockCol = assets::loadImageRGBA("textures/rock_a_col.jpg", rw, rh);
  std::vector<uint8_t> rockNrm = assets::loadImageRGBA("textures/rock_a_nrm.jpg", nw, nh);
  if (!rockNrm.empty() && nw == N && nh == N) {
    glBindTexture(GL_TEXTURE_2D, g_ptexN);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, N, N, GL_RGBA, GL_UNSIGNED_BYTE, rockNrm.data());
    glGenerateMipmap(GL_TEXTURE_2D);
  }
  auto squash = [&](GLuint& t) {
    if (!gfx::hasS3TC()) return;
    std::vector<uint8_t> px((size_t)N * N * 4);
    glBindTexture(GL_TEXTURE_2D, t);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    if (t == g_ptexA && !rockCol.empty() && rw == N && rh == N)
      for (size_t i = 0; i < px.size(); i += 4) for (int c = 0; c < 3; c++) px[i + c] = (uint8_t)(rockCol[i + c] / 2);
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    TexLevels L = prepareTexture(px.data(), N, N, true, true, false);
    if (!L.bc) return;
    Texture nt = uploadPrepared(L, true);
    if (gfx::maxAniso() > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(4.0f, gfx::maxAniso()));
    glDeleteTextures(1, &t);
    gfx::addBufferBytes(-(long long)N * N * 4 * 4 / 3);
    t = nt.id;
  };
  squash(g_ptexA);  // wood stays RGBA8: its baked slope lives in b/a
  {
    // second and third rock surfaces (stored at half albedo like the generated one) and the leaf-litter floor
    auto load = [](const char* f, float k, GLuint& t) {
      int w = 0, h = 0;
      std::vector<uint8_t> px = assets::loadImageRGBA(f, w, h);
      if (px.empty()) return;
      for (size_t i = 0; i < px.size(); i += 4) for (int c = 0; c < 3; c++) px[i + c] = (uint8_t)std::min(255.0f, px[i + c] * k);
      Texture nt = uploadTextureRGBA(px.data(), w, h, true, true, false, true);
      t = nt.id;
      glBindTexture(GL_TEXTURE_2D, t);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
      if (gfx::maxAniso() > 1.0f) glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, std::min(4.0f, gfx::maxAniso()));
    };
    load("textures/rock_b_col.jpg", 0.88f, g_rockB);  // photo is ~40% as bright as rock A: lift to ~75% of it (still the darker rock)
    load("textures/rock_c_col.jpg", 1.05f, g_rockC);  // ambientCG Rock063: lichen and moss
    load("textures/rock_d_col.jpg", 0.8f, g_rockD);   // ambientCG Rock020: dark streaked cliff rock
    load("textures/litter.jpg", 1.0f, g_litter);
    {
      // ground photos (Poly Haven + ambientCG, all CC0) in one texture array: one sampler for the terrain shader
      struct L { const char* f; float k; };
      const int NL = 14;
      const L layers[NL] = {{"textures/ground_forest.jpg", 1.0f}, {"textures/ground_mud.jpg", 0.95f}, {"textures/ground_trail.jpg", 0.85f},
                            {"textures/ground_dirt.jpg", 0.68f}, {"textures/ground_scree.jpg", 1.0f}, {"textures/ground_leaves.jpg", 1.0f},   // v1.3.42: layer 5 = Poly Haven forest_leaves_02 (CC0)
                            {"textures/ground_moss.jpg", 1.0f}, {"textures/ground_grass_lush.jpg", 1.0f}, {"textures/ground_grass_dry.jpg", 1.0f},
                            {"textures/ground_grass_meadow.jpg", 1.0f}, {"textures/ground_gravel.jpg", 1.0f}, {"textures/ground_alpine.jpg", 1.0f},
                            {"textures/ground_snow.jpg", 1.0f}, {"textures/ground_snowpatch.jpg", 1.0f}};
      const int GS = 1024;
      std::vector<uint8_t> all((size_t)GS * GS * 4 * NL, 128);
      bool any = false;
      for (int i = 0; i < NL; i++) {
        int w = 0, h = 0;
        std::vector<uint8_t> px = assets::loadImageRGBA(layers[i].f, w, h);
        if (px.empty() || w != GS || h != GS) continue;
        any = true;
        for (size_t k = 0; k < px.size(); k++) all[(size_t)i * GS * GS * 4 + k] = (k & 3) == 3 ? 255 : (uint8_t)std::min(255.0f, px[k] * layers[i].k);
      }
      if (any) {
        glGenTextures(1, &g_groundArr);
        glBindTexture(GL_TEXTURE_2D_ARRAY, g_groundArr);
        // block-compressed (DXT1, sRGB) when the GPU supports it: 32 MB -> ~4 MB, read directly by the GPU
        GLenum fmt = gfx::hasS3TC() ? 0x8C4C /* GL_COMPRESSED_SRGB_S3TC_DXT1_EXT */ : GL_SRGB8_ALPHA8;
        glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, fmt, GS, GS, NL, 0, GL_RGBA, GL_UNSIGNED_BYTE, all.data());
        glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
        if (gfx::maxAniso() > 1.0f) glTexParameterf(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_ANISOTROPY, std::min(4.0f, gfx::maxAniso()));
        glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
        gfx::addBufferBytes((long long)GS * GS * NL * (gfx::hasS3TC() ? 1 : 8) / 2 * 4 / 3);
      }
    }
    {
      // v1.3 parallax height maps (assets/textures/height, made by tools/make_heights.py): one R8 array, the 14 ground
      // layers in the photo array's order, then rock A-D. 512 px is plenty: the ground cache is ~1.3 cm per texel
      static const char* HN[18] = {"ground_forest", "ground_mud", "ground_trail", "ground_dirt", "ground_scree", "litter", "ground_moss",
                                   "ground_grass_lush", "ground_grass_dry", "ground_grass_meadow", "ground_gravel", "ground_alpine",
                                   "ground_snow", "ground_snowpatch", "rock_a", "rock_b", "rock_c", "rock_d"};
      const int HS = 512, HL = 18;
      std::vector<uint8_t> hall((size_t)HS * HS * HL, 255);
      for (int i = 0; i < HL; i++) {
        int w = 0, h = 0;
        std::vector<uint8_t> px = assets::loadImageRGBA((std::string("textures/height/") + HN[i] + "_h.jpg").c_str(), w, h);
        if (px.empty() || w != HS || h != HS) continue;
        for (size_t k = 0; k < (size_t)HS * HS; k++) hall[(size_t)i * HS * HS + k] = px[k * 4];
      }
      glGenTextures(1, &g_groundH);
      glBindTexture(GL_TEXTURE_2D_ARRAY, g_groundH);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexImage3D(GL_TEXTURE_2D_ARRAY, 0, GL_R8, HS, HS, HL, 0, GL_RED, GL_UNSIGNED_BYTE, hall.data());
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
      glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_REPEAT);
      glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_REPEAT);
      glBindTexture(GL_TEXTURE_2D_ARRAY, 0);
      gfx::addBufferBytes((long long)HS * HS * HL * 4 / 3);
    }
    if (!g_rockB) g_rockB = g_ptexA;
    if (!g_rockC) g_rockC = g_ptexA;
    if (!g_rockD) g_rockD = g_ptexA;
  }
  if (std::getenv("HW_DBGTEX")) {
    std::vector<uint8_t> px((size_t)N * N * 4);
    glBindTexture(GL_TEXTURE_2D, g_ptexW);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    double a[4] = {};
    for (size_t i = 0; i < px.size(); i++) a[i & 3] += px[i];
    std::printf("woodtex avg %.1f %.1f %.1f %.1f\n", a[0] / (N * N), a[1] / (N * N), a[2] / (N * N), a[3] / (N * N));
    std::fflush(stdout);
  }
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  glEnable(GL_DEPTH_TEST);
}

GLuint rockDTexture() { return g_rockD; }
GLuint groundHeightTexture() { return g_groundH; }

GLuint fbmTexture() {
  static GLuint tex = 0;
  if (tex) return tex;
  const int N = 1024, T = 32, OCT = 4;
  // periodic value-noise lattices, one per octave (32, 64, 128, 256 cells across the tile)
  std::vector<float> lat[OCT];
  for (int o = 0; o < OCT; o++) {
    int P = T << o;
    lat[o].resize((size_t)P * P);
    for (int y = 0; y < P; y++)
      for (int x = 0; x < P; x++) {
        uint32_t h = (uint32_t)x * 374761393u ^ (uint32_t)y * 668265263u ^ (uint32_t)(o * 7919 + 13) * 1442695041u;
        h = (h ^ (h >> 13)) * 1274126177u;
        h ^= h >> 16;
        lat[o][(size_t)y * P + x] = (float)(h / 4294967296.0);
      }
  }
  std::vector<uint8_t> px((size_t)N * N * 2);
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      float s = 0, a = 0.5f, s3 = 0;
      for (int o = 0; o < OCT; o++) {
        int P = T << o;
        float fx = (x + 0.5f) / N * P, fy = (y + 0.5f) / N * P;
        int ix = (int)fx, iy = (int)fy;
        float tx = fx - ix, ty = fy - iy;
        tx = tx * tx * (3 - 2 * tx); ty = ty * ty * (3 - 2 * ty);
        const float* L = lat[o].data();
        int x0 = ix % P, x1 = (ix + 1) % P, y0 = iy % P, y1 = (iy + 1) % P;
        float v0 = L[y0 * P + x0] + (L[y0 * P + x1] - L[y0 * P + x0]) * tx;
        float v1 = L[y1 * P + x0] + (L[y1 * P + x1] - L[y1 * P + x0]) * tx;
        s += a * (v0 + (v1 - v0) * ty);
        if (o == 2) s3 = s;
        a *= 0.5f;
      }
      px[((size_t)y * N + x) * 2] = (uint8_t)std::lround(std::min(1.0f, s + 0.03f) * 255);
      px[((size_t)y * N + x) * 2 + 1] = (uint8_t)std::lround(std::min(1.0f, s3 + 0.06f) * 255);
    }
  glGenTextures(1, &tex);
  glBindTexture(GL_TEXTURE_2D, tex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RG8, N, N, 0, GL_RG, GL_UNSIGNED_BYTE, px.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glGenerateMipmap(GL_TEXTURE_2D);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, 2);  // like the old live noise: never blur clouds to grey at the horizon
  gfx::addBufferBytes((long long)N * N * 2 * 4 / 3);
  return tex;
}

void bindShadow() {
  ptexEnsure();
  glActiveTexture(GL_TEXTURE8);
  glBindTexture(GL_TEXTURE_2D, g_ptexA);
  glActiveTexture(GL_TEXTURE9);
  glBindTexture(GL_TEXTURE_2D, g_ptexN);
  glActiveTexture(GL_TEXTURE10);
  glBindTexture(GL_TEXTURE_2D, g_ptexW);
  glActiveTexture(GL_TEXTURE11);
  glBindTexture(GL_TEXTURE_2D, g_prevTex);
  glActiveTexture(GL_TEXTURE17);
  glBindTexture(GL_TEXTURE_2D, g_rockB);
  glActiveTexture(GL_TEXTURE18);
  glBindTexture(GL_TEXTURE_2D, g_rockC);
  glActiveTexture(GL_TEXTURE19);
  glBindTexture(GL_TEXTURE_2D, g_litter);
  glActiveTexture(GL_TEXTURE20);
  glBindTexture(GL_TEXTURE_2D_ARRAY, g_groundArr);
  glActiveTexture(GL_TEXTURE0 + 41);   // units past 31: nothing else in the game binds there (25-29 are the ground caches)
  glBindTexture(GL_TEXTURE_2D, g_rockD);
  glActiveTexture(GL_TEXTURE0 + 40);
  glBindTexture(GL_TEXTURE_2D_ARRAY, g_groundH);
  glActiveTexture(GL_TEXTURE7);
  glBindTexture(GL_TEXTURE_2D, g_shadowTex);
  // v1.3.29: the same shadow map read raw (depths, no comparison) on unit 42 for the soft-shadow blocker search
  {
    static GLuint rawSampler = 0;
    if (!rawSampler) {
      glGenSamplers(1, &rawSampler);
      glSamplerParameteri(rawSampler, GL_TEXTURE_COMPARE_MODE, GL_NONE);
      glSamplerParameteri(rawSampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glSamplerParameteri(rawSampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      glSamplerParameteri(rawSampler, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glSamplerParameteri(rawSampler, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    glActiveTexture(GL_TEXTURE0 + 42);
    glBindTexture(GL_TEXTURE_2D, g_shadowTex);
    glBindSampler(42, rawSampler);
  }
  glActiveTexture(GL_TEXTURE0);
  envmap::bind();
}


// ---- hierarchical-Z occlusion culling ----
namespace {
const int HZ_W = 160, HZ_H = 90;
GLuint g_hzTex = 0, g_hzFbo = 0, g_hzPbo[2] = {0, 0};
GLsync g_hzFence[2] = {nullptr, nullptr};
Mat4 g_hzVPq[2]; Vec3 g_hzCamQ[2];
Mat4 g_hzTexVP; Vec3 g_hzTexCam; int g_hzTexFrame = -100;  // what the GPU-side Hi-Z texture currently shows
int g_hzW = 0;
std::vector<float> g_hz;     // max linear distance per texel (the farthest thing that block could hide behind)
Mat4 g_hzVP; Vec3 g_hzCam;
bool g_hzReady = false;
int g_hzFrame = 0;
const char* HZ_FS = R"(in vec2 v_uv;
uniform sampler2D u_d;
uniform vec2 u_nf;
uniform ivec2 u_src;
out vec4 o;
void main(){
  ivec2 t = ivec2(gl_FragCoord.xy);
  vec2 b0 = vec2(t) * vec2(u_src) / vec2(160.0, 90.0), b1 = vec2(t + 1) * vec2(u_src) / vec2(160.0, 90.0);
  float m = 0.0;
  for (int y = 0; y < 5; y++) for (int x = 0; x < 5; x++) {
    ivec2 p = ivec2(mix(b0, b1 - 1.0, vec2(x, y) / 4.0));
    float d = texelFetch(u_d, p, 0).r;
    m = max(m, d);
  }
  float z = m * 2.0 - 1.0;
  float lin = m >= 0.99999 ? 1e6 : 2.0 * u_nf.x * u_nf.y / (u_nf.y + u_nf.x - z * (u_nf.y - u_nf.x));
  o = vec4(lin, 0.0, 0.0, 1.0);
}
)";
}
void hizCapture(unsigned depthTex, int w, int h) {
  if (std::getenv("HW_NOHIZ")) { g_hzReady = false; return; }
  if (!g_hzTex) {
    glGenTextures(1, &g_hzTex);
    glBindTexture(GL_TEXTURE_2D, g_hzTex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_R32F, HZ_W, HZ_H, 0, GL_RED, GL_FLOAT, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &g_hzFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_hzFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_hzTex, 0);
    glGenBuffers(2, g_hzPbo);
    for (int i = 0; i < 2; i++) { glBindBuffer(GL_PIXEL_PACK_BUFFER, g_hzPbo[i]); glBufferData(GL_PIXEL_PACK_BUFFER, HZ_W * HZ_H * 4, nullptr, GL_STREAM_READ); }
    glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  }
  // collect the read-back started on an earlier frame, if the GPU is done with it
  int r = g_hzW ^ 1;
  if (g_hzFence[r]) {
    GLenum st = glClientWaitSync(g_hzFence[r], 0, 0);
    if (st == GL_ALREADY_SIGNALED || st == GL_CONDITION_SATISFIED) {
      glBindBuffer(GL_PIXEL_PACK_BUFFER, g_hzPbo[r]);
      if (void* p = glMapBufferRange(GL_PIXEL_PACK_BUFFER, 0, HZ_W * HZ_H * 4, GL_MAP_READ_BIT)) {
        g_hz.assign((const float*)p, (const float*)p + HZ_W * HZ_H);
        glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
        g_hzVP = g_hzVPq[r]; g_hzCam = g_hzCamQ[r]; g_hzReady = true; g_hzFrame = frameNo;
      }
      glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
      glDeleteSync(g_hzFence[r]); g_hzFence[r] = nullptr;
    }
  }
  if (frameNo - g_hzFrame > 6) g_hzReady = false;  // stale: never cull from old data (captures run every 2nd-4th frame)
  if (g_hzFence[g_hzW]) return;  // that slot is still in flight
  GLint vp[4], prev = 0;
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prev);
  GLboolean dt = glIsEnabled(GL_DEPTH_TEST), bl = glIsEnabled(GL_BLEND);
  glBindFramebuffer(GL_FRAMEBUFFER, g_hzFbo);
  glViewport(0, 0, HZ_W, HZ_H);
  glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
  static const char* VS = "out vec2 v_uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
  Shader& s = program("hiz", VS, HZ_FS);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, depthTex);
  s.set1i("u_d", 0);
  s.set2f("u_nf", cam.nearZ, cam.farZ);
  glUniform2i(s.loc("u_src"), w, h);
  drawFullscreen();
  glBindBuffer(GL_PIXEL_PACK_BUFFER, g_hzPbo[g_hzW]);
  glReadPixels(0, 0, HZ_W, HZ_H, GL_RED, GL_FLOAT, nullptr);
  glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
  g_hzFence[g_hzW] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
  g_hzVPq[g_hzW] = cam.viewProj; g_hzCamQ[g_hzW] = cam.pos;
  g_hzW ^= 1;
  g_hzTexVP = cam.viewProj; g_hzTexCam = cam.pos; g_hzTexFrame = frameNo;
  glBindFramebuffer(GL_FRAMEBUFFER, prev);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  if (dt) glEnable(GL_DEPTH_TEST);
  if (bl) glEnable(GL_BLEND);
}
void hizKeepAlive() {
  if (g_hzReady) g_hzFrame = frameNo;
  if (g_hzTex && frameNo - g_hzTexFrame <= 5) g_hzTexFrame = frameNo - 1;
}
bool hizTexture(unsigned& tex, Mat4& vp, Vec3& camPos, int& w, int& h) {
  if (!g_hzTex || std::getenv("HW_NOHIZ") || frameNo - g_hzTexFrame > 5 || frameNo == g_hzTexFrame) return false;
  tex = g_hzTex; vp = g_hzTexVP; camPos = g_hzTexCam; w = HZ_W; h = HZ_H;
  return true;
}
bool hizVisible(const Vec3& mn, const Vec3& mx) {
  if (!g_hzReady || g_hz.size() != (size_t)HZ_W * HZ_H) return true;
  // nearest distance from that frame's camera to the box
  Vec3 c = g_hzCam;
  float dx = std::max(0.0f, std::max(mn.x - c.x, c.x - mx.x)), dy = std::max(0.0f, std::max(mn.y - c.y, c.y - mx.y)), dz = std::max(0.0f, std::max(mn.z - c.z, c.z - mx.z));
  float nearD = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (nearD < 6.0f) return true;
  float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
  for (int k = 0; k < 8; k++) {
    Vec3 p{k & 1 ? mx.x : mn.x, k & 2 ? mx.y : mn.y, k & 4 ? mx.z : mn.z};
    Vec4 q = g_hzVP.transform4(p, 1);
    if (q.w <= 0.1f) return true;  // crosses the camera plane
    float sx = q.x / q.w, sy = q.y / q.w;
    x0 = std::min(x0, sx); x1 = std::max(x1, sx); y0 = std::min(y0, sy); y1 = std::max(y1, sy);
  }
  if (x1 < -1 || x0 > 1 || y1 < -1 || y0 > 1) return true;     // was off-screen last frame: no data, keep it
  if (x0 < -1 || x1 > 1 || y0 < -1 || y1 > 1) return true;      // partly off-screen: may have just turned into view
  int tx0 = std::max(0, (int)((x0 * 0.5f + 0.5f) * HZ_W) - 1), tx1 = std::min(HZ_W - 1, (int)((x1 * 0.5f + 0.5f) * HZ_W) + 1);
  int ty0 = std::max(0, (int)((y0 * 0.5f + 0.5f) * HZ_H) - 1), ty1 = std::min(HZ_H - 1, (int)((y1 * 0.5f + 0.5f) * HZ_H) + 1);
  if ((tx1 - tx0 + 1) * (ty1 - ty0 + 1) > HZ_W * HZ_H / 3) return true;  // big on screen: not worth the risk
  float far = 0;
  for (int y = ty0; y <= ty1; y++)
    for (int x = tx0; x <= tx1; x++) far = std::max(far, g_hz[(size_t)y * HZ_W + x]);
  return nearD < far * 1.03f + 1.5f;
}
}  // namespace render

void CulledBatch::cull() {
  const Camera& c = render::cam;
  nearB.items.clear(); farB.items.clear(); shadowB.items.clear();
  uint64_t h = 1469598103934665603ull ^ gen;
  bool lod = mid < 1e8f;
  for (size_t i = 0; i < all.size(); i++) {
    const InstFull& it = all[i];
    float x = it.r0[3], y = it.r1[3], z = it.r2[3], r = rad[i];
    float d = std::sqrt((x - c.pos.x) * (x - c.pos.x) + (z - c.pos.z) * (z - c.pos.z));
    if (d - r > outer) continue;
    bool sh = d - r < shadowR;
    if (sh) shadowB.items.push_back(it);
    bool vis = c.sphere({x, y + r * 0.5f, z}, r * 1.2f);
    bool nr = vis && (!lod || d < mid + band + 2), fr = vis && lod && d > mid - 2;
    if (nr) nearB.items.push_back(it);
    if (fr) farB.items.push_back(it);
    h = (h ^ (i * 8 + nr * 4 + fr * 2 + sh + 1)) * 1099511628211ull;
  }
  if (h == sig) return;
  sig = h;
  nearB.upload();
  farB.upload();
  shadowB.upload();
}

void CulledBatch::draw(Shader& s) {
  bool lod = mid < 1e8f;
  if (lod) s.set2f("u_fade", mid, mid + band);
  nearB.draw();
  if (lod) {
    s.set2f("u_fade", 0, 0);
    s.set2f("u_fadeIn", mid, mid + band);
    farB.draw();
    s.set2f("u_fadeIn", 0, 0);
  }
  s.set2f("u_fade", 0, 0);
}
