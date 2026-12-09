#pragma once
#include <functional>
#include "../core/math.h"
#include "engine.h"
#include <string>
#include <vector>

enum Species { SP_DEER, SP_BOAR, SP_GORAL, SP_WOLF, SP_BEAR, SP_LEOPARD, SP_COUNT };

struct Herd;
struct Animal {
  int id;
  Species sp;
  Herd* herd;
  float x, y, z, yaw, speed;
  int state;
  float t, hp, tx, tz, phase, pitch, aware, fall, downT, steerYaw, steerT;
  bool charged;
  float slow, cd;
  float chaseVoiceT = 0;
  float flinch = 0;        // v1.3.34: 1 when hit, decays: a jolt of the body   // next growl while chasing the player
  Animal* prey;
  float leap, rear, hunger, lunge;
  bool raid;
  float gaitT, gaitV;
  float stuckT = 0, stuckX = 0, stuckZ = 0;  // progress check: pinned against something -> detour
  // fixed-step interpolation: state at the previous simulation step
  float px = 0, py = 0, pz = 0, pyaw = 0, pphase = 0;
  bool pv = false;
};

struct ArrowHit { Animal* animal; bool headshot; };
struct CarcassYield { std::string name; Cost yields; };

namespace wildlife {
void spawn(uint32_t seed = 7);
void update(float dt);
bool arrowHitTest(const Vec3& p0, const Vec3& p1, ArrowHit& out);
void damage(Animal* a, float dmg, bool headshot);
Animal* findCarcass(float x, float z, float r);
CarcassYield harvestCarcass(Animal* a);
bool nearestHerd(Species sp, float x, float z, float& ox, float& oz);
bool randomHerd(Species sp, float awayX, float awayZ, float minDist, float& ox, float& oz);   // a live herd at least minDist away
const char* speciesName(Species sp);
bool isPredator(Species sp);
void initRender();
void draw();
void drawShadow();
void drawBlobs();
int animalCount();
int whiteDeer(float& x, float& y, float& z);   // 0 none, 1 alive, 2 down
void forEachWounded(const std::function<void(float, float, float, int)>& cb);  // x, z, yaw, id of hurt animals on the move
void snapshot();          // remember positions before a fixed simulation step
void setAlpha(float a);   // 0..1 blend between previous and current step for drawing
float nearestPredator(float x, float z);
float threat(float x, float z);   // v1.3.34: 0..1, hostile animal close by (drives the tension music)
int nearPositions(float x, float z, float r, float* out, int maxN);  // (x, z, radius) triples
}
