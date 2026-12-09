#include <chrono>
#include <future>
#include <array>
#include <cstdint>
void hwWritePng(const char* path, int w, int h, const uint8_t* rgb);  // main.cpp
#include "../render/envmap.h"
#include "../game/engine.h"
#include "../render/sky.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include "forest.h"
#include "terrain.h"
#include "../core/noise.h"
#include "../assets/assets.h"
#include "../render/render.h"
#include "../models/shape.h"
#include "../models/temple.h"
#include "../platform/platform.h"
#include "../game/season.h"
#include "shadows.h"
#include <unordered_map>
#include <list>
#include <memory>
#include <functional>
#include <thread>
#include <cstring>
#include <atomic>
#include <algorithm>
#include <mutex>
#include <condition_variable>

extern float g_gpuLoad;   // main.cpp: GPU work / frame budget
extern bool g_resAtFloor;
namespace {

constexpr float CELL = 16;
constexpr size_t CACHE_LIMIT = 800;

enum LayerId { L_GRASS, L_UNDER, L_ROCK, L_TREE };

struct LayerDef {
  LayerId id;
  uint32_t seed;
  std::vector<std::pair<std::string, float>> files;
  int slots;
  std::function<float(float, float, float)> chance;
  float scaleLo, scaleHi;
  std::function<float()> radius;
  float fadeStart;
  float farKeep;
  float colorFloor;
};

struct Item { float x, y, z, rot, scale, keep; uint16_t file; };

std::vector<LayerDef> LAYERS;

struct CellKey {
  int layer, cx, cz;
  bool operator==(const CellKey& o) const { return layer == o.layer && cx == o.cx && cz == o.cz; }
};
struct CellHash {
  size_t operator()(const CellKey& k) const { return (size_t)((uint32_t)k.cx * 73856093u ^ (uint32_t)k.cz * 19349663u ^ (uint32_t)k.layer * 83492791u); }
};
struct CellEntry {
  std::vector<Item> items;
  bool masked = false;   // grass cell built after the rock mask was ready
  std::list<CellKey>::iterator lru;
};
struct CellCache {
  std::unordered_map<CellKey, CellEntry, CellHash> cells;
  std::list<CellKey> lru;
  size_t limit = 0;
  void clear() { cells.clear(); lru.clear(); }
};
CellCache g_workCache, g_mainCache;

std::vector<Blocker> g_blockers;
// v1.3.32: the temple courtyards (on the old map their summits lay above the tree line; the real ridges don't)
bool shrineNear(float x, float z) {
  for (const auto& sh : world::SHRINES) { float dx = x - sh.x, dz = z - sh.z; if (dx * dx + dz * dz < 26.0f * 26.0f) return true; }
  return false;
}

bool blocked(float x, float z, const std::vector<Blocker>& list = g_blockers) {
  for (const Blocker& b : list) {
    float dx = x - b.x, dz = z - b.z;
    if (dx * dx + dz * dz < b.r * b.r) return true;
  }
  return false;
}

// Outer-land flora: each country beyond the old wall grows its own mix. Rows are biomes (vale, crags, snowfields,
// fern forest, meadows); columns follow the order of each layer's file list. Inside the first valley none of this applies.
const float TREE_W[B_COUNT][8] = {      // oak, maple, birch, cedar, rhododendron, tall oak, tall cedar, tall maple
    {0.12f, 0.10f, 0, 0.12f, 0.08f, 0.24f, 0.10f, 0.24f},      // vale: tall oak + maple lead
    {0.12f, 0.10f, 0.04f, 0.10f, 0.06f, 0.22f, 0.14f, 0.22f},  // crag
    {0.06f, 0.05f, 0.30f, 0.10f, 0, 0.12f, 0.27f, 0.10f},      // snow line: birch and (tall) cedar, some hardy oak/maple
    {0.14f, 0.10f, 0, 0, 0.10f, 0.34f, 0, 0.32f},              // fern forest: tall oak and maple dominate
    {0.10f, 0.08f, 0.06f, 0.16f, 0.10f, 0.18f, 0.16f, 0.16f}};  // meadow copses (v1.2: conifers mixed in, as on Himalayan slopes)
const float UNDER_W[B_COUNT][16] = {    // fern, bush, flowering bush, daisies, violets, poppy, lupin, jalapeno,
                                         // leafy bush A/B, leafy herb A/B, leafy clump A/B (v0.9.84: nettle removed), tall shrub A/B (v0.9.94, 2-3 m)
    {0.207f, 0, 0, 0.025f, 0.025f, 0.05f, 0, 0.1f, 0.06f, 0.06f, 0.05f, 0.05f, 0.047f, 0.046f, 0.14f, 0.14f},
    {0, 0.04f, 0, 0.1f, 0.1f, 0.2f, 0, 0, 0.05f, 0.05f, 0, 0, 0.075f, 0.075f, 0.155f, 0.155f},
    {0, 0.6f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0.2f, 0.2f},
    {0.315f, 0, 0, 0, 0, 0, 0.08f, 0.12f, 0.045f, 0.045f, 0.045f, 0.045f, 0.043f, 0.042f, 0.11f, 0.11f},
    {0, 0, 0.1f, 0.12f, 0.12f, 0.08f, 0.55f, 0.03f, 0, 0, 0, 0, 0, 0, 0, 0}};
const float ROCK_W[B_COUNT][7] = {      // medium, slab, jagged, boulder, stump, broken stump, log
    {0.28f, 0.11f, 0.06f, 0.43f, 0.03f, 0.03f, 0.06f},
    {0.20f, 0.35f, 0.35f, 0.10f, 0, 0, 0},
    {0.40f, 0.20f, 0.20f, 0.20f, 0, 0, 0},
    {0.22f, 0.08f, 0, 0.30f, 0.10f, 0.10f, 0.20f},
    {0.50f, 0.10f, 0, 0.40f, 0, 0, 0}};
const float BIOME_MUL[4][B_COUNT] = {
    {0.75f, 0.6f, 0.3f, 0.8f, 1.0f},     // grass
    {0.8f, 0.5f, 0.25f, 1.0f, 1.1f},     // undergrowth
    {1.0f, 1.5f, 0.6f, 0.8f, 0.8f},      // rocks (v1.2: boulders scattered through the meadows, was 0.35)
    {0.55f, 0.45f, 0.7f, 0.7f, 0.2f}};   // v1.2 meadows: a few more lone conifers (was 0.14)  // trees (kept near the first valley's density: thicker forest cost ~300k triangles and 5 ms)
// density multiplier for a layer at (x, z), and which biome's mix to draw from (-1 = the first valley's)
float biomeFlora(int layer, float x, float z, int& biome) {
  biome = -1;
  if (world::realMap()) {   // v1.3.31: real map: rock fields on the steep ground and under the cliff bands, a few boulders elsewhere
    if (layer != L_ROCK) return 1;
    float sl = world::slopeAt(x, z);
    float field = sstep(fbm(x * 0.01f + 7, z * 0.01f - 2, 2, 983), 0.15f, 0.45f);   // scattered boulder fields
    return 0.5f + 1.0f * sstep(sl, 0.35f, 0.75f) + 0.9f * field * (1 - world::forestDensity(x, z));   // (v1.3.31b: was up to 5x: 4M triangles on a cliff band)
  }
  if (world::outerWeight(x, z) <= 0) return 1;
  float bw[B_COUNT], ow = 0, mul = 0;
  world::biomeWeights(x, z, bw);
  for (int i = 0; i < B_COUNT; i++) { ow += bw[i]; mul += bw[i] * BIOME_MUL[layer][i]; }
  mul += 1 - ow;
  float hb = hash2((int)std::floor(x * 3.1f), (int)std::floor(z * 3.1f), 977), acc = 0;
  for (int i = 0; i < B_COUNT; i++) { acc += bw[i]; if (hb < acc) { biome = i; break; } }
  if (layer == L_TREE && bw[B_MEADOW] > 0) mul += bw[B_MEADOW] * 0.9f * sstep(fbm(x * 0.012f + 3, z * 0.012f - 7, 2, 981), 0.28f, 0.5f);   // copses on the open meadow
  if (layer == L_ROCK && bw[B_VALE] > 0) { float d = world::riverQuery(x, z).d; if (d < 60) mul += bw[B_VALE] * 1.2f * (1 - sstep(d, 14.0f, 60.0f)); }   // boulders along the stream
  if (layer == L_UNDER && bw[B_MEADOW] > 0) mul *= lerpf(1.0f, 0.35f + 1.3f * sstep(fbm(x * 0.02f + 7, z * 0.02f - 3, 2, 403), -0.05f, 0.4f), bw[B_MEADOW]);   // lupins in drifts (same field as the ground tint)
  return mul;
}

// Tree height mix: tall (18 m+) 45%, medium (12-18 m) 35%, short (under 12 m) 20%. The natural mix of species and
// sizes came out 30 / 40 / 30, so each tree's height is moved along that distribution's own curve (its rank among all
// trees is kept, the tallest stay tallest): HQ is the height at every 2.5% of the old mix, measured over the whole map.
float treeHeightShift(const std::string& file, float scl) {
  static const float HQ[41] = {6.47f, 7.54f, 8.34f, 8.82f, 9.16f, 9.55f, 9.98f, 10.35f, 10.77f, 11.06f, 11.36f, 11.70f, 12.00f, 12.37f, 12.70f, 13.03f, 13.37f,
                               13.71f, 14.05f, 14.37f, 14.79f, 15.17f, 15.49f, 15.90f, 16.26f, 16.68f, 17.07f, 17.49f, 17.95f, 18.51f, 19.13f, 19.70f, 20.33f, 20.99f,
                               21.68f, 22.41f, 23.28f, 24.44f, 26.44f, 28.48f, 39.77f};
  static const std::pair<const char*, float> BASE[] = {{"ptree:oak-tall", 19.1f}, {"ptree:maple-tall", 21.0f}, {"ptree:Pine-cedar-tall", 26.2f}, {"ptree:oak", 12.2f},
                                                       {"ptree:maple", 14.9f}, {"ptree:birch", 15.6f}, {"ptree:Pine-cedar", 19.4f}, {"ptree:rhodo", 11.6f}};
  float base = 0;
  const std::string key = file.size() > 3 && file.compare(file.size() - 3, 3, "-v2") == 0 ? file.substr(0, file.size() - 3) : file;   // second shapes share their species' heights
  for (auto& b : BASE) if (key == b.first) { base = b.second; break; }
  if (base <= 0) return scl;
  float h = base * scl;
  // rank of this height in the old mix (0..1)
  float p;
  if (h <= HQ[0]) p = 0;
  else if (h >= HQ[40]) p = 1;
  else {
    int i = 0;
    while (i < 39 && HQ[i + 1] < h) i++;
    p = (i + (h - HQ[i]) / std::max(1e-3f, HQ[i + 1] - HQ[i])) / 40.0f;
  }
  // the tree keeps its rank p but takes the old-mix height at rank g(p): ranks below 20% land under 12 m (old 30%
  // point), ranks below 55% under 18 m (old 70% point), so the new shares are 20 / 35 / 45
  float g = p < 0.2f ? p / 0.2f * 0.3f : p < 0.55f ? 0.3f + (p - 0.2f) / 0.35f * 0.4f : 0.7f + (p - 0.55f) / 0.45f * 0.3f;
  float f = g * 40;
  int k = std::min(39, (int)f);
  float h2 = HQ[k] + (HQ[k + 1] - HQ[k]) * (f - k);
  return scl * h2 / h;
}

uint32_t cellSeed(int cx, int cz, uint32_t seed) { return (uint32_t)std::floor(hash2(cx, cz, seed) * 4294967296.0); }

// whole-map item tables for trees, rocks and undergrowth, generated once at load (grass stays lazy: millions of clumps)
const int PRE_N = (int)(MAP_HALF / CELL) + 1;  // cells -PRE_N .. PRE_N-1 on each axis
std::vector<std::vector<Item>> g_pre[4];
std::vector<uint8_t> g_rockMask;
std::atomic<bool> g_rockMaskReady{false};
GLuint g_rockMaskTex = 0;
const int RM_N = 3410;
float rockMaskAt(float x, float z) {
  if (!g_rockMaskReady.load(std::memory_order_acquire) || g_rockMask.empty()) return 0;
  int px = (int)((x + 852.5f) / (1705.0f / RM_N)), pz = (int)((z + 852.5f) / (1705.0f / RM_N));
  if (px < 0 || pz < 0 || px >= RM_N || pz >= RM_N) return 0;
  return g_rockMask[(size_t)pz * RM_N + px] / 255.0f;
}

std::atomic<bool> g_preReady{false};
inline const std::vector<Item>* preCell(int layer, int cx, int cz) {
  if (layer == L_GRASS || !g_preReady.load(std::memory_order_acquire)) return nullptr;
  static const std::vector<Item> empty;
  if (cx < -PRE_N || cz < -PRE_N || cx >= PRE_N || cz >= PRE_N) return &empty;
  return &g_pre[layer][(size_t)(cz + PRE_N) * (2 * PRE_N) + (cx + PRE_N)];
}

// the verge of a path or trail: loose stones collect along it (kicked aside, cleared off the tread)
bool trailEdge(float x, float z) {
  float pd = world::pathDistance(x, z), nr = world::nearRoute(x, z);
  return (pd > 2.0f && pd < 3.3f) || (nr > 3.9f && nr < 5.3f && pd > 2.0f);
}

const std::vector<Item>& getCell(CellCache& C, int layer, int cx, int cz) {
  if (const std::vector<Item>* pre = preCell(layer, cx, cz)) return *pre;
  CellKey key{layer, cx, cz};
  auto it = C.cells.find(key);
  if (it != C.cells.end()) {
    if (layer == L_GRASS && !it->second.masked && g_rockMaskReady.load(std::memory_order_relaxed)) {
      C.lru.erase(it->second.lru);   // grown before the stony-ground mask existed: grow it again
      C.cells.erase(it);
    } else {
      C.lru.splice(C.lru.end(), C.lru, it->second.lru);
      return it->second.items;
    }
  }
  const LayerDef& L = LAYERS[layer];
  Rng rng(cellSeed(cx, cz, L.seed));
  int n = L.slots;
  float slot = CELL / n;
  float totalW = 0;
  for (auto& f : L.files) totalW += f.second;
  std::vector<Item> items;
  for (int sx = 0; sx < n; sx++)
    for (int sz = 0; sz < n; sz++) {
      float jx = rng.next(), jz = rng.next(), roll = rng.next(), pick = rng.next(), rot = rng.next(), sc = rng.next(), keep = rng.next();
      if (layer == L_TREE) { jx = 0.375f + 0.25f * jx; jz = 0.375f + 0.25f * jz; }   // trees keep to the middle of their slot: >= 4 m between trunks
      else if (layer == L_UNDER) { jx = 0.2f + 0.6f * jx; jz = 0.2f + 0.6f * jz; }   // v1.1.0: plants >= 1.3 m apart (were free to touch at slot edges)
      float x = cx * CELL + (sx + jx) * slot;
      float z = cz * CELL + (sz + jz) * slot;
      if (std::fabs(x) > MAP_HALF - 3 || std::fabs(z) > MAP_HALF - 3) continue;
      float y = world::getTerrainHeight(x, z);
      int biome;
      float bmul = biomeFlora(layer, x, z, biome);
      float ch = L.chance(x, z, y) * bmul;
      if (layer == L_UNDER && ch > 0) {
        // undergrowth grows in clumps and drifts, thickest along stream banks, never as an even sprinkle
        float clump = 0.3f + 1.5f * sstep(fbm(x * 0.045f + 11, z * 0.045f - 5, 2, 517), -0.12f, 0.32f);
        float rd = world::riverQuery(x, z).d;
        if (rd < 16) clump += 0.9f * (1 - sstep(rd, 6.0f, 16.0f));
        ch *= clump;
      }
      static const bool noMid = true;   // young trees and giant shrubs removed: up close their flat leaf cards looked broken   // profiling: the v0.9.39 forest
      bool spare = false;   // a slot the usual mix leaves empty can still take a sapling (forest) or deadwood
      if (roll > ch) {
        if (ch <= 0 || layer == L_GRASS || layer == L_UNDER) continue;
        float fd = world::forestDensity(x, z);
        if (layer == L_TREE && !noMid && fd > 0.3f && keep < 0.7f && roll < ch + 0.08f * fd) spare = true;   // v0.9.85: more saplings (was 0.035): a real middle storey
        else if (layer == L_ROCK && fd > 0.35f && world::slopeAt(x, z) < 0.6f && roll < ch + 0.05f * fd) spare = true;   // deadwood slots (was 0.12: halved again in v0.9.76)
        else continue;
      }
      float acc = 0;
      size_t fi = 0;
      if (biome >= 0 && layer != L_GRASS) {
        const float* W = layer == L_TREE ? TREE_W[biome] : layer == L_UNDER ? UNDER_W[biome] : ROCK_W[biome];
        const size_t nW = layer == L_TREE ? 8 : layer == L_UNDER ? 16 : L.files.size();   // tree rows weigh the 8 base files; the -v2 shapes are swapped in below
        for (; fi < nW - 1; fi++) {   // rows sum to 1
          acc += W[fi];
          if (pick < acc) break;
        }
      } else {
        float target = pick * totalW;
        for (; fi < L.files.size() - 1; fi++) {
          acc += L.files[fi].second;
          if (target < acc) break;
        }
      }
      if (layer == L_UNDER && (fi == 14 || fi == 15) && L.files.size() >= 24) fi = 14 + (size_t)(std::fmod(pick * 97.13f + sc * 13.7f + x * 0.37f + z * 0.53f, 1.0f) * 10.0f) % 10;   // v1.0.0: ten tall shrub designs share the two shrub slots
      bool clutter = false;
      if (layer == L_UNDER && fi == 0 && L.files.size() >= 27 && std::fmod(pick * 53.1f + jx * 7.7f, 1.0f) < 0.4f && world::forestDensity(x, z) > 0.35f) {
        fi = 24 + (size_t)(std::fmod(sc * 31.3f + jz * 5.1f, 1.0f) * 3.0f) % 3;   // v1.1.0: forest floor clutter: dead leaves, fallen twigs, cones
        clutter = true;
      }
      if (layer == L_UNDER && L.files.size() >= 28) {   // v1.1.1: reeds stand along the river edge, in the shallows and on the bank
        float rm = world::riverMask(x, z);
        if (rm > 0.3f) { fi = 27; clutter = false; }   // only reeds in the bank strip
      }
      float scl = L.scaleLo + sc * (L.scaleHi - L.scaleLo);
      if (layer == L_TREE && fi < 8 && std::fmod(pick * 31.7f + sc * 3.3f, 1.0f) < 0.5f) {   // v0.9.85: half of each main species uses its second shape
        static const int V2[8] = {8, 9, 10, 11, -1, 12, -1, 13};
        if (V2[fi] >= 0 && (size_t)V2[fi] < L.files.size()) fi = (size_t)V2[fi];
      }
      if (layer == L_ROCK && L.files[fi].first.rfind("Rock", 0) != 0 && std::fmod(pick * 7.31f, 1.0f) < 0.85f) continue;   // v1.3.31: 85% fewer stumps and logs (was half)
      if (layer == L_ROCK && L.files[fi].first.rfind("Rock", 0) != 0) {  // stumps and logs only inside the woods
        if (world::forestDensity(x, z) < 0.55f || world::slopeAt(x, z) > 0.6f) fi = (size_t)(pick * 4) % 4;
        else scl = 0.75f + sc * 0.5f;
      }
      if (layer == L_ROCK && L.files[fi].first.rfind("Rock", 0) == 0) {
        // outcrops: on steep ground the rock breaks through the slope as big slabs and crags, bedded into the hillside
        float sl = world::slopeAt(x, z);
        if (sl > 0.42f && keep > 0.35f && (y < 90.0f || world::realMap())) {           // not on the high mountain faces: there they just jut out
          float k = std::min(1.0f, (sl - 0.42f) * 2.5f);
          if (pick > 0.4f) fi = 1 + (size_t)(rot * 2) % 2;      // mostly slabs and jagged rock
          scl *= 1.0f + k * (0.5f + 0.8f * sc);
        }
        // bed every rock into the ground, deeper the steeper the slope, so the downhill side does not hang in the air
        y -= scl * (0.12f + 0.5f * std::min(sl, 1.1f));
      }
      if (layer == L_TREE && spare) {
        scl = 0.28f + 0.2f * sc;          // saplings and young trees (4-8 m): the forest's middle storey
        if (pick < 0.4f) fi = 4;          // bushy rhododendron, the rest young oak/maple/birch (v0.9.85: was 60% rhododendron)
        else if (L.files[fi].first.find("Pine") != std::string::npos) fi = 2;   // no pine saplings: they render as dark cones
      } else if (layer == L_TREE) {
        scl *= 0.9f + 0.25f * (sc * sc);  // a few giants among the ordinary trees
        scl = treeHeightShift(L.files[fi].first, scl);
      }
      if (layer == L_ROCK && !spare && trailEdge(x, z)) {   // edge stones: small, half sunk, flat-lying
        fi = pick < 0.6f ? 0 : 1;
        scl = 0.1f + 0.22f * sc * sc;
        y = world::getTerrainHeight(x, z) - scl * 0.35f;
      }
      if (layer == L_ROCK && spare) {     // deadwood on the forest floor: stumps, broken stumps, fallen logs
        if (std::fmod(pick * 5.17f, 1.0f) < 0.75f || world::forestDensity(x, z) < 0.5f) continue;   // v1.3.31: a quarter as many, woods only
        fi = 4 + (size_t)(pick * 2.999f);
        scl = 0.75f + 0.55f * sc;
        y = world::getTerrainHeight(x, z);
      }
      if (layer == L_UNDER && L.files[fi].first.rfind("Flower", 0) == 0) scl = 1.25f + 0.35f * sc;   // v1.3.16: 1.1-1.45 m: well above the grass, below the jalapeno (was 0.65-1.3 m)
      if (layer == L_UNDER && L.files[fi].first.rfind("Lupin", 0) == 0) scl *= 1.4f;   // v0.9.79: lupin 0.6-1.2 m
      if (layer == L_UNDER && (L.files[fi].first.rfind("Jalapeno", 0) == 0 || L.files[fi].first.rfind("Leafy", 0) == 0 || L.files[fi].first.rfind("Tall Shrub", 0) == 0)) {
        float fdn = world::forestDensity(x, z);   // these three belong to the woods: rare outside them
        if (fdn < 0.35f && std::fmod(pick * 13.7f, 1.0f) < 0.85f * (1.0f - fdn / 0.35f)) continue;
      }
      if (layer == L_UNDER && (L.files[fi].first.rfind("Jalapeno", 0) == 0 || L.files[fi].first.rfind("Leafy", 0) == 0 || L.files[fi].first.rfind("Tall Shrub", 0) == 0)) scl = 0.92f + 0.16f * sc;   // nettle 0.9 m, jalapeno 1.6 m, blueberry 1.2 m: kept above the grass   // flower clumps: big enough to read in the grass
      if (layer == L_UNDER) {   // v1.3.16: small plants 35% bigger (herbs, clumps, ferns, nettles, moss, lupins)
        const std::string& f = L.files[fi].first;
        if (f.rfind("Leafy Herb", 0) == 0 || f.rfind("Leafy Clump", 0) == 0 || f.rfind("Fern", 0) == 0 || f.rfind("Lupin", 0) == 0 ||
            f.rfind("mtree:fern", 0) == 0 || f.rfind("mtree:moss", 0) == 0) scl *= 1.35f;   // v1.3.17: wild nettle back to its own size
      }
      if (layer == L_UNDER) {
        // in the woods, bushes and big plants grow into a 1.5-3 m shrub layer (the gap between grass and canopy)
        const std::string& f = L.files[fi].first;
        if ((f.rfind("Bush", 0) == 0 || f.rfind("Plant Big", 0) == 0) && keep < 0.6f && !noMid) {
          float fd = world::forestDensity(x, z);
          if (fd > 0.3f) scl *= 1.3f + 0.9f * sc * std::min(1.0f, (fd - 0.3f) * 2.5f);
        }
      }
      if (clutter) scl = 0.85f + 0.45f * sc;
      if (fi == 27 && layer == L_UNDER) scl = 0.65f + 0.4f * sc;   // v1.3: reeds 0.65-1.05 m, well below eye height
      items.push_back({x, y, z, rot * TAU, scl, keep, (uint16_t)fi});
    }
  if (layer == L_UNDER && !items.empty()) {
    // v1.1.0: spacing. Big plants (tall shrubs, bushes) keep 3 m from each other; nothing grows within 1.4 m of a
    // trunk (big plants 2.4 m); small plants keep out of a big plant's crown (1.5 m)
    auto big = [&](const Item& it) { const std::string& f = L.files[it.file].first; return f.rfind("Tall Shrub", 0) == 0 || f.rfind("mtree:", 0) == 0 || f.rfind("Bush", 0) == 0 || f.rfind("Leafy Bush", 0) == 0; };
    std::vector<std::pair<float, float>> trunks;
    for (int dz = -1; dz <= 1; dz++)
      for (int dx = -1; dx <= 1; dx++) {
        std::vector<Item> t = getCell(C, L_TREE, cx + dx, cz + dz);   // copy: the cache may drop the cell on the next call
        for (auto& q : t) trunks.push_back({q.x, q.z});
      }
    std::vector<Item> kept;
    kept.reserve(items.size());
    auto d2 = [](float ax, float az, float bx, float bz) { return (ax - bx) * (ax - bx) + (az - bz) * (az - bz); };
    for (int pass = 0; pass < 2; pass++)   // big plants first, then the small ones fit around them
      for (auto& it : items) {
        bool b = big(it);
        if ((pass == 0) != b) continue;
        float tr = b ? 2.4f : 1.4f;
        bool ok = true;
        for (auto& t : trunks) if (d2(it.x, it.z, t.first, t.second) < tr * tr) { ok = false; break; }
        for (size_t k = 0; ok && k < kept.size(); k++) {
          float need = b ? 3.0f : big(kept[k]) ? 1.5f : 1.2f;
          if (d2(it.x, it.z, kept[k].x, kept[k].z) < need * need) ok = false;
        }
        if (ok) kept.push_back(it);
      }
    items.swap(kept);
  }
  items.shrink_to_fit();
  C.lru.push_back(key);
  CellEntry e;
  e.masked = g_rockMaskReady.load(std::memory_order_relaxed);
  e.items = std::move(items);
  e.lru = std::prev(C.lru.end());
  auto res = C.cells.emplace(key, std::move(e));
  size_t lim = C.limit ? C.limit : (size_t)(CACHE_LIMIT * std::max(1.0f, g_settings.drawDist() * g_settings.drawDist()));
  if (C.cells.size() > lim) {
    CellKey old = C.lru.front();
    C.lru.pop_front();
    C.cells.erase(old);
  }
  return res.first->second.items;
}

struct PartSlot {
  const Mesh* mesh;
  const Mesh* lod = nullptr;
  AssetMaterial mat;
  bool proc = false;
  InstBatch batch;
  InstBatch shadowBatch;
  InstBatch lodBatch;
  bool cardLod = false;
};

struct FileSlot {
  std::string file;
  int layer;
  bool heavy = false;
  std::vector<PartSlot> parts;
  std::vector<InstLite> items;
  std::vector<InstLite> shadowItems;
  struct Range { size_t start, count; Vec3 mn, mx; };
  std::vector<Range> ranges;
  std::vector<InstLite> visible;
  int imp = -1;
  float impW = 1, impBase = 0;
  float cropX = 1, cropY = 1;   // share of the square-ish impostor card the tree actually fills (narrow crowns leave empty sides)
  float octCy = 0, octR = 1;  // octahedral impostor: sphere centre above the base and radius (model units)
  std::vector<InstLite> farItems, farVisible, midItems, midVisible;
  std::vector<Range> farRanges, midRanges;
  bool hasLod = false;
  InstBatch impBatch;
  unsigned gen = 1;
  uint64_t sigN = 0, sigF = 0, sigM = 0;
};

static void uploadShared(std::vector<PartSlot>& parts, InstBatch PartSlot::*b, const std::vector<InstLite>& v) {
  if (parts.empty()) return;
  GLuint owner = (parts[0].*b).ivbo;
  (parts[0].*b).upload(v.data(), v.size());
  for (size_t k = 1; k < parts.size(); k++) {
    InstBatch& x = parts[k].*b;
    if (x.ivbo == owner) x.count = (GLsizei)v.size();
    else x.upload(v.data(), v.size());
  }
}

std::vector<std::unique_ptr<FileSlot>> g_slots;
std::vector<std::vector<FileSlot*>> g_layerSlots;
Mesh g_procMesh[3];
bool g_dirty = true;
Vec3 g_lastPos{1e9f, 0, 1e9f};
float g_lastYaw = 0;
std::vector<CastInstance> g_casts;
int g_instances = 0;

struct Garden {
  const Asset* asset;
  std::vector<InstLite> items, nearV, farV;
  std::vector<InstBatch> batches, farBatches;
  uint64_t sig = 0;
};
#define HAZE_CULL (envmap::g_cullQ)  // beyond this the regional haze is ~97% opaque: nothing in the forest is drawn
const float G_MID = 14, G_BAND = 6, G_OUT = 110;
std::vector<Garden> g_garden;

const char* GARDEN_FILES[5] = {"Flower Petal.glb", "Flower Petal-LqvxG9OBOU.glb", "Flower Petal-eVE0j49ux9.glb", "Flower Petal-niuBUEJdvM.glb", "Flower Petal-tzG4JcqYWs.glb"};
const float GARDEN_W[5] = {0.22f, 0.2f, 0.2f, 0.2f, 0.18f};

MeshData buildClump(int kind, uint32_t seed) {
  Rng rnd(seed);
  auto r = [&] { return rnd.next(); };
  static const Color base = Color::hex("3a5420"), green = Color::hex("7a9a3c"), green2 = Color::hex("9db04a"), straw = Color::hex("c2ac62"), straw2 = Color::hex("d9c98c"), bloom = Color::hex("f1ece0"), bloomCore = Color::hex("e8c547");
  std::vector<VtxP3C4N4> verts;
  std::vector<uint32_t> idx;
  int blades = kind == 1 ? 20 : kind == 2 ? 16 : 24;
  float dryShare = kind == 1 ? 0.75f : kind == 2 ? 0.3f : 0.18f;
  auto push = [&](float x, float y, float z, float nx, float ny, float nz, const Color& c) {
    VtxP3C4N4 v;
    v.p[0] = x; v.p[1] = y; v.p[2] = z;
    v.c = c.packSrgb();
    v.n[0] = (int8_t)std::lround(nx * 127); v.n[1] = (int8_t)std::lround(ny * 127); v.n[2] = (int8_t)std::lround(nz * 127); v.n[3] = 0;
    verts.push_back(v);
  };
  MeshData d;
  for (int b = 0; b < blades; b++) {
    float a = r() * TAU, rr = std::sqrt(r()) * 0.2f;
    float bx = std::cos(a) * rr, bz = std::sin(a) * rr;
    float h = kind == 1 ? 0.32f + r() * 0.34f : kind == 2 ? 0.16f + r() * 0.2f : 0.18f + r() * 0.26f;
    float w = 0.006f + r() * 0.006f;
    float face = r() * PI;
    float fx = std::cos(face), fz = std::sin(face);
    float lean = (0.15f + r() * 0.45f) * h;
    float la = a + (r() - 0.5f) * 1.2f;
    float lx = std::cos(la) * lean, lz = std::sin(la) * lean;
    bool dry = r() < dryShare;
    Color c = (dry ? straw : green).lerp(dry ? straw2 : green2, r());
    Color tip = c.lerp(dry ? straw2 : straw, dry ? 0.5f : 0.35f + r() * 0.3f);
    uint32_t bi = (uint32_t)verts.size();
    const int rows = 4;
    for (int k = 0; k < rows; k++) {
      float t = (float)k / (rows - 1);
      float y = h * t;
      float off = t * t;
      float cx = bx + lx * off, cz = bz + lz * off;
      float ww = k == rows - 1 ? 0 : w * (1 - t * 0.75f);
      Color shade = base.lerp(c, std::min(1.0f, t * 1.6f)).lerp(tip, std::max(0.0f, t - 0.6f) * 2.5f);
      float nx = -fz * 0.35f, nz = fx * 0.35f;
      float nl = hypot3(nx, 0.9f, nz);
      if (ww > 0) {
        push(cx - fx * ww, y, cz - fz * ww, nx / nl, 0.9f / nl, nz / nl, shade);
        push(cx + fx * ww, y, cz + fz * ww, nx / nl, 0.9f / nl, nz / nl, shade);
      } else push(cx, y, cz, nx / nl, 0.9f / nl, nz / nl, shade);
    }
    for (int k = 0; k < rows - 2; k++) {
      uint32_t i0 = bi + k * 2;
      idx.insert(idx.end(), {i0, i0 + 1, i0 + 2, i0 + 1, i0 + 3, i0 + 2});
    }
    uint32_t i0 = bi + (rows - 2) * 2;
    idx.insert(idx.end(), {i0, i0 + 1, i0 + 2});
    if (kind == 2 && b < 4) {
      float tx = bx + lx, tz = bz + lz;
      uint32_t hb = (uint32_t)verts.size();
      for (int p = 0; p < 5; p++) {
        float pa = (p / 5.0f) * TAU;
        push(tx + std::cos(pa) * 0.022f, h + 0.004f, tz + std::sin(pa) * 0.022f, 0, 1, 0, bloom);
      }
      push(tx, h + 0.008f, tz, 0, 1, 0, bloomCore);
      for (int p = 0; p < 5; p++) idx.insert(idx.end(), {hb + 5, hb + p, hb + (uint32_t)((p + 1) % 5)});
    }
  }
  d.fmt = VFmt::P3C4N4;
  d.vertexCount = (int)verts.size();
  d.verts.resize(verts.size() * sizeof(VtxP3C4N4));
  std::memcpy(d.verts.data(), verts.data(), d.verts.size());
  d.idx = idx;
  for (auto& v : verts) {
    d.bmin = Vec3(std::min(d.bmin.x, v.p[0]), std::min(d.bmin.y, v.p[1]), std::min(d.bmin.z, v.p[2]));
    d.bmax = Vec3(std::max(d.bmax.x, v.p[0]), std::max(d.bmax.y, v.p[1]), std::max(d.bmax.z, v.p[2]));
  }
  return d;
}

void defineLayers() {
  LAYERS.clear();
  LAYERS.push_back({L_GRASS, 101, {{"proc:lush", 0.5f}, {"proc:dry", 0.36f}, {"proc:bloom", 0.14f}}, 22,
                    [](float x, float z, float h) -> float {
                      if (world::realMap()) { if (shrineNear(x, z)) return 0; h = std::min(h, 60.0f); }   // v1.3.31 real map: forested to the tops (all of it lies below the real treeline); v1.3.32: nothing grows in the temples
                      if (h < -0.7f || h > 96 || world::slopeAt(x, z) > 0.9f || world::nearRoute(x, z) < 3.4f) return 0;
                      if (world::riverMask(x, z) > 0.6f || world::lakeAt(x, z) >= 0) return 0;
                      float village = clampf((hypot2(x, z) - 6) / 6, 0, 1);
                      float stony = 1 - 0.85f * sstep(rockMaskAt(x, z), 0.25f, 0.7f);   // grit and stones round the rocks: tufts only
                      float shadeK = world::realMap() ? 1 - 0.7f * sstep(world::forestDensity(x, z), 0.35f, 0.8f) : 1 - 0.4f * sstep(world::forestDensity(x, z), 0.55f, 0.85f);   // v0.9.93: grass thins under a closed canopy (v1.3.34 real map: much more - forest floors are mostly bare, and it was ~10 ms of GPU in the woods)
                      return (1 - world::pathMask(x, z)) * village * stony * shadeK;
                    },
                    0.75f, 1.2f, [] { return g_settings.fullMap ? 140.0f : g_settings.grassRadius; }, 12, 0.2f, 0.45f});
  LAYERS.push_back({L_UNDER, 202,
                    {{"Fern.glb", 0.09f}, {"Bush.glb", 0.002f}, {"Bush with Flowers.glb", 0.08f},
                     {"Flower Group.glb", 0.1f}, {"Flower Group-LqTljN6Wg2.glb", 0.05f}, {"Flower Single.glb", 0.07f},
                     {"Lupin.glb", 0.0f}, {"Jalapeno.glb", 0.07f}, {"Leafy Bush A.glb", 0.03f}, {"Leafy Bush B.glb", 0.03f}, {"Leafy Herb A.glb", 0.025f}, {"Leafy Herb B.glb", 0.025f}, {"Leafy Clump A.glb", 0.025f}, {"Leafy Clump B.glb", 0.025f}, {"Tall Shrub 01.glb", 0.03f}, {"Tall Shrub 02.glb", 0.03f}, {"mtree:abelia-01", 0.012f}, {"mtree:abelia-02", 0.012f}, {"mtree:abelia-03", 0.012f}, {"mtree:abelia-04", 0.012f}, {"mtree:fern-01", 0.02f}, {"mtree:fern-02", 0.012f}, {"mtree:fern-03", 0.02f}, {"mtree:fern-04", 0.02f}, {"mtree:nettle-01", 0.01f}, {"mtree:nettle-02", 0.01f}, {"mtree:moss-01", 0.012f}, {"mtree:moss-02", 0.012f}, {"mtree:moss-03", 0.012f}, {"mtree:cistus-01", 0.01f}, {"mtree:cistus-02", 0.01f}, {"mtree:cistus-03", 0.01f}, {"mtree:cistus-04", 0.01f}, {"mtree:cistus-05", 0.01f}, {"mtree:cistus-06", 0.01f}, {"Tall Shrub 03.glb", 0}, {"Tall Shrub 04.glb", 0}, {"Tall Shrub 05.glb", 0}, {"Tall Shrub 06.glb", 0}, {"Tall Shrub 07.glb", 0}, {"Tall Shrub 08.glb", 0}, {"Tall Shrub 09.glb", 0}, {"Tall Shrub 10.glb", 0}, {"Ground Litter.glb", 0}, {"Ground Twigs.glb", 0}, {"Ground Cones.glb", 0}, {"Reeds.glb", 0}},   // weight 0: only the outer meadows grow it (keeps every plant of the first valley where it was)
                    5,
                    [](float x, float z, float h) -> float {
                      if (world::realMap()) { if (shrineNear(x, z)) return 0; h = std::min(h, 60.0f); }   // v1.3.31 real map: forested to the tops (all of it lies below the real treeline); v1.3.32: nothing grows in the temples
                      if (h < -0.5f || h > 88 || world::pathDistance(x, z) < 3.0f || world::nearRoute(x, z) < 4.2f || hypot2(x, z) < SETTLEMENT_RADIUS || world::slopeAt(x, z) > 0.8f) return 0;
                      { float rm = world::riverMask(x, z); if (rm > 0.3f) return rm < 0.75f ? 0.9f : 0.0f; }   // v1.1.1: the bank strip takes reeds
                      if (world::lakeAt(x, z, 1) >= 0) return 0;
                      float fd = world::forestDensity(x, z), pd = world::pathDistance(x, z);
                      float edge = sstep(fd, 0.12f, 0.35f) * (1 - sstep(fd, 0.55f, 0.8f));   // v0.9.93: light reaches the forest edge: thickets
                      float pathSide = 1 - sstep(pd, 4.0f, 9.0f);                              // and along paths
                      return std::min(1.0f, 0.3f + 0.85f * fd + 0.35f * edge + 0.25f * pathSide * sstep(fd, 0.1f, 0.4f));
                    },
                    0.45f, 0.9f, [] { return g_settings.fullMap ? 260.0f : g_settings.undergrowthRadius; }, 32, 0.3f, 0.6f});
  LAYERS.push_back({L_ROCK, 303, {{"Rock Medium.glb", 0.3f}, {"Rock Slab.glb", 0.18f}, {"Rock Jagged.glb", 0.14f}, {"Rock Boulder.glb", 0.18f}, {"Rock Moss A.glb", 0.16f}, {"Rock Moss B.glb", 0.16f}, {"Stump.glb", 0.08f}, {"Stump Broken.glb", 0.07f}, {"Log Fallen.glb", 0.12f}}, 3,
                    [](float x, float z, float h) -> float {
                      if (world::realMap()) { if (shrineNear(x, z)) return 0; h = std::min(h, 60.0f); }   // v1.3.31 real map: forested to the tops (all of it lies below the real treeline); v1.3.32: nothing grows in the temples
                      if (h < -0.8f || hypot2(x, z) < 14) return 0;
                      float pd = world::pathDistance(x, z), nr = world::nearRoute(x, z);
                      if (pd < 3.5f || nr < 5.5f) return 0.0f;   // v0.9.79: nothing on or at the edge of paths/roads
                      for (const Shrine& sh : world::SHRINES) if (hypot2(x - sh.x, z - sh.z) < COURT + 10) return 0;
                      if (world::lakeAt(x, z, 1) >= 0) return 0;
                      float sl = world::slopeAt(x, z);
                      if (sl > 1.0f) return 0;   // cliffs are bedrock now (terrain material): no boulders glued to the face
                      float clump = clampf(0.15f + 1.7f * std::max(0.0f, valueNoise(x * 0.045f, z * 0.045f, 77)) + 0.35f * std::max(0.0f, valueNoise(x * 0.2f, z * 0.2f, 78)), 0.0f, 2.2f);   // v0.9.93: stones lie in groups, open ground between
                      return ((world::pathDistance(x, z) < 6 ? 0.3f : 0.13f) + std::min(0.22f, sl * 0.22f)) * (1.0f - 0.7f * world::forestDensity(x, z)) * clump;   // far fewer stones/deadwood, fewest in forest: room for trees
                    },
                    0.25f, 1.9f, [] { return std::min(HAZE_CULL, g_settings.rockRadius * g_settings.drawDist()); }, 70, 0.6f, -1});
  LAYERS.push_back({L_TREE, 404,
                    {{"ptree:oak", 0.19f}, {"ptree:maple", 0.16f}, {"ptree:birch", 0.12f}, {"ptree:Pine-cedar", 0.18f}, {"ptree:rhodo", 0.10f},
                     {"ptree:oak-tall", 0.08f}, {"ptree:Pine-cedar-tall", 0.06f}, {"ptree:maple-tall", 0.08f},
                     {"ptree:oak-v2", 0.0f}, {"ptree:maple-v2", 0.0f}, {"ptree:birch-v2", 0.0f}, {"ptree:Pine-cedar-v2", 0.0f}, {"ptree:oak-tall-v2", 0.0f}, {"ptree:maple-tall-v2", 0.0f},
                     {"mtree:alder-01", 0.04f}, {"mtree:alder-02", 0.04f}, {"mtree:alder-03", 0.04f}, {"mtree:alder-04", 0.04f}, {"mtree:alder-05", 0.04f}, {"mtree:alder-06", 0.04f},
                     {"mtree:maple-01", 0.03f}, {"mtree:maple-02", 0.03f}, {"mtree:maple-03", 0.03f}, {"mtree:maple-04", 0.03f}, {"mtree:maple-05", 0.03f}, {"mtree:maple-06", 0.03f}},   // v1.3.6: alders baked from photo models  // tall variants stand among the usual heights
                    3,
                    [](float x, float z, float h) -> float {
                      if (world::realMap()) { if (shrineNear(x, z)) return 0; h = std::min(h, 60.0f); }   // v1.3.31 real map: forested to the tops (all of it lies below the real treeline); v1.3.32: nothing grows in the temples
                      if (h < -0.3f || h > 84 || world::slopeAt(x, z) > 0.85f || world::nearRoute(x, z) < 4.5f) return 0;
                      if (world::pathDistance(x, z) < 3.5f) return 0;
                      if (world::riverMask(x, z) > 0.05f) return 0;
                      if (world::lakeAt(x, z, 3) >= 0) return 0;
                      if (hypot2(x, z) < SETTLEMENT_RADIUS + 6) return 0;
                      if (hypot2(x - 114, z + 51) < 24) return 0;   // Nanda Overlook: keep the view over the valley open
                      return (0.05f + world::forestDensity(x, z) * 0.36f) * (0.45f + 1.1f * (0.5f + 0.5f * valueNoise(x * 0.034f, z * 0.034f, 91)));   // v0.9.93: groves and glades instead of an even spread   // +20% in forest (room taken from rocks/deadwood); meadows unchanged
                    },
                    0.62f, 1.32f, [] { return std::min(HAZE_CULL, g_settings.treeRadius * g_settings.drawDist()); }, 55, 0.55f, -1});
}

unsigned rockMaskTex() {
  if (g_rockMaskTex) return g_rockMaskTex;
  if (!g_rockMaskReady.load(std::memory_order_acquire)) return 0;
  glGenTextures(1, &g_rockMaskTex);
  glBindTexture(GL_TEXTURE_2D, g_rockMaskTex);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, RM_N, RM_N, 0, GL_RED, GL_UNSIGNED_BYTE, g_rockMask.data());
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  if (std::getenv("HW_ROCKLIST")) std::printf("ROCKMASK uploaded %u\n", g_rockMaskTex);
  return g_rockMaskTex;
}

const char* LAYER_NAMES[4] = {"grass", "under", "rock", "tree"};

void gardenSpots(std::vector<std::array<float, 6>>& out) {
  Rng rnd(4242);
  auto r = [&] { return rnd.next(); };
  auto pick = [&] {
    float v = r(), acc = 0;
    for (int i = 0; i < 5; i++) { acc += GARDEN_W[i]; if (v < acc) return i; }
    return 0;
  };
  for (const Shrine& sh : world::SHRINES) {
    float c = std::cos(sh.yaw), sn = std::sin(sh.yaw);
    auto put = [&](float lx, float lz, bool inside) {
      float x = sh.x + lx * c + lz * sn, z = sh.z - lx * sn + lz * c;
      float y = inside ? sh.y + 0.12f : world::getTerrainHeight(x, z);
      float ox = (r() - 0.5f) * 0.4f, oz = (r() - 0.5f) * 0.4f, rot = r() * TAU, s = 1.1f + r() * 0.6f;
      int f = pick();
      out.push_back({x + ox, y, z + oz, rot, s, (float)f});
    };
    float E = COURT - 1.3f;
    for (float t = -E + 4; t <= E - 4; t += 0.7f)
      for (float d : {0.0f, 0.7f}) {
        put(-E + d + (r() - 0.5f) * 0.4f, t, true);
        put(E - d + (r() - 0.5f) * 0.4f, t, true);
        if (std::fabs(t) < 8.5f) put(t, -E + d + (r() - 0.5f) * 0.4f, true);
      }
    for (int sx = -1; sx <= 1; sx += 2)
      for (float t = 4.2f; t <= E - 4; t += 0.7f) put(sx * t, E - 0.3f + (r() - 0.5f) * 0.4f, true);
    for (int k = 0; k < 90; k++) {
      float a = (k / 44.0f) * TAU + r() * 0.1f;
      float rr = COURT * 1.12f + 1 + r() * 3;
      float lx = std::cos(a) * rr, lz = std::sin(a) * rr;
      if (lz > 0 && std::fabs(lx) < 4.5f) continue;
      put(lx, lz, false);
    }
  }
}

std::atomic<bool> g_impReady{false};
float g_treeBand = 8;  // 3D tree <-> impostor cross-fade for trees; 10 m once the octahedral impostors are ready
// (they match the 3D tree from every angle). Small plants and rocks keep the long 16 m hand-over: as pictures
// they lose their shape against the grass, and they cost little as 3D anyway.
inline float impBand(int layer) { return layer == 3 /*L_TREE*/ ? g_treeBand : 16.0f; }
// The dissolve between tree versions only runs while you move: standing still, the hand-over zone closes up within
// half a second, so no tree is ever left parked half-dissolved (the static dot pattern). 1 = full zone, ~0.1 = shut.
float g_bandK = 1.0f;
// how dense the stand around the player is (0 open .. 1 thick forest), from the triangle-budget walk; and the part
// of it that applies right now (only while moving: standing still, everything returns to full detail)
float g_denseK = 0.0f, g_denseMove = 0.0f;
const float MID_BAND = 3.0f, CANOPY_BAND = 30;  // shorter crossfade: near and mid versions overlap less
std::atomic<float> g_budgetScale{1.0f};
float effScale() { return std::min(g_settings.detailScale, g_budgetScale.load()); }
float midNearS(float ds) {
  static const float force = std::getenv("HW_MIDNEAR") ? (float)std::atof(std::getenv("HW_MIDNEAR")) : 0.0f;  // A/B test
  if (force > 0) return force;
  return clampf(4.0f * g_settings.drawDist(), 9, 12) * (0.6f + 0.4f * ds);   // v0.9.80: back to 9-12 m
}  // single-leaf trees only within ~12 m; leaf-cluster cards beyond (Far Cry-style)
// the 3D/picture switch hardly moves with detail any more (0.85..1x): a ring that slides in and out with the automatic
// detail made trees visibly swap while the player stood still. Detail now mostly trims the single-leaf radius.
float impostorNearS(float ds) {
  static const float force = std::getenv("HW_IMPNEAR") ? (float)std::atof(std::getenv("HW_IMPNEAR")) : 0.0f;  // A/B test
  if (force > 0) return force;
  // trees stay real geometry (the light mid version, ~2-3k triangles) out to ~40-45 m; pictures only take over
  // once a tree is small on screen, where the difference no longer reads. (Was ~24 m: a 250 px tall tree swapped.)
  // v1.3.20: x the GPU budget factor: on a busy GPU the 3D mid trees (forest.treeLod, 10 ms on a battery P600 in a dense
  // wood) hand over to pictures sooner, ~44 m -> ~29 m, the way console games pull their LOD in under load
  return clampf(35 * g_settings.drawDist(), 70.6f, 120) * (0.85f + 0.15f * ds) * 0.62f * g_budgetImpK;   // v0.9.79: ~44 m (was ~55)  // ~55 m (0.9.59: was ~60, ~15% fewer 3D trees)
}
float midNear() { return midNearS(effScale()); }
float impostorNear() { return impostorNearS(effScale()); }
// v1.3.31: how far the camera stands above the ground under it (0 on foot .. 1 at ~60 m up: summits, cliff tops). From
// up there whole slopes of forest are in view at once, so the picture trees hand over to the cheap canopy sooner.
float altK() { static int fr = -1; static float k = 0; if (fr != render::frameNo) { fr = render::frameNo; const Vec3& c = render::cam.pos; k = sstep(c.y - world::getTerrainHeight(c.x, c.z), 12.0f, 60.0f); } return k; }
float canopyNear() { if (const char* e = std::getenv("HW_CANOPYNEAR")) return (float)std::atof(e); return std::min(HAZE_CULL - CANOPY_BAND, clampf(78 * g_settings.drawDist(), 145, 235)) * (1.0f - 0.25f * sky::rainAmount()) * (1.0f - 0.3f * altK()); }  // 0.9.54: merged crowns take over at ~120 m (were ~280 m), billboards only 60-120 m  // rain: far canopy ends sooner (hidden in the fog)
float impostorOuter() { return canopyNear() + CANOPY_BAND; }

struct LodCfg { float mid, imp, outer; bool canopy; };
LodCfg lodForS(int layer, float ds) {
  float dd = g_settings.drawDist();
  if (layer == L_TREE) return {midNearS(ds), impostorNearS(ds), impostorOuter(), true};
  if (layer == L_ROCK) {
    float o = g_settings.fullMap ? 700.0f : HAZE_CULL;
    return {clampf(14 * dd, 18, 45) * ds, clampf(40 * dd, 50, 140) * (0.5f + 0.5f * ds), o, false};
  }
  float o = g_settings.fullMap ? 320.0f : std::min(HAZE_CULL, std::max(90.0f, g_settings.undergrowthRadius * std::max(1.0f, dd)));
  return {std::max(10.0f, clampf(8 * dd, 10, 24) * ds), std::max(16.0f, clampf(20 * dd, 25, 60) * (0.5f + 0.5f * ds)), o, false};
}
LodCfg lodFor(int layer) { return lodForS(layer, effScale()); }
// v1.3.16: types without a far picture (the 40 atlas rows go to trees first; since v1.3.6 the photo trees and shrubs took
// the rows the jalapeno, flowers and herbs had in v1.3.4) are drawn in 3D out to where the pictures would start, at
// least. Before, they ended at the undergrowth radius setting: with a small radius they vanished a few metres away.
// v1.3.18: a pictureless undergrowth type with a low-poly version uses it from the mid distance out (LOD tier), instead
// of the full plant out to noImpRadius
inline bool midTier(int layer, bool hasLod, int imp) { static const bool off = std::getenv("HW_NOMIDTIER") != nullptr; return layer == L_UNDER && hasLod && imp < 0 && !off; }
float noImpRadius(int layer, const LodCfg& lc) {
  float R = LAYERS[layer].radius();
  return layer == L_UNDER ? std::max(R, lc.imp + impBand(layer)) : R;
}

struct BuildJob {
  float px, pz, fx, fz;
  std::vector<Blocker> blockers;
  std::vector<std::vector<InstLite>> items, shadow, far, mid;
  std::vector<CastInstance> casts;
  std::vector<std::vector<FileSlot::Range>> rN, rF, rM;
  float eyeY = 1e9f;  // camera height: cells hidden behind a ridge from here are skipped
};

// hill culling: a far cell is skipped when the terrain between the eye and the top of its tallest trees blocks
// every sight line (centre and the two side edges). Checked once per cell per rebuild, on the worker thread.
bool cellHidden(float ex, float ey, float ez, int cx, int cz) {
  static const bool off = std::getenv("HW_NOHILL") != nullptr;  // A/B measurement switch
  if (off) return false;
  float x0 = cx * CELL, z0 = cz * CELL;
  float tops[3][2] = {{x0 + CELL * 0.5f, z0 + CELL * 0.5f}, {x0, z0}, {x0 + CELL, z0 + CELL}};
  for (auto& t : tops) {
    float ty = world::getTerrainHeight(t[0], t[1]) + 18.0f;  // tallest cedar crowns
    bool blocked = false;
    for (int k = 1; k < 14 && !blocked; k++) {
      float f = k / 14.0f;
      float x = ex + (t[0] - ex) * f, z = ez + (t[1] - ez) * f, y = ey + (ty - ey) * f;
      if (world::getTerrainHeight(x, z) > y + 1.0f) blocked = true;
    }
    if (!blocked) return false;
  }
  return true;
}

std::thread g_worker;
std::mutex g_jobMtx;
std::condition_variable g_jobCv;
bool g_jobPending = false, g_jobDone = false, g_quit = false;
BuildJob g_job;

void compute(BuildJob& J) {
  size_t ns = g_slots.size();
  J.items.assign(ns, {});
  J.shadow.assign(ns, {});
  J.far.assign(ns, {});
  J.mid.assign(ns, {});
  J.casts.clear();
  std::unordered_map<const FileSlot*, size_t> index;
  for (size_t i = 0; i < ns; i++) index[g_slots[i].get()] = i;
  float px = J.px, pz = J.pz;
  std::unordered_map<int64_t, bool> hidden;  // per cell, shared by all layers
  auto isHidden = [&](int cx, int cz) {
    if (J.eyeY > 1e8f) return false;
    int64_t k = ((int64_t)cx << 32) ^ (uint32_t)cz;
    auto it = hidden.find(k);
    if (it != hidden.end()) return it->second;
    return hidden[k] = cellHidden(px, J.eyeY, pz, cx, cz);
  };
  for (const LayerDef& layer : LAYERS) {
    if (layer.id == L_GRASS) continue;
    float R = layer.id == L_GRASS ? std::max(16.0f, layer.radius() * (1 - 0.45f * season.snow)) : layer.radius();
    bool impLayer = layer.id != L_GRASS && g_impReady;
    LodCfg lc = lodFor(layer.id);
    if (impLayer) R = lc.outer;
    float nearD = lc.imp, midD = lc.mid;
    float F = std::min(layer.fadeStart, R * 0.8f);
    float R2 = R * R;
    int c0x = (int)std::floor((px - R) / CELL), c1x = (int)std::floor((px + R) / CELL);
    int c0z = (int)std::floor((pz - R) / CELL), c1z = (int)std::floor((pz + R) / CELL);
    bool caster = layer.id == L_TREE || layer.id == L_ROCK;
    const auto& slots = g_layerSlots[layer.id];
    for (int cx = c0x; cx <= c1x; cx++)
      for (int cz = c0z; cz <= c1z; cz++) {
        float ccx = (cx + 0.5f) * CELL - px, ccz = (cz + 0.5f) * CELL - pz;
        if (ccx * ccx + ccz * ccz > (R + CELL) * (R + CELL)) continue;
        if (ccx * ccx + ccz * ccz > 75.0f * 75.0f && isHidden(cx, cz)) continue;
        const auto& cell = getCell(g_workCache, layer.id, cx, cz);
        for (const Item& it : cell) {
          float dx = it.x - px, dz = it.z - pz;
          float d2 = dx * dx + dz * dz;
          if (d2 > R2) continue;
          float d = std::sqrt(d2);
          FileSlot* slot = it.file < slots.size() ? slots[it.file] : nullptr;
          if (!slot) continue;
          float rot = it.rot;
          if (layer.id == L_UNDER) {
            float keepT = d <= F ? 1 : 1 - (1 - layer.farKeep) * ((d - F) / (R - F));
            float fade = clampf((keepT - it.keep) / 0.05f, 0, 1);
            if (fade <= 0.04f) continue;
            rot += (15 - std::round(fade * 15)) * TAU;
          }
          if (blocked(it.x, it.z, J.blockers)) continue;
          if (impLayer && slot->imp < 0 && layer.id == L_UNDER && d > noImpRadius(layer.id, lc)) continue;   // v1.3.16 (see noImpRadius)
          InstLite inst{it.x, it.y, it.z, it.scale, rot};
          size_t si = index[slot];
          if (impLayer && slot->imp >= 0) {
            const float M = 20.0f;
            if (d > nearD - M) J.far[si].push_back(inst);
            if (slot->hasLod) {
              if (d > midD - M && d < nearD + impBand(layer.id) + M) J.mid[si].push_back(inst);
              if (d > midD + MID_BAND + M) {
                if (caster && d < 46 && !(layer.id == L_ROCK && world::getTerrainHeight(it.x, it.z) - it.y > it.scale * 0.25f) && (layer.id == L_TREE || (inst.s > 0.9f) || (inst.s > 0.55f && d < 30) || d < 12)) J.shadow[si].push_back(inst);
                continue;
              }
            } else if (d > nearD + impBand(layer.id) + M) continue;
          } else if (impLayer && midTier(layer.id, slot->hasLod, slot->imp)) {
            if (d > midD - 20.0f) J.mid[si].push_back(inst);
            if (d > midD + MID_BAND + 20.0f) continue;
          }
          // tiny rocks far off cover a few shadow-map texels at most: skip them as casters
          // rocks set into a hillside (outcrops, bedded on slopes) are part of the hill: no shadow of their own, it
          // would float on the slope below them
          bool embedded = layer.id == L_ROCK && world::getTerrainHeight(it.x, it.z) - it.y > it.scale * 0.25f;
          if (caster && !embedded && d < 46 && (layer.id == L_TREE || (inst.s > 0.9f) || (inst.s > 0.55f && d < 30) || d < 12)) J.shadow[si].push_back(inst);
          if (caster && !embedded && d < 85 && J.casts.size() < 700) {
            bool tree = layer.id == L_TREE;
            J.casts.push_back(castInstance(it.x, it.y, it.z, tree ? 2.3f * inst.s : 1.0f * inst.s, tree ? 8 * inst.s : 0.8f * inst.s));
          }
          J.items[si].push_back(inst);
        }
      }
  }
}

const float CHUNK = 32;
inline int chunkKey(float x, float z) { return ((int)std::floor(x / CHUNK) + 64) * 256 + ((int)std::floor(z / CHUNK) + 64); }

void sortChunks(BuildJob& J) {
  for (auto& v : J.mid)
    std::sort(v.begin(), v.end(), [](const InstLite& a, const InstLite& b) { return chunkKey(a.x, a.z) < chunkKey(b.x, b.z); });
  for (auto& v : J.far)
    std::sort(v.begin(), v.end(), [](const InstLite& a, const InstLite& b) { return chunkKey(a.x, a.z) < chunkKey(b.x, b.z); });
  for (auto& v : J.items)
    std::sort(v.begin(), v.end(), [](const InstLite& a, const InstLite& b) { return chunkKey(a.x, a.z) < chunkKey(b.x, b.z); });
}

void prewarm() {
  int n = (int)std::ceil(MAP_HALF / CELL);
  for (int layer : {L_TREE, L_ROCK, L_UNDER})
    for (int cx = -n; cx < n; cx++)
      for (int cz = -n; cz < n; cz++) {
        {
          std::lock_guard<std::mutex> lk(g_jobMtx);
          if (g_jobPending || g_quit) return;
        }
        getCell(g_workCache, layer, cx, cz);
      }
}

void prepRanges(BuildJob& J);
void workerLoop() {
  g_workCache.limit = 60000;
  bool warmed = false;
  std::unique_lock<std::mutex> lk(g_jobMtx);
  while (true) {
    if (g_quit) return;
    if (!warmed && !g_jobPending) {
      lk.unlock();
      prewarm();
      lk.lock();
      int n = (int)std::ceil(MAP_HALF / CELL);
      warmed = g_workCache.cells.size() >= (size_t)(3 * 4 * n * n);
      continue;
    }
    g_jobCv.wait(lk, [] { return g_jobPending || g_quit; });
    if (g_quit) return;
    BuildJob J = std::move(g_job);
    lk.unlock();
    compute(J);
    sortChunks(J);
    prepRanges(J);
    lk.lock();
    g_job = std::move(J);
    g_jobPending = false;
    g_jobDone = true;
  }
}

void buildRanges(const std::vector<InstLite>& items, std::vector<FileSlot::Range>& ranges, float hgt) {
  ranges.clear();
  for (size_t k = 0; k < items.size();) {
    int key = chunkKey(items[k].x, items[k].z);
    FileSlot::Range r{k, 0, {1e9f, 1e9f, 1e9f}, {-1e9f, -1e9f, -1e9f}};
    while (k < items.size() && chunkKey(items[k].x, items[k].z) == key) {
      const InstLite& it = items[k];
      float pad = 10 * it.s;
      r.mn = {std::min(r.mn.x, it.x - pad), std::min(r.mn.y, it.y - 1), std::min(r.mn.z, it.z - pad)};
      r.mx = {std::max(r.mx.x, it.x + pad), std::max(r.mx.y, it.y + hgt * it.s), std::max(r.mx.z, it.z + pad)};
      k++;
    }
    r.count = k - r.start;
    ranges.push_back(r);
  }
}

void prepRanges(BuildJob& J) {
  size_t n = std::min(g_slots.size(), J.items.size());
  J.rN.assign(n, {}); J.rF.assign(n, {}); J.rM.assign(n, {});
  for (size_t i = 0; i < n; i++) {
    int L = g_slots[i]->layer;
    float hgt = L == L_TREE ? 26.0f : L == L_ROCK ? 4.0f : 2.0f;
    buildRanges(J.items[i], J.rN[i], hgt);
    if (i < J.far.size()) buildRanges(J.far[i], J.rF[i], hgt);
    if (i < J.mid.size()) buildRanges(J.mid[i], J.rM[i], hgt);
  }
}

void apply(BuildJob& J) {
  sky::invalidateStaticShadow();
  g_casts = std::move(J.casts);
  g_instances = 0;
  for (size_t i = 0; i < g_slots.size() && i < J.items.size(); i++) {
    auto& s = g_slots[i];
    s->items = std::move(J.items[i]);
    s->shadowItems = std::move(J.shadow[i]);
    s->ranges = std::move(J.rN[i]);
    if (i < J.far.size()) { s->farItems = std::move(J.far[i]); s->farRanges = std::move(J.rF[i]); }
    else { s->farItems.clear(); s->farRanges.clear(); }
    if (i < J.mid.size()) { s->midItems = std::move(J.mid[i]); s->midRanges = std::move(J.rM[i]); }
    else { s->midItems.clear(); s->midRanges.clear(); }
    uploadShared(s->parts, &PartSlot::shadowBatch, s->shadowItems);
    s->gen++;
    g_instances += (int)s->items.size();
    static const bool slotDbg = std::getenv("HW_SLOTDBG") != nullptr;
    if (slotDbg && (s->file.rfind("mtree", 0) == 0 || s->file == "ptree:oak")) std::printf("slot %s: near %zu mid %zu far %zu imp %d hasLod %d parts %zu\n", s->file.c_str(), s->items.size(), s->midItems.size(), s->farItems.size(), s->imp, (int)s->hasLod, s->parts.size());
  }
}

void rebuild(float px, float pz, float fx, float fz) {
  BuildJob J{px, pz, fx, fz, g_blockers, {}, {}, {}, {}, {}};
  compute(J);
  sortChunks(J);
  prepRanges(J);
  apply(J);
}

std::unordered_map<int, char> g_occ;
int g_occFrame = -1;
int g_culledOcc = 0;

// terrain-horizon occlusion for anything with a bounding box (terrain patches, houses): hidden when every
// sight line from the camera to its top corners passes under a ridge. Cached until the camera moves 3 m.
std::unordered_map<long long, char> g_occBox;
bool horizonVisibleImpl(const Vec3& mn, const Vec3& mx) {
  const Camera& cam = render::cam;
  float cx = (mn.x + mx.x) * 0.5f, cz = (mn.z + mx.z) * 0.5f;
  float dist = hypot2(cx - cam.pos.x, cz - cam.pos.z);
  float half = std::max(mx.x - mn.x, mx.z - mn.z) * 0.5f;
  if (dist < 40 + half) return true;
  long long key = ((long long)(int)std::floor(cx * 0.5f) * 73856093LL) ^ ((long long)(int)std::floor(cz * 0.5f) * 19349663LL) ^ ((long long)(int)(half * 2) << 40);
  auto it = g_occBox.find(key);
  if (it != g_occBox.end()) return it->second != 0;
  Vec3 pts[5] = {{cx, mx.y, cz}, {mn.x, mx.y, mn.z}, {mx.x, mx.y, mx.z}, {mn.x, mx.y, mx.z}, {mx.x, mx.y, mn.z}};
  bool vis = false;
  for (auto& q : pts) {
    int steps = (int)clampf(dist / 10, 6, 48);
    bool blocked = false;
    for (int k = 1; k < steps && !blocked; k++) {
      float t = (float)k / steps;
      float x = cam.pos.x + (q.x - cam.pos.x) * t, y = cam.pos.y + (q.y - cam.pos.y) * t, z = cam.pos.z + (q.z - cam.pos.z) * t;
      if (world::getTerrainHeight(x, z) > y + 2.0f) blocked = true;
    }
    if (!blocked) { vis = true; break; }
  }
  g_occBox[key] = vis ? 1 : 0;
  return vis;
}

bool g_noHiz = false;   // v1.3.12: set while gathering grass-height layers
bool chunkVisible(const FileSlot::Range& r) {
  const Camera& cam = render::cam;
  if (!cam.box(r.mn, r.mx)) return false;
  // v1.3.12: the depth pyramid includes the grass, which is see-through: plants standing in or behind grass were judged
  // hidden and stayed hidden until the player moved 1.5 m ("plants disappear when I step back"). Undergrowth skips it.
  if (!g_noHiz && !render::hizVisible(r.mn, r.mx)) return false;  // behind a house, rock face or nearer trunks last frame
  float cx = (r.mn.x + r.mx.x) * 0.5f, cz = (r.mn.z + r.mx.z) * 0.5f;
  float dist = hypot2(cx - cam.pos.x, cz - cam.pos.z);
  if (dist < 35) return true;
  int key = chunkKey(cx, cz);
  auto it = g_occ.find(key);
  if (it != g_occ.end()) return it->second != 0;
  Vec3 pts[5] = {{cx, r.mx.y, cz}, {r.mn.x, r.mx.y, r.mn.z}, {r.mx.x, r.mx.y, r.mx.z}, {r.mn.x, r.mx.y, r.mx.z}, {r.mx.x, r.mx.y, r.mn.z}};
  bool vis = false;
  for (auto& q : pts) {
    int steps = (int)clampf(dist / 10, 6, 48);
    bool blocked = false;
    for (int k = 1; k < steps && !blocked; k++) {
      float t = (float)k / steps;
      float x = cam.pos.x + (q.x - cam.pos.x) * t, y = cam.pos.y + (q.y - cam.pos.y) * t, z = cam.pos.z + (q.z - cam.pos.z) * t;
      if (world::getTerrainHeight(x, z) > y + 2.5f) blocked = true;
    }
    if (!blocked) { vis = true; break; }
  }
  if (!vis) g_culledOcc++;
  g_occ[key] = vis ? 1 : 0;
  return vis;
}

bool gatherVisible(const std::vector<InstLite>& items, const std::vector<FileSlot::Range>& ranges, std::vector<InstLite>& out, unsigned gen, uint64_t& sig, float minD = 0, float maxD = 1e9f) {
  static std::vector<uint32_t> vis;
  vis.clear();
  uint64_t h = 1469598103934665603ull ^ gen;
  const Vec3& cp = render::cam.pos;
  for (size_t i = 0; i < ranges.size(); i++) {
    const auto& r = ranges[i];
    float nx = clampf(cp.x, r.mn.x, r.mx.x) - cp.x, nz = clampf(cp.z, r.mn.z, r.mx.z) - cp.z;
    if (nx * nx + nz * nz > maxD * maxD) continue;
    float fx = std::max(std::fabs(r.mn.x - cp.x), std::fabs(r.mx.x - cp.x)), fz = std::max(std::fabs(r.mn.z - cp.z), std::fabs(r.mx.z - cp.z));
    if (minD > 0 && fx * fx + fz * fz < minD * minD) continue;
    if (chunkVisible(r)) { h = (h ^ (i + 1)) * 1099511628211ull; vis.push_back((uint32_t)i); }
  }
  // lists are rebuilt per 1.5 m of travel (was 0.5 m: three times the sorting and uploading while walking); the
  // distance filter below keeps 2.6 m of slack, so nothing that should draw is ever missing in between
  // (tried 3 m / 4.4 m slack for these: the wider slack put trees in two LOD lists at once and drew them twice)
  const float quant = 1.5f, slack = 2.6f;
  int qx = (int)std::floor(cp.x / quant), qz = (int)std::floor(cp.z / quant);
  h = (h ^ ((uint64_t)(uint32_t)qx * 73856093ull)) * 1099511628211ull;
  h = (h ^ ((uint64_t)(uint32_t)qz * 19349663ull)) * 1099511628211ull;
  h = (h ^ (uint64_t)(uint32_t)(int)(minD * 4)) * 1099511628211ull;
  h = (h ^ (uint64_t)(uint32_t)(int)(std::min(maxD, 1e6f) * 4)) * 1099511628211ull;
  if (h == sig) return false;
  sig = h;
  out.clear();
  // emit chunks nearest first (cheap: a few hundred chunks, not thousands of trees), so far impostor
  // forests also draw roughly front to back and hidden quads behind them fail the depth test early
  std::sort(vis.begin(), vis.end(), [&](uint32_t a, uint32_t b) {
    const auto &A = ranges[a], &B = ranges[b];
    float ax = (A.mn.x + A.mx.x) * 0.5f - cp.x, az = (A.mn.z + A.mx.z) * 0.5f - cp.z, bx = (B.mn.x + B.mx.x) * 0.5f - cp.x, bz = (B.mn.z + B.mx.z) * 0.5f - cp.z;
    return ax * ax + az * az < bx * bx + bz * bz;
  });
  float lo2 = minD > slack ? (minD - slack) * (minD - slack) : 0, hi2 = maxD < 1e8f ? (maxD + slack) * (maxD + slack) : 1e18f;
  for (uint32_t i : vis)
    for (size_t k = ranges[i].start; k < ranges[i].start + ranges[i].count; k++) {
      const InstLite& it = items[k];
      float dx = it.x - cp.x, dz = it.z - cp.z, d2 = dx * dx + dz * dz;
      if (d2 >= lo2 && d2 <= hi2) out.push_back(it);
    }
  if ((minD <= 0 || maxD < 1e8f) && out.size() > 1 && out.size() < 20000) {  // near and mid trees front to back: nearer crowns hide farther ones before they are shaded
    std::sort(out.begin(), out.end(), [&](const InstLite& a, const InstLite& b) {
      float da = (a.x - cp.x) * (a.x - cp.x) + (a.z - cp.z) * (a.z - cp.z), db = (b.x - cp.x) * (b.x - cp.x) + (b.z - cp.z) * (b.z - cp.z);
      return da < db;
    });
  }
  return true;
}

Vec3 g_occPos{1e9f, 0, 0};
int g_occAge = 0;

extern bool g_impMergeDirty;
extern Mesh g_impQuad;
void rebuildImpostorMerge(int layer);
void cullVisible() {
  const Vec3& cp = render::cam.pos;
  {
    static Vec3 lastP = cp;
    static auto lastT = std::chrono::steady_clock::now();
    auto now = std::chrono::steady_clock::now();
    float dt = std::min(0.25f, std::max(1e-3f, std::chrono::duration<float>(now - lastT).count()));
    float sp = (cp - lastP).length() / dt;
    lastT = now; lastP = cp;
    float target = clampf(sp / 1.2f, 0.1f, 1.0f);
    g_bandK += (target - g_bandK) * std::min(1.0f, dt * 4.0f);
    static const bool noDense = std::getenv("HW_NODENSE") != nullptr;
    float mv = noDense ? 0.0f : clampf((sp - 0.8f) / 1.5f, 0.0f, 1.0f) * g_denseK;
    g_denseMove += (mv - g_denseMove) * std::min(1.0f, dt * (mv > g_denseMove ? 3.0f : 0.7f));   // quick in, slow back to full detail
  }
  if (++g_occAge > 20 || hypot2(cp.x - g_occPos.x, cp.z - g_occPos.z) > 3 || std::fabs(cp.y - g_occPos.y) > 2) {
    g_occ.clear();
    g_occBox.clear();
    g_occPos = cp;
    g_occAge = 0;
  }
  g_culledOcc = 0;
  g_instances = 0;
  bool impDirty[4] = {g_impMergeDirty, g_impMergeDirty, g_impMergeDirty, g_impMergeDirty};
  g_impMergeDirty = false;
  for (auto& s : g_slots) {
    LodCfg lc = lodFor(s->layer);
    bool useImp = g_impReady && s->imp >= 0;
    const bool tier = g_impReady && midTier(s->layer, s->hasLod, s->imp);
    float nearMax = tier ? lc.mid + MID_BAND : !useImp ? 1e9f : s->hasLod ? lc.mid + MID_BAND : lc.imp + impBand(s->layer);
    g_noHiz = s->layer == L_UNDER || s->layer == L_GRASS;   // small ground plants (L_GRASS) may stay hidden behind grass: they are hidden in reality too
    if (gatherVisible(s->items, s->ranges, s->visible, s->gen, s->sigN, 0, nearMax)) uploadShared(s->parts, &PartSlot::batch, s->visible);
    { static const bool dbg = std::getenv("HW_SLOTDBG") != nullptr; if (dbg && s->file == "mtree:alder-03" && (render::frameNo % 50) == 0) std::printf("vis %s: items %zu ranges %zu visible %zu batch %d nearMax %.1f mid %.1f imp %.1f\n", s->file.c_str(), s->items.size(), s->ranges.size(), s->visible.size(), s->parts.empty() ? -1 : s->parts[0].batch.count, nearMax, lc.mid, lc.imp); }
    g_instances += (int)s->visible.size();
    if (s->imp >= 0) {
      if (gatherVisible(s->farItems, s->farRanges, s->farVisible, s->gen, s->sigF, lc.imp)) impDirty[s->layer] = true;
      if (s->hasLod) {
        if (gatherVisible(s->midItems, s->midRanges, s->midVisible, s->gen, s->sigM, lc.mid, lc.imp + impBand(s->layer))) uploadShared(s->parts, &PartSlot::lodBatch, s->midVisible);
        g_instances += (int)s->midVisible.size();
      }
    } else if (tier) {
      if (gatherVisible(s->midItems, s->midRanges, s->midVisible, s->gen, s->sigM, lc.mid, noImpRadius(s->layer, lc))) uploadShared(s->parts, &PartSlot::lodBatch, s->midVisible);
      g_instances += (int)s->midVisible.size();
    }
  }
  if (g_impQuad.vao)
    for (int L = 0; L < 4; L++) if (impDirty[L] && L != L_GRASS) rebuildImpostorMerge(L);
  int budget = g_settings.triBudget;
  if (true || budget <= 0 || !g_impReady) { g_budgetScale = 1.0f; return; }   // v1.3.10: the triangle budget no longer pulls the plant and tree rings in (it made objects pop): fixed distances
  // v1.0.0: the geometry count alone cut detail to 45% ~10 s in (once the far pictures were ready) on a card that was
  // idle most of the frame. Now the budget is lifted while the GPU has room; it applies again above 70% load.
  static bool busy = false;
  if (g_gpuLoad > 0.7f && g_resAtFloor) busy = true; else if (g_gpuLoad < 0.5f) busy = false;
  if (!busy) budget = 1 << 30;
  // The walk over every tree around the player used to run in one go every 8th frame (2-3 ms spikes in dense
  // forest). It now runs a slice of ~5000 trees per frame and finishes the count over a few frames; all of it
  // measured from where the camera stood when the pass began.
  const int NB = 200;
  static std::vector<double> full, lod;
  static size_t s_slot = 0, s_item = 0;
  static int s_phase = 0;   // 0 = near items, 1 = mid items
  static Vec3 cp2;
  static double viewShare = 1;
  static int s_trees = 0;
  if (s_slot == 0 && s_item == 0 && s_phase == 0) {
    full.assign(4 * NB, 0); lod.assign(4 * NB, 0);
    cp2 = render::cam.pos;
    s_trees = 0;
    const float hfov = 2.0f * std::atan(std::tan(render::cam.fov * 0.5f * PI / 180.0f) * render::cam.aspect);
    viewShare = clampf(hfov / TAU * 1.15f, 0.2f, 1.0f);
  }
  int work = 5000;
  while (work > 0 && s_slot < g_slots.size()) {
    auto& s = g_slots[s_slot];
    if (s->layer == L_GRASS || (s_phase == 1 && !s->hasLod)) { s_slot++; s_item = 0; s_phase = 0; continue; }
    // every tree around the player, not only those in view, scaled by the share of the circle the view covers: the
    // result then depends on where you stand, never on where you look, so turning the camera can't move the LOD
    // distances (it did: facing a dense forest pulled the 3D/picture switch closer and trees changed while turning)
    double ft = 0, lt = 0;
    for (auto& pp : s->parts) { ft += pp.mesh->count / 3 * (pp.mat.cutout && !pp.proc ? 2 : 1); lt += (pp.cardLod ? pp.mesh->count * 6 / 10 : pp.lod ? pp.lod->count : pp.mesh->count) / 3; }
    int L = s->layer;
    const auto& items = s_phase == 0 ? s->items : s->midItems;
    double add = (s_phase == 0 ? ft : lt) * viewShare;
    std::vector<double>& H = s_phase == 0 ? full : lod;
    if (s_item > items.size()) s_item = items.size();   // the list was rebuilt under us: count what is there
    size_t end = std::min(items.size(), s_item + (size_t)work);
    for (size_t k = s_item; k < end; k++) {
      int bin = std::min(NB - 1, (int)hypot2(items[k].x - cp2.x, items[k].z - cp2.z));
      H[L * NB + bin] += add;
      if (L == L_TREE && s_phase == 0 && bin < 35) s_trees++;
    }
    work -= (int)(end - s_item) + 8;
    s_item = end;
    if (s_item >= items.size()) {
      s_item = 0;
      if (s_phase == 0 && s->hasLod) s_phase = 1;
      else { s_phase = 0; s_slot++; }
    }
  }
  if (s_slot < g_slots.size()) return;   // not finished: carry on next frame
  s_slot = 0; s_item = 0; s_phase = 0;
  (void)s_trees;
  float cap = std::min(1.0f, g_settings.detailScale), pick = 0.7f;   // v1.3.9: never below 0.7 (was 0.3): plants popped out a few metres away
  for (float sc = cap; sc >= 0.7f; sc -= 0.05f) {
    double T = 0;
    for (int L = 1; L < 4; L++) {
      LodCfg c = lodForS(L, sc);
      int m = (int)(c.mid + MID_BAND * 0.5f), im = (int)(c.imp + impBand(L) * 0.5f);
      for (int k = 0; k < NB; k++) {
        if (k < m) T += full[L * NB + k];
        else if (k < im) T += lod[L * NB + k];
      }
    }
    if (std::getenv("HW_BUDGET") && sc == cap) std::printf("budget T(%.2f)=%.0f\n", sc, T);
    // density from the load itself (trees, rocks and undergrowth at full detail against the budget): heavy stands
    // are where frames drop, whatever makes them heavy
    if (sc == cap) g_denseK = clampf(((float)T - 110000.0f) / 120000.0f, 0.0f, 1.0f);   // ~100K in open country, 150K+ in thick stands
    if (T <= budget * (1.0 - 0.3 * g_denseMove)) { pick = sc; if (std::getenv("HW_BUDGET")) std::printf("budget pick %.2f T=%.0f\n", sc, T); break; }
  }
  float cur = g_budgetScale.load();
  if (std::fabs(pick - cur) < 0.06f) pick = cur;  // dead zone: small swings in the count never move the LOD rings
  float next = pick < cur ? std::max(pick, cur - 0.06f) : std::min(pick, cur + 0.01f);   // cut fast when a dense stand comes into range, restore slowly
  if (std::fabs(next - cur) > 0.001f) {
    g_budgetScale = next;
    static float lastBuilt = 1.0f;
    if (std::fabs(next - lastBuilt) > 0.1f) { lastBuilt = next; g_dirty = true; }
  }
}


const int IMP_CELL_W = 192, IMP_CELL_H = 384, IMP_VIEWS = 16,  // distant-tree images: they now take over from ~22-26 m, where a 192 px cell was visibly upscaled
 IMP_ATLAS = IMP_CELL_W * IMP_VIEWS;
int IMP_ATLAS_H = 384, g_impRows = 1;
// With texture compression the capture target is a single row tall: each tree type is drawn into it, compressed into
// its row of the atlas the game samples, and the target reused for the next type. (It used to be the whole atlas in
// RGBA8 with mips and a depth buffer, ~180 MB of video memory that was only ever read back.)
bool g_impRowRT = false;
inline int impRtY(int row) { return g_impRowRT ? 0 : row * IMP_CELL_H; }
GLuint g_impFbo = 0, g_impTex = 0, g_impDepth = 0, g_impNrm = 0;
// compressed copies of the distant-tree atlases (DXT1: 1/8 the memory traffic of RGBA8 when thousands of
// far trees are drawn); refreshed row by row after each capture, sampled instead of the render targets
GLuint g_impTexC = 0, g_impNrmC = 0;
// compressed copy of one atlas row. During play (season recapture) the DXT compression runs on a worker thread
// and is uploaded a few frames later: it used to cost a visible hitch on the main thread for every tree type
struct ImpRowJob { int row; std::future<std::array<TexLevels, 2>> f; };
std::vector<ImpRowJob> g_impJobs;
static void uploadImpRow(int row, std::array<TexLevels, 2>& L) {
  const int LV = 5;
  for (int a = 0; a < 2; a++) {
    if (!L[a].bc) return;
    glBindTexture(GL_TEXTURE_2D, a == 0 ? g_impTexC : g_impNrmC);
    GLenum fmt = a == 0 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
    for (int i = 0; i < LV && i < (int)L[a].data.size(); i++)
      glCompressedTexSubImage2D(GL_TEXTURE_2D, i, 0, (row * IMP_CELL_H) >> i, L[a].dims[i].first, L[a].dims[i].second, fmt, (GLsizei)L[a].data[i].size(), L[a].data[i].data());
  }
}
void pollImpRowJobs() {
  for (size_t i = 0; i < g_impJobs.size();) {
    if (g_impJobs[i].f.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
      auto L = g_impJobs[i].f.get();
      uploadImpRow(g_impJobs[i].row, L);
      g_impJobs.erase(g_impJobs.begin() + i);
    } else i++;
  }
}
void compressImpRow(int row, bool async = false) {
  if (!gfx::hasS3TC() || row < 0 || row >= g_impRows) return;
  const int LV = 5;  // the atlas uses mip levels 0..4
  auto ensure = [](GLuint& tex, GLenum fmt) {
    if (tex) return;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    for (int i = 0; i < LV; i++) {
      int w = IMP_ATLAS >> i, h = IMP_ATLAS_H >> i;
      glCompressedTexImage2D(GL_TEXTURE_2D, i, fmt, w, h, 0, ((w + 3) / 4) * ((h + 3) / 4) * 8, nullptr);
    }
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, LV - 1);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gfx::addBufferBytes((long long)IMP_ATLAS * IMP_ATLAS_H / 2 * 4 / 3);
  };
  ensure(g_impTexC, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
  ensure(g_impNrmC, GL_COMPRESSED_RGB_S3TC_DXT1_EXT);
  GLint prevRead = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, g_impFbo);
  std::array<std::vector<uint8_t>, 2> px;
  for (int a = 0; a < 2; a++) {
    px[a].resize((size_t)IMP_ATLAS * IMP_CELL_H * 4);
    glReadBuffer(a == 0 ? GL_COLOR_ATTACHMENT0 : GL_COLOR_ATTACHMENT1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, impRtY(row), IMP_ATLAS, IMP_CELL_H, GL_RGBA, GL_UNSIGNED_BYTE, px[a].data());
  }
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, prevRead);
  auto work = [](std::array<std::vector<uint8_t>, 2> p) {
    std::array<TexLevels, 2> L;
    for (int a = 0; a < 2; a++) L[a] = prepareTexture(p[a].data(), IMP_ATLAS, IMP_CELL_H, true, true, a == 0);
    return L;
  };
  if (async) {
    for (auto& j : g_impJobs) if (j.row == row) j.f.wait();  // an older job for this row must not land later
    g_impJobs.push_back({row, std::async(std::launch::async, work, std::move(px))});
  } else {
    auto L = work(std::move(px));
    uploadImpRow(row, L);
  }
}
// ---- octahedral impostors: every tree / rock type photographed from 8 x 8 directions spread over the upper
// hemisphere (hemi-octahedral layout), colour + packed normal + depth, one texture-array layer per type. The
// shader blends the 3 captured views nearest to the real viewing direction, so the picture matches the 3D model
// from any angle (also from above, on a hillside) and the hand-over from 3D tree to picture can be short.
const int OCT_K = 8, OCT_C = 192, OCT_S = OCT_K * OCT_C, OCT_LV = 5;
GLuint g_octFbo = 0, g_octTex = 0, g_octNrm = 0, g_octDepth = 0, g_octTexC = 0, g_octNrmC = 0;
int g_octLayers = 0;
bool g_octReady = false;
const bool g_octWanted = std::getenv("HW_OCT") != nullptr;
Vec3 octDecode(float u, float v) {  // hemi-octahedral: square [0,1]^2 -> direction with y >= 0
  float px = u * 2 - 1, py = v * 2 - 1;
  Vec3 d((px + py) * 0.5f, 0, (px - py) * 0.5f);
  d.y = 1.0f - std::fabs(d.x) - std::fabs(d.z);
  return d.normalized();
}
// store the scratch capture of one type into its layer of the sampled arrays: DXT1-compressed on the CPU
// (1/8 of RGBA8), or a plain copy when the GPU has no S3TC
bool g_octBC = false;
void storeOctLayer(int layer) {
  if (layer < 0 || layer >= g_octLayers) return;
  g_octBC = gfx::hasS3TC() && !std::getenv("HW_NOOCTC");
  auto ensure = [](GLuint& tex, GLenum fmt) {
    if (tex) return;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D_ARRAY, tex);
    for (int i = 0; i < OCT_LV; i++) {
      int w = OCT_S >> i;
      if (g_octBC) glCompressedTexImage3D(GL_TEXTURE_2D_ARRAY, i, fmt, w, w, g_octLayers, 0, ((w + 3) / 4) * ((w + 3) / 4) * 8 * g_octLayers, nullptr);
      else glTexImage3D(GL_TEXTURE_2D_ARRAY, i, GL_RGBA8, w, w, g_octLayers, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    }
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAX_LEVEL, OCT_LV - 1);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D_ARRAY, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    gfx::addBufferBytes((long long)OCT_S * OCT_S * (g_octBC ? 1 : 8) / 2 * g_octLayers * 4 / 3);
  };
  ensure(g_octTexC, GL_COMPRESSED_RGBA_S3TC_DXT1_EXT);
  ensure(g_octNrmC, GL_COMPRESSED_RGB_S3TC_DXT1_EXT);
  GLint prevRead = 0;
  glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevRead);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, g_octFbo);
  static std::vector<uint8_t> px;
  px.resize((size_t)OCT_S * OCT_S * 4);
  for (int a = 0; a < 2; a++) {
    glReadBuffer(GL_COLOR_ATTACHMENT0 + a);
    glBindTexture(GL_TEXTURE_2D_ARRAY, a == 0 ? g_octTexC : g_octNrmC);
    if (!g_octBC) {
      glCopyTexSubImage3D(GL_TEXTURE_2D_ARRAY, 0, 0, 0, layer, 0, 0, OCT_S, OCT_S);
      continue;
    }
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, OCT_S, OCT_S, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    TexLevels L = prepareTexture(px.data(), OCT_S, OCT_S, true, true, a == 0);
    GLenum fmt = a == 0 ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT : GL_COMPRESSED_RGB_S3TC_DXT1_EXT;
    for (int i = 0; i < OCT_LV && i < (int)L.data.size(); i++)
      glCompressedTexSubImage3D(GL_TEXTURE_2D_ARRAY, i, 0, 0, layer, L.dims[i].first, L.dims[i].second, 1, fmt, (GLsizei)L.data[i].size(), L.data[i].data());
  }
  if (!g_octBC) {
    glBindTexture(GL_TEXTURE_2D_ARRAY, g_octTexC); glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
    glBindTexture(GL_TEXTURE_2D_ARRAY, g_octNrmC); glGenerateMipmap(GL_TEXTURE_2D_ARRAY);
  }
  glReadBuffer(GL_COLOR_ATTACHMENT0);
  glBindFramebuffer(GL_READ_FRAMEBUFFER, prevRead);
}
// views [vFrom, vTo) of the 64; `only` = one type (season recapture slice) or -1 for all
void captureOct(int only, bool mips, int vFrom, int vTo);

Mesh g_impQuad;
float g_impSig = -1, g_capSig = 0;
int g_capNext = -1, g_impTypes = 0;

const char* IMP_VS = R"(
layout(location=0) in vec3 a_pos;
layout(location=6) in vec4 a_i0;
layout(location=7) in float a_i1;
uniform vec4 u_cell;
uniform vec4 u_range;
uniform vec2 u_crop[40];   // per tree type: card trimmed to the part the picture fills (fewer empty pixels shaded)
out vec2 v_uv0;
out vec2 v_uv1;
out float v_blend;
out vec2 v_rot;
out vec3 v_wpos;
out float v_depth;
out vec2 v_fade;
out vec3 v_q;  // quad x (-0.5..0.5), height (0..1), per-tree variation
flat out float v_bl;  // this tree type blossoms in spring (broadleaf)
uniform float u_rowBloom[40];
out float v_rad;  // crown radius in metres: lets the flat card be lit and shadowed as the rounded volume it stands for
void main(){
  float row0 = floor(a_i1 / 6.2831853);
  vec2 cr = u_crop[int(clamp(row0, 0.0, 31.0))];
  if (cr.x <= 0.0) cr = vec2(1.0);
  vec3 ap = vec3(a_pos.x * cr.x, a_pos.y * cr.y, 0.0);
  vec3 base = a_i0.xyz;
  v_rad = a_i0.w * 0.5;
  v_q = vec3(ap.x, ap.y, fract(floor(base.x * 2.0) * 0.6180339 + floor(base.z * 2.0) * 0.7548777));
  v_bl = u_rowBloom[int(row0)];
  float s = a_i0.w, yaw = mod(a_i1, 6.2831853);
  vec2 tc = u_camPos.xz - base.xz;
  float d = max(length(tc), 1e-3);
  vec2 dir = tc / d;
  float cy = cos(yaw), sy = sin(yaw);
  float lx = cy * dir.x - sy * dir.y, lz = sy * dir.x + cy * dir.y;
  float a = atan(lx, lz);
  if (a < 0.0) a += 6.2831853;
  float fv = a / (6.2831853 / 16.0);
  float v0 = mod(floor(fv), 16.0), v1 = mod(v0 + 1.0, 16.0);
  v_blend = fract(fv);
  vec3 right = vec3(dir.y, 0.0, -dir.x);
  float W = s;
  // seen from above (hills, ridges) a vertical card is foreshortened into a flat sliver: lean it back toward the
  // camera by half the viewing elevation, pivoting at the trunk base so it stays planted
  float elev = clamp(atan(u_camPos.y - (base.y + W), d), 0.0, 0.9);
  float tl = elev * 0.5;
  vec3 upv = vec3(dir.x * sin(tl), cos(tl), dir.y * sin(tl));
  vec3 p = base + right * (ap.x * W) + upv * (ap.y * 2.0 * W);
  float row = floor(a_i1 / 6.2831853), rows = u_cell.w;
  float vv = (row + ap.y) / rows;
  v_uv0 = vec2((v0 + ap.x + 0.5) / 16.0, vv);
  v_uv1 = vec2((v1 + ap.x + 0.5) / 16.0, vv);
  v_rot = vec2(cy, sy);
  v_wpos = p;
  v_fade = vec2(1.0 - smoothstep(u_range.x, mix(u_range.x, u_range.y, 0.5), d), 1.0 - smoothstep(mix(u_range.z, u_range.w, 0.5), u_range.w, d));
  vec4 vp = u_view * vec4(p, 1.0);
  v_depth = -vp.z;
  gl_Position = u_proj * vp;
}
)";

const char* IMP_FS = R"(
in vec2 v_uv0;
in vec2 v_uv1;
in float v_blend;
in vec2 v_rot;
in vec3 v_wpos;
in float v_depth;
in vec2 v_fade;
in vec3 v_q;
in float v_rad;
flat in float v_bl;
uniform vec3 u_impGain;
uniform sampler2D u_atlas;
uniform sampler2D u_nrm;
uniform int u_dbg;
out vec4 fragColor;
void main(){
  float dh = FADE_NOISE_STATIC();
  if (dh < v_fade.x || dh >= v_fade.y) discard;  // dithered fade first: skip the atlas reads for faded-out pixels
  // beyond 200 m use the nearest viewing angle only: half the atlas reads, the blend is invisible that far
  bool farI = v_depth > 200.0;
  vec2 uvA = farI && v_blend > 0.5 ? v_uv1 : v_uv0;
  vec4 t0 = texture(u_atlas, uvA, -0.6), t1 = farI ? t0 : texture(u_atlas, v_uv1, -0.6);  // slight negative bias: crisper crowns
  vec4 t = farI ? t0 : mix(t0, t1, v_blend);
  // leaf-scale breakup: the captured picture cannot hold single leaves, so up close its crown read as smooth blobs
  // beside the 3D tree. Fine noise fixed to the card frays the outline and speckles the colour the way leaves do
  float kLeaf = 1.0 - smoothstep(45.0, 95.0, v_depth);
  vec2 dq = vec2(v_q.x, v_q.y * 2.0);
  float leafy = kLeaf > 0.0 ? (vnoise(dq * 42.0 + v_q.z * 9.0) * 0.6 + vnoise(dq * 97.0 + 3.7) * 0.4 - 0.5) * kLeaf : 0.0;
  t.a += leafy * 0.5 * step(0.12, t.a);
  if (t.a < 0.5) {
    // fill pinholes inside the crown from a blurrier mip so sky doesn't speckle through
    vec4 c = mix(texture(u_atlas, v_uv0, 2.0), texture(u_atlas, v_uv1, 2.0), v_blend);
    if (c.a + leafy * 0.35 < 0.62) discard;
    t = vec4((c.rgb - vec3(0.42, 0.38, 0.26) * (1.0 - c.a)) / c.a, 1.0);
  }
  if (u_dbg == 1) { fragColor = vec4(1.0, 0.0, 1.0, 1.0); return; }
  vec3 nl = (farI ? texture(u_nrm, uvA).xyz : mix(texture(u_nrm, v_uv0).xyz, texture(u_nrm, v_uv1).xyz, v_blend)) * 2.0 - 1.0;
  // depth the card does not have: push each pixel toward the camera by the bulge of a rounded crown, and take
  // shadows there. Shade from other trees then wraps over the crown instead of cutting straight across a flat sheet
  vec2 vc0 = normalize((u_camPos - v_wpos).xz + vec2(1e-4));
  float bx = v_q.x * 2.0, by = (v_q.y - 0.62) / 0.5;
  vec3 wpS = v_wpos + vec3(vc0.x, 0.0, vc0.y) * (v_rad * sqrt(max(0.0, 1.0 - bx * bx - by * by)));
  float shT = farI ? envLight(wpS) : shadowAt(wpS, vec3(0.0, 1.0, 0.0));  // shadow map does not reach that far anyway
  vec3 n = normalize(vec3(v_rot.x * nl.x + v_rot.y * nl.z, nl.y, -v_rot.y * nl.x + v_rot.x * nl.z));
  // volume cue: a rounded crown normal from the pixel's place on the card (sun side lit, far side in shade), mixed
  // with the captured leaf normals, so the card shades like a 3D crown instead of a flat photo
  vec2 vc = normalize((u_camPos - v_wpos).xz + vec2(1e-4));
  vec3 rgt = vec3(vc.y, 0.0, -vc.x), fwd = vec3(vc.x, 0.0, vc.y);
  float sx = v_q.x * 2.0, sy = (v_q.y - 0.62) / 0.5;
  vec3 ns = normalize(rgt * sx + vec3(0.0, sy * 0.8 + 0.25, 0.0) + fwd * sqrt(max(0.05, 1.0 - sx * sx - sy * sy)));
  n = normalize(mix(n, ns, 0.55));
  // past the shadow map (32 m) nothing shades the card, so far trees stood flat and bright beside the 3D ones:
  // darken the side of the crown turned away from the sun, as its own leaves would
  shT *= mix(1.0, mix(0.4, 1.0, smoothstep(-0.3, 0.5, dot(n, u_sunDir.xyz))), smoothstep(22.0, 32.0, v_depth));
  n = normalize(mix(n, vec3(0.0, 1.0, 0.0), 0.25));
  vec3 alb = t.rgb * t.rgb * (1.0 + leafy * 0.45);
  // per-tree tint and brightness (no two cards print the same), darker toward the trunk and lower crown
  float var = v_q.z;
  alb *= mix(0.84, 1.14, var) * vec3(1.0 + 0.14 * (fract(var * 7.31) - 0.5), 1.0, 1.0 - 0.2 * (fract(var * 3.17) - 0.5));   // v0.9.85: same per-tree tint as the 3D leaves
  alb *= mix(0.8, 1.04, smoothstep(0.05, 0.75, v_q.y));
  {  // spring blossom per tree, same trees and same pink as the 3D leaves (seasonColor) and the far crowns
    float lSpr = clamp(u_spring * 1.5 - smoothstep(10.0, 160.0, v_wpos.y) * 0.5, 0.0, 1.0);
    float bl = v_bl * step(0.72, v_q.z) * 0.8 * lSpr * smoothstep(0.25, 0.5, v_q.y);
    float sL = clamp(dot(alb, vec3(0.3, 0.59, 0.11)) * 3.2, 0.35, 1.25);
    alb = mix(alb, vec3(0.98, 0.55, 0.7) * vec3(0.98, 0.55, 0.7) * sL * 0.6, bl);
  }
  alb *= u_impGain;  // measured against the 3D trees (same view, all-3D vs all-picture): no colour jump at the swap
  float sh = mix(mix(0.26, 0.95, shT) * mix(0.75, 1.0, smoothstep(0.08, 0.45, u_sunDir.y)), 0.62, 0.4);
  vec3 lit = lambert(alb, n, sh);
  {
    // distant trees glow at the edges when backlit, like the near leaves
    vec3 V = normalize(u_camPos - v_wpos);
    float through = pow(max(dot(-V, u_sunDir.xyz), 0.0), 4.0) * smoothstep(-0.02, 0.15, u_sunDir.y);
    lit += alb * vec3(1.05, 1.15, 0.6) * u_sunCol.rgb * through * 0.5;
  }
  vec3 c = outColor(lit);
  c = mix(c, fogTint(v_wpos), mix(fogObject(v_wpos, v_depth), fogGround(v_wpos, v_depth), smoothstep(60.0, 160.0, v_depth)));
  c += lampHaze(v_wpos);   // v1.3.27
  fragColor = vec4(c, 1.0);
}
)";

const char* OCT_VS = R"(
layout(location=0) in vec3 a_pos;
layout(location=6) in vec4 a_i0;
layout(location=7) in float a_i1;
uniform vec4 u_range;
uniform vec4 u_oct[40];  // per type: sphere centre above base, radius, 1 / impostor width, unused
out vec4 v_f0, v_f1, v_f2;  // per captured view: uv in its cell, cell index
out vec3 v_w;
flat out float v_layer;
out vec2 v_rot;
out vec3 v_wpos;
out vec3 v_toCam;
flat out float v_R;
out float v_depth;
out vec2 v_fade;
flat out float v_var;
const float K = 8.0;
vec3 octDir(vec2 c){ vec2 p = c / (K - 1.0) * 2.0 - 1.0; vec3 d = vec3((p.x + p.y) * 0.5, 0.0, (p.x - p.y) * 0.5); d.y = 1.0 - abs(d.x) - abs(d.z); return normalize(d); }
vec4 frameUV(vec2 c, vec3 camL, vec3 PL, float R){
  vec3 dk = octDir(c);
  vec3 up0 = abs(dk.y) > 0.999 ? vec3(0.0, 0.0, -1.0) : vec3(0.0, 1.0, 0.0);
  vec3 rk = normalize(cross(up0, dk)), uk = cross(dk, rk);
  vec3 r = PL - camL;
  float den = dot(r, dk);
  float t = abs(den) > 1e-5 ? -dot(camL, dk) / den : 1.0;
  vec3 X = camL + r * t;
  return vec4(vec2(dot(X, rk), dot(X, uk)) / (2.0 * R) + 0.5, c);
}
void main(){
  float row = floor(a_i1 / 6.2831853);
  float yaw = mod(a_i1, 6.2831853);
  vec4 o = u_oct[int(row)];
  float s = a_i0.w * o.z;
  float R = o.y * s;
  vec3 C = a_i0.xyz + vec3(0.0, o.x * s, 0.0);
  float cy = cos(yaw), sy = sin(yaw);
  vec3 camW = u_camPos - C;
  float d = max(length(camW.xz), 1e-3);
  vec3 nrm = normalize(camW + vec3(0.0, 0.0, 1e-4));
  vec3 right = normalize(cross(vec3(0.0, 1.0, 0.0), nrm) + vec3(1e-5, 0.0, 0.0));
  vec3 up = cross(nrm, right);
  vec3 P = C + right * (a_pos.x * 2.0 * R) + up * ((a_pos.y * 2.0 - 1.0) * R);
  // camera and corner in the model's own frame (instances turn about Y by yaw)
  vec3 camL = vec3(cy * camW.x - sy * camW.z, camW.y, sy * camW.x + cy * camW.z);
  vec3 q = P - C;
  vec3 PL = vec3(cy * q.x - sy * q.z, q.y, sy * q.x + cy * q.z);
  vec3 dh = normalize(vec3(camL.x, max(camL.y, 0.0), camL.z) + vec3(0.0, 1e-4, 0.0));
  vec3 a = dh / (abs(dh.x) + abs(dh.y) + abs(dh.z));
  vec2 g = (vec2(a.x + a.z, a.x - a.z) * 0.5 + 0.5) * (K - 1.0);
  vec2 b = floor(min(g, vec2(K - 1.001))), f = g - b;
  vec2 c0, c1, c2;
  if (f.x + f.y < 1.0) { c0 = b; c1 = b + vec2(1.0, 0.0); c2 = b + vec2(0.0, 1.0); v_w = vec3(1.0 - f.x - f.y, f.x, f.y); }
  else { c0 = b + vec2(1.0); c1 = b + vec2(0.0, 1.0); c2 = b + vec2(1.0, 0.0); v_w = vec3(f.x + f.y - 1.0, 1.0 - f.x, 1.0 - f.y); }
  v_f0 = frameUV(c0, camL, PL, R);
  v_f1 = frameUV(c1, camL, PL, R);
  v_f2 = frameUV(c2, camL, PL, R);
  v_layer = row;
  v_var = fract(floor(a_i0.x * 2.0) * 0.6180339 + floor(a_i0.z * 2.0) * 0.7548777);   // same per-tree key as the 3D leaves (v_seed)
  v_rot = vec2(cy, sy);
  v_wpos = P;
  v_toCam = nrm;
  v_R = R;
  v_fade = vec2(1.0 - smoothstep(u_range.x, mix(u_range.x, u_range.y, 0.5), d), 1.0 - smoothstep(mix(u_range.z, u_range.w, 0.5), u_range.w, d));
  vec4 vp = u_view * vec4(P, 1.0);
  v_depth = -vp.z;
  gl_Position = u_proj * vp;
}
)";

const char* OCT_FS = R"(
flat in float v_var;
in vec4 v_f0, v_f1, v_f2;
in vec3 v_w;
flat in float v_layer;
in vec2 v_rot;
in vec3 v_wpos;
in vec3 v_toCam;
flat in float v_R;
in float v_depth;
in vec2 v_fade;
uniform sampler2DArray u_octA, u_octN;
uniform int u_dbg;
out vec4 fragColor;
const float K = 8.0;
vec3 cellUV(vec4 f){ return vec3((f.zw + clamp(f.xy, vec2(0.004), vec2(0.996))) / K, v_layer); }
float inCell(vec4 f){ return step(0.0, f.x) * step(0.0, f.y) * step(f.x, 1.0) * step(f.y, 1.0); }
vec3 octDec(vec2 e){ e = e * 2.0 - 1.0; vec3 n = vec3(e.x, 1.0 - abs(e.x) - abs(e.y), e.y); if (n.y < 0.0) n.xz = (1.0 - abs(n.zx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0); return normalize(n); }
void main(){
  float dh = FADE_NOISE_STATIC();
  if (dh < v_fade.x || dh >= v_fade.y) discard;  // dithered fade first: skip the atlas reads for faded-out pixels
  // beyond 200 m only the strongest view: a third of the reads, the blend is invisible that far
  bool farI = v_depth > 200.0;
  vec3 w = v_w;
  if (farI) w = w.x >= max(w.y, w.z) ? vec3(1.0, 0.0, 0.0) : w.y >= w.z ? vec3(0.0, 1.0, 0.0) : vec3(0.0, 0.0, 1.0);
  w *= vec3(inCell(v_f0), inCell(v_f1), inCell(v_f2));
  // lean on the nearest captured view: an even three-way blend only kept leaves where the views agreed, which ate
  // holes into the crown and blurred it, so the picture looked thinner than the 3D tree it replaces
  w = w * w * w;
  w /= max(w.x + w.y + w.z, 1e-5);
  vec4 t0 = w.x > 0.0 ? texture(u_octA, cellUV(v_f0)) : vec4(0.0);
  vec4 t1 = w.y > 0.0 ? texture(u_octA, cellUV(v_f1)) : vec4(0.0);
  vec4 t2 = w.z > 0.0 ? texture(u_octA, cellUV(v_f2)) : vec4(0.0);
  float a = t0.a * w.x + t1.a * w.y + t2.a * w.z;
  // leaf-scale breakup: the captured picture is too coarse to hold single leaves, so close up its crown read as smooth
  // blobs next to the 3D tree. Fine noise fixed to the picture frays the outline and speckles the colour like leaves
  vec2 dq = w.x >= max(w.y, w.z) ? v_f0.xy : w.y >= w.z ? v_f1.xy : v_f2.xy;
  float kLeaf = 1.0 - smoothstep(45.0, 95.0, v_depth);
  float leafy = kLeaf > 0.0 ? (vnoise(dq * 46.0) * 0.6 + vnoise(dq * 110.0 + 3.7) * 0.4 - 0.5) * kLeaf : 0.0;
  if (a + leafy * 0.55 < 0.42 * (w.x + w.y + w.z) || a <= 0.0) discard;
  if (u_dbg == 1) { fragColor = vec4(0.0, 1.0, 1.0, 1.0); return; }
  vec3 wa = w * vec3(t0.a, t1.a, t2.a) / a;
  // compressed cut-outs store black in the clear texels, so the filtered colour is premultiplied: divide it out
  vec3 alb0 = (t0.rgb * w.x + t1.rgb * w.y + t2.rgb * w.z) / a * (1.0 + leafy * 0.45);
  vec4 n0 = wa.x > 0.0 ? texture(u_octN, cellUV(v_f0)) : vec4(0.5);
  vec4 n1 = wa.y > 0.0 ? texture(u_octN, cellUV(v_f1)) : vec4(0.5);
  vec4 n2 = wa.z > 0.0 ? texture(u_octN, cellUV(v_f2)) : vec4(0.5);
  vec3 nl = normalize(octDec(n0.rg) * wa.x + octDec(n1.rg) * wa.y + octDec(n2.rg) * wa.z);
  float dep = n0.b * wa.x + n1.b * wa.y + n2.b * wa.z;
  vec3 wp = v_wpos + v_toCam * (v_R - 2.0 * v_R * dep);  // the leaf's real position: shadows land where they should
  float shT = farI ? envLight(wp) : shadowAt(wp, vec3(0.0, 1.0, 0.0));
  vec3 n = normalize(vec3(v_rot.x * nl.x + v_rot.y * nl.z, nl.y, -v_rot.y * nl.x + v_rot.x * nl.z));
  // past the shadow map (32 m) nothing shaded the picture, so far trees stood flat and bright next to the 3D ones.
  // Stand-in self-shadow from the captured leaf normals: the side of the crown turned away from the sun goes dark
  shT *= mix(1.0, mix(0.22, 1.0, smoothstep(-0.35, 0.5, dot(n, u_sunDir.xyz))), smoothstep(22.0, 32.0, v_depth));
  n = normalize(mix(n, vec3(0.0, 1.0, 0.0), 0.45));
  vec3 alb = alb0 * alb0;
  alb *= mix(0.84, 1.14, v_var) * vec3(1.0 + 0.14 * (fract(v_var * 7.31) - 0.5), 1.0, 1.0 - 0.2 * (fract(v_var * 3.17) - 0.5));   // v0.9.85: per-tree tint, same as the 3D leaves
  float sh = mix(mix(0.26, 0.95, shT) * mix(0.75, 1.0, smoothstep(0.08, 0.45, u_sunDir.y)), 0.62, 0.42);
  vec3 lit = lambert(alb, n, sh);
  {
    vec3 V = normalize(u_camPos - wp);
    float through = pow(max(dot(-V, u_sunDir.xyz), 0.0), 4.0) * smoothstep(-0.02, 0.15, u_sunDir.y);
    lit += alb * vec3(1.05, 1.15, 0.6) * u_sunCol.rgb * through * 0.5;
  }
  vec3 c = outColor(lit);
  c = mix(c, fogTint(wp), mix(fogObject(wp, v_depth), fogGround(wp, v_depth), smoothstep(60.0, 160.0, v_depth)));
  c += lampHaze(wp);   // v1.3.27
  fragColor = vec4(c, 1.0);
}
)";

float seasonSig() {
  return std::round(season.autumn * 10) + std::round(season.snow * 10) * 31 + std::round(season.bare * 10) * 961 + std::round(season.spring * 10) * 29791 + std::round(season.dry * 10) * 923521 + std::round(season.leaf * 10) * 7;
}

InstBatch g_impAll[4];
bool g_impMergeDirty = true;
std::vector<InstLite> g_impTmp;
void rebuildImpostorMerge(int layer) {
  g_impTmp.clear();
  for (auto& s : g_slots) {
    if (s->layer != layer || s->imp < 0) continue;
    for (const InstLite& q : s->farVisible) {
      float yaw = std::fmod(q.yaw, 6.2831853f);
      if (yaw < 0) yaw += 6.2831853f;
      g_impTmp.push_back({q.x, q.y + s->impBase * q.s, q.z, s->impW * q.s, yaw + 6.2831853f * (float)s->imp});
    }
  }
  {
    // all tree types together, bucketed nearest first (counting sort by 10 m rings, O(n)): near impostors
    // fill the depth buffer first so the many overlapping quads behind them are rejected before shading
    static std::vector<InstLite> sorted;
    static std::vector<uint8_t> key;
    const int NBK = 64;
    int cnt[NBK + 1] = {};
    const Vec3& cp = render::cam.pos;
    key.resize(g_impTmp.size());
    for (size_t i = 0; i < g_impTmp.size(); i++) {
      int k = std::min(NBK - 1, (int)(hypot2(g_impTmp[i].x - cp.x, g_impTmp[i].z - cp.z) * 0.1f));
      key[i] = (uint8_t)k;
      cnt[k + 1]++;
    }
    for (int k = 0; k < NBK; k++) cnt[k + 1] += cnt[k];
    sorted.resize(g_impTmp.size());
    for (size_t i = 0; i < g_impTmp.size(); i++) sorted[cnt[key[i]]++] = g_impTmp[i];
    g_impTmp.swap(sorted);
  }
  if (!g_impAll[layer].vao) g_impAll[layer].create(&g_impQuad, InstKind::Lite);
  g_impAll[layer].upload(g_impTmp.data(), g_impTmp.size());
}

// v1.1.0: who gets a far picture when there are more types than the 40 atlas rows: every tree first, then rocks,
// then the undergrowth tallest first. Ground clutter never does (flat on the ground, gone with distance anyway).
// Before this the 8 second-shape trees came last and got no pictures: they were drawn in full 3D at every distance.
std::vector<FileSlot*> impOrder() {
  std::vector<FileSlot*> o;
  for (auto& sp : g_slots) if (sp->layer != L_GRASS && !sp->parts.empty() && sp->file.find("Ground ") == std::string::npos) o.push_back(sp.get());
  auto rank = [](const FileSlot* s) { return s->layer == L_TREE ? 0 : s->layer == L_ROCK ? 1 : 2; };
  auto hgt = [](const FileSlot* s) { float h = 0; for (auto& p : s->parts) h = std::max(h, p.mesh->bmax.y - p.mesh->bmin.y); return h; };
  std::stable_sort(o.begin(), o.end(), [&](const FileSlot* a, const FileSlot* b) { int ra = rank(a), rb = rank(b); if (ra != rb) return ra < rb; return ra == 2 && hgt(a) > hgt(b); });
  return o;
}
void captureImpostors(int only = -1, bool mips = true, int vFrom = 0, int vTo = 16) {
  g_impMergeDirty = true;
  if (!g_impFbo) {
    int types = 0;
    for (auto& sp : g_slots) if (sp->layer != L_GRASS && !sp->parts.empty()) types++;
    g_impRows = std::max(1, std::min(40, types));   // v0.9.85: 40 picture rows (35 types now: second tree shapes, leafy plants)
    IMP_ATLAS_H = g_impRows * IMP_CELL_H;
    g_impRowRT = gfx::hasS3TC();
    const int RT_H = g_impRowRT ? IMP_CELL_H : IMP_ATLAS_H;
    auto mk = [RT_H](GLuint& tex) {
      glGenTextures(1, &tex);
      glBindTexture(GL_TEXTURE_2D, tex);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, IMP_ATLAS, RT_H, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_LEVEL, g_impRowRT ? 0 : 4);
      if (g_impRowRT) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
      gfx::addBufferBytes(g_impRowRT ? (long long)IMP_ATLAS * RT_H * 4 : (long long)IMP_ATLAS * IMP_ATLAS_H * 4 * 4 / 3);
    };
    mk(g_impTex);
    mk(g_impNrm);
    glGenRenderbuffers(1, &g_impDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_impDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, IMP_ATLAS, RT_H);
    glGenFramebuffers(1, &g_impFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_impFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_impTex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g_impNrm, 0);
    const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, bufs);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_impDepth);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      return;
    }
    MeshData md;
    md.fmt = VFmt::P3C4;
    const float Q[6][2] = {{-0.5f, 0}, {0.5f, 0}, {0.5f, 1}, {-0.5f, 0}, {0.5f, 1}, {-0.5f, 1}};
    for (auto& q : Q) {
      VtxP3C4 v{{q[0], q[1], 0}, 0xffffffffu};
      const uint8_t* b = (const uint8_t*)&v;
      md.verts.insert(md.verts.end(), b, b + sizeof v);
    }
    for (uint32_t i = 0; i < 6; i++) md.idx.push_back(i);
    md.vertexCount = 6;
    md.bmin = {-0.5f, 0, 0};
    md.bmax = {0.5f, 1, 0};
    g_impQuad = uploadMesh(md);
  }
  GLint vp[4];
  glGetIntegerv(GL_VIEWPORT, vp);
  GLint prevFbo = 0;
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glBindFramebuffer(GL_FRAMEBUFFER, g_impFbo);
  glViewport(0, 0, IMP_ATLAS, g_impRowRT ? IMP_CELL_H : IMP_ATLAS_H);
  const GLfloat cc0[4] = {0.42f, 0.38f, 0.26f, 0}, cc1[4] = {0.5f, 1.0f, 0.5f, 0};
  auto clr = [&]() { glClearBufferfv(GL_COLOR, 0, cc0); glClearBufferfv(GL_COLOR, 1, cc1); glClear(GL_DEPTH_BUFFER_BIT); };
  if (only < 0) clr();
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glEnable(GL_SCISSOR_TEST);
  FrameUBO saved = render::frame;
  render::frame.season2[3] = 0;
  int t = 0;
  for (FileSlot* sp : impOrder()) {
    if (only < 0) platform::pumpLoad();
    if (sp->layer == L_GRASS || sp->parts.empty() || t >= g_impRows) continue;
    if (only >= 0 && t != only) { t++; continue; }
    Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
    for (auto& p : sp->parts) {
      mn = {std::min(mn.x, p.mesh->bmin.x), std::min(mn.y, p.mesh->bmin.y), std::min(mn.z, p.mesh->bmin.z)};
      mx = {std::max(mx.x, p.mesh->bmax.x), std::max(mx.y, p.mesh->bmax.y), std::max(mx.z, p.mesh->bmax.z)};
    }
    float rxz = std::max(std::max(std::fabs(mn.x), std::fabs(mx.x)), std::max(std::fabs(mn.z), std::fabs(mx.z)));
    float h = mx.y - mn.y;
    float W = std::max(2 * rxz, h * 0.5f) * 1.02f;
    sp->imp = t;
    sp->impW = W;
    // margin: leaf cards grow a little at distance (crown LOD), so the captured silhouette can poke past the mesh bounds
    sp->cropX = std::min(1.0f, 2 * rxz * 1.25f / W);
    sp->cropY = std::min(1.0f, h * 1.06f / (2 * W));
    sp->impBase = mn.y;
    Vec3 c{0, mn.y + W, 0};
    if (only < 0 && g_impRowRT) { glDisable(GL_SCISSOR_TEST); clr(); glEnable(GL_SCISSOR_TEST); }   // the one-row target is reused per type
    for (int v = only >= 0 ? vFrom : 0; v < (only >= 0 ? vTo : IMP_VIEWS); v++) {
      float a = v * TAU / IMP_VIEWS;
      Vec3 d{std::sin(a), 0, std::cos(a)};
      Mat4 view = Mat4::lookAt(c + d * 60.0f, c, {0, 1, 0});
      Mat4 proj = Mat4::ortho(-W / 2, W / 2, -W, W, 1, 160);
      Mat4 vpM = proj * view;
      std::memcpy(render::frame.view, view.m, 64);
      std::memcpy(render::frame.proj, proj.m, 64);
      std::memcpy(render::frame.viewProj, vpM.m, 64);
      Vec3 eye = c + d * 60.0f;
      render::frame.cam[0] = eye.x; render::frame.cam[1] = eye.y; render::frame.cam[2] = eye.z;
      render::uploadFrame();
      int col = v, row = t;
      glViewport(col * IMP_CELL_W, impRtY(row), IMP_CELL_W, IMP_CELL_H);
      glScissor(col * IMP_CELL_W, impRtY(row), IMP_CELL_W, IMP_CELL_H);
      if (only >= 0) clr();
      for (auto& p : sp->parts) {
        Shader& s = render::objectFor(p.mat, IM_NONE, OF_CAPTURE);
        render::setModel(s, Mat4());
        p.mesh->draw();
      }
    }
    if (!sp->impBatch.vao) sp->impBatch.create(&g_impQuad, InstKind::Lite);
    if (only < 0 && g_impRowRT && mips) {
      GLint au = 0, tb = 0;
      glGetIntegerv(GL_ACTIVE_TEXTURE, &au);
      glActiveTexture(GL_TEXTURE0 + 15);   // a scratch unit: the upload must not disturb what the capture shaders have bound
      glGetIntegerv(GL_TEXTURE_BINDING_2D, &tb);
      glDisable(GL_SCISSOR_TEST);
      compressImpRow(t);
      glBindTexture(GL_TEXTURE_2D, (GLuint)tb);
      glActiveTexture((GLenum)au);
      glBindFramebuffer(GL_FRAMEBUFFER, g_impFbo);
      glEnable(GL_SCISSOR_TEST);
    }
    t++;
  }
  glDisable(GL_SCISSOR_TEST);
  render::frame = saved;
  render::uploadFrame();
  if (mips) {
    if (!g_impRowRT) {
      glBindTexture(GL_TEXTURE_2D, g_impTex);
      glGenerateMipmap(GL_TEXTURE_2D);
      glBindTexture(GL_TEXTURE_2D, g_impNrm);
      glGenerateMipmap(GL_TEXTURE_2D);
    }
    if (only >= 0) compressImpRow(only, true);
    else if (!g_impRowRT) for (int r = 0; r < t; r++) compressImpRow(r);
  }
  glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
  if (only < 0) g_impSig = seasonSig();
  g_impTypes = t;
  // octahedral impostors: off by default. On a Quadro P600 they cost ~2x the old pictures per pixel (3 views
  // blended instead of 2), warped while walking up to them and made loading / season changes heavier
  if (g_octWanted) captureOct(only, mips, vFrom * 4, vTo * 4);
}

void captureOct(int only, bool mips, int vFrom, int vTo) {
  if (!g_octFbo) {
    // one type at a time is rendered into a scratch target (13 MB) and then stored into its array layer, so the
    // big uncompressed array never has to exist
    g_octLayers = g_impRows;
    auto mk = [](GLuint& tex) {
      glGenTextures(1, &tex);
      glBindTexture(GL_TEXTURE_2D, tex);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, OCT_S, OCT_S, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
      gfx::addBufferBytes((long long)OCT_S * OCT_S * 4);
    };
    mk(g_octTex);
    mk(g_octNrm);
    glGenRenderbuffers(1, &g_octDepth);
    glBindRenderbuffer(GL_RENDERBUFFER, g_octDepth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT24, OCT_S, OCT_S);
    glGenFramebuffers(1, &g_octFbo);
    glBindFramebuffer(GL_FRAMEBUFFER, g_octFbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_octTex, 0);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g_octNrm, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_octDepth);
    const GLenum bufs[2] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1};
    glDrawBuffers(2, bufs);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
      glBindFramebuffer(GL_FRAMEBUFFER, 0);
      glDeleteFramebuffers(1, &g_octFbo); g_octFbo = 0;
      return;
    }
  }
  GLint vp[4], prevFbo = 0;
  glGetIntegerv(GL_VIEWPORT, vp);
  glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
  glBindFramebuffer(GL_FRAMEBUFFER, g_octFbo);
  const GLfloat cc0[4] = {0, 0, 0, 0}, cc1[4] = {0.5f, 0.5f, 0.5f, 0};  // black clear: colour filters premultiplied
  glEnable(GL_DEPTH_TEST);
  glDepthMask(GL_TRUE);
  glDisable(GL_BLEND);
  glDisable(GL_CULL_FACE);
  glEnable(GL_SCISSOR_TEST);
  FrameUBO saved = render::frame;
  render::frame.season2[3] = 0;
  const char* dump = std::getenv("HW_OCTDUMP");
  int t = 0;
  for (FileSlot* sp : impOrder()) {
    if (only < 0) platform::pumpLoad();
    if (sp->layer == L_GRASS || sp->parts.empty() || t >= g_octLayers) continue;
    if (only >= 0 && t != only) { t++; continue; }
    Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
    for (auto& p : sp->parts) {
      mn = {std::min(mn.x, p.mesh->bmin.x), std::min(mn.y, p.mesh->bmin.y), std::min(mn.z, p.mesh->bmin.z)};
      mx = {std::max(mx.x, p.mesh->bmax.x), std::max(mx.y, p.mesh->bmax.y), std::max(mx.z, p.mesh->bmax.z)};
    }
    // bounding sphere around the vertical axis (instances rotate about it)
    float rxz = std::max(std::max(std::fabs(mn.x), std::fabs(mx.x)), std::max(std::fabs(mn.z), std::fabs(mx.z)));
    float cy = (mn.y + mx.y) * 0.5f, hh = (mx.y - mn.y) * 0.5f;
    float rr = rxz * 1.1f;  // the box corner can hold leaves a little farther out than either axis
    float R = std::sqrt(rr * rr + hh * hh) * 1.01f;
    sp->octCy = cy - mn.y;
    sp->octR = R;
    if (only < 0) {
      glViewport(0, 0, OCT_S, OCT_S);
      glScissor(0, 0, OCT_S, OCT_S);
      glClearBufferfv(GL_COLOR, 0, cc0); glClearBufferfv(GL_COLOR, 1, cc1); glClear(GL_DEPTH_BUFFER_BIT);
    }
    Vec3 c{0, cy, 0};
    int v0 = only < 0 ? 0 : vFrom, v1 = only < 0 ? OCT_K * OCT_K : std::min(vTo, OCT_K * OCT_K);
    for (int v = v0; v < v1; v++) {
      int ci = v % OCT_K, cj = v / OCT_K;
      Vec3 d = octDecode(ci / (float)(OCT_K - 1), cj / (float)(OCT_K - 1));
      Vec3 up = std::fabs(d.y) > 0.999f ? Vec3(0, 0, -1) : Vec3(0, 1, 0);
      Vec3 eye = c + d * 60.0f;
      Mat4 view = Mat4::lookAt(eye, c, up);
      Mat4 proj = Mat4::ortho(-R, R, -R, R, 60.0f - R, 60.0f + R);
      Mat4 vpM = proj * view;
      std::memcpy(render::frame.view, view.m, 64);
      std::memcpy(render::frame.proj, proj.m, 64);
      std::memcpy(render::frame.viewProj, vpM.m, 64);
      render::frame.cam[0] = eye.x; render::frame.cam[1] = eye.y; render::frame.cam[2] = eye.z;
      render::uploadFrame();
      glViewport(ci * OCT_C, cj * OCT_C, OCT_C, OCT_C);
      glScissor(ci * OCT_C, cj * OCT_C, OCT_C, OCT_C);
      if (only >= 0) { glClearBufferfv(GL_COLOR, 0, cc0); glClearBufferfv(GL_COLOR, 1, cc1); glClear(GL_DEPTH_BUFFER_BIT); }
      for (auto& p : sp->parts) {
        Shader& s = render::objectFor(p.mat, IM_NONE, OF_CAPTURE);
        s.set1f("u_octCap", 1.0f);
        render::setModel(s, Mat4());
        p.mesh->draw();
        s.set1f("u_octCap", 0.0f);
      }
    }
    if (only < 0 || mips) {  // whole type captured: store it (full capture: before the next type reuses the scratch)
      glDisable(GL_SCISSOR_TEST);
      storeOctLayer(t);
      if (dump) {
        std::vector<uint8_t> px((size_t)OCT_S * OCT_S * 4), rgb((size_t)OCT_S * OCT_S * 3);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g_octFbo);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glReadPixels(0, 0, OCT_S, OCT_S, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
        for (int y = 0; y < OCT_S; y++)
          for (int x = 0; x < OCT_S; x++)
            for (int k = 0; k < 3; k++) {
              const uint8_t* q = &px[((size_t)(OCT_S - 1 - y) * OCT_S + x) * 4];
              rgb[((size_t)y * OCT_S + x) * 3 + k] = q[3] ? q[k] : (uint8_t)(k == 2 ? 255 : 0);
            }
        std::string name = sp->file;
        for (auto& ch : name) if (ch == '/' || ch == '\\' || ch == ':') ch = '_';
        char fn[512];
        std::snprintf(fn, sizeof fn, "%s/oct%02d_%s.png", dump, t, name.c_str());
        ::hwWritePng(fn, OCT_S, OCT_S, rgb.data());
      }
      glBindFramebuffer(GL_FRAMEBUFFER, g_octFbo);
      glEnable(GL_SCISSOR_TEST);
    }
    t++;
  }
  glDisable(GL_SCISSOR_TEST);
  render::frame = saved;
  render::uploadFrame();
  if (only < 0 || g_octReady) { g_octReady = true; g_treeBand = 4.0f; g_impMergeDirty = true; }  // short hand-over: far fewer trees sit half-dissolved (stippled) at any moment
  glBindFramebuffer(GL_FRAMEBUFFER, prevFbo);
  glViewport(vp[0], vp[1], vp[2], vp[3]);
}


Mesh g_canopy;
// the canopy sheet is cut into 160 m tiles so only those in view and inside the haze are sent to the GPU
struct CanopyTile { size_t first; GLsizei count; Vec3 mn, mx; size_t firstF = 0; GLsizei countF = 0; };   // F: the far version (v1.3.31)
std::vector<CanopyTile> g_canopyTiles;
const float CANOPY_STEP = 5.0f;

const char* CANOPY_VS = R"(
layout(location=0) in vec3 a_pos;
layout(location=1) in vec4 a_col;
layout(location=2) in vec4 a_nrm;
out vec3 v_wpos;
out vec4 v_c;
out vec3 v_n;
out float v_depth;
flat out float v_t;
void main(){
  v_wpos = a_pos;
  v_c = a_col;
  v_t = a_col.b;
  v_n = normalize(a_nrm.xyz);
  vec4 vp = u_view * vec4(a_pos, 1.0);
  v_depth = -vp.z;
  gl_Position = u_proj * vp;
}
)";

const char* CANOPY_FS = R"(
float g_clump = 0.6;
in vec3 v_wpos;
in vec4 v_c;
in vec3 v_n;
in float v_depth;
flat in float v_t;
uniform vec2 u_in;
uniform float u_row[16];
uniform float u_rows;
uniform sampler2D u_atlas;
out vec4 fragColor;
void main(){
  float cov = 1.0, bkey = v_c.r;
  // bare broadleaf crowns in winter: the far canopy thins to the few evergreen and leftover crowns
  cov *= 1.0 - u_bare * 0.95 * (1.0 - v_c.g);
  if (cov < 0.24 + 0.16 * vnoise(v_wpos.xz * 0.22)) discard;
  float d = distance(v_wpos.xz, u_camPos.xz);
  float fin = smoothstep(u_in.x, u_in.y, d);
  float dh = FADE_NOISE_STATIC();
  if (dh < 1.0 - fin) discard;
  float pine = v_c.g, rnd = v_c.b;
  float n1 = fract(sin(dot(floor(v_wpos.xz * 0.35), vec2(41.3, 289.1))) * 9631.7);
  vec3 summer = mix(vec3(0.16, 0.27, 0.07), vec3(0.24, 0.33, 0.09), n1);
  vec3 autumn = mix(mix(vec3(0.55, 0.16, 0.04), vec3(0.62, 0.32, 0.05), rnd), vec3(0.5, 0.42, 0.08), n1 * 0.5);
  vec3 bare = vec3(0.13, 0.1, 0.085);
  vec3 dec = mix(summer, autumn, u_autumn);
  dec = mix(dec, bare, u_bare * 0.8);
  dec = mix(dec, dec * vec3(0.9, 1.15, 0.8), u_spring);
  vec3 pin = mix(vec3(0.06, 0.15, 0.08), vec3(0.09, 0.19, 0.1), n1);
  vec3 alb = mix(dec, pin, pine);
  // match the real tree colour: average of this tree type's impostor (captured with current season)
  int ti = int(v_t * 255.0);
  float row = ti < 16 ? u_row[ti] : -1.0;
  if (row >= 0.0) {
    vec4 a = textureLod(u_atlas, vec2(0.5, (row + 0.62) / u_rows), 6.0);
    if (a.a > 0.05) { vec3 tc = (a.rgb - vec3(0.42, 0.38, 0.26) * (1.0 - a.a)) / a.a; tc = tc * tc * 0.85; alb = mix(alb, tc, 0.95); }   // same colour as the billboards (was 75%): no colour step at the hand-over
  }
  // individual crowns: lumpy tops with sunlit and shaded sides
  vec2 cq = v_wpos.xz * 0.28;
  float crown = vnoise(cq);   // one noise tap (was 6): ~half the far-canopy pixel cost
  vec3 n = normalize(v_n);
  {  // v1.1.17: leafy, ragged outlines: near the silhouette (surface turning away from the eye) clumps of the crown
     // are cut away, so the edges break up against the sky instead of drawing a clean polygon (trunks excluded)
    float edge = 1.0 - abs(dot(n, normalize(u_camPos - v_wpos)));
    vec2 cp = v_wpos.xz * 0.75 + vec2(v_wpos.y * 0.9, -v_wpos.y * 0.6);
    float clump = vnoise(cp) * 0.6 + vnoise(cp * 2.7 + 5.0) * 0.4;   // leaf masses ~1.3 m with smaller tufts
    if (v_c.a > 0.02 && edge * 1.5 - clump > 0.62) discard;          // scalloped, gappy outline
    if (v_c.a > 0.02) {
      g_clump = clump;
      // bend the normal with the clumps so each leaf mass has its own lit top and shaded underside
      n = normalize(n + vec3(vnoise(cp + 1.7) - 0.5, clump - 0.4, vnoise(cp + 9.3) - 0.5) * 1.1);
    }
  }

  alb *= mix(0.88, 1.06, crown);
  alb *= mix(0.55, 1.15, smoothstep(0.15, 0.85, g_clump));   // v1.1.17b: dark gaps between leaf masses
  float hgt = v_c.a;
  {  // spring blossom: same trees as up close
    float lSpr = clamp(u_spring * 1.5 - smoothstep(10.0, 160.0, v_wpos.y) * 0.5, 0.0, 1.0);
    alb = mix(alb, vec3(0.62, 0.3, 0.38), (1.0 - pine) * step(0.72, bkey) * 0.7 * lSpr * smoothstep(0.3, 0.6, hgt));
  }
  alb *= mix(0.5, 1.12, hgt);                       // self-shadowed underside, bright tips
  float tj = fract(sin(v_t * 91.7 + floor(v_wpos.x * 0.25) * 1.3 + floor(v_wpos.z * 0.25) * 7.1) * 4375.5);
  alb *= mix(vec3(0.9, 0.95, 0.88), vec3(1.08, 1.06, 0.96), tj);  // tree-to-tree hue / brightness variety
  alb *= 1.12;
  alb *= mix(0.84, 1.14, bkey) * vec3(1.0 + 0.14 * (fract(bkey * 7.31) - 0.5), 1.0, 1.0 - 0.2 * (fract(bkey * 3.17) - 0.5));   // v0.9.86: per-tree tint as up close
  alb *= vec3(0.86, 0.96, 0.84);   // v0.9.86: deeper green far forest (reads as a solid wall, not pale)
  float snowP = smoothstep(0.35, 0.75, fract(sin(dot(floor(v_wpos.xz * 0.6), vec2(17.1, 93.7))) * 3758.5));
  alb = mix(alb, vec3(0.8, 0.83, 0.88), u_snow * smoothstep(0.55, 0.95, n.y) * mix(0.15, 0.45, snowP) * (1.0 - 0.5 * pine));
  alb *= (0.62 + 0.3 * n1);
  if (v_c.a < 0.01) alb = vec3(0.11, 0.085, 0.06);   // v1.1.17: trunk
  vec3 lit = lambert(alb, n, envLight(v_wpos)) * mix(0.7, 1.0, cov);
  float back = pow(max(0.0, dot(normalize(v_wpos - u_camPos), u_sunDir.xyz)), 4.0);   // sun through the leaves (rim glow)
  lit += alb * vec3(1.0, 0.9, 0.55) * back * 0.45 * hgt;
  vec3 c = outColor(lit);  // cloud shadows reach the far forest too
  // aerial perspective: distant forest takes the sky's colour, warm gold toward the sun, cool blue away from it
  vec3 vd = normalize(v_wpos - u_camPos);
  float toSun = clamp(dot(normalize(vd.xz + 1e-4), normalize(u_sunDir.xz + 1e-4)) * 0.5 + 0.5, 0.0, 1.0);
  vec3 air = mix(vec3(0.42, 0.56, 0.78), vec3(1.0, 0.8, 0.55), toSun * toSun) * fogTint(v_wpos) * 1.6;
  float aer = smoothstep(120.0, 900.0, v_depth) * 0.4 * clamp(u_sunDir.y * 4.0 + 0.2, 0.0, 1.0);
  c = mix(c, air, aer);
  c = mix(c, fogTint(v_wpos), fogGround(v_wpos, v_depth));
  fragColor = vec4(c, 1.0);
}
)";

// Merged distant forest: every tree beyond the impostor range becomes a tiny closed crown (two stacked 5-sided
// cones for pines, a 5-sided dome for broadleaf), all crowns of a 64 m tile baked into one mesh and drawn with
// one call. Real silhouettes against the sky and valley instead of the old smooth canopy sheet.
void buildCanopy() {
  CellCache tmp;
  tmp.limit = 1 << 30;
  int nc = (int)std::ceil(MAP_HALF / CELL);
  const auto& slots = g_layerSlots[L_TREE];
  std::vector<float> slotH(slots.size(), 10), slotR(slots.size(), 3);
  std::vector<bool> slotPine(slots.size(), false);
  for (size_t i = 0; i < slots.size(); i++) {
    if (!slots[i]) continue;
    float mx = 0, rr = 0;
    for (auto& p : slots[i]->parts) {
      mx = std::max(mx, p.mesh->bmax.y);
      rr = std::max(rr, std::max(std::max(std::fabs(p.mesh->bmin.x), p.mesh->bmax.x), std::max(std::fabs(p.mesh->bmin.z), p.mesh->bmax.z)));
    }
    slotH[i] = mx;
    slotR[i] = rr;
    slotPine[i] = slots[i]->file.find("Pine") != std::string::npos;
  }
  const float TS = 128;   // 128 m tiles: ~4x fewer draw calls than 64 m, culling still tight enough
  const int NT = (int)std::ceil(2 * MAP_HALF / TS);
  struct T { float x, z, y, h, r; uint8_t pine, type; float rot; };
  std::vector<std::vector<T>> tiles((size_t)NT * NT);
  size_t ntree = 0;
  for (int cx = -nc; cx < nc; cx++)
    for (int cz = -nc; cz < nc; cz++)
      for (const Item& it : getCell(tmp, L_TREE, cx, cz)) {
        if (it.file >= slots.size() || !slots[it.file] || blocked(it.x, it.z)) continue;
        int ti = std::max(0, std::min(NT - 1, (int)((it.x + MAP_HALF) / TS))), tj = std::max(0, std::min(NT - 1, (int)((it.z + MAP_HALF) / TS)));
        float h = slotH[it.file] * it.scale, r = std::max(1.8f, slotR[it.file] * it.scale * 1.12f);   // v0.9.86: fuller far crowns (was 0.95): the far forest closes up
        tiles[(size_t)tj * NT + ti].push_back({it.x, it.z, world::getTerrainHeight(it.x, it.z), h, r, (uint8_t)(slotPine[it.file] ? 1 : 0), (uint8_t)it.file, it.rot});
        ntree++;
      }
  // far away, lone meadow trees read as scattered dots: keep only trees with company (groves and forest)
  size_t lone = 0;
  {
    const float NR = 14;
    std::vector<std::vector<T>> keep(tiles.size());
    auto near = [&](const T& t) {
      int c = 0;
      int ti = (int)((t.x + MAP_HALF) / TS), tj = (int)((t.z + MAP_HALF) / TS);
      for (int dj = -1; dj <= 1; dj++)
        for (int di = -1; di <= 1; di++) {
          int a = ti + di, b = tj + dj;
          if (a < 0 || b < 0 || a >= NT || b >= NT) continue;
          for (const T& o : tiles[(size_t)b * NT + a])
            if ((o.x - t.x) * (o.x - t.x) + (o.z - t.z) * (o.z - t.z) < NR * NR && ++c > 2) return c;
        }
      return c;
    };
    for (size_t k = 0; k < tiles.size(); k++)
      for (const T& t : tiles[k]) { keep[k].push_back(t); if (near(t) <= 2) lone++; }   // lone trees kept: dropping them made them vanish past the billboard range
    tiles.swap(keep);
  }
  MeshData md;
  md.fmt = VFmt::P3C4N4;
  uint32_t nv = 0;
  auto vert = [&](float x, float y, float z, Vec3 n, uint32_t col) {
    VtxP3C4N4 v;
    v.p[0] = x; v.p[1] = y; v.p[2] = z;
    v.c = col;
    n = n.normalized();
    v.n[0] = (int8_t)(n.x * 127); v.n[1] = (int8_t)(n.y * 127); v.n[2] = (int8_t)(n.z * 127); v.n[3] = 0;
    const uint8_t* b = (const uint8_t*)&v;
    md.verts.insert(md.verts.end(), b, b + sizeof v);
    md.bmin = {std::min(md.bmin.x, x), std::min(md.bmin.y, y), std::min(md.bmin.z, z)};
    md.bmax = {std::max(md.bmax.x, x), std::max(md.bmax.y, y), std::max(md.bmax.z, z)};
    return nv++;
  };
  const int S = 6;
  // ring of S verts at height y, radius r; returns first index
  auto ring = [&](const T& t, float y, float r, float up, float rot, uint32_t col, float ox = 0, float oz = 0) {
    uint32_t f = nv;
    for (int k = 0; k < S; k++) {
      float a = rot + k * TAU / S, ca = std::cos(a), sa = std::sin(a);
      float wob = 0.85f + 0.3f * (float)(((unsigned)((int)(t.x * 7.0f) * 73856093) ^ (unsigned)((int)(t.z * 7.0f) * 19349663) ^ (unsigned)(k * 83492791)) % 1000u) / 1000.0f;
      vert(t.x + ox + ca * r * wob, t.y + y, t.z + oz + sa * r * wob, Vec3(ca, up, sa), col);
    }
    return f;
  };
  auto band = [&](uint32_t lo, uint32_t hi) {
    for (int k = 0; k < S; k++) {
      uint32_t a = lo + k, b = lo + (k + 1) % S, c = hi + k, d = hi + (k + 1) % S;
      md.idx.insert(md.idx.end(), {a, c, b, b, c, d});
    }
  };
  auto cap = [&](uint32_t r0, uint32_t apex) { for (int k = 0; k < S; k++) md.idx.insert(md.idx.end(), {r0 + k, apex, r0 + (k + 1) % S}); };
  g_canopyTiles.clear();
  for (int tj = 0; tj < NT; tj++)
    for (int ti = 0; ti < NT; ti++) {
      auto& L = tiles[(size_t)tj * NT + ti];
      if (L.empty()) continue;
      CanopyTile ct{md.idx.size(), 0, Vec3(1e9f, 1e9f, 1e9f), Vec3(-1e9f, -1e9f, -1e9f)};
      for (const T& t : L) {
        // alpha = height in the crown (shader: dark, shaded underside -> sunlit tips)
        float bk = std::fmod(std::floor(t.x * 2.0f) * 0.6180339f + std::floor(t.z * 2.0f) * 0.7548777f, 1.0f); if (bk < 0) bk += 1;
        auto C = [&](float ao) { return (uint32_t)(bk * 255) | ((uint32_t)(t.pine * 255) << 8) | ((uint32_t)((t.type + 0.5f) / 255.0f * 255) << 16) | ((uint32_t)(clampf(ao, 0, 1) * 255) << 24); };
        if (t.pine) {
          // three tiers: a narrow, layered spire instead of one fat cone
          const float yb[3] = {0.14f, 0.42f, 0.66f}, yt[3] = {0.55f, 0.8f, 1.0f}, rr[3] = {0.95f, 0.7f, 0.42f};
          for (int k = 0; k < 3; k++) {
            uint32_t r0 = ring(t, t.h * yb[k], t.r * rr[k] * 0.85f, -0.1f, t.rot + k * 0.5f, C(0.15f + 0.25f * k));
            uint32_t a0 = vert(t.x, t.y + t.h * yt[k], t.z, Vec3(0, 1, 0), C(0.75f + 0.12f * k));
            cap(r0, a0);
          }
        } else {
          // v1.1.17: three smaller lumps clustered on a visible trunk (was two big domes sitting on the ground: from a
          // distance they read as cones / pyramids). Each lump: a pinched underside, a wide middle, a low rounded top.
          for (int l = 0; l < 3; l++) {
            // v1.1.17b: tall oval clumps reaching low down the trunk (the first version was a flat cap on a bare
            // stalk: mushrooms). Main clump 0.28-1.0 of the height; two side clumps lower and offset.
            float ang = t.rot * 3.1f + l * 2.1f, off = t.r * (l == 0 ? 0.1f : 0.38f);
            float ox = std::cos(ang) * off, oz = std::sin(ang) * off, sc = l == 0 ? 0.88f : 0.66f, yo = l == 0 ? 0.0f : -0.12f + 0.05f * l;
            float sy = l == 0 ? 1.0f : 0.75f;   // side clumps are shorter
            uint32_t r0 = ring(t, t.h * (0.28f + yo), t.r * 0.5f * sc, -0.75f, t.rot + l, C(0.1f), ox, oz);
            uint32_t r1 = ring(t, t.h * (0.28f + yo + 0.27f * sy), t.r * 1.0f * sc, 0.0f, t.rot + l + 0.52f, C(0.5f), ox, oz);
            uint32_t r2 = ring(t, t.h * (0.28f + yo + 0.52f * sy), t.r * 0.78f * sc, 0.6f, t.rot + l + 1.05f, C(0.82f), ox, oz);
            uint32_t a = vert(t.x + ox, t.y + t.h * (0.28f + yo + 0.72f * sy), t.z + oz, Vec3(0, 1, 0), C(1.0f));
            band(r0, r1);
            band(r1, r2);
            cap(r2, a);
          }
          {  // the trunk under the crown: a thin dark three-sided post
            float tr = std::max(0.12f, t.r * 0.09f);
            uint32_t tb = nv;
            for (int k = 0; k < 3; k++) {
              float a2 = t.rot + k * TAU / 3, ca = std::cos(a2), sa = std::sin(a2);
              vert(t.x + ca * tr, t.y - 0.3f, t.z + sa * tr, Vec3(ca, 0, sa), C(0.0f) & 0x00ffffffu);
              vert(t.x + ca * tr * 0.6f, t.y + t.h * 0.34f, t.z + sa * tr * 0.6f, Vec3(ca, 0, sa), C(0.0f) & 0x00ffffffu);
            }
            for (int k = 0; k < 3; k++) {
              uint32_t a0 = tb + k * 2, b0 = tb + ((k + 1) % 3) * 2;
              md.idx.insert(md.idx.end(), {a0, a0 + 1, b0, b0, a0 + 1, b0 + 1});
            }
          }
        }
        ct.mn = Vec3(std::min(ct.mn.x, t.x - t.r), std::min(ct.mn.y, t.y), std::min(ct.mn.z, t.z - t.r));
        ct.mx = Vec3(std::max(ct.mx.x, t.x + t.r), std::max(ct.mx.y, t.y + t.h), std::max(ct.mx.z, t.z + t.r));
      }
      ct.count = (GLsizei)(md.idx.size() - ct.first);
      // v1.3.31 far version (past ~320 m, or sooner seen from high up): every other tree, one fuller lump (~1/10 the
      // triangles). From a summit the whole valley is in view: this was 36 ms of a 65 ms frame on a P600
      ct.firstF = md.idx.size();
      for (const T& t : L) {
        float hk = std::fmod(std::floor(t.x * 1.7f) * 0.7548777f + std::floor(t.z * 1.7f) * 0.5698403f, 1.0f); if (hk < 0) hk += 1;
        if (hk > 0.55f) continue;
        float bk = std::fmod(std::floor(t.x * 2.0f) * 0.6180339f + std::floor(t.z * 2.0f) * 0.7548777f, 1.0f); if (bk < 0) bk += 1;
        auto C = [&](float ao) { return (uint32_t)(bk * 255) | ((uint32_t)(t.pine * 255) << 8) | ((uint32_t)((t.type + 0.5f) / 255.0f * 255) << 16) | ((uint32_t)(clampf(ao, 0, 1) * 255) << 24); };
        if (t.pine) {
          uint32_t r0 = ring(t, t.h * 0.12f, t.r * 1.05f, -0.1f, t.rot, C(0.2f));
          cap(r0, vert(t.x, t.y + t.h, t.z, Vec3(0, 1, 0), C(0.85f)));
        } else {
          uint32_t r0 = ring(t, t.h * 0.22f, t.r * 0.75f, -0.75f, t.rot, C(0.15f));
          uint32_t r1 = ring(t, t.h * 0.55f, t.r * 1.3f, 0.1f, t.rot + 0.52f, C(0.55f));
          band(r0, r1);
          cap(r1, vert(t.x, t.y + t.h * 0.98f, t.z, Vec3(0, 1, 0), C(1.0f)));
        }
      }
      ct.countF = (GLsizei)(md.idx.size() - ct.firstF);
      if (ct.count > 0) g_canopyTiles.push_back(ct);
    }
  md.vertexCount = nv;
  if (std::getenv("HW_CANOPYSTAT")) std::printf("CANOPY lone %zu trees %zu tiles %zu verts %u tris %zu (%.1f MB)\n", lone, ntree, g_canopyTiles.size(), nv, md.idx.size() / 3, (md.verts.size() + md.idx.size() * 4) / 1048576.0);
  if (!md.idx.empty()) g_canopy = uploadMesh(md);
}
}  // namespace

namespace forest {
unsigned rockMaskTexture() { return rockMaskTex(); }

float grassDensity(float x, float z) {
  if (LAYERS.empty()) defineLayers();
  int biome;
  return LAYERS[L_GRASS].chance(x, z, world::getTerrainHeight(x, z)) * biomeFlora(L_GRASS, x, z, biome);
}


std::vector<AssetRequest> requiredFiles() {
  if (LAYERS.empty()) defineLayers();
  const char* names[4] = {"grass", "under", "rock", "tree"};
  std::vector<AssetRequest> out;
  for (auto& L : LAYERS)
    for (auto& f : L.files)
      if (f.first.rfind("proc:", 0) != 0 && f.first.rfind("ptree:", 0) != 0 && f.first.rfind("mtree:", 0) != 0) out.push_back({f.first, names[L.id], L.colorFloor});
  for (auto f : GARDEN_FILES) out.push_back({f, "under", -1});
  return out;
}

void init() {
  if (LAYERS.empty()) defineLayers();
  for (int k = 0; k < 3; k++) {
    const char* names[3] = {"lush", "dry", "bloom"};
    g_procMesh[k] = uploadMesh(buildClump(k, (uint32_t)(std::strlen(names[k]) * 7919 + 17)));
  }
  g_layerSlots.assign(4, {});
  for (const LayerDef& L : LAYERS) {
    for (size_t fi = 0; fi < L.files.size(); fi++) {
      const std::string& file = L.files[fi].first;
      auto slot = std::make_unique<FileSlot>();
      slot->file = file;
      slot->layer = L.id;
      if (file.rfind("proc:", 0) == 0) {
        int k = file == "proc:lush" ? 0 : file == "proc:dry" ? 1 : 2;
        PartSlot p;
        p.mesh = &g_procMesh[k];
        p.mat.name = "GrassBlades";
        p.mat.kind = SeasonKind::Grass;
        p.mat.cutout = false;
        p.proc = true;
        slot->parts.push_back(p);
      } else {
        const Asset* a = assets::get(file);
        if (!a) {
          g_layerSlots[L.id].push_back(nullptr);
          continue;
        }
        slot->heavy = a->tris > 5000;
        for (const AssetPart& ap : a->parts) {
          PartSlot p;
          p.cardLod = ap.cardLod;
          p.mesh = &ap.mesh;
          p.lod = ap.lod.vao ? &ap.lod : &ap.mesh;
          p.mat = ap.mat;
          p.mat.kind = assets::kindFor(ap.mat.name, LAYER_NAMES[L.id]);
          slot->parts.push_back(p);
        }
      }
      for (size_t k = 0; k < slot->parts.size(); k++) {
        auto& p = slot->parts[k];
        auto& o = slot->parts[0];
        p.batch.create(p.mesh, InstKind::Lite, k ? o.batch.ivbo : 0);
        p.shadowBatch.create(p.lod && p.lod->vao ? p.lod : p.mesh, InstKind::Lite, k ? o.shadowBatch.ivbo : 0);
        if (L.id != L_GRASS && p.lod) {
          p.lodBatch.create(p.cardLod ? p.mesh : p.lod, InstKind::Lite, k && o.lodBatch.ivbo ? o.lodBatch.ivbo : 0);
          if (p.lod != p.mesh) slot->hasLod = true;
        }
      }
      if (std::getenv("HW_FPROF")) for (auto& p : slot->parts) std::printf("lod %-36s full %6d lod %6d\n", slot->file.c_str(), p.mesh->count / 3, p.lod ? p.lod->count / 3 : -1);
      g_layerSlots[L.id].push_back(slot.get());
      g_slots.push_back(std::move(slot));
    }
  }
  std::vector<std::array<float, 6>> spots;
  gardenSpots(spots);
  for (int fi = 0; fi < 5; fi++) {
    const Asset* a = assets::get(GARDEN_FILES[fi]);
    if (!a) continue;
    Garden g;
    g.asset = a;
    for (auto& s : spots)
      if ((int)s[5] == fi) g.items.push_back({s[0], s[1], s[2], s[4], s[3]});
    for (const AssetPart& ap : a->parts) {
      InstBatch b, f;
      b.create(&ap.mesh, InstKind::Lite);
      f.create(ap.lod.vao ? &ap.lod : &ap.mesh, InstKind::Lite);
      g.batches.push_back(b);
      g.farBatches.push_back(f);
    }
    g_garden.push_back(std::move(g));
  }
  buildCanopy();
}

void setBlockers(const std::vector<Blocker>& b) {
  g_blockers = b;
  g_dirty = true;
}

void markDirty() { g_dirty = true; }

static bool g_jumped = false;
void seasonJumped() { g_jumped = true; }

static void inventory() {
  // HW_INVENTORY: every placed type on the whole map, its triangles, and what this frame draws of it
  CellCache tmp; tmp.limit = 1 << 30;
  int nc = (int)std::ceil(MAP_HALF / CELL);
  const char* LN[4] = {"grass", "undergrowth", "rocks/logs", "trees"};
  for (const LayerDef& L : LAYERS) {
    if (L.id == L_GRASS) continue;
    std::vector<long long> cnt(L.files.size(), 0);
    for (int cx = -nc; cx < nc; cx++)
      for (int cz = -nc; cz < nc; cz++)
        for (const Item& it : getCell(tmp, L.id, cx, cz)) if (it.file < cnt.size() && !blocked(it.x, it.z)) cnt[it.file]++;
    const auto& slots = g_layerSlots[L.id];
    for (size_t f = 0; f < L.files.size(); f++) {
      FileSlot* sl = f < slots.size() ? slots[f] : nullptr;
      long long tris = 0, lod = 0;
      if (sl) for (auto& p : sl->parts) { if (p.mesh) tris += p.mesh->count / 3; if (p.lod) lod += p.lod->count / 3; }
      std::fprintf(stderr, "INV %-11s %-28s placed %7lld  tris %6lld  lod %6lld  drawn: 3D %5zu  mid %5zu  billboard %5zu\n", LN[L.id], L.files[f].first.c_str(), cnt[f], tris, lod,
                  sl ? sl->visible.size() : 0, sl ? sl->midVisible.size() : 0, sl ? sl->farVisible.size() : 0);
    }
  }
  std::fflush(stdout);
}

void update(const Vec3& cam, const Vec3& fwd) {
  { static int fr = 0; static const bool inv = std::getenv("HW_INVENTORY") != nullptr; if (inv && ++fr == 40) inventory(); }
  pollImpRowJobs();
  static bool s_maskSeen = false;   // the stony-ground mask arrived: rebuild so grass thins around the rocks
  if (!s_maskSeen && g_rockMaskReady.load(std::memory_order_acquire)) { s_maskSeen = true; g_dirty = true; }
  static unsigned recapAt = 0;
  if (g_jumped && g_impSig >= 0 && std::fabs(seasonSig() - g_impSig) <= 0.5f && g_capNext < 0) g_jumped = false;   // same season as the pictures already taken: nothing to redo
  if (g_jumped && g_impSig >= 0) {
    g_jumped = false;
    g_capNext = -1;
    recapAt = render::frameNo + 240;
    captureImpostors();  // full capture in one go: no orange autumn pictures after loading a summer save
    g_impSig = g_capSig = seasonSig();
  }
  if (g_impSig < 0) {
    captureImpostors();
    if (g_impFbo) { g_impReady = true; g_dirty = true; }
    recapAt = render::frameNo + 240;   // once more a few seconds in: the first capture can run before the loaded season reaches the shaders (orange pictures in spring)
  } else if (g_capNext >= 0) {
    if ((render::frameNo % 3) == 0) {  // season impostor recapture: one slice every 3rd frame (never restart mid-way)
      // NP slices per type: small, even frame cost. Each type's mips and compressed copy are refreshed when its
      // last slice is done (before, only the very last type's compressed copy was ever refreshed)
      const int NP = g_octWanted ? 8 : 4, VW = 16 / NP;
      int type = g_capNext / NP, part = g_capNext % NP;
      bool last = type + 1 >= g_impTypes && part == NP - 1;
      captureImpostors(type, part == NP - 1, part * VW, part * VW + VW);
      g_capNext++;
      if (last) { g_impSig = g_capSig; g_capNext = -1; }
    }
  } else if (std::fabs(seasonSig() - g_impSig) > 0.5f || (recapAt && render::frameNo >= recapAt)) {
    recapAt = 0;
    g_capSig = seasonSig();
    g_capNext = 0;
  }
  Vec3 d(fwd.x, 0, fwd.z);
  if (d.lengthSq() < 1e-6f) d = {0, 0, -1};
  d.normalize();
  float yaw = std::atan2(d.x, d.z);
  float dYaw = std::fabs(yaw - g_lastYaw);
  if (dYaw > PI) dYaw = TAU - dYaw;
  float moved = hypot2(cam.x - g_lastPos.x, cam.z - g_lastPos.z);
  if (!g_worker.joinable()) {
    g_mainCache.limit = 60000;
    rebuild(cam.x, cam.z, d.x, d.z);
    g_lastPos = cam;
    g_lastYaw = yaw;
    g_dirty = false;
    g_worker = std::thread(workerLoop);
    cullVisible();
    return;
  }
  std::unique_lock<std::mutex> lk(g_jobMtx);
  if (g_jobDone) {
    g_jobDone = false;
    BuildJob J = std::move(g_job);
    lk.unlock();
    apply(J);
    lk.lock();
  }
  if (!g_jobPending && (g_dirty || moved > 9 || std::fabs(cam.y - g_lastPos.y) > 5)) {  // rebuild every ~9 m of travel or 5 m of climb (hill culling)
    g_dirty = false;
    g_lastPos = cam;
    g_lastYaw = yaw;
    g_job = BuildJob{cam.x, cam.z, d.x, d.z, g_blockers, {}, {}, {}, {}, {}};
    g_job.eyeY = cam.y;
    g_jobPending = true;
    g_jobCv.notify_one();
  }
  lk.unlock();
  cullVisible();
}

// ---- GPU-driven culling (OpenGL 4.3): the CPU still picks the nearby chunks, then a compute shader tests every
// tree in them against this frame's view frustum and the Hi-Z depth of an earlier frame, writes the survivors
// (keeping their near-to-far order) into a second instance buffer and the count straight into indirect draw
// commands. No per-tree CPU work, no upload when the camera only turns, and trees hidden behind a hill or a
// closer crown inside a visible chunk are no longer drawn.
const char* CULL_CS = R"(
layout(local_size_x = 256) in;
struct Inst { float x, y, z, s, yaw; };
layout(std430, binding = 0) readonly buffer InB { Inst inst[]; };
layout(std430, binding = 1) writeonly buffer OutB { Inst outI[]; };
layout(std430, binding = 2) buffer CmdB { uint cmd[]; };
uniform uint u_n;
uniform uint u_cmd0;   // first command (5 uints each) of this batch
uniform uint u_ncmd;
uniform vec4 u_planes[6];
uniform vec2 u_sph;    // bounding sphere: centre height above the base, radius (model units)
uniform int u_hzOn;
uniform mat4 u_hzVP;
uniform vec3 u_hzCam;
uniform ivec2 u_hzSize;
uniform sampler2D u_hz;
shared uint sCount[256];
bool visible(Inst t){
  vec3 c = vec3(t.x, t.y + u_sph.x * t.s, t.z);
  float r = u_sph.y * t.s;
  for (int k = 0; k < 6; k++) if (dot(u_planes[k].xyz, c) + u_planes[k].w < -r) return false;
  if (u_hzOn == 0) return true;
  vec3 mn = c - vec3(r), mx = c + vec3(r);
  vec3 dd = max(vec3(0.0), max(mn - u_hzCam, u_hzCam - mx));
  float nearD = length(dd);
  if (nearD < 6.0) return true;
  vec2 lo = vec2(1e9), hi = vec2(-1e9);
  for (int k = 0; k < 8; k++) {
    vec3 p = vec3((k & 1) != 0 ? mx.x : mn.x, (k & 2) != 0 ? mx.y : mn.y, (k & 4) != 0 ? mx.z : mn.z);
    vec4 q = u_hzVP * vec4(p, 1.0);
    if (q.w <= 0.1) return true;
    vec2 sp = q.xy / q.w;
    lo = min(lo, sp); hi = max(hi, sp);
  }
  if (any(lessThan(lo, vec2(-1.0))) || any(greaterThan(hi, vec2(1.0)))) return true;  // (partly) off-screen then: no data
  ivec2 t0 = max(ivec2(0), ivec2((lo * 0.5 + 0.5) * vec2(u_hzSize)) - 1);
  ivec2 t1 = min(u_hzSize - 1, ivec2((hi * 0.5 + 0.5) * vec2(u_hzSize)) + 1);
  ivec2 ext = t1 - t0 + 1;
  if (ext.x * ext.y > 96) return true;  // big on screen: not worth the risk (or the reads)
  float far = 0.0;
  for (int y = t0.y; y <= t1.y; y++)
    for (int x = t0.x; x <= t1.x; x++) far = max(far, texelFetch(u_hz, ivec2(x, y), 0).r);
  return nearD < far * 1.03 + 1.5;
}
void main(){
  // one workgroup per batch: each thread takes a contiguous run, so the survivors keep the CPU's
  // near-to-far order (crowns in front fill the depth buffer first)
  uint tid = gl_LocalInvocationID.x;
  uint per = (u_n + 255u) / 256u;
  uint a = tid * per, b = min(a + per, u_n);
  uint mask = 0u, n = 0u;  // runs are at most 32 long in practice; longer runs re-test in the write loop
  for (uint i = a; i < b; i++) { bool v = visible(inst[i]); if (v) { n++; if (i - a < 32u) mask |= 1u << (i - a); } }
  sCount[tid] = n;
  barrier();
  // exclusive scan of the 256 counts (Hillis-Steele in place, small enough)
  for (uint off = 1u; off < 256u; off <<= 1u) {
    uint add = tid >= off ? sCount[tid - off] : 0u;
    barrier();
    sCount[tid] += add;
    barrier();
  }
  uint base = sCount[tid] - n;
  for (uint i = a; i < b; i++) {
    bool v = i - a < 32u ? (mask & (1u << (i - a))) != 0u : visible(inst[i]);
    if (v) outI[base++] = inst[i];
  }
  if (tid == 255u) for (uint k = 0u; k < u_ncmd; k++) cmd[(u_cmd0 + k) * 5u + 1u] = sCount[255];
}
)";
struct GpuGroup { GLuint out = 0, src = 0; size_t cap = 0; int cmd0 = -1; int ncmd = 0; float cy = 0, R = 1; std::vector<InstBatch> vaos; };
std::unordered_map<const InstBatch*, GpuGroup> g_gpu;           // keyed by the batch that owns the instance buffer
std::unordered_map<const InstBatch*, std::pair<const InstBatch*, int>> g_gpuOf;  // any part's batch -> (owner, part index)
GLuint g_cullProg = 0, g_cmdBuf = 0;
int g_cmdUsed = 0, g_cmdCap = 0;
bool g_gpuOn = false;
bool gpuCullAvailable() {
  static int st = -1;
  if (st < 0) {
    st = 0;
    if (gfx::hasCompute() && !std::getenv("HW_NOGPUCULL")) {
      g_cullProg = gfx::compileCompute(CULL_CS);
      if (g_cullProg) { st = 1; std::printf("gpu culling: on (OpenGL 4.3 compute)\n"); }
    }
  }
  return st == 1;
}
static bool g_cullHz = false;
static void gpuCullBatches(int bsel) {  // 0 near batch, 1 mid (lod) batch
  for (auto& sp : g_slots) {
    if (sp->parts.empty()) continue;
    // v1.3.15: undergrowth is never culled on the GPU. Plants still vanished on the player's card a few metres away
    // although every CPU path (and this path on the test machine) keeps them; the CPU lists are already frustum- and
    // chunk-culled, so this costs little. Without an entry here drawBatch() draws the CPU list directly.
    if (sp->layer == L_UNDER || sp->layer == L_GRASS) continue;
    InstBatch PartSlot::*mb = bsel == 0 ? &PartSlot::batch : &PartSlot::lodBatch;
    InstBatch& owner = sp->parts[0].*mb;
    if (owner.count <= 0 || !owner.ivbo) continue;
    GpuGroup& g = g_gpu[&owner];
    if (g.src != owner.ivbo) {  // new or recycled batch: start over (old command slots are simply left unused)
      g.cmd0 = -1; g.cap = 0; g.src = owner.ivbo;
    }
    if (g.cmd0 < 0) {
      // first time: bounding sphere of the type, commands for every part sharing this buffer
      Vec3 mn{1e9f, 1e9f, 1e9f}, mx{-1e9f, -1e9f, -1e9f};
      for (auto& p : sp->parts) {
        mn = {std::min(mn.x, p.mesh->bmin.x), std::min(mn.y, p.mesh->bmin.y), std::min(mn.z, p.mesh->bmin.z)};
        mx = {std::max(mx.x, p.mesh->bmax.x), std::max(mx.y, p.mesh->bmax.y), std::max(mx.z, p.mesh->bmax.z)};
      }
      float rxz = std::max(std::max(std::fabs(mn.x), std::fabs(mx.x)), std::max(std::fabs(mn.z), std::fabs(mx.z)));
      g.cy = (mn.y + mx.y) * 0.5f;
      g.R = std::sqrt(rxz * rxz + (mx.y - mn.y) * (mx.y - mn.y) * 0.25f) * 1.15f + 0.3f;  // + wind sway
      int n = 0;
      for (auto& p : sp->parts) if ((p.*mb).ivbo == owner.ivbo) n++;
      if (g_cmdUsed + n > g_cmdCap) {
        // grow the command buffer (keeps old contents)
        int cap = std::max(256, (g_cmdUsed + n) * 2);
        GLuint nb = 0;
        glGenBuffers(1, &nb);
        glBindBuffer(GL_COPY_WRITE_BUFFER, nb);
        glBufferData(GL_COPY_WRITE_BUFFER, cap * 20, nullptr, GL_DYNAMIC_DRAW);
        if (g_cmdBuf) {
          glBindBuffer(GL_COPY_READ_BUFFER, g_cmdBuf);
          glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, 0, 0, g_cmdUsed * 20);
          glDeleteBuffers(1, &g_cmdBuf);
        }
        g_cmdBuf = nb; g_cmdCap = cap;
      }
      g.cmd0 = g_cmdUsed; g.ncmd = n; g_cmdUsed += n;
      glBindBuffer(GL_COPY_WRITE_BUFFER, g_cmdBuf);
      int k = 0;
      for (auto& p : sp->parts) {
        if ((p.*mb).ivbo != owner.ivbo) continue;
        uint32_t c[5] = {(uint32_t)p.mesh->count, 0, 0, 0, 0};
        glBufferSubData(GL_COPY_WRITE_BUFFER, (g.cmd0 + k) * 20, 20, c);
        g_gpuOf[&(p.*mb)] = {&owner, k};
        k++;
      }
    }
    if (g.cap < owner.capacity) {
      if (!g.out) glGenBuffers(1, &g.out);
      glBindBuffer(GL_ARRAY_BUFFER, g.out);
      glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(owner.capacity * sizeof(InstLite)), nullptr, GL_DYNAMIC_DRAW);
      gfx::addBufferBytes((long long)((owner.capacity - g.cap) * sizeof(InstLite)));
      g.cap = owner.capacity;
      for (auto& v : g.vaos) v.destroy();
      g.vaos.clear();
      for (auto& p : sp->parts) {
        if ((p.*mb).ivbo != owner.ivbo) continue;
        g.vaos.emplace_back();
        g.vaos.back().create(p.mesh, InstKind::Lite, g.out);
      }
    }
    glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 0, owner.ivbo);
    glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 1, g.out);
    static GLint lN = glGetUniformLocation(g_cullProg, "u_n"), lC = glGetUniformLocation(g_cullProg, "u_cmd0"),
                 lK = glGetUniformLocation(g_cullProg, "u_ncmd"), lS = glGetUniformLocation(g_cullProg, "u_sph");
    glUniform1ui(lN, (GLuint)owner.count);
    glUniform1ui(lC, (GLuint)g.cmd0);
    glUniform1ui(lK, (GLuint)g.ncmd);
    glUniform2f(lS, g.cy, g.R);
    // v1.3.13: undergrowth skips the Hi-Z test here too: the depth pyramid includes the see-through grass, so a
    // jalapeno or flower standing in grass was culled as "hidden" a few metres away (the CPU-side skip was not enough)
    static GLint lH = glGetUniformLocation(g_cullProg, "u_hzOn");
    glUniform1i(lH, (g_cullHz && sp->layer != L_UNDER && sp->layer != L_GRASS) ? 1 : 0);
    gfx::dispatchCompute(1, 1, 1);
  }
}
void gpuCullForest() {
  g_gpuOn = false;
  if (!gpuCullAvailable()) return;
  glUseProgram(g_cullProg);
  // frustum planes from this frame's camera
  const float* m = render::cam.viewProj.m;
  float pl[6][4];
  for (int i = 0; i < 3; i++)
    for (int sgn = 0; sgn < 2; sgn++) {
      float* p = pl[i * 2 + sgn];
      for (int k = 0; k < 4; k++) p[k] = m[k * 4 + 3] + (sgn ? -1.0f : 1.0f) * m[k * 4 + i];
      float l = std::sqrt(p[0] * p[0] + p[1] * p[1] + p[2] * p[2]);
      for (int k = 0; k < 4; k++) p[k] /= std::max(l, 1e-6f);
    }
  glUniform4fv(glGetUniformLocation(g_cullProg, "u_planes"), 6, &pl[0][0]);
  unsigned hz = 0; Mat4 hvp; Vec3 hcam; int hw = 0, hh = 0;
  bool hzOn = render::hizTexture(hz, hvp, hcam, hw, hh);
  glUniform1i(glGetUniformLocation(g_cullProg, "u_hzOn"), hzOn ? 1 : 0);
  g_cullHz = hzOn;
  glUniformMatrix4fv(glGetUniformLocation(g_cullProg, "u_hzVP"), 1, GL_FALSE, hvp.m);
  glUniform3f(glGetUniformLocation(g_cullProg, "u_hzCam"), hcam.x, hcam.y, hcam.z);
  glUniform2i(glGetUniformLocation(g_cullProg, "u_hzSize"), hw, hh);
  glUniform1i(glGetUniformLocation(g_cullProg, "u_hz"), 31);
  glActiveTexture(GL_TEXTURE31);
  glBindTexture(GL_TEXTURE_2D, hzOn ? hz : 0);
  glActiveTexture(GL_TEXTURE0);
  if (g_cmdBuf) glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 2, g_cmdBuf);
  gpuCullBatches(0);
  gpuCullBatches(1);
  if (g_cmdBuf) glBindBufferBase(gfx::SHADER_STORAGE_BUFFER, 2, g_cmdBuf);  // (re)bound after a grow
  gfx::memoryBarrier(gfx::SHADER_STORAGE_BARRIER | gfx::COMMAND_BARRIER | gfx::VERTEX_ATTRIB_BARRIER);
  glUseProgram(0);
  g_gpuOn = g_cmdBuf != 0;
}
// draw one part's instances: from the GPU-culled buffer with an indirect command when available
static void drawBatch(const InstBatch& b) {
  if (g_gpuOn) {
    auto it = g_gpuOf.find(&b);
    if (it != g_gpuOf.end()) {
      auto gi = g_gpu.find(it->second.first);
      if (gi != g_gpu.end() && it->second.second < (int)gi->second.vaos.size() && gi->second.cap >= (size_t)b.count &&
          gi->second.vaos[it->second.second].mesh == b.mesh && gi->second.src == b.ivbo) {
        const GpuGroup& g = gi->second;
        glBindVertexArray(g.vaos[it->second.second].vao);
        glBindBuffer(gfx::DRAW_INDIRECT_BUFFER, g_cmdBuf);
        const void* off = (const void*)(uintptr_t)((g.cmd0 + it->second.second) * 20);
        if (b.mesh->ibo) gfx::drawElementsIndirect(GL_TRIANGLES, b.mesh->indexType, off);
        else gfx::drawArraysIndirect(GL_TRIANGLES, off);
        glBindBuffer(gfx::DRAW_INDIRECT_BUFFER, 0);
        gfx::drawCalls++;
        gfx::triangles += (long long)(b.mesh->count / 3) * b.count;  // upper bound (the real count stays on the GPU)
        return;
      }
    }
  }
  b.draw();
}
// v1.3.22: the player's trail for bending undergrowth: now, and where they were 0.15 / 0.3 / 0.45 s ago (weaker), so a
// plant you pass springs back over about half a second instead of snapping upright
static float g_push[16] = {};
void updatePlantPush(float x, float z, float dt, bool active) {
  { static const char* pa = std::getenv("HW_PUSHAT"); if (pa) { std::sscanf(pa, "%f,%f", &x, &z); active = true; } }   // test hook: push from a fixed point
  static float hist[3][2] = {{x, z}, {x, z}, {x, z}};
  static float acc = 0;
  acc += dt;
  if (acc >= 0.15f) { acc = 0; hist[2][0] = hist[1][0]; hist[2][1] = hist[1][1]; hist[1][0] = hist[0][0]; hist[1][1] = hist[0][1]; hist[0][0] = x; hist[0][1] = z; }
  const float px[4] = {x, hist[0][0], hist[1][0], hist[2][0]}, pz[4] = {z, hist[0][1], hist[1][1], hist[2][1]};
  for (int i = 0; i < 4; i++) { g_push[i * 4] = px[i]; g_push[i * 4 + 1] = pz[i]; g_push[i * 4 + 2] = 0.75f; g_push[i * 4 + 3] = active ? 1.0f - 0.27f * i : 0.0f; }
}
static float g_instVar = 0;   // v0.9.98: per-instance shape/colour variation strength (undergrowth 1, rocks 0.6, trees 0)
static void drawPart(PartSlot& p, InstBatch& b, int extra, float f0, float f1, float i0, float i1, bool packed) {
  if (b.count <= 0) return;
  Shader* s;
  if (p.proc) s = &render::object(VFmt::P3C4N4, IM_LITE, SeasonKind::Grass, OF_WIND | OF_DOUBLE | extra);
  else s = &render::objectFor(p.mat, IM_LITE, extra);
  s->set1f("u_packed", packed ? 1.0f : 0.0f);
  s->set1f("u_instVar", g_instVar);
  if (g_instVar > 0.9f) glUniform4fv(s->loc("u_push"), 4, g_push);   // v1.3.22: undergrowth bends around the player
  if (render::dbgMode == 2) { if (f1 > 0) f0 = f1 = (f0 + f1) * 0.5f, f1 += 0.01f; if (i1 > 0) i0 = i1 = (i0 + i1) * 0.5f, i1 += 0.01f; }
  s->set1i("u_tier", &b == &p.lodBatch ? 1 : 0);
  float bk = g_bandK * (1.0f - 0.4f * g_denseMove);   // dense and moving: shorter overlap where both versions draw
  s->set2f("u_fade", f0, f0 + (f1 - f0) * bk);
  s->set2f("u_fadeIn", i0, i0 + (i1 - i0) * bk);
  s->set1f("u_cardBias", 0.35f * g_denseMove + g_budgetLeafThin);   // v1.3.18: + the GPU budget's leaf thinning
  drawBatch(b);
  s->set2f("u_fade", 0, 0);
  s->set2f("u_fadeIn", 0, 0);
  s->set1f("u_packed", 0);
}

std::map<std::string, long long> g_fprof;
struct FProfPrint { ~FProfPrint() { for (auto& kv : g_fprof) std::printf("fprof %12lld %s\n", kv.second, kv.first.c_str()); } } g_fprofPrint;
float detailLevel() { return effScale(); }
int (*profOpen)(const char*) = nullptr;
void (*profClose)(int) = nullptr;
static const char* LAYER_PROF[2][4] = {{"forest.grass", "forest.under", "forest.rock", "forest.tree"}, {"forest.grassLod", "forest.underLod", "forest.rockLod", "forest.treeLod"}};
// Picks the fastest way to draw the forest on this GPU by timing them: leaves forward / forward with a depth
// pre-pass / shade-once (deferred), each with CPU or GPU-side culling. What is fastest depends on the card
// (a bandwidth-starved laptop GPU can lose with the G-buffer or the compute pass), so it is measured, not assumed.
struct ForestTuner {
  static const int NM = 6;  // mode = shade (0 forward, 1 forward + pre-pass, 2 shade-once) + 3 * gpu culling
  GLuint q[4][2] = {};
  int qmode[4] = {};
  bool valid[4] = {};
  int idx = 0, frames = 0, cur = 0, testIdx = 0;
  double avg[NM] = {-1, -1, -1, -1, -1, -1};
  int shade() const { return cur % 3; }
  bool gpu() const { return cur >= 3; }
  bool allowed(int m) const {
    int sh = m % 3;
    if (m >= 3 && !gpuCullAvailable()) return false;
    if (g_settings.leafPrepass == 0) return sh == 0;
    if (g_settings.leafPrepass == 1) return sh == 1;
    return !(sh == 2 && std::getenv("HW_NODEFER"));
  }
  void begin() {
    if (!q[0][0]) for (auto& a : q) glGenQueries(2, a);
    int r = (idx + 1) % 4;
    if (valid[r]) {
      GLint ok = 0;
      glGetQueryObjectiv(q[r][1], GL_QUERY_RESULT_AVAILABLE, &ok);
      if (ok) {
        GLuint64 a = 0, b = 0;
        glGetQueryObjectui64v(q[r][0], GL_QUERY_RESULT, &a);
        glGetQueryObjectui64v(q[r][1], GL_QUERY_RESULT, &b);
        double ms = (b - a) / 1e6;
        double& v = avg[qmode[r]];
        v = v < 0 ? ms : v * 0.85 + ms * 0.15;
      }
      valid[r] = false;
    }
    frames++;
    const int warm = 60, slot = 40, period = 600;
    int best = -1;
    for (int m = 0; m < NM; m++) if (allowed(m) && avg[m] >= 0 && (best < 0 || avg[m] < avg[best])) best = m;
    int untested = -1;
    for (int m = 0; m < NM && untested < 0; m++) if (allowed(m) && avg[m] < 0) untested = m;
    if (frames < warm) cur = allowed(0) ? 0 : (allowed(1) ? 1 : 3);
    else if (untested >= 0) cur = untested;  // first pass: try every allowed way once (~40 frames each)
    else {
      int ph = frames % period;
      if (ph == period - slot) {  // now and then re-time one of the others: the scene and load change
        for (int k = 1; k <= NM; k++) { int m = (testIdx + k) % NM; if (allowed(m) && m != best) { testIdx = m; break; } }
      }
      cur = ph >= period - slot && allowed(testIdx) && testIdx != best ? testIdx : best;
    }
    if (const char* f = std::getenv("HW_FMODE")) cur = std::atoi(f) % NM;
    if (!allowed(cur)) cur = allowed(0) ? 0 : 1;
    if (std::getenv("HW_FTUNE") && frames % 120 == 0)
      std::printf("forest modes ms: %.2f %.2f %.2f | gpu %.2f %.2f %.2f -> %d\n", avg[0], avg[1], avg[2], avg[3], avg[4], avg[5], cur);
    qmode[idx] = cur;
    glQueryCounter(q[idx][0], GL_TIMESTAMP);
  }
  void end() {
    glQueryCounter(q[idx][1], GL_TIMESTAMP);
    valid[idx] = true;
    idx = (idx + 1) % 4;
  }
} g_tuner;

// ---- shade-once foliage (deferred leaves): leaf cards write only their albedo, normal and AO into a small
// G-buffer (cheap per layer of overdraw), then one full-screen pass lights each visible leaf pixel exactly once.
// Replaces the leaf depth pre-pass, which drew every leaf twice to get the same effect.
const char* LEAFLIGHT_FS = R"(
in vec2 v_uv;
uniform sampler2D u_gA, u_gB, u_gD;
uniform mat4 u_invVP;
out vec4 fragColor;
vec3 octDec(vec2 e){ e = e * 2.0 - 1.0; vec3 n = vec3(e.x, 1.0 - abs(e.x) - abs(e.y), e.y); if (n.y < 0.0) n.xz = (1.0 - abs(n.zx)) * vec2(n.x >= 0.0 ? 1.0 : -1.0, n.z >= 0.0 ? 1.0 : -1.0); return normalize(n); }
void main(){
  ivec2 px = ivec2(gl_FragCoord.xy);
  vec4 a = texelFetch(u_gA, px, 0);
  if (a.a < 0.25) discard;
  vec4 b = texelFetch(u_gB, px, 0);
  float z = texelFetch(u_gD, px, 0).r;
  vec4 w = u_invVP * vec4(v_uv * 2.0 - 1.0, z * 2.0 - 1.0, 1.0);
  vec3 wp = w.xyz / w.w;
  float depth = -(u_view * vec4(wp, 1.0)).z;
  vec3 sc = a.rgb * a.rgb;
  float recv = clamp(a.a * 2.0 - 1.0, 0.0, 1.0);
  vec3 n = octDec(b.rg);
  float ao = b.b, edgeOn = b.a;
  float leafFar = smoothstep(8.0, 28.0, depth);
  float sh = leafFar > 0.99 ? mix(1.0, envLight(wp), recv) : mix(1.0, shadowAtK(wp, n, true), recv);
  g_envVis *= ao;
  sh *= mix(1.0, ao, 0.55);
  sh = mix(0.26, 0.95, sh) * mix(0.75, 1.0, smoothstep(0.08, 0.45, u_sunDir.y));
  sh = mix(sh, 0.62, max(0.52 * leafFar, 0.85 * edgeOn));   // far crowns keep light and shade (matches the pictures beyond)
  vec3 lit = lambert(sc, n, sh);
  float thru = pow(max(dot(-normalize(u_camPos - wp), u_sunDir.xyz), 0.0), 4.0) * smoothstep(-0.02, 0.15, u_sunDir.y);
  lit += sc * vec3(1.05, 1.15, 0.6) * u_sunCol.rgb * thru * mix(0.25, 0.85, sh) * 0.75;
  vec3 c = outColor(lit);
  c = mix(c, fogTint(wp), fogObject(wp, depth));
  c += lampHaze(wp);   // v1.3.27
  fragColor = vec4(c, 1.0);
}
)";
struct LeafGBuf { GLuint fbo = 0, lfbo = 0, gA = 0, gB = 0; int w = 0, h = 0; GLint sceneFbo = 0; GLuint color = 0, depth = 0, vel = 0; } g_lg;
// switches drawing to the leaf G-buffer; false when the current target cannot take it (MSAA, screen)
bool leafDeferBegin() {
  if (std::getenv("HW_NODEFER") || render::dbgMode) return false;
  GLint fb = 0;
  glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &fb);
  if (!fb) return false;
  GLint tc = 0, td = 0, nc = 0, nd = 0, tv = 0, nv = 0;
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &tc);
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &td);
  if (tc != GL_TEXTURE || td != GL_TEXTURE) return false;
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &nc);
  glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &nd);
  if (render::velocityPass) {
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE, &tv);
    if (tv == GL_TEXTURE) glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &nv);
  }
  GLint w = 0, h = 0;
  glBindTexture(GL_TEXTURE_2D, (GLuint)nd);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &w);
  glGetTexLevelParameteriv(GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &h);
  glBindTexture(GL_TEXTURE_2D, 0);
  if (w <= 0 || h <= 0) return false;
  if (w != g_lg.w || h != g_lg.h || !g_lg.fbo) {
    auto mk = [&](GLuint& t) {
      if (t) glDeleteTextures(1, &t);
      glGenTextures(1, &t);
      glBindTexture(GL_TEXTURE_2D, t);
      glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    };
    mk(g_lg.gA); mk(g_lg.gB);
    if (!g_lg.fbo) { glGenFramebuffers(1, &g_lg.fbo); glGenFramebuffers(1, &g_lg.lfbo); }
    g_lg.w = w; g_lg.h = h;
  }
  g_lg.sceneFbo = fb; g_lg.color = (GLuint)nc; g_lg.depth = (GLuint)nd; g_lg.vel = (GLuint)nv;
  glBindFramebuffer(GL_FRAMEBUFFER, g_lg.fbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_lg.gA, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT1, GL_TEXTURE_2D, g_lg.gB, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT2, GL_TEXTURE_2D, g_lg.vel, 0);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, g_lg.depth, 0);
  const GLenum bufs[4] = {GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_NONE, GL_COLOR_ATTACHMENT2};
  glDrawBuffers(g_lg.vel ? 4 : 2, bufs);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) { glBindFramebuffer(GL_FRAMEBUFFER, fb); return false; }
  const float z[4] = {0, 0, 0, 0};
  glClearBufferfv(GL_COLOR, 0, z);
  return true;
}
void leafDeferEnd() {
  // light the leaf pixels into the scene colour (a target without depth: the depth texture is read here)
  glBindFramebuffer(GL_FRAMEBUFFER, g_lg.lfbo);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_lg.color, 0);
  { const GLenum b0 = GL_COLOR_ATTACHMENT0; glDrawBuffers(1, &b0); }
  GLboolean dt = glIsEnabled(GL_DEPTH_TEST);
  glDisable(GL_DEPTH_TEST);
  glDepthMask(GL_FALSE);
  glDisable(GL_BLEND);
  static const char* VS = "out vec2 v_uv;\nvoid main(){ vec2 p = vec2((gl_VertexID << 1) & 2, gl_VertexID & 2); v_uv = p; gl_Position = vec4(p * 2.0 - 1.0, 0.0, 1.0); }\n";
  Shader& sh = render::program("leaflight", VS, LEAFLIGHT_FS);
  glActiveTexture(GL_TEXTURE27); glBindTexture(GL_TEXTURE_2D, g_lg.gA);
  glActiveTexture(GL_TEXTURE28); glBindTexture(GL_TEXTURE_2D, g_lg.gB);
  glActiveTexture(GL_TEXTURE29); glBindTexture(GL_TEXTURE_2D, g_lg.depth);
  glActiveTexture(GL_TEXTURE0);
  sh.set1i("u_gA", 27); sh.set1i("u_gB", 28); sh.set1i("u_gD", 29);
  Mat4 inv = render::cam.viewProj.inverse();
  sh.setMat4("u_invVP", inv);
  render::drawFullscreen();
  glActiveTexture(GL_TEXTURE29); glBindTexture(GL_TEXTURE_2D, 0);
  glActiveTexture(GL_TEXTURE0);
  glDepthMask(GL_TRUE);
  if (dt) glEnable(GL_DEPTH_TEST);
  glBindFramebuffer(GL_FRAMEBUFFER, g_lg.sceneFbo);
}

void dbgSlot(const char* file, float x, float z);
void drawOpaque() {
  glDisable(GL_CULL_FACE);
  { static const bool dj = std::getenv("HW_DBGJAL") != nullptr; if (dj && render::frameNo % 10 == 0) dbgSlot("Jalapeno.glb", 98.5f, 33.9f); }
  bool imp = g_impReady;
  g_tuner.begin();
  if (g_tuner.gpu()) gpuCullForest();
  else g_gpuOn = false;
  // leaf depth prepass: kills overdraw of stacked cards. The prepass depth is pushed back a hair (polygon offset)
  // so the colour pass always passes LEQUAL on the same surface: that mismatch was the old speckle source.
  // The tuner times frames with and without it and keeps whichever is faster on this GPU.
  // pre-pass mode from the options (auto: the tuner times both ways on this GPU and keeps the faster one)
  bool pre = g_tuner.shade() == 1;
  if (const char* e = std::getenv("HW_PRE")) pre = e[0] == '1';
  // shade-once leaves: the G-buffer pass does what the pre-pass did (each leaf pixel lit once), in one geometry pass
  // solid parts first (trunks, branches, rocks, logs): they fill depth, so leaf pixels behind them are rejected before
  // they are shaded or written to the leaf buffer. Same pixels end up on screen, fewer of them are paid for.
  static bool noUnder0 = std::getenv("HW_NOUNDER") != nullptr;
  static bool solidFirst = std::getenv("HW_NOSOLIDFIRST") == nullptr;
  for (auto& s : g_slots) {
    if (!solidFirst) break;
    if (noUnder0 && s->layer == L_UNDER) continue;
    LodCfg lc = lodFor(s->layer); g_instVar = s->layer == L_UNDER ? 1.0f : s->layer == L_ROCK ? 0.6f : 0.0f;
    bool packed = s->layer == L_UNDER;
    bool useImp = imp && s->imp >= 0;
    for (auto& p : s->parts) {
      if (p.mat.cutout) continue;
      float R = noImpRadius(s->layer, lc);
      int li = s->layer < 4 ? s->layer : 3;
      int pi = profOpen ? profOpen(LAYER_PROF[0][li]) : -1;
      if (!useImp && midTier(s->layer, s->hasLod, s->imp)) { drawPart(p, p.batch, 0, lc.mid, lc.mid + MID_BAND, 0, 0, packed); drawPart(p, p.lodBatch, 0, R * 0.84f, R, lc.mid, lc.mid + MID_BAND, packed); }
      else if (!useImp) drawPart(p, p.batch, 0, R * 0.84f, R, 0, 0, packed);
      else if (s->hasLod) drawPart(p, p.batch, 0, lc.mid, lc.mid + MID_BAND, 0, 0, packed);
      else drawPart(p, p.batch, 0, lc.imp, lc.imp + impBand(s->layer), 0, 0, packed);
      if (profClose) profClose(pi);
      if (useImp && s->hasLod) {
        pi = profOpen ? profOpen(LAYER_PROF[1][li]) : -1;
        drawPart(p, p.lodBatch, 0, lc.imp, lc.imp + impBand(s->layer), lc.mid, lc.mid + MID_BAND, packed);
        if (profClose) profClose(pi);
      }
    }
  }
  bool defer = g_tuner.shade() == 2 && leafDeferBegin();
  if (defer) {
    pre = false;
    glDepthFunc(GL_LEQUAL);
    for (auto& s : g_slots) {
      if (s->layer == L_UNDER && std::getenv("HW_NOUNDER")) continue;
      LodCfg lc = lodFor(s->layer); g_instVar = s->layer == L_UNDER ? 1.0f : s->layer == L_ROCK ? 0.6f : 0.0f;
      bool packed = s->layer == L_UNDER;
      bool useImp = imp && s->imp >= 0;
      for (auto& p : s->parts) {
        if (!p.mat.cutout || p.proc) continue;
        float R = noImpRadius(s->layer, lc);
        int li = s->layer < 4 ? s->layer : 3;
        int pi = profOpen ? profOpen(LAYER_PROF[0][li]) : -1;
        if (!useImp && midTier(s->layer, s->hasLod, s->imp)) { drawPart(p, p.batch, OF_DEFERRED, lc.mid, lc.mid + MID_BAND, 0, 0, packed); drawPart(p, p.lodBatch, OF_DEFERRED, R * 0.84f, R, lc.mid, lc.mid + MID_BAND, packed); }
      else if (!useImp) drawPart(p, p.batch, OF_DEFERRED, R * 0.84f, R, 0, 0, packed);
        else if (s->hasLod) drawPart(p, p.batch, OF_DEFERRED, lc.mid, lc.mid + MID_BAND, 0, 0, packed);
        else drawPart(p, p.batch, OF_DEFERRED, lc.imp, lc.imp + impBand(s->layer), 0, 0, packed);
        if (profClose) profClose(pi);
        if (useImp && s->hasLod) {
          pi = profOpen ? profOpen(LAYER_PROF[1][li]) : -1;
          drawPart(p, p.lodBatch, OF_DEFERRED, lc.imp, lc.imp + impBand(s->layer), lc.mid, lc.mid + MID_BAND, packed);
          if (profClose) profClose(pi);
        }
      }
    }
    int pl = profOpen ? profOpen("forest.leafLight") : -1;
    leafDeferEnd();
    if (profClose) profClose(pl);
    glDepthFunc(GL_LESS);
  }
  int pD = profOpen ? profOpen("forest.depthPre") : -1;
  glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
  if (pre) { glEnable(GL_POLYGON_OFFSET_FILL); glPolygonOffset(1.5f, 12.0f); }
  for (auto& s : g_slots) {
    if (!pre) break;
    if (s->layer == L_GRASS) continue;
    LodCfg lc = lodFor(s->layer); g_instVar = s->layer == L_UNDER ? 1.0f : s->layer == L_ROCK ? 0.6f : 0.0f;
    bool packed = s->layer == L_UNDER;
    bool useImp = imp && s->imp >= 0;
    for (auto& p : s->parts) {
      if (!p.mat.cutout || p.proc) continue;
      float R = noImpRadius(s->layer, lc);
      if (!useImp && midTier(s->layer, s->hasLod, s->imp)) { drawPart(p, p.batch, OF_DEPTH, lc.mid, lc.mid + MID_BAND, 0, 0, packed); drawPart(p, p.lodBatch, OF_DEPTH, R * 0.84f, R, lc.mid, lc.mid + MID_BAND, packed); }
      else if (!useImp) drawPart(p, p.batch, OF_DEPTH, R * 0.84f, R, 0, 0, packed);
      else if (s->hasLod) drawPart(p, p.batch, OF_DEPTH, lc.mid, lc.mid + MID_BAND, 0, 0, packed);
      else drawPart(p, p.batch, OF_DEPTH, lc.imp, lc.imp + impBand(s->layer), 0, 0, packed);
    }
  }
  glDisable(GL_POLYGON_OFFSET_FILL);
  glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
  glDepthFunc(GL_LEQUAL);
  if (profClose) profClose(pD);
  static bool noUnder = std::getenv("HW_NOUNDER") != nullptr;
  for (auto& s : g_slots) {
    if (noUnder && s->layer == L_UNDER) continue;
    LodCfg lc = lodFor(s->layer); g_instVar = s->layer == L_UNDER ? 1.0f : s->layer == L_ROCK ? 0.6f : 0.0f;
    bool packed = s->layer == L_UNDER;
    bool useImp = imp && s->imp >= 0;
    long long t0_ = gfx::triangles;
    for (auto& p : s->parts) {
      if (defer && p.mat.cutout && !p.proc) continue;  // already drawn and lit by the shade-once pass
      if (!p.mat.cutout && solidFirst) continue;        // solid parts went first, above
      float R = noImpRadius(s->layer, lc);
      int li = s->layer < 4 ? s->layer : 3;
      int pi = profOpen ? profOpen(LAYER_PROF[0][li]) : -1;
      if (!useImp && midTier(s->layer, s->hasLod, s->imp)) { drawPart(p, p.batch, 0, lc.mid, lc.mid + MID_BAND, 0, 0, packed); drawPart(p, p.lodBatch, 0, R * 0.84f, R, lc.mid, lc.mid + MID_BAND, packed); }
      else if (!useImp) drawPart(p, p.batch, 0, R * 0.84f, R, 0, 0, packed);
      else if (s->hasLod) drawPart(p, p.batch, 0, lc.mid, lc.mid + MID_BAND, 0, 0, packed);
      else drawPart(p, p.batch, 0, lc.imp, lc.imp + impBand(s->layer), 0, 0, packed);
      if (profClose) profClose(pi);
      if (useImp && s->hasLod) {
        pi = profOpen ? profOpen(LAYER_PROF[1][li]) : -1;
        drawPart(p, p.lodBatch, 0, lc.imp, lc.imp + impBand(s->layer), lc.mid, lc.mid + MID_BAND, packed);
        if (profClose) profClose(pi);
      }
    }
    if (std::getenv("HW_FPROF")) g_fprof[s->file] += gfx::triangles - t0_;
  }
  glDepthFunc(GL_LESS);
  g_tuner.end();
  int pImp = profOpen ? profOpen("forest.impostor") : -1;
  if (imp) {
    bool oct = g_octReady && g_octTexC && !std::getenv("HW_NOOCT");
    Shader& sh = oct ? render::program("impostorOct", OCT_VS, OCT_FS) : render::program("impostor", IMP_VS, IMP_FS);
    if (oct) {
      sh.set1i("u_octA", 0);
      sh.set1i("u_octN", 5);
      glActiveTexture(GL_TEXTURE5);
      glBindTexture(GL_TEXTURE_2D_ARRAY, g_octNrmC);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D_ARRAY, g_octTexC);
      float o[40 * 4] = {};
      for (auto& sp : g_slots)
        if (sp->imp >= 0 && sp->imp < 40) { float* q = o + sp->imp * 4; q[0] = sp->octCy; q[1] = sp->octR; q[2] = 1.0f / std::max(1e-3f, sp->impW); }
      glUniform4fv(sh.loc("u_oct"), 40, o);
    } else {
      sh.set1i("u_atlas", 0);
      sh.set1i("u_nrm", 5);
      {
        float cr[80];
        for (int i = 0; i < 40; i++) { cr[i * 2] = 1; cr[i * 2 + 1] = 1; }
        for (auto& sp : g_slots) if (sp->imp >= 0 && sp->imp < 40) { cr[sp->imp * 2] = sp->cropX; cr[sp->imp * 2 + 1] = sp->cropY; }
        glUniform2fv(sh.loc("u_crop"), 40, cr);
      }
      glActiveTexture(GL_TEXTURE5);
      glBindTexture(GL_TEXTURE_2D, g_impNrmC ? g_impNrmC : g_impNrm);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, g_impTexC ? g_impTexC : g_impTex);
    }
    for (int L = 0; L < 4; L++) {
      if (g_impAll[L].count <= 0) continue;
      LodCfg lc = lodFor(L);
      float cn = canopyNear();
      float ib = render::dbgMode == 2 ? 0.01f : impBand(L) * g_bandK * (1.0f - 0.4f * g_denseMove), i0 = render::dbgMode == 2 ? lc.imp + impBand(L) * 0.5f : lc.imp;
      sh.set1i("u_dbg", render::dbgMode);
      {
        float bloom[40] = {};
        for (auto& sp : g_slots)
          if (sp && sp->layer == L_TREE && sp->imp >= 0 && sp->imp < 40 && sp->file.find("Pine") == std::string::npos && sp->file.find("Dead") == std::string::npos) bloom[sp->imp] = 1;
        glUniform1fv(sh.loc("u_rowBloom"), 40, bloom);
      }
      {
        static float g[3] = {1.75f, 1.9f, 1.15f};
        static bool rd = false;
        if (!rd) { rd = true; if (const char* e = std::getenv("HW_IMPGAIN")) std::sscanf(e, "%f,%f,%f", &g[0], &g[1], &g[2]); }
        if (!oct) { if (L == L_TREE) sh.set3f("u_impGain", g[0], g[1], g[2]); else sh.set3f("u_impGain", 1.05f, 1.05f, 1.05f); }
      }
      if (lc.canopy) sh.set4f("u_range", i0, i0 + ib, cn, cn + CANOPY_BAND);
      else sh.set4f("u_range", i0, i0 + ib, lc.outer * 0.85f, lc.outer);
      sh.set4f("u_cell", 0, 0, 0, (float)g_impRows);
      g_impAll[L].draw();
    }
    if (profClose) profClose(pImp);
    pImp = profOpen ? profOpen("forest.canopy") : -1;
    if (g_canopy.vao) {
      Shader& cs = render::program("canopy", CANOPY_VS, CANOPY_FS);
      glActiveTexture(GL_TEXTURE0);
      glBindTexture(GL_TEXTURE_2D, g_impTexC ? g_impTexC : g_impTex);   // its colour comes from the (current season) tree pictures: bind them even when no picture was drawn this frame
      cs.set2f("u_in", canopyNear(), canopyNear() + CANOPY_BAND);
      cs.set1i("u_atlas", 0);
      cs.set1f("u_rows", (float)g_impRows);
      {
        float rows[16];
        for (int i = 0; i < 16; i++) rows[i] = -1;
        const auto& ts = g_layerSlots[L_TREE];
        for (size_t i = 0; i < ts.size() && i < 16; i++) if (ts[i] && ts[i]->imp >= 0) rows[i] = (float)ts[i]->imp;
        glUniform1fv(cs.loc("u_row"), 16, rows);
      }
      glBindVertexArray(g_canopy.vao);
      const size_t isz = g_canopy.indexType == GL_UNSIGNED_INT ? 4 : 2;
      const Vec3 cp = render::cam.pos;
      const float cn0 = canopyNear();
      // v1.3.31: tiles wholly past farD use the far version; high above the ground (a summit, a cliff top) it starts sooner
      const float above = cp.y - world::getTerrainHeight(cp.x, cp.z);
      const float farD = std::max(cn0 + 60.0f, 330.0f - 1.6f * clampf(above - 8.0f, 0.0f, 80.0f));
      for (const CanopyTile& t : g_canopyTiles) {
        float dx = std::max(0.0f, std::max(t.mn.x - cp.x, cp.x - t.mx.x)), dz = std::max(0.0f, std::max(t.mn.z - cp.z, cp.z - t.mx.z));
        float fx = std::max(std::fabs(t.mn.x - cp.x), std::fabs(t.mx.x - cp.x)), fz = std::max(std::fabs(t.mn.z - cp.z), std::fabs(t.mx.z - cp.z));
        if (fx * fx + fz * fz < cn0 * cn0) continue;   // whole tile still inside the impostor range
        if (dx * dx + dz * dz > (HAZE_CULL + 40) * (HAZE_CULL + 40) || !render::cam.box(t.mn, t.mx)) continue;
        bool far = dx * dx + dz * dz > farD * farD && t.countF > 0;
        GLsizei cnt = far ? t.countF : t.count;
        glDrawElements(GL_TRIANGLES, cnt, g_canopy.indexType, (const void*)((far ? t.firstF : t.first) * isz));
        gfx::drawCalls++;
        gfx::triangles += cnt / 3;
      }
    }
  }
  if (profClose) profClose(pImp);
  int pG = profOpen ? profOpen("forest.garden") : -1;
  long long tg_ = gfx::triangles;
  const Camera& cam = render::cam;
  for (auto& g : g_garden) {
    uint64_t h = 1469598103934665603ull;
    g.nearV.clear(); g.farV.clear();
    for (size_t i = 0; i < g.items.size(); i++) {
      const InstLite& it = g.items[i];
      float d = hypot2(it.x - cam.pos.x, it.z - cam.pos.z);
      if (d > G_OUT) continue;
      if (d > 5 && !cam.box({it.x - 1.5f, it.y - 0.5f, it.z - 1.5f}, {it.x + 1.5f, it.y + 2.5f, it.z + 1.5f})) continue;
      bool nr = d < G_MID + G_BAND + 2, fr = d > G_MID - 2;
      if (nr) g.nearV.push_back(it);
      if (fr) g.farV.push_back(it);
      h = (h ^ (i * 4 + nr * 2 + fr + 1)) * 1099511628211ull;
    }
    if (h != g.sig) {
      g.sig = h;
      for (size_t i = 0; i < g.batches.size(); i++) {
        g.batches[i].upload(g.nearV.data(), g.nearV.size());
        g.farBatches[i].upload(g.farV.data(), g.farV.size());
      }
    }
    for (size_t i = 0; i < g.batches.size(); i++) {
      AssetMaterial m = g.asset->parts[i].mat;
      m.kind = assets::kindFor(m.name, "under");
      Shader& sh = render::objectFor(m, IM_LITE);
      sh.set2f("u_fade", G_MID, G_MID + G_BAND);
      g.batches[i].draw();
      sh.set2f("u_fade", G_OUT * 0.85f, G_OUT);
      sh.set2f("u_fadeIn", G_MID, G_MID + G_BAND);
      g.farBatches[i].draw();
      sh.set2f("u_fade", 0, 0);
      sh.set2f("u_fadeIn", 0, 0);
    }
  }
  if (std::getenv("HW_FPROF")) g_fprof["garden"] += gfx::triangles - tg_;
  if (profClose) profClose(pG);
}

void drawShadow() {
  glDisable(GL_CULL_FACE);
  for (auto& s : g_slots) {
    if (s->layer != L_TREE && s->layer != L_ROCK) continue;
    for (auto& p : s->parts) drawPart(p, p.shadowBatch, 0, 0, 0, 0, 0, false);
  }
}

void drawBlobs() { drawCasts(g_casts); }

int instanceCount() { return g_instances; }

// stony ground around the rocks: a 0.5 m mask over the whole map, painted from every rock's footprint
// (built once on the precompute thread, uploaded on first use; the terrain grades into scree around each boulder)
void buildRockMask() {
  std::vector<uint8_t> m((size_t)RM_N * RM_N, 0);
  const float lo = -852.5f, ts = 1705.0f / RM_N;
  for (auto& cell : g_pre[L_ROCK])
    for (const Item& it : cell) {
      const std::string& f = LAYERS[L_ROCK].files[it.file].first;
      if (f.rfind("Rock", 0) != 0) continue;
      float R = it.scale * (f.find("Boulder") != std::string::npos ? 2.0f : 1.5f) + 0.6f;
      static const bool dbg = std::getenv("HW_ROCKLIST") != nullptr;
      if (dbg && it.scale > 1.4f && std::fabs(it.x) < 300 && std::fabs(it.z) < 300) std::printf("BIGROCK %.1f %.1f s %.2f %s\n", it.x, it.z, it.scale, f.c_str());
      int x0 = (int)((it.x - R - lo) / ts), x1 = (int)((it.x + R - lo) / ts) + 1;
      int z0 = (int)((it.z - R - lo) / ts), z1 = (int)((it.z + R - lo) / ts) + 1;
      for (int z = std::max(0, z0); z <= std::min(RM_N - 1, z1); z++)
        for (int x = std::max(0, x0); x <= std::min(RM_N - 1, x1); x++) {
          float wx = lo + (x + 0.5f) * ts, wz = lo + (z + 0.5f) * ts;
          float d = hypot2(wx - it.x, wz - it.z);
          float v = 1 - sstep(d, R * 0.45f, R);
          uint8_t b = (uint8_t)(clampf(v, 0, 1) * 255);
          uint8_t& o = m[(size_t)z * RM_N + x];
          if (b > o) o = b;
        }
    }
  if (std::getenv("HW_ROCKLIST")) {
    size_t nz = 0; for (uint8_t v : m) nz += v > 50;
    int px = (int)((-204.1f - lo) / ts), pz = (int)((-290.0f - lo) / ts);
    std::printf("ROCKMASK nonzero %zu centre %d\n", nz, m[(size_t)pz * RM_N + px]);
  }
  g_rockMask.swap(m);
  g_rockMaskReady.store(true, std::memory_order_release);
}

void precomputeItems() {
  if (LAYERS.empty()) defineLayers();
  auto t0 = std::chrono::steady_clock::now();
  const int W = 2 * PRE_N;
  for (int L = L_UNDER; L <= L_TREE; L++) g_pre[L].assign((size_t)W * W, {});
  unsigned nt = std::max(1u, std::min(8u, std::thread::hardware_concurrency()));
  std::vector<std::thread> th;
  std::atomic<int> next{0};
  for (unsigned t = 0; t < nt; t++)
    th.emplace_back([&] {
      CellCache C;
      C.limit = 1;
      for (int row; (row = next.fetch_add(1)) < W;)
        for (int L = L_UNDER; L <= L_TREE; L++)
          for (int i = 0; i < W; i++) g_pre[L][(size_t)row * W + i] = getCell(C, L, i - PRE_N, row - PRE_N);
    });
  for (auto& t : th) t.join();
  size_t n = 0;
  for (int L = L_UNDER; L <= L_TREE; L++) for (auto& c : g_pre[L]) { c.shrink_to_fit(); n += c.size(); }
  g_preReady.store(true, std::memory_order_release);
  buildRockMask();
  if (const char* lu = std::getenv("HW_LINEUP")) {   // v1.3.6 test hook: "layer:x:z:spacing:fileA,fileB,..." plants a row, clears around it
    int L = 3; float lx = 0, lz = 0, spc = 10; char files[2048] = {};
    if (std::sscanf(lu, "%d:%f:%f:%f:%2047[^\n]", &L, &lx, &lz, &spc, files) == 5) {
      std::vector<std::string> fl; std::string cur;
      for (const char* c = files; ; c++) { if (*c == ',' || !*c) { if (!cur.empty()) fl.push_back(cur); cur.clear(); if (!*c) break; } else cur += *c; }
      float x1 = lx + spc * (fl.size() - 1);
      for (int LL = L_UNDER; LL <= L_TREE; LL++)
        for (auto& c : g_pre[LL]) c.erase(std::remove_if(c.begin(), c.end(), [&](const Item& it) { return it.x > lx - spc && it.x < x1 + spc && std::fabs(it.z - lz) < 14 + (LL == L_TREE ? 6 : 0); }), c.end());
      for (size_t i = 0; i < fl.size(); i++) {
        const LayerDef& LD = LAYERS[L];
        int fi = -1;
        for (size_t k = 0; k < LD.files.size(); k++) if (LD.files[k].first == fl[i]) fi = (int)k;
        if (fi < 0) { std::printf("lineup: %s not in layer %d\n", fl[i].c_str(), L); continue; }
        Item it{lx + spc * i, world::getTerrainHeight(lx + spc * i, lz), lz, 0.5f, 1.0f, 0.0f, (uint16_t)fi};
        int cx = (int)std::floor(it.x / CELL) + PRE_N, cz = (int)std::floor(it.z / CELL) + PRE_N;
        g_pre[L][(size_t)cz * W + cx].push_back(it);
      }
      std::printf("lineup: %zu items\n", fl.size());
    }
  }
  std::printf("forest items precomputed: %zu in %.0f ms (%.1f MB)\n", n, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), n * sizeof(Item) / 1048576.0);
}

void forEachItem(int layer, const std::function<void(float, float, float, float, const std::string&)>& f) {
  if (LAYERS.empty()) defineLayers();
  CellCache C;
  C.limit = 1;
  int n = (int)std::ceil(MAP_HALF / CELL);
  for (int cz = -n; cz < n; cz++)
    for (int cx = -n; cx < n; cx++) {
      const std::vector<Item> items = getCell(C, layer, cx, cz);
      for (const Item& it : items)
        if (!blocked(it.x, it.z)) f(it.x, it.y, it.z, it.scale, LAYERS[layer].files[it.file].first);
    }
}

void resolveTreeCollision(float& x, float& z, float radius, float feetY) {
  static unsigned s_frame = ~0u;
  static int s_new = 0;
  if (s_frame != (unsigned)render::frameNo) { s_frame = (unsigned)render::frameNo; s_new = 0; }
  const Vec3& pp = E.player.pos;
  bool nearPlayer = std::fabs(x - pp.x) + std::fabs(z - pp.z) < 60;
  int ccx = (int)std::floor(x / CELL), ccz = (int)std::floor(z / CELL);
  for (int cx = ccx - 1; cx <= ccx + 1; cx++)
    for (int cz = ccz - 1; cz <= ccz + 1; cz++) {
      if (!nearPlayer && !preCell(L_TREE, cx, cz) && !g_mainCache.cells.count(CellKey{L_TREE, cx, cz})) {
        if (s_new >= 3) continue;
        s_new++;
      }
      const auto& c = getCell(g_mainCache, L_TREE, cx, cz);
      for (const Item& it : c) {
        float r = it.scale * 0.7f + radius;
        float dx = x - it.x, dz = z - it.z;
        float d2 = dx * dx + dz * dz;
        if (d2 < r * r && d2 > 1e-6f && !blocked(it.x, it.z)) {
          float d = std::sqrt(d2);
          x = it.x + (dx / d) * r;
          z = it.z + (dz / d) * r;
        }
      }
    }
  // rocks, stumps and fallen logs: each file gets its own footprint (logs are capsules along their length)
  static std::vector<float> fileR, fileH;
  static std::vector<char> isLog;
  if (fileR.empty()) {
    const LayerDef& L = LAYERS[L_ROCK];
    fileR.assign(L.files.size(), 0);
    fileH.assign(L.files.size(), 0);
    isLog.assign(L.files.size(), 0);
    for (auto& sp : g_slots)
      if (sp->layer == L_ROCK)
        for (size_t fi = 0; fi < L.files.size(); fi++)
          if (L.files[fi].first == sp->file)
            for (auto& p : sp->parts) {
              float r = std::max(std::max(std::fabs(p.mesh->bmin.x), std::fabs(p.mesh->bmax.x)), std::max(std::fabs(p.mesh->bmin.z), std::fabs(p.mesh->bmax.z)));
              isLog[fi] = sp->file.find("Log") != std::string::npos;
              fileR[fi] = std::max(fileR[fi], isLog[fi] ? std::min(std::fabs(p.mesh->bmax.z), std::fabs(p.mesh->bmin.z)) : r * 0.8f);
              fileH[fi] = std::max(fileH[fi], p.mesh->bmax.y);
            }
  }
  for (int cx = ccx - 1; cx <= ccx + 1; cx++)
    for (int cz = ccz - 1; cz <= ccz + 1; cz++) {
      if (!preCell(L_ROCK, cx, cz) && !g_mainCache.cells.count(CellKey{L_ROCK, cx, cz})) {
        if (!nearPlayer || s_new >= 3) continue;
        s_new++;
      }
      for (const Item& it : getCell(g_mainCache, L_ROCK, cx, cz)) {
        if (it.file >= fileR.size()) continue;
        float rr = it.scale * fileR[it.file];
        if (rr < 0.3f || blocked(it.x, it.z)) continue;
        if (feetY > it.y + it.scale * fileH[it.file] * (isLog[it.file] ? 1.0f : 0.92f) - 0.05f) continue;  // jumped over / standing on it
        float px = it.x, pz = it.z;
        if (isLog[it.file]) {
          // closest point on the log's axis (it lies along local x, length 5.5 m before scaling)
          float hl = 2.75f * it.scale, ax = std::cos(it.rot), az = -std::sin(it.rot);
          float t = clampf((x - it.x) * ax + (z - it.z) * az, -hl, hl);
          px = it.x + ax * t;
          pz = it.z + az * t;
        }
        float r = rr + radius;
        float dx = x - px, dz = z - pz;
        float d2 = dx * dx + dz * dz;
        if (d2 < r * r && d2 > 1e-6f) {
          float d = std::sqrt(d2);
          x = px + (dx / d) * r;
          z = pz + (dz / d) * r;
        }
      }
    }
}

float obstacleTop(float x, float z) {
  // top of the rock, stump or fallen log under (x, z): the player can jump onto and stand on them
  float best = -1e9f;
  const LayerDef& L = LAYERS[L_ROCK];
  static std::vector<float> fR, fH;
  static std::vector<char> lg;
  if (fR.empty()) {
    fR.assign(L.files.size(), 0); fH.assign(L.files.size(), 0); lg.assign(L.files.size(), 0);
    for (auto& sp : g_slots)
      if (sp->layer == L_ROCK)
        for (size_t fi = 0; fi < L.files.size(); fi++)
          if (L.files[fi].first == sp->file)
            for (auto& p : sp->parts) {
              float r = std::max(std::max(std::fabs(p.mesh->bmin.x), std::fabs(p.mesh->bmax.x)), std::max(std::fabs(p.mesh->bmin.z), std::fabs(p.mesh->bmax.z)));
              lg[fi] = sp->file.find("Log") != std::string::npos;
              fR[fi] = std::max(fR[fi], lg[fi] ? std::min(std::fabs(p.mesh->bmax.z), std::fabs(p.mesh->bmin.z)) : r * 0.8f);
              fH[fi] = std::max(fH[fi], p.mesh->bmax.y);
            }
  }
  int ccx = (int)std::floor(x / CELL), ccz = (int)std::floor(z / CELL);
  for (int cx = ccx - 1; cx <= ccx + 1; cx++)
    for (int cz = ccz - 1; cz <= ccz + 1; cz++) {
      if (!preCell(L_ROCK, cx, cz) && !g_mainCache.cells.count(CellKey{L_ROCK, cx, cz})) continue;
      for (const Item& it : getCell(g_mainCache, L_ROCK, cx, cz)) {
        if (it.file >= fR.size()) continue;
        float rr = it.scale * fR[it.file];
        if (rr < 0.3f || blocked(it.x, it.z)) continue;
        float px = it.x, pz = it.z;
        if (lg[it.file]) {
          float hl = 2.75f * it.scale, ax = std::cos(it.rot), az = -std::sin(it.rot);
          float t = clampf((x - it.x) * ax + (z - it.z) * az, -hl, hl);
          px = it.x + ax * t; pz = it.z + az * t;
        }
        float d = hypot2(x - px, z - pz);
        if (d >= rr) continue;
        float top = it.y + it.scale * fH[it.file] * (lg[it.file] ? 1.0f : 0.92f);
        float u = d / rr;
        top -= (lg[it.file] ? 0.6f : 0.35f) * u * u * (top - it.y);  // rounded: lower toward the edge
        best = std::max(best, top);
      }
    }
  return best;
}

bool obstacleAt(float x, float z, float r) {
  float tx = x, tz = z;
  resolveTreeCollision(tx, tz, r);  // same footprints as collision: trunks, rocks, stumps and log capsules
  return std::fabs(tx - x) + std::fabs(tz - z) > 0.01f;
}

bool horizonVisible(const Vec3& mn, const Vec3& mx) { return horizonVisibleImpl(mn, mx); }

// test helper: nearest loaded tree whose model name contains `name`
bool findTree(const char* name, float x, float z, float& ox, float& oz) {
  float best = 1e18f; bool ok = false;
  for (auto& sp : g_slots) {
    if (sp->file.find(name) == std::string::npos) continue;
    for (auto& it : sp->items) { float d = (it.x - x) * (it.x - x) + (it.z - z) * (it.z - z); if (d < best) { best = d; ox = it.x; oz = it.z; ok = true; } }
  }
  return ok;
}
const std::vector<Blocker>& blockers() { return g_blockers; }
bool isBlocked(float x, float z, float pad) {
  for (const Blocker& bk : g_blockers) { float dx = x - bk.x, dz = z - bk.z, r = bk.r + pad; if (dx * dx + dz * dz < r * r) return true; }
  return false;
}
void nearTrees(float x, float z, float r, std::vector<float>& out, int max) {
  struct N { float d; Item it; };
  std::vector<N> near;
  int c0x = (int)std::floor((x - r) / CELL), c1x = (int)std::floor((x + r) / CELL);
  int c0z = (int)std::floor((z - r) / CELL), c1z = (int)std::floor((z + r) / CELL);
  for (int cx = c0x; cx <= c1x; cx++)
    for (int cz = c0z; cz <= c1z; cz++)
      for (const Item& it : getCell(g_mainCache, L_TREE, cx, cz)) {
        if (it.file == 0) continue;
        float d = hypot2(it.x - x, it.z - z);
        if (d > r || blocked(it.x, it.z)) continue;
        near.push_back({d, it});
      }
  std::sort(near.begin(), near.end(), [](const N& a, const N& b) { return a.d < b.d; });
  out.clear();
  for (int k = 0; k < std::min(max, (int)near.size()); k++) {
    const Item& it = near[k].it;
    out.insert(out.end(), {it.x, it.y, it.z, it.scale});
  }
}

bool nearestRock(float x, float z, float& ox, float& oz, float& os) {
  float best = 1e9f;
  int cx0 = (int)std::floor((x - 60) / CELL), cx1 = (int)std::floor((x + 60) / CELL), cz0 = (int)std::floor((z - 60) / CELL), cz1 = (int)std::floor((z + 60) / CELL);
  for (int cx = cx0; cx <= cx1; cx++)
    for (int cz = cz0; cz <= cz1; cz++)
      for (const Item& it : getCell(g_mainCache, L_ROCK, cx, cz)) {
        if (it.scale < 0.7f || LAYERS[L_ROCK].files[it.file].first.rfind("Rock", 0) != 0) continue;
        float d = hypot2(it.x - x, it.z - z);
        if (d < best) { best = d; ox = it.x; oz = it.z; os = it.scale; }
      }
  return best < 1e8f;
}

void dbgSlot(const char* file, float x, float z) {   // v1.3.15 test hook: where is the plant at (x, z) in the draw lists?
  auto has = [&](const std::vector<InstLite>& v) { for (auto& q : v) if (std::fabs(q.x - x) < 0.2f && std::fabs(q.z - z) < 0.2f) return 1; return 0; };
  for (auto& sp : g_slots) if (sp->file == file) {
    LodCfg lc = lodFor(sp->layer);
    std::printf("dbg %s: d %.2f items %d visible %d mid %d midVis %d far %d hasLod %d imp %d lcmid %.1f lcimp %.1f gpu %d nearBatch %d lodBatch %d mode %d\n", file, hypot2(render::cam.pos.x - x, render::cam.pos.z - z),
                has(sp->items), has(sp->visible), has(sp->midItems), has(sp->midVisible), has(sp->farItems), (int)sp->hasLod, sp->imp, lc.mid, lc.imp, (int)g_gpuOn,
                sp->parts.empty() ? -1 : sp->parts[0].batch.count, sp->parts.empty() ? -1 : sp->parts[0].lodBatch.count, g_tuner.cur);
  }
}

bool undergrowthNear(float x, float z, float r) {
  // a bush, fern or plant within reach of your legs (cells checked around the point)
  int cx0 = (int)std::floor((x - r - 1.5f) / CELL), cx1 = (int)std::floor((x + r + 1.5f) / CELL);
  int cz0 = (int)std::floor((z - r - 1.5f) / CELL), cz1 = (int)std::floor((z + r + 1.5f) / CELL);
  for (int cz = cz0; cz <= cz1; cz++)
    for (int cx = cx0; cx <= cx1; cx++)
      for (const Item& it : getCell(g_mainCache, L_UNDER, cx, cz)) {
        float rr = r + it.scale * 0.6f, dx = x - it.x, dz = z - it.z;
        if (dx * dx + dz * dz < rr * rr && !blocked(it.x, it.z)) return true;
      }
  return false;
}

bool treeTrunkAt(float x, float y, float z) {
  const auto& c = getCell(g_mainCache, L_TREE, (int)std::floor(x / CELL), (int)std::floor(z / CELL));
  for (const Item& it : c) {
    float dx = x - it.x, dz = z - it.z;
    float r = it.scale * 0.55f;
    if (dx * dx + dz * dz < r * r && y > it.y - 0.5f && y < it.y + 14 * it.scale) return !blocked(it.x, it.z);
  }
  return false;
}

void shutdown() {
  if (g_impFbo) glDeleteFramebuffers(1, &g_impFbo);
  if (g_impTex) glDeleteTextures(1, &g_impTex);
  if (g_impNrm) glDeleteTextures(1, &g_impNrm);
  if (g_impDepth) glDeleteRenderbuffers(1, &g_impDepth);
  g_impQuad.destroy();
  g_canopy.destroy();
  for (auto& b : g_impAll) b.destroy();
  for (auto& s : g_slots) { s->impBatch.destroy(); for (auto& p : s->parts) p.lodBatch.destroy(); }
  if (g_worker.joinable()) {
    { std::lock_guard<std::mutex> lk(g_jobMtx); g_quit = true; }
    g_jobCv.notify_one();
    g_worker.join();
  }
  for (auto& s : g_slots)
    for (auto& p : s->parts) { p.batch.destroy(); p.shadowBatch.destroy(); }
  g_slots.clear();
  for (auto& g : g_garden)
    { for (auto& b : g.batches) b.destroy(); for (auto& b : g.farBatches) b.destroy(); }
  g_garden.clear();
  for (auto& m : g_procMesh) m.destroy();
  g_workCache.clear();
  g_mainCache.clear();
}

}  // namespace forest

// ---- HW_EXPORTWEB: the whole generated world for the browser build (tools: see web/src/world.ts) ----
namespace forest {
void exportWeb(const char* path) {
  using namespace world;
  std::string J = "{";
  auto num = [](float v) { char b[32]; std::snprintf(b, sizeof b, "%.4g", v); return std::string(b); };
  auto str = [](const std::string& s) { std::string o = "\""; for (char c : s) { if (c == '"' || c == '\\') o += '\\'; o += c; } return o + "\""; };
  auto farr = [&](const std::vector<float>& v) { std::string o = "["; for (size_t i = 0; i < v.size(); i++) { if (i) o += ","; o += num(v[i]); } return o + "]"; };
  auto parr = [&](const std::vector<P2>& v) { std::string o = "["; for (size_t i = 0; i < v.size(); i++) { if (i) o += ","; o += num(v[i][0]) + "," + num(v[i][1]); } return o + "]"; };
  std::vector<uint8_t> bin;
 std::string K;
  auto block = [&](const char* name, const void* d, size_t n) {
    while (bin.size() % 4) bin.push_back(0);
    K += "\"" + std::string(name) + "\":[" + std::to_string(bin.size()) + "," + std::to_string(n) + "],";
    bin.insert(bin.end(), (const uint8_t*)d, (const uint8_t*)d + n);
  };
  const int N = GRID_N;
  J += "\"gridN\":" + std::to_string(N) + ",\"gridMin\":" + num(GRID_MIN) + ",\"gridStep\":" + num(GRID_STEP) + ",\"mapHalf\":" + num(MAP_HALF) + ",";
  const std::vector<float>& G = heightGrid();
  float lo = 1e9f, hi = -1e9f;
  for (float v : G) { lo = std::min(lo, v); hi = std::max(hi, v); }
  std::vector<uint16_t> h16(G.size());
  for (size_t i = 0; i < G.size(); i++) h16[i] = (uint16_t)std::lround((G[i] - lo) / (hi - lo) * 65535.0f);
  J += "\"hMin\":" + num(lo) + ",\"hMax\":" + num(hi) + ",";
  block("height", h16.data(), h16.size() * 2);
  block("color", colorGrid().data(), colorGrid().size() * 4);
  std::vector<uint8_t> m1((size_t)N * N * 4), m2((size_t)N * N * 4);
  auto q = [](float v, float s) { return (uint8_t)std::lround(clampf(v * s, 0, 255)); };
  for (int iz = 0; iz < N; iz++)
    for (int ix = 0; ix < N; ix++) {
      float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
      size_t o = ((size_t)iz * N + ix) * 4;
      PathHit ph = pathQuery(x, z);
      m1[o] = q(forestDensity(x, z), 255); m1[o + 1] = q(riverMask(x, z), 255); m1[o + 2] = q(ph.rd, 10); m1[o + 3] = q(ph.td, 5);
      float bw[B_COUNT]; biomeWeights(x, z, bw);
      m2[o] = (uint8_t)(lakeAt(x, z, 0) + 1); m2[o + 1] = q(outerWeight(x, z), 255); m2[o + 2] = q(mountainFactor(x, z), 255); m2[o + 3] = q(corePathDistance(x, z), 5);
    }
  block("mask1", m1.data(), m1.size());
  block("mask2", m2.data(), m2.size());
  std::vector<uint8_t> bio((size_t)N * N * 4);
  for (int iz = 0; iz < N; iz++)
    for (int ix = 0; ix < N; ix++) {
      float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP, bw[B_COUNT];
      biomeWeights(x, z, bw);
      size_t o = ((size_t)iz * N + ix) * 4;
      bio[o] = q(bw[B_CRAG], 255); bio[o + 1] = q(bw[B_SNOW], 255); bio[o + 2] = q(bw[B_FERN], 255); bio[o + 3] = q(bw[B_MEADOW], 255);
    }
  block("biome", bio.data(), bio.size());
  {  // ground detail inputs at ~2.2 m: canopy cover, wetness, bare-earth noise, sky openness (envmap CPU copies)
    const int E = 768;
    std::vector<uint8_t> ev((size_t)E * E * 4);
    // ground contact shade under trees and rocks (envmap detail map r, 1536^2): bake it now, read it back, halve
    envmap::setDetailSources({}, {});
    envmap::bind();
    std::vector<uint8_t> det((size_t)1536 * 1536 * 4);
    glActiveTexture(GL_TEXTURE16);
    glGetTexImage(GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, det.data());
    glActiveTexture(GL_TEXTURE0);
    for (int j = 0; j < E; j++) for (int i = 0; i < E; i++) {
      float x = GRID_MIN + (i + 0.5f) * (1705.0f / E), z = GRID_MIN + (j + 0.5f) * (1705.0f / E);
      size_t o = ((size_t)j * E + i) * 4;
      int di = std::min(1535, i * 2), dj = std::min(1535, j * 2);
      int sh = 0; for (int b = 0; b < 2; b++) for (int a = 0; a < 2; a++) sh += det[((size_t)std::min(1535, dj + b) * 1536 + std::min(1535, di + a)) * 4];
      ev[o] = (uint8_t)(255 - sh / 4);   // 0 open .. 255 fully shaded ev[o + 1] = q(envmap::wetAt(x, z), 255); ev[o + 2] = q(envmap::bareAt(x, z), 255); ev[o + 3] = q(envmap::openAt(x, z), 255);
    }
    J += "\"envN\":" + std::to_string(E) + ",";
    block("env", ev.data(), ev.size());
  }
  {  // rock mask at 2 m
    const int R = RM_N / 2;
    std::vector<uint8_t> rm((size_t)R * R);
    for (int j = 0; j < R; j++) for (int i = 0; i < R; i++) {
      int a = 0; for (int dj = 0; dj < 2; dj++) for (int di = 0; di < 2; di++) a = std::max(a, (int)g_rockMask[(size_t)(j * 2 + dj) * RM_N + i * 2 + di]);
      rm[(size_t)j * R + i] = (uint8_t)a;
    }
    J += "\"rockN\":" + std::to_string(R) + ",";
    block("rock", rm.data(), rm.size());
  }
  // forest items (exact placements of the desktop game)
  J += "\"layers\":[";
  for (int L = L_UNDER; L <= L_TREE; L++) {
    std::vector<float> f; std::vector<uint16_t> fi;
    for (auto& c : g_pre[L]) for (const Item& it : c) { f.insert(f.end(), {it.x, it.y, it.z, it.rot, it.scale, it.keep}); fi.push_back(it.file); }
    std::string nm = "items" + std::to_string(L);
    if (L > L_UNDER) J += ",";
    J += "{\"files\":[";
    for (size_t k = 0; k < LAYERS[L].files.size(); k++) J += (k ? "," : "") + str(LAYERS[L].files[k].first);
    J += "],\"n\":" + std::to_string(fi.size()) + "}";
    block((nm + "f").c_str(), f.data(), f.size() * 4);
    block((nm + "i").c_str(), fi.data(), fi.size() * 2);
  }
  J += "],";
  J += "\"summits\":[";
  for (size_t i = 0; i < SUMMITS.size(); i++) J += std::string(i ? "," : "") + "[" + str(SUMMITS[i].name) + "," + num(SUMMITS[i].x) + "," + num(SUMMITS[i].z) + "," + num(SUMMITS[i].h) + "," + num(SUMMITS[i].r) + "]";
  J += "],\"shrines\":[";
  for (size_t i = 0; i < SHRINES.size(); i++) J += std::string(i ? "," : "") + "[" + str(SHRINES[i].name) + "," + num(SHRINES[i].x) + "," + num(SHRINES[i].z) + "," + num(SHRINES[i].y) + "," + num(SHRINES[i].yaw) + "]";
  J += "],\"lakes\":[";
  for (size_t i = 0; i < LAKES.size(); i++) J += std::string(i ? "," : "") + "[" + str(LAKES[i].name) + "," + num(LAKES[i].x) + "," + num(LAKES[i].z) + "," + num(LAKES[i].r) + "," + num(LAKES[i].level) + "," + num(LAKES[i].depth) + "]";
  J += "],\"places\":[";
  for (size_t i = 0; i < PLACES.size(); i++) J += std::string(i ? "," : "") + "[" + str(PLACES[i].name) + "," + num(PLACES[i].x) + "," + num(PLACES[i].z) + "]";
  J += "],\"steps\":[";
  for (size_t i = 0; i < STEPS.size(); i++) { const Step& s = STEPS[i]; J += std::string(i ? "," : "") + "[" + num(s.x) + "," + num(s.z) + "," + num(s.dx) + "," + num(s.dz) + "," + num(s.hl) + "," + num(s.hw) + "," + num(s.top) + "," + num(s.bottom) + "]"; }
  J += "],\"gaps\":[";
  for (size_t i = 0; i < GAPS.size(); i++) { const Gap& g = GAPS[i]; J += std::string(i ? "," : "") + "[" + num(g.x) + "," + num(g.z) + "," + num(g.dx) + "," + num(g.dz) + "," + num(g.hl) + "," + num(g.base) + "," + num(g.rx) + "," + num(g.rz) + "," + num(g.yaw) + "," + (g.pillars ? "1" : "0") + "]"; }
  J += "],\"roads\":[";
  for (size_t i = 0; i < ROADS.size(); i++) J += std::string(i ? "," : "") + "{\"pts\":" + parr(ROADS[i].pts) + ",\"cum\":" + farr(ROADS[i].cum) + ",\"hs\":" + farr(ROADS[i].hs) + "}";
  J += "],\"routes\":[";
  for (size_t i = 0; i < ROUTES.size(); i++) {
    const Route& r = ROUTES[i];
    J += std::string(i ? "," : "") + "{\"name\":" + str(r.name) + ",\"peak\":" + std::to_string(r.peak) + ",\"pts\":" + parr(r.pts) + ",\"cum\":" + farr(r.cum) + ",\"len\":" + num(r.len) + ",\"h0\":" + num(r.h0) + ",\"h1\":" + num(r.h1) + ",\"g\":" + num(r.g) + ",\"top\":" + num(r.top) + ",\"feats\":[";
    for (size_t k = 0; k < r.feats.size(); k++) { const Feat& f = r.feats[k]; J += std::string(k ? "," : "") + "[" + std::to_string((int)f.kind) + "," + num(f.s) + "," + num(f.len) + "," + num(f.rise) + "," + std::to_string(f.n) + "," + num(f.w) + "," + num(f.pr) + "]"; }
    J += "]}";
  }
  J += "],\"river\":{\"pts\":" + parr(RIVER.pts) + ",\"cum\":" + farr(RIVER.cum) + ",\"wy\":" + farr(RIVER.wy) + ",\"hw\":" + farr(RIVER.hw) + ",\"depth\":" + farr(RIVER.depth) + ",\"rapid\":" + farr(RIVER.rapid) + ",\"len\":" + num(RIVER.len) + ",\"head\":[" + num(RIVER.head[0]) + "," + num(RIVER.head[1]) + "]},";
  J += "\"bridge\":[" + num(BRIDGE_SITE[0]) + "," + num(BRIDGE_SITE[1]) + "," + num(BRIDGE_ROT) + "],\"ford\":[" + num(FORD_SITE[0]) + "," + num(FORD_SITE[1]) + "],";
  J += "\"peaks\":[";
  for (size_t i = 0; i < BACKDROP_PEAKS.size(); i++) J += std::string(i ? "," : "") + num(BACKDROP_PEAKS[i].x) + "," + num(BACKDROP_PEAKS[i].y) + "," + num(BACKDROP_PEAKS[i].z);
  J += "],\"fences\":[";
  { auto F = fenceLines(); for (size_t i = 0; i < F.size(); i++) { J += std::string(i ? "," : "") + "["; for (size_t k = 0; k < F[i].size(); k++) J += std::string(k ? "," : "") + num(F[i][k].x) + "," + num(F[i][k].y) + "," + num(F[i][k].z); J += "]"; } }
  J += "],";
  {  // far mountain backdrop mesh, P3C4 (stride 16)
    MeshData bd = buildBackdrop();
    J += "\"backdropFmt\":" + std::to_string((int)bd.fmt) + ",\"backdropStride\":" + std::to_string(vertexStride(bd.fmt)) + ",\"backdropNV\":" + std::to_string(bd.vertexCount) + ",\"backdropNI\":" + std::to_string(bd.idx.size()) + ",";
    block("backdropV", bd.verts.data(), bd.verts.size());
    block("backdropI", bd.idx.data(), bd.idx.size() * 4);
  }
  J += K + "\"v\":1}";
  while (J.size() % 4) J += " ";
  FILE* f = std::fopen(path, "wb");
  uint32_t hdr[2] = {0x31575748u /* HWW1 */, (uint32_t)J.size()};
  std::fwrite(hdr, 4, 2, f); std::fwrite(J.data(), 1, J.size(), f); std::fwrite(bin.data(), 1, bin.size(), f);
  std::fclose(f);
  std::fprintf(stderr, "web world: %zu KB json, %zu KB data\n", J.size() / 1024, bin.size() / 1024);
}
}  // namespace forest
