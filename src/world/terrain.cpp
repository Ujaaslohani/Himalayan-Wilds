#include <array>
#include <unordered_map>
#include "terrain.h"
#include "../core/noise.h"
#include "../platform/platform.h"
#include <thread>
#include <functional>
#include <cstdlib>
#include <cstdio>

namespace world {

std::vector<Summit> SUMMITS;
std::vector<Vec3> BACKDROP_PEAKS;   // v1.1.4: the highest snowy tops of the far range (spindrift plumes)
std::vector<Road> ROADS;
std::vector<Route> ROUTES;
std::vector<Step> STEPS;
std::vector<Gap> GAPS;
std::vector<Shrine> SHRINES;
std::vector<Lake> LAKES;
River RIVER;
P2 BRIDGE_SITE{-32, 10};
float BRIDGE_ROT = 0;
std::vector<Place> PLACES;
P2 FORD_SITE{-30, -135};
P2 FALL_DIR{0.08f, -1.0f};
std::vector<Poi> POIS;
std::vector<River> STREAMS;

namespace {

constexpr float CLIFF_HEIGHT = 36.0f;
constexpr float STAIR_RISER = 0.8f;
constexpr float STAIR_TREAD = 1.3f;
constexpr float LIP = 4.5f;
constexpr float PILLAR = 3.6f;
constexpr float CHASM = 10.0f;
constexpr float REACH = 15.0f;
constexpr float ROUTE_REACH = 34.0f;
constexpr float RIVER_REACH = 46.0f;
constexpr float CELL = 16.0f;
// lookup cells keep the first map's alignment (its grid began at -620): path and river queries only see what is
// binned into their own cell, so shifting the cell edges would change answers near the reach limit - and the ground with them
constexpr int CELL_PAD = (int)((-GRID_MIN - 620.0f) / CELL) + 1;   // whole cells added below the first map's -620
constexpr float CELL0 = -620.0f - CELL * CELL_PAD;
constexpr int NC = (int)((-CELL0) * 2 / CELL) + 2;
static_assert(CELL0 <= GRID_MIN && CELL0 + NC * CELL >= -GRID_MIN, "lookup cells must cover the whole map (a 0.9.22 bug left x/z > 484 unindexed: trails there lost their carved path)");

std::vector<float> g_grid;
std::vector<uint32_t> g_colors;
float NORTH = 0;

struct Mesa { float x, z, r, h; std::vector<float> ramps; float rw; };
struct Hollow { float x, z, r, d; };
struct Ridge { std::vector<P2> pts; float h, w; };
struct Terrace { float x, z, r, step; };
struct Tor { float x, z, r, h; };
struct Escarp { float x, z, radius, a0, a1, h, w; };

std::vector<Mesa> MESAS = {
  {170, -60, 36, 16, {2.5f, -0.5f}, 0.36f},
  {-210, 75, 30, 14, {-0.9f, 2.4f}, 0.42f},
  {95, -245, 28, 19, {2.2f}, 0.4f},
  {-135, -175, 22, 12, {0.4f, 2.8f}, 0.42f},
  {88, 215, 30, 15, {3.4f, 1.2f}, 0.45f},
  {240, 70, 26, 13, {3.0f}, 0.4f},
  {-175, 250, 24, 16, {-0.6f, 1.8f}, 0.4f},
};
std::vector<Hollow> HOLLOWS = {
  {150, 20, 40, 10}, {88, 3, 30, -6}, {-150, 140, 30, 5}, {205, -170, 34, 8}, {40, -330, 30, 7},
};
std::vector<Ridge> RIDGES = {
  Ridge{std::vector<P2>{P2{60, -130}, P2{120, -158}, P2{180, -146}, P2{235, -175}}, 14, 20},
  Ridge{std::vector<P2>{P2{-165, -40}, P2{-200, 8}, P2{-245, 34}}, 12, 17},
  Ridge{std::vector<P2>{P2{40, 115}, P2{92, 152}, P2{142, 196}, P2{190, 210}}, 10, 15},
  Ridge{std::vector<P2>{P2{-120, 330}, P2{-170, 300}, P2{-230, 320}}, 13, 18},
};
std::vector<Terrace> TERRACES = {
  {125, -100, 58, 1.7f}, {-115, 185, 46, 1.5f}, {62, 170, 40, 1.6f}, {-235, -20, 44, 1.8f},
};
std::vector<Tor> TORS = {
  {205, -12, 7, 12}, {-92, -238, 6, 10}, {122, 262, 8, 14}, {-252, 152, 7, 11}, {255, -110, 6, 9},
};
std::vector<Escarp> ESCARPS = {
  {0, 0, 175, 0.25f, 1.25f, 8, 4},
  {0, 0, 158, 2.6f, 3.45f, 7, 4},
};

// ---- v1.3.30: the real map. assets/maps/supin holds the Supin valley on the Har Ki Dun trek (Uttarakhand), cut from
// Copernicus DEM GLO-30 (heights), ESA WorldCover 2021 (forest / meadow / rock) and OpenStreetMap (river, trails,
// hamlets); tools/realmap/build_map.py makes it. Origin = the village; x east, z south; heights = (DEM - ref) * vscale.
// Without those files (or with HW_OLDMAP) the old hand-made valley is built instead.
struct RealMap {
  bool ok = false;
  float ref = 0, vs = 0.35f;
  int dn = 0; float d0 = 0, ds = 20;          // DEM grid: dn x dn, first sample at d0, spacing ds (metres)
  std::vector<float> dem;
  int fn = 0; float f0 = 0, fs = 150;         // far DEM: +-30 km at 150 m (0 = no data: outside the source tile)
  std::vector<float> far;
  int ln = 0; float l0 = 0, lsz = 10;         // land cover grid
  std::vector<uint8_t> lc;
  std::vector<std::array<float, 3>> river;    // x, z, water level
  P2 bridge{0, 0};
  struct Sm { std::string name; float x, z; };
  std::vector<Sm> summits;
  std::vector<P2> lakes;
  std::vector<std::vector<P2>> coreRoads, outerRoads;
  std::vector<Place> places;
  std::vector<std::vector<std::array<float, 3>>> streams;   // x, z, water level
  struct P { std::string kind, name; float x, z, y0; };
  std::vector<P> pois;
} RM;

float demRaw(float x, float z) {   // bicubic (Catmull-Rom) over the 20 m DEM, metres above sea level
  float gx = clampf((x - RM.d0) / RM.ds, 1, RM.dn - 3.001f), gz = clampf((z - RM.d0) / RM.ds, 1, RM.dn - 3.001f);
  int ix = (int)gx, iz = (int)gz;
  float fx = gx - ix, fz = gz - iz;
  auto w = [](float t, float* o) { float t2 = t * t, t3 = t2 * t; o[0] = -0.5f*t3 + t2 - 0.5f*t; o[1] = 1.5f*t3 - 2.5f*t2 + 1; o[2] = -1.5f*t3 + 2*t2 + 0.5f*t; o[3] = 0.5f*t3 - 0.5f*t2; };
  float wx[4], wz[4];
  w(fx, wx); w(fz, wz);
  float r = 0;
  for (int j = 0; j < 4; j++) {
    const float* row = &RM.dem[(size_t)(iz - 1 + j) * RM.dn + ix - 1];
    r += wz[j] * (row[0] * wx[0] + row[1] * wx[1] + row[2] * wx[2] + row[3] * wx[3]);
  }
  return r;
}
float demAt(float x, float z) { return (demRaw(x, z) - RM.ref) * RM.vs; }
float farRaw(float x, float z, bool& ok) {   // bilinear over the 150 m far DEM; ok = false where the tile has no data
  ok = false;
  if (RM.far.empty()) return 0;
  float gx = (x - RM.f0) / RM.fs, gz = (z - RM.f0) / RM.fs;
  if (gx < 0 || gz < 0 || gx > RM.fn - 1.001f || gz > RM.fn - 1.001f) return 0;
  int ix = (int)gx, iz = (int)gz;
  float fx = gx - ix, fz = gz - iz;
  const float* r0 = &RM.far[(size_t)iz * RM.fn + ix], *r1 = r0 + RM.fn;
  if (r0[0] < 300 || r0[1] < 300 || r1[0] < 300 || r1[1] < 300) return 0;
  ok = true;
  return (r0[0] * (1 - fx) + r0[1] * fx) * (1 - fz) + (r1[0] * (1 - fx) + r1[1] * fx) * fz;
}
// fraction of the land-cover cells round (x, z) that are class c (bilinear over 10 m cells, so edges are soft)
float lcFrac(float x, float z, int c) {
  if (RM.lc.empty()) return 0;
  float gx = (x - RM.l0) / RM.lsz, gz = (z - RM.l0) / RM.lsz;
  int ix = (int)std::floor(gx), iz = (int)std::floor(gz);
  float fx = gx - ix, fz = gz - iz, r = 0;
  for (int j = 0; j < 2; j++)
    for (int i = 0; i < 2; i++) {
      int a = std::max(0, std::min(RM.ln - 1, ix + i)), b = std::max(0, std::min(RM.ln - 1, iz + j));
      r += (RM.lc[(size_t)b * RM.ln + a] == c ? 1.0f : 0.0f) * (i ? fx : 1 - fx) * (j ? fz : 1 - fz);
    }
  return r;
}
bool loadRealMap() {
  if (std::getenv("HW_OLDMAP")) return false;
  const std::string dir = platform::assetPath("maps/supin/");
  FILE* f = std::fopen((dir + "map.txt").c_str(), "r");
  if (!f) return false;
  std::string line;
  char buf[1 << 16];
  auto nums = [](const char* p) { std::vector<float> v; char* e; for (;;) { float x = std::strtof(p, &e); if (e == p) break; v.push_back(x); p = e; } return v; };
  while (std::fgets(buf, sizeof buf, f)) {
    line = buf;
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
    if (line.empty() || line[0] == '#') continue;
    size_t sp = line.find(' ');
    std::string k = line.substr(0, sp), rest = sp == std::string::npos ? "" : line.substr(sp + 1);
    if (k == "ref") RM.ref = std::strtof(rest.c_str(), nullptr);
    else if (k == "vscale") RM.vs = std::strtof(rest.c_str(), nullptr);
    else if (k == "dem") { auto v = nums(rest.c_str()); RM.dn = (int)v[0]; RM.d0 = v[1]; RM.ds = v[2]; }
    else if (k == "far") { auto v = nums(rest.c_str()); RM.fn = (int)v[0]; RM.f0 = v[1]; RM.fs = v[2]; }
    else if (k == "landcover") { auto v = nums(rest.c_str()); RM.ln = (int)v[0]; RM.l0 = v[1]; RM.lsz = v[2]; }
    else if (k == "river") { auto v = nums(rest.c_str()); for (size_t i = 0; i + 2 < v.size(); i += 3) RM.river.push_back({v[i], v[i + 1], v[i + 2]}); }
    else if (k == "bridge") { auto v = nums(rest.c_str()); RM.bridge = {v[0], v[1]}; }
    else if (k == "summit" || k == "place") {
      size_t bar = rest.find('|');
      auto v = nums(rest.c_str() + bar + 1);
      if (k == "summit") RM.summits.push_back({rest.substr(0, bar), v[0], v[1]});
      else RM.places.push_back({rest.substr(0, bar), v[0], v[1]});
    }
    else if (k == "lake") { auto v = nums(rest.c_str()); RM.lakes.push_back({v[0], v[1]}); }
    else if (k == "stream") { auto v = nums(rest.c_str()); std::vector<std::array<float, 3>> st; for (size_t i = 0; i + 2 < v.size(); i += 3) st.push_back({v[i], v[i + 1], v[i + 2]}); if (st.size() > 3) RM.streams.push_back(st); }
    else if (k == "poi") {
      size_t b1 = rest.find('|'), b2 = rest.find('|', b1 + 1);
      auto v = nums(rest.c_str() + b2 + 1);
      if (v.size() >= 2) RM.pois.push_back({rest.substr(0, b1), rest.substr(b1 + 1, b2 - b1 - 1), v[0], v[1], 0});
    }
    else if (k == "road") {
      bool core = rest.compare(0, 4, "core") == 0;
      auto v = nums(rest.c_str() + (core ? 4 : 5));
      std::vector<P2> pts;
      for (size_t i = 0; i + 1 < v.size(); i += 2) pts.push_back({v[i], v[i + 1]});
      (core ? RM.coreRoads : RM.outerRoads).push_back(pts);
    }
  }
  std::fclose(f);
  RM.dem.resize((size_t)RM.dn * RM.dn);
  if (FILE* g = std::fopen((dir + "dem.f32").c_str(), "rb")) { size_t n = std::fread(RM.dem.data(), 4, RM.dem.size(), g); std::fclose(g); if (n != RM.dem.size()) return false; } else return false;
  if (RM.fn > 4) {
    RM.far.resize((size_t)RM.fn * RM.fn);
    if (FILE* g = std::fopen((dir + "far.f32").c_str(), "rb")) { size_t n = std::fread(RM.far.data(), 4, RM.far.size(), g); std::fclose(g); if (n != RM.far.size()) RM.far.clear(); } else RM.far.clear();
  }
  RM.lc.resize((size_t)RM.ln * RM.ln);
  if (FILE* g = std::fopen((dir + "landcover.u8").c_str(), "rb")) { size_t n = std::fread(RM.lc.data(), 1, RM.lc.size(), g); std::fclose(g); if (n != RM.lc.size()) RM.lc.clear(); }
  for (auto& q : RM.pois) q.y0 = (demRaw(q.x, q.z) - RM.ref) * RM.vs;
  RM.ok = RM.dn > 4 && RM.river.size() > 4 && RM.summits.size() >= 5 && RM.lakes.size() >= 2 && RM.coreRoads.size() >= CORE_ROADS;
  std::printf("real map: %s (%zu river pts, %zu summits, %zu roads)\n", RM.ok ? "Supin valley" : "incomplete, using the old valley", RM.river.size(), RM.summits.size(), RM.coreRoads.size() + RM.outerRoads.size());
  return RM.ok;
}

struct PeakDef { const char* name; float a, h, r; };
PeakDef PEAKS[] = {
  {"Gauri Peak", -0.42f, 180, 140},
  {"Bhairav Dhar", 0.62f, 204, 150},
  {"Neel Tibba", 2.45f, 150, 128},
  {"Chandra Shikhar", 3.55f, 218, 154},
  {"Shila Kot", -2.35f, 168, 134},
};

std::vector<P2> catmull(const std::vector<P2>& ctrl, float spacing) {
  std::vector<P2> P;
  P.push_back(ctrl[0]);
  for (auto& c : ctrl) P.push_back(c);
  P.push_back(ctrl.back());
  std::vector<P2> dense;
  for (size_t i = 1; i + 2 < P.size(); i++) {
    const P2 &p0 = P[i - 1], &p1 = P[i], &p2 = P[i + 1], &p3 = P[i + 2];
    int n = std::max(4, (int)std::ceil(hypot2(p2[0] - p1[0], p2[1] - p1[1]) / 0.5f));
    for (int k = 0; k < n; k++) {
      float t = (float)k / n, t2 = t * t, t3 = t2 * t;
      auto f = [&](float a, float b, float c, float d) { return 0.5f * (2 * b + (-a + c) * t + (2 * a - 5 * b + 4 * c - d) * t2 + (-a + 3 * b - 3 * c + d) * t3); };
      dense.push_back({f(p0[0], p1[0], p2[0], p3[0]), f(p0[1], p1[1], p2[1], p3[1])});
    }
  }
  dense.push_back(ctrl.back());
  std::vector<P2> out{dense[0]};
  float acc = 0;
  for (size_t i = 1; i < dense.size(); i++) {
    acc += hypot2(dense[i][0] - dense[i - 1][0], dense[i][1] - dense[i - 1][1]);
    if (acc >= spacing) { out.push_back(dense[i]); acc = 0; }
  }
  const P2& last = dense.back();
  if (hypot2(out.back()[0] - last[0], out.back()[1] - last[1]) > spacing * 0.4f) out.push_back(last);
  else out.back() = last;
  return out;
}

std::vector<float> cumulative(const std::vector<P2>& pts) {
  std::vector<float> c{0};
  for (size_t i = 1; i < pts.size(); i++) c.push_back(c.back() + hypot2(pts[i][0] - pts[i - 1][0], pts[i][1] - pts[i - 1][1]));
  return c;
}

struct SegIndex {
  std::vector<int32_t> cellStart;
  std::vector<uint32_t> items;
  void build(const std::vector<std::array<float, 5>>& segs, float reachMul) {
    std::vector<std::vector<uint32_t>> tmp((size_t)NC * NC);
    for (size_t k = 0; k < segs.size(); k++) {
      const auto& s = segs[k];
      float R = s[4] * reachMul;
      int x0 = (int)std::floor((std::min(s[0], s[2]) - R - CELL0) / CELL), x1 = (int)std::floor((std::max(s[0], s[2]) + R - CELL0) / CELL);
      int z0 = (int)std::floor((std::min(s[1], s[3]) - R - CELL0) / CELL), z1 = (int)std::floor((std::max(s[1], s[3]) + R - CELL0) / CELL);
      for (int cz = std::max(0, z0); cz <= std::min(NC - 1, z1); cz++)
        for (int cx = std::max(0, x0); cx <= std::min(NC - 1, x1); cx++) tmp[(size_t)cz * NC + cx].push_back((uint32_t)k);
    }
    cellStart.assign((size_t)NC * NC + 1, 0);
    for (size_t c = 0; c < tmp.size(); c++) cellStart[c + 1] = cellStart[c] + (int32_t)tmp[c].size();
    items.resize(cellStart.back());
    for (size_t c = 0; c < tmp.size(); c++) std::copy(tmp[c].begin(), tmp[c].end(), items.begin() + cellStart[c]);
  }
  bool cell(float x, float z, int32_t& a, int32_t& b) const {
    int cx = (int)std::floor((x - CELL0) / CELL), cz = (int)std::floor((z - CELL0) / CELL);
    if (cx < 0 || cz < 0 || cx >= NC || cz >= NC || cellStart.empty()) return false;
    a = cellStart[(size_t)cz * NC + cx];
    b = cellStart[(size_t)cz * NC + cx + 1];
    return true;
  }
};

struct PathSeg { uint8_t kind; uint16_t id; uint32_t i; };
std::vector<PathSeg> g_pathSegs;
SegIndex g_pathIndex;
SegIndex g_riverIndex;
constexpr float STREAM_REACH = 22.0f;
SegIndex g_streamIndex;
std::vector<std::array<uint32_t, 2>> g_streamSegs;   // (stream, point index) per indexed segment
std::vector<std::vector<int>> g_stepCells;

float riverBaseHalfWidth(float s) {
  return 6.4f + 1.2f * std::sin(s * 0.017f) + 0.9f * std::sin(s * 0.041f + 1.0f);
}

float naturalHeight(float x, float z);
void buildRiverReal() {   // v1.3.30: the Supin from OpenStreetMap, its water level from the DEM (falling downstream)
  std::vector<P2> ctrl;
  for (auto& r : RM.river) ctrl.push_back({r[0], r[1]});
  std::vector<float> ccum = cumulative(ctrl);
  River& R = RIVER;
  R.pts = catmull(ctrl, 2.0f);
  R.cum = cumulative(R.pts);
  R.len = R.cum.back();
  R.head = R.pts[0];
  size_t n = R.pts.size();
  R.wy.resize(n); R.hw.resize(n); R.depth.resize(n); R.rapid.resize(n);
  float bd = 1e9f, sBridge = 0;
  for (size_t i = 0; i < n; i++) { float d = hypot2(R.pts[i][0] - RM.bridge[0], R.pts[i][1] - RM.bridge[1]); if (d < bd) { bd = d; sBridge = R.cum[i]; BRIDGE_SITE = R.pts[i]; } }
  // the ford: where the river leaves the map side nearest a trail, ~2/3 of the way down
  float sFord = R.len * 0.68f;
  for (size_t i = 0; i < n; i++) if (R.cum[i] >= sFord) { FORD_SITE = R.pts[i]; break; }
  for (size_t i = 0; i < n; i++) {
    float s = R.cum[i], f = s / R.len * ccum.back();
    size_t k = 1;
    while (k + 1 < ccum.size() && ccum[k] < f) k++;
    float t = clampf((f - ccum[k - 1]) / std::max(1e-3f, ccum[k] - ccum[k - 1]), 0, 1);
    R.wy[i] = lerpf(RM.river[k - 1][2], RM.river[k][2], t);
    float hw = riverBaseHalfWidth(s);
    size_t a = i > 3 ? i - 3 : 0, b = std::min(n - 1, i + 3);
    float ax = R.pts[i][0] - R.pts[a][0], az = R.pts[i][1] - R.pts[a][1];
    float bx = R.pts[b][0] - R.pts[i][0], bz = R.pts[b][1] - R.pts[i][1];
    float curv = std::fabs(std::atan2(ax * bz - az * bx, ax * bx + az * bz));
    hw = (hw + curv * 6.0f) * (0.82f + 0.4f * valueNoise(s * 0.021f, 3.7f, 211));
    float depth = 0.72f + 0.3f * std::sin(s * 0.023f + 0.4f) + curv * 1.2f;
    float kb = sstep(std::fabs(s - sBridge), 6, 34);
    hw = lerpf(5.6f, hw, kb); depth = lerpf(0.85f, depth, kb);
    float kf = sstep(std::fabs(s - sFord), 5, 26);
    hw = lerpf(8.6f, hw, kf); depth = lerpf(0.3f, depth, kf);
    R.hw[i] = hw; R.depth[i] = std::min(1.3f, depth);
  }
  for (size_t i = 0; i < n; i++) {
    size_t a = i > 0 ? i - 1 : 0, b = std::min(n - 1, i + 1);
    float ds = std::max(0.5f, R.cum[b] - R.cum[a]);
    float slope = (R.wy[a] - R.wy[b]) / ds;
    R.rapid[i] = clampf((slope - 0.008f) * 45.0f, 0, 1);
    R.depth[i] = lerpf(R.depth[i], 0.42f, R.rapid[i] * 0.8f);
  }
  {
    size_t i = 0; float best = 1e9f;
    for (size_t k = 0; k < n; k++) { float d = std::fabs(R.cum[k] - sBridge); if (d < best) { best = d; i = k; } }
    size_t a = i > 2 ? i - 2 : 0, b = std::min(n - 1, i + 2);
    float tx = R.pts[b][0] - R.pts[a][0], tz = R.pts[b][1] - R.pts[a][1], l = hypot2(tx, tz);
    BRIDGE_ROT = std::atan2(-tx / l, -tz / l);
  }
  std::vector<std::array<float, 5>> segs;
  for (size_t i = 1; i < n; i++) segs.push_back({R.pts[i - 1][0], R.pts[i - 1][1], R.pts[i][0], R.pts[i][1], R.hw[i] + RIVER_REACH});
  g_riverIndex.build(segs, 1.0f);
  // the falls: the river now starts inside the map; the cliff it drops over stands upstream of the head
  {
    size_t k = std::min<size_t>(n - 1, 6);
    float dx = R.pts[0][0] - R.pts[k][0], dz = R.pts[0][1] - R.pts[k][1], l = std::max(1e-3f, hypot2(dx, dz));
    FALL_DIR = {dx / l, dz / l};
  }
  // v1.3.31: side streams. Narrow (1.2-2.2 m half width), shallow, white where they run steep; cut into gullies
  STREAMS.clear();
  g_streamSegs.clear();
  g_streamIndex = SegIndex{};   // empty while the levels are read off the uncut ground
  std::vector<std::array<float, 5>> ss;
  for (auto& raw0 : RM.streams) {
    std::vector<P2> ctrl;
    std::vector<std::array<float, 3>> rawX = raw0;
    {  // v1.3.32: run the stream on into the river (the data stops ~12 m short of its bank)
      auto e = raw0.back(); float bd = 1e9f; P2 bp{0, 0};
      for (auto& rp : RM.river) { float d = hypot2(rp[0] - e[0], rp[1] - e[1]); if (d < bd) { bd = d; bp = {rp[0], rp[1]}; } }
      if (bd < 45) rawX.push_back({bp[0], bp[1], e[2]});
    }
    const auto& raw = rawX;
    for (size_t i = 0; i < raw.size(); i++) {   // OSM draws streams as straight runs: give them a meander (+-3 m, not at the ends)
      float w = (i == 0 || i + 1 == raw.size()) ? 0.0f : (valueNoise(raw[i][0] * 0.03f, raw[i][1] * 0.03f, 217) - 0.5f) * 6.0f;
      size_t a = i > 0 ? i - 1 : 0, b = std::min(raw.size() - 1, i + 1);
      float tx = raw[b][0] - raw[a][0], tz = raw[b][1] - raw[a][1], l = std::max(1e-3f, hypot2(tx, tz));
      ctrl.push_back({raw[i][0] - tz / l * w, raw[i][1] + tx / l * w});
    }
    std::vector<float> ccum = cumulative(ctrl);
    River S;
    S.pts = catmull(ctrl, 2.0f);
    S.cum = cumulative(S.pts);
    S.len = S.cum.back();
    S.head = S.pts[0];
    size_t m = S.pts.size();
    S.wy.resize(m); S.hw.resize(m); S.depth.resize(m); S.rapid.resize(m);
    for (size_t i = 0; i < m; i++) {
      float f = S.cum[i] / S.len * ccum.back();
      size_t k = 1;
      while (k + 1 < ccum.size() && ccum[k] < f) k++;
      float t = clampf((f - ccum[k - 1]) / std::max(1e-3f, ccum[k] - ccum[k - 1]), 0, 1);
      S.wy[i] = lerpf(raw[k - 1][2], raw[k][2], t);
      S.hw[i] = (1.25f + 0.75f * (S.cum[i] / S.len)) * (0.85f + 0.3f * valueNoise(S.cum[i] * 0.05f, 1.3f, 215));   // 2.5-4 m wide: narrower than the 2.4 m height grid can't be cut
      S.depth[i] = 0.28f;
    }
    STREAMS.push_back(std::move(S));
  }
  // v1.3.32: the stream level comes from the ground as built (cliff benches, noise, the village squeeze), not the 30 m
  // DEM: the uncut ground along the course, smoothed, never rising downstream, 0.45 m down. The gully is then cut to it,
  // so the water always sits in its own channel (it floated over hollows and hid under bumps in v1.3.31)
  for (River& S : STREAMS) {
    size_t m = S.pts.size();
    std::vector<float> g(m);
    for (size_t i = 0; i < m; i++) g[i] = naturalHeight(S.pts[i][0], S.pts[i][1]);   // no stream index yet: uncut
    for (size_t i = 0; i < m; i++) {
      float a = 0; int c = 0;
      for (int k = -3; k <= 3; k++) { long j = (long)i + k; if (j >= 0 && j < (long)m) { a += g[j]; c++; } }
      S.wy[i] = std::min(g[i], a / c) - 0.45f;
      if (i > 0) S.wy[i] = std::min(S.wy[i], S.wy[i - 1]);
    }
    for (size_t i = 0; i < m; i++) {
      size_t a = i > 0 ? i - 1 : 0, b = std::min(m - 1, i + 1);
      S.rapid[i] = clampf(((S.wy[a] - S.wy[b]) / std::max(0.5f, S.cum[b] - S.cum[a]) - 0.03f) * 6.0f, 0, 1);
    }
    for (size_t i = 1; i < m; i++) {
      ss.push_back({S.pts[i - 1][0], S.pts[i - 1][1], S.pts[i][0], S.pts[i][1], S.hw[i] + STREAM_REACH});
      g_streamSegs.push_back({(uint32_t)(&S - STREAMS.data()), (uint32_t)i});
    }
  }
  g_streamIndex.build(ss, 1.0f);
}

void buildRiver() {
  if (RM.ok) { buildRiverReal(); return; }
  std::vector<P2> ctrl = {
    {{-40, -440}}, {{-28, -402}}, {{-50, -352}}, {{-84, -302}}, {{-72, -246}}, {{-40, -196}}, {{-30, -150}},
    {{-58, -102}}, {{-62, -56}}, {{-40, -18}}, {{-32, 10}}, {{-46, 46}}, {{-78, 92}}, {{-84, 142}},
    {{-54, 192}}, {{-30, 242}}, {{-48, 302}}, {{-92, 352}}, {{-102, 412}}, {{-72, 470}}, {{-56, 530}},
    {{-62, 592}}, {{-70, 660}},
  };
  River& R = RIVER;
  R.pts = catmull(ctrl, 2.0f);
  R.cum = cumulative(R.pts);
  R.len = R.cum.back();
  R.head = R.pts[0];
  size_t n = R.pts.size();
  R.wy.resize(n); R.hw.resize(n); R.depth.resize(n); R.rapid.resize(n);
  const float keys[][2] = {{0, 4.6f}, {0.035f, 4.4f}, {0.06f, 3.8f}, {0.11f, 2.3f}, {0.2f, 1.6f}, {0.32f, 0.6f}, {0.44f, -0.7f},
                           {0.5f, -1.0f}, {0.62f, -1.3f}, {0.72f, -1.7f}, {0.79f, -2.9f}, {0.84f, -3.2f}, {1.0f, -3.6f}};
  const int K = sizeof(keys) / sizeof(keys[0]);
  float sBridge = 0, sFord = 0, bd = 1e9f, fd = 1e9f;
  for (size_t i = 0; i < n; i++) {
    float d1 = hypot2(R.pts[i][0] + 32, R.pts[i][1] - 10);
    if (d1 < bd) { bd = d1; sBridge = R.cum[i]; BRIDGE_SITE = R.pts[i]; }
    float d2 = hypot2(R.pts[i][0] + 30, R.pts[i][1] + 135);
    if (d2 < fd) { fd = d2; sFord = R.cum[i]; FORD_SITE = R.pts[i]; }
  }
  for (size_t i = 0; i < n; i++) {
    float f = R.cum[i] / R.len, s = R.cum[i];
    float w = keys[K - 1][1];
    for (int k = 0; k + 1 < K; k++) {
      if (f <= keys[k + 1][0]) {
        float t = (f - keys[k][0]) / (keys[k + 1][0] - keys[k][0]);
        w = lerpf(keys[k][1], keys[k + 1][1], t);
        break;
      }
    }
    R.wy[i] = w;
    float hw = riverBaseHalfWidth(s);
    size_t a = i > 3 ? i - 3 : 0, b = std::min(n - 1, i + 3);
    float ax = R.pts[i][0] - R.pts[a][0], az = R.pts[i][1] - R.pts[a][1];
    float bx = R.pts[b][0] - R.pts[i][0], bz = R.pts[b][1] - R.pts[i][1];
    float curv = std::fabs(std::atan2(ax * bz - az * bx, ax * bx + az * bz));
    hw += curv * 6.0f;
    hw *= 0.82f + 0.4f * valueNoise(s * 0.021f, 3.7f, 211);  // pools and narrows along the course
    float depth = 0.72f + 0.3f * std::sin(s * 0.023f + 0.4f) + curv * 1.2f;
    if (s < 34) { hw = lerpf(9.5f, hw, sstep(s, 18, 34)); depth = lerpf(1.3f, depth, sstep(s, 22, 34)); }
    float kb = sstep(std::fabs(s - sBridge), 6, 34);
    hw = lerpf(5.6f, hw, kb);
    depth = lerpf(0.85f, depth, kb);
    float kf = sstep(std::fabs(s - sFord), 5, 26);
    hw = lerpf(8.6f, hw, kf);
    depth = lerpf(0.3f, depth, kf);
    R.hw[i] = hw;
    R.depth[i] = std::min(1.3f, depth);
  }
  for (size_t i = 0; i < n; i++) {
    size_t a = i > 0 ? i - 1 : 0, b = std::min(n - 1, i + 1);
    float ds = std::max(0.5f, R.cum[b] - R.cum[a]);
    float slope = (R.wy[a] - R.wy[b]) / ds;
    R.rapid[i] = clampf((slope - 0.006f) * 55.0f, 0, 1);
    R.depth[i] = lerpf(R.depth[i], 0.42f, R.rapid[i] * 0.8f);
  }
  {
    size_t i = 0;
    float best = 1e9f;
    for (size_t k = 0; k < n; k++) { float d = std::fabs(R.cum[k] - sBridge); if (d < best) { best = d; i = k; } }
    size_t a = i > 2 ? i - 2 : 0, b = std::min(n - 1, i + 2);
    float tx = R.pts[b][0] - R.pts[a][0], tz = R.pts[b][1] - R.pts[a][1];
    float l = hypot2(tx, tz);
    tx /= l; tz /= l;
    BRIDGE_ROT = std::atan2(-tx, -tz);
  }
  // --- the river beyond the first map: down through the vale, then east into a gorge under the far wall.
  // Appended after everything above is final, so not one value of the old course changes.
  {
    std::vector<P2> ext = catmull({{{-70, 660}}, {{-74, 700}}, {{-62, 742}}, {{-36, 776}}, {{2, 800}}, {{52, 816}}, {{110, 826}}, {{170, 836}}, {{230, 850}}, {{290, 870}}}, 2.0f);
    float s0 = R.cum.back(), w0 = R.wy.back();
    size_t n0 = n;
    for (size_t k = 1; k < ext.size(); k++) {
      R.cum.push_back(R.cum.back() + hypot2(ext[k][0] - R.pts.back()[0], ext[k][1] - R.pts.back()[1]));
      R.pts.push_back(ext[k]);
    }
    n = R.pts.size();
    float extLen = R.cum.back() - s0, sFord2 = 0, fd2 = 1e9f;
    for (size_t i = n0; i < n; i++) { float d = hypot2(R.pts[i][0] + 70, R.pts[i][1] - 690); if (d < fd2) { fd2 = d; sFord2 = R.cum[i]; } }
    R.wy.resize(n); R.hw.resize(n); R.depth.resize(n); R.rapid.resize(n);
    for (size_t i = n0; i < n; i++) {
      float s = R.cum[i], e = (s - s0) / extLen;
      float gorge = sstep(R.pts[i][0], -40.0f, 60.0f);                          // under the far wall the river narrows and runs white
      R.wy[i] = w0 - 1.1f * e;
      float hw = riverBaseHalfWidth(s) * (0.82f + 0.4f * valueNoise(s * 0.021f, 3.7f, 211)) * lerpf(1.3f, 0.85f, gorge);
      hw = lerpf(R.hw[n0 - 1], hw, sstep(s - s0, 0.0f, 40.0f));
      float depth = 0.72f + 0.3f * std::sin(s * 0.023f + 0.4f);
      float kf = sstep(std::fabs(s - sFord2), 6.0f, 28.0f);                       // the ring road fords it here
      hw = lerpf(9.0f, hw, kf);
      depth = lerpf(0.3f, depth, kf);
      R.rapid[i] = gorge * (0.35f + 0.45f * (0.5f + 0.5f * valueNoise(s * 0.03f, 9.1f, 213)));
      R.hw[i] = hw;
      R.depth[i] = lerpf(std::min(1.3f, depth), 0.42f, R.rapid[i] * 0.8f);
    }
    R.len = R.cum.back();
  }
  std::vector<std::array<float, 5>> segs;
  for (size_t i = 1; i < n; i++) segs.push_back({R.pts[i - 1][0], R.pts[i - 1][1], R.pts[i][0], R.pts[i][1], R.hw[i] + RIVER_REACH});
  g_riverIndex.build(segs, 1.0f);
}

}  // namespace

RiverHit riverQuery(float x, float z) {
  RiverHit h;
  int32_t a, b;
  if (!g_riverIndex.cell(x, z, a, b)) return h;
  const River& R = RIVER;
  int bestI = -1;
  float bestT = 0;
  for (int32_t n = a; n < b; n++) {
    uint32_t k = g_riverIndex.items[n];
    size_t i = k + 1;
    float ax = R.pts[i - 1][0], az = R.pts[i - 1][1], bx = R.pts[i][0], bz = R.pts[i][1];
    float vx = bx - ax, vz = bz - az;
    float L2 = vx * vx + vz * vz;
    if (L2 < 1e-6f) L2 = 1e-6f;
    float t = clampf(((x - ax) * vx + (z - az) * vz) / L2, 0, 1);
    float d = hypot2(x - ax - vx * t, z - az - vz * t);
    if (d < h.d) { h.d = d; bestI = (int)i; bestT = t; }
  }
  if (bestI < 0) return h;
  size_t i = (size_t)bestI;
  float t = bestT;
  h.s = R.cum[i - 1] + (R.cum[i] - R.cum[i - 1]) * t;
  h.wy = lerpf(R.wy[i - 1], R.wy[i], t);
  h.hw = lerpf(R.hw[i - 1], R.hw[i], t);
  h.depth = lerpf(R.depth[i - 1], R.depth[i], t);
  h.flow = lerpf(R.rapid[i - 1], R.rapid[i], t);
  float vx = R.pts[i][0] - R.pts[i - 1][0], vz = R.pts[i][1] - R.pts[i - 1][1];
  float l = std::max(1e-4f, hypot2(vx, vz));
  h.tx = vx / l; h.tz = vz / l;
  h.cx = R.pts[i - 1][0] + vx * t;
  h.cz = R.pts[i - 1][1] + vz * t;
  if (i == 1 && t <= 0.0f) {
    float px = x - R.head[0], pz = z - R.head[1];
    if (px * h.tx + pz * h.tz < -1.0f) h.d = 1e9f;
  }
  return h;
}

float streamDist(float x, float z, float* wy, float* hw) {
  float best = 1e9f;
  int32_t a, b;
  if (STREAMS.empty() || !g_streamIndex.cell(x, z, a, b)) return best;
  for (int32_t n = a; n < b; n++) {
    const auto& sg = g_streamSegs[g_streamIndex.items[n]];
    const River& S = STREAMS[sg[0]];
    size_t i = sg[1];
    float ax = S.pts[i - 1][0], az = S.pts[i - 1][1], vx = S.pts[i][0] - ax, vz = S.pts[i][1] - az;
    float L2 = std::max(1e-6f, vx * vx + vz * vz), t = clampf(((x - ax) * vx + (z - az) * vz) / L2, 0, 1);
    float d = hypot2(x - ax - vx * t, z - az - vz * t);
    if (d < best) { best = d; if (wy) *wy = lerpf(S.wy[i - 1], S.wy[i], t); if (hw) *hw = lerpf(S.hw[i - 1], S.hw[i], t); }
  }
  return best;
}

float riverMask(float x, float z) {
  RiverHit q = riverQuery(x, z);
  float m = q.d > 1e8f ? 0.0f : 1.0f - sstep(q.d, q.hw - 2.0f, q.hw + 5.0f);
  if (!STREAMS.empty()) { float hw = 1.5f, sd = streamDist(x, z, nullptr, &hw); if (sd < hw + 3) m = std::max(m, 0.7f * (1.0f - sstep(sd, hw - 0.5f, hw + 2.5f))); }
  return m;
}
bool realMap() { return RM.ok; }


// lake shores: bays and points around the rim plus a ragged waterline, so no lake is a perfect circle.
// Returns distance to the lake centre adjusted so the shoreline sits at d == L.r.
float lakeDist(const Lake& L, float x, float z) {
  float dx = x - L.x, dz = z - L.z, d = hypot2(dx, dz);
  float a = std::atan2(dz, dx);
  float off = L.r * (0.14f * std::sin(2 * a + L.x * 0.1f) + 0.09f * std::sin(3 * a + 1.3f + L.z * 0.07f) + 0.05f * std::sin(5 * a + L.x * 0.03f));
  off += (valueNoise(x * 0.18f, z * 0.18f, 207) - 0.5f) * 2.2f * sstep(d, L.r * 0.5f, L.r * 0.8f);
  return std::max(0.0f, d - off);
}
int lakeAt(float x, float z, float margin) {
  for (size_t i = 0; i < LAKES.size(); i++) {
    const Lake& L = LAKES[i];
    if (lakeDist(L, x, z) < L.r + margin) return (int)i;
  }
  return -1;
}

float waterHeightAt(float x, float z) {
  float w = -1e9f;
  RiverHit q = riverQuery(x, z);
  if (q.d < q.hw + 0.5f) w = q.wy;
  for (const Lake& L : LAKES) if (lakeDist(L, x, z) < L.r + 0.5f) w = std::max(w, L.level);
  return w;
}

float valleyRadius(float x, float z) {
  float t = std::atan2(z, x);
  float n = angDiff(t, NORTH) / 0.26f;
  float sAng = std::atan2(600.0f, -62.0f);
  float s = angDiff(t, sAng) / 0.2f;
  return 300 + std::sin(t * 3 + 1) * 24 + std::sin(t * 5 + 2) * 14 + std::sin(t * 7 + 0.5f) * 8 + 128 * std::exp(-n * n) + 90 * std::exp(-s * s);
}

// the mountain wall that used to ring the first valley now rings the whole map: same shape, pushed out by WARP
constexpr float WARP = MAP_HALF - CORE_HALF + 20;
float mountainFactor(float x, float z) {
  if (RM.ok) return std::max(lcFrac(x, z, 60), lcFrac(x, z, 70)) * sstep(demAt(x, z), 40.0f, 90.0f);   // bare rock / snow up high
  float rv = valleyRadius(x, z);
  return sstep(hypot2(x, z) - WARP, rv - 14, rv + 95);
}

float forestDensity(float x, float z) {
  float n = fbm(x * 0.008f + 40, z * 0.008f - 12, 2, 7);
  float d = sstep(n, -0.35f, 0.3f);
  if (RM.ok) {   // real map: WorldCover tree cover (shrubland half), feathered over ~15 m with a little noise so edges are not 10 m stairs
    float j = (fbm(x * 0.05f + 3, z * 0.05f - 7, 2, 8)) * 6.0f;
    float t = lcFrac(x + j, z - j, 10) + 0.45f * lcFrac(x + j, z - j, 20);
    d = sstep(t + (n - 0.0f) * 0.18f, 0.25f, 0.75f);
    // v1.3.31: the satellite map calls nearly every slope 'tree cover'. Real Himalayan forest is stands and glades: break
    // it into 60-150 m stands with grassy clearings (about a third of it), thinner on the cliff bands
    float glade = fbm(x * 0.0075f - 11, z * 0.0075f + 4, 3, 17);
    d *= sstep(glade, -0.32f, -0.02f);
    d *= 0.8f;   // v1.3.34: a fifth fewer trees in the stands (more light on the floor, less for a P600 to draw)
  }
  d *= sstep(hypot2(x, z), SETTLEMENT_RADIUS + 4, SETTLEMENT_RADIUS + 30);
  return d;
}

namespace {

float cliffMask(float x, float z) {
  const P2& h = RIVER.head;
  float dirx = FALL_DIR[0], dirz = FALL_DIR[1];
  float px = x - h[0], pz = z - h[1];
  float behind = px * dirx + pz * dirz - 4.0f;
  if (behind < -6) return 0;
  float side = std::fabs(px * -dirz + pz * dirx);
  // the falls drop off a wooded bluff; behind it the bluff rounds off into the open country (it used to run into the
  // mountain wall, which now stands at the map's edge)
  float n = fbm(x * 0.02f + 1, z * 0.02f - 4, 2, 381) * 30;
  return sstep(behind, -4, 10) * (1 - sstep(side + std::max(0.0f, behind - 60) * 0.35f, 26 + n * 0.4f, 90 + n)) * (1 - sstep(behind + n, 120, 260));
}

float mesaLift(float x, float z) {
  float add = 0;
  for (const Mesa& M : MESAS) {
    float dx = x - M.x, dz = z - M.z;
    float d = hypot2(dx, dz);
    if (d > M.r + 48) continue;
    float a = std::atan2(dz, dx);
    float soft = 0;
    for (float ra : M.ramps) { float q = angDiff(a, ra) / M.rw; soft = std::max(soft, std::exp(-q * q)); }
    float edge = M.r + valueNoise(std::cos(a) * 2.6f + M.x, std::sin(a) * 2.6f + M.z, 91) * 3.5f;
    float w = 1.2f + soft * 42;
    float k = 1 - sstep(d, edge - w * 0.12f, edge + w * 0.88f);
    float top = M.h + valueNoise(x * 0.09f, z * 0.09f, 93) * 0.8f * k;
    add = std::max(add, top * k);
  }
  for (const Hollow& H : HOLLOWS) {
    float d = hypot2(x - H.x, z - H.z);
    if (d < H.r) add -= H.d * (1 - sstep(d, H.r * 0.25f, H.r));
  }
  return add;
}

float polyDist(const std::vector<P2>& pts, float x, float z, float& along) {
  float best = 1e9f, acc = 0;
  along = 0;
  for (size_t i = 1; i < pts.size(); i++) {
    float ax = pts[i - 1][0], az = pts[i - 1][1], vx = pts[i][0] - ax, vz = pts[i][1] - az;
    float L = hypot2(vx, vz), L2 = std::max(1e-6f, L * L);
    float t = clampf(((x - ax) * vx + (z - az) * vz) / L2, 0, 1);
    float d = hypot2(x - ax - vx * t, z - az - vz * t);
    if (d < best) { best = d; along = acc + L * t; }
    acc += L;
  }
  return best;
}

float featureLift(float x, float z, float r) {
  float add = 0;
  for (const Ridge& R : RIDGES) {
    float along;
    float d = polyDist(R.pts, x, z, along);
    if (d >= R.w) continue;
    float prof = 0.5f + 0.5f * std::cos(PI * d / R.w);
    float var = 0.7f + 0.3f * valueNoise(along * 0.035f, R.h, 61);
    float saddle = 1 - 0.55f * std::exp(-std::pow((along - 0.45f * 140) / 18.0f, 2.0f));
    add += R.h * prof * var * saddle;
  }
  for (const Tor& T : TORS) {
    float d = hypot2(x - T.x, z - T.z);
    if (d >= T.r * 1.6f) continue;
    float k = std::pow(std::max(0.0f, 1 - d / (T.r * 1.6f)), 1.4f);
    float crag = 0.82f + 0.18f * valueNoise(x * 0.5f, z * 0.5f, 67);
    add += T.h * k * crag;
  }
  float a = std::atan2(z, x);
  for (const Escarp& E : ESCARPS) {
    float rr = hypot2(x - E.x, z - E.z);
    float a0 = E.a0, a1 = E.a1;
    float mid = (a0 + a1) * 0.5f, half = (a1 - a0) * 0.5f;
    float da = std::fabs(angDiff(a, mid));
    float am = 1 - sstep(da, half - 0.12f, half + 0.12f);
    if (am <= 0) continue;
    float edge = E.radius + valueNoise(a * 9.0f, E.h, 71) * 6.0f;
    add += E.h * am * sstep(rr, edge - E.w, edge + E.w);
  }
  float zone = sstep(r, 70, 100) * (1 - sstep(r, 250, 290));
  if (zone > 0) {
    float g = ridged(x * 0.011f + 5, z * 0.011f - 9, 2, 77);
    add -= 6.0f * zone * sstep(g, 0.8f, 0.94f);
  }
  return add;
}

float terraceZone(float x, float z, float& step) {
  float best = 0;
  step = 1.6f;
  for (const Terrace& T : TERRACES) {
    float d = hypot2(x - T.x, z - T.z);
    float k = 1 - sstep(d, T.r * 0.6f, T.r);
    if (k > best) { best = k; step = T.step; }
  }
  return best;
}

void mountainLift(float x, float z, float r, float rv, float& u, float& m) {
  u = sstep(r, rv - 14, rv + 95);
  m = 0;
  if (u <= 0) return;
  float rn = ridged(x * 0.0085f + 3, z * 0.0085f - 7, 4, 9);
  float crag = ridged(x * 0.04f, z * 0.04f, 2, 21);
  float fine = ridged(x * 0.11f + 7, z * 0.11f - 3, 2, 37);
  m = std::pow(u, 1.4f) * (62 + 92 * rn) + u * u * crag * 13 + u * fine * 2.0f;
  m += sstep(r, rv + 80, CORE_HALF + 20) * 46;
  for (const Summit& s : SUMMITS) {
    float d = hypot2(x - s.x, z - s.z);
    if (d >= s.r * 1.3f) continue;
    float an = std::atan2(z - s.z, x - s.x);
    float sp = valueNoise(std::cos(an) * 2.1f + s.x * 0.1f, std::sin(an) * 2.1f + s.z * 0.1f, 55);
    float dd = d <= PLATEAU ? d : PLATEAU + (d - PLATEAU) * (1 + 0.32f * sp);
    float tt = clampf((dd - PLATEAU) / (s.r - PLATEAU), 0, 1);
    float k = 1 - std::pow(tt, 0.85f) * (1.15f - 0.15f * tt);
    float ph = s.h * std::pow(std::max(0.0f, k), 1.15f) + (d > PLATEAU + 4 ? (crag * 22 + fine * 4) * k * (1 - k) * 4 * sstep(d, PLATEAU + 4, PLATEAU + 14) : 0);
    float w = 1 - sstep(d, s.r * 0.45f, s.r * 1.3f);
    m = lerpf(m, std::max(ph, m * 0.62f), w);
  }
}


// ---------------------------------------------------------------------------------------------------------------
// Outer lands. Beyond the first valley's mountain wall the ground drops into a ring of new country, each part with
// its own lie of the land: a conifer vale along the river, benched crags, a snowbound birch upland, a low fern
// forest and open flower meadows. Nothing here touches the ground inside r < 640, so old saves load unchanged.
const float BIOME_ANG[B_COUNT] = {1.58f, 0.52f, -1.12f, 3.36f, 2.42f};
const float BIOME_HALF[B_COUNT] = {0.52f, 0.56f, 1.10f, 0.62f, 0.34f};
void rawBiome(float x, float z, float* w) {
  float r = hypot2(x, z);
  float a = std::atan2(z, x) + fbm(x * 0.0016f + 3, z * 0.0016f - 5, 2, 311) * 0.2f + (r - 600.0f) * 0.0004f;
  float sum = 0;
  for (int i = 0; i < B_COUNT; i++) {
    float d = std::fabs(angDiff(a, BIOME_ANG[i]));
    w[i] = 1 - sstep(d, BIOME_HALF[i] - 0.14f, BIOME_HALF[i] + 0.14f);
    sum += w[i];
  }
  if (sum < 1e-4f) { w[B_VALE] = 1; sum = 1; }
  for (int i = 0; i < B_COUNT; i++) w[i] /= sum;
}
float outerHeight(float x, float z, float r) {
  float w[B_COUNT];
  rawBiome(x, z, w);
  float broad = fbm(x * 0.0038f + 3, z * 0.0038f - 8, 3, 321) * 0.5f + 0.5f;   // 250 m swells
  float roll = fbm(x * 0.0062f - 2.3f, z * 0.0062f + 4.7f, 3, 324) * 0.5f + 0.5f;
  float knob = ridged(x * 0.017f + 6, z * 0.017f - 1, 2, 325);
  float mid = fbm(x * 0.011f - 5, z * 0.011f + 2, 3, 322);
  float fine = fbm(x * 0.045f + 1, z * 0.045f + 6, 2, 323);
  float h = 0;
  if (w[B_VALE] > 0)                                                                                // wooded valley floor between low forested hills
    h += w[B_VALE] * (3 + roll * roll * 30 + broad * 9 + knob * 6 + mid * 2.6f + fine * 0.9f);
  if (w[B_CRAG] > 0) {                                                                              // rock benches, ledges and tors
    float c = 20 + broad * 26 + roll * 16 + ridged(x * 0.009f + 2, z * 0.009f - 4, 3, 331) * 20;
    const float st = 7.5f;
    float q = c / st, fl = std::floor(q), fr = q - fl;
    c = (fl + sstep(fr, 0.58f, 1.0f)) * st + mid * 1.8f + fine * 0.8f;
    float tor = sstep(valueNoise(x * 0.028f + 3, z * 0.028f - 8, 332), 0.62f, 0.86f);
    c += tor * (5 + 6 * knob);
    h += w[B_CRAG] * c;
  }
  if (w[B_SNOW] > 0)                                                                                // high rolling plateau, wind-laid drifts
    h += w[B_SNOW] * (44 + roll * roll * 24 + broad * 12 + knob * 4 + mid * 2.4f + fbm(x * 0.03f, z * 0.07f, 2, 335) * 1.1f);
  if (w[B_FERN] > 0) {                                                                              // low wet basin: hummocks, sinks, old stream beds
    float sink = sstep(valueNoise(x * 0.02f + 4, z * 0.02f - 9, 342), 0.3f, 0.8f);
    float gully = ridged(x * 0.012f - 7, z * 0.012f + 3, 2, 343);
    h += w[B_FERN] * std::max(0.7f, 3 + roll * roll * 14 + broad * 5 + mid * 2.4f + ridged(x * 0.03f, z * 0.03f, 2, 341) * 2.6f - sink * 2.6f - sstep(gully, 0.78f, 0.95f) * 3.0f);
  }
  if (w[B_MEADOW] > 0) {                                                                            // big smooth grass domes
    float rl = fbm(x * 0.0055f + 8, z * 0.0055f - 3, 2, 351) * 0.5f + 0.5f;
    h += w[B_MEADOW] * (10 + rl * rl * 40 + roll * 8 + mid * 1.4f + fine * 0.3f);
  }
  return h;
}

// passes cut through the old wall: a narrow floor along a line, blended into the slopes on either side
struct Pass { std::vector<P2> pts; std::vector<float> h; float w, blend; std::vector<float> cum; };
std::vector<Pass> PASSES = {
  {{{{330, 29}}, {{400, 27}}, {{470, 31}}, {{540, 46}}, {{610, 40}}, {{690, 22}}, {{770, 26}}, {{850, 52}}}, {18, 27, 34, 38, 37, 34, 32, 31}, 13, 32, {}},          // east gap
  {{{{-104, -400}}, {{-112, -440}}, {{-138, -490}}, {{-172, -560}}, {{-190, -640}}, {{-232, -720}}, {{-262, -800}}, {{-258, -860}}}, {14, 22, 34, 44, 50, 54, 55, 55}, 13, 32, {}},   // north-west col
};
float passBlend(float x, float z, float& target) {
  float best = 0;
  for (Pass& P : PASSES) {
    float along;
    float d = polyDist(P.pts, x, z, along);
    if (d >= P.w + 120) continue;
    float len = P.cum.back();
    float open = sstep(along, 140.0f, 300.0f);                                   // tight between the trail peaks, opening out beyond them
    d = std::max(0.0f, d + fbm(x * 0.022f + 4, z * 0.022f - 1, 2, 373) * (5 + 9 * open));   // ragged walls, not ruled lines
    float blend = P.blend + 60 * open;
    float k = (1 - sstep(d, P.w, P.w + blend)) * sstep(along, 0.0f, 70.0f) * (1 - sstep(along, len - 90.0f, len));
    if (k <= best) continue;
    size_t i = 1;
    while (i + 1 < P.cum.size() && P.cum[i] < along) i++;
    float t = clampf((along - P.cum[i - 1]) / std::max(1e-3f, P.cum[i] - P.cum[i - 1]), 0, 1);
    target = lerpf(P.h[i - 1], P.h[i], t) + fbm(x * 0.03f + 2, z * 0.03f - 6, 2, 371) * 1.4f + sstep(d, P.w * 0.4f, P.w + blend) * (5.0f + 14 * open);
    best = k;
  }
  return best;
}
// the river's own gorge through the south wall, widened enough to walk beside the water
float southGate(float x, float z, float r, float& target) {
  if (z < 430 || r > 820) return 0;
  RiverHit q = riverQuery(x, z);
  if (q.d > 95) return 0;
  target = q.wy + 1.3f + std::max(0.0f, q.d - q.hw) * 0.09f + fbm(x * 0.04f - 3, z * 0.04f + 5, 2, 372) * 0.8f;
  return (1 - sstep(q.d, 40.0f, 95.0f)) * sstep(z, 430.0f, 500.0f) * (1 - sstep(r, 740.0f, 820.0f));
}


// ragged river banks: small inlets, gravel points and undercut bays instead of parallel curves
// (kept off the bridge and ford sites, where structures sit on the banks)
float bankNoise(float x, float z) {
  float k = sstep(hypot2(x - BRIDGE_SITE[0], z - BRIDGE_SITE[1]), 18, 40) * sstep(hypot2(x - FORD_SITE[0], z - FORD_SITE[1]), 14, 34);
  if (k <= 0) return 0;
  return k * (fbm(x * 0.06f + 2.3f, z * 0.06f - 4.1f, 2, 201) * 3.0f + (valueNoise(x * 0.22f, z * 0.22f, 203) - 0.5f) * 1.6f);
}
float applyWater(float x, float z, float h) {
  RiverHit q = riverQuery(x, z);
  if (q.d < q.hw + RIVER_REACH) {
    float d = std::max(0.0f, q.d + clampf(bankNoise(x, z), -0.45f * q.hw, 0.3f * q.hw));  // narrow streams keep their water
    float t = sstep(d, q.hw + 1.5f, q.hw + 34);
    float bank = q.wy + 0.5f + std::max(0.0f, d - q.hw) * 0.05f;
    if (h > bank) h = bank + (h - bank) * (0.1f + 0.9f * t);
    if (d > q.hw + 0.8f && h < q.wy + 0.35f) h = lerpf(q.wy + 0.35f, h, sstep(d, q.hw + 10, q.hw + 30));
    float u = clampf(d / std::max(0.5f, q.hw), 0, 1);
    float bed = q.wy - q.depth * (1 - u * u) - 0.06f;
    bed += valueNoise(x * 0.6f, z * 0.6f, 83) * 0.08f * (0.3f + q.flow);
    float k = 1 - sstep(d, q.hw - 0.4f, q.hw + 2.6f);
    h = lerpf(h, std::min(h, bed + std::max(0.0f, d - q.hw) * 0.35f), k);
  }
  for (const Lake& L : LAKES) {
    float d = lakeDist(L, x, z);
    if (d > L.r + 30) continue;
    float t = sstep(d, L.r + 2, L.r + 28);
    float bank = L.level + 0.45f;
    if (h > bank) h = bank + (h - bank) * (0.18f + 0.82f * t);
    if (d >= L.r && h < L.level + 0.35f) h = lerpf(L.level + 0.35f, h, sstep(d, L.r + 6, L.r + 24));
    if (d < L.r + 1.5f) {
      float u = clampf(d / L.r, 0, 1);
      float bed = L.level - L.depth * (1 - u * u) - 0.15f;
      h = lerpf(h, std::min(h, bed), 1 - sstep(d, L.r - 2, L.r + 1.5f));
    }
  }
  return h;
}

// where the cliff bands are cut (0..1): real slope steeper than ~37 degrees, away from the village
float cliffZone(float x, float z) {
  if (!RM.ok) return 0;
  float e = 8.0f, gx = demAt(x + e, z) - demAt(x - e, z), gz = demAt(x, z + e) - demAt(x, z - e);
  return sstep(hypot2(gx, gz) / (2 * e), 0.38f, 0.56f) * sstep(hypot2(x, z), 200.0f, 300.0f);
}

float naturalHeightReal(float x, float z) {
  float r = hypot2(x, z);
  float h = demAt(x, z);
  // the DEM is 30 m: add what it cannot see. Swells, knolls and hollows (as on the old valley floor) everywhere, and
  // rock ribs and gullies on the steep faces, scaled by how steep the real slope is there
  float e = 8.0f, gx = demAt(x + e, z) - demAt(x - e, z), gz = demAt(x, z + e) - demAt(x, z - e);
  float sl = hypot2(gx, gz) / (2 * e);
  float swell = fbm(x * 0.026f + 5.3f, z * 0.026f - 3.1f, 3, 91) * 3.0f;
  float knoll = ridged(x * 0.045f - 2.2f, z * 0.045f + 6.4f, 2, 92) * 1.6f - 0.8f;
  float hollow = -sstep(valueNoise(x * 0.055f + 9.1f, z * 0.055f - 1.7f, 93), 0.62f, 0.9f) * 1.5f;
  float rib = (ridged(x * 0.018f + 1.7f, z * 0.018f - 4.2f, 3, 94) - 0.5f) * 9.0f * sstep(sl, 0.25f, 0.6f);
  float fine = fbm(x * 0.05f + 17, z * 0.05f - 9, 2, 3) * 1.2f + valueNoise(x * 0.12f, z * 0.12f, 41) * 0.4f;
  float wild = sstep(r, SETTLEMENT_RADIUS + 6, SETTLEMENT_RADIUS + 45);
  h += (swell + knoll + hollow) * wild + rib + fine;
  // v1.3.31 cliff bands: where the real slope is steep (> ~37 degrees real) the face breaks into rock benches and 6-12 m
  // walls you cannot walk up. The wall line wanders (phase noise), so it opens into ramps here and there: the way up
  // is the trail, a gully, or a gap you find. Gentle ground (valley floor, meadows, the village) is left alone.
  float ck = sstep(sl, 0.38f, 0.56f) * sstep(r, 200.0f, 300.0f);
  if (ck > 0) {
    // (v1.3.31b: wider, jagged, slightly leaning walls and benches that keep some of the slope; the first cut read as
    // stacked boxes)
    float step = 7.0f + 7.0f * valueNoise(x * 0.008f + 2.1f, z * 0.008f - 6.3f, 97);
    float ph = fbm(x * 0.012f - 3.3f, z * 0.012f + 8.8f, 2, 98) * 0.9f + fbm(x * 0.05f + 1.1f, z * 0.05f - 2.7f, 2, 99) * 0.22f;
    float q = h / step + ph, fl = std::floor(q), fr = q - fl;
    float stepped = (fl + sstep(fr, 0.56f, 0.88f) - ph) * step;
    float face = sstep(fr, 0.48f, 0.6f) * (1 - sstep(fr, 0.88f, 0.96f));   // on the wall itself: knobbly rock
    stepped += (valueNoise(x * 0.35f, z * 0.35f, 101) - 0.5f) * 1.4f * face + (ridged(x * 0.09f, z * 0.09f, 2, 102) - 0.5f) * 1.6f * face;
    h = lerpf(h, stepped, ck);
  }
  float cm = cliffMask(x, z);   // the falls: a bluff behind the river head
  if (cm > 0) {
    float side = std::fabs((x - RIVER.head[0]) * -FALL_DIR[1] + (z - RIVER.head[1]) * FALL_DIR[0]);
    h += cm * CLIFF_HEIGHT - (1 - sstep(side, 3, 6)) * cm * 1.6f;
  }
  // v1.3.34 the temple tops: each summit stands on a crag. Within 55 m the ground is raised to a crown just under the
  // temple, and a 6 m ring round it is cut to 18 m below the temple, so a wall at least ~15 m high rings every summit.
  // The temple trail's carving cuts the only way through (players reached some temples straight up the slope)
  for (const Summit& sm : SUMMITS) {
    float d = hypot2(x - sm.x, z - sm.z);
    if (d > 70) continue;
    const float R = 55;
    float jag = (valueNoise(std::atan2(z - sm.z, x - sm.x) * 4.0f + sm.x * 0.01f, 3.3f, 223) - 0.5f) * 6.0f;   // the rim wanders
    float Rj = R + jag;
    if (d < Rj) h = std::max(h, sm.h - 1.0f - d * 0.03f + (valueNoise(x * 0.15f, z * 0.15f, 224) - 0.5f) * 1.0f * sstep(d, 25.0f, 50.0f));
    else if (d < Rj + 6.0f) h = std::min(h, sm.h - 18.0f - (valueNoise(x * 0.2f, z * 0.2f, 225)) * 2.0f);
  }
  for (auto& q : RM.pois) {   // level ground for the old hamlets and the shepherds' camps
    float R = q.kind == "hamlet" ? 26.0f : q.kind == "thach" ? 14.0f : 0.0f;
    if (R <= 0) continue;
    float d = hypot2(x - q.x, z - q.z);
    if (d < R) h = lerpf(h, q.y0, 1 - sstep(d, R * 0.55f, R));
  }
  {  // room to grow round the settlement (as v1.1.17): relief squeezed to a fifth within ~130 m, back to wild by ~260 m
    float gk = 1 - sstep(r, 130.0f, 260.0f);
    if (gk > 0) {
      float gentle = 0.1f + (h - 0.1f) * 0.2f + (valueNoise(x * 0.025f, z * 0.025f, 91) - 0.5f) * 1.6f * sstep(r, SETTLEMENT_RADIUS + 4, SETTLEMENT_RADIUS + 30);
      h = lerpf(h, gentle, gk * gk * (3 - 2 * gk));
    }
  }
  h = lerpf(h, 0.1f, 1 - sstep(r, SETTLEMENT_RADIUS, SETTLEMENT_RADIUS + 22));
  {  // side streams: a gully with steep banks, cut down to the water
    float swy = 0, shw = 1.5f, sd = streamDist(x, z, &swy, &shw);
    if (sd < shw + STREAM_REACH) {
      float bank = swy + 0.35f + std::max(0.0f, sd - shw) * 0.85f;   // ~40 degree banks
      float u = clampf(sd / std::max(0.4f, shw), 0, 1);
      float bed = swy - 0.4f * (1 - u * u) - 0.12f;
      float cut = sd < shw ? bed : bank;
      h = lerpf(h, std::min(h, cut), 1 - sstep(sd, shw + STREAM_REACH * 0.6f, shw + STREAM_REACH));
    }
  }
  return applyWater(x, z, h);
}

float naturalHeight(float x, float z) {
  if (RM.ok) return naturalHeightReal(x, z);
  float r = hypot2(x, z);
  float rv = valleyRadius(x, z);
  float u, m;
  mountainLift(x, z, r - WARP, rv, u, m);
  float h = (fbm(x * 0.011f, z * 0.011f, 3, 1) * 0.5f + 0.5f) * 5 + fbm(x * 0.05f + 17, z * 0.05f - 9, 2, 3) * 1.6f + valueNoise(x * 0.12f, z * 0.12f, 41) * 0.45f;
  float hills = sstep(r, SETTLEMENT_RADIUS + 14, SETTLEMENT_RADIUS + 80) * (1 - u);
  if (hills > 0) {
    float roll = fbm(x * 0.0052f + 3.1f, z * 0.0052f - 5.3f, 3, 5) * 0.5f + 0.5f;
    float knob = ridged(x * 0.016f + 1, z * 0.016f - 2, 2, 33);
    float swell = fbm(x * 0.0021f - 7.7f, z * 0.0021f + 2.2f, 2, 13) * 0.5f + 0.5f;
    float dune = fbm(x * 0.013f - 4.4f, z * 0.013f + 8.1f, 2, 71);
    float hill = roll * roll * 42 + knob * 10 + swell * swell * 22 + dune * 5.5f;
    float step;
    float tz = terraceZone(x, z, step);
    if (tz > 0) {
      float q = hill / step, fl = std::floor(q), fr = q - fl;
      float stepped = (fl + sstep(fr, 0.72f, 1.0f)) * step;
      hill = lerpf(hill, stepped, tz);
    }
    h += hills * hill;
  }
  h += (mesaLift(x, z) + featureLift(x, z, r)) * (1 - u) + m;
  {
    // rolling ground: low swells, knolls and hollows across the whole valley floor, like a real forest floor
    // (trails, roads, river, lakes, the village and summit plateaus are flattened back afterwards in baseHeight)
    float roll = sstep(r, SETTLEMENT_RADIUS + 6, SETTLEMENT_RADIUS + 45) * (1 - u) * (1 - cliffMask(x, z));
    if (roll > 0) {
      float swell = fbm(x * 0.026f + 5.3f, z * 0.026f - 3.1f, 3, 91) * 3.4f;                // 25-40 m swells, +-3 m
      float knoll = ridged(x * 0.045f - 2.2f, z * 0.045f + 6.4f, 2, 92) * 1.6f - 0.8f;     // rounded knolls and saddles
      float hollow = valueNoise(x * 0.055f + 9.1f, z * 0.055f - 1.7f, 93);
      hollow = -sstep(hollow, 0.62f, 0.9f) * 1.5f;                                          // scattered shallow hollows
      h += roll * (swell + knoll + hollow);
    }
  }
  {  // v1.1.17: room to grow: out to ~130 m round the settlement the land is eased into gentle rolling ground (the
     // natural relief squeezed to a fifth, plus soft swells under 1 m), blending back to the wild slopes by ~260 m (a long blend: a short one made a steep ramp).
     // The river cliff, rivers and paths are still cut into it afterwards.
    float rr = hypot2(x, z);
    float gk = 1 - sstep(rr, 130.0f, 260.0f);
    if (gk > 0) {
      float gentle = 0.1f + (h - 0.1f) * 0.2f + (valueNoise(x * 0.025f, z * 0.025f, 91) - 0.5f) * 1.6f * sstep(rr, SETTLEMENT_RADIUS + 4, SETTLEMENT_RADIUS + 30);
      h = lerpf(h, gentle, gk * gk * (3 - 2 * gk));
    }
  }
  float cm = cliffMask(x, z);
  if (cm > 0) {
    const P2& hd = RIVER.head;
    float side = std::fabs(x - hd[0]);
    float notch = 1 - sstep(side, 3, 6);
    h += cm * CLIFF_HEIGHT - notch * cm * 1.6f;
  }
  {
    float ow = sstep(r - rv, 10.0f, 100.0f);
    if (ow > 0) h = lerpf(h, outerHeight(x, z, r) * (1 - u) + m, ow);
  }
  h = lerpf(h, 0.1f, 1 - sstep(r, SETTLEMENT_RADIUS, SETTLEMENT_RADIUS + 22));
  h = applyWater(x, z, h);
  return h;
}

P2 trailhead(const Summit& s) {
  if (RM.ok) { float d = hypot2(s.x, s.z); return {s.x - s.x / d * 99.0f, s.z - s.z / d * 99.0f}; }   // matches build_map.py
  float a = std::atan2(-s.z, -s.x);
  float d = hypot2(s.x, s.z) - (valleyRadius(s.x, s.z) - 6 + WARP);
  return {s.x + std::cos(a) * d, s.z + std::sin(a) * d};
}

void routePointRaw(const std::vector<P2>& pts, const std::vector<float>& cum, float s, float& x, float& z, float& dx, float& dz) {
  size_t lo = 1, hi = cum.size() - 1;
  while (lo < hi) { size_t mid = (lo + hi) >> 1; if (cum[mid] < s) lo = mid + 1; else hi = mid; }
  size_t seg = std::max<size_t>(1, lo);
  float L = cum[seg] - cum[seg - 1];
  if (L <= 0) L = 1;
  float t = clampf((s - cum[seg - 1]) / L, 0, 1);
  float ax = pts[seg - 1][0], az = pts[seg - 1][1], bx = pts[seg][0], bz = pts[seg][1];
  x = ax + (bx - ax) * t;
  z = az + (bz - az) * t;
  dx = (bx - ax) / L;
  dz = (bz - az) / L;
}

float featLen(const FeatSpec& f) {
  if (f.kind == FeatKind::Stairs) return f.n * STAIR_TREAD + 1.2f;
  if (f.kind == FeatKind::Gap) return LIP * 2 + f.w;
  return LIP * 2 + f.n * PILLAR + (f.n + 1) * f.w;
}

float headingSpread(const std::vector<P2>& pts, const std::vector<float>& cum, float s0, float s1) {
  float x, z, dx0, dz0, dx, dz;
  routePointRaw(pts, cum, s0, x, z, dx0, dz0);
  float worst = 0;
  for (float s = s0; s <= s1; s += 1.5f) {
    routePointRaw(pts, cum, s, x, z, dx, dz);
    worst = std::max(worst, std::fabs(std::atan2(dx * dz0 - dz * dx0, dx * dx0 + dz * dz0)));
  }
  return worst;
}

float clearance(const std::vector<P2>& pts, const std::vector<float>& cum, float s0, float s1) {
  float best = 1e9f;
  for (float s = s0; s <= s1; s += 2) {
    float x, z, dx, dz;
    routePointRaw(pts, cum, s, x, z, dx, dz);
    for (size_t i = 0; i < pts.size(); i++) {
      if (cum[i] > s0 - 16 && cum[i] < s1 + 16) continue;
      best = std::min(best, hypot2(pts[i][0] - x, pts[i][1] - z));
    }
  }
  return best;
}

std::vector<Feat> placeFeats(const std::vector<P2>& pts, const std::vector<float>& cum, float len, const std::vector<FeatSpec>& specs) {
  std::vector<Feat> feats;
  float next = 10;
  for (const FeatSpec& f : specs) {
    float L = featLen(f);
    float start = std::max(next, f.at * len);
    float best = start, bestV = 9;
    for (float s0 = start; s0 < start + len * 0.3f && s0 + L < len - 12; s0 += 1) {
      float v = headingSpread(pts, cum, std::max(0.0f, s0 - 6), std::min(len, s0 + L + 6)) + (f.kind != FeatKind::Stairs && clearance(pts, cum, s0, s0 + L) < 8.5f ? 5 : 0);
      if (v < bestV - 0.02f) { bestV = v; best = s0; }
      if (v < 0.3f) break;
    }
    if (best + L >= len - 12 || bestV > (f.kind == FeatKind::Stairs ? 0.9f : 0.62f)) continue;
    float rise = f.kind == FeatKind::Stairs ? f.n * STAIR_RISER : f.kind == FeatKind::Pillars ? (f.n + 1) * f.pr : 0;
    feats.push_back({f.kind, best, L, rise, f.n, f.w, f.pr});
    next = best + L + 7;
  }
  return feats;
}

Road makeRoad(const std::vector<P2>& ctrl, bool anchorEnd) {
  Road R;
  R.pts = catmull(ctrl, 3);
  R.cum = cumulative(R.pts);
  size_t n = R.pts.size();
  std::vector<float> nat(n);
  for (size_t i = 0; i < n; i++) nat[i] = naturalHeight(R.pts[i][0], R.pts[i][1]);
  std::vector<float> hs = nat;
  for (int pass = 0; pass < 3; pass++) {
    std::vector<float> nx = hs;
    for (size_t i = 1; i + 1 < n; i++) {
      float s = 0;
      int c = 0;
      for (int k = -4; k <= 4; k++) {
        long j = (long)i + k;
        if (j >= 0 && j < (long)n) { s += hs[(size_t)j]; c++; }
      }
      nx[i] = s / c;
    }
    hs = nx;
  }
  size_t last = anchorEnd ? n - 1 : n;
  for (size_t i = 0; i < n; i++) {
    float k = std::min(1.0f, std::min((float)i / 5.0f, anchorEnd ? (float)(n - 1 - i) / 5.0f : 1.0f));
    hs[i] = lerpf(nat[i], hs[i], k);
  }
  for (size_t i = 1; i < last; i++) hs[i] = std::min(hs[i], hs[i - 1] + 0.3f * (R.cum[i] - R.cum[i - 1]));
  for (size_t i = n - 1; i-- > 1;) hs[i] = std::min(hs[i], hs[i + 1] + 0.3f * (R.cum[i + 1] - R.cum[i]));
  for (size_t i = 0; i < n; i++) {
    RiverHit q = riverQuery(R.pts[i][0], R.pts[i][1]);
    float floor = -0.9f;
    if (q.d < q.hw + 40) floor = q.d < q.hw + 1.5f ? q.wy - q.depth * 0.6f : q.wy + 0.3f;
    hs[i] = std::max(hs[i], floor);
  }
  R.hs = hs;
  R.minX = R.minZ = 1e9f;
  R.maxX = R.maxZ = -1e9f;
  for (auto& p : R.pts) {
    R.minX = std::min(R.minX, p[0]); R.maxX = std::max(R.maxX, p[0]);
    R.minZ = std::min(R.minZ, p[1]); R.maxZ = std::max(R.maxZ, p[1]);
  }
  return R;
}

Route makeRoute(int peak, const std::vector<P2>& ctrl, std::vector<FeatSpec> specs, float target) {
  if (RM.ok) {   // v1.3.31 real map: the cliff bands are the obstacle; the trails keep their rock stairs, not the jump puzzles
    std::vector<FeatSpec> st;
    for (auto& f : specs) if (f.kind == FeatKind::Stairs) st.push_back(f);
    specs = st;
  }
  const Summit& s = SUMMITS[peak];
  float a0 = std::atan2(-s.z, -s.x);
  P2 head = trailhead(s);
  float D0 = hypot2(head[0] - s.x, head[1] - s.z);
  std::vector<P2> wpts;
  for (size_t i = 0; i < ctrl.size(); i++) {
    if (i == 0) { wpts.push_back(head); continue; }
    float th = ctrl[i][0], d = std::min(ctrl[i][1], D0);
    wpts.push_back({s.x + std::cos(a0 + th) * d, s.z + std::sin(a0 + th) * d});
  }
  Route R;
  R.name = s.name;
  R.peak = peak;
  R.pts = catmull(wpts, 2);
  R.cum = cumulative(R.pts);
  R.len = R.cum.back();
  R.top = R.len;
  for (size_t i = 0; i < R.pts.size(); i++) if (hypot2(R.pts[i][0] - s.x, R.pts[i][1] - s.z) <= PLATEAU + 5) { R.top = R.cum[i]; break; }
  const Road* end = nullptr;
  for (const Road& q : ROADS) if (hypot2(q.pts.back()[0] - head[0], q.pts.back()[1] - head[1]) < 1) end = &q;
  R.h0 = end ? end->hs.back() : naturalHeight(head[0], head[1]);
  R.g = 0;
  for (int it = 0; it < 160; it++) {
    R.feats = placeFeats(R.pts, R.cum, R.top, specs);
    float fl = 0, fr = 0;
    for (auto& f : R.feats) { fl += f.len; fr += f.rise; }
    R.g = (s.h - R.h0 - fr) / (R.top - fl);
    if (R.g <= target) break;
    std::vector<FeatSpec*> st;
    for (auto& f : specs) if (f.kind == FeatKind::Stairs && f.n < 12) st.push_back(&f);
    if (st.empty()) break;
    st[it % st.size()]->n += 1;
  }
  R.h1 = s.h;
  R.minX = R.minZ = 1e9f;
  R.maxX = R.maxZ = -1e9f;
  for (auto& p : R.pts) {
    R.minX = std::min(R.minX, p[0]); R.maxX = std::max(R.maxX, p[0]);
    R.minZ = std::min(R.minZ, p[1]); R.maxZ = std::max(R.maxZ, p[1]);
  }
  return R;
}

std::vector<P2> spiral(float turns, float side, float d1, int n) {
  std::vector<P2> out{{0, 99}};
  for (int i = 1; i <= n; i++) {
    float t = (float)i / n;
    out.push_back({side * t * PI * 2 * turns, lerpf(92, d1, std::pow(t, 0.8f))});
  }
  return out;
}

// winding ascent: uneven pace around the peak and in/out lobes so no two climbs feel alike
std::vector<P2> winding(float turns, float side, float d1, int n, float wob, float waves, float pace, float phase) {
  std::vector<P2> out{{0, 99}};
  float a = 0;
  for (int i = 1; i <= n; i++) {
    float t = (float)i / n;
    // pace modulates how fast it wraps around (long traverses, then tighter bends)
    float da = side * PI * 2 * turns / n * (1 + pace * std::sin(t * 9.0f + phase));
    a += da;
    float d = lerpf(92, d1, std::pow(t, 0.85f)) + wob * std::sin(t * waves * PI * 2 + phase) * (1 - t * 0.6f) * std::min(1.0f, t * 4);
    out.push_back({a, d});
  }
  return out;
}

std::vector<P2> zigzag(float start, float end, int legs, float width, float d0, float d1, float sign) {
  std::vector<P2> out;
  for (int i = 0; i < legs; i++) {
    float t = (float)i / (legs - 1);
    float d = lerpf(d0, d1, t);
    float side = (i % 2 ? -1.0f : 1.0f) * sign;
    float w = width * lerpf(1, 0.55f, t);
    float c = start * (1 - t) + end * t;
    out.push_back({side * w * 0.82f + c, d + 3.2f});
    out.push_back({side * w + c, d});
    out.push_back({side * w * 0.82f + c, d - 3.2f});
  }
  return out;
}

float carve(float x, float z, float h) {
  for (const Gap& G : GAPS) {
    float ox = x - G.x, oz = z - G.z;
    if (ox * ox + oz * oz > (G.hl + 12) * (G.hl + 12)) continue;
    float along = std::fabs(ox * G.dx + oz * G.dz), side = std::fabs(ox * G.dz - oz * G.dx);
    float m = (1 - sstep(along, G.hl, G.hl + 1.0f)) * (1 - sstep(side, 7.5f, 10.0f));
    if (m > 0) h = lerpf(h, std::min(h, G.base - CHASM + valueNoise(x * 0.5f, z * 0.5f, 7) * 1.5f), m);
  }
  return h;
}

float baseHeight(float x, float z) {
  float h = naturalHeight(x, z);
  PathHit q = pathQuery(x, z);
  if (q.td < ROUTE_REACH) {
    float cap = q.cap + std::max(0.0f, q.td - 7.0f) * 0.2f * (valueNoise(x * 0.05f, z * 0.05f, 79) - 0.5f);
    float x = h - cap;  // soft knee so the cut bank is a smooth curve, not a crease that zig-zags across the grid
    h = lerpf(h, cap + x * 0.08f, sstep(x, -10.0f, 16.0f) * (RM.ok ? 1 - sstep(q.td, 8.0f, 13.0f) : 1.0f));   // v1.3.34 real map: a narrow cut, so the switchbacks can't be short-cut across the cut banks
  }
  if (q.td < REACH) {
    // between two switchback legs ramp from one level to the other instead of leaving a wall at the midline
    float tgt = q.th;
    if (q.td2 < 40) tgt = lerpf(q.th, q.th2, 0.5f * sstep(q.td / (q.td + q.td2), 0.22f, 0.5f));
    float w = 1 - sstep(q.td, 6.5f, 14.5f);
    if (q.td2 < 40) w = std::max(w, 1 - sstep(q.td + q.td2, 24.0f, 34.0f));
    h = lerpf(h, tgt + valueNoise(x * 0.3f, z * 0.3f, 77) * 0.12f, w);
  }
  if (q.rd < REACH && q.rd < q.td) h = lerpf(h, q.rh, 1 - sstep(q.rd, 2.8f, 8.5f));
  if (q.td < 17) h = carve(x, z, h);
  float r = hypot2(x, z);
  h = lerpf(h, 0.1f, 1 - sstep(r, SETTLEMENT_RADIUS, SETTLEMENT_RADIUS + 22));
  if (q.rd < 4) h -= (1 - sstep(q.rd, 1.2f, 3.2f)) * 0.1f;
  {  // v0.9.93 forest floor relief: soft mounds and hollows under the trees (not on paths), and worn trails sunk
     // a little below their banks
    float fdn = forestDensity(x, z);
    if (fdn > 0.02f) h += (valueNoise(x * 0.09f, z * 0.09f, 55) * 0.35f + valueNoise(x * 0.18f, z * 0.18f, 56) * 0.1f) * fdn * sstep(q.td, 3.0f, 8.0f) * sstep(r, SETTLEMENT_RADIUS + 10, SETTLEMENT_RADIUS + 30);
    if (q.td < 3.2f && q.td < q.rd) h -= (1 - sstep(q.td, 0.9f, 2.8f)) * 0.16f;
  }
  RiverHit rq = riverQuery(x, z);
  float rqd = rq.d < 1e8f ? std::max(0.0f, rq.d + clampf(bankNoise(x, z), -0.45f * rq.hw, 0.3f * rq.hw)) : rq.d;
  // where a road of the outer lands crosses the river it fords it: a shallow bed and long gentle banks you can walk
  // up (the first map's roads cross on bridges and keep their banks)
  bool ford = q.rid >= CORE_ROADS && q.rd < 9;
  if (rqd < rq.hw + (ford ? 10 : 3)) {
    float u = clampf(rqd / std::max(0.5f, rq.hw), 0, 1);
    float bed = rq.wy - rq.depth * (1 - u * u) - 0.06f;
    if (ford) {   // the road has already ramped the ground down to the water: only keep a shallow bed under it
      float k = 1 - sstep(q.rd, 4.0f, 9.0f);
      bed = lerpf(bed, rq.wy - 0.35f, k);
      h = lerpf(h, std::min(h, bed), (1 - sstep(rqd, rq.hw - 0.5f, rq.hw + 2.5f)) * (1 - k * 0.7f));
    } else h = lerpf(h, std::min(h, bed), 1 - sstep(rqd, rq.hw - 0.5f, rq.hw + 2.5f));
  }
  for (const Lake& L : LAKES) {
    float d = lakeDist(L, x, z);
    if (d < L.r + 1) {
      float u = clampf(d / L.r, 0, 1);
      h = std::min(h, lerpf(L.level - L.depth * (1 - u * u) - 0.15f, h, sstep(d, L.r - 1.5f, L.r + 1)));
    }
  }
  for (const Summit& s : SUMMITS) {
    float d = hypot2(x - s.x, z - s.z);
    if (d < PLATEAU + 6) h = lerpf(h, s.h, 1 - sstep(d, PLATEAU - 1, PLATEAU + 6));
  }
  if (RM.ok && !STREAMS.empty()) {   // v1.3.32: the stream bed again, after the trails, the forest-floor mounds and the
    // settlement flattening (they had lifted or buried it): where a trail crosses, it dips into a shallow ford
    float swy = 0, shw = 1.5f, sd = streamDist(x, z, &swy, &shw);
    if (sd < shw + 4) {
      float u = clampf(sd / std::max(0.4f, shw), 0, 1);
      float bed = sd < shw ? swy - 0.32f * (1 - u * u) - 0.08f : swy + 0.25f + (sd - shw) * 0.8f;
      h = lerpf(h, std::min(h, bed), 1 - sstep(sd, shw + 1.5f, shw + 4.0f));
    }
  }
  {  // v1.3.39 map edge: instead of an invisible wall, the ground turns into a sheer, jagged rock face (~70 deg) that
     // rises 30 m inside the map's edge and keeps climbing, so it can't be walked up (the walk code refuses slopes
     // steeper than ~45 deg). The slope is what blocks you; the clamp at the edge stays only as a safety net.
    float e = std::max(std::fabs(x), std::fabs(z)), e0 = MAP_HALF - 30.0f;
    if (e > e0) {
      float u = e - e0;
      float jag = (valueNoise(x * 0.12f, z * 0.12f, 231) - 0.5f) * 4.0f + (valueNoise(x * 0.35f, z * 0.35f, 232) - 0.5f) * 1.6f;
      h += std::min(u, 3.0f) * 0.4f + std::max(0.0f, u - 3.0f) * 2.7f + jag * sstep(u, 2.0f, 12.0f);
    }
  }
  return std::max(RM.ok ? -80.0f : -6.0f, h);
}

void parallelFor(int n, const std::function<void(int, int)>& fn) {
  unsigned hc = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
  if (hc <= 1 || n < 64) { fn(0, n); return; }
  std::vector<std::thread> th;
  int chunk = (n + (int)hc - 1) / (int)hc;
  for (unsigned t = 0; t < hc; t++) {
    int a = (int)t * chunk, b = std::min(n, a + chunk);
    if (a >= b) break;
    th.emplace_back(fn, a, b);
  }
  for (auto& t : th) t.join();
}

}  // namespace

float outerWeight(float x, float z) { return RM.ok ? 0.0f : sstep(hypot2(x, z) - valleyRadius(x, z), 10.0f, 100.0f); }
void biomeWeights(float x, float z, float* w) {
  float ow = outerWeight(x, z);
  if (ow <= 0) { for (int i = 0; i < B_COUNT; i++) w[i] = 0; return; }
  rawBiome(x, z, w);
  for (int i = 0; i < B_COUNT; i++) w[i] *= ow;
}

float naturalHeightAt(float x, float z) { return naturalHeight(x, z); }
float terrainHeightRaw(float x, float z) { return baseHeight(x, z); }

static PathHit pathQueryN(float x, float z, int maxRoad);
PathHit pathQuery(float x, float z) { return pathQueryN(x, z, 1 << 30); }
float corePathDistance(float x, float z) { return pathQueryN(x, z, CORE_ROADS).rd; }
static PathHit pathQueryN(float x, float z, int maxRoad) {
  PathHit Q;
  int32_t a, b;
  if (!g_pathIndex.cell(x, z, a, b)) return Q;
  float cd[48], ch[48], cs[48];
  int ci[48];
  float s1 = 0;
  int r1 = -1;
  int nc = 0;
  for (int32_t n = a; n < b; n++) {
    const PathSeg& S = g_pathSegs[g_pathIndex.items[n]];
    const std::vector<P2>& P = S.kind ? ROUTES[S.id].pts : ROADS[S.id].pts;
    float ax = P[S.i - 1][0], az = P[S.i - 1][1], bx = P[S.i][0], bz = P[S.i][1];
    float vx = bx - ax, vz = bz - az;
    float L2 = vx * vx + vz * vz;
    if (L2 < 1e-6f) L2 = 1;
    float t = clampf(((x - ax) * vx + (z - az) * vz) / L2, 0, 1);
    float d = hypot2(x - ax - vx * t, z - az - vz * t);
    if (S.kind) {
      if (d < 40) {
        const Route& r = ROUTES[S.id];
        float sa = r.cum[S.i - 1] + std::sqrt(L2) * t;
        float th = routeHeightAt(r, sa);
        if (d < Q.td) { Q.td = d; Q.th = th; s1 = sa; r1 = S.id; }
        Q.cap = std::min(Q.cap, th + 1.2f + std::max(0.0f, d - 7.0f) * 1.05f);  // lower envelope: no ridge left between switchbacks
        if (nc < 48) { cd[nc] = d; ch[nc] = th; cs[nc] = sa; ci[nc] = S.id; nc++; }
      }
    } else if (d < Q.rd && (int)S.id < maxRoad) {
      const Road& r = ROADS[S.id];
      Q.rd = d;
      Q.rid = (int)S.id;
      Q.rh = r.hs[S.i - 1] + (r.hs[S.i] - r.hs[S.i - 1]) * t;
    }
  }
  for (int i = 0; i < nc; i++)
    if ((ci[i] != r1 || std::fabs(cs[i] - s1) > 45.0f) && std::fabs(ch[i] - Q.th) > 0.8f && cd[i] < Q.td2) { Q.td2 = cd[i]; Q.th2 = ch[i]; }
  return Q;
}

float pathDistance(float x, float z) { return pathQuery(x, z).rd; }
float nearRoute(float x, float z) { return pathQuery(x, z).td; }
float pathMask(float x, float z) { return 1 - sstep(pathDistance(x, z), 2.2f, 3.6f); }

float routeHeightAt(const Route& r, float s) {
  s = std::min(s, r.top);
  float flat = 0, extra = 0;
  for (const Feat& f : r.feats) {
    if (s <= f.s) break;
    flat += std::min(f.len, s - f.s);
    if (f.kind == FeatKind::Stairs) extra += clampf((s - f.s - 0.6f) / (f.len - 0.6f), 0.0f, 1.0f) * (f.rise - 0.35f) + sstep(s, f.s + f.len - 0.4f, f.s + f.len) * 0.35f;  // ramp under the steps: no cliff for the terrain to overshoot
    else if (s >= f.s + f.len - LIP) extra += f.rise;
  }
  return r.h0 + r.g * (s - flat) + extra;
}

void routePoint(const Route& r, float s, float& x, float& z, float& dx, float& dz) { routePointRaw(r.pts, r.cum, s, x, z, dx, dz); }

// a point at angle a, `past` metres beyond the old valley's edge
P2 outerPoint(float a, float past) {
  float c = std::cos(a), sn = std::sin(a);
  if (RM.ok) { float r = std::min(760.0f, 380.0f + past * 1.6f); float k = std::max(std::fabs(c), std::fabs(sn)); r = std::min(r, 790.0f / std::max(k, 0.7071f)); return {c * r, sn * r}; }
  float r = valleyRadius(c * 260, sn * 260) + past;
  return {c * r, sn * r};
}

void generate() {
  NORTH = std::atan2(-440.0f, -40.0f);
  static const bool realOk = loadRealMap();
  (void)realOk;
  for (Pass& P : PASSES) P.cum = cumulative(P.pts);
  buildRiver();
  SUMMITS.clear();
  if (RM.ok) for (auto& m : RM.summits) SUMMITS.push_back({m.name, m.x, m.z, demAt(m.x, m.z), 140});
  else
  for (auto& P : PEAKS) {
    float cx = std::cos(P.a), cz = std::sin(P.a);
    float rr = std::min(MAP_HALF - 70, valleyRadius(cx * 260, cz * 260) + 110 + WARP);
    SUMMITS.push_back({P.name, cx * rr, cz * rr, P.h, P.r});
  }
  std::vector<P2> TH;
  for (auto& s : SUMMITS) TH.push_back(trailhead(s));
  P2 FORK{90, 4}, WFORK{-132, 24};
  struct RD { std::vector<P2> c; bool anchor; };
  std::vector<RD> defs = {
    {{{{13, 2}}, {{45, 6}}, FORK}, true},
    {{FORK, {{115, -14}}, {{140, -40}}, {{166, -62}}, {{200, -80}}, {{234, -96}}, TH[0]}, false},
    {{FORK, {{122, 18}}, {{150, 42}}, {{178, 82}}, {{205, 122}}, TH[1]}, false},
    {{{{2, -14}}, {{8, -50}}, {{20, -100}}, {{30, -150}}, {{18, -200}}, {{0, -255}}, {{-10, -310}}, {{-14, -370}}, {{-6, -412}}}, false},
    {{{{30, -150}}, {{2, -142}}, FORD_SITE, {{-80, -150}}, {{-128, -176}}, {{-172, -204}}, TH[4]}, false},
    {{{{-13, 3}}, BRIDGE_SITE, {{-72, 16}}, WFORK}, true},
    {{WFORK, {{-150, 70}}, {{-186, 120}}, {{-216, 162}}, TH[2]}, false},
    {{WFORK, {{-166, 0}}, {{-206, -36}}, {{-250, -70}}, TH[3]}, false},
    {{{{3, 15}}, {{12, 60}}, {{8, 120}}, {{6, 190}}, {{12, 260}}, {{6, 330}}, {{22, 400}}, {{14, 470}}}, false},
  };
  // roads out of the valley and around the outer lands (appended after the first map's nine)
  {
    // gates on the ring road, which runs ~130 m beyond the old valley's edge all the way round
    const float aS = 1.42f, aE = 0.06f, aN = -1.88f;   // south gate east of the river, not on its bank
    P2 gS = outerPoint(aS, 130), gE = outerPoint(aE, 130), gN = outerPoint(aN, 130);
    // south: down the river to the ring
    defs.push_back({{{{14, 470}}, {{(gS[0] + 14) * 0.5f + 6, (gS[1] + 470) * 0.5f}}, gS}, false});
    // east: from the lake road out to the ring
    defs.push_back({{{{200, -80}}, {{240, -52}}, {{278, -14}}, {{312, 18}}, {{335, 29}}, {{400, 27}}, {{(gE[0] + 400) * 0.5f, (gE[1] + 27) * 0.5f}}, gE}, false});
    // north-west: up the west bank past the falls
    defs.push_back({{{{-128, -176}}, {{-112, -225}}, {{-108, -270}}, {{-116, -310}}, {{-110, -350}}, {{-104, -400}}, {{-112, -440}}, {{(gN[0] - 112) * 0.5f, (gN[1] - 440) * 0.5f}}, gN}, false});
    auto leg = [&](float a0, float a1, P2 from, P2 to) {
      int n = std::max(3, (int)std::lround(std::fabs(a1 - a0) / 0.13f));
      std::vector<P2> c;
      for (int i = 0; i <= n; i++) {
        float a = lerpf(a0, a1, (float)i / n);
        c.push_back(outerPoint(a, 130 + 18 * std::sin(a * 5 + 0.7f) + 10 * std::sin(a * 11 + 2.1f)));
      }
      c.front() = from; c.back() = to;
      defs.push_back({c, false});
    };
    leg(aS, aE, gS, gE);
    leg(aE, aN, gE, gN);
    leg(aN, aS - TAU, gN, gS);
  }
  if (RM.ok) {   // v1.3.30: the real trails (core: the summit paths and trails that stay on one bank; outer: ones that ford)
    defs.clear();
    for (auto& r : RM.coreRoads) defs.push_back({r, false});
    for (auto& r : RM.outerRoads) defs.push_back({r, false});
  }
  std::vector<Lake> lakeDefs = {{"Sarovar Lake", 178, 132, 30, 0, 2.6f}, {"Tarn of Chandra", -186, -112, 23, 0, 2.2f},
                                {"Andhera Tal", 0, 0, 30, 0, 2.4f}, {"Him Kund", 0, 0, 24, 0, 2.0f}, {"Neel Tal", 0, 0, 22, 0, 2.0f}};
  if (RM.ok) lakeDefs = {{"Supin Tal", RM.lakes[0][0], RM.lakes[0][1], 24, 0, 2.4f}, {"Datmir Tal", RM.lakes[1][0], RM.lakes[1][1], 20, 0, 2.1f}};
  else
  {   // the outer lakes sit out in the new country, a set distance past the old valley's edge
    const float LA[3] = {3.01f, -1.30f, 2.21f};
    for (int i = 0; i < 3; i++) { P2 g = outerPoint(LA[i], 125); lakeDefs[CORE_LAKES + i].x = g[0]; lakeDefs[CORE_LAKES + i].z = g[1]; }
  }   // outer lands (appended: lake indices are saved)
  {
    // keep every lake clear of the roads: measured against each road's control line, a lake that the road would run
    // through (or along the shore of) is slid away from it until the water stays >= 14 m off the road
    auto segD = [](P2 a, P2 b, float x, float z, float& nx, float& nz) {
      float vx = b[0] - a[0], vz = b[1] - a[1], L2 = vx * vx + vz * vz;
      float t = L2 > 1e-6f ? clampf(((x - a[0]) * vx + (z - a[1]) * vz) / L2, 0, 1) : 0;
      nx = a[0] + vx * t; nz = a[1] + vz * t;
      return hypot2(x - nx, z - nz);
    };
    for (Lake& L : lakeDefs) {
      for (int it = 0; it < 40; it++) {
        float best = 1e9f, bx = 0, bz = 0;
        for (auto& d : defs)
          for (size_t k = 0; k + 1 < d.c.size(); k++) {
            float nx, nz, dd = segD(d.c[k], d.c[k + 1], L.x, L.z, nx, nz);
            if (dd < best) { best = dd; bx = nx; bz = nz; }
          }
        float need = L.r + 14;
        if (best >= need) break;
        float dx = L.x - bx, dz = L.z - bz, l = std::max(hypot2(dx, dz), 0.01f);
        if (l < 0.05f) { dx = 1; dz = 0; l = 1; }
        float step = std::min(need - best + 1.0f, 6.0f);
        L.x += dx / l * step; L.z += dz / l * step;
      }
      if (std::getenv("HW_LAKECHECK")) std::printf("lake %s at %.1f %.1f r %.0f\n", L.name.c_str(), L.x, L.z, L.r);
    }
  }
  LAKES.clear();
  for (Lake& L : lakeDefs) {
    float lo = 1e9f;
    for (int k = 0; k < 24; k++) {
      float a = k * TAU / 24;
      lo = std::min(lo, naturalHeight(L.x + std::cos(a) * (L.r + 6), L.z + std::sin(a) * (L.r + 6)));
    }
    L.level = std::max(0.2f, lo - 0.6f);
  }
  LAKES = lakeDefs;
  ROADS.clear();
  for (auto& d : defs) {
    Road nr = makeRoad(d.c, d.anchor);
    if ((int)ROADS.size() >= CORE_ROADS) {
      // a later road meets or crosses earlier ones: take their height where they touch and ease into it over 25 m,
      // so there is never a step at a junction or crossing (the first map's roads keep their heights)
      size_t n = nr.pts.size();
      std::vector<float> want(n, 1e9f);
      for (size_t i = 0; i < n; i++)
        for (const Road& o : ROADS) {
          if (nr.pts[i][0] < o.minX - 6 || nr.pts[i][0] > o.maxX + 6 || nr.pts[i][1] < o.minZ - 6 || nr.pts[i][1] > o.maxZ + 6) continue;
          for (size_t j = 0; j < o.pts.size(); j++)
            if (hypot2(o.pts[j][0] - nr.pts[i][0], o.pts[j][1] - nr.pts[i][1]) < 5) { want[i] = o.hs[j]; break; }
        }
      std::vector<float> hs = nr.hs;
      for (size_t i = 0; i < n; i++) {
        float wsum = 0, hsum = 0;
        for (size_t j = 0; j < n; j++) {
          if (want[j] > 1e8f) continue;
          float d = std::fabs(nr.cum[i] - nr.cum[j]);
          if (d > 25) continue;
          float w = 1 - d / 25;
          if (w > wsum) { wsum = w; hsum = want[j]; }
        }
        if (wsum > 0) hs[i] = lerpf(hs[i], hsum, sstep(wsum, 0.0f, 1.0f));
      }
      // fords: dip the road to the water where it crosses the river, with banks at the road's own 0.3 grade either side
      for (size_t i = 0; i < n; i++) {
        RiverHit rq = riverQuery(nr.pts[i][0], nr.pts[i][1]);
        if (rq.d < rq.hw + 1) hs[i] = std::min(hs[i], rq.wy - 0.3f);
      }
      for (size_t i = 1; i < n; i++) hs[i] = std::min(hs[i], hs[i - 1] + 0.3f * (nr.cum[i] - nr.cum[i - 1]));
      for (size_t i = n - 1; i-- > 1;) hs[i] = std::min(hs[i], hs[i + 1] + 0.3f * (nr.cum[i + 1] - nr.cum[i]));
      nr.hs = hs;
    }
    ROADS.push_back(nr);
  }
  if (std::getenv("HW_LAKECHECK"))
    for (auto& L : LAKES) {
      float m = 1e9f;
      for (auto& r : ROADS) for (auto& q : r.pts) m = std::min(m, hypot2(q[0] - L.x, q[1] - L.z) - L.r);
      std::printf("lake %s shore-to-road %.1f m\n", L.name.c_str(), m);
    }
  PLACES.clear();
  {
    struct PL { const char* n; float a, past; };
    const PL pl[] = {{"Deodar Vale", 1.58f, 120}, {"Shila Gorge", 1.25f, 250}, {"Pathar Crags", 0.52f, 140}, {"Him Bugyal", -1.12f, 140}, {"Andhera Van", 3.36f, 140}, {"Neel Bugyal", 2.42f, 140}};
    for (auto& p : pl) { P2 g = outerPoint(p.a, p.past); PLACES.push_back({p.n, g[0], g[1]}); }
  }
  if (RM.ok) PLACES = RM.places;

  // spiral ascents: successive turns are ~45 m apart, so ledges never stack into walls
  // Gauri: long traverses across the face with three broad hairpins (no spiral)
  std::vector<P2> c0 = {{{0, 99}}, {{0.35f, 95}}, {{0.8f, 89}}, {{1.25f, 82}}, {{1.6f, 76}}, {{1.78f, 70}}, {{1.6f, 64}}, {{1.1f, 60}},
    {{0.5f, 57}}, {{-0.1f, 54}}, {{-0.65f, 50}}, {{-1.05f, 45}}, {{-1.2f, 39}}, {{-0.95f, 34}}, {{-0.45f, 31}}, {{0.15f, 28}},
    {{0.7f, 25}}, {{1.0f, 21}}, {{0.8f, 17}}, {{0.45f, 15}}};
  // Shila Kot: sweeping S-curves across both faces with hairpins at the ends
  std::vector<P2> c4 = {{{0, 99}}, {{-0.4f, 94}}, {{-0.9f, 89}}, {{-1.3f, 82}}, {{-1.2f, 74}}, {{-0.6f, 69}}, {{0.15f, 66}}, {{0.8f, 62}},
    {{1.25f, 55}}, {{1.2f, 47}}, {{0.6f, 42}}, {{-0.1f, 38}}, {{-0.75f, 33}}, {{-1.0f, 27}}, {{-0.7f, 21}}, {{-0.25f, 17}}, {{0, 15}}};
  using FK = FeatKind;
  ROUTES.clear();
  ROUTES.push_back(makeRoute(0, c0, {
    {FK::Gap, 0.06f, 5, 4.2f}, {FK::Stairs, 0.14f}, {FK::Stairs, 0.22f}, {FK::Gap, 0.31f, 5, 4.8f},
    {FK::Stairs, 0.42f}, {FK::Stairs, 0.53f}, {FK::Stairs, 0.64f}, {FK::Stairs, 0.75f}, {FK::Stairs, 0.87f}}, 0.42f));
  ROUTES.push_back(makeRoute(1, {{{0, 99}}, {{0.3f, 92}}, {{0.8f, 86}}, {{1.4f, 79}}, {{1.75f, 70}}, {{1.5f, 62}}, {{0.7f, 59}}, {{0, 58}}, {{-0.8f, 56}}, {{-1.5f, 51}},
    {{-1.8f, 44}}, {{-1.35f, 37}}, {{-0.7f, 34}}, {{0, 32}}, {{0.65f, 29}}, {{0.95f, 24}}, {{0.65f, 19}}, {{0.25f, 16}}, {{0, 15}}}, {
    {FK::Stairs, 0.06f}, {FK::Gap, 0.15f, 5, 4.6f}, {FK::Stairs, 0.24f}, {FK::Stairs, 0.33f}, {FK::Gap, 0.43f, 5, 5.0f}, {FK::Stairs, 0.52f},
    {FK::Gap, 0.62f, 5, 5.2f}, {FK::Stairs, 0.72f}, {FK::Stairs, 0.84f}}, 0.45f));
  ROUTES.push_back(makeRoute(2, std::vector<P2>{{{0, 99}}, {{0.7f, 92}}, {{1.5f, 86}}, {{2.1f, 78}}, {{2.2f, 68}}, {{1.7f, 61}}, {{0.9f, 57}}, {{0.1f, 52}},
    {{-0.6f, 46}}, {{-1.0f, 38}}, {{-0.8f, 30}}, {{-0.3f, 24}}, {{0.2f, 19}}, {{0.3f, 16}}}, {
    {FK::Stairs, 0.08f}, {FK::Gap, 0.2f, 5, 4.4f}, {FK::Stairs, 0.32f}, {FK::Pillars, 0.45f, 3, 2.8f, 0.5f}, {FK::Stairs, 0.58f},
    {FK::Gap, 0.7f, 5, 4.8f}, {FK::Stairs, 0.82f}}, 0.45f));
  ROUTES.push_back(makeRoute(3, {{{0, 99}}, {{0.4f, 93}}, {{0.9f, 88}}, {{1.5f, 84}}, {{2.1f, 80}}, {{2.7f, 75}}, {{3.2f, 68}}, {{3.65f, 60}}, {{4.0f, 52}}, {{4.25f, 44}},
    {{4.2f, 37}}, {{3.6f, 34}}, {{2.9f, 32}}, {{2.2f, 29}}, {{1.85f, 25}}, {{2.2f, 21}}, {{2.8f, 18}}, {{3.3f, 16}}, {{3.5f, 15}}}, {
    {FK::Stairs, 0.05f}, {FK::Pillars, 0.12f, 4, 2.6f, 0.5f}, {FK::Stairs, 0.23f, 10}, {FK::Stairs, 0.33f}, {FK::Gap, 0.43f, 5, 4.2f}, {FK::Stairs, 0.52f},
    {FK::Pillars, 0.62f, 3, 2.8f, 0.5f}, {FK::Stairs, 0.73f}, {FK::Stairs, 0.85f}}, 0.48f));
  ROUTES.push_back(makeRoute(4, c4, {
    {FK::Pillars, 0.06f, 3, 3.0f, 0}, {FK::Stairs, 0.17f}, {FK::Stairs, 0.28f}, {FK::Gap, 0.4f, 5, 4.8f}, {FK::Stairs, 0.51f},
    {FK::Stairs, 0.62f}, {FK::Stairs, 0.74f}, {FK::Stairs, 0.86f}}, 0.42f));

  g_pathSegs.clear();
  std::vector<std::array<float, 5>> segs;
  for (size_t id = 0; id < ROADS.size(); id++)
    for (size_t i = 1; i < ROADS[id].pts.size(); i++) {
      g_pathSegs.push_back({0, (uint16_t)id, (uint32_t)i});
      auto& P = ROADS[id].pts;
      segs.push_back({P[i - 1][0], P[i - 1][1], P[i][0], P[i][1], REACH});
    }
  for (size_t id = 0; id < ROUTES.size(); id++)
    for (size_t i = 1; i < ROUTES[id].pts.size(); i++) {
      g_pathSegs.push_back({1, (uint16_t)id, (uint32_t)i});
      auto& P = ROUTES[id].pts;
      segs.push_back({P[i - 1][0], P[i - 1][1], P[i][0], P[i][1], ROUTE_REACH});
    }
  g_pathIndex.build(segs, 1.0f);

  STEPS.clear();
  GAPS.clear();
  for (const Route& r : ROUTES) {
    for (const Feat& f : r.feats) {
      float base = routeHeightAt(r, f.s);
      auto put = [&](float sc, float hl, float hw, float top, float bottom) {
        float x, z, dx, dz;
        routePoint(r, sc, x, z, dx, dz);
        STEPS.push_back({x, z, dx, dz, hl, hw, top, bottom});
      };
      if (f.kind == FeatKind::Stairs) {
        for (int k = 0; k < f.n; k++) {
          bool last = k == f.n - 1;
          float sc = f.s + f.len - (f.n - k - 0.5f) * STAIR_TREAD + (last ? 1.3f : 0);
          float top = base + (k + 1) * STAIR_RISER;
          float x, z, dx, dz;
          routePoint(r, sc, x, z, dx, dz);
          // reach out to each side only while the ground is there: steps end where the slope drops away
          float ext[2];
          for (int sd = 0; sd < 2; sd++) {
            float sg = sd ? 1.0f : -1.0f, e = 2.6f;
            while (e < 7.2f && baseHeight(x + dz * sg * (e + 0.3f), z - dx * sg * (e + 0.3f)) > top - 0.9f) e += 0.3f;
            ext[sd] = e;
          }
          float off = (ext[1] - ext[0]) * 0.5f, hw = (ext[0] + ext[1]) * 0.5f;
          STEPS.push_back({x + dz * off, z - dx * off, dx, dz, STAIR_TREAD / 2 + (last ? 1.34f : 0.04f), hw, top, base - 0.6f});
        }
        continue;
      }
      float deep = base - CHASM - 1.5f;
      put(f.s + LIP / 2, LIP / 2 + 0.02f, 2.6f, base, deep);
      if (f.kind == FeatKind::Pillars)
        for (int i = 0; i < f.n; i++) put(f.s + LIP + f.w * (i + 1) + PILLAR * (i + 0.5f), PILLAR / 2, 1.8f, base + (i + 1) * f.pr, deep);
      put(f.s + f.len - LIP / 2, LIP / 2 + 0.02f, 2.6f, base + f.rise, deep);
      float mid = f.s + f.len / 2;
      float x, z, dx, dz, rx, rz, ddx, ddz;
      routePoint(r, mid, x, z, dx, dz);
      routePoint(r, f.s - 1.5f, rx, rz, ddx, ddz);
      GAPS.push_back({x, z, dx, dz, f.len / 2 - LIP + 0.3f, base, rx, rz, std::atan2(-ddx, -ddz), f.kind == FeatKind::Pillars});
    }
  }
  g_stepCells.assign((size_t)NC * NC, {});
  for (size_t i = 0; i < STEPS.size(); i++) {
    const Step& S = STEPS[i];
    for (int cz = (int)std::floor((S.z - 9 - CELL0) / CELL); cz <= (int)std::floor((S.z + 9 - CELL0) / CELL); cz++)
      for (int cx = (int)std::floor((S.x - 9 - CELL0) / CELL); cx <= (int)std::floor((S.x + 9 - CELL0) / CELL); cx++)
        if (cx >= 0 && cz >= 0 && cx < NC && cz < NC) g_stepCells[(size_t)cz * NC + cx].push_back((int)i);
  }

  SHRINES.clear();
  for (size_t i = 0; i < SUMMITS.size(); i++) {
    const Summit& s = SUMMITS[i];
    float yaw = std::atan2(-s.x, -s.z);
    for (const Route& r : ROUTES)
      if (r.peak == (int)i) {
        float px, pz, dx, dz;
        routePoint(r, r.len - 12, px, pz, dx, dz);
        yaw = std::atan2(px - s.x, pz - s.z);
      }
    SHRINES.push_back({s.name, s.x, s.z, s.h, yaw});
  }

  g_grid.assign((size_t)GRID_N * GRID_N, 0);
  parallelFor(GRID_N, [](int a, int b) {
    for (int iz = a; iz < b; iz++)
      for (int ix = 0; ix < GRID_N; ix++) g_grid[(size_t)iz * GRID_N + ix] = baseHeight(GRID_MIN + ix * GRID_STEP, GRID_MIN + iz * GRID_STEP);
  });
  // soften the height field so slopes and ridges read as curves, not facets (stronger on steep ground)
  // keep trails, steps, jump gaps, roads and shrine grounds exactly as carved
  std::vector<float> keep((size_t)GRID_N * GRID_N, 1.0f);
  parallelFor(GRID_N, [&](int a, int b) {
    for (int iz = a; iz < b; iz++)
      for (int ix = 0; ix < GRID_N; ix++) {
        float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
        PathHit q = pathQuery(x, z);
        float k = sstep(std::min(q.td, q.rd), 6.0f, 7.0f);  // keep only the walking surface
        if (RM.ok) k = std::min(k, 1.0f - 0.8f * cliffZone(x, z));   // v1.3.31: the cliff bands keep their walls
        if (RM.ok) for (const Summit& sm : SUMMITS) { float d = hypot2(x - sm.x, z - sm.z); if (d > 45 && d < 70) k = 0.0f; }   // v1.3.34 and the temple crags theirs
        if (RM.ok && !STREAMS.empty()) { float shw = 1.5f, sd = streamDist(x, z, nullptr, &shw); k = std::min(k, sstep(sd, shw + 1.0f, shw + 4.0f)); }   // and the streams their beds
        for (const Shrine& sh : SHRINES) k = std::min(k, sstep(hypot2(x - sh.x, z - sh.z), 24.0f, 34.0f));
        k = std::min(k, sstep(nearRoute(x, z), 4.0f, 9.0f));
        if (std::max(std::fabs(x), std::fabs(z)) > MAP_HALF - 34.0f) k = 0.0f;   // v1.3.39: the edge cliff keeps its steepness
        keep[(size_t)iz * GRID_N + ix] = k;
      }
  });
  std::vector<float> band((size_t)GRID_N * GRID_N, 0.0f);
  for (size_t i = 0; i < band.size(); i++) band[i] = keep[i] > 0.99f ? 0.0f : 0.0f;
  parallelFor(GRID_N, [&](int a, int b) {
    for (int iz = a; iz < b; iz++)
      for (int ix = 0; ix < GRID_N; ix++) {
        PathHit q = pathQuery(GRID_MIN + ix * GRID_STEP, GRID_MIN + iz * GRID_STEP);
        float d = std::min(q.td, q.rd);
        band[(size_t)iz * GRID_N + ix] = sstep(d, 3.0f, 3.8f) * (1 - sstep(d, 10.0f, 16.0f));
      }
  });
  for (int pass = 0; pass < 3; pass++) {
    std::vector<float> src = g_grid;
    bool extra = pass >= 3;  // later passes only round off the trail banks
    parallelFor(GRID_N, [&](int a, int b) {
      for (int iz = a; iz < b; iz++)
        for (int ix = 1; ix < GRID_N - 1; ix++) {
          if (iz == 0 || iz == GRID_N - 1) continue;
          auto S = [&](int i, int j) { return src[(size_t)j * GRID_N + i]; };
          float c = S(ix, iz);
          float avg = (c * 4 + (S(ix - 1, iz) + S(ix + 1, iz) + S(ix, iz - 1) + S(ix, iz + 1)) * 2 + S(ix - 1, iz - 1) + S(ix + 1, iz - 1) + S(ix - 1, iz + 1) + S(ix + 1, iz + 1)) / 16.0f;
          float slope = (std::fabs(S(ix + 1, iz) - S(ix - 1, iz)) + std::fabs(S(ix, iz + 1) - S(ix, iz - 1))) / (2 * GRID_STEP);
          float k = extra ? band[(size_t)iz * GRID_N + ix] * keep[(size_t)iz * GRID_N + ix] : (0.45f + 0.55f * sstep(slope, 0.15f, 0.8f)) * keep[(size_t)iz * GRID_N + ix];
          g_grid[(size_t)iz * GRID_N + ix] = c + (avg - c) * k;
        }
    });
  }
  // natural irregularity on trail and road banks: small bumps so the edges are never ruler-straight
  parallelFor(GRID_N, [&](int a, int b) {
    for (int iz = a; iz < b; iz++)
      for (int ix = 0; ix < GRID_N; ix++) {
        float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
        PathHit q = pathQuery(x, z);
        float d = std::min(q.td, q.rd);
        float band = sstep(d, 2.6f, 3.4f) * (1 - sstep(d, 5.0f, 9.0f));
        if (band > 0 && RM.ok && !STREAMS.empty()) { float shw = 1.5f, sd = streamDist(x, z, nullptr, &shw); band *= sstep(sd, shw + 1.0f, shw + 4.0f); }   // v1.3.32: not in a stream bed
        if (band > 0) g_grid[(size_t)iz * GRID_N + ix] += band * (fbm(x * 0.35f, z * 0.35f, 3, 91) * 0.5f + fbm(x * 1.1f, z * 1.1f, 2, 92) * 0.18f);
      }
  });
  // trim stair steps against the finished ground (not the raw shape): end each step where the ground falls away
  for (Step& S : STEPS) {
    if (S.hw < 2.61f || S.hl > 2.2f) continue;  // gap lips keep their size
    float cx = S.x, cz = S.z, px = S.dz, pz = -S.dx;
    float ext[2];
    for (int sd = 0; sd < 2; sd++) {
      float sg = sd ? 1.0f : -1.0f, e = 2.6f;
      while (e < 7.2f) {
        float qx = cx + px * sg * (e + 0.3f), qz = cz + pz * sg * (e + 0.3f);
        bool ok = true;
        for (float a = -S.hl; a <= S.hl + 0.01f; a += S.hl) ok = ok && getTerrainHeight(qx + S.dx * a, qz + S.dz * a) > S.top - 1.2f;
        if (!ok) break;
        e += 0.3f;
      }
      ext[sd] = e;
    }
    // re-centre from the step's current centre, which may already be offset
    float half = S.hw;
    float l = std::min(ext[0], half * 2), r = std::min(ext[1], half * 2);
    float off = (r - l) * 0.5f;
    S.x += px * off; S.z += pz * off;
    S.hw = (l + r) * 0.5f;
  }
  // nothing of the ground may poke through a step: each grid node near a staircase is capped by the NEAREST step only
  {
    std::unordered_map<size_t, std::array<float, 3>> cap;  // node -> (distance outside footprint, cap height, is stair)  // node -> (distance outside footprint, cap height)
    for (const Step& S : STEPS) {
      float R = std::max(S.hl, S.hw) + 3.0f;
      int x0 = std::max(0, (int)((S.x - R - GRID_MIN) / GRID_STEP)), x1 = std::min(GRID_N - 1, (int)((S.x + R - GRID_MIN) / GRID_STEP) + 1);
      int z0 = std::max(0, (int)((S.z - R - GRID_MIN) / GRID_STEP)), z1 = std::min(GRID_N - 1, (int)((S.z + R - GRID_MIN) / GRID_STEP) + 1);
      for (int iz = z0; iz <= z1; iz++)
        for (int ix = x0; ix <= x1; ix++) {
          float ox = GRID_MIN + ix * GRID_STEP - S.x, oz = GRID_MIN + iz * GRID_STEP - S.z;
          float along = std::fabs(ox * S.dx + oz * S.dz), side = std::fabs(ox * S.dz - oz * S.dx);
          if (along > S.hl + 1.6f || side > S.hw + 2.6f) continue;
          float d = std::max(0.0f, along - S.hl);
          size_t k = (size_t)iz * GRID_N + ix;
          auto it = cap.find(k);
          if (it == cap.end() || d < (*it).second[0]) cap[k] = {d, S.top - 0.9f + d * 1.1f, (S.hw > 2.61f && S.hl < 2.2f) ? 1.0f : 0.0f};
        }
    }
    for (auto& kv : cap) {
      int ix = (int)(kv.first % GRID_N), iz = (int)(kv.first / GRID_N);
      PathHit q = pathQuery(GRID_MIN + ix * GRID_STEP, GRID_MIN + iz * GRID_STEP);  // never dig below the trail's own surface
      float stepTop = kv.second[1] + 0.9f - kv.second[0] * 1.1f;
      float floorH = (kv.second[2] > 0.5f && q.td < 4.0f && q.th > stepTop && q.th < stepTop + 2.5f) ? q.th - 0.6f : -1e9f;  // past the top step the trail keeps climbing: never sink below it
      g_grid[kv.first] = std::min(g_grid[kv.first], std::max(kv.second[1], floorH));
    }
  }
  if (std::getenv("HW_STREAMDBG"))
    for (auto& S : STREAMS) {
      size_t i = S.pts.size() / 2; float wy = 0, hw = 0;
      float d = streamDist(S.pts[i][0], S.pts[i][1], &wy, &hw);
      std::printf("stream mid %.1f %.1f d %.2f wy %.2f (pt %.2f) hw %.2f ground %.2f natural %.2f\n", S.pts[i][0], S.pts[i][1], d, wy, S.wy[i], hw, getTerrainHeight(S.pts[i][0], S.pts[i][1]), naturalHeight(S.pts[i][0], S.pts[i][1])); std::fflush(stdout);
      { bool first = true; for (size_t k = 0; k < S.pts.size(); k++) if (first && pathMask(S.pts[k][0], S.pts[k][1]) > 0.3f) { first = false; for (size_t m = k > 10 ? k - 10 : 0; m < std::min(S.pts.size(), k + 6); m++) std::printf("   seq %zu %.1f %.1f wy %.2f ground %.2f path %.2f sd %.2f\n", m, S.pts[m][0], S.pts[m][1], S.wy[m], getTerrainHeight(S.pts[m][0], S.pts[m][1]), pathMask(S.pts[m][0], S.pts[m][1]), streamDist(S.pts[m][0], S.pts[m][1])); } }
      for (size_t k = 0; k < S.pts.size(); k += 3) if (pathMask(S.pts[k][0], S.pts[k][1]) > 0.3f) { std::printf("  road pt %.1f %.1f wy %.2f ground %.2f base %.2f natural %.2f\n", S.pts[k][0], S.pts[k][1], S.wy[k], getTerrainHeight(S.pts[k][0], S.pts[k][1]), baseHeight(S.pts[k][0], S.pts[k][1]), naturalHeight(S.pts[k][0], S.pts[k][1])); }
      std::fflush(stdout);
    }
  if (std::getenv("HW_REACHDBG") && RM.ok) {   // can each temple top be walked to without its trail? (BFS over the grid)
    const int N = GRID_N;
    std::vector<uint8_t> seen((size_t)N * N, 0);
    std::vector<int> q;
    auto idx = [&](int i, int j) { return j * N + i; };
    auto wx = [&](int i) { return GRID_MIN + i * GRID_STEP; };
    int si = (int)((0 - GRID_MIN) / GRID_STEP), sj = si;
    q.push_back(idx(si, sj)); seen[idx(si, sj)] = 1;
    const float maxUp = 0.95f * GRID_STEP + 0.4f;   // walk limit plus a hop
    const float reachEx = (float)std::atof(std::getenv("HW_REACHDBG"));
    for (size_t h = 0; h < q.size(); h++) {
      int i = q[h] % N, j = q[h] / N;
      float y = g_grid[q[h]];
      for (int dj = -1; dj <= 1; dj++) for (int di = -1; di <= 1; di++) {
        int a = i + di, b = j + dj;
        if (a < 0 || b < 0 || a >= N || b >= N || seen[idx(a, b)]) continue;
        float x = wx(a), z = wx(b);
        if (std::fabs(x) > 828 || std::fabs(z) > 828) continue;
        if (nearRoute(x, z) < reachEx) continue;   // the temple trails themselves don't count
        float dy = g_grid[idx(a, b)] - y;
        if (dy > maxUp * ((di && dj) ? 1.414f : 1.0f)) continue;
        seen[idx(a, b)] = 1; q.push_back(idx(a, b));
      }
    }
    for (auto& sm : SUMMITS) {
      int i = (int)((sm.x - GRID_MIN) / GRID_STEP + 0.5f), j = (int)((sm.z - GRID_MIN) / GRID_STEP + 0.5f);
      bool hit = false;
      for (int dj = -3; dj <= 3; dj++) for (int di = -3; di <= 3; di++) hit |= seen[idx(i + di, j + dj)] != 0;
      std::printf("reach: %s %s without its trail (h %.1f)\n", sm.name.c_str(), hit ? "CAN be reached" : "cannot be reached", sm.h);
      if (hit) { std::printf("   profile S:"); for (float dd = 40; dd <= 72; dd += 2.5f) std::printf(" %.0f:%.1f", dd, getTerrainHeight(sm.x - 3, sm.z - dd)); std::printf("\n   profile N:"); for (float dd = 40; dd <= 72; dd += 2.5f) std::printf(" %.0f:%.1f", dd, getTerrainHeight(sm.x, sm.z + dd)); std::printf("\n"); }
      if (hit) { float x = sm.x - 3, z = sm.z - 57.5f; std::printf("   probe d57.5 south: natural %.1f base %.1f grid %.1f ; ROUTES %zu\n", naturalHeight(x, z), baseHeight(x, z), getTerrainHeight(x, z), ROUTES.size()); }
      int shown = 0;
      for (int b = 0; b < N && shown < 6; b++) for (int a = 0; a < N && shown < 6; a++) {
        float x = wx(a), z = wx(b), d = hypot2(x - sm.x, z - sm.z);
        if (seen[idx(a, b)] && d > 50 && d < 58) { std::printf("   rim cell %.0f %.0f d %.1f y %.1f route %.1f\n", x, z, d, g_grid[idx(a, b)], nearRoute(x, z)); shown++; }
      }
    }
    std::fflush(stdout);
  }
  POIS.clear();
  for (auto& q : RM.pois) POIS.push_back({q.kind, q.name, q.x, q.z, getTerrainHeight(q.x, q.z), std::atan2(-q.x, -q.z) + valueNoise(q.x, q.z, 5) * 0.6f});
  g_colors.assign((size_t)GRID_N * GRID_N, 0);
  if (const char* tp = std::getenv("HW_TT")) {   // test hook: stamp an external heightmap (512x512 float32) into the valley
    std::vector<float> T((size_t)512 * 512);
    if (FILE* f = std::fopen(tp, "rb")) {
      size_t got = std::fread(T.data(), 4, T.size(), f);
      std::fclose(f);
      if (got == T.size()) {
        auto ev = [](const char* k, float d) { const char* v = std::getenv(k); return v ? (float)std::atof(v) : d; };
        float cx = ev("HW_TTX", 300), cz = ev("HW_TTZ", 260), S = ev("HW_TTS", 700), Hs = ev("HW_TTH", 150);
        // base level: the average ground under the stamp, so it sits in the valley instead of floating
        double sum = 0; int cnt = 0;
        for (int iz = 0; iz < GRID_N; iz++) for (int ix = 0; ix < GRID_N; ix++) {
          float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
          if (std::fabs(x - cx) < S * 0.5f && std::fabs(z - cz) < S * 0.5f) { sum += g_grid[(size_t)iz * GRID_N + ix]; cnt++; }
        }
        float base = cnt ? (float)(sum / cnt) : 0.0f;
        auto smp = [&](float u, float v) {
          u = clampf(u, 0, 1) * 511; v = clampf(v, 0, 1) * 511;
          int i = std::min((int)u, 510), j = std::min((int)v, 510); float fu = u - i, fv = v - j;
          const float* r0 = &T[(size_t)j * 512], *r1 = &T[(size_t)(j + 1) * 512];
          return (r0[i] * (1 - fu) + r0[i + 1] * fu) * (1 - fv) + (r1[i] * (1 - fu) + r1[i + 1] * fu) * fv;
        };
        for (int iz = 0; iz < GRID_N; iz++) for (int ix = 0; ix < GRID_N; ix++) {
          float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
          float u = (x - cx) / S + 0.5f, v = (z - cz) / S + 0.5f;
          if (u < 0 || u > 1 || v < 0 || v > 1) continue;
          float e = std::min(std::min(u, 1 - u), std::min(v, 1 - v));
          float w = sstep(e, 0.0f, 0.12f);   // feathered edge blends into the existing ground
          float h = base + smp(u, v) * Hs - Hs * ev("HW_TTO", 0.25f);
          float& g = g_grid[(size_t)iz * GRID_N + ix];
          g = g + (h - g) * w;
        }
      }
    }
  }
  parallelFor(GRID_N, [](int a, int b) {
    for (int iz = a; iz < b; iz++)
      for (int ix = 0; ix < GRID_N; ix++) {
        auto H = [](int i, int j) { i = std::max(0, std::min(GRID_N - 1, i)); j = std::max(0, std::min(GRID_N - 1, j)); return g_grid[(size_t)j * GRID_N + i]; };
        float x = GRID_MIN + ix * GRID_STEP, z = GRID_MIN + iz * GRID_STEP;
        float y = H(ix, iz);
        float hx = H(ix + 1, iz) - H(ix - 1, iz), hz = H(ix, iz + 1) - H(ix, iz - 1);
        Vec3 n(-hx / (2 * GRID_STEP), 1, -hz / (2 * GRID_STEP));
        n.normalize();
        Color c = terrainColor(x, z, y, n.y);
        PathHit q = pathQuery(x, z);
        float wob = fbm(x * 0.45f, z * 0.45f, 3, 93) * 1.1f + fbm(x * 1.7f, z * 1.7f, 2, 94) * 0.35f;
        float road = std::max(1 - sstep(q.rd + wob, 2.0f, 3.2f), (1 - sstep(q.td + wob, 2.4f, 3.6f)) * 0.7f);
        g_colors[(size_t)iz * GRID_N + ix] = c.packSrgb((uint8_t)std::lround(road * 255));
      }
  });
}

const std::vector<float>& heightGrid() { return g_grid; }
const std::vector<uint32_t>& colorGrid() { return g_colors; }

float getTerrainHeight(float x, float z) {
  float gx = (x - GRID_MIN) / GRID_STEP, gz = (z - GRID_MIN) / GRID_STEP;
  if (g_grid.empty()) return baseHeight(x, z);
  gx = clampf(gx, 0, GRID_N - 1.001f);
  gz = clampf(gz, 0, GRID_N - 1.001f);
  int ix = (int)gx, iz = (int)gz;
  float fx = gx - ix, fz = gz - iz;
  // Catmull-Rom bicubic, identical to the near-terrain render so feet and collision match what is drawn
  auto w = [](float t, float* o) { float t2 = t * t, t3 = t2 * t; o[0] = -0.5f*t3 + t2 - 0.5f*t; o[1] = 1.5f*t3 - 2.5f*t2 + 1; o[2] = -1.5f*t3 + 2*t2 + 0.5f*t; o[3] = 0.5f*t3 - 0.5f*t2; };
  float wx[4], wz[4];
  w(fx, wx); w(fz, wz);
  float r = 0;
  for (int j = 0; j < 4; j++) {
    int zz = std::min(std::max(iz - 1 + j, 0), GRID_N - 1);
    const float* row = &g_grid[(size_t)zz * GRID_N];
    float acc = 0;
    for (int i = 0; i < 4; i++) acc += row[std::min(std::max(ix - 1 + i, 0), GRID_N - 1)] * wx[i];
    r += acc * wz[j];
  }
  return r;
}

float slopeAt(float x, float z) {
  const float e = 1.2f;
  float sx = getTerrainHeight(x + e, z) - getTerrainHeight(x - e, z);
  float sz = getTerrainHeight(x, z + e) - getTerrainHeight(x, z - e);
  return hypot2(sx, sz) / (2 * e);
}

float localSlope(float x, float z) {
  const float e = 0.5f;
  float sx = getTerrainHeight(x + e, z) - getTerrainHeight(x - e, z);
  float sz = getTerrainHeight(x, z + e) - getTerrainHeight(x, z - e);
  return hypot2(sx, sz) / (2 * e);
}

float stepHeightAt(float x, float z, float h) {
  int cx = (int)std::floor((x - CELL0) / CELL), cz = (int)std::floor((z - CELL0) / CELL);
  if (cx < 0 || cz < 0 || cx >= NC || cz >= NC || g_stepCells.empty()) return h;
  for (int i : g_stepCells[(size_t)cz * NC + cx]) {
    const Step& S = STEPS[i];
    float ox = x - S.x, oz = z - S.z;
    if (ox * ox + oz * oz > 16) continue;
    float along = ox * S.dx + oz * S.dz, side = ox * S.dz - oz * S.dx;
    if (std::fabs(along) <= S.hl && std::fabs(side) <= S.hw && S.top > h) h = S.top;
  }
  return h;
}

const Gap* gapAt(float x, float z, float feet) {
  for (const Gap& G : GAPS) {
    float ox = x - G.x, oz = z - G.z;
    if (ox * ox + oz * oz > (G.hl + 14) * (G.hl + 14)) continue;
    float along = std::fabs(ox * G.dx + oz * G.dz), side = std::fabs(ox * G.dz - oz * G.dx);
    if (along < G.hl + 1 && side < 9.5f && feet < G.base - 3 && feet > G.base - CHASM - 4) return &G;
  }
  return nullptr;
}

Color terrainColor(float x, float z, float h, float normalY) {
  if (RM.ok) h *= 0.33f;   // v1.3.30: the real ridges are forested to the top (no permanent snow at ~2,700 m)
  static const Color grass = Color::hex("6c9238"), grassLight = Color::hex("95b54c"), grassDark = Color::hex("47702a"), dry = Color::hex("b19a58");
  static const Color dirt = Color::hex("9c7b4f"), dirtDark = Color::hex("735636"), gravel = Color::hex("8e8576"), gravelDark = Color::hex("6d6558");
  static const Color mud = Color::hex("5a4630"), wet = Color::hex("3f3326"), rock = Color::hex("7f7b74"), rockDark = Color::hex("57534d");
  static const Color rockWarm = Color::hex("8c7c6a"), scree = Color::hex("9a958b"), alpine = Color::hex("9a8a52"), forest = Color::hex("2f5a24");
  static const Color snow = Color::hex("eef3f7"), sand = Color::hex("b9a98a"), pebble = Color::hex("8a8478"), paddy = Color::hex("a7b54a"), paddy2 = Color::hex("c9b660");
  float broad = fbm(x * 0.02f, z * 0.02f, 2, 11);
  float fine = valueNoise(x * 0.35f, z * 0.35f, 13);
  float r = hypot2(x, z);
  float rv = valleyRadius(x, z);
  float u = RM.ok ? 1.0f : sstep(r - WARP, rv - 14, rv + 95);
  Color out = grass;
  out = out.lerp(grassLight, sstep(broad, 0.0f, 0.6f) * 0.7f);
  out = out.lerp(grassDark, sstep(-broad, 0.1f, 0.7f) * 0.7f);
  out = out.lerp(dry, sstep(fbm(x * 0.03f + 5, z * 0.03f, 2, 17), 0.2f, 0.6f) * 0.65f);
  out = out.lerp(grassDark, forestDensity(x, z) * 0.35f);
  out = out.lerp(forest, u * (1 - sstep(h, 60, 85)) * sstep(forestDensity(x * 1.3f, z * 1.3f), 0.2f, 0.6f) * 0.75f);
  // outer lands: each country has its own ground
  float bw[B_COUNT];
  biomeWeights(x, z, bw);
  float pn = 0, pb = 0;
  if (bw[B_VALE] + bw[B_CRAG] + bw[B_SNOW] + bw[B_FERN] + bw[B_MEADOW] > 0) {
    static const Color litter = Color::hex("6b5a38"), moss = Color::hex("4f7a2a"), needle = Color::hex("3d5226"), fernG = Color::hex("2c5a22"), bog = Color::hex("3a3a22");
    static const Color meadow = Color::hex("7fb044"), lupin = Color::hex("6f63b8"), heath = Color::hex("8a8450");
    pn = fbm(x * 0.045f + 3, z * 0.045f - 2, 2, 401);    // 20 m patches
    pb = fbm(x * 0.012f - 4, z * 0.012f + 9, 2, 402);    // 80 m patches
    out = out.lerp(needle.lerp(moss, sstep(pn, -0.1f, 0.5f) * 0.7f).lerp(litter, sstep(-pn, 0.1f, 0.6f) * 0.6f), bw[B_VALE] * 0.75f);        // needle litter and moss
    out = out.lerp(heath.lerp(dry, sstep(pn, 0.0f, 0.6f) * 0.5f), bw[B_CRAG] * 0.7f);                                                         // thin dry turf over rock
    out = out.lerp(heath.lerp(dry, 0.4f), bw[B_SNOW] * 0.8f);                                                                                 // winter-killed grass under the snow
    out = out.lerp(fernG.lerp(bog, sstep(-pb, 0.2f, 0.7f) * 0.6f).lerp(moss, sstep(pn, 0.2f, 0.7f) * 0.4f), bw[B_FERN] * 0.8f);              // deep shade, wet hollows
    float fl = sstep(fbm(x * 0.02f + 7, z * 0.02f - 3, 2, 403), -0.05f, 0.4f);
    out = out.lerp(meadow.lerp(grassLight, sstep(pn, 0.0f, 0.6f) * 0.4f).lerp(lupin, fl * 0.4f), bw[B_MEADOW] * 0.85f);                       // lush turf hazed with lupins
  }
  float step;
  float tz = terraceZone(x, z, step) * (1 - u);
  if (tz > 0.05f) {
    float band = 0.5f + 0.5f * std::sin(h / step * TAU + 0.6f);
    Color field = paddy.lerp(paddy2, band * 0.7f + fine * 0.15f);
    out = out.lerp(field, tz * 0.55f * sstep(normalY, 0.8f, 0.95f));
  }
  float mudN = fbm(x * 0.06f + 9, z * 0.06f - 4, 2, 29);
  float low = 1 - sstep(h, 0.4f, 4.5f);
  float mudAmt = sstep(mudN, 0.25f, 0.55f) * (0.35f + low * 0.65f) * (1 - u);
  out = out.lerp(mud, mudAmt * 0.85f);
  out = out.lerp(wet, mudAmt * sstep(mudN, 0.45f, 0.62f) * 0.6f);
  out = out.lerp(dirtDark, sstep(fine, 0.55f, 0.9f) * 0.18f * (1 - u));
  float village = 1 - sstep(r, 7, 14);
  out = out.lerp(dirt, village * 0.85f);
  PathHit q = pathQuery(x, z);
  float pm = 1 - sstep(q.rd, 2.0f, 3.8f);
  if (pm > 0) {
    out = out.lerp(gravel, pm);
    out = out.lerp(gravelDark, pm * sstep(fine, 0.0f, 0.7f) * 0.5f);
    out = out.lerp(mud, pm * sstep(mudN, 0.3f, 0.6f) * 0.35f);
  }
  float shoulder = (1 - sstep(q.rd, 3.6f, 6.5f)) * (1 - pm);
  out = out.lerp(dry, shoulder * 0.6f);
  RiverHit rq = riverQuery(x, z);
  if (rq.d < rq.hw + 14) {
    float rm = 1 - sstep(rq.d, rq.hw - 2, rq.hw + 2.5f);
    out = out.lerp(wet, rm);
    out = out.lerp(scree, rm * sstep(fine, 0.3f, 0.8f) * 0.35f);
    float bank = std::max(0.0f, 1 - std::fabs(rq.d - rq.hw - 3.5f) / 4.5f);
    float bar = sstep(valueNoise(x * 0.08f, z * 0.08f, 47), 0.1f, 0.5f);
    out = out.lerp(sand.lerp(pebble, sstep(fine, 0.2f, 0.8f)), bank * (0.45f + 0.4f * bar));
    out = out.lerp(mud, bank * (1 - bar) * 0.25f);
  }
  for (const Lake& L : LAKES) {
    float d = lakeDist(L, x, z);
    if (d > L.r + 12) continue;
    float lm = 1 - sstep(d, L.r - 1.5f, L.r + 1.5f);
    out = out.lerp(wet, lm * 0.9f);
    float shore = std::max(0.0f, 1 - std::fabs(d - L.r - 2.5f) / 4.0f);
    out = out.lerp(sand.lerp(pebble, sstep(fine, 0.0f, 0.8f)), shore * 0.65f);
  }
  out = out.lerp(alpine, sstep(h, 70, 100) * (1 - sstep(h, 130, 150)) * 0.45f);
  float slope = 1 - sstep(normalY, 0.55f, 0.84f);
  float band = fbm(x * 0.05f + h * 0.02f, z * 0.05f - h * 0.03f, 3, 77) * 0.5f + 0.5f;
  Color rk = rock.lerp(rockDark, band * 0.6f).lerp(rockWarm, sstep(fbm(x * 0.04f, z * 0.04f, 2, 51), 0.1f, 0.6f) * 0.5f);
  float cliff = 1 - sstep(normalY, 0.42f, 0.66f);
  out = out.lerp(rk, std::min(1.0f, (slope * 0.6f + sstep(h, 130, 155) * 0.6f) * sstep(h, 85, 135) + cliff * (0.55f + 0.35f * sstep(fine, -0.3f, 0.5f))));
  out = out.lerp(scree, (1 - slope) * sstep(h, 85, 115) * sstep(fine, -0.2f, 0.6f) * 0.5f);
  if (bw[B_CRAG] > 0) out = out.lerp(rk, bw[B_CRAG] * std::min(1.0f, sstep(pn + pb * 0.6f, 0.05f, 0.5f) * 0.75f + slope * 0.6f));   // bare slabs between the turf
  float tdw = q.td + fbm(x * 0.45f, z * 0.45f, 3, 93) * 1.1f + fbm(x * 1.7f, z * 1.7f, 2, 94) * 0.35f;  // wavy, broken edge
  float tq = 1 - sstep(tdw, 2.4f, 3.6f);
  if (tq > 0) {
    Color t = dirt.lerp(gravel, 0.45f).lerp(dirtDark, sstep(fine, 0.2f, 0.8f) * 0.4f);
    out = out.lerp(t, tq * 0.9f);
  }
  if (RM.ok && !STREAMS.empty()) {   // v1.3.31: wet pebbles and dark mud along the side streams
    float shw = 1.5f, sd = streamDist(x, z, nullptr, &shw);
    float k = 1 - sstep(sd + fine * 0.8f, shw + 0.3f, shw + 3.2f);
    if (k > 0) out = out.lerp(pebble.lerp(wet, 0.45f + 0.3f * fine), k * 0.85f);
  }
  float snowLine = 152 + fbm(x * 0.02f, z * 0.02f, 2, 61) * 18;
  out = out.lerp(snow, sstep(h, snowLine, snowLine + 22) * (0.08f + 0.92f * sstep(normalY, 0.58f, 0.8f)) * (1 - tq * 0.5f));
  if (bw[B_SNOW] > 0) {   // the snowfields keep their snow all year: drifts on the flats, grass and rock showing on bumps and slopes
    float cover = sstep(fbm(x * 0.03f + 1, z * 0.03f + 8, 2, 404) + fine * 0.15f, -0.5f, -0.05f);
    out = out.lerp(snow, bw[B_SNOW] * cover * (0.12f + 0.88f * sstep(normalY, 0.62f, 0.84f)) * (1 - pm * 0.6f) * (1 - tq * 0.5f));
  }
  out = out.offsetHSL(0, 0, fine * 0.03f);
  return out;
}

std::vector<std::vector<Vec3>> fenceLines() {
  std::vector<std::vector<Vec3>> out;
  for (const Road& r : ROADS) {
    for (int side : {-1, 1}) {
      std::vector<Vec3> run;
      for (size_t i = 1; i + 1 < r.pts.size(); i++) {
        float x = r.pts[i][0], z = r.pts[i][1];
        float dx = r.pts[i + 1][0] - r.pts[i - 1][0], dz = r.pts[i + 1][1] - r.pts[i - 1][1];
        float L = std::max(1e-4f, hypot2(dx, dz));
        float nx = (-dz / L) * side, nz = (dx / L) * side;
        float y = getTerrainHeight(x, z);
        float drop = y - getTerrainHeight(x + nx * 8, z + nz * 8);
        float fx = x + nx * 3.4f, fz = z + nz * 3.4f;
        if (drop > 3.2f && hypot2(fx, fz) > SETTLEMENT_RADIUS + 20 && riverMask(fx, fz) < 0.01f && lakeAt(fx, fz, 4) < 0) run.push_back({fx, getTerrainHeight(fx, fz), fz});
        else { if (run.size() > 2) out.push_back(run); run.clear(); }
      }
      if (run.size() > 2) out.push_back(run);
    }
  }
  return out;
}

// v1.3.29: the far mountain ring uses a real hydraulically eroded heightmap (TerraKit "Matterhorn Ridge", MIT licence,
// assets/textures/terrakit_ridge.r16: 1008 x 1008 16-bit, 4 m texels) instead of ridged noise: proper watersheds,
// gullies and spurs. It is prefiltered to 8 m (the ring mesh samples every ~10 m) and read mirror-repeated in a turned
// frame, so the 4 km tile wraps the 7 km ring without seams or lining up with the map axes.
static std::vector<float> g_tk;
static int g_tkN = 0;
static bool loadTerraKit() {
  if (g_tkN) return true;
  FILE* f = std::fopen(platform::assetPath("textures/terrakit_ridge.r16").c_str(), "rb");
  if (!f) return false;
  std::vector<uint16_t> raw((size_t)1008 * 1008);
  size_t got = std::fread(raw.data(), 2, raw.size(), f);
  std::fclose(f);
  if (got != raw.size()) return false;
  const int N = 504;
  g_tk.assign((size_t)N * N, 0);
  for (int j = 0; j < N; j++)
    for (int i = 0; i < N; i++) {
      float s = 0;
      for (int b = 0; b < 2; b++) for (int a = 0; a < 2; a++) s += raw[(size_t)(j * 2 + b) * 1008 + i * 2 + a];
      g_tk[(size_t)j * N + i] = s / (4 * 65535.0f);
    }
  g_tkN = N;
  return true;
}
static float terraKitAt(float x, float z) {
  const float ca = std::cos(0.37f), sa = std::sin(0.37f), texel = 8.0f;
  float u = (x * ca - z * sa) / texel + 131.0f, v = (x * sa + z * ca) / texel + 57.0f;
  auto mir = [&](float q) { float p = std::fmod(q, 2.0f * (g_tkN - 1)); if (p < 0) p += 2.0f * (g_tkN - 1); return p > g_tkN - 1 ? 2.0f * (g_tkN - 1) - p : p; };
  u = mir(u); v = mir(v);
  int i0 = std::min((int)u, g_tkN - 2), j0 = std::min((int)v, g_tkN - 2);
  float fu = u - i0, fv = v - j0;
  auto H = [&](int i, int j) { return g_tk[(size_t)j * g_tkN + i]; };
  return lerpf(lerpf(H(i0, j0), H(i0 + 1, j0), fu), lerpf(H(i0, j0 + 1), H(i0 + 1, j0 + 1), fu), fv);
}

// v1.3.31 real map: the great range on the horizon. The real peaks out to 30 km (Swargarohini, Bandarpunch and their
// neighbours, 5,000-6,300 m), squashed less with distance (0.55 near, 0.85 far) so they tower as they do from the
// valley. Drawn after the sky with depth clamping (it lies past the far plane): rows go outer to inner so nearer ridges
// paint over farther ones. Where the source tile has no data (south of 31 N) a noise range stands in.
MeshData buildFarRing() {
  MeshData d;
  d.fmt = VFmt::P3C4N4;
  if (!RM.ok || RM.far.empty()) return d;
  const int A = 900, Rn = 96;
  const float r0 = 2330, r1 = 29000;
  static const Color forest = Color::hex("2f5a24"), rockDark = Color::hex("57534d"), rock = Color::hex("7f7b74"), snow = Color::hex("eef3f7");
  std::vector<Vec3> pos((size_t)(A + 1) * (Rn + 1));
  std::vector<uint32_t> col(pos.size());
  for (int j = 0; j <= Rn; j++) {
    float t = (float)j / Rn, rr = r0 + (r1 - r0) * std::pow(t, 1.7f);
    float vs = lerpf(RM.vs, 0.85f, sstep(rr, 4000.0f, 16000.0f));
    for (int i = 0; i <= A; i++) {
      float a = (float)i / A * TAU, x = std::cos(a) * rr, z = std::sin(a) * rr;
      bool ok;
      float e = farRaw(x, z, ok);
      if (!ok) e = 3000.0f + ridged(x * 0.00025f + 3, z * 0.00025f - 1, 5, 77) * 2300.0f;   // stand-in range
      float y = (e - RM.ref) * vs;
      if (t > 0.94f) y *= 1 - (t - 0.94f) / 0.06f * 0.5f;
      size_t k = (size_t)j * (A + 1) + i;
      pos[k] = {x, y, z};
      bool o2; float ex = farRaw(x + 150, z, o2), ez = farRaw(x, z + 150, o2);
      float sl = ok && o2 ? hypot2(ex - e, ez - e) / 150.0f : 0.5f;
      float sn = sstep(e, 4250.0f + valueNoise(x * 0.001f, z * 0.001f, 23) * 450.0f, 4750.0f) * (1 - 0.8f * sstep(sl, 0.7f, 1.3f));   // snow on the high tops, dark rock on the steep faces
      Color c = forest.lerp(rockDark, sstep(e, 3300, 3700)).lerp(rock, sstep(e, 3700, 4300) * 0.6f).lerp(snow, sn);
      col[k] = c.packSrgb();
    }
  }
  std::vector<Vec3> nrm(pos.size(), Vec3(0, 0, 0));
  for (int j = Rn - 1; j >= 0; j--)   // outer rows first: painter's order for the depth-clamped pass
    for (int i = 0; i < A; i++) {
      uint32_t a = j * (A + 1) + i, b = a + 1, c = a + A + 1, e2 = c + 1;
      uint32_t tri[6] = {a, b, c, b, e2, c};
      for (int q = 0; q < 6; q += 3) {
        Vec3 n = (pos[tri[q + 1]] - pos[tri[q]]).cross(pos[tri[q + 2]] - pos[tri[q]]);
        for (int w = 0; w < 3; w++) nrm[tri[q + w]] += n;
        d.idx.push_back(tri[q]); d.idx.push_back(tri[q + 1]); d.idx.push_back(tri[q + 2]);
      }
    }
  d.verts.resize(pos.size() * sizeof(VtxP3C4N4));
  VtxP3C4N4* v = (VtxP3C4N4*)d.verts.data();
  for (size_t k = 0; k < pos.size(); k++) {
    Vec3 n = nrm[k].normalized();
    if (n.y < 0) n = -n;
    v[k].p[0] = pos[k].x; v[k].p[1] = pos[k].y; v[k].p[2] = pos[k].z;
    v[k].c = col[k];
    v[k].n[0] = (int8_t)std::lround(n.x * 127); v[k].n[1] = (int8_t)std::lround(n.y * 127); v[k].n[2] = (int8_t)std::lround(n.z * 127); v[k].n[3] = 0;
    d.bmin = Vec3(std::min(d.bmin.x, pos[k].x), std::min(d.bmin.y, pos[k].y), std::min(d.bmin.z, pos[k].z));
    d.bmax = Vec3(std::max(d.bmax.x, pos[k].x), std::max(d.bmax.y, pos[k].y), std::max(d.bmax.z, pos[k].z));
  }
  d.vertexCount = (int)pos.size();
  return d;
}

MeshData buildBackdrop() {
  const int A = 960, Rn = 128;   // v1.1.1: finer far mountains (was 720 x 96): the silhouettes stop reading as facets
  const float r0 = MAP_HALF - 2, r1 = RM.ok ? 2450.0f : 3600.0f;   // real map: the far ring (buildFarRing) carries on past the camera's far plane
  static const Color forest = Color::hex("2f5a24"), rockDark = Color::hex("57534d"), rock = Color::hex("7f7b74"), rockWarm = Color::hex("8c7c6a"), snow = Color::hex("eef3f7");
  MeshData d;
  d.fmt = VFmt::P3C4N4;
  std::vector<Vec3> pos((size_t)(A + 1) * (Rn + 1));
  std::vector<uint32_t> col(pos.size());
  const bool tk = loadTerraKit() && !std::getenv("HW_NOTERRAKIT");   // v1.3.29: asset not shipped (the noise range read better at backdrop resolution): noise path
  for (int j = 0; j <= Rn; j++) {
    float t = (float)j / Rn;
    float rr = r0 + (r1 - r0) * std::pow(t, 1.5f);
    for (int i = 0; i <= A; i++) {
      float a = (float)i / A * TAU;
      float x = std::cos(a) * rr, z = std::sin(a) * rr;
      float ridge, y, gul = 1.0f;
      float env = std::sin(std::min(1.0f, t * 1.25f) * PI);
      ridge = ridged(x * 0.0026f + 5, z * 0.0026f - 3, 6, 71);
      float crag = ridged(x * 0.011f - 2, z * 0.011f + 7, 4, 13);
      if (tk) {   // v1.3.29: the noise range keeps the jagged skyline; the eroded TerraKit relief is laid over it
        float hm = clampf((terraKitAt(x, z) - 0.12f) * 1.35f, 0, 1);
        ridge = clampf(ridge * 0.7f + hm * 0.45f, 0, 1);
        y = 140 + env * (80 + std::pow(ridge, 1.6f) * 450 + crag * 40 * sstep(ridge, 0.25f, 0.7f)) + (1 - t) * 70;
      } else {
        y = 140 + env * (80 + std::pow(ridge, 1.7f) * 420 + crag * 55 * sstep(ridge, 0.25f, 0.7f)) + (1 - t) * 70;
        // erosion: gullies running down the faces (radial stripes in polar space) and a little scree at their feet
        gul = ridged(a * 26.0f + valueNoise(x * 0.004f, z * 0.004f, 5) * 3.0f, rr * 0.0035f, 3, 211);
        float steepish = sstep(ridge, 0.2f, 0.65f) * env;
        y -= (1.0f - gul) * 34.0f * steepish * sstep(y, 160, 260);
      }
      float realE = 0;
      if (RM.ok) {   // v1.3.30: the real mountains round the Supin valley, squashed like the map near it and less so far out
        realE = demRaw(x, z);
        float vs = RM.vs;   // v1.3.31: same squash as the map (0.55)
        float rs = hypot2(demRaw(x + 30, z) - demRaw(x - 30, z), demRaw(x, z + 30) - demRaw(x, z - 30)) / 60.0f;   // real slope (rise/run)
        // the 20 m DEM is smooth at this size: rock ribs and gullies on the steep high faces
        float rib = ridged(x * 0.006f + 2, z * 0.006f - 7, 3, 213);
        y = (realE - RM.ref) * vs + (crag * 14.0f + rib * 40.0f) * sstep(realE, 2800, 3600) * sstep(rs, 0.35f, 0.85f);
        ridge = sstep(realE, 2900.0f, 4100.0f);
        gul = 1.0f - 0.6f * sstep(rs, 0.7f, 1.2f) * sstep(rib, 0.4f, 0.8f);   // steep ribs shed their snow
        crag = rs;
      }
      if (t > 0.92f && !RM.ok) y *= 1 - (t - 0.92f) / 0.08f * 0.6f;   // (real map: the far ring carries on, no fall-off rim)
      float edge = getTerrainHeight(std::cos(a) * r0, std::sin(a) * r0) - 0.6f;
      y = lerpf(edge, std::max(y, edge), sstep(t, 0, 0.1f));
      // v1.3.31: the ring starts at a circle, the ground grid is a square: in the square's corners keep the ring under
      // the ground (on the real map it stood over the corner cliffs as a green roof)
      if (RM.ok && std::fabs(x) < -GRID_MIN - 2 && std::fabs(z) < -GRID_MIN - 2) y = std::min(y, getTerrainHeight(x, z) - 2.5f);
      size_t k = (size_t)j * (A + 1) + i;
      pos[k] = {x, y, z};
      float sn = sstep(y, 250 + ridge * 50, 340) * (0.55f + 0.45f * sstep(ridge, 0.2f, 0.6f));
      // rock strata: horizontal bands of darker and warmer stone across the faces
      float band = 0.5f + 0.5f * std::sin(y * 0.11f + valueNoise(x * 0.006f, z * 0.006f, 17) * 4.0f);
      Color rk = rock.lerp(rockDark, sstep(band, 0.65f, 0.9f) * 0.55f).lerp(rockWarm, sstep(band, 0.0f, 0.2f) * 0.35f);
      sn *= 0.75f + 0.25f * gul;  // snow lingers in the gullies, thinner on the ribs between
      if (RM.ok) sn = sstep(realE, 4050.0f + valueNoise(x * 0.004f, z * 0.004f, 19) * 350.0f, 4450.0f) * (1 - 0.75f * sstep(crag, 0.8f, 1.4f)) * gul;   // real snowline ~3,800 m; cliffs stay dark
      Color c = RM.ok ? forest.lerp(rockDark, sstep(realE, 3150, 3450)).lerp(rk, sstep(realE, 3350, 3700) * 0.7f).lerp(snow, sn)
                      : forest.lerp(rockDark, sstep(y, 100, 150)).lerp(rk, sstep(y, 140, 200) * 0.7f).lerp(rockWarm, sstep(ridge, 0.3f, 0.7f) * 0.3f).lerp(snow, sn);
      col[k] = c.packSrgb();
    }
  }
  {  // v1.1.4: pick the highest peak in each 30-degree sector of the far range
    BACKDROP_PEAKS.clear();
    for (int sct = 0; sct < 12; sct++) {
      Vec3 best(0, -1e9f, 0);
      for (int j = Rn / 5; j < Rn * 4 / 5; j++)
        for (int i = sct * A / 12; i < (sct + 1) * A / 12; i++) { const Vec3& q = pos[(size_t)j * (A + 1) + i]; if (q.y > best.y) best = q; }
      if (best.y > 300) BACKDROP_PEAKS.push_back(best);
    }
  }
  std::vector<Vec3> nrm(pos.size(), Vec3(0, 0, 0));
  for (int j = 0; j < Rn; j++)
    for (int i = 0; i < A; i++) {
      uint32_t a = j * (A + 1) + i, b = a + 1, c = a + A + 1, e = c + 1;
      uint32_t tri[6] = {a, b, c, b, e, c};
      for (int t = 0; t < 6; t += 3) {
        Vec3 n = (pos[tri[t + 1]] - pos[tri[t]]).cross(pos[tri[t + 2]] - pos[tri[t]]);
        for (int q = 0; q < 3; q++) nrm[tri[t + q]] += n;
        d.idx.push_back(tri[t]); d.idx.push_back(tri[t + 1]); d.idx.push_back(tri[t + 2]);
      }
    }
  d.verts.resize(pos.size() * sizeof(VtxP3C4N4));
  VtxP3C4N4* v = (VtxP3C4N4*)d.verts.data();
  for (size_t k = 0; k < pos.size(); k++) {
    Vec3 n = nrm[k].normalized();
    if (n.y < 0) n = -n;
    v[k].p[0] = pos[k].x; v[k].p[1] = pos[k].y; v[k].p[2] = pos[k].z;
    v[k].c = col[k];
    v[k].n[0] = (int8_t)std::lround(n.x * 127); v[k].n[1] = (int8_t)std::lround(n.y * 127); v[k].n[2] = (int8_t)std::lround(n.z * 127); v[k].n[3] = 0;
    d.bmin = Vec3(std::min(d.bmin.x, pos[k].x), std::min(d.bmin.y, pos[k].y), std::min(d.bmin.z, pos[k].z));
    d.bmax = Vec3(std::max(d.bmax.x, pos[k].x), std::max(d.bmax.y, pos[k].y), std::max(d.bmax.z, pos[k].z));
  }
  d.vertexCount = (int)pos.size();
  return d;
}

}  // namespace world
