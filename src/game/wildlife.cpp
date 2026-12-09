#include "player.h"
#include <map>
#include "secrets.h"
#include <functional>
#include "skills.h"
#include "../render/water.h"
#include "../render/skinned.h"
#include "extras.h"
#include "village.h"
#include "../render/sky.h"
#include "buildings.h"
#include <unordered_map>
#include "wildlife.h"
#include "secrets.h"
#include <functional>
#include "economy.h"
#include "season.h"
#include "fx.h"
#include "../world/terrain.h"
#include "../world/forest.h"
#include "../models/models.h"
#include "../render/render.h"
#include "../models/shape.h"
#include "../audio/audio.h"
#include <memory>
#include <algorithm>

namespace {

enum AState { S_GRAZE, S_WALK, S_ALERT, S_FLEE, S_CHARGE, S_DOWNED, S_STALK, S_CHASE, S_ATTACK, S_POUNCE, S_RETREAT, S_HUNT, S_FEED, S_RAID };

struct Hear { float still, crouch, walk, sprint; };
struct Spec { const char* name; float hp, walk, run; Hear hear; int herdLo, herdHi, groups; float gait, grazePitch; Cost yields; };
const Spec SPEC[SP_COUNT] = {
    {"Deer", 80, 1.25f, 9.5f, {11, 8, 22, 36}, 3, 3, 4, 3.1f, 1.05f, {{"deer_pelt", 2}, {"bone", 2}, {"sinew", 1}, {"food", 6}}},
    {"Wild Boar", 140, 0.95f, 7.5f, {8, 6, 16, 28}, 2, 3, 5, 4.2f, 0.55f, {{"boar_hide", 2}, {"bone", 3}, {"sinew", 1}, {"food", 8}}},
    {"Mountain Goat", 70, 1.1f, 8.6f, {13, 9, 25, 40}, 2, 3, 5, 3.4f, 0.85f, {{"goral_horn", 2}, {"bone", 2}, {"sinew", 1}, {"food", 5}}},
    {"Himalayan Wolf", 220, 1.5f, 9.8f, {14, 10, 26, 40}, 3, 4, 3, 3.4f, 0.5f, {{"wolf_fur", 2}, {"bone", 3}, {"sinew", 2}, {"food", 3}}},
    {"Black Bear", 520, 1.0f, 8.2f, {9, 7, 18, 30}, 1, 1, 3, 2.6f, 0.6f, {{"bear_hide", 2}, {"bone", 5}, {"sinew", 3}, {"food", 12}}},
    {"Leopard", 260, 1.2f, 11, {12, 9, 24, 38}, 1, 1, 3, 3.6f, 0.4f, {{"leopard_pelt", 1}, {"bone", 3}, {"sinew", 2}, {"food", 3}}},
};

struct PredDef { float sight, reach, dmg, cd, windup, pounce, score, growl; };
const PredDef PREDS[3] = {
    {30, 1.7f, 18, 1.1f, 0.35f, 0, 300, 140},   // wolf bite 18 (was 12)
    {20, 2.2f, 42, 1.8f, 0.6f, 0, 600, 70},     // bear swipe 42 (was 28)
    {24, 1.8f, 24, 1.0f, 0.3f, 9, 450, 110},    // leopard 24 (was 16); pounce x1.5
};
const PredDef* PRED(Species sp) { return sp >= SP_WOLF ? &PREDS[sp - SP_WOLF] : nullptr; }
#define VILLAGE_SAFE settlementSafe()  // grows as the settlement expands

}  // namespace

struct Herd {
  Species sp;
  float ax, az;
  int size;
  std::vector<Animal*> members;
  float respawnT = 0, calmT = 0;
  float tx = 0, tz = 0, migT = 0;
  bool migrating = false;
  float slow = 0;  // far-herd update throttle
};

namespace {

bool g_cloak = false;  // player owns the leopard cloak (refreshed each update)
std::vector<std::unique_ptr<Herd>> herds;
// danger memory: places where the player hunted. Prey herds avoid them for a few in-game hours (game clock seconds)
struct Danger { float x, z, until; };
std::vector<Danger> g_danger;
void markDanger(float x, float z) {
  for (auto& d : g_danger) if (hypot2(d.x - x, d.z - z) < 25) { d.until = E.clock + 420; return; }
  g_danger.push_back({x, z, E.clock + 420});
}
float dangerAt(float x, float z) {
  float s = 0;
  for (auto& d : g_danger) if (d.until > E.clock) { float r = hypot2(d.x - x, d.z - z); if (r < 70) s += 1 - r / 70; }
  return s;
}
std::vector<std::unique_ptr<Animal>> animals;
int nextId = 1;
bool raidRepelled = false;
int raidStartN = 0;
void spotted() { if (audio::dangerSting()) popup("SPOTTED!", rgbHex("#ef4444")); }
bool hasWatchtower() { for (auto& b : A.buildings) if (b.built && b.type == "watchtower") return true; return false; }
std::vector<Animal*> raidPack;
float lastHour = -1, coldWarned = 0;

bool walkable(float x, float z) {
  if (std::fabs(x) > MAP_HALF - 8 || std::fabs(z) > MAP_HALF - 8) return false;
  float h = world::getTerrainHeight(x, z);
  if (h < -0.55f || h > (x * x + z * z > 700.0f * 700.0f ? 92.0f : 48.0f)) return false;   // the outer uplands are open country; the old valley's peaks are not
  if (world::lakeAt(x, z) >= 0) return false;
  float sx = world::getTerrainHeight(x + 1.2f, z) - world::getTerrainHeight(x - 1.2f, z);
  float sz = world::getTerrainHeight(x, z + 1.2f) - world::getTerrainHeight(x, z - 1.2f);
  return sx * sx + sz * sz < 2.6f;
}

// habitat is precomputed once on a 4 m grid: herd placement and migration used to run ~10 terrain/river/path
// queries per candidate spot, every time a herd moved
struct HabCell { float h, f; bool ok; };
const float HAB_STEP = 4.0f;
const int HAB_N = (int)(MAP_HALF * 2 / HAB_STEP) + 1;
std::vector<HabCell> g_hab;
const HabCell& habAt(float x, float z) {
  if (g_hab.empty()) {
    g_hab.resize((size_t)HAB_N * HAB_N);
    for (int j = 0; j < HAB_N; j++)
      for (int i = 0; i < HAB_N; i++) {
        float cx = -MAP_HALF + i * HAB_STEP, cz = -MAP_HALF + j * HAB_STEP;
        HabCell& c = g_hab[(size_t)j * HAB_N + i];
        c.ok = walkable(cx, cz) && world::riverMask(cx, cz) <= 0.02f && world::pathDistance(cx, cz) >= 4;
        c.h = world::getTerrainHeight(cx, cz);
        c.f = world::forestDensity(cx, cz);
      }
  }
  int i = std::max(0, std::min(HAB_N - 1, (int)std::lround((x + MAP_HALF) / HAB_STEP)));
  int j = std::max(0, std::min(HAB_N - 1, (int)std::lround((z + MAP_HALF) / HAB_STEP)));
  return g_hab[(size_t)j * HAB_N + i];
}

// baked routine spots (from the habitat grid): drinking places on river banks and lake shores, beds in thick forest
std::vector<std::pair<float, float>> g_drink, g_bed;
void buildSpots() {
  if (!g_drink.empty() || !g_bed.empty()) return;
  habAt(0, 0);
  for (int j = 2; j < HAB_N - 2; j += 2)
    for (int i = 2; i < HAB_N - 2; i += 2) {
      const HabCell& c = g_hab[(size_t)j * HAB_N + i];
      if (!c.ok) continue;
      float x = -MAP_HALF + i * HAB_STEP, z = -MAP_HALF + j * HAB_STEP;
      bool water = false;
      for (int k = 0; k < 8 && !water; k++) {
        float a = k * 0.785f, wx = x + std::cos(a) * 7, wz = z + std::sin(a) * 7;
        water = world::waterHeightAt(wx, wz) > world::getTerrainHeight(wx, wz) + 0.1f;
      }
      if (water) g_drink.push_back({x, z});
      else if (c.f > 0.65f && world::slopeAt(x, z) < 0.35f && (i + j) % 6 == 0) g_bed.push_back({x, z});
    }
}
const std::vector<std::pair<float, float>>& drinkSpots() { buildSpots(); return g_drink; }
const std::vector<std::pair<float, float>>& bedSpots() { buildSpots(); return g_bed; }

float habitatScore(Species sp, float x, float z) {
  const HabCell& hc = habAt(x, z);
  if (!hc.ok || !walkable(x, z)) return -1;  // grid for the cheap reject, exact check only for survivors
  float h = hc.h;
  float f = hc.f;
  if (sp == SP_DEER) return (1 - f) * 1.2f + (h < 24 ? 0.5f : 0);
  if (sp == SP_BOAR) return f * 1.4f + (h < 22 ? 0.3f : 0);
  float far = hypot2(x, z) > 95 ? 0 : -3;
  if (sp == SP_WOLF) return far + f * 0.8f + (1 - f) * 0.4f + (h > 14 ? 0.4f : 0);
  if (sp == SP_BEAR) return far + f * 1.6f;
  if (sp == SP_LEOPARD) return far + (h > 20 ? 1 + h / 35 : h / 35) + f * 0.3f;
  return h > 18 ? 1 + h / 40 : h / 30;
}

Animal* makeAnimal(Species sp, Herd* herd, float x, float z, Rng* rnd) {
  auto r = [&] { return rnd ? rnd->next() : randf(); };
  auto a = std::make_unique<Animal>();
  Animal& A0 = *a;
  A0.id = nextId++;
  A0.sp = sp;
  A0.herd = herd;
  A0.x = x;
  A0.z = z;
  A0.y = world::getTerrainHeight(x, z);
  A0.yaw = r() * TAU;
  A0.speed = 0;
  A0.state = S_GRAZE;
  A0.t = 1 + r() * 6;
  A0.hp = SPEC[sp].hp;
  A0.tx = x;
  A0.tz = z;
  A0.phase = r() * 6;
  A0.pv = false;
  A0.pitch = SPEC[sp].grazePitch;
  A0.aware = 0; A0.fall = 0; A0.downT = 0;
  A0.steerYaw = A0.yaw;
  A0.steerT = 0;
  A0.charged = false;
  A0.slow = 0; A0.cd = 0;
  A0.prey = nullptr;
  A0.leap = 0; A0.rear = 0;
  A0.hunger = 20 + r() * 60;
  A0.lunge = 0;
  A0.raid = false;
  Animal* p = a.get();
  animals.push_back(std::move(a));
  herd->members.push_back(p);
  return p;
}

const float PROBES[11] = {0, 0.45f, -0.45f, 0.9f, -0.9f, 1.4f, -1.4f, 2.0f, -2.0f, 2.7f, -2.7f};

float steer(Animal* a, float want, float dt) {
  // stuck check: wanting to move but barely moved for 1.5 s -> commit to a sideways detour for a moment
  a->stuckT += dt;
  if (a->stuckT > 1.5f) {
    float moved = std::fabs(a->x - a->stuckX) + std::fabs(a->z - a->stuckZ);
    bool pinned = std::fabs(a->speed) > 0.3f && moved < 0.35f;
    a->stuckT = 0; a->stuckX = a->x; a->stuckZ = a->z;
    if (pinned) {
      a->steerYaw = want + (randf() < 0.5f ? 1.0f : -1.0f) * (1.6f + randf() * 0.9f);
      a->steerT = 1.2f;
      return a->steerYaw;
    }
  }
  a->steerT -= dt;
  if (a->steerT <= 0) {
    a->steerT = 0.25f;
    float look = 2.5f + a->speed * 0.45f;
    a->steerYaw = want + PI;
    for (float off : PROBES) {
      float ang = want + off;
      float px = a->x + std::sin(ang) * look, pz = a->z + std::cos(ang) * look;
      float mx = a->x + std::sin(ang) * look * 0.5f, mz = a->z + std::cos(ang) * look * 0.5f;
      // terrain AND the trunks, rocks, stumps and fallen logs in the way (probe ahead and halfway)
      if (walkable(px, pz) && !forest::obstacleAt(px, pz, 0.5f) && !forest::obstacleAt(mx, mz, 0.5f)) {
        a->steerYaw = ang;
        break;
      }
    }
  }
  return a->steerYaw;
}

void panicHerd(Herd* h, float fx, float fz) {
  for (Animal* m : h->members) {
    if (m->state == S_DOWNED) continue;
    if (m->state != S_CHARGE) {
      m->state = S_FLEE;
      m->t = 5 + randf() * 3;
    }
    m->aware = 1.2f;
    m->tx = fx;
    m->tz = fz;
  }
  h->calmT = 0;
}

float hearingRadius(Species sp) {
  auto& p = E.player;
  const Hear& H = SPEC[sp].hear;
  float r = p.sprinting ? H.sprint : p.moving ? (p.crouching ? H.crouch : H.walk) : p.crouching ? H.crouch * 0.6f : H.still;
  if (E.isNight) r *= 0.75f;
  return r * skills::noiseMult();
}

void updatePredator(Animal* a, float dt);

void hurtPlayer(Animal* a, float dmg);
// animals wading through a river or lake leave ripples (and splash when they run)
static void wadeRipple(const Animal* a, float d, float dt) {
  float sp = std::fabs(a->speed);
  if (d > 70 || sp < 0.3f) return;
  float period = sp > 4 ? 0.22f : 0.45f;
  if (std::fmod(E.clock + a->id * 0.37f, period) >= dt) return;
  float ws = world::waterHeightAt(a->x, a->z);
  if (ws < world::getTerrainHeight(a->x, a->z) + 0.1f) return;
  water::ripple(a->x, ws, a->z, 0.6f + std::min(0.6f, sp * 0.08f), sp > 4 ? 0.7f : 0.1f);
}

void updateAnimal(Animal* a, float dt) {
  if (PRED(a->sp)) { updatePredator(a, dt); return; }
  const Spec& S = SPEC[a->sp];
  const Vec3& p = E.player.pos;
  if (a->state == S_DOWNED) {
    a->fall = std::min(1.0f, a->fall + dt * 2.2f);
    a->speed = 0;
    a->downT += dt;
    return;
  }
  float dx = p.x - a->x, dz = p.z - a->z;
  float d = hypot2(dx, dz);
  float toPlayer = std::atan2(dx, dz);
  float R = hearingRadius(a->sp);
  float gain = d < R ? (1 - d / R) * 2.4f : -0.3f;
  auto& n = E.noise;
  if (E.clock - n.t < 0.15f && hypot2(n.x - a->x, n.z - a->z) < n.r) gain += 6;
  a->aware = clampf(a->aware + gain * dt, 0, 1.2f);
  switch (a->state) {
    case S_GRAZE: {
      a->speed = std::max(0.0f, a->speed - dt * 3);
      a->pitch += (S.grazePitch - a->pitch) * std::min(1.0f, dt * 3);
      a->t -= dt;
      if (a->t <= 0) {
        float ang = randf() * TAU, r = 3 + randf() * 9;
        a->tx = a->herd->ax + std::cos(ang) * r;
        a->tz = a->herd->az + std::sin(ang) * r;
        a->state = S_WALK;
        a->t = 12;
      }
      break;
    }
    case S_WALK: {
      a->speed += (S.walk - a->speed) * std::min(1.0f, dt * 2);
      a->pitch += (0.15f - a->pitch) * std::min(1.0f, dt * 3);
      float want = std::atan2(a->tx - a->x, a->tz - a->z);
      a->yaw = turnToward(a->yaw, steer(a, want, dt), dt * 2.2f);
      a->t -= dt;
      if (hypot2(a->tx - a->x, a->tz - a->z) < 1.2f || a->t <= 0) {
        a->state = S_GRAZE;
        a->t = 3 + randf() * 8;
      }
      break;
    }
    case S_ALERT: {
      a->speed = std::max(0.0f, a->speed - dt * 5);
      a->pitch += (-0.25f - a->pitch) * std::min(1.0f, dt * 6);
      a->yaw = turnToward(a->yaw, toPlayer, dt * 3);
      if (a->aware >= 1) panicHerd(a->herd, p.x, p.z);
      else if (a->aware < 0.15f) {
        a->state = S_GRAZE;
        a->t = 2 + randf() * 4;
      }
      break;
    }
    case S_FLEE: {
      a->speed += (S.run - a->speed) * std::min(1.0f, dt * 3);
      a->pitch += (-0.1f - a->pitch) * std::min(1.0f, dt * 6);
      float away = std::atan2(a->x - a->tx, a->z - a->tz) + std::sin(E.clock * 1.7f + a->id) * 0.35f;
      a->yaw = turnToward(a->yaw, steer(a, away, dt), dt * 4.5f);
      a->t -= dt;
      if (a->t <= 0 && d > 55) {
        a->state = S_WALK;
        a->aware = 0.3f;
        a->t = 12;
        a->herd->calmT = 0.01f;
      }
      break;
    }
    case S_CHARGE: {
      a->speed += (8.5f - a->speed) * std::min(1.0f, dt * 4);
      a->pitch = 0.25f;
      a->yaw = turnToward(a->yaw, toPlayer, dt * 3.5f);
      a->t -= dt;
      if (d < 1.5f) {
        hurtPlayer(a, 14);  // tusks: the charge now hurts, not just knocks you back
        float dd = std::max(d, 0.1f);
        E.player.knock = Vec3(-dx / dd, 0, -dz / dd) * -11.0f;
        HudEvent e;
        e.kind = HudEvent::Knock;
        emitEvent(e);
        actions::notify("The boar slammed into you! Back off and line up another shot.");
        a->state = S_FLEE;
        a->tx = p.x; a->tz = p.z; a->t = 6;
      } else if (a->t <= 0) {
        a->state = S_FLEE;
        a->tx = p.x; a->tz = p.z; a->t = 5;
      }
      break;
    }
  }
  if ((a->state == S_GRAZE || a->state == S_WALK) && a->aware > 0.4f) {
    a->state = S_ALERT;
    a->t = 0;
  }
  for (Animal* m : a->herd->members) {
    if (m == a || m->state == S_DOWNED) continue;
    float sx = a->x - m->x, sz = a->z - m->z;
    float s2 = sx * sx + sz * sz;
    if (s2 < 2.6f && s2 > 1e-4f) {
      float s = std::sqrt(s2);
      a->x += (sx / s) * (1.6f - s) * dt * 2;
      a->z += (sz / s) * (1.6f - s) * dt * 2;
    }
  }
  a->x += std::sin(a->yaw) * a->speed * dt;
  a->z += std::cos(a->yaw) * a->speed * dt;
  if (d < 140) forest::resolveTreeCollision(a->x, a->z, 0.35f);
  wadeRipple(a, d, dt);
  a->x = clampf(a->x, -MAP_HALF + 6, MAP_HALF - 6);
  a->z = clampf(a->z, -MAP_HALF + 6, MAP_HALF - 6);
  a->y = world::getTerrainHeight(a->x, a->z);
  a->phase += dt * (0.6f + a->speed) * S.gait;
}

void playerDown(Animal* a) {
  auto& P = E.player;
  P.hp = P.maxHp * 0.6f;
  P.hurtT = E.clock;
  P.pos = {0, 1.7f, 9};
  P.knock = {0, 0, 0};
  P.velY = 0;
  for (auto& m : animals) {
    if (!PRED(m->sp) || m->state == S_DOWNED) continue;
    m->state = S_WALK; m->t = 12; m->tx = m->herd->ax; m->tz = m->herd->az; m->aware = 0;
  }
  popup("Overpowered", rgbHex("#f87171"));
  std::string nm = SPEC[a->sp].name;
  for (auto& c : nm) c = (char)std::tolower((unsigned char)c);
  actions::notify("The " + nm + " overpowered you. Villagers carried you back to the hearth. Heal up, crouch past predators, or bring friends of the arrow kind.");
}

// one voice per animal at a time: a new call waits until the last one has finished (no stacking when hit repeatedly)
std::map<int, float> g_voiceUntil;
bool voiceFree(const Animal* a, float len) {
  float& u = g_voiceUntil[a->id];
  if (E.clock < u) return false;
  u = E.clock + len;
  return true;
}

// where an animal's voice sits for the listener: distance gain, stereo side, and doppler from the closing speed
void voiceAt(const Animal* a, float& dd, float& gain, float& pan, float& rate) {
  const Vec3& p = E.player.pos;
  dd = hypot2(p.x - a->x, p.z - a->z);
  gain = 0.7f * std::min(1.0f, 3.0f / std::max(dd, 0.5f));   // real falloff: half as loud each time the distance doubles past 3 m
  float yaw = E.player.yaw, rx = std::cos(yaw), rz = -std::sin(yaw);
  pan = clampf(((a->x - p.x) * rx + (a->z - p.z) * rz) / std::max(dd, 1.0f), -1.0f, 1.0f);
  float ux = (p.x - a->x) / std::max(dd, 0.5f), uz = (p.z - a->z) / std::max(dd, 0.5f);
  float vs = a->speed * (std::sin(a->yaw) * ux + std::cos(a->yaw) * uz);   // animal moving toward you (+)
  float vl = -(player::velocity().x * ux + player::velocity().z * uz);     // you moving toward it (+)
  rate = clampf((343.0f + vl) / (343.0f - vs), 0.9f, 1.1f);
}

void hurtPlayer(Animal* a, float dmg) {
  auto& P = E.player;
  const Vec3& p = P.pos;
  float dx = p.x - a->x, dz = p.z - a->z;
  float d = std::max(0.1f, hypot2(dx, dz));
  if (E.world.gearArmour) dmg = std::max(1.0f, std::round(dmg * 0.6f));
  dmg = std::max(1.0f, std::round(dmg * skills::damageTaken()));
  P.hp = std::max(0.0f, P.hp - dmg);
  P.hurtT = E.clock;
  P.knock = Vec3(dx / d, 0, dz / d) * (a->sp == SP_BEAR ? 9.0f : 5.0f);
  HudEvent e;
  e.kind = HudEvent::Hurt;
  e.amount = dmg;
  emitEvent(e);
  {
    float dd, gain, pan, rate;   // the attacker's own bite / swipe / strike / charge sound, from where it is
    voiceAt(a, dd, gain, pan, rate);
    if (voiceFree(a, audio::animalVoiceLen(a->sp, 1)))
      audio::animalVoice(a->sp, 1, std::max(gain, 0.5f), pan, rate, dd / 343.0f);
  }
  if (P.hp <= 0) playerDown(a);
}

void growl(Animal* a, float minGain = 0.0f, bool chasing = false) {
  if (!PRED(a->sp) && a->sp != SP_BOAR) return;  // predators and boars have a voice
  const Vec3& p = E.player.pos;
  if (hypot2(p.x - a->x, p.z - a->z) > (chasing ? 45.0f : 35.0f)) return;
  // a pack calls once: the first wolf to notice you speaks for the herd, the rest stay quiet for a while
  if (a->sp == SP_WOLF && a->herd && !chasing) {
    static std::map<const void*, float> lastCall;
    float& t = lastCall[a->herd];
    if (t > 0 && E.clock - t < 12) return;
    t = E.clock;
  }
  float dd, gain, pan, rate;
  voiceAt(a, dd, gain, pan, rate);
  if (!voiceFree(a, audio::animalVoiceLen(a->sp, 0))) return;
  audio::animalVoice(a->sp, 0, std::max(gain, minGain), pan, rate, dd / 343.0f);   // arrives after the time sound takes to travel
}
// v0.9.81: an animal coming for you is heard from the moment it charges, not only once it lands a hit
void chaseCall(Animal* a) { a->chaseVoiceT = 0; growl(a, 0.35f, true); a->chaseVoiceT = 3.5f + randf() * 2.5f; }

void alertPack(Animal* a, int state) {
  for (Animal* m : a->herd->members) {
    if (m == a || m->state == S_DOWNED || m->state == S_RETREAT) continue;
    if (m->state == S_CHASE || m->state == S_ATTACK || m->state == S_POUNCE) continue;
    if (hypot2(m->x - a->x, m->z - a->z) > 45) continue;
    m->state = state;
    m->t = state == S_CHASE ? 18 : 10;
  }
}

void moveToward(Animal* a, float tx, float tz, float speed, float dt, float turn) {
  float want = std::atan2(tx - a->x, tz - a->z);
  a->yaw = turnToward(a->yaw, steer(a, want, dt), dt * turn);
  a->speed += (speed - a->speed) * std::min(1.0f, dt * 3);
}

Animal* findPrey(Animal* a) {
  Animal* best = nullptr;
  float bd = 45 * 45;
  for (auto& m : animals) {
    if (PRED(m->sp) || m->state == S_DOWNED) continue;
    if (a->sp == SP_BEAR && m->sp != SP_DEER && m->sp != SP_BOAR) continue;
    float d2 = (m->x - a->x) * (m->x - a->x) + (m->z - a->z) * (m->z - a->z);
    if (d2 < bd && hypot2(m->x, m->z) > VILLAGE_SAFE) { bd = d2; best = m.get(); }
  }
  return best;
}

std::string lowerName(Species sp) {
  std::string n = SPEC[sp].name;
  for (auto& c : n) c = (char)std::tolower((unsigned char)c);
  return n;
}

void endRaid(bool stole);

void updatePredator(Animal* a, float dt) {
  const Spec& S = SPEC[a->sp];
  const PredDef& D = *PRED(a->sp);
  auto& P = E.player;
  const Vec3& p = P.pos;
  if (a->state == S_DOWNED) {
    a->fall = std::min(1.0f, a->fall + dt * 2.2f);
    a->speed = 0;
    a->leap = 0;
    a->rear = std::max(0.0f, a->rear - dt * 3);
    a->downT += dt;
    return;
  }
  a->cd = std::max(0.0f, a->cd - dt);
  a->lunge = std::max(0.0f, a->lunge - dt * 3);
  a->rear += ((a->state == S_ALERT ? 1.0f : 0.0f) - a->rear) * std::min(1.0f, dt * 4);
  float dx = p.x - a->x, dz = p.z - a->z;
  float d = hypot2(dx, dz);
  float toPlayer = std::atan2(dx, dz);
  bool safe = !a->raid && hypot2(p.x, p.z) < VILLAGE_SAFE - 6;
  if (a->raid && a->state != S_RAID && a->state != S_CHASE && a->state != S_ATTACK && a->state != S_STALK) a->raid = false;
  float sight = D.sight * (P.crouching ? 0.6f : P.sprinting ? 1.3f : 1) * (E.isNight ? 1.3f : 1);
  if (a->state == S_FEED) sight *= 0.75f;
  if (g_cloak) sight *= 0.7f;  // leopard cloak
  auto& n = E.noise;
  bool heardShot = E.clock - n.t < 0.15f && hypot2(n.x - a->x, n.z - a->z) < n.r * 0.8f;
  bool noticed = !safe && (d < sight || (heardShot && d < sight * 2));
  switch (a->state) {
    case S_GRAZE:
    case S_WALK:
    case S_FLEE: {
      if (a->state == S_GRAZE) {
        a->speed = std::max(0.0f, a->speed - dt * 3);
        a->pitch += (S.grazePitch - a->pitch) * std::min(1.0f, dt * 3);
        a->t -= dt;
        if (a->t <= 0) {
          float ang = randf() * TAU, r = 6 + randf() * 22;
          a->tx = a->herd->ax + std::cos(ang) * r;
          a->tz = a->herd->az + std::sin(ang) * r;
          a->state = S_WALK;
          a->t = 16;
        }
      } else {
        a->pitch += (0.1f - a->pitch) * std::min(1.0f, dt * 3);
        moveToward(a, a->tx, a->tz, S.walk, dt, 2);
        a->t -= dt;
        if (hypot2(a->tx - a->x, a->tz - a->z) < 1.5f || a->t <= 0) { a->state = S_GRAZE; a->t = 3 + randf() * 7; }
      }
      a->hunger -= dt;
      if (a->hunger <= 0) {
        a->hunger = 25;
        Animal* prey = findPrey(a);
        if (prey) { a->prey = prey; a->state = S_HUNT; a->t = 16; a->hunger = 100 + randf() * 80; }
      }
      if (noticed) {
        if (a->sp == SP_BEAR) { a->state = S_ALERT; a->t = 1.6f; growl(a); }
        else { a->state = S_STALK; a->t = 14; if (a->sp == SP_WOLF) { alertPack(a, S_STALK); growl(a); } }
      }
      break;
    }
    case S_ALERT: {
      a->speed = std::max(0.0f, a->speed - dt * 6);
      a->yaw = turnToward(a->yaw, toPlayer, dt * 3);
      a->pitch += (-0.35f - a->pitch) * std::min(1.0f, dt * 5);
      a->t -= dt;
      if (a->t <= 0) {
        if (!safe && d < sight * 0.95f) { a->state = S_CHASE; a->t = 12; spotted(); chaseCall(a); actions::notify("A " + lowerName(a->sp) + " is charging! Shoot or get back to the village."); }
        else { a->state = S_WALK; a->t = 12; a->tx = a->herd->ax; a->tz = a->herd->az; }
      }
      break;
    }
    case S_STALK: {
      a->pitch += (0.35f - a->pitch) * std::min(1.0f, dt * 4);
      moveToward(a, p.x, p.z, S.walk * 1.25f, dt, 2.5f);
      a->t -= dt;
      float strike = D.pounce > 0 ? D.pounce : 13;
      if (safe || a->t <= 0 || d > sight * 1.7f) { a->state = S_WALK; a->t = 12; a->tx = a->herd->ax; a->tz = a->herd->az; }
      else if (d < strike) {
        if (D.pounce > 0) {
          a->state = S_POUNCE;
          a->t = std::max(0.35f, d / 13);
          a->tx = p.x; a->tz = p.z;
          a->aware = a->t;
          growl(a);
        } else {
          a->state = S_CHASE;
          a->t = 18;
          chaseCall(a);
          alertPack(a, S_CHASE);
        }
      }
      break;
    }
    case S_POUNCE: {
      a->yaw = turnToward(a->yaw, std::atan2(a->tx - a->x, a->tz - a->z), dt * 6);
      a->speed = 13;
      a->pitch = -0.25f;
      a->t -= dt;
      float k = 1 - std::max(0.0f, a->t) / std::max(0.01f, a->aware);
      a->leap = std::sin(std::min(1.0f, k) * PI) * 1.1f;
      if (a->t <= 0) {
        a->leap = 0;
        a->speed = 2;
        if (d < 2.4f) { a->lunge = 1; hurtPlayer(a, std::round(D.dmg * 1.5f)); a->cd = D.cd; }
        a->state = S_CHASE;
        a->t = 7;
      }
      break;
    }
    case S_CHASE: {
      a->pitch += (-0.05f - a->pitch) * std::min(1.0f, dt * 5);
      a->t -= dt;
      a->chaseVoiceT -= dt;
      if (a->chaseVoiceT <= 0 && d > D.reach) chaseCall(a);   // keeps calling while it runs at you (every 3.5-6 s)
      if (safe || a->t <= 0 || d > sight * 2.4f) {
        a->state = S_WALK; a->t = 14; a->tx = a->herd->ax; a->tz = a->herd->az;
        break;
      }
      if (d < D.reach) {
        a->speed = std::max(0.0f, a->speed - dt * 10);
        a->yaw = turnToward(a->yaw, toPlayer, dt * 6);
        if (a->cd <= 0) { a->state = S_ATTACK; a->aware = D.windup; }
      } else moveToward(a, p.x, p.z, S.run * (d < 6 ? 0.75f : 1), dt, 4.5f);
      break;
    }
    case S_ATTACK: {
      a->speed = std::max(0.0f, a->speed - dt * 10);
      a->yaw = turnToward(a->yaw, toPlayer, dt * 7);
      a->aware -= dt;
      a->pitch = -0.2f - std::min(1.0f, (D.windup - a->aware) / D.windup) * 0.3f;
      if (a->aware <= 0) {
        a->lunge = 1;
        if (d < D.reach + 0.8f) hurtPlayer(a, D.dmg);
        a->cd = D.cd * (0.85f + randf() * 0.3f);
        a->state = S_CHASE;
        a->t = std::max(a->t, 8.0f);
      }
      break;
    }
    case S_RETREAT: {
      a->pitch += (0.2f - a->pitch) * std::min(1.0f, dt * 5);
      float away = std::atan2(a->x - p.x, a->z - p.z);
      a->yaw = turnToward(a->yaw, steer(a, away, dt), dt * 4);
      a->speed += (S.run * 0.85f - a->speed) * std::min(1.0f, dt * 3);
      a->t -= dt;
      a->hp = std::min(S.hp, a->hp + dt * 2);
      if (a->t <= 0 && d > 45) { a->state = S_WALK; a->t = 14; a->herd->calmT = 0.01f; }
      break;
    }
    case S_HUNT: {
      Animal* q = a->prey;
      a->t -= dt;
      if (!q || q->state == S_DOWNED || a->t <= 0) { a->prey = nullptr; a->state = S_WALK; a->t = 10; a->tx = a->herd->ax; a->tz = a->herd->az; break; }
      float pd = hypot2(q->x - a->x, q->z - a->z);
      a->pitch += (0.15f - a->pitch) * std::min(1.0f, dt * 4);
      moveToward(a, q->x + std::sin(q->yaw) * q->speed * 0.4f, q->z + std::cos(q->yaw) * q->speed * 0.4f, pd > 20 ? S.walk * 1.8f : S.run * 1.05f, dt, 4);
      if (pd < 25 && q->state != S_FLEE) panicHerd(q->herd, a->x, a->z);
      if (pd < 1.6f) {
        q->hp = 0; q->state = S_DOWNED; q->speed = 0; q->downT = 0;
        a->prey = nullptr;
        a->state = S_FEED;
        a->t = 25;
        a->tx = q->x; a->tz = q->z;
      }
      if (noticed && d < sight * 0.6f) { a->prey = nullptr; a->state = a->sp == SP_BEAR ? S_ALERT : S_STALK; a->t = a->sp == SP_BEAR ? 1.4f : 10; }
      break;
    }
    case S_FEED: {
      a->speed = std::max(0.0f, a->speed - dt * 6);
      a->pitch += (0.95f - a->pitch) * std::min(1.0f, dt * 3);
      a->t -= dt;
      if (noticed) { a->state = a->sp == SP_BEAR ? S_ALERT : S_CHASE; a->t = a->sp == SP_BEAR ? 1.2f : 12; growl(a); spotted(); if (a->sp == SP_WOLF) alertPack(a, S_CHASE); }
      else if (a->t <= 0) { a->state = S_WALK; a->t = 12; a->tx = a->herd->ax; a->tz = a->herd->az; }
      break;
    }
    case S_RAID: {
      a->pitch += (0.2f - a->pitch) * std::min(1.0f, dt * 4);
      float td = hypot2(a->tx - a->x, a->tz - a->z);
      if (td > 3.5f) moveToward(a, a->tx, a->tz, td > 25 ? S.run * 0.7f : S.walk * 1.6f, dt, 3);
      else { a->speed = std::max(0.0f, a->speed - dt * 6); a->t -= dt; a->pitch = 0.8f; }
      if (raidRepelled && hypot2(a->x, a->z) < VILLAGE_SAFE + 18) { endRaid(false); break; }
      if (a->t <= 0) { endRaid(true); break; }
      if (noticed && d < sight * 0.8f) { a->state = S_CHASE; a->t = 14; growl(a); spotted(); }
      E.raid.x = a->x; E.raid.z = a->z;
      break;
    }
    default:
      a->state = S_WALK;
  }
  for (Animal* m : a->herd->members) {
    if (m == a || m->state == S_DOWNED) continue;
    float sx = a->x - m->x, sz = a->z - m->z;
    float s2 = sx * sx + sz * sz;
    if (s2 < 2.2f && s2 > 1e-4f) {
      float s = std::sqrt(s2);
      a->x += (sx / s) * (1.5f - s) * dt * 2;
      a->z += (sz / s) * (1.5f - s) * dt * 2;
    }
  }
  if (a->state == S_CHASE || a->state == S_ATTACK) {
    for (Animal* m : a->herd->members) {
      if (m == a || (m->state != S_CHASE && m->state != S_ATTACK)) continue;
      float ox = m->x - p.x, oz = m->z - p.z, ax = a->x - p.x, az = a->z - p.z;
      if (ox * ox + oz * oz < 9 && ax * ax + az * az < 9) a->yaw += dt * 1.2f;
    }
  }
  wadeRipple(a, d, dt);
  a->x += std::sin(a->yaw) * a->speed * dt;
  a->z += std::cos(a->yaw) * a->speed * dt;
  if (d < 140 && a->state != S_POUNCE) forest::resolveTreeCollision(a->x, a->z, a->sp == SP_BEAR ? 0.55f : 0.35f);
  float hd = hypot2(a->x, a->z);
  if (hd < VILLAGE_SAFE && !a->raid && hd > 1e-3f) { a->x *= VILLAGE_SAFE / hd; a->z *= VILLAGE_SAFE / hd; }
  float near = a->sp == SP_BEAR ? 1.8f : 1.35f;
  if (d < near) { a->x -= (dx / std::max(d, 0.1f)) * (near - d); a->z -= (dz / std::max(d, 0.1f)) * (near - d); }
  a->x = clampf(a->x, -MAP_HALF + 6, MAP_HALF - 6);
  a->z = clampf(a->z, -MAP_HALF + 6, MAP_HALF - 6);
  a->y = world::getTerrainHeight(a->x, a->z);
  a->phase += dt * (0.6f + a->speed) * S.gait;
}

void raidTarget(float& tx, float& tz) {
  for (auto& s : A.structures)
    if (s.kind == SK_FOOD_STORE) { tx = s.x; tz = s.z; return; }
  for (auto& s : A.structures)
    if (s.kind == SK_ANIMAL_SHELTER) { tx = s.x; tz = s.z; return; }
  tx = 2;
  tz = 2;
}

void startRaid() {
  if (A.structures.empty() && A.population == 0) return;
  Herd* best = nullptr;
  float bd = 1e30f;
  for (auto& h : herds) {
    if (h->sp != SP_WOLF) continue;
    int live = 0;
    for (Animal* m : h->members) if (m->state != S_DOWNED) live++;
    if (live < 2) continue;
    float d = hypot2(h->ax, h->az);
    if (d < bd) { bd = d; best = h.get(); }
  }
  if (!best) return;
  raidRepelled = villageDefense() >= SAFE_DEFENSE;
  float tx, tz;
  raidTarget(tx, tz);
  raidPack.clear();
  for (Animal* m : best->members) if (m->state != S_DOWNED) raidPack.push_back(m);
  // approach from the least defended side: score 8 directions by lantern posts, fences, flagpoles and watchtowers near that edge
  float edge = VILLAGE_SAFE, far = edge + 30;
  float sx = far, sz = far, bestD = 1e9f;
  for (int k = 0; k < 8; k++) {
    float a = k * TAU / 8, ex = std::cos(a) * edge, ez = std::sin(a) * edge, d = 0;
    for (auto& s : A.structures) {
      float w = s.kind == SK_LAMP_POST ? 1.5f : s.kind == SK_FENCE ? 0.4f : s.kind == SK_FLAGPOLE ? 0.5f : 0;
      if (w > 0) d += w * std::max(0.0f, 1 - hypot2(s.x - ex, s.z - ez) / 35);
    }
    for (auto& b : A.buildings) if (b.built && b.type == "watchtower") d += 5 * std::max(0.0f, 1 - hypot2(b.pos[0] - ex, b.pos[2] - ez) / 50);
    d += hypot2(std::cos(a) * far - best->ax, std::sin(a) * far - best->az) * 0.004f;  // slight preference for the pack's own side
    if (d < bestD) { bestD = d; sx = std::cos(a) * far; sz = std::sin(a) * far; }
  }
  for (Animal* m : raidPack) {
    m->x = sx + (randf() - 0.5f) * 8; m->z = sz + (randf() - 0.5f) * 8; m->y = world::getTerrainHeight(m->x, m->z);
    m->state = S_RAID; m->raid = true; m->t = 25; m->prey = nullptr;  // they sniff around the stores before stealing: time for you to fight
    m->tx = tx + (randf() - 0.5f) * 3; m->tz = tz + (randf() - 0.5f) * 3;
  }
  E.raid.active = true;
  E.raid.x = sx;
  E.raid.z = sz;
  ambience::howl(hypot2(E.player.pos.x - sx, E.player.pos.z - sz));
  raidStartN = (int)raidPack.size();
  actions::notify(raidRepelled ? "Wolves are howling at the edge of the village. Your lanterns and watch should keep them back."
                               : "A wolf pack is raiding the village stores! Shoot them before they reach the food (follow the red marker)." + std::string(hasWatchtower() ? " The watchtower guides your arrows: +50% damage inside the village." : ""));
}

void endRaid(bool stole) {
  int n = 0;
  for (Animal* m : raidPack) if (m->state != S_DOWNED) n++;
  for (Animal* m : raidPack) {
    if (m->state == S_DOWNED) continue;
    m->raid = false; m->state = S_RETREAT; m->t = 12;
  }
  raidPack.clear();
  E.raid.active = false;
  if (stole) {
    int food = invCount("food");
    int take = std::min(food, 6 + n * 3);
    if (take > 0) actions::addItems({{"food", -take}});
    actions::notify(take > 0 ? "The wolves ran off with " + std::to_string(take) + " food. Build lantern posts, fences or a watchtower to protect the village." : "The wolves found nothing to steal and slunk away.");
  } else { extras::stat("raids"); actions::notify("The wolves saw the lanterns and turned back. The village is well defended."); }
}

void nightEvents(float dt) {
  float h = E.time;
  if (lastHour >= 0 && lastHour < 22 && h >= 22 && !E.raid.active) {
    float chance = season.snow > 0.5f ? 0.7f : season.autumn > 0.6f ? 0.3f : 0.12f;
    if (randf() < chance) startRaid();
  }
  lastHour = h;
  if (E.raid.active) {
    bool done = true;
    int killed = 0;
    for (Animal* m : raidPack) {
      if (m->state == S_DOWNED) killed++;
      else if (m->raid) done = false;
    }
    // the player fights back: once half the pack is down the rest lose their nerve
    if (!done && killed > 0 && killed * 2 >= std::max(2, raidStartN)) {
      for (Animal* m : raidPack) if (m->state != S_DOWNED) { m->raid = false; m->state = S_RETREAT; m->t = 14; }
      done = true;
    }
    if (done) {
      raidPack.clear();
      E.raid.active = false;
      if (killed) {
        int food = 4 * killed;
        extras::stat("raids");
        actions::addItems({{"food", food}});
        actions::addScore(120 * killed);
        actions::notify("You drove off the raiding wolves! The grateful villagers share " + std::to_string(food) + " food.");
      }
    }
  }
  auto& P = E.player;
  const Vec3& p = P.pos;
  bool exposed = (season.snow > 0.55f && E.daylight < 0.3f) || sky::blizzard() > 0.4f;  // winter nights, and blizzards at any hour
  if (exposed && !E.world.gearCoat && hypot2(p.x, p.z) > VILLAGE_SAFE && !roofAt(p.x, p.z) && E.playing && !E.uiOpen) {
    if (P.hp > 25) { P.hp -= dt * (0.8f + 1.4f * sky::blizzard()); P.hurtT = E.clock - 4; }
    coldWarned -= dt;
    if (coldWarned <= 0) {
      coldWarned = 90;
      actions::notify("You are freezing. Head back to the village, or craft a Fur Coat from wolf fur.");
    }
  }
}

void removeAnimal(Animal* a) {
  for (auto& m : animals)
    if (m->prey == a) m->prey = nullptr;
  raidPack.erase(std::remove(raidPack.begin(), raidPack.end(), a), raidPack.end());
  auto& mem = a->herd->members;
  mem.erase(std::remove(mem.begin(), mem.end(), a), mem.end());
  animals.erase(std::remove_if(animals.begin(), animals.end(), [a](const std::unique_ptr<Animal>& p) { return p.get() == a; }), animals.end());
}

void migrate(Herd* h, float dt) {
  const Vec3& p = E.player.pos;
  bool busy = false;
  for (Animal* m : h->members) if (m->state != S_DOWNED && m->aware > 0.5f) busy = true;
  if (!h->migrating) {
    h->migT -= dt;
    if (h->migT > 0 || busy) return;
    float bs = -1;
    for (int k = 0; k < 24; k++) {
      float ang = randf() * TAU, r = 50 + randf() * 110;
      float x = h->ax + std::cos(ang) * r, z = h->az + std::sin(ang) * r;
      if (std::fabs(x) > MAP_HALF - 30 || std::fabs(z) > MAP_HALF - 30) continue;
      if (hypot2(x, z) < std::max(PRED(h->sp) ? 110.0f : 45.0f, VILLAGE_SAFE + (PRED(h->sp) ? 40.0f : 10.0f))) continue;  // herds roam outside the settlement
      if (h->sp == SP_DEER && hypot2(x, z) < 150) {  // at most one deer herd near camp
        bool other = false;
        for (auto& o : herds) if (o.get() != h && o->sp == SP_DEER && hypot2(o->ax, o->az) < 150) other = true;
        if (other) continue;
      }
      float s = habitatScore(h->sp, x, z);
      if (!PRED(h->sp)) s -= 4 * dangerAt(x, z);  // remember where they were shot at
      if (PRED(h->sp)) {
        // patrol: strongly prefer ground close to the current position of a prey herd
        for (auto& o : herds)
          if (!PRED(o->sp)) { float d = hypot2(o->ax - x, o->az - z); if (d < 90) s += 2.5f * (1 - d / 90); }
      } else
        for (auto& o : herds)
          if (PRED(o->sp) && hypot2(o->ax - x, o->az - z) < 70) s -= 2;
      if (s > bs) { bs = s; h->tx = x; h->tz = z; }
    }
    // daily routine from baked spots: prey walk to water at dawn and dusk and bed down in thick forest at night
    if (!PRED(h->sp)) {
      float t = E.time;
      bool drink = (t > 5.5f && t < 8.5f) || (t > 17.0f && t < 19.5f);
      bool bed = t > 21.0f || t < 4.5f;
      const std::vector<std::pair<float, float>>& spots = drink ? drinkSpots() : bed ? bedSpots() : std::vector<std::pair<float, float>>();
      float best = 1e9f;
      for (auto& sp : spots) {
        float d = hypot2(sp.first - h->ax, sp.second - h->az);
        if (d < 25 || d > 230 || hypot2(sp.first, sp.second) < VILLAGE_SAFE + 10) continue;
        float score = d + 400 * dangerAt(sp.first, sp.second) + randf() * 40;
        if (score < best) { best = score; h->tx = sp.first; h->tz = sp.second; bs = 1; }
      }
    }
    if (bs < 0) { h->migT = 30; return; }
    h->migrating = true;
    return;
  }
  if (busy) return;
  float dx = h->tx - h->ax, dz = h->tz - h->az, d = hypot2(dx, dz);
  float sp = hypot2(p.x - h->ax, p.z - h->az) < 60 ? 0.35f : 0.9f;
  if (d < 2) { h->migrating = false; h->migT = 120 + randf() * 240; return; }
  float step = std::min(d, sp * dt);
  h->ax += dx / d * step;
  h->az += dz / d * step;
}

void updateHerds(float dt) {
  const Vec3& p = E.player.pos;
  g_danger.erase(std::remove_if(g_danger.begin(), g_danger.end(), [](const Danger& d) { return d.until < E.clock; }), g_danger.end());
  for (auto& hp : herds) {
    Herd* hh = hp.get();
    float hdt = dt;
    if (hypot2(p.x - hh->ax, p.z - hh->az) > 220) { hh->slow += dt; if (hh->slow < 1.0f) continue; hdt = hh->slow; hh->slow = 0; }
    auto& h = hp;
    float dt = hdt;
    migrate(h.get(), dt);
    if (h->calmT > 0) {
      float cx = 0, cz = 0;
      int n = 0;
      for (Animal* m : h->members) if (m->state != S_DOWNED) { cx += m->x; cz += m->z; n++; }
      if (n) { h->ax = cx / n; h->az = cz / n; }
      h->calmT = 0;
    }
    std::vector<Animal*> stale;
    for (Animal* m : h->members) if (m->state == S_DOWNED && m->downT > 180) stale.push_back(m);
    for (Animal* m : stale) removeAnimal(m);
    int alive = 0;
    for (Animal* m : h->members) if (m->state != S_DOWNED) alive++;
    if (alive < h->size) {
      h->respawnT += dt;
      if (h->respawnT > 180 && hypot2(p.x - h->ax, p.z - h->az) > 90) {
        h->respawnT = 0;
        makeAnimal(h->sp, h.get(), h->ax + (randf() - 0.5f) * 8, h->az + (randf() - 0.5f) * 8, nullptr);
      }
    }
  }
}

float segSphere(const Vec3& p0, const Vec3& p1, const Vec3& c, float r) {
  Vec3 seg = p1 - p0;
  float len2 = std::max(seg.lengthSq(), 1e-6f);
  float t = clampf((c - p0).dot(seg) / len2, 0, 1);
  Vec3 q = p0 + seg * t;
  return q.distanceSq(c) <= r * r;
}

struct Batches { DynBatch body, head, upperF, lowerF, upperH, lowerH, footF, footH; };
Batches g_batch[SP_COUNT * 2];
const float W_MID = 26, W_BAND = 8;
Batches g_shadowBatch[SP_COUNT];
const float LEG_OFFSETS[4] = {0, PI, PI, 0};

}  // namespace

namespace wildlife {

const char* speciesName(Species sp) { return SPEC[sp].name; }
bool isPredator(Species sp) { return PRED(sp) != nullptr; }
int animalCount() { return (int)animals.size(); }
int g_whiteId = -1;
int whiteDeer(float& x, float& y, float& z) {
  if (g_whiteId < 0) {
    // the white deer: the first doe of the deer herd that grazes farthest out in the meadows
    float best = 0;
    for (auto& a : animals) if (a->sp == SP_DEER && a->herd && a->herd->members.size() > 1 && a->herd->members[0] == a.get()) {
      float r = hypot2(a->x, a->z);
      if (r > best && r < 560) { best = r; g_whiteId = a->herd->members[1]->id; }
    }
  }
  for (auto& a : animals) if (a->id == g_whiteId) { x = a->x; y = a->y; z = a->z; return a->state == S_DOWNED ? 2 : 1; }
  return 0;
}
void forEachWounded(const std::function<void(float, float, float, int)>& cb) {
  for (auto& a : animals) {
    if (a->state == S_DOWNED || a->hp >= SPEC[a->sp].hp - 0.5f) continue;
    if (a->speed < 1.2f) continue;  // a still animal leaves no trail
    cb(a->x, a->z, a->yaw, a->id);
  }
}
float nearestPredator(float x, float z) {   // v1.1.0: metres to the closest living predator (birds fall silent)
  float best = 1e9f;
  for (auto& a : animals) {
    if (!isPredator(a->sp) || a->hp <= 0) continue;
    float dx = a->x - x, dz = a->z - z;
    best = std::min(best, dx * dx + dz * dz);
  }
  return std::sqrt(best);
}
// v1.3.34: 0..1 danger for the music: a predator stalking, charging or attacking near the player
float threat(float x, float z) {
  float t = 0;
  for (auto& a : animals) {
    if (a->hp <= 0) continue;
    bool hostile = a->state == S_CHASE || a->state == S_ATTACK || a->state == S_POUNCE || a->state == S_CHARGE || (isPredator(a->sp) && a->state == S_STALK);
    if (!hostile) continue;
    float d = hypot2(a->x - x, a->z - z);
    t = std::max(t, 1.0f - sstep(d, 25.0f, 90.0f));
  }
  return t;
}
int nearPositions(float x, float z, float r, float* out, int maxN) {
  int n = 0;
  for (auto& a : animals) {
    if (n >= maxN) break;
    float dx = a->x - x, dz = a->z - z;
    if (dx * dx + dz * dz < r * r) { out[n * 3] = a->x; out[n * 3 + 1] = a->z; out[n * 3 + 2] = a->sp == SP_BEAR ? 1.4f : 0.9f; n++; }
  }
  return n;
}

void spawn(uint32_t seed) {
  buildSpots();  // bake drink/bed spots at load, not on the first dusk
  raidPack.clear();
  raidRepelled = false;
  herds.clear();
  animals.clear();
  Rng rnd(seed);
  std::vector<Species> order;
  for (int sp = 0; sp < SP_COUNT; sp++)
    for (int i = 0; i < SPEC[sp].groups * ((sp == SP_DEER || sp == SP_GORAL) ? 1 : 3); i++) order.push_back((Species)sp);
  for (size_t gi = 0; gi < order.size(); gi++) {
    Species sp = order[gi];
    bool tutorial = gi == 0;
    float bs = -1, bx = 0, bz = 0;
    for (int k = 0; k < 160; k++) {
      float ang = rnd.next() * TAU;
      // only the tutorial herd lives near camp; other deer stay well out in the wilds
      // herds spread over the whole valley by area (not bunched near the middle), and none crowding the village
      float r0 = PRED(sp) ? 140.0f : sp == SP_DEER ? 170.0f : 110.0f, r1 = gi < 30 ? 360.0f : 470.0f;
      float r = tutorial ? 42 + rnd.next() * 30 : std::sqrt(r0 * r0 + rnd.next() * (r1 * r1 - r0 * r0));
      if (std::fabs(std::cos(ang) * r) > MAP_HALF - 30 || std::fabs(std::sin(ang) * r) > MAP_HALF - 30) continue;
      float x = std::cos(ang) * r, z = std::sin(ang) * r;
      float s = habitatScore(sp, x, z);
      if (s < 0) continue;
      for (auto& h : herds) if (hypot2(h->ax - x, h->az - z) < 70) s -= 2;
      if (s > bs) { bs = s; bx = x; bz = z; }
    }
    if (bs < 0) continue;
    auto herd = std::make_unique<Herd>();
    herd->sp = sp;
    herd->ax = bx;
    herd->az = bz;
    herd->migT = 60 + rnd.next() * 180;
    herd->size = SPEC[sp].herdLo + (int)std::floor(rnd.next() * (SPEC[sp].herdHi - SPEC[sp].herdLo + 1));
    for (int i = 0; i < herd->size; i++) {
      float ox = (rnd.next() - 0.5f) * 8, oz = (rnd.next() - 0.5f) * 8;
      makeAnimal(sp, herd.get(), herd->ax + ox, herd->az + oz, &rnd);
    }
    herds.push_back(std::move(herd));
  }
  // outer lands: each country keeps its own animals
  static const Species OUTER[B_COUNT][4] = {
      {SP_DEER, SP_BOAR, SP_BEAR, SP_DEER},          // vale
      {SP_GORAL, SP_LEOPARD, SP_GORAL, SP_WOLF},     // crags
      {SP_WOLF, SP_GORAL, SP_LEOPARD, SP_WOLF},      // snowfields
      {SP_BOAR, SP_BEAR, SP_DEER, SP_BOAR},          // fern forest
      {SP_DEER, SP_GORAL, SP_DEER, SP_WOLF}};        // meadows
  Rng ro(seed * 2654435761u + 17);
  int perBiome[B_COUNT] = {0, 0, 0, 0, 0};
  const int outerN = (int)herds.size(), cap = outerN / B_COUNT + 3;   // as many herds again as the first valley holds
  for (int n = 0, tries = 0; n < outerN && tries < 6000; tries++) {
    P2 g = world::outerPoint(ro.next() * TAU, 25 + ro.next() * 200);
    float x = g[0], z = g[1];
    float bw[B_COUNT];
    world::biomeWeights(x, z, bw);
    int b = 0;
    for (int i = 1; i < B_COUNT; i++) if (bw[i] > bw[b]) b = i;
    if (perBiome[b] >= cap) continue;
    Species sp = OUTER[b][perBiome[b] % 4];
    if (habitatScore(sp, x, z) < 0) continue;
    bool close = false;
    for (auto& h : herds) if (hypot2(h->ax - x, h->az - z) < 60) close = true;
    if (close) continue;
    auto herd = std::make_unique<Herd>();
    herd->sp = sp;
    herd->ax = x;
    herd->az = z;
    herd->migT = 60 + ro.next() * 180;
    herd->size = SPEC[sp].herdLo + (int)std::floor(ro.next() * (SPEC[sp].herdHi - SPEC[sp].herdLo + 1));
    for (int i = 0; i < herd->size; i++) makeAnimal(sp, herd.get(), x + (ro.next() - 0.5f) * 8, z + (ro.next() - 0.5f) * 8, &ro);
    herds.push_back(std::move(herd));
    perBiome[b]++;
    n++;
  }
  // v1.3.32 real map: predators keep the temple trails. One group on each temple's climb (40% of the way up) and one
  // by its approach trail near the trailhead, 10-14 m off the path; they keep to their ground (no migrating)
  if (world::realMap()) {
    static const Species UP[5] = {SP_LEOPARD, SP_WOLF, SP_BEAR, SP_LEOPARD, SP_WOLF}, LOW[5] = {SP_WOLF, SP_LEOPARD, SP_WOLF, SP_BEAR, SP_LEOPARD};
    Rng rp(seed * 7919u + 3);
    auto place = [&](Species sp, const std::vector<P2>& pts, float f) {
      if (pts.size() < 4) return;
      size_t i = std::min(pts.size() - 2, (size_t)(f * (pts.size() - 1)));
      float tx = pts[i + 1][0] - pts[i][0], tz = pts[i + 1][1] - pts[i][1], l = std::max(1e-3f, hypot2(tx, tz));
      float side = rp.next() < 0.5f ? -1.0f : 1.0f, off = 10 + rp.next() * 4;
      float x = pts[i][0] - tz / l * off * side, z = pts[i][1] + tx / l * off * side;
      auto herd = std::make_unique<Herd>();
      herd->sp = sp; herd->ax = x; herd->az = z;
      herd->migT = 1e9f;
      herd->size = std::max(1, SPEC[sp].herdLo + (sp == SP_WOLF ? 1 : 0));
      for (int k = 0; k < herd->size; k++) makeAnimal(sp, herd.get(), x + (rp.next() - 0.5f) * 6, z + (rp.next() - 0.5f) * 6, &rp);
      herds.push_back(std::move(herd));
    };
    for (size_t r = 0; r < world::ROUTES.size() && r < 5; r++) {
      place(UP[r], world::ROUTES[r].pts, 0.4f);
      if (r < world::ROADS.size()) place(LOW[r], world::ROADS[r].pts, 0.7f);   // roads 0-4: village to each trailhead
    }
  }
}

void update(float dt) {
  const Vec3& p = E.player.pos;
  auto& P = E.player;
  g_cloak = invCount("leopard_cloak") > 0;
  nightEvents(dt);
  if (P.hp < P.maxHp && E.clock - P.hurtT > skills::regenDelay()) P.hp = std::min(P.maxHp, P.hp + dt * skills::regenMult() * (hypot2(p.x, p.z) < VILLAGE_SAFE ? 10 : 2.5f));
  bool paused = E.uiOpen || !E.playing;
  static size_t s_tick = 0;
  for (size_t i = 0; i < animals.size(); i++) {
    Animal* a = animals[i].get();
    if (paused && PRED(a->sp)) continue;
    float md = std::fabs(a->x - p.x) + std::fabs(a->z - p.z);   // (a cheap stand-in for distance: up to 1.41x the real one)
    if (md > 220) {
      a->slow += dt;
      if (a->slow < 0.5f) continue;   // out of sight: twice a second
      updateAnimal(a, a->slow);
      a->slow = 0;
    } else if (md > 90 && a->state != S_DOWNED) {
      // 90-160: alternate frames; 160-220 (beyond ~120 m real distance): every 4th frame. Each animal on its own
      // phase so the work is spread evenly. Predators chasing or attacking always run every frame.
      bool busy = a->state == S_CHASE || a->state == S_ATTACK || a->state == S_POUNCE || a->state == S_CHARGE || a->state == S_FLEE;
      unsigned mask = busy ? 0 : md > 160 ? 3 : 1;
      a->slow += dt;
      if (((s_tick + i) & mask) == 0) { updateAnimal(a, a->slow); a->slow = 0; }
    } else updateAnimal(a, dt);
  }
  s_tick++;
  updateHerds(dt);
}

// animated-model state per animal (pose cache + bone-driven hit spheres), filled by the draw code further down
struct SkinState {
  int cur = -1, prev = -1;
  float t = 0, tp = 0, blend = 1;
  skinned::Pose pose;
  float poseClock = -1, hitClock = -1;
  Vec3 head, b0, b1;
  float shakeT = 0; bool shook = true;   // v1.1.15: shaking the water off after wading
  float wet = 0;          // v1.1.11: coat soaked from the river, dries over ~2 minutes
  float hy = 0, hp = 0;   // v1.1.1: head turned towards the player (radians, smoothed)
};
static std::unordered_map<int, SkinState> g_skin;

bool arrowHitTest(const Vec3& p0, const Vec3& p1, ArrowHit& out) {
  for (auto& ap : animals) {
    Animal* a = ap.get();
    if (a->state == S_DOWNED) continue;
    if (std::fabs(a->x - p1.x) > 6 || std::fabs(a->z - p1.z) > 6) continue;
    {
      auto it = g_skin.find(a->id);
      if (it != g_skin.end() && it->second.hitClock > E.clock - 0.5f) {  // animated model: hit spheres follow its bones
        const SkinState& k = it->second;
        float rh = a->sp == SP_WOLF ? 0.17f : 0.2f, rb = a->sp == SP_WOLF ? 0.27f : 0.34f;
        if (segSphere(p0, p1, k.head, rh)) { out = {a, true}; return true; }
        if (segSphere(p0, p1, k.b0, rb) || segSphere(p0, p1, k.b1, rb) || segSphere(p0, p1, (k.b0 + k.b1) * 0.5f, rb)) { out = {a, false}; return true; }
        continue;
      }
    }
    const SpeciesModel& M = models::species(a->sp);
    float sy = std::sin(a->yaw), cy = std::cos(a->yaw);
    float lift = a->leap + a->rear * 0.4f;
    const Vec3& hp = M.headPivot;
    float hz = hp.z + std::cos(a->pitch) * M.hitHead.z + std::sin(a->pitch) * M.hitHead.y * 0.2f;
    float hy = hp.y + std::cos(a->pitch) * M.hitHead.y - std::sin(a->pitch) * M.hitHead.z;
    Vec3 hc(a->x + sy * hz, a->y + hy + lift, a->z + cy * hz);
    if (segSphere(p0, p1, hc, M.hitHead.r)) { out = {a, true}; return true; }
    for (int k = -1; k <= 1; k++) {
      float zo = k * M.hitBody.zOff;
      Vec3 c(a->x + sy * zo, a->y + M.hitBody.y + lift, a->z + cy * zo);
      if (segSphere(p0, p1, c, M.hitBody.r)) { out = {a, false}; return true; }
    }
  }
  return false;
}

void damage(Animal* a, float dmg, bool headshot) {
  const Spec& S = SPEC[a->sp];
  // watchtower: lookouts call targets, so arrows hit raiders harder inside the settlement
  if (a->raid && hasWatchtower() && hypot2(E.player.pos.x, E.player.pos.z) < VILLAGE_SAFE + 25) dmg *= 1.5f;
  if (!PRED(a->sp)) { markDanger(a->x, a->z); if (a->herd) a->herd->migT = 0; }
  if (a->state == S_GRAZE || a->state == S_WALK || a->state == S_FEED) dmg *= skills::sneakMult();   // it never saw you coming
  a->hp -= (headshot ? dmg * skills::headMult() : dmg) * 0.5f;  // animals take half damage
  a->flinch = 1.0f;   // v1.3.34: the body jolts away from the arrow
  fx::dust({a->x, a->y + 0.7f, a->z}, 4, 0.5f);
  const Vec3& p = E.player.pos;
  const PredDef* D = PRED(a->sp);
  HudEvent ev;
  ev.kind = HudEvent::Hit;
  ev.headshot = headshot;
  if (D) {
    if (a->hp <= 0) {
      extras::onKill(a->sp);
      a->state = S_DOWNED; a->speed = 0; a->downT = 0; a->leap = 0; a->prey = nullptr;
      ev.kill = true;
      emitEvent(ev);
      actions::notify(std::string(headshot ? "Clean headshot! " : "") + "The " + lowerName(a->sp) + " is down. Press [E] to harvest a prized trophy.");
      actions::addScore((int)std::round(D->score * (headshot ? 1.3f : 1)));
      std::vector<Animal*> rest;
      for (Animal* m : a->herd->members) if (m->state != S_DOWNED) rest.push_back(m);
      for (Animal* m : rest) { m->state = rest.size() <= 1 ? S_RETREAT : S_CHASE; m->t = rest.size() <= 1 ? 10.0f : 15.0f; }
      return;
    }
    emitEvent(ev);
    growl(a);
    if (a->hp < S.hp * 0.3f && a->sp != SP_BEAR) {
      a->state = S_RETREAT; a->t = 10; a->leap = 0;
      actions::notify("The wounded " + lowerName(a->sp) + " is retreating.");
    } else if (a->state != S_ATTACK && a->state != S_POUNCE) {
      a->state = S_CHASE; a->t = 16; a->prey = nullptr;
      if (a->sp == SP_WOLF) alertPack(a, S_CHASE);
      actions::notify(a->sp == SP_BEAR ? "You have angered the bear! Keep shooting or run for the village." : "Hit! The " + lowerName(a->sp) + " is coming for you.");
    }
    return;
  }
  if (a->hp <= 0) {
    extras::onKill(a->sp);
    if (a->id == g_whiteId) secrets::onWhiteDeerKilled();
    a->state = S_DOWNED;
    a->speed = 0;
    a->downT = 0;
    ev.kill = true;
    emitEvent(ev);
    actions::notify(std::string(headshot ? "Clean headshot! " : "") + S.name + " down — walk over and press [E] to harvest.");
    actions::addScore(headshot ? 150 : 100);
    panicHerd(a->herd, p.x, p.z);
    return;
  }
  emitEvent(ev);
  float d = hypot2(p.x - a->x, p.z - a->z);
  if (a->sp == SP_BOAR && !a->charged && d < 26 && randf() < 0.6f) {
    a->charged = true;
    a->state = S_CHARGE;
    a->t = 3;
    actions::notify("The wounded boar is charging you!");
    for (Animal* m : a->herd->members)
      if (m != a && m->state != S_DOWNED) { m->state = S_FLEE; m->t = 6; m->tx = p.x; m->tz = p.z; }
  } else {
    panicHerd(a->herd, p.x, p.z);
    actions::notify("Hit! The " + lowerName(a->sp) + " is wounded and fleeing — follow it.");
  }
}

Animal* findCarcass(float x, float z, float r) {
  Animal* best = nullptr;
  float bd = r * r;
  for (auto& a : animals) {
    if (a->state != S_DOWNED) continue;
    float d2 = (a->x - x) * (a->x - x) + (a->z - z) * (a->z - z);
    if (d2 < bd) { bd = d2; best = a.get(); }
  }
  return best;
}

CarcassYield harvestCarcass(Animal* a) {
  CarcassYield out;
  out.name = SPEC[a->sp].name;
  out.yields = SPEC[a->sp].yields;
  for (auto& y : out.yields)
  {
    if (y.first == "deer_pelt" || y.first == "boar_hide") y.second = (int)std::round(y.second * E.world.bonus.peltMult);
    if (y.first.find("pelt") != std::string::npos || y.first.find("hide") != std::string::npos || y.first.find("fur") != std::string::npos) y.second += skills::peltExtra();
  }
  removeAnimal(a);
  return out;
}

bool randomHerd(Species sp, float awayX, float awayZ, float minDist, float& ox, float& oz) {
  std::vector<Herd*> pool;
  for (auto& h : herds) {
    if (h->sp != sp || hypot2(h->ax - awayX, h->az - awayZ) < minDist) continue;
    for (Animal* m : h->members) if (m->state != S_DOWNED) { pool.push_back(h.get()); break; }
  }
  if (pool.empty()) return false;
  Herd* h = pool[(size_t)(randf() * pool.size()) % pool.size()];
  return nearestHerd(sp, h->ax, h->az, ox, oz);
}

bool nearestHerd(Species sp, float x, float z, float& ox, float& oz) {
  Herd* best = nullptr;
  float bd = 1e30f;
  for (auto& h : herds) {
    if (h->sp != sp) continue;
    bool live = false;
    for (Animal* m : h->members) if (m->state != S_DOWNED) live = true;
    if (!live) continue;
    float d = hypot2(h->ax - x, h->az - z);
    if (d < bd) { bd = d; best = h.get(); }
  }
  if (!best) return false;
  float cx = 0, cz = 0;
  int n = 0;
  for (Animal* m : best->members) if (m->state != S_DOWNED) { cx += m->x; cz += m->z; n++; }
  ox = cx / n;
  oz = cz / n;
  return true;
}

void initRender() {
  if (std::getenv("HW_TRIS")) { for (int sp = 0; sp < 6; sp++) { models::species(sp, false); models::species(sp, true); } std::fflush(stdout); std::exit(0); }
  registerMarkers("wildlife", [](std::vector<Marker>& out) {
    { float bx, bz; if (extras::banditCamp(bx, bz)) out.push_back({bx, world::getTerrainHeight(bx, bz) + 3.0f, bz, MI_BANDIT, "Bandit camp (level " + std::to_string(extras::banditLevel()) + ")"}); }
    { float bh[16 * 3]; int n = extras::banditHeads(bh, 16); for (int i = 0; i < n; i++) out.push_back({bh[i * 3], bh[i * 3 + 1], bh[i * 3 + 2], MI_FOE, "Bandit"}); }
    const Vec3& p = E.player.pos;
    float r2 = E.world.bonus.animalRadar * E.world.bonus.animalRadar;
    for (auto& ap : animals) {
      Animal* a = ap.get();
      float d2 = (a->x - p.x) * (a->x - p.x) + (a->z - p.z) * (a->z - p.z);
      if (a->state == S_DOWNED) out.push_back({a->x, a->y + 1.4f, a->z, MI_HARVEST, std::string(SPEC[a->sp].name) + " — harvest"});
      else if (a->raid) out.push_back({a->x, a->y + 1.8f, a->z, MI_DANGER, "Raider"});  // raiders always marked, any range
      else if (PRED(a->sp)) { if (d2 < 60 * 60 || d2 < r2) out.push_back({a->x, a->y + 1.8f, a->z, MI_DANGER, SPEC[a->sp].name}); }
      else if (d2 < r2) out.push_back({a->x, a->y + 1.6f, a->z, MI_ANIMAL, ""});
    }
  });
  for (int sp = 0; sp < SP_COUNT * 2; sp++) {
    const SpeciesModel& M = models::species(sp % SP_COUNT, sp >= SP_COUNT);
    for (Batches* B : {&g_batch[sp], sp >= SP_COUNT ? &g_shadowBatch[sp - SP_COUNT] : (Batches*)nullptr}) {
      if (!B) continue;
      B->body.init(&M.body);
      B->head.init(&M.head);
      B->upperF.init(&M.upperF);
      B->lowerF.init(&M.lowerF);
      B->upperH.init(&M.upperH);
      B->lowerH.init(&M.lowerH);
      B->footF.init(&M.footF);
      B->footH.init(&M.footH);
    }
  }
}

static Mat4 partMatrix(const Vec3& pivot, float pitch) { return Mat4::compose(pivot, Quat::axisAngle({1, 0, 0}, pitch), {1, 1, 1}); }

struct GaitDef { float duty; float off[4]; };
const GaitDef WALK = {0.64f, {0.75f, 0.25f, 0.5f, 0.0f}};
const GaitDef TROT = {0.46f, {0.0f, 0.5f, 0.5f, 0.0f}};
const GaitDef GALLOP = {0.32f, {0.55f, 0.45f, 0.1f, 0.0f}};
const GaitDef BOUND = {0.3f, {0.5f, 0.6f, 0.05f, 0.0f}};

static float smooth01(float t) { t = clampf(t, 0, 1); return t * t * (3 - 2 * t); }

static void footAt(const GaitDef& G, float cycle, int L, float amp, float lift, float& fz, float& fy, float& curl) {
  float u = cycle + G.off[L];
  u -= std::floor(u);
  if (u < G.duty) {
    float s = u / G.duty;
    fz = amp * (1 - 2 * s);
    fy = 0;
    curl = 0;
  } else {
    float s = (u - G.duty) / (1 - G.duty);
    fz = -amp + 2 * amp * smooth01(s);
    float k = std::sin(PI * s);
    fy = lift * k;
    curl = k;
  }
}

static void solveLeg(float l1, float l2, float tz, float ty, bool kneeForward, float& a1, float& a2) {
  float d = std::sqrt(tz * tz + ty * ty);
  d = clampf(d, std::fabs(l1 - l2) + 1e-3f, (l1 + l2) * 0.999f);
  float base = std::atan2(tz, -ty);
  float c = clampf((l1 * l1 + d * d - l2 * l2) / (2 * l1 * d), -1, 1);
  float off = std::acos(c);
  a1 = kneeForward ? base + off : base - off;
  float kz = std::sin(a1) * l1, ky = -std::cos(a1) * l1;
  a2 = std::atan2(tz - kz, -(ty - ky));
}

static Mat4 rotAt(const Vec3& p, float a) { return Mat4::compose(p, Quat::axisAngle({1, 0, 0}, -a), {1, 1, 1}); }


// ---- animated models (Quaternius Ultimate Animated Animals, CC0): deer (does and stags) and wolves ----
struct SkinDraw { Animal* a; const skinned::Model* m; Mat4 xf; };
static std::vector<SkinDraw> g_skinDraw, g_skinShadow;
static const skinned::Model* skinFor(const Animal* a, float& scale) {
  static const bool off = std::getenv("HW_NOSKIN") != nullptr;
  static const skinned::Model* M[8] = {nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr};
  static bool init = false;
  if (off) return nullptr;
  if (!init) {
    init = true;
    M[0] = skinned::load("animals/deer.anim");
    M[1] = skinned::load("animals/stag.anim");
    M[2] = skinned::load("animals/wolf.anim");            // "wolf animated" by Paleo Modelist (CC BY 4.0)
    M[3] = skinned::load("animals/boar.anim");
    M[4] = skinned::load("animals/bear.anim");            // "Bear" by Nyilonelycompany (CC BY 4.0)
    M[6] = skinned::load("animals/goat.anim");     // "himalayan mountain goat" by all of life (CC BY 4.0), auto-rigged with tools/rig2anim.py
    M[7] = skinned::load("animals/leopard.anim");  // "Leopard Animation Run" by GremorySaiyan (CC BY 4.0)
    if (M[7] && !M[7]->tex) M[7]->spots = 13.0f / M[7]->height;   // procedural rosettes only without a painted coat    // ~7 cm rosettes on a 0.85 m-tall cat
    M[5] = skinned::load("animals/stag_realistic.anim");  // "Deer Idle" by kenchoo (CC BY 4.0)  // "Boar" by anru97580 (CC BY 4.0), converted with tools/fbx2anim.py
  }
  if (a->sp == SP_DEER) {
    bool stag = (a->id % 4) == 0 && (M[5] || M[1]);
    const skinned::Model* m = stag ? (M[5] ? M[5] : M[1]) : M[0];
    if (!m) return nullptr;
    scale = (stag ? 1.95f : 1.45f) / m->height;  // stag height includes the antlers
    return m;
  }
  if (a->sp == SP_WOLF && M[2]) { scale = 0.95f / M[2]->height; return M[2]; }
  if (a->sp == SP_BOAR && M[3]) { scale = 0.92f / M[3]->height; return M[3]; }
  if (a->sp == SP_BEAR && M[4]) { scale = 1.25f / M[4]->height; return M[4]; }
  if (a->sp == SP_GORAL && M[6]) { scale = 1.15f / M[6]->height; return M[6]; }    // tahr-like goat, head and horns included
  if (a->sp == SP_LEOPARD && M[7]) { scale = 0.85f / M[7]->height; return M[7]; }
  return nullptr;
}
// v1.1.3: the sentinel: one grazing member of a prey herd at a time (taking turns every ~25 s) stands head-up
static bool isSentinel(const Animal* a) {
  if (!a->herd || a->herd->members.size() < 2 || a->sp >= SP_WOLF) return false;
  auto& mb = a->herd->members;
  size_t k = (size_t)(E.clock / 25.0) % mb.size();
  return mb[k] == a;
}
static int chooseClip(const skinned::Model* m, const Animal* a, float& rate) {
  float v = a->gaitV;
  bool pred = a->sp == SP_WOLF || a->sp == SP_LEOPARD;
  rate = 1;
  int c = -1;
  if (a->state == S_DOWNED) c = m->clip("Death");
  else if (a->lunge > 0.2f || a->state == S_ATTACK || a->state == S_POUNCE) c = m->clip(pred ? "Attack" : "Attack_Headbutt");
  else if (v > 3.2f) { rate = clampf(v / (pred ? 7.5f : 6.8f), 0.7f, 1.7f); c = m->clip("Gallop"); }  // deer: ~2.6 strides/s at full flight, so hooves don't skate
  else if (v > 0.15f) {
    rate = clampf(v / (pred ? 1.6f : 1.3f), 0.5f, 2.2f);
    if (a->hp < SPEC[a->sp].hp * 0.6f) c = m->clip("Limp");   // v1.1.15: badly hurt: favours a leg
    if (c < 0) c = m->clip("Walk");
  }
  else if (g_skin[a->id].shakeT > 0) c = m->clip("Shake");   // v1.1.15: just came out of the water
  else if (a->sp == SP_WOLF && E.daylight < 0.25f && a->state != S_STALK && a->state != S_CHARGE &&
           std::fmod((float)E.clock + a->id * 37.0f, 75.0f) < 4.5f) c = m->clip("Howl");   // v1.1.15: night howl, now and then
  else if (pred && (a->state == S_STALK || a->state == S_CHARGE)) c = m->clip("Snarl");   // v1.1.1: the wolf bares its teeth while it sizes you up
  else if (a->state == S_GRAZE && isSentinel(a)) { c = m->clip("Alert"); if (c < 0) c = m->clip("Idle"); }   // v1.1.15: head high, scanning   // v1.1.3: one of a grazing herd keeps its head up and watches
  else if (a->state == S_GRAZE || a->state == S_FEED) {
    RiverHit rh = world::riverQuery(a->x, a->z);   // v1.1.15: at the water's edge it drinks instead of grazing
    if (a->state == S_GRAZE && rh.d < rh.hw + 2.5f) c = m->clip("Drink");
    if (c < 0) c = m->clip("Eating");
  }
  if (c < 0) c = m->clip("Idle");
  return c < 0 ? 0 : c;
}
static void stepSkin(const Animal* a, const skinned::Model* m, float dt) {
  SkinState& s = g_skin[a->id];
  float rate;
  int c = chooseClip(m, a, rate);
  if (c != s.cur) {
    s.prev = s.cur; s.tp = s.t;
    s.cur = c;
    const skinned::Clip& C = m->clips[c];
    s.t = C.loop ? std::fmod(a->id * 0.618f, 1.0f) * C.duration() : 0;  // herds don't move in lockstep
    s.blend = s.prev < 0 ? 1 : 0;
  }
  s.t += dt * rate;
  s.tp += dt;
  s.blend = std::min(1.0f, s.blend + dt / 0.25f);  // quarter-second crossfade between clips
}
static void drawSkinList(std::vector<SkinDraw>& L, bool shadow) {
  if (L.empty()) return;
  skinned::beginDraw(shadow);
  glDisable(GL_CULL_FACE);
  for (auto& d : L) {
    SkinState& s = g_skin[d.a->id];
    if (s.cur < 0) stepSkin(d.a, d.m, 0);
    // v1.1.5: animation LOD: past 40 m the skeleton is re-posed every 2nd frame, past 80 m every 4th (staggered by
    // animal so the work spreads evenly); the step is invisible at that size on screen
    bool due = true;
    if (s.poseClock >= 0) {
      float dx = d.a->x - E.player.pos.x, dz = d.a->z - E.player.pos.z, dd = dx * dx + dz * dz;
      int every = dd > 80.0f * 80.0f ? 4 : dd > 40.0f * 40.0f ? 2 : 1;
      static int frameNo = 0; static double lastClk = -1;
      if (E.clock != lastClk) { frameNo++; lastClk = E.clock; }
      due = ((frameNo + d.a->id) % every) == 0;
    }
    if (s.poseClock != E.clock && due) {
      skinned::evaluate(*d.m, s.cur, s.t, s.prev, s.tp, 1 - s.blend, s.pose);
      {  // v1.1.1: an animal that has noticed you turns its head and watches you (prey when alert, predators stalking)
        int nk = d.m->joint("Neck1");
        if (nk < 0) nk = d.m->joint("Head");
        const Animal* a = d.a;
        bool watch = a->hp > 0 && ((a->state == S_GRAZE && isSentinel(a) && hypot2(a->x - E.player.pos.x, a->z - E.player.pos.z) < 70) || a->state == S_ALERT || a->state == S_STALK || a->state == S_CHARGE || (a->state == S_GRAZE && a->rear > 0.2f)) && a->gaitV < 1.5f;
        float ty = 0, tpch = 0;
        if (watch && nk >= 0) {
          Mat4 inv = d.xf.inverse();
          const Vec3& P = E.player.pos;
          Vec3 q = inv.transformPoint(P);
          Vec3 nkp{s.pose.world[nk].m[12], s.pose.world[nk].m[13], s.pose.world[nk].m[14]};
          Vec3 dv = q - nkp;
          ty = clampf(std::atan2(dv.x, dv.z), -1.1f, 1.1f);
          tpch = clampf(std::atan2(dv.y, std::sqrt(dv.x * dv.x + dv.z * dv.z)), -0.45f, 0.45f);
          if (std::fabs(std::atan2(dv.x, dv.z)) > 2.2f) ty = tpch = 0;   // right behind: don't wrench the neck round
        }
        float k = std::min(1.0f, std::max(0.0f, E.clock - s.poseClock) * 4.0f);
        s.hy += (ty - s.hy) * k; s.hp += (tpch - s.hp) * k;
        if (nk >= 0) skinned::aimHead(*d.m, s.pose, nk, s.hy, s.hp);
      }
      if (d.a->state != S_DOWNED && d.a->gaitV < 0.4f) {
        // v1.1.16: alive while standing: the chest heaves with each breath, the tail swishes, an ear flicks now and
        // then (layered on top of whatever clip is playing)
        struct Rig { int torso = -1, tail = -1; std::vector<int> ears; };
        static std::unordered_map<const skinned::Model*, Rig> rigs;
        auto it = rigs.find(d.m);
        if (it == rigs.end()) {
          Rig r;
          r.torso = d.m->joint("Torso");
          for (int j = 0; j < d.m->nJ; j++) {
            std::string n = d.m->jointName[j], l = n;
            for (auto& c : l) c = (char)std::tolower((unsigned char)c);
            bool parentSame = d.m->parent[j] >= 0;
            if (r.tail < 0 && (l.find("tail") != std::string::npos || l.find("queue") != std::string::npos)) r.tail = j;
            if (l.find("forearm") == std::string::npos && (l.rfind("ear1", 0) == 0 || l.find("ear_l_01") != std::string::npos || l.find("ear_r_01") != std::string::npos)) r.ears.push_back(j);
            (void)parentSame;
          }
          it = rigs.emplace(d.m, r).first;
        }
        float t = (float)E.clock + d.a->id * 1.37f;
        bool hurried = d.a->aware > 0.5f;
        if (it->second.torso >= 0) skinned::aimHead(*d.m, s.pose, it->second.torso, 0, std::sin(t * 6.283f * (hurried ? 0.7f : 0.3f)) * (hurried ? 0.018f : 0.01f));
        if (it->second.tail >= 0) skinned::aimHead(*d.m, s.pose, it->second.tail, std::sin(t * 2.1f) * 0.22f + std::sin(t * 5.3f) * 0.06f, 0);
        for (size_t e = 0; e < it->second.ears.size(); e++) {
          float ph = std::fmod(t + e * 2.9f, 7.0f);
          if (ph < 0.35f) skinned::aimHead(*d.m, s.pose, it->second.ears[e], std::sin(ph / 0.35f * 3.1416f * 2) * 0.45f, 0.1f);
        }
      }
      s.poseClock = E.clock;
      auto at = [&](const char* jn, Vec3& out) {
        int j = d.m->joint(jn);
        if (j < 0) return;
        Mat4 w = d.xf * s.pose.world[j];
        out = {w.m[12], w.m[13], w.m[14]};
      };
      at("Head", s.head); at("Torso", s.b0); at("Torso3", s.b1);
      s.hitClock = E.clock;
    }
    skinned::setWhite(d.a->id == g_whiteId ? 1.0f : 0.0f);
    {   // fur shells within ~12 m (fading in from 14 m), never in the shadow pass, at most 2 animals a frame
      static int furN = 0, furF = -1;
      if (furF != render::frameNo) { furF = render::frameNo; furN = 0; }
      float dx = d.a->x - E.player.pos.x, dz = d.a->z - E.player.pos.z, dd = std::sqrt(dx * dx + dz * dz);
      float fk = shadow ? 0.0f : clampf((14.0f - dd) / 3.0f, 0.0f, 1.0f) * (1 - 0.6f * s.wet);
      if (fk > 0 && furN >= 2) fk = 0;
      if (fk > 0) furN++;
      skinned::setFur(fk);
    }
    skinned::setWet(s.wet);
    skinned::draw(*d.m, s.pose, d.xf, shadow);
  }
  glEnable(GL_CULL_FACE);
}

static void fill(bool shadow) {
  static float lastClock = 0;
  float dt = 0;
  if (!shadow) { dt = clampf(E.clock - lastClock, 0, 0.1f); lastClock = E.clock; }
  const Vec3& p = E.player.pos;
  Batches* B = shadow ? g_shadowBatch : g_batch;
  int NB = shadow ? SP_COUNT : SP_COUNT * 2;
  for (int sp = 0; sp < NB; sp++) {
    Batches& b = B[sp];
    for (DynBatch* d : {&b.body, &b.head, &b.upperF, &b.lowerF, &b.upperH, &b.lowerH, &b.footF, &b.footH}) d->clear();
  }
  (shadow ? g_skinShadow : g_skinDraw).clear();
  for (auto& ap : animals) {
    Animal* a = ap.get();
    float v = a->state == S_DOWNED ? 0 : std::fabs(a->speed);
    if (!shadow) {
      a->gaitV += (v - a->gaitV) * std::min(1.0f, dt * 6);
      const SpeciesModel& M0 = models::species(a->sp);
      float legLen = M0.legPivots[0].y;
      float f = a->gaitV < 0.05f ? 0 : clampf((0.75f + 0.32f * a->gaitV) * std::sqrt(0.7f / legLen), 0.6f, 2.8f);
      a->gaitT += dt * f;
    }
    if (std::fabs(a->x - p.x) > 140 || std::fabs(a->z - p.z) > 140) continue;
    if (shadow && hypot2(a->x - p.x, a->z - p.z) > (SPEC[a->sp].hp < 100 ? 30.0f : 46.0f)) continue;  // deer and goral are small at range: shadows only within 30 m
    const SpeciesModel& M = models::species(a->sp);
    if (!shadow && !render::cam.sphere({a->x, a->y + 0.8f, a->z}, 2.2f)) continue;
    if (!shadow && (!forest::horizonVisible({a->x - 1.5f, a->y, a->z - 1.5f}, {a->x + 1.5f, a->y + 2.2f, a->z + 1.5f}) || !render::hizVisible({a->x - 1.5f, a->y, a->z - 1.5f}, {a->x + 1.5f, a->y + 2.2f, a->z + 1.5f}))) continue;  // behind a ridge or a house
    {
      float sc = 1;
      if (const skinned::Model* sm = skinFor(a, sc)) {
        {  // v1.1.12: far LOD (Blender-decimated, same skeleton) beyond 30 m: ~1/4 of the triangles
          static std::unordered_map<const skinned::Model*, const skinned::Model*> lods;
          auto it = lods.find(sm);
          if (it == lods.end()) {
            const skinned::Model* lm = nullptr;
            for (const char* nm : {"wolf", "leopard", "deer", "stag", "stag_realistic", "bear", "boar", "goat"})
              if (sm == skinned::load(std::string("animals/") + nm + ".anim")) lm = skinned::load(std::string("animals/") + nm + "_lod.anim");
            it = lods.emplace(sm, lm).first;
          }
          float dx = a->x - p.x, dz = a->z - p.z;
          if (it->second && it->second->nJ == sm->nJ && dx * dx + dz * dz > 30.0f * 30.0f) sm = it->second;
        }
        // v1.1.11: the body follows the ground: pitched along slopes, rolled across them (from the terrain under the
        // fore and hind feet and either flank), so legs no longer float or sink on hillsides
        float tp = 0, tr = 0;
        if (a->state != S_DOWNED && a->leap < 0.05f) {
          float L = std::max(0.35f, M.shadowRadius * 0.9f), W = L * 0.45f;
          float fx_ = std::sin(a->yaw), fz_ = std::cos(a->yaw);
          auto H = [](float x, float z) { return world::getTerrainHeight(x, z); };
          float hf = H(a->x + fx_ * L, a->z + fz_ * L), hb = H(a->x - fx_ * L, a->z - fz_ * L);
          float hr = H(a->x + fz_ * W, a->z - fx_ * W), hl = H(a->x - fz_ * W, a->z + fx_ * W);
          tp = clampf(-std::atan2(hf - hb, 2 * L) * 0.85f, -0.4f, 0.4f);
          tr = clampf(std::atan2(hr - hl, 2 * W) * 0.6f, -0.22f, 0.22f);
        }
        if (!shadow) {   // wet coat: wading soaks it, then it dries
          SkinState& ss = g_skin[a->id];
          bool inW = world::waterHeightAt(a->x, a->z) > a->y + 0.15f;
          ss.wet = inW ? std::min(1.0f, ss.wet + dt * 2) : std::max(0.0f, ss.wet - dt / 120.0f);
          if (inW) ss.shook = false;
          else if (!ss.shook && ss.wet > 0.85f && a->gaitV < 0.3f) { ss.shook = true; ss.shakeT = 1.6f; }
          ss.shakeT = std::max(0.0f, ss.shakeT - dt);
        }
        float fl = 0;
        if (a->flinch > 0) { if (!shadow) a->flinch = std::max(0.0f, a->flinch - dt * 3.5f); fl = a->flinch * a->flinch * std::sin(a->flinch * 18.0f); }   // v1.3.34 hit jolt
        Mat4 xf = Mat4::compose({a->x, a->y + a->leap + a->rear * 0.25f - 0.06f * a->flinch, a->z}, Quat::axisAngle({0, 1, 0}, a->yaw + 0.12f * fl) * Quat::axisAngle({1, 0, 0}, tp - 0.1f * fl) * Quat::axisAngle({0, 0, 1}, tr + 0.18f * fl), {sc, sc, sc});
        if (shadow) g_skinShadow.push_back({a, sm, xf});
        else {
          stepSkin(a, sm, dt);
          g_skinDraw.push_back({a, sm, xf});
          fx::blob(a->x, a->y + 0.04f, a->z, a->yaw, M.shadowRadius * (a->state == S_DOWNED ? 1.3f : 0.75f), M.shadowRadius * 1.25f);
        }
        continue;
      }
    }
    bool predator = a->sp == SP_WOLF || a->sp == SP_LEOPARD || a->sp == SP_BEAR;
    float sv = a->gaitV;
    float cyc = a->gaitT;
    float legLen = M.legPivots[0].y;
    float freq = sv < 0.05f ? 1 : clampf((0.75f + 0.32f * sv) * std::sqrt(0.7f / legLen), 0.6f, 2.8f);
    float stride = sv / freq;
    float wTrot = smooth01((sv - 2.0f) / 1.5f), wRun = smooth01((sv - 5.5f) / 2.0f);
    const GaitDef& fast = predator && a->sp != SP_BEAR ? BOUND : GALLOP;
    float duty = WALK.duty + (TROT.duty - WALK.duty) * wTrot + (fast.duty - TROT.duty) * wRun;
    float amp = std::min(stride * duty * 0.5f, legLen * (0.42f + 0.25f * wRun));
    float lift = legLen * (0.1f + 0.1f * wTrot + 0.12f * wRun) * smooth01(sv / 0.4f);

    float spine = 0, bob = 0, roll = 0;
    if (a->state != S_DOWNED && sv > 0.05f) {
      float t2 = cyc * TAU;
      bob = (std::sin(2 * t2) * 0.012f * (1 - wTrot) + std::fabs(std::sin(t2)) * 0.03f * wTrot * (1 - wRun) + std::sin(t2) * 0.06f * wRun) * legLen;
      spine = std::sin(t2 + 0.6f) * (0.02f + 0.07f * wRun);
      roll = std::sin(t2) * 0.025f * (1 - wRun);
    } else if (a->state != S_DOWNED) {
      bob = std::sin(E.clock * 1.6f + a->id) * 0.004f;
    }
    Quat q = Quat::axisAngle({0, 1, 0}, a->yaw);
    if (a->fall > 0) q = q * Quat::axisAngle({0, 0, 1}, (a->fall * PI) / 2);
    if (a->rear > 0.01f) q = q * Quat::axisAngle({1, 0, 0}, -a->rear * 0.75f);
    else if (a->leap > 0.01f) q = q * Quat::axisAngle({1, 0, 0}, -0.25f * signf(a->speed));
    if (a->flinch > 0) { if (!shadow) a->flinch = std::max(0.0f, a->flinch - dt * 3.5f); roll += 0.18f * a->flinch * a->flinch * std::sin(a->flinch * 18.0f); }   // v1.3.34 hit jolt
    q = q * Quat::axisAngle({1, 0, 0}, spine) * Quat::axisAngle({0, 0, 1}, roll);
    Mat4 base = Mat4::compose({a->x, a->y + bob + a->fall * M.shadowRadius * 0.35f + a->leap + a->rear * 0.25f, a->z}, q, {1, 1, 1});
    float dCam = hypot2(a->x - render::cam.pos.x, a->z - render::cam.pos.z);
    Batches* T[2];
    int nT = 0;
    if (shadow) T[nT++] = &B[a->sp];
    else {
      if (dCam < W_MID + W_BAND + 1) T[nT++] = &B[a->sp];
      if (dCam > W_MID - 1) T[nT++] = &B[a->sp + SP_COUNT];
    }
#define WADD(field, mat) do { Mat4 m_ = (mat); for (int t_ = 0; t_ < nT; t_++) T[t_]->field.add(m_); } while (0)
    WADD(body, base);
    float headPitch = a->state == S_DOWNED ? 0.3f : a->pitch - a->lunge * 0.45f - bob * 1.5f / std::max(0.2f, legLen);
    // head turns to watch the player when the animal has noticed them
    float hy = 0;
    if (a->state != S_DOWNED && a->aware > 0.25f) {
      float rel = std::atan2(E.player.pos.x - a->x, E.player.pos.z - a->z) - a->yaw;
      while (rel > PI) rel -= TAU;
      while (rel < -PI) rel += TAU;
      hy = clampf(rel, -0.9f, 0.9f) * std::min(1.0f, (a->aware - 0.25f) * 3.0f) * (1.0f - std::min(1.0f, std::fabs(a->speed) / 4.0f));
    }
    static std::unordered_map<int, float> s_head;
    float& sh = s_head[a->id];
    sh += (hy - sh) * 0.12f;
    WADD(head, base * Mat4::compose(M.headPivot, Quat::axisAngle({0, 1, 0}, sh) * Quat::axisAngle({1, 0, 0}, headPitch), {1, 1, 1}));

    for (int L = 0; L < 4; L++) {
      bool front = L < 2;
      float l1 = front ? M.lenF1 : M.lenH1, l2 = front ? M.lenF2 : M.lenH2;
      Vec3 hip = M.legPivots[L];
      float groundY = -(hip.y + bob) + M.footLen;
      float fz = 0, fy = 0, curl = 0;
      if (a->state == S_DOWNED) {
        fz = front ? 0.12f : -0.1f;
        fy = hip.y * 0.45f;
        curl = 0.8f;
      } else if (a->leap > 0.05f) {
        fz = front ? legLen * 0.55f : -legLen * 0.6f;
        fy = legLen * (front ? 0.45f : 0.2f);
        curl = front ? 1 : 0.3f;
      } else if (a->rear > 0.3f && front) {
        fz = legLen * 0.35f;
        fy = hip.y * 0.5f + std::sin(E.clock * 9 + L) * 0.08f;
        curl = 0.6f;
      } else if (sv < 0.05f) {
        fz = front ? 0.02f : -0.02f;
      } else {
        float z1, y1, c1, z2, y2, c2, z3, y3, c3;
        footAt(WALK, cyc, L, amp, lift, z1, y1, c1);
        footAt(TROT, cyc, L, amp, lift, z2, y2, c2);
        footAt(fast, cyc, L, amp, lift, z3, y3, c3);
        fz = z1 + (z2 - z1) * wTrot; fy = y1 + (y2 - y1) * wTrot; curl = c1 + (c2 - c1) * wTrot;
        fz += (z3 - fz) * wRun; fy += (y3 - fy) * wRun; curl += (c3 - curl) * wRun;
      }
      float tz = fz, ty = groundY + fy;
      float a1, a2;
      solveLeg(l1, l2, tz, ty, front, a1, a2);
      Mat4 hipM = base * Mat4::translate(hip);
      Mat4 up = hipM * rotAt({0, 0, 0}, a1);
      Vec3 knee(0, -std::cos(a1) * l1, std::sin(a1) * l1);
      Mat4 lo = hipM * rotAt(knee, a2);
      Vec3 ankle(0, knee.y - std::cos(a2) * l2, knee.z + std::sin(a2) * l2);
      float footA = -curl * (front ? (M.paw ? 1.1f : 1.6f) : (M.paw ? 0.7f : 1.0f)) * (a->state == S_DOWNED ? 0.6f : 1);
      Mat4 ft = hipM * rotAt(ankle, footA + spine);
      if (front) WADD(upperF, up); else WADD(upperH, up);
      if (front) WADD(lowerF, lo); else WADD(lowerH, lo);
      if (front) WADD(footF, ft); else WADD(footH, ft);
    }
    if (!shadow) fx::blob(a->x, a->y + 0.04f, a->z, a->yaw, M.shadowRadius * (a->fall > 0.5f ? 1.3f : 0.75f), M.shadowRadius * 1.25f);
  }
  for (int sp = 0; sp < NB; sp++) {
    Batches& b = B[sp];
    for (DynBatch* d : {&b.body, &b.head, &b.upperF, &b.lowerF, &b.upperH, &b.lowerH, &b.footF, &b.footH}) d->upload();
  }
}

static void drawBatches(Batches* B, int n) {
  Shader& s = render::object(VFmt::P3C4, IM_FULL, SeasonKind::None, OF_FUR | OF_SOFT);
  for (int sp = 0; sp < n; sp++) {
    if (n > SP_COUNT) {
      if (sp < SP_COUNT) s.set2f("u_fade", W_MID, W_MID + W_BAND);
      else { s.set2f("u_fade", 0, 0); s.set2f("u_fadeIn", W_MID, W_MID + W_BAND); }
    }
    Batches& b = B[sp];
    for (DynBatch* d : {&b.body, &b.head, &b.upperF, &b.lowerF, &b.upperH, &b.lowerH, &b.footF, &b.footH}) d->draw();
  }
  s.set2f("u_fade", 0, 0);
  s.set2f("u_fadeIn", 0, 0);
}

float g_alpha = 1;
void snapshot() { for (auto& a : animals) { a->px = a->x; a->py = a->y; a->pz = a->z; a->pyaw = a->yaw; a->pphase = a->phase; a->pv = true; } }
void setAlpha(float a) { g_alpha = clampf(a, 0, 1); }
// draw-time interpolation: temporarily place every animal between its last two simulated states
struct Saved { float x, y, z, yaw, phase; };
static std::vector<Saved> g_saved;
static void interpBegin() {
  g_saved.resize(animals.size());
  for (size_t i = 0; i < animals.size(); i++) {
    Animal* a = animals[i].get();
    g_saved[i] = {a->x, a->y, a->z, a->yaw, a->phase};
    if (!a->pv || std::fabs(a->x - a->px) + std::fabs(a->z - a->pz) > 6) continue;  // spawned or teleported: no blend
    float t = g_alpha;
    float dy = a->yaw - a->pyaw;
    while (dy > PI) dy -= TAU;
    while (dy < -PI) dy += TAU;
    a->x = a->px + (a->x - a->px) * t; a->y = a->py + (a->y - a->py) * t; a->z = a->pz + (a->z - a->pz) * t;
    a->yaw = a->pyaw + dy * t; a->phase = a->pphase + (a->phase - a->pphase) * t;
  }
}
static void interpEnd() {
  for (size_t i = 0; i < animals.size() && i < g_saved.size(); i++) { Animal* a = animals[i].get(); const Saved& s = g_saved[i]; a->x = s.x; a->y = s.y; a->z = s.z; a->yaw = s.yaw; a->phase = s.phase; }
}

// v1.1.4: scavengers: a while after a kill, crows come down to the carcass and hop about it pecking.
// v1.1.6: walk up close and they burst up and fly AWAY (they used to fly towards you and hover), wings beating,
// climbing and banking off; they come back only after you have left the kill alone for a while.
static void drawScavengers() {
  static Mesh crow[4];   // 0 folded (on the ground), 1 wings up, 2 level, 3 down
  if (!crow[0].valid()) {
    for (int f = 0; f < 4; f++) {
      Shape c;
      const char* blk = "#141418"; const char* sheen = "#1d2030";
      c.ball(blk, {0, 0.11f, 0}, {0.075f, 0.08f, 0.16f}, {0.12f, 0, 0});                 // body, chest up a little
      c.ball(sheen, {0, 0.135f, 0.02f}, {0.06f, 0.05f, 0.11f});                          // glossy back
      c.ball(blk, {0, 0.18f, 0.135f}, {0.048f, 0.05f, 0.058f});                          // head
      c.cone("#2b2b30", {0, 0.178f, 0.18f}, 0.02f, 0.07f, 5, {PI * 0.5f, 0, 0}, {1, 0.75f, 1});   // heavy beak
      c.ball("#cfa040", {0.03f, 0.19f, 0.15f}, {0.008f, 0.008f, 0.008f});                // eye glint
      c.ball("#cfa040", {-0.03f, 0.19f, 0.15f}, {0.008f, 0.008f, 0.008f});
      c.box(blk, {0, 0.115f, -0.2f}, {0.09f, 0.012f, 0.12f}, {-0.15f, 0, 0});            // wedge tail
      float up = f == 1 ? 0.9f : f == 2 ? 0.05f : f == 3 ? -0.55f : 0;
      for (int sd = -1; sd <= 1; sd += 2) {
        if (f == 0) { c.ball(blk, {sd * 0.068f, 0.125f, -0.03f}, {0.016f, 0.05f, 0.13f}); continue; }   // folded at the sides
        // spread wing: inner arm and outer hand with fingered primaries
        float a = sd * up;
        Vec3 sh{sd * 0.06f, 0.14f, 0.0f};
        Vec3 el{sh.x + sd * 0.16f * std::cos(up), sh.y + 0.16f * std::sin(up), 0.0f};
        c.ball(blk, {(sh.x + el.x) * 0.5f, (sh.y + el.y) * 0.5f, -0.005f}, {0.09f, 0.012f, 0.075f}, {0, 0, a});
        for (int k = 0; k < 4; k++) {
          float sp = (k - 1.5f) * 0.035f;
          Vec3 tip{el.x + sd * 0.17f * std::cos(up), el.y + 0.17f * std::sin(up), sp - 0.03f};
          c.rod(blk, el, tip, 0.016f, 0.006f, 3);
        }
      }
      if (f == 0) for (int sd = -1; sd <= 1; sd += 2) c.rod("#2e2e33", {sd * 0.025f, 0.05f, 0.01f}, {sd * 0.025f, 0, 0.02f}, 0.006f, 0.006f, 3);
      crow[f] = uploadMesh(c.build(true));
    }
  }
  struct Flock { double flushT = -1, leftT = -1; };
  static std::unordered_map<int, Flock> flocks;
  Shader* sh = nullptr;
  const Vec3& P = E.player.pos;
  for (auto& up : animals) {
    Animal* a = up.get();
    if (a->state != S_DOWNED || a->downT < 25) { flocks.erase(a->id); continue; }
    float dx = a->x - P.x, dz = a->z - P.z, d2 = dx * dx + dz * dz;
    Flock& fl = flocks[a->id];
    float pd = std::sqrt(d2);
    if (fl.flushT < 0 && pd < 14) fl.flushT = E.clock;                       // spooked
    if (fl.flushT >= 0) {                                                    // gone until you have left it 25 s
      if (pd > 35) { if (fl.leftT < 0) fl.leftT = E.clock; else if (E.clock - fl.leftT > 25) fl = Flock(); }
      else fl.leftT = -1;
    }
    if (d2 > 90.0f * 90.0f) continue;
    float ft = fl.flushT >= 0 ? (float)(E.clock - fl.flushT) : -1;
    if (ft > 9) continue;                                                    // flown off out of sight
    float ax = dx / std::max(pd, 0.1f), az = dz / std::max(pd, 0.1f);       // away from the player (carcass minus player)
    int n = 2 + (int)(std::fmod(std::fabs(a->x * 3.7f + a->z), 1.0f) * 3);
    for (int i = 0; i < n; i++) {
      float ph = i * 2.1f + a->x;
      float ang = ph + 0.25f * std::sin((float)E.clock * 0.7f + i);
      float r = 0.9f + 0.4f * std::sin(ph * 1.7f);
      float x = a->x + std::cos(ang) * r, z = a->z + std::sin(ang) * r;
      float y = world::getTerrainHeight(x, z);
      float yaw = ang + PI * 0.5f, pitch = 0, roll = 0;
      int f = 0;
      if (ft < 0) y += std::max(0.0f, std::sin((float)E.clock * 5.0f + ph * 3.0f)) * 0.06f;   // hopping and pecking
      else {
        float t = std::max(0.0f, ft - i * 0.15f);                            // they lift off one after another
        float spread = (i - n * 0.5f) * 0.5f;
        float dist = 7.0f * t + 1.2f * t * t;
        float bank = std::sin(t * 0.9f + ph) * 0.6f;
        Vec3 dir(ax * std::cos(spread * 0.3f + bank * 0.4f) - az * std::sin(spread * 0.3f + bank * 0.4f), 0,
                 az * std::cos(spread * 0.3f + bank * 0.4f) + ax * std::sin(spread * 0.3f + bank * 0.4f));
        x += dir.x * dist; z += dir.z * dist;
        y += std::min(1.0f, t * 2.5f) * (1.0f + 2.2f * t) + spread * 0.4f;
        yaw = std::atan2(dir.x, dir.z); pitch = -0.25f; roll = -bank * 0.5f;
        float beat = (float)E.clock * (t < 1.2f ? 14.0f : 9.0f) + i;   // fast flapping at take-off
        f = 1 + ((int)beat % 3);
      }
      if (!render::sphereVisible({x, y, z}, 0.6f)) continue;
      if (!sh) { sh = &render::object(VFmt::P3C4N4, IM_NONE, SeasonKind::None, 0); render::setEmissive(*sh, Color(0, 0, 0), 0); }
      Quat q = Quat::axisAngle({0, 1, 0}, yaw) * Quat::axisAngle({1, 0, 0}, pitch) * Quat::axisAngle({0, 0, 1}, roll);
      render::setModel(*sh, Mat4::compose({x, y, z}, q, {1.35f, 1.35f, 1.35f}));
      crow[f].draw();
    }
  }
}
void draw() {
  interpBegin();
  fill(false);
  interpEnd();
  glEnable(GL_CULL_FACE);
  drawBatches(g_batch, SP_COUNT * 2);
  drawSkinList(g_skinDraw, false);
  drawScavengers();
}

void drawShadow() {
  interpBegin();
  fill(true);
  interpEnd();
  drawBatches(g_shadowBatch, SP_COUNT);
  drawSkinList(g_skinShadow, true);
}

void drawBlobs() {}

}  // namespace wildlife
