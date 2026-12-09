#include <cstring>
#include "fx.h"
#include "secrets.h"
#include "skills.h"
#include "../render/water.h"
#include "../render/envmap.h"
#include "../render/sky.h"
#include "extras.h"
#include "../ui/screens.h"
#include "events.h"
#include "player.h"
#include "engine.h"
#include "archery.h"
#include "wildlife.h"
#include "resources.h"
#include "npcs.h"
#include "village.h"
#include "buildings.h"
#include "props.h"
#include "season.h"
#include "../world/terrain.h"
#include "../world/forest.h"
#include "../models/temple.h"
#include "../models/houses.h"
#include "../models/models.h"
#include "../platform/platform.h"
#include "../render/render.h"
#include "../audio/audio.h"
#include <set>

namespace {
float g_feetY = 0;
float g_eyeH = 1.65f;
float g_footT = 0;
double g_stride = 0;   // walk cycle phase: one step per pi; the head dips and the foot lands together
float g_slowT = 0;
Vec3 g_vel;
Vec3 g_hvel, g_lastP;   // horizontal velocity from the last frame's movement (audio doppler)
bool g_lmb = false, g_rmb = false;
float g_fov = 75;
// v1.3.34 camera juice: release kick, hold-breath sway, landing and hurt shake, a small fov punch
float g_kick = 0, g_kickV = 0, g_shake = 0, g_fovPunch = 0, g_holdT = 0;
Mat4 g_camWorld;
Vec3 g_fwd{0, 0, -1};
std::set<std::string> g_synced;

void popupItems(const Cost& delta) {
  for (auto& d : delta)
    if (d.second > 0) popup("+" + std::to_string(d.second) + " " + itemLabel(d.first));
}

QuestTarget targetForMaterial(const std::string& item) {
  const Vec3& p = E.player.pos;
  int rt = item == "wood" ? RES_WOOD : item == "stone" ? RES_STONE : item == "fiber" ? RES_FIBER : item == "herb" ? RES_HERB : -1;
  if (rt >= 0) {
    const ResNode* n = resources::nearestOfType((ResType)rt, p.x, p.z);
    if (n) return {true, n->x, n->z, std::string("Gather ") + itemLabel(item)};
    return {};
  }
  int sp = item == "deer_pelt" ? SP_DEER : item == "boar_hide" ? SP_BOAR : item == "goral_horn" ? SP_GORAL : -1;
  if (sp >= 0) {
    float x, z;
    if (wildlife::nearestHerd((Species)sp, p.x, p.z, x, z)) {
      const char* nm = sp == SP_DEER ? "deer" : sp == SP_BOAR ? "boar" : "mountain goat";
      return {true, x, z, std::string("Hunt ") + nm + " for " + itemLabel(item)};
    }
  }
  return {};
}

QuestTarget buildTarget(const std::string& id) {
  for (auto& b : A.buildings) {
    if (b.id != id) continue;
    if (b.built) return {};
    for (auto& c : b.cost)
      if (invCount(c.first) < c.second) return targetForMaterial(c.first);
    const Vec3& p = E.player.pos;
    if (hypot2(p.x, p.z) > 22) return {true, 0, 0, "Return to the village to build the " + b.name + " [B]"};
    return {};
  }
  return {};
}

QuestTarget recruitTarget(const std::string& id) {
  for (auto& s : A.specialists) {
    if (s.id != id) continue;
    if (s.recruited) return {};
    float x, z;
    const Camp* c = npcs::camp(id);
    if (!npcs::position(id, x, z)) { x = c->campX; z = c->campZ; }
    return {true, x, z, "Find " + s.name + " in " + c->area};
  }
  return {};
}

std::string activeQuestId() {
  for (auto& q : A.quests)
    if (!q.completed) return q.id;
  return "";
}

QuestTarget computeQuestTarget() {
  const Vec3& p = E.player.pos;
  std::string q = activeQuestId();
  Animal* carcass = wildlife::findCarcass(p.x, p.z, 80);
  if (carcass && (q == "ch1" || q == "ch7")) return {true, carcass->x, carcass->z, "Harvest your kill [E]"};
  auto first = [](std::initializer_list<QuestTarget> l) {
    for (auto& t : l) if (t.valid) return t;
    return QuestTarget{};
  };
  if (q == "ch1") {
    float x, z;
    if (wildlife::nearestHerd(SP_DEER, p.x, p.z, x, z)) return {true, x, z, "Hunt deer — crouch [C] to sneak closer"};
    return {};
  }
  if (q == "ch2") return buildTarget("hunter_hut");
  if (q == "ch3") return first({recruitTarget("carpenter"), recruitTarget("herbalist")});
  if (q == "ch4") {
    QuestTarget best;
    float bd = 1e30f;
    for (auto& c : A.clues) {
      if (c.discovered) continue;
      float d = hypot2(c.x - p.x, c.z - p.z);
      if (d < bd) { bd = d; best = {true, c.x, c.z, "Discover: " + c.title}; }
    }
    return best;
  }
  if (q == "ch5") return buildTarget("herbalist_lodge");
  if (q == "ch6") return first({buildTarget("carpenter_workshop"), buildTarget("watchtower")});
  if (q == "ch7") return buildTarget("bridge");
  if (q == "ch8")
    return first({recruitTarget("builder"), recruitTarget("carpenter"), recruitTarget("herbalist"), buildTarget("hunter_hut"), buildTarget("herbalist_lodge"), buildTarget("carpenter_workshop"), buildTarget("watchtower")});
  return {};
}

void startSync(const Shrine& sh) {
  auto& C = E.cutscene;
  C.t = 0; C.dur = 11; C.x = sh.x; C.y = sh.y; C.z = sh.z; C.yaw = sh.yaw; C.name = sh.name;
  ambience::ringBell(3, 2.4f);
  auto& bl = E.player.blessed;
  if (g_synced.count(sh.name) || std::find(bl.begin(), bl.end(), sh.name) != bl.end()) return;
  g_synced.insert(sh.name);
  bl.push_back(sh.name);
  props::markSummit(sh.name.c_str());
  E.player.maxHp += 25;
  E.player.hp = E.player.maxHp;
  actions::addScore(500);
  int found = 0;
  for (auto& c : A.clues)
    if (!c.discovered && hypot2(c.x - sh.x, c.z - sh.z) < 190) { actions::discoverClue(c.id); found++; }
  std::string name = sh.name;
  int maxHp = (int)E.player.maxHp;
  actions::later(10.5, [name, maxHp, found] {
    std::string msg = "Your prayers echo across " + name + ". +500 renown, maximum health +25 (now " + std::to_string(maxHp) + "), fully healed.";
    if (found) msg += " " + std::to_string(found) + " landmark" + (found > 1 ? "s" : "") + " revealed from the summit.";
    actions::notify(msg);
    audio::victoryFanfare();
  });
}

std::string promptText() {
  const Vec3& p = E.player.pos;
  const Shrine* sh = temple::nearShrine(p.x, p.z, 12);
  if (sh && p.y > sh->y) return "[E] Pray at the " + sh->name + " temple";
  for (auto& G : world::GAPS) {
    float ox = p.x - G.rx, oz = p.z - G.rz;
    if (ox * ox + oz * oz < 30) return G.pillars ? "Stepping pillars ahead: jump from one to the next [Space]" : "Gap ahead: sprint [Shift] and jump [Space] at the edge";
  }
  if (wildlife::findCarcass(p.x, p.z, 3.2f)) return "[E] Harvest";
  { float tx, ty, tz, tw; if (events::traderPos(tx, ty, tz, tw) && hypot2(tx - p.x, tz - p.z) < 3.2f) return "[E] Trade with the caravan"; }
  { std::string who = village::residentInfo(p.x, p.z, false); if (!who.empty()) return "[E] Talk to " + who; }
  if (extras::nearBoard(p.x, p.z)) return "[E] Read the notice board";
  if (extras::sleepSpot(p.x, p.z) && extras::sleepBlocked().empty()) return "[E] Sleep until dawn";
  NpcRt* npc = npcs::find(p.x, p.z, 3.6f);
  ResNode* node = resources::find(p.x, p.z, 3.0f);
  if (node && !(npc && hypot2(npc->x - p.x, npc->z - p.z) < hypot2(node->x - p.x, node->z - p.z) + 0.8f))
    return std::string("[E] Gather ") + RES_INFO[node->type].name + " (" + std::to_string(node->left) + " left)";
  if (npc) return "[E] Talk to " + npc->name;
  for (auto& c : A.clues)
    if (!c.discovered && hypot2(c.x - p.x, c.z - p.z) < 4.5f) return "[E] Inspect " + c.title;
  if (invCount("arrow") <= 0) return "Out of arrows: press [R] to craft 10 from 1 timber";
  return "";
}

}  // namespace

namespace player {

void syncFeet() {
  g_feetY = E.player.pos.y - 1.7f;
  g_vel = {0, 0, 0};
  E.player.velY = 0;
}

void reset() {
  g_feetY = world::getTerrainHeight(0, 9);
  g_eyeH = 1.65f;
  g_vel = {0, 0, 0};
  g_lmb = g_rmb = false;
  g_synced.clear();
}

Mat4 cameraWorld() { return g_camWorld; }
Vec3 cameraForward() { return g_fwd; }
float fov() { return g_fov; }

void releaseBow() {
  auto& B = E.bow;
  if (!B.drawing) return;
  B.drawing = false;
  if (B.draw > 0.05f && invCount("arrow") > 0 && B.cooldown <= 0) {
    archery::fire(render::cam.pos, g_fwd, std::max(0.3f, B.draw), B.aiming);
    actions::addItems({{"arrow", -1}});
    B.cooldown = 0.4f;
    B.lastShotPower = B.draw;
    g_kickV += 0.9f * B.draw; g_fovPunch += 2.5f * B.draw;   // v1.3.34: the bow kicks the view up a touch
    audio::bowRelease(0.55f + 0.45f * B.draw, 0.1f);  // your own bow: same real string-and-limb release
  }
  B.draw = 0;
}

// walkable height for the player: terrain, floors, bridges, plus the tops of rocks, stumps and logs to stand on
// trails and roads may be steeper than open slopes (roads into the new country cross rolling ground and fords)
static bool onPath(float x, float z) { return world::nearRoute(x, z) < 7.0f || world::pathDistance(x, z) < 4.0f; }
static float groundAt(float x, float z) {
  float cy;   // inside the cave behind the falls the floor replaces the cliff above it
  if (secrets::caveFloor(x, z, E.player.pos.y - 1.6f, cy)) return cy;
  float g = std::max(walkHeight(x, z), forest::obstacleTop(x, z));
  if (secrets::bridgeDeck(x, z, E.player.pos.y - 1.6f, cy)) g = std::max(g, cy);
  return g;
}

void jump() {
  auto& P = E.player;
  if (P.onGround) { P.velY = 6.6f; P.onGround = false; P.crouching = false; }
}

void tryPlace() {
  auto& w = E.world;
  if (w.placing.empty()) return;
  if (!w.previewValid) {
    actions::notify(w.previewReason.empty() ? "Cannot build here" : w.previewReason);
    audio::crispClick();
    return;
  }
  actions::placeBuilding(w.placing, w.previewPos, w.previewRot);
}

void interact() {
  const Vec3& p = E.player.pos;
  const Shrine* sh = temple::nearShrine(p.x, p.z, 12);
  if (sh && p.y > sh->y) { startSync(*sh); return; }
  { float tx, ty, tz, tw; if (events::traderPos(tx, ty, tz, tw) && hypot2(tx - p.x, tz - p.z) < 3.2f) { screens::openMarket(); audio::coinPickup(); return; } }
  { std::string info = village::residentInfo(p.x, p.z, true); if (!info.empty()) { actions::notify(info); audio::crispClick(); return; } }
  if (extras::nearBoard(p.x, p.z)) { A.boardOpen = true; audio::crispClick(); return; }
  if (extras::sleepSpot(p.x, p.z) && extras::sleepBlocked().empty()) { extras::sleep(); return; }
  if (Animal* carcass = wildlife::findCarcass(p.x, p.z, 3.2f)) {
    CarcassYield r = wildlife::harvestCarcass(carcass);
    actions::addItems(r.yields);
    actions::addScore(120);
    popupItems(r.yields);
    audio::coinPickup();
    std::string nm = r.name;
    for (auto& c : nm) c = (char)std::tolower((unsigned char)c);
    actions::notify("Harvested the " + nm + ".");
    return;
  }
  NpcRt* npc = npcs::find(p.x, p.z, 3.6f);
  ResNode* node = resources::find(p.x, p.z, 3.0f);
  if (node && npc && hypot2(npc->x - p.x, npc->z - p.z) < hypot2(node->x - p.x, node->z - p.z) + 0.8f) node = nullptr;
  if (node) {
    HarvestResult r = resources::harvest(*node);
    actions::addItems({{r.item, r.amount}});
    actions::addScore(15);
    popupItems({{r.item, r.amount}});
    // v1.3.34 gathering juice: a solid chop / knock, chips or leaves flying, and a small jolt of the view
    if (node->type == RES_WOOD) { audio::arrowThunk(0.9f, 0.0f, true); audio::footstepWood(); }
    else if (node->type == RES_STONE) { audio::arrowThunk(0.7f, 0.0f, false); audio::footstepStone(); }
    else { audio::foliageRustle(0.8f); audio::tone(Wave::Sine, 660, 990, 0.12f, 0.05f); }
    fx::dust({node->x, world::getTerrainHeight(node->x, node->z) + 0.6f, node->z}, 5, 0.4f);
    g_shake = std::min(1.0f, g_shake + 0.18f);
    if (r.depleted) actions::notify(r.name + " gathered clean. It will regrow in a while.");
    return;
  }
  if (npc) {
    actions::openDialogue(npc->id);
    audio::confirmSelect();
    return;
  }
  for (auto& c : A.clues)
    if (!c.discovered && hypot2(c.x - p.x, c.z - p.z) < 4.5f) {
      actions::discoverClue(c.id);
      audio::powerupChime();
      return;
    }
}

void onKeyPressed(int key) {
  if (!E.playing) return;
  auto& w = E.world;
  if (key == K_TAB || key == K_I) { actions::openTab(Tab::Inventory); return; }
  if (key == K_J) { actions::openTab(Tab::Quests); return; }
  if (key == K_B) { actions::openTab(Tab::Buildings); return; }
  if (key == K_M) { actions::openTab(Tab::Map); return; }
  if (key == K_K) { actions::openTab(Tab::Skills); return; }
  if (E.uiOpen) return;
  if (key == K_P && w.placing.empty()) {
    E.photo = !E.photo;
    E.photoStart = E.photo;
    return;
  }
  if (E.photo) return;
  if (!w.placing.empty()) {
    if (key == K_Q) w.previewRot -= PI / 8;
    if (key == K_E || key == K_R) w.previewRot += PI / 8;
    if (key == K_ESC) actions::cancelPlacement();
    if (key == K_ENTER) tryPlace();
    int slot = key >= K_1 && key <= K_6 ? key - K_1 : -1;
    if (slot >= 0 && w.placeKind != SK_COUNT) actions::cycleLook(slot);
    return;
  }
  if (key == K_E) interact();
  if (key == K_C || key == K_CTRL) E.player.crouching = !E.player.crouching;
  if (key == K_SPACE) jump();
  if (key == K_F) { E.bow.drawing = true; E.bow.draw = 0.8f; releaseBow(); }
}

void onMouseDown(int button) {
  if (!E.playing || E.uiOpen) return;
  if (button == 0) {
    if (!E.world.placing.empty()) { tryPlace(); return; }
    g_lmb = true;
    if (invCount("arrow") <= 0) { actions::notify("Out of arrows! Press [R] to craft 10 from 1 timber."); return; }
    E.bow.drawing = true;
  } else if (button == 1) {
    if (!E.world.placing.empty()) { actions::cancelPlacement(); return; }
    g_rmb = true;
  }
}

void onMouseUp(int button) {
  if (button == 0) { g_lmb = false; releaseBow(); }
  if (button == 1) g_rmb = false;
}

Vec3 velocity() { return g_hvel; }
float stridePhase() { return (float)g_stride; }
void update(float dt) {
  if (dt > 1e-4f) { Vec3 d = E.player.pos - g_lastP; g_hvel = d.lengthSq() < 400 ? Vec3{d.x / dt, 0, d.z / dt} : Vec3{0, 0, 0}; }
  g_lastP = E.player.pos;
  Input& in = platform::input();
  auto& CS = E.cutscene;
  if (CS.dur > 0) {
    CS.t += dt;
    float u = std::min(1.0f, CS.t / CS.dur);
    float e = u < 0.5f ? 2 * u * u : 1 - std::pow(-2 * u + 2, 2.0f) / 2;
    float arc = std::sin(u * PI);
    float ang = CS.yaw + e * TAU;
    float R = 18 + arc * 46;
    Vec3 cp(CS.x + std::sin(ang) * R, CS.y + 8 + arc * 26, CS.z + std::cos(ang) * R);
    Vec3 tgt(CS.x, CS.y + 11 - arc * 8, CS.z);
    Mat4 view = Mat4::lookAt(cp, tgt, {0, 1, 0});
    g_camWorld = view.inverse();
    g_fwd = (tgt - cp).normalized();
    if (u >= 1) {
      CS.dur = 0;
      E.player.yaw = CS.yaw;
      E.player.pitch = -0.05f;
    }
    return;
  }
  if (E.photo) {
    // photo mode: world frozen, free-flying camera; arrows change time of day / field of view
    static Vec3 cp;
    static float yaw = 0, pitch = 0, fov = 70;
    static bool init = false;
    if (!init || E.photoStart) { cp = E.player.pos; yaw = E.player.yaw; pitch = E.player.pitch; fov = g_settings.fov; init = true; E.photoStart = false; }
    if (in.captured) { yaw -= in.dx * g_settings.mouseSensitivity; pitch = clampf(pitch - in.dy * g_settings.mouseSensitivity, -1.5f, 1.5f); }
    Quat q = Quat::fromEulerYXZ(pitch, yaw, 0);
    Vec3 f = q.rotate({0, 0, -1}), rt = q.rotate({1, 0, 0});
    float sp = (in.down[K_SHIFT] ? 22.0f : 6.0f) * dt;
    if (in.down[K_W]) cp = cp + f * sp;
    if (in.down[K_S]) cp = cp - f * sp;
    if (in.down[K_D]) cp = cp + rt * sp;
    if (in.down[K_A]) cp = cp - rt * sp;
    if (in.down[K_E] || in.down[K_SPACE]) cp.y += sp;
    if (in.down[K_Q] || in.down[K_CTRL]) cp.y -= sp;
    cp.y = std::max(cp.y, world::getTerrainHeight(cp.x, cp.z) + 0.4f);
    Vec3 d = cp - E.player.pos;  // stay within 120 m of where you stood
    float dl = hypot2(d.x, d.z);
    if (dl > 120) { cp.x = E.player.pos.x + d.x / dl * 120; cp.z = E.player.pos.z + d.z / dl * 120; }
    if (in.down[K_RIGHT]) E.time = std::fmod(E.time + dt * 2.0f, 24.0f);
    if (in.down[K_LEFT]) E.time = std::fmod(E.time - dt * 2.0f + 24.0f, 24.0f);
    if (in.down[K_UP]) fov = std::max(20.0f, fov - dt * 25);
    if (in.down[K_DOWN]) fov = std::min(100.0f, fov + dt * 25);
    g_fov = fov;
    g_camWorld = Mat4::compose(cp, q, {1, 1, 1});
    g_fwd = f;
    return;
  }
  E.clock += dt;
  auto& P = E.player;
  auto& B = E.bow;
  bool active = E.playing && !E.uiOpen;
  if (!active) { g_lmb = false; g_rmb = false; if (B.drawing) releaseBow(); }

  if (E.playing) {
    float h = E.time;
    bool twilight = (h >= 4.0f && h < 8.0f) || (h >= 16.5f && h < 21.5f);
    bool night = h >= 21.5f || h < 4.0f;
    float next = E.time + dt * (twilight ? 0.022f : night ? 0.1f : 0.04f);
    if (next >= 24) nextDay();
    E.time = std::fmod(next, 24.0f);
  }

  if (active && in.captured) {
    float sens = g_settings.mouseSensitivity * (B.aiming ? 0.55f : 1);
    P.yaw -= in.dx * sens;
    P.pitch = clampf(P.pitch - in.dy * sens, -1.35f, 1.35f);
  }

  B.aiming = active && E.world.placing.empty() && g_rmb;
  B.cooldown = std::max(0.0f, B.cooldown - dt);
  if (B.drawing && active && invCount("arrow") > 0 && B.cooldown <= 0) B.draw = std::min(1.0f, B.draw + dt / (0.7f * skills::drawTime()));
  else if (!B.drawing) B.draw = std::max(0.0f, B.draw - dt * 4);

  float mz = 0, mx = 0;
  if (active) {
    mz = (in.down[K_W] || in.down[K_UP] ? 1.0f : 0.0f) - (in.down[K_S] || in.down[K_DOWN] ? 1.0f : 0.0f);
    mx = (in.down[K_D] || in.down[K_RIGHT] ? 1.0f : 0.0f) - (in.down[K_A] || in.down[K_LEFT] ? 1.0f : 0.0f);
  }
  {  // selftest: HW_WALKTEST="x,z,yaw" walks the real player physics forward from there and logs the path
    static const char* wt = std::getenv("HW_WALKTEST");
    static int wf = 0;
    if (wt) {
      wf++;
      float tx, tz, ty;
      if (wf <= 60 && std::sscanf(wt, "%f,%f,%f", &tx, &tz, &ty) == 3) { P.pos = {tx, world::getTerrainHeight(tx, tz) + 1.7f, tz}; g_feetY = P.pos.y - 1.7f; P.yaw = ty; g_vel = {0, 0, 0}; }
      if (wf > 60) { mz = 1; mx = 0; P.yaw = (float)std::atof(std::strrchr(wt, ',') + 1); }
      if (wf > 20 && wf % 20 == 0) std::printf("WALK %d %.2f %.2f %.2f\n", wf, P.pos.x, g_feetY, P.pos.z);
    }
  }
  P.sprinting = active && in.down[K_SHIFT] && mz > 0 && !P.crouching && !B.drawing;
  Vec3 fwd(-std::sin(P.yaw), 0, -std::cos(P.yaw));
  Vec3 side(std::cos(P.yaw), 0, -std::sin(P.yaw));
  Vec3 move = fwd * mz + side * mx;
  P.moving = move.lengthSq() > 0.01f;
  if (move.lengthSq() > 1) move.normalize();
  float speed = g_settings.playerSpeed;
  if (P.sprinting) speed *= g_settings.sprintMultiplier;
  if (P.crouching) speed *= 0.45f;
  if (season.snow > 0.45f && world::getTerrainHeight(P.pos.x, P.pos.z) > -0.3f && invCount("snowshoes") <= 0 && world::pathMask(P.pos.x, P.pos.z) < 0.4f)
    speed *= 1.0f - 0.25f * std::min(1.0f, (season.snow - 0.45f) * 3);  // deep snow drags without snowshoes (trails are trodden down)
  if (B.drawing || B.aiming) speed *= 0.6f;
  float ground0 = groundAt(P.pos.x, P.pos.z);
  float water0 = world::waterHeightAt(P.pos.x, P.pos.z);
  if (ground0 < water0 - 0.2f) speed *= 0.6f;
  if (ground0 < water0 - 1.15f) speed *= 0.6f;  // swimming
  g_vel = Vec3::lerp(g_vel, move * speed, std::min(1.0f, dt * (P.onGround ? 12 : 7)));

  float px0 = P.pos.x, pz0 = P.pos.z;
  P.pos.x += (g_vel.x + P.knock.x) * dt;
  P.pos.z += (g_vel.z + P.knock.z) * dt;
  P.knock *= std::max(0.0f, 1 - dt * 5);
  // standing still: last frame's position was already resolved against trees, rails and buildings
  static float rx = 1e9f, rz = 1e9f, ry = 1e9f;
  if (std::fabs(P.pos.x - rx) > 1e-4f || std::fabs(P.pos.z - rz) > 1e-4f || std::fabs(P.pos.y - ry) > 0.05f) {
    int pi_ = forest::profOpen ? forest::profOpen("treeCollision") : -1; forest::resolveTreeCollision(P.pos.x, P.pos.z, 0.38f, g_feetY); bridgeRailCollision(P.pos.x, P.pos.z, P.pos.y - 1.7f); if (forest::profClose) forest::profClose(pi_);
    resolveBuildingCollision(P.pos.x, P.pos.z, 0.38f);
    rx = P.pos.x; rz = P.pos.z; ry = P.pos.y;
  }
  P.pos.x = clampf(P.pos.x, -MAP_HALF + 4, MAP_HALF - 4);
  P.pos.z = clampf(P.pos.z, -MAP_HALF + 4, MAP_HALF - 4);

  float ground = groundAt(P.pos.x, P.pos.z);
  float caveY;
  bool inCave = secrets::caveFloor(P.pos.x, P.pos.z, g_feetY, caveY);   // the cliff above is not the floor here
  bool onTerrain = !inCave && ground <= world::getTerrainHeight(P.pos.x, P.pos.z) + 0.02f;
  float g0 = groundAt(px0, pz0);
  float moved = hypot2(P.pos.x - px0, P.pos.z - pz0);
  float grade = (ground - g0) / (moved > 0 ? moved : 1e-4f);
  if (!P.onGround && !onTerrain && ground > g_feetY && ground - g_feetY <= 0.4f) {
    g_feetY = ground;
    if (P.velY > 0) P.velY = 0;
  } else if (ground > g_feetY + (P.onGround ? 0.45f : 0.06f) || (!P.onGround && onTerrain && ground > g_feetY - 0.25f && grade > 1.3f) || (P.onGround && onTerrain && grade > (onPath(P.pos.x, P.pos.z) ? 1.35f : 0.95f))) {
    P.pos.x = px0;
    P.pos.z = pz0;
    if (P.onGround) g_vel *= 0.6f;
    ground = g0;
  }
  if (P.onGround && !inCave && ground <= world::getTerrainHeight(P.pos.x, P.pos.z) + 0.02f) {
    float sl = world::localSlope(P.pos.x, P.pos.z);
    float slMax = onPath(P.pos.x, P.pos.z) ? 1.35f : 0.95f;  // trails may be steeper than open slopes
    if (sl > slMax) {
      float gx = world::getTerrainHeight(P.pos.x + 0.6f, P.pos.z) - world::getTerrainHeight(P.pos.x - 0.6f, P.pos.z);
      float gz = world::getTerrainHeight(P.pos.x, P.pos.z + 0.6f) - world::getTerrainHeight(P.pos.x, P.pos.z - 0.6f);
      float gl = hypot2(gx, gz);
      if (gl < 1e-6f) gl = 1;
      float push = std::min(7.0f, (sl - slMax) * 6 + 2.5f) * dt;
      P.pos.x -= (gx / gl) * push;
      P.pos.z -= (gz / gl) * push;
      ground = groundAt(P.pos.x, P.pos.z);
    }
  }
  P.velY += g_settings.gravity * dt;
  g_feetY += P.velY * dt;
  if (g_feetY <= ground || (P.onGround && g_feetY - ground < 0.5f && P.velY <= 0)) {
    if (!P.onGround && P.velY < -6.5f) g_shake = std::min(1.0f, g_shake + (-P.velY - 6.5f) * 0.12f);   // v1.3.34: a hard landing jolts
    if (!P.onGround && P.velY < -3.0f) {  // landing a jump in the water: a proper splash
      float ws = world::waterHeightAt(P.pos.x, P.pos.z);
      if (ws > ground - 0.05f && ws > world::getTerrainHeight(P.pos.x, P.pos.z) + 0.05f) water::ripple(P.pos.x, ws, P.pos.z, 1.4f, 1.3f);
    }
    g_feetY = ground;
    P.velY = 0;
    P.onGround = true;
  } else P.onGround = false;
  if (P.onGround) {
    const Gap* G = world::gapAt(P.pos.x, P.pos.z, g_feetY);
    if (G) {
      P.pos.x = G->rx;
      P.pos.z = G->rz;
      P.yaw = G->yaw;
      g_feetY = walkHeight(G->rx, G->rz);
      g_vel = {0, 0, 0};
      P.hp = std::max(5.0f, P.hp - 10);
      actions::notify(G->pillars ? "You slipped off the pillars. Take a running jump from one to the next." : "You fell into the ravine. Sprint [Shift] and jump [Space] right at the edge.");
      audio::tone(Wave::Sine, 300, 120, 0.35f, 0.12f);
    }
  }
  g_eyeH += ((P.crouching ? 1.05f : 1.65f) - g_eyeH) * std::min(1.0f, dt * 10);
  // the stride follows how fast you actually cover ground (steps ~0.75 m walking, ~1.15 m running)
  bool stepping = P.moving && P.onGround;
  int stepNow = 0;
  if (stepping) {
    float sp = std::sqrt(g_hvel.x * g_hvel.x + g_hvel.z * g_hvel.z);
    // cadence like a person: ~1.9 steps/s walking, ~3.0 running, ~1.3 crouched; slower when held back (snow, water,
    // drawing the bow), so the interval between steps really changes with the gait
    float nominal = g_settings.playerSpeed * (P.sprinting ? g_settings.sprintMultiplier : 1.0f) * (P.crouching ? 0.45f : 1.0f);
    float cadence = P.sprinting ? 3.0f : P.crouching ? 1.3f : 1.9f;
    float rate = cadence * clampf(sp / std::max(nominal, 0.1f), 0.45f, 1.15f);   // steps per second
    double before = g_stride;
    g_stride += dt * rate * PI;
    stepNow = (int)std::floor(g_stride / PI) - (int)std::floor(before / PI);
  }
  float headBob = stepping ? -std::fabs((float)std::sin(g_stride)) * (P.sprinting ? 0.07f : 0.035f) + (P.sprinting ? 0.035f : 0.0175f) : 0;
  P.pos.y = g_feetY + g_eyeH + headBob;
  {
    // deep water: swim with the head above the surface instead of walking along the lake bed with the eyes under it
    float wl = world::waterHeightAt(P.pos.x, P.pos.z);
    float swimEye = wl + 0.42f + std::sin(E.clock * 1.7f) * 0.03f;
    static float s_swim = 0;
    float want = P.pos.y < swimEye ? 1.0f : 0.0f;
    s_swim += (want - s_swim) * std::min(1.0f, dt * 4);
    if (s_swim > 0.001f) P.pos.y = lerpf(P.pos.y, std::max(P.pos.y, swimEye), s_swim);
  }

  if (P.moving && P.onGround && active) {
    if (stepNow > 0) {   // a footfall: exactly when the head bottoms out
      g_footT = 0;
      // the surface underfoot picks the sound
      float terr = world::getTerrainHeight(P.pos.x, P.pos.z);
      bool onFloor = ground > terr + 0.12f;  // floors, decks, bridges, stairs
      float wsurf = world::waterHeightAt(P.pos.x, P.pos.z);
      if (ground < wsurf + 0.2f && !onFloor) { audio::footstepWater(); water::ripple(P.pos.x, wsurf, P.pos.z, P.sprinting ? 1.0f : 0.6f, P.sprinting ? 0.5f : 0.15f); }
      else if (onFloor) audio::footstepWood();
      bool onPath = world::pathDistance(P.pos.x, P.pos.z) < 2.6f || world::nearRoute(P.pos.x, P.pos.z) < 2.6f;
      if (ground < wsurf + 0.2f || onFloor) {}
      else if (season.snow > 0.45f) audio::footstepSnow();
      else {
        envmap::Surface sf = envmap::surfaceAt(P.pos.x, P.pos.z);  // baked surface map
        if (sf == envmap::SURF_STONE) audio::footstepStone();
        else if (sf == envmap::SURF_EARTH) { if (!P.crouching) audio::footstepStone(); }  // packed earth: firmer, duller step
        else if (onPath) audio::footstepStone();   // roads and trails: packed earth, never grass or leaves
        else if (!P.crouching) {   // v1.1.11: mud on the river bank and after rain, dry leaf litter in autumn woods
          RiverHit rq = world::riverQuery(P.pos.x, P.pos.z);
          bool mud = (rq.d < rq.hw + 4.0f) || sky::rainAmount() > 0.15f;
          if (mud) audio::footstepMud();
          else if (season.autumn > 0.5f && season.snow < 0.3f && envmap::canopyAt(P.pos.x, P.pos.z) > 0.3f) audio::footstepLeaves();
          else audio::footstepGrass();
        }
      }
      // brushing through undergrowth: with the step itself, only where plants actually crowd the ground
      if (!onFloor && !onPath && season.snow < 0.6f && forest::undergrowthNear(P.pos.x, P.pos.z, 0.9f))
        audio::foliageRustle(P.crouching ? 0.12f : 0.26f);
    }
  }

  {
    static float indoor = 0;
    float want = roofAt(P.pos.x, P.pos.z) ? 1.0f : 0.0f;
    indoor += (want - indoor) * std::min(1.0f, dt * 3);
    audio::setIndoor(indoor);
  }
  // v1.3.34 juice. Kick: a spring that throws the view up on release and settles. Sway: holding a full draw, the
  // aim breathes; after ~3 s the arms tire and it wobbles more (shoot or let down). Shake: hard landings and hits.
  {
    static float lastHp = P.hp;
    if (P.hp < lastHp - 0.5f) g_shake = std::min(1.0f, g_shake + 0.25f + (lastHp - P.hp) * 0.02f);
    lastHp = P.hp;
    g_kickV += (-g_kick * 220.0f - g_kickV * 22.0f) * dt;
    g_kick += g_kickV * dt;
    g_fovPunch *= std::max(0.0f, 1.0f - dt * 6.0f);
    g_shake = std::max(0.0f, g_shake - dt * 2.2f);
    g_holdT = B.draw >= 1.0f ? g_holdT + dt : 0.0f;
  }
  float swP = 0, swY = 0, swR = 0;
  if (!E.photo) {
    float c = E.clock;
    float amp = B.draw * (B.aiming ? 0.0016f : 0.003f) * (1.0f + 3.0f * sstep(g_holdT, 3.0f, 7.0f));
    swP = amp * std::sin(c * 1.1f) + amp * 0.5f * std::sin(c * 2.7f + 1.0f);
    swY = amp * std::sin(c * 0.7f + 2.0f) + amp * 0.4f * std::sin(c * 3.1f);
    float sh = g_shake * g_shake * 0.02f;
    swP += sh * std::sin(c * 47.0f); swY += sh * std::sin(c * 39.0f + 1.3f); swR = sh * std::sin(c * 31.0f + 0.7f);
  }
  Quat q = Quat::fromEulerYXZ(P.pitch + g_kick * 0.6f + swP, P.yaw + swY, swR);
  g_camWorld = Mat4::compose(P.pos, q, {1, 1, 1});
  g_fwd = q.rotate({0, 0, -1});
  float target = (B.aiming ? 42 - 6 * B.draw : g_settings.fov - 3 * B.draw + (P.sprinting ? 4.0f : 0.0f)) + g_fovPunch;
  if (std::fabs(g_fov - target) > 0.05f) g_fov += (target - g_fov) * std::min(1.0f, dt * 12);
  if (std::fabs(g_fov - target) <= 0.05f) g_fov = target;

  auto& w = E.world;
  if (!w.placing.empty() && w.placeKind != SK_COUNT) {
    float reach = 3.5f + structureRadius(w.placeKind);
    SpotCheck r = checkStructureSpot(w.placeKind, P.pos.x + fwd.x * reach, P.pos.z + fwd.z * reach, w.previewRot, w.placeUid);
    w.previewPos = {r.x, r.y, r.z};
    w.previewValid = r.ok;
    w.previewReason = r.reason;
  } else if (!w.placing.empty()) {
    for (auto& b : A.buildings) {
      if (b.id != w.placing) continue;
      float reach = b.type == "bridge" ? 9 : 7.5f;
      PlacementCheck r = checkPlacement(b, P.pos.x + fwd.x * reach, P.pos.z + fwd.z * reach, w.previewRot);
      w.previewPos = {r.x, r.y, r.z};
      if (b.type == "bridge") w.previewRot = r.rot;
      w.previewValid = r.ok;
      w.previewReason = r.reason;
    }
  }

  archery::update(dt);
  {
    // animal and villager AI run at a fixed 30 Hz; drawing blends between the last two steps
    static float acc = 0;
    const float STEP = 1.0f / 30.0f;
    acc += dt;
    int steps = 0;
    int pi_ = forest::profOpen ? forest::profOpen("wildlife.update") : -1;
    while (acc >= STEP && steps < 4) {
      wildlife::snapshot();
      village::snapshotResidents();
      wildlife::update(STEP);
      village::updateResidents(STEP);
      acc -= STEP;
      steps++;
    }
    if (steps == 4) acc = 0;  // fell far behind (hitch): drop the backlog instead of spiralling
    if (forest::profClose) forest::profClose(pi_);
    wildlife::setAlpha(acc / STEP);
    village::setResidentAlpha(acc / STEP);
  }
  { int pi_ = forest::profOpen ? forest::profOpen("npcs.update") : -1; npcs::update(dt); if (forest::profClose) forest::profClose(pi_); }
  props::checkSummits();

  g_slowT += dt;
  if (g_slowT > 0.25f) {
    g_slowT = 0;
    E.nearbyPrompt = active ? promptText() : "";
    E.questTarget = computeQuestTarget();
    resources::update();
  }
}

void updateCamera(float aspect) {
  render::cam.fov = g_fov;
  render::cam.aspect = aspect;
  render::cam.view = g_camWorld.inverse();
  render::cam.pos = Vec3(g_camWorld.m[12], g_camWorld.m[13], g_camWorld.m[14]);
  render::cam.proj = Mat4::perspective(g_fov, aspect, render::cam.nearZ, render::cam.farZ);
  render::cam.update();
}

}  // namespace player
