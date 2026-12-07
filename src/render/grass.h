#pragma once

#include <vector>
#include <array>
namespace grass {
void init();
void draw();
unsigned litterMaskTexture();   // R8 over the terrain grid: 1 where fallen leaves may lie
void setPreload(bool on);
int bladeCount();
// spring wildflowers: up to 4 flower fields (x, z, radius, 0) found once on open meadows, and the bloom
// strength (spring full, summer thin, none in autumn/winter) — the terrain shader paints the far view of the fields
const float* flowerFields();
float bloom();
// v1.3.24: stone paths the player laid (x, z, rotation, half size): no grass grows on them
void setClearRects(const std::vector<std::array<float, 4>>& rects);
void shutdown();
}
