#pragma once
#include "../core/math.h"
#include "../gfx/gfx.h"
#include <vector>
#include <string>
#include <array>

// The first map was a 1200 m square (CORE_HALF). The world was later widened to MAP_HALF by adding grid rows on
// every side at the same spacing, so every old grid point - and with it every saved position - is where it was.
constexpr float MAP_HALF = 832.5f;   // 2x the first map's area (a 4x version, MAP_HALF 1220 / 1024 segments, was built in 0.9.21)
constexpr float CORE_HALF = 600.0f;
constexpr int CORE_ROADS = 9, CORE_LAKES = 2;   // roads and lakes of the first map (saved relics were placed against these)
constexpr float SETTLEMENT_RADIUS = 18.0f;
constexpr float PLATEAU = 19.0f;
constexpr int TERRAIN_SEGMENTS = 704;
constexpr float GRID_SIZE = MAP_HALF * 2 + 40;
constexpr float GRID_STEP = GRID_SIZE / TERRAIN_SEGMENTS;
constexpr float GRID_MIN = -GRID_SIZE / 2;
constexpr int GRID_N = TERRAIN_SEGMENTS + 1;

using P2 = std::array<float, 2>;

struct Summit { std::string name; float x, z, h, r; };

struct RiverHit {
  float d = 1e9f;
  float s = 0;
  float wy = -1e9f;
  float hw = 7;
  float depth = 1;
  float tx = 0, tz = 1;
  float cx = 0, cz = 0;
  float flow = 0;
};

struct River {
  std::vector<P2> pts;
  std::vector<float> cum;
  std::vector<float> wy, hw, depth, rapid;
  float len = 0;
  P2 head{0, 0};
};

struct Lake { std::string name; float x, z, r, level, depth; };

enum class FeatKind { Stairs, Gap, Pillars };
struct FeatSpec { FeatKind kind; float at; int n = 5; float w = 4; float pr = 0; };
struct Feat { FeatKind kind; float s, len, rise; int n; float w, pr; };

struct Route {
  std::string name;
  int peak;
  std::vector<P2> pts;
  std::vector<float> cum;
  float len, h0, h1, g, top;
  std::vector<Feat> feats;
  float minX, maxX, minZ, maxZ;
};

struct Road {
  std::vector<P2> pts;
  std::vector<float> cum, hs;
  float minX, maxX, minZ, maxZ;
};

struct Step { float x, z, dx, dz, hl, hw, top, bottom; };
struct Gap { float x, z, dx, dz, hl, base, rx, rz, yaw; bool pillars; };
struct Shrine { std::string name; float x, z, y, yaw; };

struct PathHit { float rd = 99, rh = 0, td = 99, th = 0, td2 = 99, th2 = 0, cap = 1e9f; int rid = -1; };

// outer lands: the country beyond the first valley's mountain wall
enum Biome { B_VALE, B_CRAG, B_SNOW, B_FERN, B_MEADOW, B_COUNT };
struct Place { std::string name; float x, z; };

namespace world {
extern std::vector<Place> PLACES;
float outerWeight(float x, float z);                 // 0 in the first valley and its wall, 1 in the outer lands
void biomeWeights(float x, float z, float* w);       // B_COUNT weights, summing to outerWeight
float corePathDistance(float x, float z);            // distance to the first map's roads only
extern std::vector<Summit> SUMMITS;
extern std::vector<Vec3> BACKDROP_PEAKS;
extern std::vector<Road> ROADS;
extern std::vector<Route> ROUTES;
extern std::vector<Step> STEPS;
extern std::vector<Gap> GAPS;
extern std::vector<Shrine> SHRINES;
extern std::vector<Lake> LAKES;
extern River RIVER;
extern P2 BRIDGE_SITE;
extern float BRIDGE_ROT;
extern P2 FORD_SITE;
extern P2 FALL_DIR;                                   // from the river head into the cliff the falls come over
struct Poi { std::string kind, name; float x, z, y, yaw; };   // v1.3.31 real map: ruined hamlets, shepherds' camps, cairns
extern std::vector<Poi> POIS;
extern std::vector<River> STREAMS;                    // v1.3.31: side streams (narrow, shallow; carved into gullies)
bool realMap();

void generate();
const std::vector<float>& heightGrid();
const std::vector<uint32_t>& colorGrid();

float getTerrainHeight(float x, float z);
float slopeAt(float x, float z);
float localSlope(float x, float z);
float valleyRadius(float x, float z);
P2 outerPoint(float a, float past);   // a point at angle a, `past` metres beyond the first valley's edge
float mountainFactor(float x, float z);
float forestDensity(float x, float z);
RiverHit riverQuery(float x, float z);
float riverMask(float x, float z);
float streamDist(float x, float z, float* wy = nullptr, float* hw = nullptr);   // distance to the nearest side stream's centre
float waterHeightAt(float x, float z);
int lakeAt(float x, float z, float margin = 0);
float lakeDist(const Lake& L, float x, float z);  // distance with a ragged shoreline (shore at L.r)
PathHit pathQuery(float x, float z);
float pathDistance(float x, float z);
float nearRoute(float x, float z);
float pathMask(float x, float z);
float routeHeightAt(const Route& r, float s);
void routePoint(const Route& r, float s, float& x, float& z, float& dx, float& dz);
float stepHeightAt(float x, float z, float h);
const Gap* gapAt(float x, float z, float feet);
Color terrainColor(float x, float z, float h, float normalY);
std::vector<std::vector<Vec3>> fenceLines();
MeshData buildBackdrop();
MeshData buildFarRing();   // v1.3.31 real map: the range on the horizon, 2.5-29 km (empty on the old map)
float terrainHeightRaw(float x, float z);
float naturalHeightAt(float x, float z);
}  // namespace world
static_assert(GRID_SIZE == 1705.0f && GRID_MIN == -852.5f, "envUV() in glsl.h and grass.cpp hard-code the grid extent");
static_assert(GRID_STEP == 2.421875f, "grid spacing must stay 1240/512 so old grid points keep their place");
