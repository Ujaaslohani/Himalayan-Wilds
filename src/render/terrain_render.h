#pragma once
#include "render.h"

namespace terrain_render {
void init();
void draw();
void drawGroundMesh(const Mesh& m, bool trail = false);  // trail: rocky-trail photo texture (stairs, pillars)
void shutdown();
GLuint heightTexture();
GLuint bakeTexture();
GLuint colorTexture();
const char* groundCommon();
int patchCount();
void rebakeNow();
void drawFar();   // v1.3.31 the far ring, after the sky
void updateTrail(float px, float pz, float yaw, float dt, bool onGround, float snowFall);   // v1.3.29 footprints   // finish the next season ground re-bake at once (test shots)
}
