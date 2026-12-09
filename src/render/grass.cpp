// grass.cpp (folder: src/render)
#include "../game/engine.h"
#include <cstdlib>
#include <cstdio>
#include "../assets/assets.h"
#include "envmap.h"
#include "sky.h"
#include <atomic>
#include <thread>
#include <unordered_set>
#include <deque>
#include <condition_variable>
#include <mutex>
#include "../game/wildlife.h"
#include "../game/village.h"
#include "grass.h"
#include "render.h"
#include "terrain_render.h"
#include "../world/terrain.h"
#include "../world/forest.h"
#include "../platform/platform.h"
#include "../game/season.h"
#include <vector>
#include <array>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <algorithm>
#include <unordered_map>
#include <cmath>
#include <string>
#include <chrono>

namespace {

const char* GRASS_VS = R"(
layout(location=0) in vec2 a_pos;
layout(location=1) in vec4 a_m;    // v1.3.12: 3D clump mesh: local position (height 1) + across-blade -1..1
layout(location=2) in vec4 a_mn;   //          blade normal + per-blade random
uniform float u_mesh;
uniform float u_wildSel;   // v1.3.27: 0 no wild selection, 1 normal clumps only, 2 wild clumps only
uniform float u_wildOn;    // v1.3.27: this ring takes part in the wild-grass meadows
uniform float u_selVS;
uniform float u_wildForce;   // test hook: 1 = every grass clump in this pass counts as wild     // v1.3.27: 1 = the vertex shader does the wild/normal split (no GPU culling pass)
uniform float u_meshSpread;       // v1.3.17: clump footprint multiplier (mid ring: wider tufts close the gaps of its sparser grid)              // 1: this ring draws real 3D blade clumps (tools/make_grass_clump.py)
layout(location=6) in vec4 a_b0;
layout(location=7) in vec4 a_b1;
uniform sampler2D u_bake;
uniform sampler2D u_clear;   // v1.3.24: 1 inside the player's stone paths (camera-centred 128 m window)
uniform vec3 u_clearO;       // window origin x, z and size
uniform vec4 u_grid;
uniform vec4 u_ring;
uniform float u_ringIn;  // fade width at the inner edge (= the previous ring's outer fade, so the two cross-fade exactly)
uniform vec4 u_blade;
uniform vec4 u_tramp[8];
out vec3 v_col;
out vec3 v_uv;   // grass atlas uv (+ kind)
out vec4 v_fog;  // fog colour, amount (applied after the texture)
uniform float u_texOn;
uniform float u_tuft;  // far ring: untextured 3-blade tufts (9 vertices, starting at vertex 21)
uniform sampler2D u_waterLv;  // envmap water surface map (unit 21): r = surface height, g = lake/river mask
uniform sampler2D u_rockMask; // stony ground around rocks (unit 30): grass thins to tufts in the cracks there
void kill(){ gl_Position = vec4(2.0, 2.0, 2.0, 1.0); v_col = vec3(0.0); v_uv = vec3(0.0); v_fog = vec4(0.0); }
void main(){
  vec4 h = a_b1;
  vec2 p = a_b0.xz;
  float d = distance(p, u_camPos.xz);
  float fade = u_ring.w;
  if (d > u_ring.z || d < u_ring.y - u_ringIn) { kill(); return; }
  if (h.z > a_b0.w * u_blade.z) { kill(); return; }
  // ring edges thin out blade by blade (dithered) instead of shrinking them, so nothing visibly grows as you walk
  float ringK = (1.0 - smoothstep(u_ring.z - fade, u_ring.z, d)) * (u_ring.y > 0.0 ? smoothstep(u_ring.y - u_ringIn, u_ring.y, d) : 1.0);
  float thr = fract(h.x * 17.31 + h.z * 5.77 + h.w * 3.3);
  if (thr > ringK) { kill(); return; }
  // each blade then rises out of the ground over the next few metres instead of appearing at full height
  float emerge = clamp((ringK - thr) / max(1.0 - thr, 1e-3) * 3.0, 0.0, 1.0);
  emerge = emerge * emerge * (3.0 - 2.0 * emerge);
  vec2 wv = textureLod(u_waterLv, envUV(p), 0.0).rg;
  if (wv.g > 0.3 && wv.r > a_b0.y - 0.05) { kill(); return; }  // nothing grows under lake or river water
  float grow = 1.0 - 0.65 * u_snow;
  // bare-earth patches (same pattern as the baked ground): grass thins out so real soil shows through
  float e1 = textureLod(u_detailMap, envUV(p), 0.0).a;  // precomputed bare-earth noise (envmap detail map), 1 under buildings
  grow *= 1.0 - 0.95 * smoothstep(0.58, 0.7, e1);
  float rkm = textureLod(u_rockMask, envUV(p), 0.0).r;
  if (rkm > 0.2 && fract(h.x * 41.3 + h.w * 7.1) < smoothstep(0.2, 0.6, rkm) * 0.85) { kill(); return; }
  grow *= 1.0 - 0.4 * smoothstep(0.2, 0.7, rkm);
  if (grow < 0.02) { kill(); return; }
  // v1.3.27: wild meadows: in open country (away from woods, villages and snow), large patches grow tall wild grass of
  // long thin arching blades instead of the short tufts; each clump is one or the other, mixed at the patch edges
  float wildW = 0.0;
  if (u_wildOn > 0.5) wildW = smoothstep(0.84, 0.95, textureLod(u_detailMap, envUV(p), 0.0).r) * smoothstep(0.40, 0.62, vnoise(p * 0.016)) * (1.0 - u_snow);
  if (u_wildForce > 0.5 && u_wildOn > 0.5) wildW = 1.0;
  bool isWild = fract(h.x * 13.7 + h.w * 3.1) < wildW;
  if (u_selVS > 0.5 && u_wildSel > 0.5 && ((u_wildSel > 1.5) != isWild)) { kill(); return; }
  float wildA = u_wildSel > 1.5 ? 1.0 : u_wildSel < 0.5 ? wildW : 0.0;
  // v1.3.24: no grass on roads and trails (the same baked road mask the ground is painted with, so the grass edge
  // follows the painted road; a per-clump threshold gives a ragged natural verge) or on stone paths the player laid
  {
    vec2 gq = (p - u_grid.xx) / u_grid.y;
    float rd = textureLod(u_bake, gq / (u_grid.z - 1.0), 0.0).a;
    if (rd > 0.18 + 0.3 * fract(h.w * 23.7 + h.x * 5.1)) { kill(); return; }
    vec2 cu = (p - u_clearO.xy) / u_clearO.z;
    if (cu.x > 0.0 && cu.y > 0.0 && cu.x < 1.0 && cu.y < 1.0 && textureLod(u_clear, cu, 0.0).r > 0.5) { kill(); return; }
  }
  float base = a_b0.y;
  vec4 cc = u_viewProj * vec4(p.x, base + 0.3, p.y, 1.0);
  float m = cc.w * 1.15 + 1.5;
  if (cc.w < -1.0 || abs(cc.x) > m || cc.y > m * 1.2 + 2.0 || cc.y < -m * 1.2 - 2.0) { kill(); return; }
  float ang = h.w * 6.2831853;
  vec2 side = vec2(cos(ang), sin(ang));
  vec2 face = vec2(-side.y, side.x);
  float H = mix(0.32, 0.72, fract(h.x * 7.13 + h.y * 3.7)) * u_blade.y * grow;
  if (fade > 15.0) H *= 0.72 + 0.28 * (1.0 - smoothstep(u_ring.z - fade, u_ring.z, d));  // only the wide outer edge of the 3D grass: blades also settle lower, so the thinning tufts melt into the ground
  H *= emerge;
  H *= 1.0 + 0.85 * wildA;   // v1.3.27: wild grass stands about knee-to-waist high
  float W = u_blade.x * mix(0.8, 1.25, h.z) * (0.4 + 0.6 * grow) * mix(0.5, 1.0, emerge);
  // textured grass (Foliage001 atlas): the nearest ring draws single real blades, the outer rings draw whole
  // clump cards that turn to face the camera, so one far instance reads as a tuft instead of a sliver
  // Poly Haven grass_bermuda_01 cards (4x4 atlas of whole plants): every ring draws camera-facing plant cards,
  // so one 4-triangle card shows a full photo plant instead of one blade
  bool tblade = false;
  bool card = (u_texOn > 0.5 || u_mesh > 0.5) && u_tuft < 0.5;
  if (u_tuft > 0.5) {
    // three crossed blades per tuft, each its own angle, height and outward lean
    float k = float((gl_VertexID - 21) / 3);
    float a2 = ang + k * 2.0944 + 0.4 * fract(h.y * 5.1 + k * 0.37);
    side = vec2(cos(a2), sin(a2));
    face = vec2(-side.y, side.x);
    H *= 0.75 + 0.5 * fract(h.x * 3.9 + k * 0.61);
  }
  if (tblade) W = H * 0.125 * 1.7 * (0.4 + 0.6 * grow) + 0.004;  // keep the atlas slot's 1:8 shape (slightly widened so blades read at distance)
  float qx = a_pos.x;
  float qi = floor((qx + 0.5) / 4.0 + 0.01);   // card 0, 1, 2
  bool qB = qi > 0.5;
  qx -= qi * 4.0;
  if (card) {
    // v1.3.6: two cards crossed at right angles, fixed in the world (each clump its own heading): full from every side,
    // an X-shaped tuft from above instead of cards fanning out around the viewer
    // v1.3.7: three cards 60 degrees apart, each leaning out its own way: a fountain-shaped tuft with volume from above
    float ca = qi * 1.0472 + 0.3 * fract(h.w * 7.3);
    side = vec2(side.x * cos(ca) - side.y * sin(ca), side.x * sin(ca) + side.y * cos(ca));
    face = vec2(-side.y, side.x) * (mod(qi, 2.0) < 0.5 ? 1.0 : -1.0);
    H *= 1.05 * mix(0.8, 1.2, h.z);
    W = H * 0.9;
  }
  float taper = u_texOn > 0.5 && u_tuft < 0.5 ? 0.0 : 0.85;
  float t = a_pos.y;
  float gust = u_windS * (0.6 + 0.4 * sin(u_windT * 1.1 + p.x * 0.05 + p.y * 0.04));
  // gust waves rolling across the meadow along the wind
  float wave = sin(dot(p, u_windDir) * 0.085 - u_windT * 1.8 + vnoise(p * 0.02) * 3.0);
  wave = max(wave, 0.0); wave *= wave;
  float swell = sin(dot(p, u_windDir) * 0.022 - u_windT * 0.7 + vnoise(p * 0.006) * 4.0) * 0.5 + 0.5;   // long slow swells across the whole meadow
  wave = max(wave, swell * swell * 0.7);
  gust *= 0.55 + 1.1 * wave;
  float sway = (0.35 + 0.65 * sin(u_windT * 2.3 + p.x * 0.35 + p.y * 0.27 + h.w * 6.0)) * gust;
  sway *= 1.0 + 0.8 * wildA;   // v1.3.27: tall thin grass gives to the wind more, so the gust waves show across the meadow
  vec2 lean = face * (card ? 0.06 + 0.1 * fract(h.y * 9.1 + qi * 0.3) : 0.15 + 0.25 * fract(h.y * 9.1)) + u_windDir * sway * 0.55;
  // bend away from the player
  vec2 away = p - u_camPos.xz;
  float pd = length(away);
  if (pd < 1.3 && abs(u_camPos.y - 1.7 - base) < 1.5) lean += away / max(pd, 0.05) * (1.0 - pd / 1.3) * (card ? 0.35 : 1.4);   // v1.3.7: photo clumps part gently instead of lying flat (they read as flat pictures from above)
  // flattened where animals and villagers walk
  for (int i = 0; i < 8; i++) {
    if (u_tramp[i].z <= 0.0) break;
    vec2 aw = p - u_tramp[i].xy;
    float ad = length(aw);
    if (ad < u_tramp[i].z) lean += aw / max(ad, 0.05) * (1.0 - ad / u_tramp[i].z) * 1.6;
  }
  vec2 xz = p + side * qx * W * (1.0 - t * taper) + lean * H * t * t;
  float y = base + H * t * (1.0 - 0.18 * t * length(lean));
  vec3 mN = vec3(0.0, 1.0, 0.0);
  if (u_mesh > 0.5) {
    // v1.3.12: real blades. Each clump is the same 26-blade mesh, turned, scaled and leaning its own way; past ~5 m
    // a share of the blades folds away (each blade by its own random, so the tuft thins evenly, never pops)
    float Hm = H * mix(0.75, 1.15, h.z);
    float keep = 1.0 - smoothstep(mix(u_ring.y, u_ring.z, 0.45), u_ring.z, d) * 0.35;   // v1.3.17: thins less (35%): the near ring ends as full as the mid ring starts   // v1.3.13: each mesh ring thins in its outer half
    if (a_mn.w > keep) Hm = 0.0;
    t = clamp(a_m.y, 0.0, 1.0);
    vec2 lp = vec2(a_m.x * side.x - a_m.z * side.y, a_m.x * side.y + a_m.z * side.x);
    vec2 bl = lean * (0.6 + 0.8 * a_mn.w);
    xz = p + lp * Hm * mix(1.3, 1.7, h.y) * u_meshSpread + bl * Hm * t * t;
    y = base + Hm * t * (1.0 - 0.25 * t * length(bl));
    vec2 ln = vec2(a_mn.x * side.x - a_mn.z * side.y, a_mn.x * side.y + a_mn.z * side.x);
    mN = normalize(vec3(ln.x, a_mn.y, ln.y));
  }
  vec3 wpos = vec3(xz.x, y, xz.y);
  vec4 vp = u_view * vec4(wpos, 1.0);
  vec2 g = (p - u_grid.xx) / u_grid.y;
  vec4 bk = textureLod(u_bake, g / (u_grid.z - 1.0), 0.0);
  vec3 gc = bk.rgb * bk.rgb;
  vec3 tip = gc * vec3(1.35, 1.3, 0.95) + vec3(0.02, 0.025, 0.0);
  tip = mix(tip, vec3(0.62, 0.5, 0.22), 0.35 * u_dry);
  tip = mix(tip, tip * vec3(1.22, 1.12, 0.72) + vec3(0.05, 0.04, 0.0), 0.55 * wildA);   // v1.3.27: pale seed-head tips on wild grass   // v1.1.10: no autumn browning: only tree leaves turn
  tip = mix(tip, vec3(0.85, 0.88, 0.92), u_snow * 0.7);
  // v1.1.0: hoar frost on the blade tips in the cold low-sun hours of autumn and early winter
  tip = mix(tip, vec3(0.78, 0.84, 0.9), (1.0 - smoothstep(0.22, 0.55, u_daylight)) * clamp(u_autumn * 0.6 + u_snow * 0.3, 0.0, 0.55) * (1.0 - u_rain) * smoothstep(0.2, 0.6, u_sunDir.x));   // v1.1.1: mornings only (the sun is in the east)
  // per-clump hue and dry tips
  float clump = vnoise(p * 0.18);
  float patchN = vnoise(p * 0.045 + 3.7);   // broad drifts: sun-dried straw here, lush dark growth there
  tip = mix(tip, vec3(0.6, 0.5, 0.24) * (gc.g * 3.0 + 0.45), smoothstep(0.58, 0.78, patchN) * 0.55 * (1.0 - u_snow));
  tip *= mix(vec3(1.0), vec3(0.78, 0.9, 0.72), smoothstep(0.42, 0.2, patchN));
  float drift = vnoise(p * 0.011 + 9.1);   // valley-scale drifts: golden and deep green fields, read from a hill
  tip *= mix(vec3(0.86, 0.97, 0.82), vec3(1.12, 1.05, 0.8), smoothstep(0.3, 0.7, drift)) ;
  tip = mix(tip, tip * vec3(1.12, 0.96, 0.78), smoothstep(0.55, 0.8, clump));
  {  // v1.2: low shrub patches (bilberry / alpine heath) break up the meadow: dark olive in summer, rust-red in autumn
    float shrub = smoothstep(0.7, 0.84, vnoise(p * 0.09 + 17.3)) * (1.0 - u_snow);
    tip = mix(tip, mix(vec3(0.3, 0.34, 0.15), vec3(0.58, 0.2, 0.09), u_autumn) * (gc.g * 2.5 + 0.55), shrub * 0.65);
  }
  // v1.3: tufts like real mountain grass: green at the base, straw-gold upper blades. How many blades in a tuft have
  // turned varies from clump to clump (a few in lush hollows, most of them on dry knolls); gone under snow
  float goldK = mix(0.2, 0.7, smoothstep(0.3, 0.75, clump * 0.6 + patchN * 0.4)) * (1.0 - u_snow);
  float dryTip = step(1.0 - goldK, fract(h.x * 13.1 + h.y * 5.3)) * smoothstep(0.3, 0.9, t);
  tip = mix(tip, vec3(0.8, 0.64, 0.3) * (gc.g * 3.0 + 0.5), dryTip * 0.88);
  if (card) tip = mix(gc * 1.02, tip, 0.25);   // v1.3.7: photo grass carries its own tip colour: keep the shader's light/gold tips faint
  // v1.3.8: photo clumps start in the ground colour and keep it over the lower half: they grow out of the terrain
  vec3 alb = mix(gc * (card ? 1.0 : 0.62), tip, smoothstep(0.0, 1.0, card ? t * t : t)) * (0.85 + 0.3 * h.z) * mix(0.9, 1.08, clump);
  alb *= 1.0 + 0.3 * wave * t * u_windS;  // silvery sheen on the bent crest of each wave
  alb = mix(gc * 0.9, alb, smoothstep(0.0, 0.6, ringK) * (0.4 + 0.6 * emerge));
  // far clumps: a few pixels each, so their dark bases and texture streaks read as black speckles on the hills.
  // Past ~30 m they take on the lit ground colour and lose texture contrast, leaving just a soft grassy texture
  float farK = u_blade.w > 1.5 ? smoothstep(28.0, 90.0, d) : 0.0;
  alb = mix(alb, gc * vec3(1.12, 1.15, 1.0), farK * 0.7);  // fade into the ground colour at the ring edge
  vec3 n = normalize(vec3(0.0, 1.0, 0.0) + (u_sunDir.xyz * vec3(1.0, 0.0, 1.0)) * 0.35);
  vec3 Vw = normalize(u_camPos - wpos);
  if (u_mesh > 0.5) {
    if (dot(mN, Vw) < 0.0) mN = -mN;                      // the side we see
    n = normalize(mN * 0.45 + vec3(0.0, 1.0, 0.0));       // mostly sky-facing: blades in a meadow are lit as a canopy, the blade normal only adds relief
    alb *= vec3(0.77, 0.87, 0.7) * mix(0.85, 1.15, a_mn.w) * mix(vec3(1.0), vec3(1.08, 1.04, 0.86), step(0.82, a_mn.w));   // blade-to-blade variation, a few dry ones
    alb *= mix(0.72, 1.0, smoothstep(0.0, 0.5, t));      // self-shade deep in the tuft
  }
  float sh = u_blade.w > 1.5 ? envLight(vec3(p.x, base, p.y)) : shadowAt(t > 0.5 ? wpos : vec3(p.x, base + 0.3, p.y), vec3(0.0, 1.0, 0.0));  // outer rings skip the shadow map
  sh *= canopyDapple(vec3(p.x, base, p.y), g_envVis);   // v0.9.89: grass under a closed canopy is shaded too
  vec3 litG = lambert(alb, n, sh) * (0.7 + 0.3 * t);
  if (u_mesh > 0.5) litG += alb * u_sunCol.rgb * pow(max(dot(-Vw, u_sunDir.xyz), 0.0), 3.0) * 0.55 * sh * t;   // sun shining through thin blades
  {  // v1.1.10: morning dew: drops on the blade tips glint when you look towards the low sun
    float dew = smoothstep(0.15, 0.55, u_sunDir.x) * (1.0 - smoothstep(0.25, 0.55, u_sunDir.y)) * (1.0 - u_snow) * (1.0 - u_rain) * (1.0 - smoothstep(5.0, 12.0, -vp.z));
    if (false && dew > 0.01) {   // v1.3.32: dew glints removed (asked)
      vec3 Vg = normalize(u_camPos - wpos);
      float back = pow(max(dot(-Vg, u_sunDir.xyz), 0.0), 6.0) + 0.3 * pow(max(dot(reflect(-u_sunDir.xyz, n), Vg), 0.0), 8.0);
      litG += u_sunCol.rgb * step(0.86, fract(h.x * 91.7 + h.y * 37.3)) * smoothstep(0.7, 1.0, t) * back * dew * 1.6 * sh;
    }
  }
  vec3 c = outColor(litG);
  v_col = c;
  if (u_tuft > 1.5) v_col = vec3(1.0, 0.0, 0.0);
  v_fog = vec4(fogTint(wpos), fogGround(wpos, -vp.z));
  if (u_mesh > 0.5) v_uv = vec3(0.0);
  else if (tblade) v_uv = vec3((floor(h.x * 8.0) + a_pos.x + 0.5) / 16.0, 1.0 - t, 0.0);
  else if (card && u_tuft < 0.5) { float k = floor(h.y * 15.999); k = mod(k + qi * 5.0, 16.0); v_uv = vec3((mod(k, 4.0) + qx * (mod(qi, 2.0) > 0.5 ? -1.0 : 1.0) + 0.5) * 0.25, (floor(k / 4.0) + 1.0 - t) * 0.25, 1.0 - 0.8 * farK); }
  else v_uv = vec3(0.0);
  gl_Position = u_proj * vp;
}
)";

const char* GRASS_FS = R"(
in vec3 v_col;
in vec3 v_uv;
in vec4 v_fog;
uniform sampler2D u_grassTex;
uniform float u_texOn;
uniform vec3 u_texAvg;
out vec4 fragColor;
void main(){
  g_hwVel = vec4(0.0, 0.0, 2.0, 1.0);  // moving thing without its own motion vector: temporal upscaling trusts this frame more
  vec3 c = v_col;
  if (u_texOn > 0.5) {
    vec4 tx = texture(u_grassTex, v_uv.xy);
    // sharpened alpha test: thin blades stay solid in the mip levels instead of dissolving at distance
    float a = (tx.a - 0.4) / max(fwidth(tx.a), 1e-4) + 0.5;
    if (a < 0.5) discard;
    c *= mix(vec3(1.0), clamp(tx.rgb / u_texAvg, 0.55, 1.45), (v_uv.z > 0.0 ? v_uv.z : 1.0) * mix(0.45, 1.0, smoothstep(0.0, 0.6, 1.0 - fract(v_uv.y * 4.0))));   // v1.3.8: softer streaks, faint near the root  // real blade streaks and brown tips on top of the season colour
  }
  fragColor = vec4(mix(c, v_fog.rgb, v_fog.a), 1.0);
}
)";

const char* LEAF_VS = R"(
layout(location=0) in vec2 a_pos;
uniform sampler2D u_height;
uniform sampler2D u_density;
uniform sampler2D u_litterMask;
uniform vec3 u_blk[48];   // v1.3.4: cleared circles near the camera (homes, temples): no fallen leaves inside
uniform int u_nBlk;
uniform vec4 u_grid;
uniform vec4 u_leaf;
uniform int u_n;
uniform sampler2D u_waterLv;
out vec3 v_wpos;
out float v_depth;
out vec2 v_uv;
out vec4 v_h;
float hAt(ivec2 c){ c = clamp(c, ivec2(0), ivec2(int(u_grid.z) - 1)); return texelFetch(u_height, c, 0).r; }
float heightAt(vec2 g){
  vec2 i = floor(g); vec2 f = g - i; ivec2 c = ivec2(i);
  float a = hAt(c), b = hAt(c + ivec2(1, 0)), cc = hAt(c + ivec2(0, 1)), d = hAt(c + ivec2(1, 1));
  if (f.x + f.y <= 1.0) return a + (b - a) * f.x + (cc - a) * f.y;
  return d + (cc - d) * (1.0 - f.x) + (b - d) * (1.0 - f.y);
}
// v1.3: Catmull-Rom bicubic, the same curved surface the near terrain is drawn with (the flat triangles above sit up to
// ~30 cm above it in hollows, so leaves and flowers placed on them hovered)
vec4 crw(float t){ float t2 = t * t, t3 = t2 * t; return vec4(-0.5*t3 + t2 - 0.5*t, 1.5*t3 - 2.5*t2 + 1.0, -1.5*t3 + 2.0*t2 + 0.5*t, 0.5*t3 - 0.5*t2); }
float heightCubic(vec2 g){
  vec2 i = floor(g); vec2 f = g - i; ivec2 c = ivec2(i) - ivec2(1);
  vec4 wx = crw(f.x), wz = crw(f.y);
  float r = 0.0;
  for (int z = 0; z < 4; z++) r += dot(vec4(hAt(c + ivec2(0, z)), hAt(c + ivec2(1, z)), hAt(c + ivec2(2, z)), hAt(c + ivec2(3, z))), wx) * wz[z];
  return r;
}
vec4 hash4(vec2 p){
  vec4 q = fract(vec4(p.xyxy) * vec4(0.1031, 0.1030, 0.0973, 0.1099));
  q += dot(q, q.wzxy + 33.33);
  return fract((q.xxyz + q.yzzw) * q.zywx);
}
void kill(){ gl_Position = vec4(2.0, 2.0, 2.0, 1.0); v_wpos = vec3(0.0); v_depth = 0.0; v_uv = vec2(0.0); v_h = vec4(0.0); }
void main(){
  float s = u_leaf.x;
  int ix = gl_InstanceID % u_n, iz = gl_InstanceID / u_n;
  vec2 origin = floor(u_camPos.xz / s) * s - float(u_n / 2) * s;
  vec2 cellId = floor(origin / s) + vec2(ix, iz);
  vec4 h = hash4(cellId + 91.7);
  vec2 p = (cellId + h.xy) * s;
  float d = distance(p, u_camPos.xz);
  if (d > u_leaf.y) { kill(); return; }
  vec2 g = (p - u_grid.xx) / u_grid.y;
  float dens = texture(u_density, (g + 0.5) / u_grid.z).r;
  if (h.z > dens * u_leaf.z + 0.15 * u_leaf.z) { kill(); return; }
  if (texture(u_litterMask, (g + 0.5) / u_grid.z).r < 0.6) { kill(); return; }   // no litter on paths, banks or mountainsides, or away from the trees
  for (int i = 0; i < u_nBlk; i++) { vec2 dv = p - u_blk[i].xy; if (dot(dv, dv) < u_blk[i].z * u_blk[i].z) { kill(); return; } }
  float fadeK = 1.0 - smoothstep(u_leaf.y * 0.7, u_leaf.y, d);
  if (fract(h.w * 13.7) > fadeK) { kill(); return; }
  vec2 wv = textureLod(u_waterLv, (p + 852.5) * (1.0 / 1705.0), 0.0).rg;
  if (wv.g > 0.25) { kill(); return; }  // no leaves on lakes or rivers (mask alone: the coarse height grid misses the carved river bed)
  {  // only on fairly level ground: on steep slopes and cliffs a flat leaf reads as a floating flake from below
    float h0 = heightAt(g), hx = heightAt(g + vec2(0.5, 0.0)), hz = heightAt(g + vec2(0.0, 0.5));
    float grad = length(vec2(hx - h0, hz - h0)) / (0.5 * u_grid.y);
    if (grad > 0.55) { kill(); return; }
  }
  float ang = h.w * 6.2831853;
  vec2 ax = vec2(cos(ang), sin(ang)), az = vec2(-ax.y, ax.x);
  float L = mix(0.05, 0.09, fract(h.x * 5.3)) * (1.0 + d * 0.012);   // v1.3.4: 10-18 cm leaves (were up to 30 cm)
  vec2 xz = p + ax * a_pos.x * L * 0.55 + az * a_pos.y * L;
  vec2 gg = (xz - u_grid.xx) / u_grid.y;
  float y = heightCubic(gg) + 0.012 + 0.01 * fract(h.y * 7.1) + 0.012 * a_pos.x * a_pos.x;  // curled edges
  vec4 cc = u_viewProj * vec4(xz.x, y, xz.y, 1.0);
  v_wpos = vec3(xz.x, y, xz.y);
  vec4 vp = u_view * vec4(v_wpos, 1.0);
  v_depth = -vp.z;
  v_uv = a_pos;
  v_h = h;
  gl_Position = u_proj * vp;
}
)";

// spring wildflowers: a camera-centred grid of tiny camera-facing cards (one per 0.35 m cell, almost all killed in
// the vertex shader), each a stem and a 4-8 petal head drawn in the fragment shader. Sparse across all meadows,
// dense inside the flower fields; every colour.
const char* FLOWER_VS = R"(
layout(location=0) in vec2 a_pos;
uniform sampler2D u_height;
uniform sampler2D u_density;
uniform sampler2D u_waterLv;
uniform vec4 u_grid;
uniform vec4 u_fl;        // spacing, radius, meadow density, field density
uniform vec4 u_fields[4]; // x, z, radius
uniform int u_n;
out vec3 v_wpos;
out vec2 v_q;
out vec4 v_h;
out float v_top;
float hAt(ivec2 c){ c = clamp(c, ivec2(0), ivec2(int(u_grid.z) - 1)); return texelFetch(u_height, c, 0).r; }
float heightAt(vec2 g){
  vec2 i = floor(g); vec2 f = g - i; ivec2 c = ivec2(i);
  float a = hAt(c), b = hAt(c + ivec2(1, 0)), cc = hAt(c + ivec2(0, 1)), d = hAt(c + ivec2(1, 1));
  if (f.x + f.y <= 1.0) return a + (b - a) * f.x + (cc - a) * f.y;
  return d + (cc - d) * (1.0 - f.x) + (b - d) * (1.0 - f.y);
}
// v1.3: Catmull-Rom bicubic, the same curved surface the near terrain is drawn with (the flat triangles above sit up to
// ~30 cm above it in hollows, so leaves and flowers placed on them hovered)
vec4 crw(float t){ float t2 = t * t, t3 = t2 * t; return vec4(-0.5*t3 + t2 - 0.5*t, 1.5*t3 - 2.5*t2 + 1.0, -1.5*t3 + 2.0*t2 + 0.5*t, 0.5*t3 - 0.5*t2); }
float heightCubic(vec2 g){
  vec2 i = floor(g); vec2 f = g - i; ivec2 c = ivec2(i) - ivec2(1);
  vec4 wx = crw(f.x), wz = crw(f.y);
  float r = 0.0;
  for (int z = 0; z < 4; z++) r += dot(vec4(hAt(c + ivec2(0, z)), hAt(c + ivec2(1, z)), hAt(c + ivec2(2, z)), hAt(c + ivec2(3, z))), wx) * wz[z];
  return r;
}
vec4 hash4(vec2 p){
  vec4 q = fract(vec4(p.xyxy) * vec4(0.1031, 0.1030, 0.0973, 0.1099));
  q += dot(q, q.wzxy + 33.33);
  return fract((q.xxyz + q.yzzw) * q.zywx);
}
void kill(){ gl_Position = vec4(2.0, 2.0, 2.0, 1.0); v_wpos = vec3(0.0); v_q = vec2(0.0); v_h = vec4(0.0); v_top = 0.0; }
void main(){
  float s = u_fl.x;
  int ix = gl_InstanceID % u_n, iz = gl_InstanceID / u_n;
  vec2 origin = floor(u_camPos.xz / s) * s - float(u_n / 2) * s;
  vec2 cellId = floor(origin / s) + vec2(ix, iz);
  vec4 h = hash4(cellId + 17.3);
  vec2 p = (cellId + h.xy) * s;
  float d = distance(p, u_camPos.xz);
  if (d > u_fl.y) { kill(); return; }
  float field = 0.0;
  for (int i = 0; i < 4; i++) {
    if (u_fields[i].z <= 0.0) continue;
    float fd = distance(p, u_fields[i].xy) + (vnoise(p * 0.08) - 0.5) * u_fields[i].z * 0.5;
    field = max(field, 1.0 - smoothstep(u_fields[i].z * 0.7, u_fields[i].z, fd));
  }
  vec2 g = (p - u_grid.xx) / u_grid.y;
  float dens = texture(u_density, (g + 0.5) / u_grid.z).r;
  float want = dens * (u_fl.z * (0.4 + 1.2 * vnoise(p * 0.15)) + u_fl.w * field);
  if (h.z > want) { kill(); return; }
  if (fract(h.w * 13.7) > 1.0 - smoothstep(u_fl.y * 0.6, u_fl.y, d)) { kill(); return; }
  vec2 wv = textureLod(u_waterLv, (p + 852.5) * (1.0 / 1705.0), 0.0).rg;
  float y0 = heightCubic(g);
  if (wv.g > 0.25) { kill(); return; }  // no flowers standing in lakes or rivers
  vec4 cc = u_viewProj * vec4(p.x, y0 + 0.2, p.y, 1.0);
  if (cc.w < -0.5 || abs(cc.x) > cc.w * 1.1 + 0.5) { kill(); return; }
  float W = mix(0.13, 0.22, fract(h.x * 9.1)), H = mix(0.28, 0.6, fract(h.y * 5.3));   // heads ~2x the old size: readable from a few metres
  vec2 vd = normalize(p - u_camPos.xz + vec2(1e-4));
  vec2 side = vec2(-vd.y, vd.x);
  float t = a_pos.y * 0.5 + 0.5;
  float sway = sin(u_windT * 2.1 + p.x * 0.7 + p.y * 0.5) * u_windS * 0.04 * t * t;
  vec2 xz = p + side * a_pos.x * W * 0.5 + u_windDir * sway;
  v_wpos = vec3(xz.x, y0 + t * H, xz.y);
  v_q = vec2(a_pos.x, t * H / (W * 0.5));   // half-width units: the head is a unit circle at the top
  v_top = H / (W * 0.5);
  v_h = h;
  gl_Position = u_viewProj * vec4(v_wpos, 1.0);
}
)";
const char* FLOWER_FS = R"(
in vec3 v_wpos;
in vec2 v_q;
in vec4 v_h;
in float v_top;
out vec4 fragColor;
vec3 petalCol(float k){
  if (k < 0.16) return vec3(0.62, 0.04, 0.04);   // red
  if (k < 0.32) return vec3(0.86, 0.62, 0.03);   // yellow
  if (k < 0.45) return vec3(0.82, 0.8, 0.75);    // white
  if (k < 0.58) return vec3(0.28, 0.07, 0.55);   // purple
  if (k < 0.7) return vec3(0.08, 0.16, 0.68);    // blue
  if (k < 0.84) return vec3(0.86, 0.26, 0.42);   // pink
  return vec3(0.88, 0.28, 0.02);                 // orange
}
void main(){
  g_hwVel = vec4(0.0, 0.0, 2.0, 1.0);  // moving thing without its own motion vector: temporal upscaling trusts this frame more
  vec2 c = vec2(v_q.x, v_q.y - (v_top - 1.0));
  float r = length(c);
  float n = 4.0 + floor(fract(v_h.x * 3.7) * 5.0);
  float th = atan(c.x, c.y);
  float pr = 0.55 + 0.45 * pow(abs(cos(th * n * 0.5)), 0.7);
  bool head = r < pr;
  bool stem = abs(v_q.x) < 0.09 && v_q.y < v_top - 0.6;
  if (!head && !stem) discard;
  vec3 alb = petalCol(fract(v_h.w * 7.31 + v_h.z * 3.17));
  alb *= 0.8 + 0.3 * smoothstep(0.0, 0.8, r);
  if (head && r < 0.28) alb = fract(v_h.y * 11.0) < 0.6 ? vec3(0.75, 0.5, 0.02) : vec3(0.12, 0.07, 0.03);
  if (!head) alb = vec3(0.09, 0.2, 0.04);
  vec3 nn = normalize(vec3(c.x * 0.3, 1.0, 0.4));
  float sh = shadowAt(v_wpos, vec3(0.0, 1.0, 0.0));
  vec3 col = outColor(lambert(alb, nn, sh));
  float dpt = distance(v_wpos, u_camPos);
  col = mix(col, fogTint(v_wpos), fogGround(v_wpos, dpt));
  fragColor = vec4(col, 1.0);
}
)";

const char* LEAF_FS = R"(
in vec3 v_wpos;
in float v_depth;
in vec2 v_uv;
in vec4 v_h;
uniform float u_leafAut;
out vec4 fragColor;
// leaf silhouette in local coords: q.y along leaf (-1 stem .. 1 tip), q.x across. returns signed inside (>0 inside)
float leafShape(vec2 q, float kind){
  float y = q.y * 0.5 + 0.5;
  if (y < 0.0 || y > 1.0) return -1.0;
  float w;
  if (kind < 0.33) {            // ovate, pointed tip, fine teeth
    w = 0.48 * pow(sin(y * 3.14159), 0.75) * (1.15 - 0.5 * y) * (1.0 + 0.06 * sin(y * 60.0));
  } else if (kind < 0.66) {     // oak: rounded lobes
    w = 0.5 * pow(sin(y * 3.14159), 0.55) * (0.62 + 0.38 * abs(sin(y * 14.0 + 0.4))) * (1.0 - 0.2 * y);
  } else {                      // maple: five pointed lobes (polar)
    vec2 c = vec2(q.x, q.y + 0.25);
    float r = length(c), th = atan(c.x, c.y);
    if (abs(th) > 2.6) return -1.0;
    float lob = 0.42 + 0.5 * pow(abs(cos(th * 2.5)), 0.6);
    return lob * 0.85 - r;
  }
  return w - abs(q.x);
}
void main(){
  vec2 q = v_uv;
  float kind = fract(v_h.x * 7.3 + v_h.y * 2.9);
  float inside = leafShape(q, kind);
  float stem = step(abs(q.x), 0.035) * step(q.y, -0.9) * step(-1.2, q.y);
  if (inside < 0.0 && stem < 0.5) discard;
  float k = fract(v_h.z * 17.3 + v_h.y * 3.1);
  vec3 c0 = vec3(0.62, 0.16, 0.03), c1 = vec3(0.8, 0.38, 0.05), c2 = vec3(0.74, 0.56, 0.1), c3 = vec3(0.34, 0.18, 0.07), c4 = vec3(0.22, 0.13, 0.06);
  vec3 alb = k < 0.25 ? c0 : k < 0.5 ? c1 : k < 0.68 ? c2 : k < 0.86 ? c3 : c4;
  // outside autumn the litter is last year's leaves and needles: browns and greys, not fresh orange
  alb = mix(alb, mix(vec3(0.3, 0.21, 0.12), vec3(0.42, 0.33, 0.2), fract(v_h.w * 7.7)), 1.0 - u_leafAut);
  // decay: brown spots and drier edges on older leaves
  float spot = smoothstep(0.62, 0.7, vnoise(v_wpos.xz * 40.0 + v_h.xy * 9.0));
  alb = mix(alb, c4, spot * 0.6);
  alb *= 0.82 + 0.3 * fract(v_h.w * 29.0);
  float rib = 1.0 - 0.28 * smoothstep(0.04, 0.0, abs(q.x));
  float vt = q.y * 4.0 - abs(q.x) * 3.0;
  float vein = 1.0 - 0.12 * smoothstep(0.1, 0.0, abs(fract(vt) - 0.5));
  float edge = mix(0.65, 1.0, smoothstep(0.0, 0.06, inside));
  float curl = mix(0.82, 1.06, smoothstep(0.0, 0.4, abs(q.x)));     // edges catch more light than the creased middle
  alb *= rib * vein * edge * curl;
  if (stem > 0.5) alb = c4;
  alb = mix(alb, vec3(0.85, 0.88, 0.92), u_snow * 0.8);
  vec3 n = normalize(vec3(q.x * 0.35, 1.0, 0.0));
  float sh = shadowAt(v_wpos, vec3(0.0, 1.0, 0.0));
  vec3 c = outColor(lambert(alb, n, sh));
  c = mix(c, fogTint(v_wpos), fogGround(v_wpos, v_depth));
  c += lampHaze(v_wpos);   // v1.3.27
  fragColor = vec4(c, 1.0);
}
)";

GLuint g_vao = 0, g_vbo = 0, g_leafVao = 0, g_leafVbo = 0;
GLuint g_meshVbo = 0; int g_meshN = 0, g_meshN1 = 0, g_meshN2 = 0, g_meshW0 = 0, g_meshW1 = 0;   // v1.3.12: 3D blade clump; v1.3.13: + mid clump (10 wider blades) after it
GLuint g_grassTex = 0;
const bool g_farBlades = std::getenv("HW_FARGRASS") != nullptr;  // HW_FARGRASS=1: old far blade rings back  // assets/textures/grass_atlas.png: 8 real blades + 4 composed clumps (built offline from Foliage001)
Texture g_density;
// where fallen leaves may lie: not on roads, trails, river banks, lake shores or mountainsides (1 = allowed)
Texture g_litterMask;
int g_lastBlades = 0;

struct Ring { float spacing, rIn, rOut, fade, width, height, density; };

std::vector<uint8_t> g_densCpu;
const int GT = 64;
// ---- v1.3.18: GPU grass culling. Each visible tile's instances go through a compute pass first: anything the vertex
// shader would throw away anyway (outside this ring's band, thinned by density or the ring-edge dither, off screen) is
// dropped before any vertex work, and the survivors are drawn with an indirect command. Before this ~4M grass
// vertices per frame were shaded and then discarded (16 ms of a laptop P600's frame).
const char* GRASS_CULL_CS = R"(
layout(local_size_x = 64) in;
struct GI { vec4 b0; vec4 b1; };
layout(std430, binding = 0) readonly buffer InB { GI inst[]; };
layout(std430, binding = 1) writeonly buffer OutB { GI outI[]; };
layout(std430, binding = 2) buffer CmdB { uint cmd[]; };
uniform uint u_n, u_out0, u_cmd;
uniform vec3 u_cp;
uniform vec4 u_ring;
uniform float u_ringIn, u_dens;
uniform mat4 u_vp;
uniform float u_wildSel, u_snowC, u_wildForceC;
uniform sampler2D u_detailMapC;   // same textures and maths as the vertex shader's wild-meadow split (v1.3.27)
uniform sampler2D u_noiseTexC;
float vnz(vec2 q){ vec2 i = floor(q), f = fract(q); f = f * f * (3.0 - 2.0 * f); return textureLod(u_noiseTexC, (i + f + 0.5) * (1.0 / 256.0), 0.0).r; }
void main(){
  uint i = gl_GlobalInvocationID.x;
  if (i >= u_n) return;
  GI g = inst[i];
  vec2 p = g.b0.xz; vec4 h = g.b1;
  float d = distance(p, u_cp.xz);
  if (d > u_ring.z || d < u_ring.y - u_ringIn) return;
  if (h.z > g.b0.w * u_dens) return;
  if (u_wildSel > 0.5) {
    float wW = smoothstep(0.84, 0.95, textureLod(u_detailMapC, (p + 852.5) * (1.0 / 1705.0), 0.0).r) * smoothstep(0.40, 0.62, vnz(p * 0.016)) * (1.0 - u_snowC);
    if (u_wildForceC > 0.5) wW = 1.0;
    bool isW = fract(h.x * 13.7 + h.w * 3.1) < wW;
    if ((u_wildSel > 1.5) != isW) return;
  }
  float fade = u_ring.w;
  float ringK = (1.0 - smoothstep(u_ring.z - fade, u_ring.z, d)) * (u_ring.y > 0.0 ? smoothstep(u_ring.y - u_ringIn, u_ring.y, d) : 1.0);
  if (fract(h.x * 17.31 + h.z * 5.77 + h.w * 3.3) > ringK) return;
  vec4 cc = u_vp * vec4(p.x, g.b0.y + 0.3, p.y, 1.0);
  float m = cc.w * 1.15 + 1.5;
  if (cc.w < -1.0 || abs(cc.x) > m || cc.y > m * 1.2 + 2.0 || cc.y < -m * 1.2 - 2.0) return;
  uint k = atomicAdd(cmd[u_cmd * 4u + 1u], 1u);
  outI[u_out0 + k] = g;
}
)";
GLuint g_gcProg = 0, g_gcOut = 0, g_gcCmd = 0;
size_t g_gcOutCap = 0, g_gcCmdCap = 0;
int g_gcState = -1;   // -1 unknown, 0 off, 1 on
bool gcAvailable() {
  if (g_gcState < 0) {
    g_gcState = 0;
    if (gfx::hasCompute() && !std::getenv("HW_NOGRASSCULL")) {
      g_gcProg = gfx::compileCompute(GRASS_CULL_CS);
      if (g_gcProg) { g_gcState = 1; std::printf("grass gpu culling: on\n"); }
    }
  }
  return g_gcState == 1;
}

// v1.3.24: stone paths the player laid: rotated 2 m squares, rasterised into a 256x256 mask (0.5 m texels) around the
// camera; rebuilt when the paths change or the camera has moved 24 m
std::vector<std::array<float, 4>> g_clearRects;   // x, z, rotation, half size
bool g_clearDirty = true;
GLuint g_clearTex = 0;
float g_clearX0 = 0, g_clearZ0 = 0;
const float CLEAR_SPAN = 128.0f;
const int CLEAR_N = 256;
void updateClearMask(float cx, float cz) {
  float ox = cx - CLEAR_SPAN * 0.5f, oz = cz - CLEAR_SPAN * 0.5f;
  if (!g_clearDirty && g_clearTex && std::fabs(ox - g_clearX0) < 24 && std::fabs(oz - g_clearZ0) < 24) return;
  g_clearDirty = false;
  ox = std::floor(ox / 8) * 8; oz = std::floor(oz / 8) * 8;
  g_clearX0 = ox; g_clearZ0 = oz;
  std::vector<uint8_t> m((size_t)CLEAR_N * CLEAR_N, 0);
  const float tx = CLEAR_SPAN / CLEAR_N;
  for (auto& r : g_clearRects) {
    float c = std::cos(r[2]), sn = std::sin(r[2]), hs = r[3] + 0.1f, rad = hs * 1.42f;
    int i0 = (int)std::floor((r[0] - rad - ox) / tx), i1 = (int)std::ceil((r[0] + rad - ox) / tx);
    int j0 = (int)std::floor((r[1] - rad - oz) / tx), j1 = (int)std::ceil((r[1] + rad - oz) / tx);
    for (int j = std::max(0, j0); j <= std::min(CLEAR_N - 1, j1); j++)
      for (int i = std::max(0, i0); i <= std::min(CLEAR_N - 1, i1); i++) {
        float wx = ox + (i + 0.5f) * tx - r[0], wz = oz + (j + 0.5f) * tx - r[1];
        float lx = wx * c - wz * sn, lz = wx * sn + wz * c;
        if (std::fabs(lx) < hs && std::fabs(lz) < hs) m[(size_t)j * CLEAR_N + i] = 255;
      }
  }
  if (!g_clearTex) glGenTextures(1, &g_clearTex);
  glActiveTexture(GL_TEXTURE24);
  glBindTexture(GL_TEXTURE_2D, g_clearTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, CLEAR_N, CLEAR_N, 0, GL_RED, GL_UNSIGNED_BYTE, m.data());
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glActiveTexture(GL_TEXTURE0);
}

struct GTile { GLuint vbo = 0; int n = 0; uint64_t used = 0; size_t bytes = 0; };
std::unordered_map<uint64_t, GTile> g_tiles;
size_t g_tileBytes = 0;
uint64_t g_frame = 0;
GLuint g_bladeVao = 0;

float densAt(float x, float z) {
  float gx = (x - GRID_MIN) / GRID_STEP, gz = (z - GRID_MIN) / GRID_STEP;
  int ix = (int)std::floor(gx), iz = (int)std::floor(gz);
  float fx = gx - ix, fz = gz - iz;
  auto at = [](int i, int j) { i = std::max(0, std::min(GRID_N - 1, i)); j = std::max(0, std::min(GRID_N - 1, j)); return g_densCpu[(size_t)j * GRID_N + i] / 255.0f; };
  return (at(ix, iz) * (1 - fx) + at(ix + 1, iz) * fx) * (1 - fz) + (at(ix, iz + 1) * (1 - fx) + at(ix + 1, iz + 1) * fx) * fz;
}

void hash4(float px, float py, float o[4]) {
  float q[4] = {px * 0.1031f, py * 0.1030f, px * 0.0973f, py * 0.1099f};
  for (float& v : q) v -= std::floor(v);
  float dd = q[0] * (q[3] + 33.33f) + q[1] * (q[2] + 33.33f) + q[2] * (q[0] + 33.33f) + q[3] * (q[1] + 33.33f);
  for (float& v : q) v += dd;
  float a[4] = {q[0] + q[1], q[0] + q[2], q[1] + q[2], q[2] + q[3]}, b[4] = {q[2], q[1], q[3], q[0]};
  for (int i = 0; i < 4; i++) { o[i] = a[i] * b[i]; o[i] -= std::floor(o[i]); }
}

int g_newTiles = 0;
bool g_noCap = false;  // loading screen: build every tile around the player at once

// grass tile blade lists are built on a worker thread (terrain height lookups per blade are the expensive part);
// the main thread only uploads finished lists, so walking into new ground no longer costs frame time
struct TileJob { uint64_t key; int ring; float s; int tx, tz; };
struct TileDone { uint64_t key; std::vector<float> v; };
std::mutex g_tq;
std::condition_variable g_tcv;
std::deque<TileJob> g_jobs;
std::vector<TileDone> g_done;
std::unordered_set<uint64_t> g_pending;
std::thread g_tileWorker;
std::atomic<bool> g_tileStop{false};

std::vector<float> buildTileData(float s, int tx, int tz) {
  std::vector<float> v;
  v.reserve(GT * GT * 8);
  for (int j = 0; j < GT; j++)
    for (int i = 0; i < GT; i++) {
      float cx = (float)(tx * GT + i), cz = (float)(tz * GT + j);
      float h[4];
      hash4(cx, cz, h);
      float x = (cx + h[0]) * s, z = (cz + h[1]) * s;
      if (std::fabs(x) > MAP_HALF || std::fabs(z) > MAP_HALF) continue;
      float dn = densAt(x, z);
      if (h[2] > dn) continue;
      static const bool keepBare = std::getenv("HW_NOHILL") != nullptr;  // A/B measurement switch
      if (!keepBare && envmap::bareAt(x, z) > 0.69f) continue;  // bare-earth patch: the shader would shrink it to a 5% stub anyway
      float y = world::getTerrainHeight(x, z);
      float b[8] = {x, y, z, dn, h[0], h[1], h[2], h[3]};
      v.insert(v.end(), b, b + 8);
    }
  return v;
}

void tileWorkerLoop() {
  while (!g_tileStop) {
    TileJob j;
    {
      std::unique_lock<std::mutex> lk(g_tq);
      g_tcv.wait(lk, [] { return g_tileStop || !g_jobs.empty(); });
      if (g_tileStop) return;
      j = g_jobs.front();
      g_jobs.pop_front();
    }
    auto t0 = std::chrono::steady_clock::now();
    std::vector<float> v = buildTileData(j.s, j.tx, j.tz);
    static const bool dbg = std::getenv("HW_TILEDBG") != nullptr;
    if (dbg) { size_t q; { std::lock_guard<std::mutex> lk(g_tq); q = g_jobs.size(); } std::printf("tile ring %d %.2f ms queue %zu\n", j.ring, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), q); }
    std::lock_guard<std::mutex> lk(g_tq);
    g_done.push_back({j.key, std::move(v)});
  }
}

GTile& storeTile(uint64_t key, const std::vector<float>& v) {
  GTile& t = g_tiles[key];
  t.used = g_frame;
  t.n = (int)(v.size() / 8);
  t.bytes = v.size() * 4;
  glGenBuffers(1, &t.vbo);
  glBindBuffer(GL_ARRAY_BUFFER, t.vbo);
  glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)std::max<size_t>(t.bytes, 4), v.empty() ? nullptr : v.data(), GL_STATIC_DRAW);
  g_tileBytes += t.bytes;
  gfx::addBufferBytes((long long)t.bytes);
  return t;
}

void drainTiles() {
  std::vector<TileDone> done;
  { std::lock_guard<std::mutex> lk(g_tq); done.swap(g_done); }
  for (auto& d : done) {
    g_pending.erase(d.key);
    if (!g_tiles.count(d.key)) storeTile(d.key, d.v);
  }
}

int g_syncBuilds = 0;  // per frame: tiles built right away because they were missing in plain view
GTile* tileFor(int ring, float s, int tx, int tz, bool prewarm = false, bool urgent = false) {
  uint64_t key = ((uint64_t)ring << 56) ^ ((uint64_t)(uint32_t)(tx + 100000) << 28) ^ (uint64_t)(uint32_t)(tz + 100000);
  auto it = g_tiles.find(key);
  if (it != g_tiles.end()) { it->second.used = g_frame; return &it->second; }
  if (g_noCap || !g_tileWorker.joinable()) { g_newTiles++; return &storeTile(key, buildTileData(s, tx, tz)); }  // loading: synchronous
  // a near tile in plain view that still isn't there: build it now (~1-2 ms, rare) - a whole patch of grass
  // appearing in front of the player is far worse than one slightly longer frame
  if (urgent && g_syncBuilds < 2) {
    g_syncBuilds++;
    { std::lock_guard<std::mutex> lk(g_tq); for (auto q = g_jobs.begin(); q != g_jobs.end(); ++q) if (q->key == key) { g_jobs.erase(q); break; } }
    g_pending.erase(key);
    return &storeTile(key, buildTileData(s, tx, tz));
  }
  std::lock_guard<std::mutex> lk(g_tq);
  if (g_pending.insert(key).second) {
    if (prewarm) g_jobs.push_back({key, ring, s, tx, tz});
    else g_jobs.push_front({key, ring, s, tx, tz});  // visible tiles jump the queue
    g_tcv.notify_one();
  } else if (!prewarm) {
    // already queued as a prewarm job (at the back, behind far tiles): move it to the front now it's in view
    for (auto q = g_jobs.begin(); q != g_jobs.end(); ++q)
      if (q->key == key) { TileJob j = *q; g_jobs.erase(q); g_jobs.push_front(j); break; }
  }
  return nullptr;
}

void evictTiles() {
  const size_t CAP = 64u << 20;
  if (g_tileBytes <= CAP) return;
  std::vector<std::pair<uint64_t, uint64_t>> order;
  for (auto& kv : g_tiles) if (kv.second.used + 2 < g_frame) order.push_back({kv.second.used, kv.first});
  std::sort(order.begin(), order.end());
  for (auto& o : order) {
    if (g_tileBytes <= CAP * 3 / 4) break;
    GTile& t = g_tiles[o.second];
    glDeleteBuffers(1, &t.vbo);
    g_tileBytes -= t.bytes;
    gfx::addBufferBytes(-(long long)t.bytes);
    g_tiles.erase(o.second);
  }
}

}  // namespace

namespace grass {
void setPreload(bool on) {
  g_noCap = on;
  if (!on && !g_tileWorker.joinable()) g_tileWorker = std::thread(tileWorkerLoop);  // loading done: build on the worker from now on
}

void init() {
  {
    int w = 0, h = 0;
    std::vector<uint8_t> px = assets::loadImageRGBA("textures/grass_atlas.png", w, h);
    if (!px.empty()) {
      glGenTextures(1, &g_grassTex);
      glBindTexture(GL_TEXTURE_2D, g_grassTex);
      glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
      glTexImage2D(GL_TEXTURE_2D, 0, gfx::hasS3TC() ? 0x83F3 /* DXT5: keeps the blade edges */ : GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
      glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
      glGenerateMipmap(GL_TEXTURE_2D);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glBindTexture(GL_TEXTURE_2D, 0);
      gfx::addBufferBytes((long long)w * h * (gfx::hasS3TC() ? 1 : 4) * 4 / 3);
    } else std::fprintf(stderr, "grass atlas missing: plain blades\n");
  }
  const float V[] = {-0.5f, 0, 0.5f, 0, -0.42f, 0.3f, 0.42f, 0.3f, -0.28f, 0.62f, 0.28f, 0.62f, 0, 1,
                     -0.5f, 0, 0.5f, 0, -0.34f, 0.5f, 0.34f, 0.5f, 0, 1,
                     -0.5f, 0, 0.5f, 0, 0, 1,
                     -0.5f, 0, 0.5f, 0, -0.5f, 0.5f, 0.5f, 0.5f, -0.5f, 1, 0.5f, 1,
                     -0.5f, 0, 0.5f, 0, 0, 1, -0.5f, 0, 0.5f, 0, 0, 1, -0.5f, 0, 0.5f, 0, 0, 1,  // 7-, 5-, 3-vertex blades, 6-vertex textured strip, 3-blade far tuft (triangles)
                     // v1.3.6: two crossed cards fixed in the world (x + 4 marks the second card): still 4 triangles a clump
                     -0.5f, 0, 0.5f, 0, 0.5f, 1, -0.5f, 0, 0.5f, 1, -0.5f, 1,
                     3.5f, 0, 4.5f, 0, 4.5f, 1, 3.5f, 0, 4.5f, 1, 3.5f, 1,
                     7.5f, 0, 8.5f, 0, 8.5f, 1, 7.5f, 0, 8.5f, 1, 7.5f, 1};   // v1.3.7: third card (x + 8)
  glGenVertexArrays(1, &g_vao);
  glBindVertexArray(g_vao);
  glGenBuffers(1, &g_vbo);
  glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof V, V, GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
  glBindVertexArray(0);
  std::vector<uint8_t> d((size_t)GRID_N * GRID_N);
  for (int j = 0; j < GRID_N; j++)
    for (int i = 0; i < GRID_N; i++) {
      float x = GRID_MIN + i * GRID_STEP, z = GRID_MIN + j * GRID_STEP;
      float v = std::fabs(x) > MAP_HALF || std::fabs(z) > MAP_HALF ? 0 : forest::grassDensity(x, z);
      d[(size_t)j * GRID_N + i] = (uint8_t)std::lround(clampf(v, 0, 1) * 255);
    }
  g_density = uploadTextureR8(d.data(), GRID_N, GRID_N, true);
  g_densCpu = d;
  {
    std::vector<uint8_t> m((size_t)GRID_N * GRID_N);
    for (int j = 0; j < GRID_N; j++)
      for (int i = 0; i < GRID_N; i++) {
        float x = GRID_MIN + i * GRID_STEP, z = GRID_MIN + j * GRID_STEP;
        bool ok = std::fabs(x) < MAP_HALF && std::fabs(z) < MAP_HALF;
        if (ok) {
          RiverHit rq = world::riverQuery(x, z);
          ok = rq.d > rq.hw + 7 && world::lakeAt(x, z, 7) < 0 && world::pathDistance(x, z) > 4.5f && world::nearRoute(x, z) > 6.0f &&
               world::mountainFactor(x, z) < 0.15f && world::localSlope(x, z) < 0.45f;
        }
        // v1.3.4: leaves lie where trees stand: none in open meadows and clearings (the shader kills below 0.6, so
        // forest density from ~0.35 up gets litter, thickening into the woods)
        float tk = ok ? clampf((world::forestDensity(x, z) - 0.2f) / 0.25f, 0, 1) : 0.0f;
        m[(size_t)j * GRID_N + i] = (uint8_t)std::lround(tk * 255);
      }
    g_litterMask = uploadTextureR8(m.data(), GRID_N, GRID_N, true);
  }
  glGenVertexArrays(1, &g_bladeVao);
  glBindVertexArray(g_bladeVao);
  glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
  glEnableVertexAttribArray(6);
  glVertexAttribDivisor(6, 1);
  glEnableVertexAttribArray(7);
  glVertexAttribDivisor(7, 1);
  {   // v1.3.12: the 3D clump mesh (attributes 1-2, per vertex)
    std::vector<uint8_t> mb;
    if (FILE* fp = std::fopen(platform::assetPath("models/grass_clump.bin").c_str(), "rb")) { std::fseek(fp, 0, SEEK_END); long sz = std::ftell(fp); std::fseek(fp, 0, SEEK_SET); mb.resize(sz > 0 ? (size_t)sz : 0); if (!mb.empty() && std::fread(mb.data(), 1, mb.size(), fp) != mb.size()) mb.clear(); std::fclose(fp); }
    if (mb.size() > 4) {
      int32_t n = 0; std::memcpy(&n, mb.data(), 4);
      if (n > 0 && mb.size() >= 4 + (size_t)n * 32) {
        int32_t n1 = 0;
        size_t o1 = 4 + (size_t)n * 32;
        if (mb.size() >= o1 + 4) { std::memcpy(&n1, mb.data() + o1, 4); if (n1 < 0 || mb.size() < o1 + 4 + (size_t)n1 * 32) n1 = 0; }
        std::vector<uint8_t> vb(mb.begin() + 4, mb.begin() + o1);
        if (n1 > 0) vb.insert(vb.end(), mb.begin() + o1 + 4, mb.begin() + o1 + 4 + (size_t)n1 * 32);
        int32_t n2 = 0;   // v1.3.19: far clump (5 broad blades) for the 16-54 m ring
        size_t o2 = o1 + 4 + (size_t)n1 * 32;
        if (n1 > 0 && mb.size() >= o2 + 4) { std::memcpy(&n2, mb.data() + o2, 4); if (n2 < 0 || mb.size() < o2 + 4 + (size_t)n2 * 32) n2 = 0; }
        if (n2 > 0) vb.insert(vb.end(), mb.begin() + o2 + 4, mb.begin() + o2 + 4 + (size_t)n2 * 32);
        g_meshN2 = n2;
        // v1.3.27: wild-grass clumps (long thin arching blades) for open meadows: near and mid versions
        size_t o3 = o2 + 4 + (size_t)n2 * 32;
        int32_t nw[2] = {0, 0};
        for (int k = 0; k < 2 && n2 > 0; k++) {
          if (mb.size() < o3 + 4) break;
          std::memcpy(&nw[k], mb.data() + o3, 4);
          if (nw[k] <= 0 || mb.size() < o3 + 4 + (size_t)nw[k] * 32) { nw[k] = 0; break; }
          vb.insert(vb.end(), mb.begin() + o3 + 4, mb.begin() + o3 + 4 + (size_t)nw[k] * 32);
          o3 += 4 + (size_t)nw[k] * 32;
        }
        if (nw[1] > 0) { g_meshW0 = nw[0]; g_meshW1 = nw[1]; }
        glGenBuffers(1, &g_meshVbo);
        glBindBuffer(GL_ARRAY_BUFFER, g_meshVbo);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)vb.size(), vb.data(), GL_STATIC_DRAW);
        g_meshN1 = n1;
        glEnableVertexAttribArray(1);
        glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, (void*)0);
        glEnableVertexAttribArray(2);
        glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, 32, (void*)16);
        g_meshN = n;
      }
    } else std::fprintf(stderr, "grass clump mesh missing: cards only\n");
  }
  glBindVertexArray(0);
  const float Q[] = {-1, -1, 1, -1, -1, 1, 1, 1};
  glGenVertexArrays(1, &g_leafVao);
  glBindVertexArray(g_leafVao);
  glGenBuffers(1, &g_leafVbo);
  glBindBuffer(GL_ARRAY_BUFFER, g_leafVbo);
  glBufferData(GL_ARRAY_BUFFER, sizeof Q, Q, GL_STATIC_DRAW);
  glEnableVertexAttribArray(0);
  glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 8, nullptr);
  glBindVertexArray(0);
}

void draw() {
  drainTiles();
  float R = g_settings.fullMap ? 220.0f : std::max(40.0f, g_settings.grassRadius * 3.3f);
  const float weatherK = (1.0f - 0.3f * season.snow) * (1.0f - 0.3f * sky::rainAmount());
  // near rings never follow the automatic quality: their edge sits a few metres ahead, so a moving radius made grass
  // visibly grow and vanish in front of the player whenever detail adjusted. Only the far rings scale, and slowly.
  static float RnS = -1;
  const float RnT = R * weatherK;
  RnS = RnS < 0 ? RnT : RnS + clampf(RnT - RnS, -0.05f, 0.05f);  // ~1.5 m/s: radius changes (auto quality, rain) creep
  const float Rn = RnS;
  float Rt = R * (0.5f + 0.5f * forest::detailLevel()) * g_settings.grassAuto * weatherK;
  static float Rs = -1;
  Rs = Rs < 0 ? Rt : Rs + clampf(Rt - Rs, -0.15f, 0.15f);  // eases ~4 m/s: the far edge creeps under the haze
  R = std::max(Rs, Rn * 0.55f + 10.0f);
  float RF = std::max(R + 40.0f, 300.0f * std::min(1.5f, g_settings.drawDist() / 2.0f));
  if (!g_settings.fullMap) RF = std::max(R + 10.0f, std::min(RF, envmap::g_cullQ));  // far blades end where the haze is opaque
  const float cs = g_grassTex ? 1.6f : 1.0f;  // clump cards carry 15-30 blades each: fewer far instances for the same density
  // 3D blades only within ~48 m: beyond that the photo grass on the ground carries the look (Far Cry-style)
  // v1.3.12: ring 0 = real 3D blade clumps out to ~10 m; photo cards from there
  static const float forceNear = std::getenv("HW_GRASSNEAR") ? (float)std::atof(std::getenv("HW_GRASSNEAR")) : 0.0f;   // test hook
  const float RM = g_meshN ? (forceNear > 0 ? forceNear : g_budgetGrassNear) : 0.0f;   // v1.3.21: 8 m, 5 m while the GPU budget is at level 2+
  // v1.3.17: the mid 3D ring ends at 16 m (was ~24 m at 0.30 m spacing: 16 ms of grass on a laptop P600, ~4x the clumps)
  const float RM2 = g_meshN1 ? 16.0f : clampf(Rn * 0.25f, 22.0f, 26.0f);
  Ring rings[5] = {
      {0.24f, 0, std::max(RM, 0.1f), std::max(1.0f, std::min(6.0f, RM - 2.0f)), 0.055f, 0.95f, 1.0f},   // v1.3.21: the blend never reaches the first 2 m   // v1.3.19: 6 m cross-fade into the mid ring (v1.3.17: 4.5, before 3)
      // v1.3.13: with the mid clump this ring is 3D blades too (10 wider blades per clump): no switch to flat cards at 9 m
      g_meshN1 ? Ring{0.42f, RM, RM2, 8, 0.055f, 0.95f, 1.0f}   // v1.3.19: 8 m cross-fade into the far 3D ring
               : Ring{g_grassTex ? 0.26f : 0.17f, RM, clampf(Rn * 0.25f, 22.0f, 26.0f), 6, 0.055f, 0.85f, 1.0f},   // 0.9.73: grass 15% shorter  // dense grass always reaches 22-26 m  // whole-plant cards: ~2.3x fewer near instances
      // outer edge: a long 22 m thinning band ending under the haze, so the edge of the 3D grass never reads as a line
      // of blades appearing in front of the player
      // bigger clumps: 4.9x fewer per m2 than the near ring, so each covers ~2x the area and the ground doesn't
      // suddenly look sparse past the hand-over
      // v1.3.19: 3D too (far clump, 5 broad blades) when the mesh has it: same look as the near grass, no flat photo cards
      g_meshN2 ? Ring{0.5f, RM2, g_farBlades ? Rn * 0.55f : clampf(Rn * 0.6f, 50.0f, 58.0f), 22, 0.1f, 0.95f, 1.0f}
               : Ring{0.36f * cs, RM2, g_farBlades ? Rn * 0.55f : clampf(Rn * 0.6f, 50.0f, 58.0f), 22, 0.1f, 1.2f, 1.0f},
      // far tufts: 3 crossed untextured triangles per instance (~3 tris), from inside the 3D grass's thinning band out
      // to ~150 m, so distant meadows keep a broken grassy surface instead of a flat ground texture
      g_farBlades ? Ring{1.15f * cs, Rn * 0.55f, R, 14, 0.34f, 1.1f, 0.9f}
                  : Ring{1.25f, clampf(Rn * 0.6f, 50.0f, 58.0f) - 8.0f, std::max(90.0f, std::min(RF, 150.0f)), 45, 0.55f, 1.1f, 0.9f},
      {3.0f * cs, R, RF, 40, 0.75f, 1.25f, 0.85f},  // narrower so far blades read as grass, not triangles  // sparse wide blades out to the horizon
  };
  static const std::string vs = std::string(terrain_render::groundCommon()) + GRASS_VS;
  Shader& s = render::program("grassgpu", vs.c_str(), GRASS_FS);
  s.set1i("u_bake", 4);
  s.set1i("u_grassTex", 5);
  s.set1i("u_waterLv", 21);
  s.set1i("u_rockMask", 30);
  updateClearMask(render::cam.pos.x, render::cam.pos.z);
  s.set1i("u_clear", 24);
  s.set3f("u_clearO", g_clearX0, g_clearZ0, CLEAR_SPAN);
  glActiveTexture(GL_TEXTURE24);
  glBindTexture(GL_TEXTURE_2D, g_clearTex);
  glActiveTexture(GL_TEXTURE30);
  glBindTexture(GL_TEXTURE_2D, forest::rockMaskTexture());
  glActiveTexture(GL_TEXTURE0);
  s.set1f("u_texOn", g_grassTex ? 1.0f : 0.0f);
  s.set3f("u_texAvg", 0.515f, 0.627f, 0.255f);  // v1.3.14: another ~11% darker (asked again)  // mean colour of the atlas (tools/make_grass_atlas.py prints it)
  glActiveTexture(GL_TEXTURE5);
  glBindTexture(GL_TEXTURE_2D, g_grassTex);
  s.set4f("u_grid", GRID_MIN, GRID_STEP, (float)GRID_N, 0);
  glActiveTexture(GL_TEXTURE4);
  glBindTexture(GL_TEXTURE_2D, terrain_render::bakeTexture());
  glActiveTexture(GL_TEXTURE0);
  glDisable(GL_CULL_FACE);
  glBindVertexArray(g_bladeVao);
  g_lastBlades = 0;
  g_frame++;
  const Camera& cam = render::cam;
  float snowK = 1.0f - 0.75f * season.snow;
  for (int ri = 0; ri < 5; ri++) {
    if (ri >= 4 && !g_farBlades) continue;
    if (ri == 0 && !g_meshN) continue;
    const Ring& r = rings[ri];
    const int rl = std::max(0, ri - 1);   // the ring's old index (shader rules: >1.5 = outer rings)
    const bool meshRing = ri == 0 || (ri == 1 && g_meshN1 > 0) || (ri == 2 && g_meshN2 > 0);
    s.set1f("u_mesh", meshRing ? 1.0f : 0.0f);
    s.set1f("u_meshSpread", ri == 1 ? 1.6f : ri == 2 ? 2.1f : 1.0f);
    // far ring draws the same photo clumps as the near rings (sparser): plain triangle tufts there changed style at
    // the hand-over and the player saw grass "turn into" proper grass. HW_TUFTS=1 brings the triangle tufts back.
    static const bool useTufts = std::getenv("HW_TUFTS") != nullptr;
    const bool tuft = ri == 3 && !g_farBlades && (useTufts || !g_grassTex);
    static const bool tuftDbg = std::getenv("HW_TUFTDBG") != nullptr;
    s.set1f("u_tuft", tuft ? (tuftDbg ? 2.0f : 1.0f) : 0.0f);
    s.set1f("u_texOn", g_grassTex && !tuft && !meshRing ? 1.0f : 0.0f);
    s.set4f("u_ring", r.spacing, r.rIn, r.rOut, r.fade);
    s.set1f("u_ringIn", tuft ? 14.0f : ri > 0 ? rings[ri - 1].fade : r.fade);
    // v1.3.16: full height again (v1.3.14 cut it to 0.65: the vanishing plants turned out not to be the grass)
    const float GH = 1.0f;
    s.set4f("u_blade", r.width, r.height * GH, r.density * snowK, (float)rl);
    if (ri > 1) { float z[32] = {}; glUniform4fv(s.loc("u_tramp"), 8, z); }  // far rings: no per-blade trample loop
    if (ri <= 1) {
      float tr[24 * 3] = {};
      const Vec3& cp = render::cam.pos;
      // v1.1.16: you push the grass aside too, and it rises again slowly behind you (a short trail of
      // flattened spots that shrink back over ~6 s)
      int n = 0;
      {
        struct TP { float x, z, t; };
        static std::vector<TP> trail;
        const Vec3& pp = E.player.pos;
        float now = (float)E.clock;
        if (trail.empty() || std::hypot(pp.x - trail.back().x, pp.z - trail.back().z) > 0.9f) trail.push_back({pp.x, pp.z, now});
        while (!trail.empty() && now - trail.front().t > 6.0f) trail.erase(trail.begin());
        tr[0] = pp.x; tr[1] = pp.z; tr[2] = 0.55f; n = 1;
        for (int k = (int)trail.size() - 2; k >= 0 && n < 3; k--) {
          float age = now - trail[k].t;
          tr[n * 3] = trail[k].x; tr[n * 3 + 1] = trail[k].z; tr[n * 3 + 2] = 0.55f * (1 - age / 6.0f); n++;
        }
      }
      n += wildlife::nearPositions(cp.x, cp.z, 30, tr + n * 3, 8 - n);
      n += village::nearPositions(cp.x, cp.z, 30, tr + n * 3, 8 - n);
      float u[32] = {};
      for (int i = 0; i < n && i < 8; i++) { u[i * 4] = tr[i * 3]; u[i * 4 + 1] = tr[i * 3 + 1]; u[i * 4 + 2] = tr[i * 3 + 2]; }
      glUniform4fv(s.loc("u_tramp"), 8, u);
    }
    // v1.3.18: GPU culling path (all triangle-list rings; the old strip blades keep the direct path)
    int vFirst = 0, vCount = 0;
    if (ri == 0) { vFirst = 0; vCount = g_meshN; }
    else if (meshRing) { vFirst = ri == 2 ? g_meshN + g_meshN1 : g_meshN; vCount = ri == 2 ? g_meshN2 : g_meshN1; }
    else if (tuft) { vFirst = 21; vCount = 9; }
    else if (g_grassTex) { vFirst = 30; vCount = 18; }
    const bool useGc = vCount > 0 && gcAvailable();
    // v1.3.27: wild meadows: rings 0-1 draw twice through the GPU cull (normal clumps, then the wild clumps); ring 2
    // grows its far tufts taller and paler in the same patches so the meadow reads the same into the distance
    // v1.3.27: wild meadows tried and rejected by the player (the short 3D tufts looked better): kept switched off
    const bool wildRing = false;
    s.set1f("u_wildOn", 0.0f);
    s.set1f("u_wildSel", wildRing ? 1.0f : 0.0f);
    s.set1f("u_selVS", 0.0f);
    static const float wf = std::getenv("HW_WILDALL") ? 1.0f : 0.0f;
    s.set1f("u_wildForce", wf);
    struct GcT { GLuint vbo; int n; };
    std::vector<GcT> gcTiles;
    float ts = GT * r.spacing;
    int tx0 = (int)std::floor((cam.pos.x - r.rOut) / ts), tx1 = (int)std::floor((cam.pos.x + r.rOut) / ts);
    int tz0 = (int)std::floor((cam.pos.z - r.rOut) / ts), tz1 = (int)std::floor((cam.pos.z + r.rOut) / ts);
    for (int tz = tz0; tz <= tz1; tz++)
      for (int tx = tx0; tx <= tx1; tx++) {
        float x0 = tx * ts, z0 = tz * ts, x1 = x0 + ts + r.spacing, z1 = z0 + ts + r.spacing;
        float nx = clampf(cam.pos.x, x0, x1) - cam.pos.x, nz = clampf(cam.pos.z, z0, z1) - cam.pos.z;
        if (nx * nx + nz * nz > r.rOut * r.rOut) continue;
        float fx = std::max(std::fabs(x0 - cam.pos.x), std::fabs(x1 - cam.pos.x)), fz = std::max(std::fabs(z0 - cam.pos.z), std::fabs(z1 - cam.pos.z));
        float inner = std::max(0.0f, r.rIn - r.fade);
        if (fx * fx + fz * fz < inner * inner) continue;
        // tile height bounds never change: computed once (9 terrain lookups) and kept
        static std::unordered_map<uint64_t, std::pair<float, float>> s_bounds;
        uint64_t bk = ((uint64_t)ri << 58) ^ ((uint64_t)(uint32_t)(tx + (1 << 20)) << 29) ^ (uint64_t)(uint32_t)(tz + (1 << 20));
        auto bit = s_bounds.find(bk);
        if (bit == s_bounds.end()) {
          float a = 1e9f, b = -1e9f;
          for (float u : {0.0f, 0.5f, 1.0f})
            for (float v : {0.0f, 0.5f, 1.0f}) {
              float h = world::getTerrainHeight(x0 + (x1 - x0) * u, z0 + (z1 - z0) * v);
              a = std::min(a, h), b = std::max(b, h);
            }
          bit = s_bounds.emplace(bk, std::make_pair(a, b)).first;
        }
        float h0 = bit->second.first, h1 = bit->second.second;
        if (!cam.box({x0, h0 - 4, z0}, {x1, h1 + 6, z1})) continue;
        // urgent: inner ring tiles whose nearest point is well inside the dense grass
        bool urgent = ri <= 2 && nx * nx + nz * nz < (ri <= 1 ? 18.0f * 18.0f : 30.0f * 30.0f);
        GTile* tp = tileFor(ri, r.spacing, tx, tz, false, urgent);
        if (!tp || tp->n <= 0) continue;
        GTile& t = *tp;
        if (useGc) { gcTiles.push_back({t.vbo, t.n}); g_lastBlades += t.n; continue; }
        glBindBuffer(GL_ARRAY_BUFFER, t.vbo);
        glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, 32, (void*)0);
        glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, 32, (void*)16);
        if (ri == 0) glDrawArraysInstanced(GL_TRIANGLES, 0, g_meshN, t.n);
        else if (meshRing) glDrawArraysInstanced(GL_TRIANGLES, ri == 2 ? g_meshN + g_meshN1 : g_meshN, ri == 2 ? g_meshN2 : g_meshN1, t.n);
        else if (tuft) glDrawArraysInstanced(GL_TRIANGLES, 21, 9, t.n);
        else if (g_grassTex) glDrawArraysInstanced(GL_TRIANGLES, 30, 18, t.n);  // v1.3.7: three leaning clump cards (were one card turned to the camera: a starburst seen from above)
        else glDrawArraysInstanced(GL_TRIANGLE_STRIP, ri == 0 ? 0 : 7, ri == 0 ? 7 : 5, t.n);  // all outer rings: tapered 5-vertex blades (3-vertex read as flat triangles)
        gfx::drawCalls++;
        g_lastBlades += t.n;
      }
    for (int wp = 0; wp < (wildRing ? 2 : 1); wp++)
    if (useGc && !gcTiles.empty()) {
      if (wp == 1) {   // v1.3.27: the wild pass: same tiles, the wild clump mesh, only the clumps in wild patches
        vFirst = g_meshN + g_meshN1 + g_meshN2 + (ri == 1 ? g_meshW0 : 0);
        vCount = ri == 1 ? g_meshW1 : g_meshW0;
        s.use();
        s.set1f("u_wildSel", 2.0f);
        s.set1f("u_meshSpread", ri == 1 ? 1.15f : 0.75f);
      }
      size_t total = 0;
      for (auto& g : gcTiles) total += (size_t)g.n;
      if (!g_gcOut) { glGenBuffers(1, &g_gcOut); glGenBuffers(1, &g_gcCmd); }
      if (total > g_gcOutCap) {
        g_gcOutCap = std::max(total * 3 / 2, (size_t)65536);
        glBindBuffer(GL_ARRAY_BUFFER, g_gcOut);
        glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(g_gcOutCap * 32), nullptr, GL_DYNAMIC_DRAW);
      }
      // one command per tile: {vertex count, instance count (filled by the cull pass), first vertex, base instance}
      std::vector<uint32_t> cmds(gcTiles.size() * 4);
      uint32_t off = 0;
      for (size_t k = 0; k < gcTiles.size(); k++) { cmds[k * 4] = (uint32_t)vCount; cmds[k * 4 + 1] = 0; cmds[k * 4 + 2] = (uint32_t)vFirst; cmds[k * 4 + 3] = off; off += (uint32_t)gcTiles[k].n; }
      glBindBuffer(gfx::DRAW_INDIRECT_BUFFER, g_gcCmd);
      if (cmds.size() * 4 > g_gcCmdCap) { g_gcCmdCap = std::max(cmds.size() * 4 * 2, (size_t)4096); glBufferData(gfx::DRAW_INDIRECT_BUFFER, (GLsizeiptr)g_gcCmdCap, nullptr, GL_DYNAMIC_DRAW); }
      glBufferSubData(gfx::DRAW_INDIRECT_BUFFER, 0, (GLsizeiptr)(cmds.size() * 4), cmds.data());
      glUseProgram(g_gcProg);
      static GLint lN = glGetUniformLocation(g_gcProg, "u_n"), lO = glGetUniformLocation(g_gcProg, "u_out0"), lC = glGetUniformLocation(g_gcProg, "u_cmd"),
                   lCp = glGetUniformLocation(g_gcProg, "u_cp"), lR = glGetUniformLocation(g_gcProg, "u_ring"), lRi = glGetUniformLocation(g_gcProg, "u_ringIn"),
                   lD = glGetUniformLocation(g_gcProg, "u_dens"), lVp = glGetUniformLocation(g_gcProg, "u_vp");
      glUniform3f(lCp, cam.pos.x, cam.pos.y, cam.pos.z);
      glUniform4f(lR, r.spacing, r.rIn, r.rOut, r.fade);
      glUniform1f(lRi, tuft ? 14.0f : ri > 0 ? rings[ri - 1].fade : r.fade);
      glUniform1f(lD, r.density * snowK);
      static GLint lWs = glGetUniformLocation(g_gcProg, "u_wildSel"), lSn = glGetUniformLocation(g_gcProg, "u_snowC"),
                   lDm = glGetUniformLocation(g_gcProg, "u_detailMapC"), lNz = glGetUniformLocation(g_gcProg, "u_noiseTexC");
      glUniform1f(lWs, wildRing ? (wp == 1 ? 2.0f : 1.0f) : 0.0f);
      glUniform1f(lSn, season.snow);
      glUniform1i(lDm, 16);   // the global detail map and noise texture units (render.cpp)
      glUniform1i(lNz, 6);
      glUniform1f(glGetUniformLocation(g_gcProg, "u_wildForceC"), std::getenv("HW_WILDALL") ? 1.0f : 0.0f);
      glUniformMatrix4fv(lVp, 1, GL_FALSE, cam.viewProj.m);
      glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 1, g_gcOut);
      glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 2, g_gcCmd);
      off = 0;
      for (size_t k = 0; k < gcTiles.size(); k++) {
        glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 0, gcTiles[k].vbo);
        glUniform1ui(lN, (GLuint)gcTiles[k].n); glUniform1ui(lO, off); glUniform1ui(lC, (GLuint)k);
        gfx::dispatchCompute((GLuint)((gcTiles[k].n + 63) / 64), 1, 1);
        off += (uint32_t)gcTiles[k].n;
      }
      gfx::memoryBarrier(gfx::SHADER_STORAGE_BARRIER | gfx::COMMAND_BARRIER | gfx::VERTEX_ATTRIB_BARRIER);
      s.use();
      glBindVertexArray(g_bladeVao);
      glBindBuffer(GL_ARRAY_BUFFER, g_gcOut);
      glVertexAttribPointer(6, 4, GL_FLOAT, GL_FALSE, 32, (void*)0);
      glVertexAttribPointer(7, 4, GL_FLOAT, GL_FALSE, 32, (void*)16);
      glBindBuffer(gfx::DRAW_INDIRECT_BUFFER, g_gcCmd);
      for (size_t k = 0; k < gcTiles.size(); k++) { gfx::drawArraysIndirect(GL_TRIANGLES, (const void*)(uintptr_t)(k * 16)); gfx::drawCalls++; }
      glBindBuffer(gfx::DRAW_INDIRECT_BUFFER, 0);
      for (int b = 0; b < 3; b++) glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, b, 0);
    }
  }
  g_syncBuilds = 0;
  for (int ri = 0; ri < 5; ri++) {
    if (ri >= 4 && !g_farBlades) continue;
    if (ri == 0 && !g_meshN) continue;
    const Ring& r = rings[ri];
    float ts = GT * r.spacing, R2 = r.rOut + ts * (ri <= 2 ? 2.0f : 1.0f);  // near rings: two tiles of margin (sprinting)
    int tx0 = (int)std::floor((cam.pos.x - R2) / ts), tx1 = (int)std::floor((cam.pos.x + R2) / ts);
    int tz0 = (int)std::floor((cam.pos.z - R2) / ts), tz1 = (int)std::floor((cam.pos.z + R2) / ts);
    for (int tz = tz0; tz <= tz1; tz++)
      for (int tx = tx0; tx <= tx1; tx++) {
        float x0 = tx * ts, z0 = tz * ts;
        float nx = clampf(cam.pos.x, x0, x0 + ts) - cam.pos.x, nz = clampf(cam.pos.z, z0, z0 + ts) - cam.pos.z;
        if (nx * nx + nz * nz > R2 * R2) continue;
        tileFor(ri, r.spacing, tx, tz, true);
      }
  }
  g_newTiles = 0;
  evictTiles();
  glBindVertexArray(0);
  float autK = clampf(season.autumn * 1.1f + season.fall * 0.5f - season.spring * 0.6f - season.dry * 0.4f, 0, 1);
  float amt = std::max(autK, 0.55f * (1 - season.snow));   // v0.9.85: thicker year-round leaf litter (was 0.3)  // a thin brown carpet under trees all year, thick orange in autumn
  float bl = bloom();
  if (bl > 0.03f && false) {   // painted flower cards retired: the 3D flower plants carry spring now
    Shader& f = render::program("flowers", FLOWER_VS, FLOWER_FS);
    f.set1i("u_height", 1);
    f.set1i("u_density", 3);
    f.set1i("u_waterLv", 21);
    f.set4f("u_grid", GRID_MIN, GRID_STEP, (float)GRID_N, 0);
    const float sp = 0.35f, RF = 34;
    int n = (int)std::ceil(2 * RF / sp) + 2;
    f.set4f("u_fl", sp, RF, 0.05f * bl, 0.75f * bl);
    glUniform4fv(f.loc("u_fields"), 4, flowerFields());
    f.set1i("u_n", n);
    glBindVertexArray(g_leafVao);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, n * n);
    gfx::drawCalls++;
    glBindVertexArray(0);
  }
  if (false && amt > 0.03f) {   // v1.3.8: fallen-leaf litter cards removed (they read as loose paper scraps over everything)
    Shader& l = render::program("leaflitter", LEAF_VS, LEAF_FS);
    l.set1i("u_height", 1);
    l.set1i("u_density", 3);
    l.set1i("u_waterLv", 21);
    glActiveTexture(GL_TEXTURE22);
    glBindTexture(GL_TEXTURE_2D, g_litterMask.id);
    glActiveTexture(GL_TEXTURE0);
    l.set1i("u_litterMask", 22);
    l.set4f("u_grid", GRID_MIN, GRID_STEP, (float)GRID_N, 0);
    const float sp = 0.24f, RL = 26;
    int n = (int)std::ceil(2 * RL / sp) + 2;
    l.set4f("u_leaf", sp, RL, amt * 0.75f, 0);
    l.set1f("u_leafAut", autK);
    {   // v1.3.4: the cleared circles within reach of the litter (nearest first, up to 48), a little wider than the clearing
      float bl[48 * 3]; int nb = 0;
      const Vec3& cp = render::cam.pos;
      for (const auto& b : forest::blockers()) {
        if (nb >= 48) break;
        if (hypot2(b.x - cp.x, b.z - cp.z) > RL + b.r + 3) continue;
        bl[nb * 3] = b.x; bl[nb * 3 + 1] = b.z; bl[nb * 3 + 2] = b.r + 1.5f; nb++;
      }
      glUniform3fv(glGetUniformLocation(l.prog, "u_blk"), 48, bl);
      l.set1i("u_nBlk", nb);
    }
    l.set1i("u_n", n);
    glBindVertexArray(g_leafVao);
    glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, n * n);
    gfx::drawCalls++;
    glBindVertexArray(0);
  }
}

int bladeCount() { return g_lastBlades; }
unsigned litterMaskTexture() { return g_litterMask.id; }

void setClearRects(const std::vector<std::array<float, 4>>& r) { g_clearRects = r; g_clearDirty = true; }

float bloom() {
  float summer = clampf(1 - season.spring - season.autumn - season.snow, 0, 1);
  return clampf(season.spring * 1.1f + 0.3f * summer, 0, 1) * (1 - season.snow) * (1 - season.fall);
}

const float* flowerFields() {
  // found once: the most open, flat, dry meadows between the settlement and the mountains, far apart
  static float F[16] = {};
  static bool done = false;
  if (done) return F;
  done = true;
  struct C { float x, z, s; };
  std::vector<C> cand;
  for (float r = SETTLEMENT_RADIUS + 50; r < 300; r += 18)
    for (float a = 0; a < TAU; a += 14.0f / r) {
      float x = std::cos(a) * r, z = std::sin(a) * r;
      if (std::fabs(x) > MAP_HALF - 60 || std::fabs(z) > MAP_HALF - 60) continue;
      float h = world::getTerrainHeight(x, z);
      if (h < 0 || h > 70) continue;
      float score = 0;
      bool ok = true;
      for (int k = 0; k < 9 && ok; k++) {
        float sx = x + (k % 3 - 1) * 14.0f, sz = z + (k / 3 - 1) * 14.0f;
        float sl = world::slopeAt(sx, sz), fd = world::forestDensity(sx, sz);
        if (sl > 0.35f || world::riverMask(sx, sz) > 0.02f || world::lakeAt(sx, sz, 8) >= 0 || world::nearRoute(sx, sz) < 6 || world::pathDistance(sx, sz) < 8) ok = false;
        score += (1 - fd) * 1.0f + (0.35f - sl);
      }
      if (ok) cand.push_back({x, z, score});
    }
  std::sort(cand.begin(), cand.end(), [](const C& a, const C& b) { return a.s > b.s; });
  int n = 0;
  for (auto& c : cand) {
    bool far = true;
    for (int i = 0; i < n; i++) if (hypot2(c.x - F[i * 4], c.z - F[i * 4 + 1]) < 160) far = false;
    if (!far) continue;
    F[n * 4] = c.x; F[n * 4 + 1] = c.z; F[n * 4 + 2] = 26.0f + 8.0f * (n % 2); F[n * 4 + 3] = 0;
    std::printf("flower field %d at %.0f %.0f\n", n, c.x, c.z);
    if (++n >= 4) break;
  }
  return F;
}

void shutdown() {
  if (g_tileWorker.joinable()) { { std::lock_guard<std::mutex> lk(g_tq); g_tileStop = true; } g_tcv.notify_all(); g_tileWorker.join(); }
  if (g_vbo) glDeleteBuffers(1, &g_vbo);
  if (g_vao) glDeleteVertexArrays(1, &g_vao);
  g_density.destroy();
  g_litterMask.destroy();
  if (g_leafVbo) glDeleteBuffers(1, &g_leafVbo);
  if (g_leafVao) glDeleteVertexArrays(1, &g_leafVao);
}

}  // namespace grass
