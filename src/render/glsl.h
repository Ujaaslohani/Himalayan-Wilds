// glsl.h (folder: src/render)
#pragma once

namespace glsl {

static const char* FRAME = R"(
layout(std140) uniform Frame {
  mat4 u_view;
  mat4 u_proj;
  mat4 u_viewProj;
  mat4 u_shadowMat;
  vec4 u_cam;
  vec4 u_sunDir;
  vec4 u_sunCol;
  vec4 u_hemiSky;
  vec4 u_hemiGround;
  vec4 u_fogCol;
  vec4 u_fogParam;
  vec4 u_season;
  vec4 u_season2;
  vec4 u_wind;
  vec4 u_misc;
  mat4 u_shadowMatPrev;
  vec4 u_shadowMix;
  vec4 u_lantern;
  mat4 u_prevVP;
  mat4 u_vpNoJit;
  vec4 u_taa;
};
#define u_camPos u_cam.xyz
#define u_clock u_cam.w
#define u_daylight u_sunCol.w
#define u_shadowOn u_hemiSky.w
#define u_fall u_hemiGround.w
#define u_fogNear u_fogCol.w
#define u_fogFar u_fogParam.x
#define u_viewH u_fogParam.y
#define u_night u_fogParam.z
#define u_shadowStrength u_sunDir.w
#define u_snow u_season.x
#define u_autumn u_season.y
#define u_bare u_season.z
#define u_spring u_season.w
#define u_dry u_season2.x
#define u_ice u_season2.y
#define u_windT u_season2.z
#define u_windS u_season2.w
#define u_windDir u_wind.xy
#define u_shadowTexel u_wind.z
#define u_shadowHalf u_wind.w
#define u_wet u_fogParam.w
#define u_rain u_shadowMix.y
#define u_volFog u_shadowMix.z
#define u_forestIn u_shadowMix.w
#define u_fxQ u_taa.z       // v1.3.5: surface detail setting (0 low, 1 medium, 2 high)
#define u_exposure u_taa.y   // v1.1.5: eye adaptation (0 = off)
#define PI 3.141592653589793
#define FADE_NOISE_STATIC() fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy), vec2(0.06711056, 0.00583715))))
#define FADE_NOISE() fract(52.9829189 * fract(dot(floor(gl_FragCoord.xy) + 5.588238 * mod(floor(u_clock * 60.0), 64.0), vec2(0.06711056, 0.00583715))))
)";

static const char* NOISE = R"(
float h21(vec2 p){ p = fract(p * vec2(123.34, 456.21)); p += dot(p, p + 45.32); return fract(p.x * p.y); }
uniform sampler2D u_noiseTex;
float vnoise(vec2 p){ vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
  return textureLod(u_noiseTex, (i + f + 0.5) * (1.0 / 256.0), 0.0).r; }
float fbm4(vec2 p){ float s = 0.0, a = 0.5; for (int i = 0; i < 4; i++) { s += a * vnoise(p); p = p * 2.03 + vec2(1.7, 9.2); a *= 0.5; } return s + 0.03; }
uniform sampler2D u_ptexA;
uniform sampler2D u_ptexN;
uniform sampler2D u_ptexW;
// wood grain, triplanar; grain runs vertically on walls/posts and along x on horizontal faces.
// Texture is pre-baked: r = albedo*0.5, g = height, ba = height slope (baked once at startup, was 6 extra reads per pixel).
// Projections whose weight is negligible are skipped: flat walls and floors read one texture instead of three.
vec3 ptexWood(vec3 wp, inout vec3 n, float scale, float bumpK){
  vec3 w = pow(abs(n), vec3(6.0)); w /= (w.x + w.y + w.z);
  w *= step(0.02, w); w /= (w.x + w.y + w.z);
  float alb = 0.0;
  vec3 dn = vec3(0.0);
  if (w.x > 0.0) { vec4 a = texture(u_ptexW, wp.yz * scale); vec2 g = (a.ba - 0.5) * 0.5; alb += a.r * w.x; dn += vec3(0.0, g.x, g.y) * w.x; }
  if (w.y > 0.0) { vec4 a = texture(u_ptexW, wp.xz * scale); vec2 g = (a.ba - 0.5) * 0.5; alb += a.r * w.y; dn += vec3(g.x, 0.0, g.y) * w.y; }
  if (w.z > 0.0) { vec4 a = texture(u_ptexW, wp.yx * scale); vec2 g = (a.ba - 0.5) * 0.5; alb += a.r * w.z; dn += vec3(g.y, g.x, 0.0) * w.z; }
  n = normalize(n - dn * bumpK * 8.0);
  return vec3(alb * 2.0);
}
// Pre-baked procedural rock material (albedo multiplier*0.5 in rgb, height in a; normal xy + cavity in b).
// Triplanar: returns albedo multiplier, perturbs n.
uniform sampler2D u_rockB;  // Rock030 (dark, mossy)
uniform sampler2D u_rockC;  // Rock063 (lichen and moss)
uniform sampler2D u_rockD;  // Rock020 (dark streaked cliff rock, terrain only)
uniform sampler2DArray u_groundH;  // v1.3 parallax height maps: layers 0-13 the ground photos, 14-17 the four rocks
uniform float u_pom;        // v1.3: 1 = parallax occlusion on (HW_NOPOM=1 turns it off for A/B)
float g_pomK = 0.0;         // v1.3: parallax occlusion strength for ptexRock (boulders up close); 0 = off
float g_rockVar = 0.0;      // 0 granite (default, Rock051), 1 dark (Rock030), 2 mossy (Rock063): picked per rock in the object shader; 3 streaked cliff (terrain)
float g_barkH = 0.5, g_barkK = 0.0;
float g_frostSpark = 0.0;
float g_wetRock = 0.0;   // v1.1.16: waterline wetness (glossy highlight)   // v1.1.16: frost amount on this fragment (for the ice-crystal glints)   // v1.1.12: bark relief (set from the photo in the fragment shader)
vec4 rockAlb(vec2 uv){ return g_rockVar < 0.5 ? texture(u_ptexA, uv) : g_rockVar < 1.5 ? texture(u_rockB, uv * 0.7) : g_rockVar < 2.5 ? texture(u_rockC, uv * 0.7) : texture(u_rockD, uv * 0.5); }
// v1.1.12: the dark and grey rocks used the granite's normal map (bumps that didn't match their photos); now their
// relief comes from their own photo: luminance slope from two neighbouring taps, cavity from how dark the texel is
vec3 rockNT(vec2 uv, vec3 a){
  if (g_rockVar < 0.5) { vec4 b = texture(u_ptexN, uv); return vec3(b.xy * 2.0 - 1.0, b.b); }
  const vec3 L = vec3(0.3, 0.5, 0.2);
  float h0 = dot(a, L), hx = dot(rockAlb(uv + vec2(0.0025, 0.0)).rgb, L), hy = dot(rockAlb(uv + vec2(0.0, 0.0025)).rgb, L);
  return vec3(clamp(vec2(h0 - hx, h0 - hy) * 9.0, -1.0, 1.0), clamp(0.35 + h0 * 1.6, 0.0, 1.0));
}
float rockHgt(vec2 uv){
  float s = g_rockVar < 0.5 ? 1.0 : g_rockVar < 2.5 ? 0.7 : 0.5;
  return textureLod(u_groundH, vec3(uv * s, 14.0 + floor(g_rockVar + 0.5)), 0.0).r;
}
// v1.3 parallax occlusion: march the view ray down into the rock's height map (10 steps, then a linear refine) and
// return the shifted texture coordinate. a = this projection's axis (0 x, 1 y, 2 z), uv as ptexRock builds it.
vec2 rockPom(vec3 wp, vec3 n, int a, vec2 uv, float scale){
  vec3 V = normalize(u_camPos - wp);
  float sgn = n[a] < 0.0 ? -1.0 : 1.0;
  float vn = V[a] * sgn;
  if (vn < 0.08) return uv;
  vec2 vt = a == 0 ? V.zy : a == 1 ? V.xz : V.xy;
  vec2 dir = -vt / vn * 0.07 * scale * g_pomK;   // 7 cm of relief
  const int N = 10;
  float prevD = 0.0, prevH = rockHgt(uv);
  float lay = 0.0;
  for (int i = 1; i <= N; i++) {
    lay = float(i) / float(N);
    float h = rockHgt(uv + dir * lay);
    if (lay >= 1.0 - h) {
      float a0 = (1.0 - prevH) - prevD, a1 = (1.0 - h) - lay;   // depth below the ray before / after the crossing
      float t = a0 / max(a0 - a1, 1e-4);
      return uv + dir * mix(prevD, lay, t);
    }
    prevD = lay; prevH = h;
  }
  return uv + dir;
}
vec3 ptexRock(vec3 wp, inout vec3 n, float scale, float bumpK){
  vec3 w = pow(abs(n), vec3(4.0)); w /= (w.x + w.y + w.z);
  w *= step(0.03, w); w /= (w.x + w.y + w.z);  // skip projections that would add under 3%: 2 reads instead of 6 on most faces
  vec2 ux = wp.zy * scale, uy = wp.xz * scale + 0.37, uz = wp.xy * scale + 0.71;
  // cheap anti-tiling: warp the lookup with low-frequency noise (no extra texture fetches)
  vec2 wv = vec2(vnoise(wp.xz * 0.05 + wp.y * 0.03), vnoise(wp.zx * 0.05 - wp.y * 0.03 + 7.0)) * 0.9;
  ux += wv; uy += wv.yx; uz += wv;
  if (g_pomK > 0.01) {   // the dominant face only: the others carry little weight
    if (w.y >= w.x && w.y >= w.z) uy = rockPom(wp, n, 1, uy, scale);
    else if (w.x >= w.z) ux = rockPom(wp, n, 0, ux, scale);
    else uz = rockPom(wp, n, 2, uz, scale);
  }
  vec3 alb = vec3(0.0);
  float cav = 0.0;
  vec3 dn = vec3(0.0);
  if (w.x > 0.0) { vec4 a = rockAlb(ux); vec3 tc = rockNT(ux, a.rgb); alb += a.rgb * w.x; cav += tc.z * w.x; dn += vec3(0.0, tc.y, tc.x) * w.x; }
  if (w.y > 0.0) { vec4 a = rockAlb(uy); vec3 tc = rockNT(uy, a.rgb); alb += a.rgb * w.y; cav += tc.z * w.y; dn += vec3(tc.x, 0.0, tc.y) * w.y; }
  if (w.z > 0.0) { vec4 a = rockAlb(uz); vec3 tc = rockNT(uz, a.rgb); alb += a.rgb * w.z; cav += tc.z * w.z; dn += vec3(tc.x, tc.y, 0.0) * w.z; }
  n = normalize(n + dn * bumpK);
  return alb * 2.0 * mix(0.55, 1.05, cav);
}
float fbm3(vec2 p){ float s = 0.0, a = 0.5; for (int i = 0; i < 3; i++) { s += a * vnoise(p); p = p * 2.03 + vec2(1.7, 9.2); a *= 0.5; } return s + 0.06; }
)";

static const char* SHADE = R"(
vec3 srgbToLinear(vec3 c){ return mix(pow(c * 0.9478672986 + vec3(0.0521327014), vec3(2.4)), c * 0.0773993808, vec3(lessThanEqual(c, vec3(0.04045)))); }
vec3 linearToSrgb(vec3 c){ return mix(pow(max(c, vec3(0.0)), vec3(0.41666)) * 1.055 - vec3(0.055), c * 12.92, vec3(lessThanEqual(c, vec3(0.0031308)))); }
vec3 RRTAndODTFit(vec3 v){ vec3 a = v * (v + 0.0245786) - 0.000090537; vec3 b = v * (0.983729 * v + 0.4329510) + 0.238081; return a / b; }
vec3 aces(vec3 color){
  const mat3 IM = mat3(vec3(0.59719, 0.07600, 0.02840), vec3(0.35458, 0.90834, 0.13383), vec3(0.04823, 0.01566, 0.83777));
  const mat3 OM = mat3(vec3(1.60475, -0.10208, -0.00327), vec3(-0.53108, 1.10813, -0.07276), vec3(-0.07367, -0.00605, 1.07602));
  color *= 1.0 / 0.6;
  color = IM * color;
  color = RRTAndODTFit(color);
  color = OM * color;
  return clamp(color, 0.0, 1.0);
}
// ---- precomputed environment (envmap.cpp): baked once at load ----
uniform sampler2D u_envMap;   // r haze density, g ground mist, b sky visibility, a ground height
uniform sampler2D u_horA;     // terrain horizon angle, directions 0-3 (x = east, 45 degree steps)
uniform sampler2D u_horB;     // directions 4-7
vec2 envUV(vec2 xz){ return (xz + 852.5) * (1.0 / 1705.0); }
vec4 envAt(vec2 xz){ return texture(u_envMap, envUV(xz)); }
float envGround(vec4 e){ return e.a * 1000.0 - 100.0; }
float g_envVis = 1.0;  // sky visibility at the shaded point, set by envLight()/shadowAt()
// mountains and ridges shade the valleys at low sun: precomputed horizon angles vs the current sun elevation
float horizonShadow(vec3 wp){
  if (u_sunDir.y < -0.05) return 1.0;
  float az = atan(u_sunDir.z, u_sunDir.x) * (4.0 / PI);
  if (az < 0.0) az += 8.0;
  int i0 = int(floor(az)) & 7, i1 = (i0 + 1) & 7;
  vec2 uv = envUV(wp.xz);
  vec4 a = texture(u_horA, uv), b = texture(u_horB, uv);
  float h[8] = float[8](a.x, a.y, a.z, a.w, b.x, b.y, b.z, b.w);
  float hor = mix(h[i0], h[i1], fract(az)) * (PI * 0.5);
  float lift = max(wp.y - envGround(envAt(wp.xz)), 0.0) * 0.004;  // tree tops and roofs catch light a little longer
  return smoothstep(-0.015, 0.03, asin(clamp(u_sunDir.y, -1.0, 1.0)) - hor + lift);
}
uniform sampler2D u_detailMap;  // r contact shade, g firelight, b light height (envmap.cpp, ~1.2 m texels)
vec3 g_fireLight = vec3(0.0);   // baked lamp/campfire light at the shaded point, added in lambert()
vec3 g_lanternC = vec3(0.0), g_lanternL = vec3(0.0, 1.0, 0.0);  // hand lantern light at the shaded point (colour, direction to it)
vec3 g_wpos = vec3(0.0);   // shaded point, kept for lambert() (canopy dapples)
// v0.9.89: a closed canopy. Where little sky is visible the crowns overhead take almost all the sun; what gets
// through lands as small moving dapples (light through leaf gaps), so the forest floor reads as shade with spots
float g_dapCover = 0.0;   // last canopyDapple() cover, for the warm tint of the sun patches
float dapNoise(vec2 q){
  vec2 i = floor(q), f = fract(q); f = f * f * (3.0 - 2.0 * f);
  float a = fract(sin(dot(i, vec2(127.1, 311.7))) * 43758.5453), b = fract(sin(dot(i + vec2(1, 0), vec2(127.1, 311.7))) * 43758.5453);
  float c = fract(sin(dot(i + vec2(0, 1), vec2(127.1, 311.7))) * 43758.5453), d = fract(sin(dot(i + vec2(1, 1), vec2(127.1, 311.7))) * 43758.5453);
  return mix(mix(a, b, f.x), mix(c, d, f.x), f.y);
}
float canopyDapple(vec3 wp, float envVis){
  float cover = smoothstep(0.25, 0.7, 1.0 - envVis);
  cover *= 1.0 - smoothstep(5.0, 12.0, wp.y - envGround(envAt(wp.xz)));   // only below the crowns: the canopy top stays sunlit
  g_dapCover = cover;
  if (cover < 0.001) return 1.0;
  // v0.9.92: few, sharp sun patches (0.5-2 m) in deep shade: large gaps in the crowns (low frequency) broken up by
  // leaf-sized holes, with a hard edge, slowly drifting with the wind
  vec2 w = u_windDir * sin(u_clock * 0.6) * 0.12;
  float big = dapNoise(wp.xz * 0.45 + wp.y * 0.2 + w);
  float small = dapNoise(wp.xz * 2.3 + wp.y * 0.6 + w * 3.0);
  float nz = big * 0.7 + small * 0.3;
  float spot = smoothstep(0.66, 0.70, nz);
  return mix(1.0, 0.03 + 0.97 * spot, cover);
}
float envLight(vec3 wp){
  g_wpos = wp;
  vec4 e = envAt(wp.xz);
  vec4 dm = texture(u_detailMap, envUV(wp.xz));
  float above = wp.y - envGround(e);
  float nearG = 1.0 - smoothstep(0.4, 2.8, above);  // contact shade only reaches things close to the ground
  float contact = mix(1.0, dm.r, nearG);
  g_envVis = e.b * contact;
  // beyond the 32 m shadow map the baked crown shade also stands in for the trees' sun shadows
  float farK = smoothstep(24.0, 34.0, distance(wp, u_camPos)) * nearG * 0.7;
  float night = 1.0 - smoothstep(0.3, 0.55, u_daylight);
  if (u_lantern.w > 0.0) {
    vec3 lv = u_lantern.xyz - wp;
    float ld = length(lv);
    g_lanternL = lv / max(ld, 1e-3);
    float lr = max(ld - 1.2, 0.0);  // flat within arm's reach: no hot spot right under the hand
    g_lanternC = vec3(1.0, 0.7, 0.36) * (u_lantern.w * 1.5 / (1.0 + lr * lr * 0.1)) * (1.0 - smoothstep(9.0, 15.0, ld));
  }
  g_fireLight = dm.g > 0.004 ? vec3(1.0, 0.55, 0.22) * (dm.g * dm.g * 2.2 * night) * (1.0 - smoothstep(2.5, 7.0, abs(wp.y - (dm.b * 1000.0 - 100.0)))) : vec3(0.0);
  return horizonShadow(wp) * mix(1.0, dm.r, farK);
}
vec3 lambert(vec3 albedo, vec3 n, float shadow){
  // sky light: darker under the canopy (forest interiors read dark against bright clearings), and slightly cool
  // where the sun does not reach, so sunlit patches look warm against blue-ish shade
  vec3 irr = mix(u_hemiGround.rgb, u_hemiSky.rgb, 0.5 * n.y + 0.5) * mix(0.12, 1.0, g_envVis * g_envVis);   // v0.9.92: deep forest shade much darker (was 0.3, linear): moody, only sun patches lit
  irr *= mix(vec3(0.66, 0.96, 0.5), vec3(1.0), g_envVis);   // ...and greener the deeper you go (light filtered through more leaves)   // under the canopy the light that reaches you came through leaves: green-tinted (v0.9.85: greener)
  irr *= mix(mix(vec3(0.86, 0.95, 1.12), vec3(0.94, 1.0, 1.0), u_forestIn), vec3(1.0), shadow);   // v1.2: open-country shade takes the sky's blue (as in a photo); in the woods it stays green-grey
  // v1.1.0: bounce light under the canopy: sun patches and sunlit leaves throw a warm green fill into the shade,
  // mostly onto trunk sides and the undersides of leaves (they face away from the sky light)
  // v1.1.2: only in the forest (u_forestIn), and never more than the sky fill: out in the open g_envVis is not
  // set up for every shader (people, props), so this lit villagers bright orange
  irr += u_sunCol.rgb * vec3(0.55, 0.64, 0.33) * 0.06 * u_forestIn * clamp(1.0 - g_envVis, 0.0, 1.0) * smoothstep(0.0, 0.3, u_sunDir.y) * (0.65 - 0.35 * n.y);
  // v1.3.34 open-ground bounce: sunlit earth throws a faint warm fill up onto downward / sideways faces (eaves,
  // jaw lines, animal bellies, rock overhangs), so shade outdoors is not flat sky-blue. Off in the forest (above).
  irr += u_sunCol.rgb * vec3(0.52, 0.46, 0.36) * 0.05 * (1.0 - u_forestIn) * smoothstep(0.05, 0.4, u_sunDir.y) * clamp(0.5 - 0.5 * n.y, 0.0, 1.0);
  irr += g_fireLight;
  irr += g_lanternC * (0.3 + 0.7 * max(dot(n, g_lanternL), 0.0));
#if !defined(CAPTURE)
  shadow *= canopyDapple(g_wpos, g_envVis);
#endif
  vec3 sunC = mix(u_sunCol.rgb, vec3(dot(u_sunCol.rgb, vec3(0.3333))), 0.2);   // v0.9.89: whiter sunlight
  sunC *= mix(vec3(1.12, 1.0, 0.8), vec3(1.0), smoothstep(0.08, 0.35, u_sunDir.y));   // v1.2: golden low sun on bark and grass
#if !defined(CAPTURE)
  sunC *= mix(vec3(1.0), vec3(1.25, 1.06, 0.78), g_dapCover);   // v0.9.92: sun patches on the forest floor are warm (light filtered through leaves)
#endif
  irr += sunC * max(dot(n, u_sunDir.xyz), 0.0) * shadow;
  return albedo * irr * (1.0 / PI);
}
vec3 outColor(vec3 lit){
  vec3 a = aces(lit * (u_exposure > 0.0 ? u_exposure : 1.0));
  {  // v0.9.85 grade: a little less contrast, soft highlights, muted blues (film-like, not "game green")
    a = a * 0.94 + 0.01;
    a -= max(a - 0.78, 0.0) * 0.35;
    float L = dot(a, vec3(0.2126, 0.7152, 0.0722));
    float blue = smoothstep(0.0, 0.12, a.b - max(a.r, a.g));
    a = mix(a, vec3(L), blue * 0.4);   // v0.9.89: paler, hazier sky (was 0.25)
    // v0.9.89 palette: greens and yellow-greens muted and deeper (no lime grass), as in a real summer forest
    float grn = smoothstep(0.0, 0.08, a.g - a.b) * smoothstep(-0.05, 0.05, a.g - a.r * 0.9);
    a = mix(a, vec3(L), grn * 0.22);
    a *= mix(1.0, 0.86, grn);
    a.r = mix(a.r, a.r * 0.9, grn * smoothstep(0.0, 0.1, a.r - a.b));   // take the yellow out of sunlit grass
  }
#if 0  // colour grade removed: ungraded tone mapping reads more natural
  // cinematic grade: richer colour, warm highlights / cool shadows at low sun
  float L = dot(a, vec3(0.2126, 0.7152, 0.0722));
  a = max(mix(vec3(L), a, 1.12), 0.0);
  float gold = (1.0 - smoothstep(0.08, 0.5, u_sunDir.y)) * smoothstep(0.05, 0.3, u_daylight);
  a *= mix(vec3(1.0), mix(vec3(0.94, 0.98, 1.06), vec3(1.07, 1.0, 0.9), smoothstep(0.1, 0.6, L)), gold);
  // time-of-day grade: golden hour warmth, blue dusk/night, gently lifted shadows
  float dusk = 1.0 - smoothstep(0.05, 0.35, u_daylight);
  a = mix(a, a * vec3(0.95, 0.98, 1.05), dusk * 0.5);  // slight cool tint at dusk/night only
#endif
  return linearToSrgb(a);
}
// aerial perspective: bright, light-scattering haze that builds steadily with distance and pools in the valleys,
// so ridges stack up in paler layers instead of the whole valley reading at the same flat saturation
float fogObjectBase(vec3 wp, float depth);
float hazeAmt(vec3 wp, float depth){
  // Regional forest haze (baked density map): thick in forests, wet lowlands and foggy patches (~96% at 200 m),
  // thin over open high ground so mountain views stay clear. Points well above the player keep a faint silhouette.
  vec4 em = envAt(mix(u_camPos.xz, wp.xz, 0.35));
  float dy = wp.y - u_camPos.y;
  // open ground keeps at least half the forest haze while you stand at valley / hillside level; from real heights
  // (summit temples, high trails above ~110 m) the clear-air views stay as they were
  em.r = max(em.r, 0.2 * (1.0 - smoothstep(70.0, 110.0, u_camPos.y)));   // v1.2: clearer open-country air (was 0.5)
  float dens = 0.0135 * em.r * mix(1.0, 0.55, smoothstep(10.0, 160.0, dy)) * mix(1.6, 1.0, u_daylight);
  // looking down from high ground (summits, the temple): most of the sight line runs through the clear air above the
  // valley haze, so the haze thins with how far the eye is above the point
  dens /= 1.0 + max(-dy - 15.0, 0.0) / 45.0;  // night keeps its haze (moonlit mist) like the evening
  float cap = mix(0.975, 0.82, smoothstep(40.0, 260.0, dy));
  // v1.2: the regional haze is local air (the woods and valley you stand in): past ~250 m it builds four times slower and
  // the long-distance part is left to farAir(), so far country stays visible as blue layers instead of a haze wall
  float hd = min(depth, 250.0) + max(depth - 250.0, 0.0) * 0.25;
  float haze = min(1.0 - exp(-hd * dens), cap * mix(1.0, 0.45, smoothstep(250.0, 900.0, depth))) * smoothstep(1.5, 12.0, depth);
  // ground mist: a low layer hugging marshes, river banks and lake shores, heaviest at dawn, dusk and night
  vec4 ew = envAt(wp.xz);
  float m = max(ew.g, em.g * 0.7);
  if (m > 0.01) {
    float above = max(wp.y - envGround(ew), 0.0);
    float tw = 1.0 - smoothstep(0.35, 0.9, u_daylight);
    float drift = 0.55 + 0.45 * vnoise(wp.xz * 0.035 + u_windDir * (u_clock * 0.04));
    float mist = m * exp(-above / 2.4) * drift * (1.0 - exp(-depth * 0.05)) * mix(0.5, 0.95, max(tw, u_rain));
    haze = 1.0 - (1.0 - haze) * (1.0 - mist);
  }
  float tw2 = 1.0 - smoothstep(0.35, 0.85, u_daylight);
  if (max(tw2, u_rain) > 0.0) {  // v1.1.0: valley fog pools in the low ground at dawn and dusk (and in rain): you look down onto a layer of it
    // (v1.2 perf: skipped entirely in dry daylight, where it is exactly zero; saves a noise fetch per pixel)
    float pool = exp(-max(wp.y - 14.0, 0.0) / 9.0) * (0.75 + 0.25 * vnoise(wp.xz * 0.012 + u_windDir * (u_clock * 0.01)));
    float vf = pool * max(tw2, 0.6 * u_rain) * 0.45 * (1.0 - exp(-depth * 0.012)) * smoothstep(20.0, 80.0, depth);
    haze = 1.0 - (1.0 - haze) * (1.0 - vf);
  }
  return haze;
}
float fogObject(vec3 wp, float depth){
  return max(fogObjectBase(wp, depth), hazeAmt(wp, depth));
}
float fogObjectBase(vec3 wp, float depth){
  float r = smoothstep(3.0, 45.0, abs(wp.y - u_camPos.y));
  float alt = clamp(u_camPos.y / 50.0, 0.0, 5.0);
  // valley mist: starts close and thickens steadily (sqrt ramp: visible within a few tens of metres, not only at
  // the far end); standing higher only thins it a little, so it still reads from hillsides and the village
  float fn = mix(u_fogNear * (1.0 + alt * 0.3), u_fogNear * 3.0 * (1.0 + alt * 0.3), r);
  float ff = mix(u_fogFar * (1.0 + alt * 0.4), 2200.0, r * r);
  float x = clamp((depth - fn) / max(ff - fn, 1.0), 0.0, 1.0);
  return sqrt(x) * (2.0 - sqrt(x)) * 0.92;
}
// v1.3.27: lamp glow in the night air. Six samples of the baked lamp-light map (envmap detail map g = light, b = light
// height) along the line of sight from the eye, out to 36 m: warm light scattered by the air builds up around every
// lamp, lantern and hearth and shows as a soft halo, stronger in rain. Night only (zero cost by day: early return).
vec3 lampHaze(vec3 wp){
  float night = 1.0 - smoothstep(0.3, 0.55, u_daylight);
  if (night < 0.01) return vec3(0.0);
  vec3 d = wp - u_camPos;
  float L = min(length(d), 36.0);
  vec3 dir = d / max(length(d), 1e-3);
  float j = fract(sin(dot(wp.xz + wp.y, vec2(12.9898, 78.233))) * 43758.5453);   // per-pixel jitter: no banding
  float acc = 0.0;
  for (int i = 0; i < 6; i++) {
    vec3 q = u_camPos + dir * ((float(i) + j) / 6.0 * L);
    vec4 dm = textureLod(u_detailMap, envUV(q.xz), 0.0);
    float lh = dm.b * 1000.0 - 100.0;
    acc += dm.g * dm.g * (1.0 - smoothstep(1.5, 4.5, abs(q.y - lh - 1.6)));   // the air around the lamp, not under the ground
  }
  // v1.3.28: saturating and much weaker (v1.3.27 added it linearly: in a village of 40 lit houses the haze summed up
  // to a white-orange wall). Now a single lamp gives a faint halo and a whole lit street tops out at a soft glow
  float amt = acc * (L / 6.0);
  return vec3(1.0, 0.58, 0.26) * (1.0 - exp(-amt * 0.03)) * 0.09 * night * (1.0 + 0.5 * u_rain);
}
vec3 fogTint(vec3 wp){
  // aerial perspective: haze brightens and warms toward the sun
  vec3 v = normalize(wp - u_camPos);
  float s = max(dot(v, u_sunDir.xyz), 0.0);
  // forward (Mie) scattering: a bright, sun-coloured glow fills the haze looking toward the sun, broad and soft
  float k = (pow(s, 6.0) * 0.9 + pow(s, 2.0) * 0.2) * smoothstep(-0.04, 0.18, u_sunDir.y);
  k *= 1.0 - 0.6 * u_forestIn;   // v0.9.94: inside the woods the canopy blocks most of the sun: no white glow filling the haze
  vec3 warm = min(u_fogCol.rgb * vec3(1.3, 1.16, 0.9) + vec3(0.06, 0.04, 0.0) + u_sunCol.rgb * 0.03, vec3(0.82));   // capped below white
  // far layers go cooler and bluer: depth between mountain ridges
  float far = smoothstep(40.0, 420.0, distance(wp, u_camPos)) * smoothstep(0.08, 0.4, u_daylight);
  // v1.2: far air is the blue of the sky near the horizon, a mid tone: ridges stack up in bluer, paler layers
  // instead of dissolving into a bright cyan-white glow
  vec3 farC = mix(u_fogCol.rgb * vec3(0.6, 0.8, 1.08), vec3(0.45, 0.58, 0.76), 0.5);
  vec3 base = mix(u_fogCol.rgb, farC, far);
  base = mix(base, min(base * 1.12 + vec3(0.025), vec3(1.0)), u_daylight * (1.0 - far));  // near daylight haze is luminous, not grey
  base = mix(base, vec3(dot(base, vec3(0.3, 0.59, 0.11))) * vec3(1.07, 1.05, 0.98) + vec3(0.03), 0.16 * u_daylight * (1.0 - far));  // near haze is soft sunlit white, distant layers stay blue
  base = mix(base, base * vec3(0.78, 0.95, 0.74) + vec3(0.0, 0.012, 0.0), u_forestIn * 0.7 * (1.0 - far));   // v0.9.88: haze between the trees is green-grey
  return mix(base, warm, k);
}
float valleyMist(vec3 wp, float depth){
  // dawn/dusk mist pooled in the valleys, visible from high viewpoints
  float tw = smoothstep(0.02, 0.3, u_daylight) * (1.0 - smoothstep(0.5, 0.95, u_daylight));
  tw = max(tw, (1.0 - smoothstep(0.0, 0.3, u_daylight)) * 0.85);  // night: moonlit mist lies in the valleys too
  float low = 1.0 - smoothstep(2.0, 26.0, wp.y);
  float view = smoothstep(18.0, 60.0, u_camPos.y - wp.y + 10.0);
  return tw * low * view * smoothstep(50.0, 320.0, depth) * 0.7;
}
// v1.2 aerial perspective: air thins with height (scale height 280 m), so a ray's haze is its length times the mean
// air density along it. Distant ridges fade evenly from foot to summit (no glowing band with crisp peaks floating on it)
float farAir(vec3 wp, float depth){
  const float H = 280.0;
  float y0 = max(u_camPos.y, 0.0), y1 = max(wp.y, 0.0), dy = y1 - y0;
  float rho = abs(dy) > 2.0 ? (exp(-y0 / H) - exp(-y1 / H)) * H / dy : exp(-y0 / H);
  return (1.0 - exp(-depth * 0.00062 * max(rho, 0.0))) * smoothstep(120.0, 420.0, depth) * 0.9;
}
float fogGround(vec3 wp, float depth){
  float r = smoothstep(3.0, 45.0, abs(wp.y - u_camPos.y));
  float alt = clamp(u_camPos.y / 50.0, 0.0, 5.0);
  float nf = smoothstep(u_fogNear * (1.0 + alt), u_fogFar * (1.0 + alt * 1.5), depth) * mix(0.55, 0.22, r);
  float layer = smoothstep(140.0, 950.0, depth) * (1.0 - smoothstep(25.0, 170.0, wp.y)) * 0.2;  // haze pooled low between ridges
  float vf = 0.0;
  if (u_volFog > 0.5) {
    // volumetric fog: drifting banks lying low over the ground around you, thicker at dawn, dusk and in rain.
    // Lit by fogTint (sun glow toward the sun) and the fire / lantern halos, so light visibly fills it
    float feet = u_camPos.y - 1.7;
    float low = 1.0 - smoothstep(-6.0, 9.0, wp.y - feet);
    if (low > 0.0) {   // v1.2 perf: the two noise fetches only where the bank can show (it is zero above it)
    vec2 dq = wp.xz * 0.035 + u_windDir * u_clock * 0.25;
    float bank = smoothstep(0.3, 0.75, vnoise(dq) * 0.65 + vnoise(dq * 2.7 + 5.1) * 0.35);
    float tod = mix(0.45, 1.0, 1.0 - smoothstep(0.35, 0.8, u_daylight)) + u_rain * 0.6;
    vf = low * bank * tod * smoothstep(3.0, 70.0, depth) * 0.42;
    }
  }
  // v0.9.88: in the woods, a soft haze hangs between the trunks: near trees crisp, the ones behind them fade into depth
  float fh = u_forestIn * u_daylight * smoothstep(6.0, 70.0, depth) * 0.38;
  return max(max(max(max(max(max(nf, farAir(wp, depth)), valleyMist(wp, depth)), layer), hazeAmt(wp, depth)), vf), fh);
}
uniform sampler2DShadow u_shadowMap;
uniform sampler2DShadow u_shadowPrev;
uniform sampler2D u_shadowRaw;   // v1.3.29: the current shadow map as plain depths (PCSS blocker search)
bool g_shRaw = true;             // the tap reads the current map (the raw view matches it)
float shadowTapK(sampler2DShadow m, mat4 M, vec3 wp, vec3 n, float dc, bool leaf){
  vec4 sp = M * vec4(wp + n * 0.06, 1.0);
  vec3 c = sp.xyz * 0.5 + 0.5;
  if (c.x <= 0.0 || c.x >= 1.0 || c.y <= 0.0 || c.y >= 1.0 || c.z >= 1.0) return 1.0;
  float t = u_shadowTexel;
  float z = c.z - 0.0006;
  float s;
  if (leaf && dc > 10.0) {
    s = texture(m, vec3(c.xy, z));  // leaves past 10 m: one tap - the cards break the shadow up anyway
  } else if (leaf) {
    // leaves: 4 taps (rotated grid) - leaf shadows are broken up by the cards themselves, 8 taps look the same
    s = (texture(m, vec3(c.xy + vec2(-0.85, -0.3) * t * 1.6, z)) + texture(m, vec3(c.xy + vec2(0.85, 0.3) * t * 1.6, z))
       + texture(m, vec3(c.xy + vec2(-0.3, 0.85) * t * 1.6, z)) + texture(m, vec3(c.xy + vec2(0.3, -0.85) * t * 1.6, z))) * 0.25;
  } else if (dc > 35.0) {
    s = texture(m, vec3(c.xy, z));  // past 35 m: one hardware-filtered tap (shadow detail is sub-pixel there)
  } else if (dc > 12.0) {
    // ground and trunks past 12 m: 4 taps instead of 8 (the softening is below a pixel there)
    s = (texture(m, vec3(c.xy + vec2(-0.85, -0.3) * t * 1.6, z)) + texture(m, vec3(c.xy + vec2(0.85, 0.3) * t * 1.6, z))
       + texture(m, vec3(c.xy + vec2(-0.3, 0.85) * t * 1.6, z)) + texture(m, vec3(c.xy + vec2(0.3, -0.85) * t * 1.6, z))) * 0.25;
  } else {
    const vec2 D[8] = vec2[8](vec2(-0.94, -0.34), vec2(0.94, 0.34), vec2(-0.34, 0.94), vec2(0.34, -0.94),
                              vec2(-0.6, 0.55), vec2(0.6, -0.55), vec2(0.15, 0.25), vec2(-0.2, -0.15));
    // v1.3.29: PCSS (contact-hardening soft shadows): look for the casters above this point; the further they are
    // (a canopy 10 m up vs a fence post at its foot), the wider the filter. Shadows stay sharp where an object meets
    // the ground and soften with distance from it. Only the current map has a raw view; the cross-fade one stays plain.
    float pen = 1.6;
    if (g_shRaw) {
      float bs = 0.0, bn = 0.0;
      for (int i = 0; i < 6; i++) { float d = textureLod(u_shadowRaw, c.xy + D[i] * t * 5.0, 0.0).r; if (d < z) { bs += d; bn += 1.0; } }
      if (bn > 0.0) pen = clamp((z - bs / bn) * 420.0, 1.0, 6.0) * 1.6;
    }
    s = 0.0;
    for (int i = 0; i < 8; i++) s += texture(m, vec3(c.xy + D[i] * t * pen, z));
    s *= 0.125;
  }
  vec2 e = abs(c.xy - 0.5) * 2.0;
  return mix(s, 1.0, smoothstep(0.82, 1.0, max(e.x, e.y)));
}
float shadowTap(sampler2DShadow m, mat4 M, vec3 wp, vec3 n, float dc){ return shadowTapK(m, M, wp, n, dc, false); }
float shadowMapK(vec3 wp, vec3 n, bool leaf){
  if (u_shadowOn < 0.01) return 1.0;
  float dc = distance(wp, u_camPos);
  float s = shadowTapK(u_shadowMap, u_shadowMat, wp, n, dc, leaf);
  // crossfade from the previous shadow map so shadows glide as the sun moves instead of stepping
  if (u_shadowMix.x < 0.999 && dc < 40.0) { g_shRaw = false; s = mix(shadowTapK(u_shadowPrev, u_shadowMatPrev, wp, n, dc, leaf), s, u_shadowMix.x); g_shRaw = true; }  // far away the step is invisible: skip the second map
  return mix(1.0, s, u_shadowOn);
}
float shadowAtK(vec3 wp, vec3 n, bool leaf){ return envLight(wp) * shadowMapK(wp, n, leaf); }
float shadowAt(vec3 wp, vec3 n){ return shadowAtK(wp, n, false); }
// drifting cloud shadows: applied only to the ground and far forest (one noise tap), not per leaf or grass blade
float cloudShade(vec3 wp){
  vec2 cq = wp.xz * 0.0035 + u_windDir * (u_windT * 0.012);
  cq = wp.xz * 0.0022 + u_windDir * (u_windT * 0.012);   // v1.2: bigger, deeper cloud shadows sweeping the valley
  return 1.0 - 0.55 * smoothstep(0.52, 0.72, vnoise(cq)) * smoothstep(0.2, 0.5, u_daylight);
}
)";

static const char* OBJECT_VS = R"(
invariant gl_Position;
#ifdef FUR
out vec3 v_opos;
#endif
in vec3 a_pos;
in vec4 a_col;
#if defined(VF_SMOOTH) || defined(VF_GLB)
in vec4 a_nrm;
#endif
#ifdef VF_GLB
in vec2 a_uv;
#if defined(K_LEAF) && defined(VF_GLB)
in vec4 a_extra;   // leaf card centre (xyz) and importance rank (w; -1 = none)
uniform float u_cardBias;
#endif
out vec2 v_uv;
#endif
#if defined(INST_LITE)
in vec4 a_i0;
in float a_i1;
uniform float u_instVar;   // v0.9.98: per-instance variation (0 = off)
uniform vec4 u_push[4];    // v1.3.22: player trail (xz, radius, strength): undergrowth bends away as you walk through
#elif defined(INST_FULL)
in vec4 a_i0;
in vec4 a_i1;
in vec4 a_i2;
in vec4 a_itint;
#endif
uniform mat4 u_model;
uniform vec4 u_tint;
uniform vec2 u_fade;
uniform vec2 u_fadeIn;
uniform float u_packed;
out float v_fade;
out float v_cardless;   // leaf mesh without per-card data (LOD / impostor capture meshes)
out float v_fadeIn;
out vec3 v_wpos;
out vec4 v_col;
out vec3 v_nrm;
out float v_seed;
out float v_depth;
out float v_ao;
#if defined(CUTOUT) && !defined(CAPTURE) && !defined(SHADOW_PASS)
out float v_thru;
#endif
#ifdef VELOCITY
out vec3 v_vc, v_vp;  // clip x,y,w now and last frame (un-jittered)
#endif
#ifdef WIND
// v1.3.29: tree wind in three layers, after Unity's Book of the Dead foliage wind:
//  1 trunk: the whole tree bends downwind with height squared (in windAt), and the crown now also drops a little as it
//    bends (trunkDrop) so the trunk keeps its length instead of shearing sideways;
//  2 branches: everything away from the trunk axis bobs and swings on its own phase (one phase per branch, from the
//    direction and height it grows at), more the further out along the branch; bark and leaves share this exactly, so
//    leaves stay on their twigs;
//  3 leaves: the existing per-card flutter on top.
vec3 treeBranchWind(vec3 p, vec3 wd, float gust, float T_, vec2 seed){
  float r = length(p.xz);
  float out_ = smoothstep(0.4, 3.5, r);
  if (out_ < 0.001) return p;
  // v1.3.34: the phase must vary smoothly with position. It was hashed per (angle, height) block, so two vertices of one
  // branch on either side of a block edge moved apart and the branch tore into floating black sticks
  float ph = p.x * 0.9 + p.z * 0.7 + p.y * 0.45 + seed.x * 0.37;
  float a = out_ * min(r, 5.0) * 0.022 * (0.35 + gust);
  float bob = sin(T_ * 1.9 + ph) + 0.4 * sin(T_ * 3.7 + ph * 1.7);
  p.y += bob * a;                                                                  // branch tip bobs up and down
  p += wd * (sin(T_ * 1.3 + ph * 0.7) * 0.6 + 0.4) * a * 0.8;                      // and swings with the wind
  return p;
}
float trunkDrop(float h, float gust, float sw, float lean){
  float d = (0.2 + sw) * 1.1 * gust * h * h + lean * 1.4 * h * h;                 // sideways bend at this height (model units)
  return d * d / max(h * 12.0 * 2.0, 1.0);                                         // circle-arc drop: crown sinks as the trunk bends
}
// wind sway of one vertex at wind-clock T (run twice for motion vectors: now and last frame)
vec3 windAt(vec3 p, mat4 M, float T_){
  vec3 sO = M[3].xyz;
  vec2 sWo = sO.xz;
  vec3 sWd = transpose(mat3(M)) * vec3(u_windDir.x, 0.0, u_windDir.y) / max(1e-4, dot(M[0].xyz, M[0].xyz));
  // v1.1.0: gusts travel across the land as waves along the wind (grass and canopy bow in moving bands)
  float gAlong = dot(sWo, u_windDir), gAcross = dot(sWo, vec2(-u_windDir.y, u_windDir.x));
  float gw = 0.5 + 0.5 * sin(gAlong * 0.055 - T_ * 1.5 + 2.0 * sin(gAcross * 0.021 + T_ * 0.13));
  gw *= 0.55 + 0.45 * sin(gAlong * 0.013 - T_ * 0.35 + gAcross * 0.009);
  float sGust = u_windS * (0.45 + 0.95 * gw * gw);
  float sSw = 0.55 + 0.45 * sin(T_ * 1.4 + sWo.x * 0.11 + sWo.y * 0.09);
  // v1.1.10: storms bend whole trees: in strong wind the trunk leans downwind and rocks in slow heavy beats
  float stK = smoothstep(0.95, 1.8, u_windS);
  float stLean = stK * (0.9 + 0.6 * gw + 0.35 * sin(T_ * 0.85 + sWo.x * 0.05 + sWo.y * 0.04));
#if defined(K_GRASS)
  { float b = min(p.y * p.y * 4.0, 1.4);
    p += sWd * ((0.25 + sSw) * 0.32 * sGust * b) + vec3(sin(T_ * 2.2 + sWo.x * 0.8 + a_pos.x * 4.0), 0.0, cos(T_ * 1.9 + sWo.y * 0.8)) * 0.04 * sGust * b; }   // v1.3.4: calmer flutter
#elif defined(K_PLANT)
  { float h = clamp(p.y, 0.0, 2.5); float b = h * h * 0.18;
    p += sWd * ((0.2 + sSw) * 0.45 * sGust * b) + vec3(sin(T_ * 1.8 + a_pos.x * 1.2 + sWo.x), 0.0, cos(T_ * 1.6 + a_pos.z * 1.2 + sWo.y)) * 0.035 * sGust * h; }
#elif defined(K_FLOWER)
  { float h = clamp(p.y, 0.0, 1.5); p += sWd * ((0.2 + sSw) * 0.3 * sGust * h * h) + vec3(sin(T_ * 2.3 + sWo.x * 2.0), 0.0, cos(T_ * 2.0 + sWo.y * 2.0)) * 0.025 * sGust * h; }
#elif defined(K_BARK)
  { float h = max(p.y, 0.0) / 12.0; p = treeBranchWind(p, sWd, sGust, T_, sWo); p += sWd * ((0.2 + sSw) * 1.1 * sGust * h * h + stLean * 1.4 * h * h); p.y -= trunkDrop(h, sGust, sSw, stLean); }
#elif defined(K_LEAF)
  { float h = max(p.y, 0.0) / 12.0;
#ifdef VF_GLB
    // the free end of each leaf cluster flutters on its own (tip = top of the card)
    { float tip = clamp(1.0 - a_uv.y, 0.0, 1.0); float ph = T_ * 4.2 + dot(a_pos, vec3(1.6, 1.2, 1.4)) + sWo.x;
      p += vec3(sin(ph), 0.6 * sin(ph * 1.3 + 1.1), cos(ph * 0.9 + 0.7)) * 0.05 * (0.35 + sGust) * tip * tip; }
#endif
    p = treeBranchWind(p, sWd, sGust, T_, sWo);
    p += sWd * ((0.2 + sSw) * 1.1 * sGust * h * h + stLean * 1.4 * h * h)
      + vec3(sin(T_ * 2.9 + a_pos.x * 0.9 + sWo.x), sin(T_ * 3.4 + a_pos.y * 1.2) * 0.5, cos(T_ * 2.6 + a_pos.z * 1.0 + sWo.y)) * 0.06 * sGust * clamp(h * 1.5, 0.3, 1.5);
    p.y -= trunkDrop(h, sGust, sSw, stLean); }
#elif defined(K_PINE)
  { float h = max(p.y, 0.0) / 12.0; p += sWd * ((0.2 + sSw) * 0.9 * sGust * h * h + stLean * 1.4 * h * h)
      + vec3(sin(T_ * 2.5 + a_pos.y * 1.0 + sWo.x), 0.0, cos(T_ * 2.2 + a_pos.y * 0.9 + sWo.y)) * 0.04 * sGust * clamp(h * 1.5, 0.0, 1.2); }
#elif defined(K_BUILD)
  { float wv = a_col.a < 0.999 ? a_col.a * (255.0 / 254.0) : 0.0;
    if (wv > 0.001) {
      float ph = T_ * 3.6 + a_pos.x * 1.2 + a_pos.z * 1.2 + a_pos.y * 0.8 + sWo.x * 0.3;
      vec3 fl = vec3(sin(ph), 0.35 * sin(ph * 0.8 + 1.7), cos(ph * 1.1 + 0.6));
      p += wv * (0.4 + sGust) * (sWd * 0.45 + fl * 0.16);
    } }
#endif
  return p;
}
#endif
vec3 seasonShape(vec3 p){
#if defined(K_GRASS)
  p.y *= 1.0 - 0.6 * u_snow;
#elif defined(K_PLANT)
  p.y *= 1.0 - 0.45 * u_snow;
#elif defined(K_FLOWER)
  p *= max(0.0, 1.0 - 1.15 * u_snow - 0.6 * u_autumn);
#elif defined(K_MUSH)
  p *= max(0.0, 1.0 - u_snow);
#endif
  return p;
}
void main(){
  vec3 p = a_pos;
  v_cardless = 1.0;
#if defined(K_LEAF) && defined(VF_GLB)
  if (a_extra.w >= 0.0) {
    v_cardless = 0.0;
    // continuous crown detail (see buildCardStream): by on-screen size, the least important leaf cards shrink to
    // nothing with distance and the rest grow to keep the crown as full. No model swap, leaves grow in as you approach
#if defined(INST_LITE)
    vec3 io = a_i0.xyz;
#elif defined(INST_FULL)
    vec3 io = vec3(a_i0.w, a_i1.w, a_i2.w);
#else
    vec3 io = u_model[3].xyz;
#endif
    // u_cardBias: in dense stands while moving, the thinning starts a little closer (outline cards are kept)
    float dE = distance(io.xz, u_camPos.xz) * 1.732 / clamp(u_proj[1][1], 0.6, 6.0) * (1.0 + u_cardBias);
    float keep = mix(1.0, 0.28, pow(clamp((dE - 6.0) / 44.0, 0.0, 1.0), 0.75));   // 0.9.59: thins a little sooner (fewer, larger cards at 30-50 m)
    float cs = smoothstep(a_extra.w - 0.05, a_extra.w + 0.05, keep * 1.06);
    p = a_extra.xyz + (p - a_extra.xyz) * (cs * min(1.7, inversesqrt(keep)));
#if defined(K_LEAF)
    // late autumn into winter: whole leaf clusters drop off one by one (hash of each card's centre), so a tree thins
    // to a sparse crown and then to bare branches, with no holes punched through the leaves that remain
    if (u_bare > 0.01) {
      float h = fract(sin(dot(a_extra.xyz, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
      if (h < u_bare * 1.08) p = a_extra.xyz;
    }
#endif
  }
#endif
  vec3 n = vec3(0.0, 1.0, 0.0);
v_ao = 1.0;
#if defined(VF_SMOOTH) || defined(VF_GLB)
  n = a_nrm.xyz;
  v_ao = 1.0 - max(a_nrm.w, 0.0);  // baked ambient occlusion (bakeao.cpp)
#endif
  mat4 M;
#if defined(INST_LITE)
  float cy = cos(a_i1), sy = sin(a_i1), s = a_i0.w;
  M = mat4(vec4(cy * s, 0.0, -sy * s, 0.0), vec4(0.0, s, 0.0, 0.0), vec4(sy * s, 0.0, cy * s, 0.0), vec4(a_i0.xyz, 1.0));
#elif defined(INST_FULL)
  M = mat4(vec4(a_i0.x, a_i1.x, a_i2.x, 0.0), vec4(a_i0.y, a_i1.y, a_i2.y, 0.0), vec4(a_i0.z, a_i1.z, a_i2.z, 0.0), vec4(a_i0.w, a_i1.w, a_i2.w, 1.0));
#else
  M = mat4(1.0);
#endif
  M = u_model * M;
  vec3 sO = M[3].xyz;
#if defined(INST_LITE)
  vec4 iv = vec4(0.0);
  if (u_instVar > 0.0) {   // v0.9.98: no two plants/rocks alike: own height, width, depth, lean and colour per instance
    iv = fract(sin(vec4(dot(sO.xz, vec2(12.99, 78.23)), dot(sO.xz, vec2(39.35, 11.13)), dot(sO.xz, vec2(73.17, 52.71)), dot(sO.xz, vec2(27.61, 91.37)))) * 43758.55);
    float k = u_instVar;
    p.y *= 1.0 + k * (iv.x - 0.5) * 0.4;
    p.x *= 1.0 + k * (iv.y - 0.5) * 0.34;
    p.z *= 1.0 + k * (iv.z - 0.5) * 0.34;
    p.xz += (iv.zw - 0.5) * 0.18 * k * max(p.y, 0.0);
  }
#endif
  v_fade = u_fade.y > 0.0 ? 1.0 - smoothstep(mix(u_fade.x, u_fade.y, 0.5), u_fade.y, distance(sO.xz, u_camPos.xz)) : 1.0;
  v_fadeIn = u_fadeIn.y > 0.0 ? smoothstep(u_fadeIn.x, mix(u_fadeIn.x, u_fadeIn.y, 0.5), distance(sO.xz, u_camPos.xz)) : 1.0;
#if defined(INST_LITE)
  // v1.3.2: undergrowth thinned out with distance now shrinks into the ground instead of dissolving: the dissolve
  // took out random bits of each plant, so a plant parked in the thinning band (always some, at lower detail) lost
  // its stems and showed as dark leaf clusters floating above the grass
  if (u_packed > 0.5) { float pf = 1.0 - floor(a_i1 / 6.2831853) / 15.0; p *= pf * pf * (3.0 - 2.0 * pf); }
#endif
#ifdef WIND
  vec3 pW0 = p;
  p = windAt(pW0, M, u_windT);
#endif
  p = seasonShape(p);
#ifdef VELOCITY
#ifdef WIND
  vec3 pPrevL = seasonShape(windAt(pW0, M, u_taa.x));
#else
  vec3 pPrevL = p;
#endif
#endif
  vec4 wp = M * vec4(p, 1.0);
#if defined(INST_LITE)
  // v1.3.22: walking through undergrowth bends it. Each plant leans away from the player (decided per plant, so it bends
  // as a whole instead of shearing); the lean grows with height along an arc (the top swings out and drops), and the
  // trail of where the player was a moment ago lets plants spring back over about half a second.
  if (u_instVar > 0.9) {
    vec2 off = vec2(0.0);
    for (int i = 0; i < 4; i++) {
      if (u_push[i].w <= 0.0) continue;
      vec2 aw = sO.xz - u_push[i].xy;
      float ad = length(aw), R = u_push[i].z + 0.3 * a_i0.w;
      if (ad < R) { float k = 1.0 - ad / R; off += aw / max(ad, 0.08) * k * k * (3.0 - 2.0 * k) * u_push[i].w; }
    }
    float L = length(off);
    if (L > 0.001) {
      float hgt = max(wp.y - sO.y, 0.0);
      float sw = min(L, 1.0) * min(0.55 * pow(hgt, 1.3), 0.62 * hgt);   // sideways swing of this vertex
      wp.xz += off / L * sw;
      wp.y -= hgt - sqrt(max(hgt * hgt - sw * sw, 0.0));                  // keeps the stem length: the top drops
    }
  }
#endif
  v_wpos = wp.xyz;
#ifdef VELOCITY
  v_vc = (u_vpNoJit * wp).xyw;
  v_vp = (u_prevVP * (M * vec4(pPrevL, 1.0))).xyw;
#endif
#if defined(CUTOUT) && !defined(CAPTURE) && !defined(SHADOW_PASS)
  // leaf backlight term per vertex (smooth across a card anyway): saves a normalize + pow per leaf pixel
  v_thru = pow(max(dot(-normalize(u_camPos - wp.xyz), u_sunDir.xyz), 0.0), 4.0) * smoothstep(-0.02, 0.15, u_sunDir.y);
#endif
#ifdef FUR
  v_opos = a_pos;
#endif
  v_nrm = normalize(mat3(M) * n);
  v_seed = fract(floor(sO.x * 2.0) * 0.6180339 + floor(sO.z * 2.0) * 0.7548777);   // same per-tree key as the pictures and the far crowns (blossom trees match at every range)
  vec3 col = srgbToLinear(a_col.rgb) * u_tint.rgb;
#if defined(INST_LITE)
  if (u_instVar > 0.0) col *= (0.84 + 0.3 * iv.w) * vec3(1.0 + 0.16 * u_instVar * (iv.x - 0.5), 1.0, 1.0 - 0.22 * u_instVar * (iv.y - 0.5));
#endif
#ifdef INST_FULL
#ifdef TINT_WHITE
  col *= mix(vec3(1.0), srgbToLinear(a_itint.rgb), step(2.97, a_col.r + a_col.g + a_col.b));
#else
  col *= srgbToLinear(a_itint.rgb);
#endif
#endif
#if (defined(K_BARK) || defined(K_ROCK) || defined(K_LEAF)) && !defined(CAPTURE)
  {  // v0.9.88 contact darkening where things meet the ground: trunk bases, rock feet, the dark heart of a bush
    float hy = (M * vec4(a_pos, 1.0)).y - sO.y;
#if defined(K_LEAF)
    col *= mix(0.5, 1.0, smoothstep(0.0, 0.7, hy));
#else
    col *= mix(0.38, 1.0, smoothstep(0.0, 1.5, hy));
#endif
  }
#endif
  v_col = vec4(col, a_col.a);
#ifdef VF_GLB
  v_uv = a_uv;
#endif
#ifdef SHADOW_PASS
  gl_Position = u_shadowMat * wp;
  v_depth = 0.0;
#else
  vec4 vp = u_view * wp;
  v_depth = -vp.z;
  gl_Position = u_proj * vp;
#endif
}
)";

static const char* SEASON_FRAG = R"(
float sHash(vec3 p){ return fract(sin(dot(p, vec3(12.9898, 78.233, 37.719))) * 43758.5453); }
const vec3 SNOWC = vec3(0.86, 0.9, 0.96);
#ifdef CAPTURE
#define SNOWK 0.45
#else
#define SNOWK 1.0
#endif
float g_outdoor = 1.0;   // 0 for indoor pieces (the cave): no snow settles on them
vec3 seasonColor(vec3 sc, vec3 wp, float ny, float seed){
  // seasons travel: autumn colour starts high and creeps down the slopes, spring green rises from the valley floor
  float lAut = clamp(u_autumn * 1.5 - (1.0 - smoothstep(20.0, 200.0, wp.y)) * 0.5, 0.0, 1.0);
  float lSpr = clamp(u_spring * 1.5 - smoothstep(10.0, 160.0, wp.y) * 0.5, 0.0, 1.0);
#if defined(K_LEAF)
  // every leaf cluster a slightly different green: fresh yellow-green to deep green, like real canopies
  float hv = fract(seed * 7.31 + floor(wp.y * 0.7) * 0.13);
  sc *= mix(vec3(0.86, 0.96, 0.82), vec3(1.16, 1.14, 0.78), hv) * mix(1.0, 1.08, u_daylight);
#ifndef CAPTURE
  sc *= mix(0.84, 1.14, seed) * vec3(1.0 + 0.14 * (fract(seed * 7.31) - 0.5), 1.0, 1.0 - 0.2 * (fract(seed * 3.17) - 0.5));   // v0.9.85: each tree its own green
#endif
  float sL = mix(0.85, clamp(dot(sc, vec3(0.3, 0.59, 0.11)) * 3.2, 0.35, 1.25), 0.75);
  float sNear = 1.0 - smoothstep(8.0, 20.0, distance(wp, u_camPos));   // per-tree season colours settle before the hand-over to pictures (22 m+)
#ifdef CAPTURE
  sNear = 0.0;   // pictures are seen 60 m+ away: use the far colouring (no blossom / red-leaf speckle baked into spring and summer pictures)
#endif
  vec3 sAu = mix(vec3(0.95, 0.33, 0.03), vec3(0.62, 0.06, 0.03), mix(0.5, smoothstep(0.35, 0.75, seed), sNear));
  sAu = mix(sAu, vec3(0.98, 0.62, 0.05), step(0.8, seed) * sNear * 0.8);
  sAu = mix(sAu, vec3(0.9, 0.45, 0.04), sHash(floor(wp * 1.3)) * 0.5 * sNear);
  sc = mix(sc, sAu * sL, clamp(lAut, 0.0, 1.0));
  sc = mix(sc, sc * vec3(0.9, 1.18, 0.82), lSpr);
#ifdef CAPTURE
  float bloom = 0.0;   // pictures are shared by every tree of a type: blossom is added per tree in the impostor shader
#else
  float bloom = step(0.72, seed) * 0.8;   // a blossoming tree stays pink at every distance (was faded out past 20 m)
#endif
  sc = mix(sc, vec3(0.98, 0.55, 0.7) * sL, lSpr * bloom);
  sc = mix(sc, sc * vec3(1.08, 1.0, 0.72), u_dry * 0.35);
  sc = mix(sc, vec3(sL * 0.5, sL * 0.4, sL * 0.33), u_snow * 0.55);
  sc = mix(sc, SNOWC, u_snow * SNOWK * (0.3 + 0.6 * smoothstep(0.1, 0.7, ny)));
#elif defined(K_PINE)
  sc = mix(sc, sc * vec3(0.85, 1.05, 0.95), lSpr * 0.5);
  sc = mix(sc, sc * vec3(0.8, 0.85, 0.9), u_snow * 0.5);
  sc = mix(sc, SNOWC, u_snow * SNOWK * (0.25 + 0.65 * smoothstep(0.05, 0.6, ny)));
#elif defined(K_PLANT)
  float sL = clamp(dot(sc, vec3(0.3, 0.59, 0.11)) * 3.0, 0.4, 1.2);
  vec3 sAu = mix(vec3(0.75, 0.38, 0.06), vec3(0.55, 0.16, 0.04), seed);
  // v1.1.10: only tree leaves turn in autumn: plants stay green (a little drier)
  sc = mix(sc, sc * vec3(1.03, 0.98, 0.86), lAut * 0.35);
  sc = mix(sc, sc * vec3(0.9, 1.2, 0.85), lSpr);
  sc = mix(sc, sc * vec3(1.15, 1.05, 0.7), u_dry * 0.4);
  // v1.3.11: snow sits in patches on the tops of plants: leaves stay green underneath (was 55-100% white: whole
  // ferns and nettles turned into white paper cut-outs)
  sc = mix(sc, sc * vec3(0.8, 0.85, 0.9), u_snow * 0.4);
  sc = mix(sc, SNOWC, u_snow * SNOWK * (0.04 + 0.25 * smoothstep(0.75, 0.98, ny) * (0.5 + 0.5 * fract(seed * 7.31))));
#elif defined(K_GRASS)
  float sL = clamp(dot(sc, vec3(0.3, 0.59, 0.11)) * 3.0, 0.45, 1.2);
  sc = mix(sc, sc * vec3(1.03, 0.98, 0.86), lAut * 0.3);   // v1.1.10: grass stays green in autumn
  sc = mix(sc, sc * vec3(0.92, 1.22, 0.85), lSpr);
  sc = mix(sc, sc * vec3(1.3, 1.08, 0.55), u_dry * 0.55);
  sc = mix(sc, SNOWC, u_snow * 0.85);
#elif defined(K_FLOWER)
  sc = mix(sc, sc * 1.25, lSpr);
  // v1.1.10: flowers keep their colour in autumn
#elif defined(K_BARK)
  sc = mix(sc, SNOWC, u_snow * smoothstep(0.45, 0.9, ny) * 0.9);
#elif defined(K_ROCK)
  sc = mix(sc, SNOWC, u_snow * smoothstep(0.35, 0.8, ny) * g_outdoor);
#elif defined(K_BUILD)
  sc = mix(sc, SNOWC, u_snow * smoothstep(0.55, 0.85, ny) * g_outdoor);
#endif
  return sc;
}
)";

static const char* OBJECT_FS = R"(
#if defined(K_ROCK) || defined(K_BARK)
uniform sampler2DArray u_ground;   // photo ground layers (unit 20): rocks blend into the soil at their foot
uniform sampler2D u_waterLv;       // v1.1.16: water surface map (unit 21): r = height, g = lake/river mask
#endif
in vec3 v_wpos;
in vec4 v_col;
in vec3 v_nrm;
in float v_seed;
in float v_depth;
in float v_ao;
#if defined(CUTOUT) && !defined(CAPTURE) && !defined(SHADOW_PASS)
in float v_thru;
#endif
#ifdef VF_GLB
in vec2 v_uv;
uniform sampler2D u_tex;
uniform int u_hasTex;
#endif
uniform vec4 u_emissive;
uniform float u_alpha;
uniform float u_recv;
uniform int u_dbg;
uniform int u_tier;
#ifdef FUR
in vec3 v_opos;
#endif
in float v_fade;
in float v_cardless;
in float v_fadeIn;
#ifdef CAPTURE
layout(location = 0) out vec4 fragColor;
layout(location = 1) out vec4 fragNormal;
uniform float u_octCap;
#elif defined(DEFERRED)
layout(location = 0) out vec4 fragColor;  // shade-once foliage: season albedo (sqrt), receive-shadow flag
layout(location = 1) out vec4 gNrm;       // octahedral normal, baked AO, edge-on factor
#else
out vec4 fragColor;
#endif
#ifdef VELOCITY
in vec3 v_vc, v_vp;
#endif
void main(){
#ifdef VELOCITY
  // wind motion for temporal upscaling (vertices at/behind the camera plane: no vector)
  if (v_vc.z > 0.05 && v_vp.z > 0.05) g_hwVel = vec4(clamp((v_vc.xy / v_vc.z - v_vp.xy / v_vp.z) * 0.5, -0.2, 0.2), 1.0, 1.0);
#endif
  if (v_fade < 0.999 || v_fadeIn < 0.999) {
#ifdef SHADOW_PASS
    float dh = FADE_NOISE_STATIC();
#else
    float dh = FADE_NOISE_STATIC();
#endif
    if (dh >= v_fade || dh < 1.0 - v_fadeIn) discard;
  }
#ifdef K_LEAF
  // meshes without card data (far LOD crowns, impostor captures): thin in coarse 1.6 m clumps, which reads as a
  // sparse crown from a distance (the near trees drop whole clusters in the vertex shader instead)
  if (u_bare > 0.01 && v_cardless > 0.5 && sHash(floor(v_wpos * 0.62)) < u_bare * 1.05) discard;
#endif
  vec4 base = vec4(v_col.rgb, 1.0);
#ifdef VF_GLB
  if (u_hasTex != 0) {
    vec4 t = texture(u_tex, v_uv);
    base.rgb *= srgbToLinear(t.rgb);
    base.a = t.a;
#if defined(K_BARK) && !defined(CAPTURE) && !defined(SHADOW_PASS)
    // v1.1.12: relief from the bark photo itself: the plates are bright, the furrows dark, so (detail luminance minus the
    // blurred local average from a low mip) is a height field that matches the picture exactly. No extra texture.
    if (v_depth < 18.0) {
      float lumF = dot(texture(u_tex, v_uv, 1.2).rgb, vec3(0.3, 0.5, 0.2));   // a mip softer than the colour: no 2x2-block speckle in the bump
      float lumB = dot(textureLod(u_tex, v_uv, 4.5).rgb, vec3(0.3, 0.5, 0.2));
      g_barkH = clamp((lumF - lumB) * 2.2 + 0.5, 0.0, 1.0);
      g_barkK = 1.0 - smoothstep(10.0, 18.0, v_depth);
    }
#endif
  }
#endif
#ifdef CUTOUT
  base.a = smoothstep(0.45, 0.45 + max(fwidth(base.a), 1e-4), base.a);
  if (base.a <= 0.0) discard;
#endif
#ifdef DEPTH_ONLY
  fragColor = vec4(0.0);
  return;
#endif
#ifdef SHADOW_PASS
  fragColor = vec4(1.0);
#else
#ifdef VF_FLAT
  vec3 n = normalize(cross(dFdx(v_wpos), dFdy(v_wpos)));
#else
  vec3 n = normalize(v_nrm);
#ifdef DOUBLE_SIDED
  if (!gl_FrontFacing) n = -n;
#endif
#endif
#if defined(FUR) && !defined(SHADOW_PASS)
  {
    // fur: fine strands along the body, darker roots, soft tonal patches; fades with distance
    float fd = 1.0 - smoothstep(12.0, 40.0, v_depth);
    vec3 q = v_opos;
    float strand = vnoise(vec2(q.x * 90.0 + q.y * 20.0, q.z * 14.0 + q.y * 70.0)) * 0.6 + vnoise(vec2(q.z * 160.0, q.y * 160.0 + q.x * 40.0)) * 0.4;
    float patchv = vnoise(q.xz * 7.0 + q.y * 5.0);
    base.rgb *= mix(1.0, mix(0.78, 1.14, strand) * mix(0.9, 1.08, patchv), fd);
    n = normalize(n + (vec3(vnoise(q.zy * 120.0), vnoise(q.xz * 120.0), vnoise(q.xy * 120.0)) - 0.5) * 0.35 * fd);
  }
#endif
#if defined(K_BUILD) && !defined(CAPTURE) && !defined(SHADOW_PASS)
  if (v_col.a > 0.999) {
    float bd = 1.0 - smoothstep(22.0, 45.0, v_depth);
    if (bd > 0.001) {
      vec3 c = base.rgb;
      float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
      float sat = (mx - mn) / max(mx, 1e-4);
      float lum = dot(c, vec3(0.3, 0.59, 0.11));
      float woody = smoothstep(0.18, 0.35, sat) * step(c.b, c.g) * step(c.g, c.r * 1.02) * (1.0 - smoothstep(0.35, 0.6, lum));
      float stony = (1.0 - smoothstep(0.1, 0.22, sat));
      float plaster = (1.0 - woody) * (1.0 - stony);
      vec3 n0 = n;
      vec3 nw = n0, ns = n0, np = n0;
      // dark grey = dressed stone (rock texture, gentle); light = lime plaster (mottled, fine grain, no cracks)
      float darkStone = stony * (1.0 - smoothstep(0.18, 0.32, lum));
      float lightWall = stony - darkStone;
      plaster += lightWall;
      stony = darkStone;
      // each face is almost always one material: only shade the materials actually present (was all three per pixel)
      vec3 aw = vec3(1.0), as = vec3(1.0), ap = vec3(1.0);
      if (woody > 0.01) aw = ptexWood(v_wpos, nw, 0.45, 1.0);
      if (stony > 0.01) as = mix(vec3(1.0), ptexRock(v_wpos, ns, 0.55, 0.5), 0.75);
      if (plaster > 0.01) {
        float mot = vnoise(v_wpos.xz * 0.9 + v_wpos.y * 0.7) * 0.6 + vnoise(v_wpos.xy * 3.1 + v_wpos.z) * 0.25 + vnoise((v_wpos.zy + v_wpos.x) * 9.0) * 0.15;
        float stain = smoothstep(0.55, 0.85, vnoise(vec2(v_wpos.x + v_wpos.z, v_wpos.y * 0.25) * 0.8));
        ap = vec3(mix(0.88, 1.08, mot)) * mix(1.0, 0.86, stain);
        np = normalize(n0 + (vec3(vnoise(v_wpos.zy * 6.0), vnoise(v_wpos.xz * 6.0), vnoise(v_wpos.xy * 6.0)) - 0.5) * 0.08);
      }
      vec3 alb = aw * woody + as * stony + ap * plaster;
      vec3 nn = normalize(nw * woody + ns * stony + np * plaster);
      // grime toward the base, edge wear from cavity-like noise
      float grime = 1.0 - 0.18 * (1.0 - smoothstep(0.0, 1.6, v_wpos.y - u_camPos.y + 1.7)) * (0.5 + 0.5 * vnoise(v_wpos.xz * 1.7));
      base.rgb *= mix(vec3(1.0), alb * grime, bd);
      n = normalize(mix(n0, nn, bd));
    }
  }
#endif
#if defined(K_BARK) && !defined(CAPTURE) && !defined(SHADOW_PASS)
  {
    // bark up close: vertical furrows and ridges from the baked grain texture (1-2 reads, trunks within 20 m only),
    // and moss creeping up one side
    float bd = 1.0 - smoothstep(11.0, 20.0, v_depth);
    if (bd > 0.001) {
      vec3 nk = n;
      // bump from the photo-derived height (screen-space derivative bump: no tangents, no extra taps); derivatives
      // are taken outside any branch so they stay defined
      vec3 dpx = dFdx(v_wpos), dpy = dFdy(v_wpos);
      float hs = g_barkH * 0.035;   // furrows ~3.5 cm deep
      float dhx = dFdx(hs), dhy = dFdy(hs);
      if (g_barkK > 0.0) {
        vec3 r1 = cross(dpy, n), r2 = cross(n, dpx);
        float det = dot(dpx, r1);
        vec3 grad = sign(det) * (dhx * r1 + dhy * r2);
        nk = normalize(mix(n, normalize(abs(det) * n - grad * 1.0), g_barkK));
        base.rgb *= mix(1.0, mix(0.55, 1.08, smoothstep(0.2, 0.75, g_barkH)), g_barkK);   // deep furrows hold shadow
      } else {
        vec3 aw = ptexWood(v_wpos * vec3(1.0, 0.4, 1.0), nk, 1.7, 1.5);
        float furrow = smoothstep(0.75, 1.15, dot(aw, vec3(0.3333)));
        base.rgb *= mix(vec3(1.0), aw * mix(0.68, 1.2, furrow), bd);
      }
      // lichen: small, soft flecks that tint the bark itself (so they dim with the light), not fixed-colour blobs
      float lich = smoothstep(0.58, 0.78, vnoise(vec2(v_wpos.x + v_wpos.z, v_wpos.y) * 9.0)) * bd * (1.0 - u_snow);
      base.rgb *= mix(vec3(1.0), vec3(1.12, 1.16, 1.0), lich * 0.5);
      n = normalize(mix(n, nk, bd));
      float moss = smoothstep(0.5, 0.75, vnoise(v_wpos.xz * 1.3 + v_wpos.y * 0.5)) * smoothstep(-0.1, 0.7, -n.z) * bd * (1.0 - u_snow);   // v1.1.4: moss and lichen on the north (shady) side
      base.rgb = mix(base.rgb, dot(base.rgb, vec3(0.5)) * vec3(0.55, 1.0, 0.3) + vec3(0.006, 0.016, 0.0), moss * 0.6);
    // v1.1.4: hoar frost clinging to the north side of the trunk on cold mornings
    base.rgb = mix(base.rgb, vec3(0.7, 0.74, 0.78), smoothstep(-0.1, 0.6, -n.z) * smoothstep(0.1, 0.6, u_sunDir.x) * smoothstep(0.15, 0.35, u_daylight) * clamp(u_autumn * 0.4 + u_snow * 0.8, 0.0, 0.7) * (1.0 - u_rain) * smoothstep(0.35, 0.6, vnoise(v_wpos.xz * 4.0 + v_wpos.y * 3.0)));
    }
  }
#endif
#if defined(K_ROCK) && !defined(CAPTURE)
  {
    // pre-baked procedural rock material, triplanar
    float rd = 1.0 - smoothstep(25.0, 50.0, v_depth);  // triplanar photo rock only within 50 m (was 70)
    base.rgb = mix(base.rgb, vec3(0.3, 0.28, 0.25), 0.7);
    vec3 nr = n;
    g_rockVar = floor(fract(v_seed * 7.31 + 0.13) * 2.999);  // each rock gets one of the three photo surfaces
    g_pomK = u_pom * step(0.5, u_fxQ) * (1.0 - (u_fxQ > 1.5 ? smoothstep(5.0, 9.0, v_depth) : smoothstep(2.5, 4.5, v_depth)));   // v1.3: parallax relief on boulders within ~9 m
    vec3 alb = rd > 0.001 ? ptexRock(v_wpos, nr, 0.33, 1.1) : vec3(1.0);
    g_rockVar = 0.0; g_pomK = 0.0;
    base.rgb *= mix(vec3(1.0), alb, rd);
    n = normalize(mix(n, nr, rd));
    base.rgb *= 1.0 - 0.25 * smoothstep(0.7, 0.85, vnoise(v_wpos.xz * 7.0 + v_wpos.y * 5.0)) * rd;   // pits and dark flecks
    float moss = smoothstep(0.45, 0.85, n.y) * smoothstep(0.3, 0.6, vnoise(v_wpos.xz * 0.9) * 0.7 + vnoise(v_wpos.xz * 3.1) * 0.3 * rd) * mix(0.75, 1.0, rd) * (0.55 + 0.6 * smoothstep(-0.4, 0.5, -n.z));  // v1.1.4: more on the north side   // far rocks keep their moss: no pale dots on the hills
    {  // sedimentary layering: warm and cool bands with dark seams between them, tilted a little per rock
      float sy = v_wpos.y * 1.4 + dot(v_wpos.xz, vec2(0.21, -0.17)) * (fract(v_seed * 3.7) - 0.5) + vnoise(v_wpos.xz * 0.6) * 0.7;
      float band = fract(sy);
      base.rgb *= mix(vec3(1.05, 1.0, 0.93), vec3(0.93, 0.97, 1.03), step(0.5, fract(sy * 0.5)));
      base.rgb *= 1.0 - 0.32 * (1.0 - smoothstep(0.0, 0.07, band)) * (1.0 - smoothstep(0.45, 0.85, n.y));
    }
    base.rgb = mix(base.rgb, (base.rgb * 0.5 + 0.5 * dot(base.rgb, vec3(0.33))) * vec3(0.62, 1.05, 0.3) + vec3(0.012, 0.03, 0.0), moss * 0.85 * (1.0 - u_snow));
    {  // v1.1.4: lichen crusts (pale grey-green rosettes) and morning frost on the shaded north faces of rocks
      float lich = smoothstep(0.62, 0.7, vnoise(v_wpos.xz * 2.7 + v_wpos.y * 2.1)) * smoothstep(-0.2, 0.6, -n.z) * (1.0 - u_snow) * (1.0 - moss);
      base.rgb = mix(base.rgb, vec3(0.42, 0.46, 0.36), lich * 0.55);
      base.rgb = mix(base.rgb, vec3(0.72, 0.76, 0.8), smoothstep(-0.1, 0.6, -n.z) * smoothstep(0.1, 0.6, u_sunDir.x) * smoothstep(0.15, 0.35, u_daylight) * clamp(u_autumn * 0.4 + u_snow * 0.8, 0.0, 0.7) * (1.0 - u_rain) * 0.7);
    }
#ifndef SHADOW_PASS
    {  // v1.1.16: wet at the waterline: stone in or beside a river darkens and glistens from the surface up to a
       // ragged splash line (higher where the water is fast), with a thin pale tide mark of dried silt just above
      vec2 wv = textureLod(u_waterLv, envUV(v_wpos.xz), 0.0).rg;
      if (wv.g > 0.05) {
        float dh = v_wpos.y - wv.r;
        float splash = 0.25 + 0.35 * vnoise(v_wpos.xz * 2.3 + v_wpos.y * 3.0);
        float wetL = (1.0 - smoothstep(splash * 0.6, splash, dh)) * step(-2.0, dh) * smoothstep(0.05, 0.4, wv.g);
        base.rgb *= 1.0 - 0.45 * wetL;
        base.rgb = mix(base.rgb, base.rgb * vec3(0.85, 1.0, 0.8), wetL * 0.4 * step(dh, 0.0));   // a green algae film below the surface
        g_wetRock = wetL;
        float tide = smoothstep(splash, splash + 0.05, dh) * (1.0 - smoothstep(splash + 0.05, splash + 0.14, dh)) * smoothstep(0.05, 0.4, wv.g);
        base.rgb = mix(base.rgb, vec3(0.62, 0.6, 0.55), tide * 0.35);
      }
    }
    // ground blend: the lowest ~0.4-1.1 m of a rock takes on the soil it sits in (ragged, noise-driven edge),
    // its normal tips up so it is lit like the ground, and a dark crease marks where stone meets earth.
    // Works the same for one boulder or a pile: each stone's foot blends into the ground, not into its neighbour.
    float gb = 1.0 - smoothstep(30.0, 45.0, v_depth);
    if (gb > 0.001) {
      float above = v_wpos.y - envGround(envAt(v_wpos.xz));
      float edge = 0.4 + 0.7 * vnoise(v_wpos.xz * 1.9 + v_wpos.y * 0.7);
      float k = (1.0 - smoothstep(0.0, edge, above)) * gb * step(-1.5, above);  // not deep under the ground (cave walls)
      if (k > 0.001) {
        vec2 guv = v_wpos.xz * 0.45;
        vec3 soil = mix(texture(u_ground, vec3(guv, 3.0)).rgb, texture(u_ground, vec3(guv, 1.0)).rgb, vnoise(v_wpos.xz * 0.8));
        vec3 green = (base.rgb * 0.4 + 0.6 * dot(base.rgb, vec3(0.33))) * vec3(0.6, 1.0, 0.32) + vec3(0.01, 0.025, 0.0);
        soil = mix(soil, green, smoothstep(0.45, 0.75, vnoise(v_wpos.xz * 2.3)) * 0.6 * (1.0 - u_snow));
        float crease = 1.0 - 0.35 * (1.0 - smoothstep(0.0, 0.18, abs(above - edge * 0.55))) * gb;
        base.rgb = mix(base.rgb, soil, k * 0.9) * crease;
        n = normalize(mix(n, vec3(0.0, 1.0, 0.0), k * 0.55));
      }
    }
#endif
  }
#endif
#if defined(CUTOUT) && !defined(CAPTURE)
  // v1.3.2: a leaf card is seen from both sides whatever its material says: turn the normal toward the viewer (some
  // plant models, e.g. the pepper plant, are not marked double-sided, so the leaves seen from behind had their normal
  // pointing away from the eye and the light and rendered black)
  // (undergrowth only: tree leaves seen from below must keep their upward normals, flipped they turned the canopy black)
#if defined(K_PLANT) || defined(K_FLOWER) || defined(K_GRASS)
  if (dot(n, u_camPos - v_wpos) < 0.0) n = -n;
#endif
  float leafFar = smoothstep(8.0, 28.0, v_depth);
  float edgeOn = 1.0 - smoothstep(0.05, 0.45, abs(dot(n, normalize(u_camPos - v_wpos))));
  n = normalize(mix(n, vec3(0.0, 1.0, 0.0), max(0.75 * leafFar, 0.85 * edgeOn)));
#endif
  g_outdoor = u_emissive.a < -0.5 ? 0.0 : 1.0;
  vec3 sc = seasonColor(base.rgb, v_wpos, n.y, v_seed);
#if !defined(CUTOUT) && !defined(CAPTURE) && !defined(SHADOW_PASS)
  float wetK = u_wet * (1.0 - u_snow) * mix(0.55 + 0.45 * smoothstep(0.3, 0.7, vnoise(vec2(v_wpos.x + v_wpos.z, v_wpos.y * 0.15) * 2.0)), 1.0, smoothstep(0.2, 0.8, n.y));  // runs streak down vertical faces
  sc *= 1.0 - 0.38 * wetK;  // rain-soaked surfaces darken
  sc = mix(sc, sc * sc * 3.0, 0.15 * wetK);   // and their colour deepens
#if defined(K_BUILD) || defined(K_BARK) || defined(K_ROCK)
  {  // v1.1.16: hoar frost on roofs, logs, stumps and stone tops on cold clear mornings; it burns off as the sun climbs
     // (shaded north faces keep it a little longer)
    float morning = smoothstep(0.0, 0.25, u_sunDir.x) * (1.0 - smoothstep(0.25, 0.6, u_sunDir.y)) * smoothstep(0.15, 0.35, u_daylight);   // v1.1.17: at night the key light is the moon: no frost glints off it
    float cold = clamp(u_autumn * 0.9 + u_spring * 0.5 + u_snow * 0.6, 0.0, 1.0) * (1.0 - u_rain) * (1.0 - smoothstep(0.5, 0.8, u_snow));
    float up = smoothstep(0.3, 0.75, n.y) + 0.3 * smoothstep(-0.1, 0.6, -n.z) * (1.0 - smoothstep(0.3, 0.9, abs(n.y)));
    float fr = morning * cold * up * g_outdoor * mix(0.45, 1.0, vnoise(v_wpos.xz * 13.0 + v_wpos.y * 7.0)) * mix(0.75, 1.0, vnoise(v_wpos.xz * 0.9));   // a thin even rime with a fine grain, not patches
    sc = mix(sc, vec3(0.74, 0.78, 0.84), fr * 0.5);
    g_frostSpark = fr;
  }
#endif
#endif
#ifdef DEFERRED
  {
    vec3 on = n / (abs(n.x) + abs(n.y) + abs(n.z));
    vec2 oe = on.y >= 0.0 ? on.xz : (1.0 - abs(on.zx)) * vec2(on.x >= 0.0 ? 1.0 : -1.0, on.z >= 0.0 ? 1.0 : -1.0);
    fragColor = vec4(sqrt(max(sc, vec3(0.0))), 0.5 + 0.5 * u_recv);
    gNrm = vec4(oe * 0.5 + 0.5, v_ao, edgeOn);
    return;
  }
#endif
#if defined(CUTOUT) && !defined(CAPTURE)
  if (u_dbg == 1) { fragColor = u_tier == 1 ? vec4(0.1, 0.3, 1.0, 1.0) : vec4(1.0, 0.55, 0.0, 1.0); return; }
  if (u_dbg == 3) { fragColor = vec4(linearToSrgb(base.rgb), 1.0); return; }
#endif
#ifdef CAPTURE
  sc *= mix(1.0, v_ao, 0.6);  // far impostors keep the baked crown shading
  fragColor = vec4(sqrt(max(sc, vec3(0.0))), 1.0);
  if (u_octCap > 0.5) {
    // octahedral impostor capture: normal octahedron-packed in rg, depth through the tree (0 front, 1 back) in b
    vec3 on = n / (abs(n.x) + abs(n.y) + abs(n.z));
    vec2 oe = on.y >= 0.0 ? on.xz : (1.0 - abs(on.zx)) * vec2(on.x >= 0.0 ? 1.0 : -1.0, on.z >= 0.0 ? 1.0 : -1.0);
    fragNormal = vec4(oe * 0.5 + 0.5, gl_FragCoord.z, 1.0);
  } else fragNormal = vec4(n * 0.5 + 0.5, 1.0);
  return;
#endif
#if defined(CUTOUT) && !defined(CAPTURE)
  // distant leaves: the shadow term is mostly flattened away below, so skip the shadow-map taps entirely
  float sh = leafFar > 0.99 ? mix(1.0, envLight(v_wpos), u_recv) : mix(1.0, shadowAtK(v_wpos, n, true), u_recv);
#else
  float sh = mix(1.0, shadowAt(v_wpos, n), u_recv);
#endif
  g_envVis *= v_ao;            // baked AO: sky light reaches less of the inner crown, forks and bases
  sh *= mix(1.0, v_ao, 0.55);  // and less sun gets through to them
#ifdef CUTOUT
#endif
#ifdef CUTOUT
  sh = mix(0.42, 0.9, sh) * mix(0.75, 1.0, smoothstep(0.08, 0.45, u_sunDir.y));
#ifndef CAPTURE
  sh = mix(sh, 0.62, 0.85 * max(leafFar, edgeOn));
#endif
#endif
  vec3 lit = lambert(sc, n, sh) + u_emissive.rgb * sc + max(u_emissive.a, 0.0) * vec3(1.0, 0.78, 0.42);
  if (g_wetRock > 0.01) { vec3 Vw = normalize(u_camPos - v_wpos); lit += u_sunCol.rgb * pow(max(dot(reflect(-u_sunDir.xyz, n), Vw), 0.0), 50.0) * 0.6 * g_wetRock * sh + u_hemiSky.rgb * 0.05 * g_wetRock; }
  if (g_frostSpark > 0.01) {   // frost crystals catching the low sun: sparse, view-dependent glints
    vec3 cell = floor(v_wpos * 55.0);
    float h = fract(sin(dot(cell, vec3(12.9898, 78.233, 37.719))) * 43758.5453);
    vec3 Vg = normalize(u_camPos - v_wpos);
    float tw = fract(h * 13.0 + dot(Vg, vec3(7.0, 11.0, 5.0)));
    lit += u_sunCol.rgb * step(0.985, h) * step(0.6, tw) * g_frostSpark * sh * 2.0 * (1.0 - smoothstep(8.0, 25.0, v_depth));
  }
#if !defined(CUTOUT) && !defined(CAPTURE) && !defined(SHADOW_PASS)
  if (wetK > 0.01) {
    vec3 Vw = normalize(u_camPos - v_wpos);
    float gl = pow(max(dot(reflect(-u_sunDir.xyz, n), Vw), 0.0), 48.0);
    // v0.9.90: much softer, and faded with distance: the full-strength sky sheen turned pale bark (birch) into glowing
    // white columns in the rain, and the sharp highlight flickered on the bark grain
    float wd = 1.0 - smoothstep(15.0, 40.0, v_depth);
    lit += (u_sunCol.rgb * gl * 0.25 * sh * wd + u_hemiSky.rgb * (0.01 + 0.1 * pow(1.0 - max(dot(n, Vw), 0.0), 3.0)) * min(1.0, 1.4 - dot(sc, vec3(0.6)))) * wetK;
  }
#endif
#if defined(CUTOUT) && !defined(CAPTURE)
  {
    // translucency: leaves glow when the sun shines through them toward the viewer
    // v1.3: per-texel translucency: thin coloured leaf flesh passes light, twigs, stems and dark veins on the card
    // do not (like a leaf translucency map, derived from the leaf photo itself)
    float tmx = max(sc.r, max(sc.g, sc.b));
    float tK = smoothstep(0.28, 0.55, (tmx - min(sc.r, min(sc.g, sc.b))) / max(tmx, 1e-3)) * smoothstep(0.008, 0.04, tmx);
    vec3 thruA = sc * mix(0.3, 1.3, tK);
    lit += thruA * vec3(1.05, 1.15, 0.6) * u_sunCol.rgb * v_thru * mix(0.25, 0.75, sh) * 0.55;
    // v1.1.0: a broad glow too: any leaf between you and the sun lets yellow-green light through, not just near the disc
    { vec3 Vt = normalize(v_wpos - u_camPos); float bt = max(dot(Vt, u_sunDir.xyz), 0.0);
      lit += thruA * vec3(0.95, 1.2, 0.45) * u_sunCol.rgb * (bt * bt * 0.45) * mix(0.35, 1.0, sh) * smoothstep(-0.02, 0.2, u_sunDir.y); }
    // v1.1.10: waxy leaf shine: a soft sun highlight on leaves turned to catch it, stronger on wet leaves
    { vec3 Vw = normalize(u_camPos - v_wpos);
      float sp = pow(max(dot(reflect(-u_sunDir.xyz, n), Vw), 0.0), 14.0);
      float nearK = 1.0 - smoothstep(25.0, 60.0, v_depth);
      lit += u_sunCol.rgb * sp * (0.07 + 0.22 * u_wet) * sh * nearK * smoothstep(0.0, 0.15, u_sunDir.y);
      // v1.1.10: dew: in the first hours after sunrise, tiny drops on the leaves glitter in the low sun
      float dew = smoothstep(0.15, 0.55, u_sunDir.x) * (1.0 - smoothstep(0.25, 0.55, u_sunDir.y)) * (1.0 - u_snow) * (1.0 - u_rain) * (1.0 - smoothstep(6.0, 14.0, v_depth));
      if (false && dew > 0.01) {   // v1.3.32: dew glints removed (asked)
        float h = fract(sin(dot(floor(v_wpos * 38.0), vec3(12.99, 78.23, 37.71))) * 43758.5);
        float g = step(0.992, h) * pow(max(dot(reflect(-u_sunDir.xyz, n), Vw), 0.0), 4.0);
        lit += vec3(1.0, 0.98, 0.92) * u_sunCol.rgb * g * dew * 2.5 * sh;
      }
    }
  }
#endif
#ifdef SOFT
  {
    vec3 V = normalize(u_camPos - v_wpos);
    float wrap = clamp((dot(n, u_sunDir.xyz) + 0.4) / 1.4, 0.0, 1.0);
    vec3 irr = mix(u_hemiGround.rgb, u_hemiSky.rgb, 0.5 * n.y + 0.5) * 1.2 + u_sunCol.rgb * wrap * mix(0.38, 1.0, sh);
    float rim = pow(1.0 - max(dot(n, V), 0.0), 3.0);
    lit = sc * irr * (1.0 / PI) + rim * 0.22 * sc * (u_hemiSky.rgb + u_sunCol.rgb * 0.25);
  }
#endif
  vec3 c = outColor(lit);
  c = mix(c, fogTint(v_wpos), fogObject(v_wpos, v_depth));
  c += lampHaze(v_wpos);   // v1.3.27
#ifdef CUTOUT
  fragColor = vec4(c, base.a);
#else
  fragColor = vec4(c, u_alpha);
#endif
#endif
}
)";

}  // namespace glsl
