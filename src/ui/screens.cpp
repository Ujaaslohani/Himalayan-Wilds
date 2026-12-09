#include "../game/skills.h"
#include "../game/wildlife.h"
#include "../game/buildings.h"
#include "../game/tutorial.h"
#include "../game/relics.h"
#include "../game/events.h"
#include "../game/extras.h"
#include "../core/version.h"
#include "../render/render.h"
#include "../world/forest.h"
#include "screens.h"
#include "ui.h"
#include "../platform/platform.h"
#include "../gfx/gfx.h"
#include "../audio/audio.h"
#include "../game/engine.h"
#include "../game/app.h"
#include "../game/economy.h"
#include "../game/season.h"
#include "../game/village.h"
#include "../game/resources.h"
#include "../game/player.h"
#include "../models/houses.h"
#include "../render/render.h"
#include "../world/terrain.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace ui;

namespace {

uint32_t C(const char* h, float a = 1) { return rgba(h, a); }

const char* ICON_HEX[MI_COUNT] = {"#c2773a", "#7d9bc1", "#9bc53d", "#b26ad6", "#e05d44", "#f2b31d", "#3fb6a8", "#ffd23f", "#e8a15c", "#d6c3a1", "#f2d16b", "#ef4444", "#e2e8f0", "#f87171", "#38bdf8", "#fb923c"};
float ICON_RANGE[MI_COUNT] = {55, 55, 50, 50, 70, 140, 110, 600, 0, 0, 0, 0, 0, 0, 3000, 0};  // waypoint: any range; hunter tips: map and compass only  // bandits: minimap only

struct Popup { std::string text; uint32_t color; double t0; };
std::vector<Popup> g_popups;
double g_hitT = -99, g_knockT = -99;
uint32_t g_hitCol = 0xffffffff;
std::vector<Marker> g_markers;
bool g_stats = false;
FrameStats g_fs;
Texture g_mapTex, g_mapTexWinter, g_mapTexAutumn;  // seasonal map images, all precomputed at load
float g_scroll = 0, g_contentH = 0;
Tab g_lastTab = Tab::None;
int g_openKind = -1, g_openUid = -1;
int g_invSection = 0;
bool g_block = false;

double now() { return platform::time(); }

void ellipse(float cx, float cy, float rx, float ry, uint32_t c, int n = 18) {
  std::vector<Vec2> p;
  p.reserve(n);
  for (int i = 0; i < n; i++) {
    float a = (float)i / n * TAU;
    p.push_back({cx + std::cos(a) * rx, cy + std::sin(a) * ry});
  }
  poly(p, c);
}

void quadCurve(Vec2 a, Vec2 c, Vec2 b, float w, uint32_t col) {
  Vec2 prev = a;
  for (int i = 1; i <= 10; i++) {
    float t = i / 10.0f, u = 1 - t;
    Vec2 p{u * u * a.x + 2 * u * t * c.x + t * t * b.x, u * u * a.y + 2 * u * t * c.y + t * t * b.y};
    line(prev.x, prev.y, p.x, p.y, w, col);
    circle(p.x, p.y, w * 0.5f, col);
    prev = p;
  }
}

void glyph(MarkerIcon icon, float cx, float cy, float r, float alpha = 1) {
  circle(cx, cy, r, C("#14100c", 0.78f * alpha));
  uint32_t col = C(ICON_HEX[icon], alpha);
  ring(cx, cy, r * 0.9f, r * 0.14f, col);
  float u = r / 10;
  switch (icon) {
    case MI_WOOD:
      rect({cx - 5.5f * u, cy - 2.4f * u, 10 * u, 4.8f * u}, col);
      ellipse(cx + 4.6f * u, cy, 1.8f * u, 2.4f * u, C("#f0d3a3", alpha));
      break;
    case MI_STONE:
      poly({{cx - 5.5f * u, cy + 3.5f * u}, {cx - 3.5f * u, cy - 3 * u}, {cx + 1 * u, cy - 4.5f * u}, {cx + 5.5f * u, cy - 1 * u}, {cx + 4.5f * u, cy + 3.5f * u}}, col);
      break;
    case MI_FIBER:
      for (int k = -1; k <= 1; k++) quadCurve({cx + k * 1.5f * u, cy + 4.5f * u}, {cx + k * 1.5f * u, cy - 1 * u}, {cx + k * 4.5f * u, cy - 4.5f * u}, 1.6f * u, col);
      break;
    case MI_HERB:
      for (int i = 0; i < 5; i++) {
        float a = i / 5.0f * TAU;
        circle(cx + std::cos(a) * 2.6f * u, cy - 0.8f * u + std::sin(a) * 2.6f * u, 1.9f * u, col);
      }
      circle(cx, cy - 0.8f * u, 1.4f * u, C("#ffe066", alpha));
      break;
    case MI_HARVEST: {
      ellipse(cx, cy + 1.8f * u, 3 * u, 2.4f * u, col);
      const float T[4][2] = {{-3.4f, -1.6f}, {-1.2f, -3.8f}, {1.2f, -3.8f}, {3.4f, -1.6f}};
      for (auto& t : T) circle(cx + t[0] * u, cy + t[1] * u, 1.2f * u, col);
      break;
    }
    case MI_DANGER:
      for (int k = -1; k <= 1; k += 2) tri({cx + k * 4.2f * u, cy - 4 * u}, {cx + k * 1.2f * u, cy - 4 * u}, {cx + k * 2.6f * u, cy + 4.8f * u}, col);
      rect({cx - 5 * u, cy - 5.6f * u, 10 * u, 1.8f * u}, col);
      break;
    case MI_BANDIT:  // crossed arrows: the bandit archers' camp (predators keep the fangs)
      for (int k = -1; k <= 1; k += 2) {
        line(cx - k * 4.4f * u, cy + 4.4f * u, cx + k * 3.0f * u, cy - 3.0f * u, 1.3f * u, col);
        tri({cx + k * 4.9f * u, cy - 4.9f * u}, {cx + k * 1.6f * u, cy - 3.6f * u}, {cx + k * 3.6f * u, cy - 1.6f * u}, col);
        line(cx - k * 4.4f * u, cy + 4.4f * u, cx - k * 5.4f * u, cy + 2.6f * u, 1.0f * u, col);
        line(cx - k * 4.4f * u, cy + 4.4f * u, cx - k * 2.6f * u, cy + 5.4f * u, 1.0f * u, col);
      }
      break;
    case MI_FOE:  // one bandit: a hooded head over a downward chevron
      circle(cx, cy - 2.2f * u, 2.6f * u, col);
      tri({cx - 4.6f * u, cy + 0.9f * u}, {cx + 4.6f * u, cy + 0.9f * u}, {cx, cy + 5.6f * u}, col);
      break;
    case MI_WAYPOINT:  // a flag on a pole
      line(cx - 2.6f * u, cy + 5 * u, cx - 2.6f * u, cy - 5 * u, 1.3f * u, col);
      tri({cx - 2.0f * u, cy - 5 * u}, {cx + 4.8f * u, cy - 2.6f * u}, {cx - 2.0f * u, cy - 0.2f * u}, col);
      break;
    case MI_TRACK:  // a cloven hoofprint: the herd Kalyan told you about
      for (int k = -1; k <= 1; k += 2) {
        ellipse(cx + k * 1.7f * u, cy - 0.6f * u, 1.45f * u, 3.4f * u, col);
        circle(cx + k * 1.9f * u, cy + 4.1f * u, 0.9f * u, col);
      }
      break;
    case MI_QUEST:
      poly({{cx, cy - 5.5f * u}, {cx + 4 * u, cy}, {cx, cy + 5.5f * u}, {cx - 4 * u, cy}}, col);
      break;
    default: {
      const char* ch = icon == MI_RECRUIT ? "!" : icon == MI_CLUE ? "?" : nullptr;
      if (ch) text(ch, cx, cy + 0.3f * u, 12 * u, col, SANS, 1);
      else circle(cx, cy, 2 * u, col);
    }
  }
}

void heart(float cx, float cy, float s, uint32_t c) {
  circle(cx - s * 0.26f, cy - s * 0.12f, s * 0.3f, c);
  circle(cx + s * 0.26f, cy - s * 0.12f, s * 0.3f, c);
  tri({cx - s * 0.54f, cy - 0.02f * s}, {cx + s * 0.54f, cy - 0.02f * s}, {cx, cy + s * 0.55f}, c);
}

void seasonGlyph(int i, float cx, float cy, float r, float a = 1) {
  if (i == 0) {
    for (int k = 0; k < 5; k++) {
      float an = k / 5.0f * TAU - PI / 2;
      circle(cx + std::cos(an) * r * 0.5f, cy + std::sin(an) * r * 0.5f, r * 0.42f, C("#f9a8d4", a));
    }
    circle(cx, cy, r * 0.3f, C("#fde047", a));
  } else if (i == 1) {
    for (int k = 0; k < 8; k++) {
      float an = k / 8.0f * TAU;
      line(cx + std::cos(an) * r * 0.55f, cy + std::sin(an) * r * 0.55f, cx + std::cos(an) * r, cy + std::sin(an) * r, r * 0.18f, C("#fbbf24", a));
    }
    circle(cx, cy, r * 0.45f, C("#fcd34d", a));
  } else if (i == 2) {
    poly({{cx, cy - r}, {cx + r * 0.7f, cy - r * 0.1f}, {cx, cy + r * 0.8f}, {cx - r * 0.7f, cy - r * 0.1f}}, C("#f97316", a));
    line(cx, cy - r * 0.6f, cx, cy + r, r * 0.12f, C("#7c2d12", a));
  } else {
    for (int k = 0; k < 3; k++) {
      float an = k / 3.0f * PI;
      line(cx - std::cos(an) * r, cy - std::sin(an) * r, cx + std::cos(an) * r, cy + std::sin(an) * r, r * 0.16f, C("#bae6fd", a));
    }
    circle(cx, cy, r * 0.18f, C("#e0f2fe", a));
  }
}

void itemIcon(const std::string& id, float cx, float cy, float r) {
  std::string k = ::itemIcon(id);
  if (k == "wood") return glyph(MI_WOOD, cx, cy, r);
  if (k == "stone") return glyph(MI_STONE, cx, cy, r);
  if (k == "fiber") return glyph(MI_FIBER, cx, cy, r);
  if (k == "herb") return glyph(MI_HERB, cx, cy, r);
  circle(cx, cy, r, C("#14100c", 0.78f));
  float u = r / 10;
  if (k == "food") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#f59e0b"));
    rect({cx - 5 * u, cy - 0.5f * u, 10 * u, 1.4f * u}, C("#fbbf24"));
    ellipse(cx, cy + 1.5f * u, 4.5f * u, 2.8f * u, C("#b45309"));
    circle(cx - 1.5f * u, cy - 2 * u, 1.2f * u, C("#fde68a"));
    circle(cx + 1.6f * u, cy - 2.2f * u, 1.0f * u, C("#fde68a"));
  } else if (k == "arrow") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#38bdf8"));
    line(cx - 5 * u, cy + 5 * u, cx + 4 * u, cy - 4 * u, 1.3f * u, C("#e7e5e4"));
    tri({cx + 5.5f * u, cy - 5.5f * u}, {cx + 1.5f * u, cy - 4 * u}, {cx + 4 * u, cy - 1.5f * u}, C("#e7e5e4"));
    line(cx - 5 * u, cy + 5 * u, cx - 5 * u, cy + 2 * u, 1.2f * u, C("#ef4444"));
    line(cx - 5 * u, cy + 5 * u, cx - 2 * u, cy + 5 * u, 1.2f * u, C("#ef4444"));
  } else if (k == "bow") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#a16207"));
    quadCurve({cx - 3 * u, cy - 5.5f * u}, {cx + 6 * u, cy}, {cx - 3 * u, cy + 5.5f * u}, 1.5f * u, C("#ca8a04"));
    line(cx - 3 * u, cy - 5.5f * u, cx - 3 * u, cy + 5.5f * u, 0.6f * u, C("#fef3c7"));
  } else if (k == "bone") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#e7e5e4"));
    line(cx - 4 * u, cy + 4 * u, cx + 4 * u, cy - 4 * u, 2 * u, C("#f5f5f4"));
    for (int s = -1; s <= 1; s += 2) {
      circle(cx + s * 4.5f * u - 1.2f * u, cy - s * 4.5f * u - 1.2f * u, 1.5f * u, C("#f5f5f4"));
      circle(cx + s * 4.5f * u + 1.2f * u, cy - s * 4.5f * u + 1.2f * u, 1.5f * u, C("#f5f5f4"));
    }
  } else if (k == "sinew") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#fca5a5"));
    quadCurve({cx - 5 * u, cy}, {cx - 2.5f * u, cy - 5 * u}, {cx, cy}, 1.3f * u, C("#fecaca"));
    quadCurve({cx, cy}, {cx + 2.5f * u, cy + 5 * u}, {cx + 5 * u, cy}, 1.3f * u, C("#fecaca"));
  } else if (k == "coat") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#a8a29e"));
    poly({{cx - 2 * u, cy - 5 * u}, {cx + 2 * u, cy - 5 * u}, {cx + 5 * u, cy - 2 * u}, {cx + 4 * u, cy + 5 * u}, {cx - 4 * u, cy + 5 * u}, {cx - 5 * u, cy - 2 * u}}, C("#d6d3d1"));
  } else if (k == "armour") {
    ring(cx, cy, r * 0.9f, r * 0.14f, C("#b45309"));
    poly({{cx - 4.5f * u, cy - 4.5f * u}, {cx + 4.5f * u, cy - 4.5f * u}, {cx + 4 * u, cy + 1 * u}, {cx, cy + 5.5f * u}, {cx - 4 * u, cy + 1 * u}}, C("#92400e"));
    line(cx, cy - 4 * u, cx, cy + 4.5f * u, 0.8f * u, C("#fbbf24"));
  } else {
    const char* hex = k == "deer" ? "#b45309" : k == "boar" ? "#78716c" : k == "goral" ? "#d6d3d1" : k == "wolf" ? "#9ca3af" : k == "bear" ? "#44403c" : k == "leopard" ? "#eab308" : "#a8a29e";
    ring(cx, cy, r * 0.9f, r * 0.14f, C(hex));
    ellipse(cx, cy + 1.8f * u, 3 * u, 2.4f * u, C(hex));
    const float T[4][2] = {{-3.4f, -1.6f}, {-1.2f, -3.8f}, {1.2f, -3.8f}, {3.4f, -1.6f}};
    for (auto& t : T) circle(cx + t[0] * u, cy + t[1] * u, 1.2f * u, C(hex));
  }
}

enum Style { ST_AMBER, ST_STONE, ST_EMERALD, ST_RED, ST_OFF, ST_MENU, ST_ACTIVE, ST_GHOST, ST_GHOSTON };

bool button(const Rect& r, const std::string& label, int style, float size = 13, const char* key = nullptr, FontId f = SERIF) {
  bool hot = !g_block && style != ST_OFF && hovered(r);
  uint32_t bg, fg, bd = 0;
  switch (style) {
    case ST_AMBER: bg = C(hot ? "#ecb955" : "#d9a441"); fg = C("#17120a"); break;
    case ST_EMERALD: bg = C(hot ? "#10b981" : "#059669"); fg = C("#ffffff"); break;
    case ST_RED: bg = C(hot ? "#991b1b" : "#7f1d1d", 0.75f); fg = C("#fecaca"); bd = C("#b91c1c"); break;
    case ST_OFF: bg = C("#1d1a18"); fg = C("#6b655c"); bd = C("#2a2622"); break;
    case ST_MENU: bg = C(hot ? "#d97706" : "#b45309", 0.92f); fg = C("#f5f5f4"); bd = C("#f59e0b", 0.7f); break;
    case ST_ACTIVE: bg = C("#d9a441"); fg = C("#17120a"); break;
    case ST_GHOST: bg = C("#ffffff", hot ? 0.12f : 0); fg = C("#f5f5f4"); break;
    case ST_GHOSTON: bg = C("#ffffff", hot ? 0.12f : 0); fg = C("#fbbf24"); bd = C("#fbbf24", 0.8f); break;
    default: bg = C(hot ? "#3a332b" : "#27231f"); fg = C("#ebe5d8"); bd = C(hot ? "#6b5d49" : "#463e34"); break;
  }
  const float rad = std::min(5.0f, r.h * 0.25f);
  if ((bg >> 24) & 255) rect(r, bg, rad);
  if (style == ST_AMBER || style == ST_ACTIVE) rect({r.x + 1, r.y + 1, r.w - 2, r.h * 0.45f}, C("#ffffff", 0.10f), rad);   // top sheen
  if (bd) border(r, bd, 1, rad);
  float kw = 0;
  if (key) kw = textWidth(key, size * 0.62f, SANS) + 8;
  float tw = textWidth(label, size, f);
  float x = r.x + (r.w - tw - (key ? kw + 5 : 0)) / 2;
  text(label, x, r.y + r.h / 2, size, fg, f);
  if (key) {
    Rect kr{x + tw + 5, r.y + r.h / 2 - size * 0.5f, kw, size};
    bool dark = style == ST_AMBER || style == ST_ACTIVE;
    if (style == ST_GHOST || style == ST_GHOSTON) dark = false;
    border(kr, dark ? C("#1c1917", 0.45f) : C("#57534e"), 1, 3);
    text(key, kr.x + kr.w / 2, kr.y + kr.h / 2, size * 0.62f, dark ? C("#1c1917") : C("#fcd34d", 0.9f), SANS, 1);
  }
  if (style == ST_OFF || g_block) return false;
  if (clicked(r)) {
    audio::crispClick();
    return true;
  }
  return false;
}

void card(const Rect& r, const char* bd = "#2f2a25", const char* bg = "#1a1714", float a = 0.88f) {
  rect(r, C(bg, a), 6);
  border(r, C(bd), 1, 6);
}
// small-caps section label with a rule running to the right edge; optional right-aligned note
float sectionLabel(const std::string& t, float x, float y, float w, const std::string& note = "") {
  float tw = text(t, x, y + 8, 10.5f, C("#b9a37a"), SANS);
  float nw = note.empty() ? 0 : textWidth(note, 10.5f, SANS) + 10;
  line(x + tw + 10, y + 8, x + w - nw, y + 8, 1, C("#332d26"));
  if (!note.empty()) text(note, x + w, y + 8, 10.5f, C("#8f877b"), SANS, 2);
  return 26;
}
void progressBar(const Rect& r, float t, const char* hex = "#d9a441") {
  rect(r, C("#26221e"), r.h / 2);
  if (t > 0.001f) rect({r.x, r.y, std::max(r.h, r.w * clampf(t, 0, 1)), r.h}, C(hex), r.h / 2);
}
void checkBox(float x, float y, bool on) {
  Rect b{x, y - 6, 12, 12};
  rect(b, on ? C("#d9a441") : C("#1f1c19"), 2);
  if (!on) border(b, C("#4a4238"), 1, 2);
  else { line(x + 2.6f, y + 0.2f, x + 5.0f, y + 2.8f, 1.6f, C("#17120a")); line(x + 5.0f, y + 2.8f, x + 9.6f, y - 3.0f, 1.6f, C("#17120a")); }
}

std::string costText(const Cost& c, const char* sep = ", ") {
  std::string s;
  for (auto& e : c) {
    if (!s.empty()) s += sep;
    s += std::to_string(e.second) + " " + itemLabel(e.first);
  }
  return s;
}

float pill(float x, float y, const std::string& s, const char* bd, const char* fg, float size = 11) {
  float w = textWidth(s, size, SANS) + 10;
  Rect r{x, y, w, size + 7};
  border(r, C(bd), 1, 4);
  text(s, x + 5, y + r.h / 2, size, C(fg), SANS);
  return w;
}

float costPills(float x, float y, float maxW, const Cost& c, float size = 11) {
  float cx = x, cy = y;
  for (auto& e : c) {
    std::string s = std::to_string(invCount(e.first)) + "/" + std::to_string(e.second) + " " + itemLabel(e.first);
    float w = textWidth(s, size, SANS) + 10;
    if (cx + w > x + maxW && cx > x) { cx = x; cy += size + 11; }
    bool ok = invCount(e.first) >= e.second;
    cx += pill(cx, cy, s, ok ? "#047857" : "#991b1b", ok ? "#6ee7b7" : "#fca5a5", size) + 4;
  }
  return cy + size + 7 - y;
}

struct Clock { std::string time, phase; };
Clock formatClock(float hours) {
  int total = (int)std::floor(hours * 60);
  int h = (total / 60) % 24, m = total % 60;
  const char* ph = hours >= 4.5f && hours < 7 ? "Dawn" : hours < 11.5f && hours >= 7 ? "Morning" : hours < 15.5f && hours >= 11.5f ? "Midday" : hours < 18 && hours >= 15.5f ? "Afternoon" : hours < 21 && hours >= 18 ? "Dusk" : "Night";
  char b[16];
  std::snprintf(b, sizeof b, "%02d:%02d", h, m);
  return {b, ph};
}

const Quest* activeQuest() {
  for (auto& q : A.quests)
    if (!q.completed) return &q;
  return nullptr;
}

// ---------------------------------------------------------------- map texture
void buildMap() {
  if (g_mapTex.id) return;
  const int N = 512;
  std::vector<uint8_t> px((size_t)N * N * 4 * 3);
  float step = MAP_HALF * 2 / N;
  for (int j = 0; j < N; j++)
    for (int i = 0; i < N; i++) {
      float x = -MAP_HALF + (i + 0.5f) * step, z = -MAP_HALF + (j + 0.5f) * step;
      float h = world::getTerrainHeight(x, z);
      float hx = world::getTerrainHeight(x + step, z) - world::getTerrainHeight(x - step, z);
      float hz = world::getTerrainHeight(x, z + step) - world::getTerrainHeight(x, z - step);
      float ny = 1 / std::sqrt(1 + (hx / (2 * step)) * (hx / (2 * step)) + (hz / (2 * step)) * (hz / (2 * step)));
      Color col = world::terrainColor(x, z, h, ny);
      bool water = world::riverMask(x, z) > 0.5f || world::lakeAt(x, z) >= 0;
      if (water) col = Color::hex("#4f9cc4");
      float shade = clampf(1 + (hz - hx) * 0.025f, 0.7f, 1.3f);
      // winter: snow everywhere but steep rock, iced water; autumn: the forests turn amber
      Color win = water ? Color::hex("#a9c9dc") : col.lerp(Color::hex("#e8eef3"), ny > 0.75f ? 0.85f : 0.35f);
      Color aut = water ? col : col.lerp(Color::hex("#b8742c"), 0.55f * world::forestDensity(x, z));
      const Color* cs[3] = {&col, &win, &aut};
      for (int k = 0; k < 3; k++) {
        uint32_t c = (*cs[k] * shade).packSrgb();
        uint8_t* d = &px[((size_t)k * N * N + (size_t)j * N + i) * 4];
        d[0] = c & 255;
        d[1] = (c >> 8) & 255;
        d[2] = (c >> 16) & 255;
        d[3] = 255;
      }
    }
  g_mapTex = uploadTextureRGBA(px.data(), N, N, false, false, false, false);
  g_mapTexWinter = uploadTextureRGBA(px.data() + (size_t)N * N * 4, N, N, false, false, false, false);
  g_mapTexAutumn = uploadTextureRGBA(px.data() + (size_t)N * N * 8, N, N, false, false, false, false);
  glActiveTexture(GL_TEXTURE0);
}

// ---------------------------------------------------------------- HUD
bool clipSeg(float R, float& x0, float& y0, float& x1, float& y1) {
  float dx = x1 - x0, dy = y1 - y0;
  float a = dx * dx + dy * dy, b = 2 * (x0 * dx + y0 * dy), c = x0 * x0 + y0 * y0 - R * R;
  if (a < 1e-9f) return c <= 0;
  float disc = b * b - 4 * a * c;
  if (disc <= 0) return false;
  float sq = std::sqrt(disc), t0 = (-b - sq) / (2 * a), t1 = (-b + sq) / (2 * a);
  t0 = std::max(t0, 0.0f);
  t1 = std::min(t1, 1.0f);
  if (t0 >= t1) return false;
  float ax = x0 + dx * t0, ay = y0 + dy * t0;
  x1 = x0 + dx * t1;
  y1 = y0 + dy * t1;
  x0 = ax;
  y0 = ay;
  return true;
}

void drawRadar(float X, float Y, float size) {
  const float RANGE = 70;
  float R = size / 2, cx = X + R, cy = Y + R;
  const Vec3& p = E.player.pos;
  float yaw = E.player.yaw, s = R / RANGE;
  float fx = -std::sin(yaw), fz = -std::cos(yaw), rx = std::cos(yaw), rz = -std::sin(yaw);
  auto tx = [&](float x, float z) { float dx = x - p.x, dz = z - p.z; return Vec2{(dx * rx + dz * rz) * s, -(dx * fx + dz * fz) * s}; };
  for (float rr : {0.33f, 0.66f}) ring(cx, cy, R * rr, 1, C("#ffffff", 0.08f));
  auto seg = [&](Vec2 a, Vec2 b, float w, uint32_t col) {
    float x0 = a.x, y0 = a.y, x1 = b.x, y1 = b.y;
    if (!clipSeg(R - w * 0.5f, x0, y0, x1, y1)) return;
    line(cx + x0, cy + y0, cx + x1, cy + y1, w, col);
    circle(cx + x1, cy + y1, w * 0.5f, col);
  };
  float lim = RANGE * 1.6f;
  uint32_t trail = C("#c4a068", 0.85f);
  for (auto& r : world::ROADS) {
    if (r.maxX < p.x - lim || r.minX > p.x + lim || r.maxZ < p.z - lim || r.minZ > p.z + lim) continue;
    for (size_t i = 0; i + 1 < r.pts.size(); i++) {
      if (std::fabs(r.pts[i][0] - p.x) > lim || std::fabs(r.pts[i][1] - p.z) > lim) continue;
      seg(tx(r.pts[i][0], r.pts[i][1]), tx(r.pts[i + 1][0], r.pts[i + 1][1]), 2.5f, trail);
    }
  }
  for (auto& r : world::ROUTES) {
    if (r.maxX < p.x - lim || r.minX > p.x + lim || r.maxZ < p.z - lim || r.minZ > p.z + lim) continue;
    for (size_t i = 0; i + 1 < r.pts.size(); i++) {
      if (std::fabs(r.pts[i][0] - p.x) > lim || std::fabs(r.pts[i][1] - p.z) > lim) continue;
      seg(tx(r.pts[i][0], r.pts[i][1]), tx(r.pts[i + 1][0], r.pts[i + 1][1]), 1.75f, trail);
    }
  }
  const auto& rv = world::RIVER;
  uint32_t water = C("#46a0d2", 0.9f);
  for (size_t i = 0; i + 1 < rv.pts.size(); i++) {
    if (std::fabs(rv.pts[i][0] - p.x) > lim + 40 || std::fabs(rv.pts[i][1] - p.z) > lim + 40) continue;
    float w = std::max(2.0f, (i < rv.hw.size() ? rv.hw[i] : 7) * 2 * s);
    seg(tx(rv.pts[i][0], rv.pts[i][1]), tx(rv.pts[i + 1][0], rv.pts[i + 1][1]), w, water);
  }
  for (auto& L : world::LAKES) {
    Vec2 c = tx(L.x, L.z);
    float d = std::sqrt(c.x * c.x + c.y * c.y);
    if (d - L.r * s < R) circle(cx + c.x, cy + c.y, std::min(L.r * s, R - d + L.r * s), water);
  }
  for (auto& b : A.buildings) {
    if (!b.built) continue;
    Vec2 c = tx(b.pos[0], b.pos[2]);
    if (c.x * c.x + c.y * c.y < (R - 4) * (R - 4)) rect({cx + c.x - 3, cy + c.y - 3, 6, 6}, C("#e7d3ac"));
  }
  for (auto& st : A.structures) {
    if (KINDS[st.kind].group == KG_DECOR) continue;
    Vec2 c = tx(st.x, st.z);
    if (c.x * c.x + c.y * c.y < (R - 4) * (R - 4)) rect({cx + c.x - 2.5f, cy + c.y - 2.5f, 5, 5}, C("#d6c3a1", 0.9f));
  }
  for (auto& m : g_markers) {
    float d = hypot2(m.x - p.x, m.z - p.z);
    if (d > RANGE * 1.05f) continue;
    Vec2 c = tx(m.x, m.z);
    if (c.x * c.x + c.y * c.y > (R - 3) * (R - 3)) continue;
    bool big = m.icon == MI_RECRUIT || m.icon == MI_HARVEST || m.icon == MI_CLUE || m.icon == MI_DANGER || m.icon == MI_BANDIT;
    if (big) glyph(m.icon, cx + c.x, cy + c.y, 5.5f);
    else circle(cx + c.x, cy + c.y, m.icon == MI_ANIMAL ? 2.25f : 2.75f, C(ICON_HEX[m.icon]));
  }
  if (E.questTarget.valid) {
    const auto& q = E.questTarget;
    float d = hypot2(q.x - p.x, q.z - p.z);
    Vec2 c = tx(q.x, q.z);
    if (d > RANGE) { float k = RANGE * 0.9f / d; c.x *= k; c.y *= k; }
    glyph(MI_QUEST, cx + c.x, cy + c.y, 6);
  }
  auto edgeGlyph = [&](float wx, float wz, MarkerIcon ic) {   // pinned to the rim when out of range
    float d = hypot2(wx - p.x, wz - p.z);
    Vec2 c = tx(wx, wz);
    if (d > RANGE) { float k = RANGE * 0.9f / d; c.x *= k; c.y *= k; }
    glyph(ic, cx + c.x, cy + c.y, 6);
  };
  if (E.waypoint.valid) edgeGlyph(E.waypoint.x, E.waypoint.z, MI_WAYPOINT);
  if (E.hunterTip.valid) edgeGlyph(E.hunterTip.x, E.hunterTip.z, MI_TRACK);
  uint32_t pc = C("#fef3c7");
  tri({cx, cy - 5.5f}, {cx + 4, cy + 4.5f}, {cx, cy + 2}, pc);
  tri({cx, cy - 5.5f}, {cx, cy + 2}, {cx - 4, cy + 4.5f}, pc);
  float nb = wrapAngle(-yaw);
  text("N", cx - std::sin(nb) * (R - 7), cy - std::cos(nb) * (R - 7), 11, C("#f87171"), SANS, 1);
  ring(cx, cy, R, 1.5f, C("#ffffff", 0.35f));
}

const float TOPBAR_K = 1.18f, COMPASS_K = 0.8f;
void drawCompass(float W) {
  float cw = std::min(520.0f, W * 0.6f), h = 38, x = (W - cw) / 2, y = 70.0f * TOPBAR_K / COMPASS_K;
  Rect r{x, y, cw, h};
  for (int k = 0; k <= 24; k++) {
    float tx = x + cw * k / 24.0f, edge = 1 - std::fabs(k / 12.0f - 1);
    line(tx, y + h - (k % 6 == 0 ? 7 : 4), tx, y + h, 1, C("#ffffff", 0.35f * edge));
  }
  pushClip(r);
  const float half = PI / 2;
  const char* names[4] = {"N", "E", "S", "W"};
  float yaws[4] = {0, -PI / 2, PI, PI / 2};
  for (int i = 0; i < 4; i++) {
    float b = wrapAngle(yaws[i] - E.player.yaw);
    if (std::fabs(b) > half) continue;
    text(names[i], x + cw * (0.5f - b / half * 0.5f), y + 29, 11, i == 0 ? C("#f87171") : C("#e7e5e4"), SANS, 1);
  }
  const Vec3& p = E.player.pos;
  int slot = 0;
  auto show = [&](float bearing, MarkerIcon icon, float dist) {
    if (slot >= 14) return;
    slot++;
    if (std::fabs(bearing) > half) return;
    float sx = x + cw * (0.5f - bearing / half * 0.5f);
    glyph(icon, sx, y + 12, 9, icon == MI_QUEST ? 1 : 0.9f);
    if (dist < 1000) text(std::to_string((int)std::lround(dist)) + "m", sx, y + 27, 10, C("#fde68a"), SANS, 1, 1);
  };
  if (E.questTarget.valid) show(relativeBearing(E.questTarget.x, E.questTarget.z), MI_QUEST, hypot2(E.questTarget.x - p.x, E.questTarget.z - p.z));
  if (E.waypoint.valid) show(relativeBearing(E.waypoint.x, E.waypoint.z), MI_WAYPOINT, hypot2(E.waypoint.x - p.x, E.waypoint.z - p.z));
  if (E.hunterTip.valid) show(relativeBearing(E.hunterTip.x, E.hunterTip.z), MI_TRACK, hypot2(E.hunterTip.x - p.x, E.hunterTip.z - p.z));
  MarkerIcon ri[4] = {MI_WOOD, MI_STONE, MI_FIBER, MI_HERB};
  for (int t = 0; t < 4; t++) {
    const ResNode* n = resources::nearestOfType((ResType)t, p.x, p.z);
    if (n) show(relativeBearing(n->x, n->z), ri[t], hypot2(n->x - p.x, n->z - p.z));
  }
  for (auto& m : g_markers) {
    if (m.icon != MI_RECRUIT && m.icon != MI_CLUE && m.icon != MI_HARVEST && m.icon != MI_DANGER && m.icon != MI_BANDIT) continue;
    float d = hypot2(m.x - p.x, m.z - p.z);
    if (m.icon == MI_DANGER && d > 45) continue;  // the bandit camp (MI_BANDIT) shows at any range
    if (m.icon == MI_HARVEST && d > 90) continue;
    show(relativeBearing(m.x, m.z), m.icon, d);
  }
  popClip();
  line(x + cw / 2, y, x + cw / 2, y + h, 1, C("#fcd34d", 0.6f));
}

void drawWorldIcons(float W, float H) {
  const Vec3& p = E.player.pos;
  const Mat4& vp = render::cam.viewProj;
  float t = E.clock;
  auto put = [&](float x, float y, float z, MarkerIcon icon) {
    float range = ICON_RANGE[icon];
    if (range <= 0) return;
    float d = hypot2(x - p.x, z - p.z);
    if (d > range || (icon != MI_QUEST && d < 2.2f)) return;
    float yy = y + std::sin(t * 2.2f + x * 0.7f + z * 0.3f) * 0.12f;
    Vec4 c = vp.transform4({x, yy, z}, 1);
    if (c.w <= 0.1f) return;
    float sx = (c.x / c.w * 0.5f + 0.5f) * W, sy = (0.5f - c.y / c.w * 0.5f) * H;
    if (sx < -40 || sy < -40 || sx > W + 40 || sy > H + 40) return;
    float alpha = std::min(1.0f, (range - d) / (range * 0.3f)) * (icon == MI_QUEST && d < 8 ? d / 8 : 1);
    float size = (icon == MI_QUEST ? 40 : 34) * clampf(16 / std::max(d, 1.0f), 0.55f, 1.15f);
    glyph(icon, sx, sy, size * 0.44f, alpha);
  };
  for (auto& m : g_markers) put(m.x, m.y, m.z, m.icon);
  if (E.questTarget.valid) put(E.questTarget.x, world::getTerrainHeight(E.questTarget.x, E.questTarget.z) + 3.2f, E.questTarget.z, MI_QUEST);
  if (E.waypoint.valid) {
    if (hypot2(E.waypoint.x - p.x, E.waypoint.z - p.z) < 6) E.waypoint.valid = false;   // arrived
    else put(E.waypoint.x, world::getTerrainHeight(E.waypoint.x, E.waypoint.z) + 3.2f, E.waypoint.z, MI_WAYPOINT);
  }
  // the herd moves: follow it, and drop the mark once it has been hunted out
  static double nextTip = 0;
  if (E.hunterTip.valid && t >= nextTip) {
    nextTip = t + 2;
    float hx, hz;
    if (wildlife::nearestHerd((Species)E.hunterTip.sp, E.hunterTip.x, E.hunterTip.z, hx, hz) && hypot2(hx - E.hunterTip.x, hz - E.hunterTip.z) < 250) { E.hunterTip.x = hx; E.hunterTip.z = hz; }
    else E.hunterTip.valid = false;
  }
}

void drawCutscene(float W, float H) {
  auto& cs = E.cutscene;
  if (cs.dur <= 0) return;
  float u = cs.t / cs.dur;
  float bar = std::min(1.0f, std::min(cs.t * 2, (cs.dur - cs.t) * 2));
  rect({0, 0, W, bar * 0.11f * H}, C("#000000"));
  rect({0, H - bar * 0.11f * H, W, bar * 0.11f * H}, C("#000000"));
  float op = clampf(std::min((u - 0.12f) * 5, (0.92f - u) * 6), 0, 1);
  if (op > 0) textShadowed(cs.name, W / 2, H * 0.86f - 16, 30, C("#ffffff", op), SERIF, 1);
}

void drawHud(float W, float H) {
  double t = now();
  for (auto& e : E.events) {
    if (e.kind == HudEvent::Popup) g_popups.push_back({e.text, e.color == 0xffffffff ? C("#fde68a") : e.color, t});
    else if (e.kind == HudEvent::Hit) {
      g_hitT = t;
      g_hitCol = e.kill ? C("#f87171") : C("#fde68a");
      if (e.headshot) g_popups.push_back({"Headshot!", C("#fca5a5"), t});
    } else if (e.kind == HudEvent::Knock) g_knockT = t;
    else if (e.kind == HudEvent::Hurt) {
      g_knockT = t;
      g_popups.push_back({"-" + std::to_string((int)std::lround(e.amount)), C("#f87171"), t});
    }
  }
  E.events.clear();
  g_popups.erase(std::remove_if(g_popups.begin(), g_popups.end(), [&](const Popup& p) { return t - p.t0 > 2.2; }), g_popups.end());
  while (g_popups.size() > 5) g_popups.erase(g_popups.begin());

  collectMarkers(g_markers);
  if (hudShows(HUD_MARKERS)) drawWorldIcons(W, H);
  float cx = W / 2, cy = H / 2;
  {  // stealth: a mark around the crosshair pointing at the bandit who is noticing you; fills and reddens toward 3 s
    // v1.3.28: detection compass round the reticle (replaces the top bar): only while a bandit is noticing you or the band
    // is fighting you. A ring circles the crosshair; an arc and a pointer on it face the bandit (turning with you, like
    // a compass): pale yellow -> orange -> red as he makes you out, solid red with the pointer on the nearest attacker
    // once you are spotted
    float bx, bz, k = extras::banditAwareness(bx, bz);
    int st = extras::banditStealthState();
    bool spotted = st == 2;
    if (spotted) extras::nearestAlertBandit(E.player.pos.x, E.player.pos.z, bx, bz);
    if ((st == 1 && k > 0.03f) || spotted) {
      Vec3 f = render::cam.forward(); float fl = std::max(0.01f, hypot2(f.x, f.z)); f.x /= fl; f.z /= fl;
      float rx = bx - E.player.pos.x, rz = bz - E.player.pos.z;
      float a = std::atan2(rx * -f.z + rz * f.x, rx * f.x + rz * f.z);   // 0 = straight ahead, + = to the right
      float fill = spotted ? 1.0f : clampf(k, 0, 1);
      uint32_t col = spotted ? C("#ef4444") : fill < 0.5f ? C("#fde047", 0.9f) : C(fill < 0.85f ? "#fb923c" : "#ef4444");
      const float R = 34;
      auto arc = [&](float a0, float a1, float r, float w, uint32_t c) {
        int n = std::max(3, (int)(std::fabs(a1 - a0) / 0.025f));
        for (int i = 0; i < n; i++) {
          float u0 = a0 + (a1 - a0) * i / n, u1 = a0 + (a1 - a0) * (i + 1) / n;
          float e = 0.006f;   // segments overlap a little: a solid ring, not dashes
          line(cx + std::sin(u0 - e) * r, cy - std::cos(u0 - e) * r, cx + std::sin(u1 + e) * r, cy - std::cos(u1 + e) * r, w, c);
        }
      };
      arc(0, TAU, R, 4.0f, C("#000000", 0.45f));                         // the compass ring (dark backing reads on fire and snow)
      arc(0, TAU, R, 1.6f, spotted ? C("#ef4444", 0.7f) : C("#ffffff", 0.45f));
      float span = spotted ? 0.9f : 0.25f + 0.65f * fill;                // the arc grows as he makes you out
      arc(a - span * 0.5f, a + span * 0.5f, R, 8.0f, C("#000000", 0.5f));
      arc(a - span * 0.5f, a + span * 0.5f, R, 5.5f, col);
      float sa = std::sin(a), ca = std::cos(a), ps = 12 + 5 * fill;      // pointer just outside the ring, toward him
      float px = cx + sa * (R + 5), py = cy - ca * (R + 5);
      { float q = ps + 3; tri({px + sa * q, py - ca * q}, {px + ca * q * 0.62f, py + sa * q * 0.62f}, {px - ca * q * 0.62f, py - sa * q * 0.62f}, C("#000000", 0.5f)); }
      tri({px + sa * ps, py - ca * ps}, {px + ca * ps * 0.6f, py + sa * ps * 0.6f}, {px - ca * ps * 0.6f, py - sa * ps * 0.6f}, col);
      if (spotted || fill > 0.5f) text("!", cx - 3, cy - R - 26, 15, col, SANS, 1);
    }
  }

  float vig = std::max(0.0f, std::max(0.75f - (float)(t - g_knockT) / 0.9f, E.player.hp < 35 ? 0.3f + 0.15f * std::sin((float)t * 1000 / 180) : 0.0f));
  if (vig > 0.01f) radialVignette(C("#b91c1c", 0.65f * vig), 0.45f);

  if (hudShows(HUD_COMPASS)) { float b = ui::scale(); ui::setScale(b * COMPASS_K); drawCompass(W / COMPASS_K); ui::setScale(b); }
  if (hudShows(HUD_MINIMAP)) drawRadar(18, H - 18 - 160, 160);

  float sc = E.bow.aiming ? 0.8f : 1;
  if (hudShows(HUD_CROSSHAIR)) {
  ring(cx, cy, 15 * sc, 2.5f * sc, C("#ffffff", 0.18f));
  if (E.bow.draw > 0.005f) ring(cx, cy, 15 * sc, 2.5f * sc, E.bow.draw >= 1 ? C("#34d399") : C("#fbbf24"), 0, TAU * std::min(1.0f, E.bow.draw) * 0.9999f);
  circle(cx, cy, 1.8f, C("#ffffff", 0.9f));
  float ho = std::max(0.0f, 1 - (float)(t - g_hitT) / 0.35f);
  if (ho > 0) {
    uint32_t hc = withAlpha(g_hitCol, ho);
    line(cx - 8, cy - 8, cx + 8, cy + 8, 3, hc);
    line(cx - 8, cy + 8, cx + 8, cy - 8, 3, hc);
  }
  }
  auto& w = E.world;
  std::string prompt = !w.placing.empty() ? (w.previewValid ? "Click to place · Q/E rotate · Esc cancel" : w.previewReason) : E.nearbyPrompt;
  if (w.placing.empty()) { size_t q = prompt.find("[E]"); if (q != std::string::npos) prompt.replace(q, 3, "[" + platform::actionKeyName(K_E) + "]"); }
  if (!hudShows(HUD_PROMPTS) && w.placing.empty()) prompt.clear();
  if (!prompt.empty()) textShadowed(prompt, cx, cy - 46, 15, !w.placing.empty() && !w.previewValid ? C("#fca5a5") : C("#fcd34d"), SERIF, 1);
  const char* stealth = E.player.crouching ? "Crouching · quiet" : E.player.sprinting ? "Sprinting · loud" : "";
  if (*stealth && hudShows(HUD_PROMPTS)) textShadowed(stealth, cx, cy + 30, 11, C("#e7e5e4", 0.8f), SERIF, 1);

  float py = cy - 10;
  if (hudShows(HUD_POPUPS)) for (auto& p : g_popups) {
    float k = (float)(t - p.t0) / 2.2f;
    float op = k < 0.12f ? k / 0.12f : k < 0.7f ? 1 : 1 - (k - 0.7f) / 0.3f;
    float dy = k < 0.12f ? 6 * (1 - k / 0.12f) : k < 0.7f ? 0 : -26 * (k - 0.7f) / 0.3f;
    float s = k < 0.12f ? 0.9f + 0.15f * k / 0.12f : 1;
    textShadowed(p.text, cx + 34, py + dy, 15 * s, withAlpha(p.color, op), SERIF, 0);
    py += 22;
  }

  if (!hudShows(HUD_HEALTH)) return;
  float hpf = E.player.hp / std::max(1.0f, E.player.maxHp);
  float tw = 160 * std::min(1.9f, 0.75f + 0.25f * E.player.maxHp / 100);
  std::string lbl = std::to_string((int)std::ceil(E.player.hp)) + "/" + std::to_string((int)E.player.maxHp);
  float lw = textWidth(lbl, 10, SANS);
  float bw = 8 + 12 + 6 + tw + 6 + lw + 8;
  float bo = hpf < 0.995f || t - g_knockT < 4 ? 1 : 0.35f;
  Rect hb{cx - bw / 2, H - 14 - 22, bw, 22};
  heart(hb.x + 14, hb.y + 11, 11, C("#fca5a5", bo));
  Rect track{hb.x + 26, hb.y + 7, tw, 8};
  rect(track, C("#292524", bo), 4);
  rect({track.x, track.y, tw * clampf(hpf, 0, 1), 8}, C(hpf > 0.6f ? "#22c55e" : hpf > 0.3f ? "#f59e0b" : "#ef4444", bo), 4);
  text(lbl, track.x + tw + 6, hb.y + 11, 10, C("#d6d3d1", bo), SANS);
}

// ---------------------------------------------------------------- top bar
float chip(float x, float y, float w, float h) {
  Rect r{x, y, w, h};
  (void)r;
  return w;
}

void drawTopBar(float W) {
  float x = 8, y = 8, h = 46, bw = W - 16;
  Rect bar{x, y, bw, h};
  (void)bar;
  float ix = x + 6, iy = y + 5, ih = h - 10;

  Clock ck = formatClock(E.time);
  std::string sl = std::string(SEASON_NAMES[season.index]) + " " + std::to_string(season.dayOfSeason) + "/" + std::to_string(DAYS_PER_SEASON);
  float cw = std::max(textWidth(sl, 10, SERIF) + 22, textWidth(ck.time, 13, SANS) + 22) + 8;
  if (hudShows(HUD_CLOCK)) {
  chip(ix, iy, cw, ih);
  seasonGlyph(season.index, ix + 11, iy + 11, 5);
  text(sl, ix + 20, iy + 11, 10, C("#fbbf24", 0.9f));
  text(ck.time, ix + 10, iy + 26, 13, C("#e7e5e4"), SANS);
  ix += cw + 6;
  }

  StageInfo st = computeStage();
  int cap = app::capacity();
  if (W >= 900 && hudShows(HUD_RENOWN)) {
    std::string a = std::to_string(A.score) + " renown";
    std::string b = (W >= 1000 ? st.name + " · " : std::string()) + "Pop " + std::to_string(A.population) + "/" + std::to_string(cap);
    float w2 = std::max(textWidth(a, 10, SERIF), textWidth(b, 12, SERIF)) + 18;
    chip(ix, iy, w2, ih);
    text(a, ix + 9, iy + 11, 10, C("#a8a29e"));
    text(b, ix + 9, iy + 26, 12, C("#fbbf24"));
    ix += w2 + 6;
  }

  if (hudShows(HUD_ARROWS)) {
  int arrows = invCount("arrow");
  std::string an = std::to_string(arrows);
  float aw = 26 + textWidth(an, 13, SANS) + 6 + 58;
  chip(ix, iy, aw, ih);
  itemIcon("arrow", ix + 13, iy + ih / 2, 8);
  text(an, ix + 25, iy + ih / 2, 13, arrows == 0 ? C("#f87171") : C("#7dd3fc"), SANS);
  Rect cr{ix + aw - 62, iy + 7, 56, ih - 14};
  std::string rk = platform::actionKeyName(K_R);
  if (button(cr, "+10", ST_GHOSTON, 11, rk.c_str(), SANS)) app::craftArrows(false);
  ix += aw + 6;
  }

  if (W >= 1100 && hudShows(HUD_RESOURCES)) {
    int food = invCount("food");
    int need = dailyNeed(A.population, season.index == 3);
    const char* ids[5] = {"food", "wood", "stone", "fiber", "herb"};
    float rw = 8;
    for (auto id : ids) rw += 18 + textWidth(std::to_string(invCount(id)), 12, SANS) + 8;
    chip(ix, iy, rw, ih);
    float rx = ix + 8;
    for (auto id : ids) {
      itemIcon(id, rx + 8, iy + ih / 2, 8);
      std::string n = std::to_string(invCount(id));
      text(n, rx + 19, iy + ih / 2, 12, std::string(id) == "food" && food < need ? C("#fca5a5") : C("#e7e5e4"), SANS);
      rx += 18 + textWidth(n, 12, SANS) + 8;
    }
    ix += rw + 6;
  }

  struct TabDef { Tab t; const char* label; const char* key; };
  std::string kn[5] = {platform::actionKeyName(K_TAB), platform::actionKeyName(K_J), platform::actionKeyName(K_B), platform::actionKeyName(K_M), platform::actionKeyName(K_L)};
  TabDef tabs[4] = {{Tab::Inventory, "Pouch", kn[0].c_str()}, {Tab::Quests, "Journal", kn[1].c_str()}, {Tab::Buildings, "Build", kn[2].c_str()}, {Tab::Map, "Map", kn[3].c_str()}};
  bool labels = W >= 1020;
  float rx = x + bw - 6;
  if (hudShows(HUD_BUTTONS)) {
  float mw = labels ? 92 : 66;
  rx -= mw;
  if (button({rx, iy + 3, mw, ih - 6}, labels ? "Menu" : "II", ST_GHOST, 12, "Esc")) A.menuOpen = true;
  rx -= 8;
  for (int i = 3; i >= 0; i--) {
    std::string lab = labels ? tabs[i].label : std::string(tabs[i].label).substr(0, 1);
    float tw = textWidth(lab, 12) + textWidth(tabs[i].key, 7.5f, SANS) + 8 + 5 + 18;
    rx -= tw;
    if (button({rx, iy + 3, tw, ih - 6}, lab, A.tab == tabs[i].t ? ST_GHOSTON : ST_GHOST, 12, tabs[i].key)) actions::openTab(tabs[i].t);
    rx -= 4;
  }
  {
    // lantern toggle, lit (amber) while it burns; same as pressing L
    std::string lab = labels ? "Lantern" : "La";
    float tw = textWidth(lab, 12) + textWidth(kn[4], 7.5f, SANS) + 8 + 5 + 18;
    rx -= tw;
    if (button({rx, iy + 3, tw, ih - 6}, lab, E.lanternOn ? ST_GHOSTON : ST_GHOST, 12, kn[4].c_str())) { E.lanternOn = !E.lanternOn; audio::crispClick(); }
    rx -= 4;
  }
  }

  float room = rx - ix - 12;
  if (room > 180 && hudShows(HUD_OBJECTIVE)) {
    const Quest* q = activeQuest();
    std::string t1 = q ? q->title : "All chapters complete";
    std::string t2 = q ? q->objective + (q->target > 1 ? " (" + std::to_string(q->progress) + "/" + std::to_string(q->target) + ")" : "") : "Free exploration";
    float ow = std::min(room, std::min(380.0f, std::max(textWidth(t1, 10), textWidth(t2, 12)) + 30));
    float ox = ix + (room - ow) / 2 + 6;
    Rect orr{ox, iy, ow, ih};
    (void)orr;
    text(ellipsize(t1, 10, ow - 24), ox + ow / 2, iy + 11, 10, C("#fbbf24"), SERIF, 1);
    text(ellipsize(t2, 12, ow - 24), ox + ow / 2, iy + 26, 12, C("#e7e5e4"), SERIF, 1);
  }
}

void drawNotification(float W) {
  double t = now();
  auto& N = A.notes;
  N.erase(std::remove_if(N.begin(), N.end(), [&](const App::Note& n) { return t - n.at > n.life; }), N.end());
  if (!hudShows(HUD_NOTES)) return;
  if (N.empty()) return;
  float maxW = std::min(448.0f, W * 0.4f);
  float y = 66 + 8;
  for (int i = (int)N.size() - 1; i >= 0; i--) {  // newest on top, older ones pushed down and dimmed a little
    double age = t - N[i].at;
    float op = clampf((float)std::min(age / 0.25, (N[i].life - age) / 0.6), 0, 1);
    if (i != (int)N.size() - 1) op *= 0.82f;
    for (auto& l : wrap(N[i].text, 14, maxW)) {
      textShadowed(l, W - 20, y + 8, 14, C(i == (int)N.size() - 1 ? "#fcd34d" : "#e7d9a8", op), SERIF, 2);
      y += 19;
    }
    y += 9;
  }
}

// ---------------------------------------------------------------- look editor
const int DECO_ORDER[7] = {DK_POTS, DK_LANTERN, DK_FIREWOOD, DK_BENCH, DK_BARRELS, DK_FENCE, DK_CLOTH};

float lookEditor(float x, float y, float w, StructureKind kind, Look& look, bool compact, bool& changed) {
  const auto& opts = KINDS[kind].options;
  if (opts.empty()) { text("No style options.", x, y + 8, 11, C("#78716c"), SANS); return 18; }
  float yy = y;
  for (int slot = 0; slot < LO_COUNT; slot++) {
    if (std::find(opts.begin(), opts.end(), (LookOpt)slot) == opts.end()) continue;
    std::string lab = (compact ? "[" + std::to_string(slot + 1) + "] " : std::string()) + LOOK_OPT_NAMES[slot];
    text(lab, x, yy + 10, 11, C("#a8a29e"), SANS);
    float cx = x + 108, rowH = 20;
    for (int c = 0; c < LOOK_COUNTS[slot]; c++) {
      const char* nm = LOOK_LABELS[slot][c];
      bool on;
      if (slot == LO_DECO) on = look.has((DecoKey)DECO_ORDER[c]);
      else on = (&look.roof)[slot] == c;
      float bw = textWidth(nm, 10, SANS) + 14;
      if (cx + bw > x + w) { cx = x + 108; yy += 24; }
      Rect r{cx, yy, bw, rowH};
      bool hot = !g_block && hovered(r);
      rect(r, on ? C("#d97706") : C(hot ? "#292524" : "#1c1917"), 6);
      border(r, on ? C("#fbbf24") : C("#44403c"), 1, 6);
      text(nm, cx + bw / 2, yy + rowH / 2, 10, on ? C("#0c0a09") : C("#d6d3d1"), SANS, 1);
      if (!g_block && clicked(r)) {
        audio::crispClick();
        if (slot == LO_DECO) look.deco ^= 1 << DECO_ORDER[c];
        else (&look.roof)[slot] = c;
        changed = true;
      }
      cx += bw + 4;
    }
    yy += compact ? 24 : 26;
  }
  return yy - y;
}

// ---------------------------------------------------------------- placement panels
void drawPlacement(float W, float H) {
  auto& w = E.world;
  if (w.placing.empty() || E.cutscene.dur > 0) return;
  bool structure = w.placeKind != SK_COUNT && w.hasPlaceLook;
  const Building* b = nullptr;
  if (!structure)
    for (auto& x : A.buildings)
      if (x.id == w.placing) b = &x;
  if (!structure && !b) return;
  bool moving = structure ? w.placing.rfind("m:", 0) == 0 : b->built;
  std::string title = std::string(moving ? "Moving: " : "Placing: ") + (structure ? KINDS[w.placeKind].name : b->name);
  bool bridge = b && b->type == "bridge";
  std::string hint = structure ? "Rotate [Q]/[E] · Place [Click] · Restyle [1-6] · Cancel [Esc]" : bridge ? "Walk along the river bank — the bridge snaps across the water." : "Rotate [Q]/[E] · Place [Left click] · Cancel [Esc / Right click]";
  std::string cost;
  if (structure && !moving) cost = "Cost: " + costText(KINDS[w.placeKind].cost);
  if (b && !b->built) cost = "Cost: " + costText(b->cost);
  float pw = std::min(W - 24, 720.0f);
  float styleH = 0;
  bool style = structure && A.showStyle && !KINDS[w.placeKind].options.empty();
  if (style) styleH = (float)KINDS[w.placeKind].options.size() * 24 + 30;
  float ph = 70 + (cost.empty() ? 0 : 16) + styleH;
  Rect r{(W - pw) / 2, H - 24 - ph, pw, ph};
  rect(r, C("#022c22", 0.9f), 16);
  border(r, C("#10b981"), 2, 16);
  text(title, r.x + 18, r.y + 20, 14, C("#6ee7b7"));
  text(hint, r.x + 18, r.y + 40, 11, C("#d6d3d1"), SANS);
  if (!cost.empty()) text(cost, r.x + 18, r.y + 57, 11, C("#fcd34d"), SANS);
  float bx = r.x + pw - 14, by = r.y + 12, bh = 28;
  auto btnR = [&](float bw) { bx -= bw; Rect q{bx, by, bw, bh}; bx -= 6; return q; };
  if (button(btnR(structure ? 64 : 74), structure ? "Done" : "Cancel", ST_STONE, 11)) actions::cancelPlacement();
  if (structure && !KINDS[w.placeKind].options.empty())
    if (button(btnR(60), "Style", A.showStyle ? ST_ACTIVE : ST_STONE, 11)) A.showStyle = !A.showStyle;
  if (!bridge) {
    if (button(btnR(34), "E", ST_STONE, 11, nullptr, SANS)) w.previewRot += PI / 8;
    if (button(btnR(34), "Q", ST_STONE, 11, nullptr, SANS)) w.previewRot -= PI / 8;
  }
  if (style) {
    bool ch = false;
    lookEditor(r.x + 18, r.y + ph - styleH + 4, pw - 36, w.placeKind, w.placeLook, true, ch);
    if (ch && w.placing.rfind("s:", 0) == 0) A.drafts[w.placeKind] = w.placeLook;
  }
}

// ---------------------------------------------------------------- modal helpers
void backdrop(float W, float H, float a) { rect({0, 0, W, H}, C("#000000", a)); }

Rect modal(float W, float H, float mw, float mh, const char* bd = "#44403c") {
  mw = std::min(mw, W - 32);
  mh = std::min(mh, H - 32);
  Rect r{(W - mw) / 2, (H - mh) / 2, mw, mh};
  (void)bd;
  for (int i = 5; i >= 1; i--) rect({r.x - i * 3.0f, r.y - i * 3.0f + 6, r.w + i * 6.0f, r.h + i * 6.0f}, C("#000000", 0.06f), 8 + i * 3.0f);  // soft drop shadow
  rect(r, C("#131110", 0.975f), 8);
  gradientV({r.x + 2, r.y + 2, r.w - 4, std::min(140.0f, r.h * 0.4f)}, C("#2b241b", 0.5f), C("#131110", 0.0f));   // warm light from the top edge
  border(r, C("#3f372d"), 1, 8);
  rect({r.x + 28, r.y, r.w - 56, 2}, C("#d9a441", 0.95f), 1);   // gold hairline
  return r;
}

void drawDialogue(float W, float H) {
  if (A.dialogue < 0 || A.dialogue >= (int)A.specialists.size()) return;
  Specialist& s = A.specialists[A.dialogue];
  Cost cost = app::recruitCost(s.id);
  backdrop(W, H, 0.4f);
  float mw = std::min(512.0f, W - 32), inner = mw - 48;
  float dh = (float)wrap("\"" + s.dialogue + "\"", 13, inner - 32).size() * 18 + 32;
  float bh = (float)wrap("Benefit: " + s.bonus, 12, inner - 24).size() * 16 + 24;
  float mh = 24 + 54 + 12 + dh + 14 + bh + 14 + (s.recruited || cost.empty() ? 0 : 34) + 50 + 10;
  Rect r = modal(W, H, mw, mh, "#b45309");
  float x = r.x + 24, y = r.y + 24;
  text(s.name, x, y + 12, 20, C("#fbbf24"));
  text(s.title, x, y + 36, 11, C("#34d399"), SANS);
  if (button({r.x + r.w - 46, y - 4, 28, 28}, "x", ST_STONE, 13, nullptr, SANS)) { A.dialogue = -1; return; }
  y += 54;
  line(x, y, x + inner, y, 1, C("#292524"));
  y += 12;
  Rect dr{x, y, inner, dh};
  rect(dr, C("#0c0a09", 0.5f), 6);
  border(dr, C("#292524"), 1, 6);
  paragraph("\"" + s.dialogue + "\"", x + 16, y + 16, inner - 32, 13, C("#e7e5e4"), SANS, 1.38f);
  y += dh + 14;
  Rect br{x, y, inner, bh};
  rect(br, C("#451a03", 0.4f), 6);
  border(br, C("#78350f", 0.5f), 1, 6);
  paragraph("Benefit: " + s.bonus, x + 12, y + 12, inner - 24, 12, C("#fde68a", 0.9f), SANS, 1.33f);
  y += bh + 14;
  if (!s.recruited && !cost.empty()) {
    costPills(x, y, inner, cost, 12);
    y += 34;
  }
  float by = r.y + r.h - 24 - 36;
  bool ok = app::has(cost);
  if (s.id == "hunter") {   // once a day Kalyan tells you where he last saw a herd
    bool asked = E.hunterTip.day == season.day;
    if (button({r.x + 24, by, 130, 36}, asked ? "Ask tomorrow" : "Ask for tracks", asked ? ST_STONE : ST_AMBER, 12) && !asked) {
      static const Species SP[6] = {SP_DEER, SP_BOAR, SP_GORAL, SP_WOLF, SP_BEAR, SP_LEOPARD};
      int start = (int)(randf() * 6) % 6;
      for (int k = 0; k < 6; k++) {
        Species sp = SP[(start + k) % 6];
        // anywhere on the map, not mostly near the village where most herds live: pick a random spot over the
        // whole land and tell of the herd of that kind nearest to it
        float hx = 0, hz = 0;
        bool got = false;
        for (int t = 0; t < 12 && !got; t++) {
          float rx = (randf() * 2 - 1) * (MAP_HALF - 80), rz = (randf() * 2 - 1) * (MAP_HALF - 80);
          if (!wildlife::nearestHerd(sp, rx, rz, hx, hz)) break;
          got = hypot2(hx - rx, hz - rz) < 220 && hypot2(hx - E.player.pos.x, hz - E.player.pos.z) > 90;
        }
        if (!got && !wildlife::randomHerd(sp, E.player.pos.x, E.player.pos.z, 90, hx, hz)) continue;
        E.hunterTip = {true, (int)sp, hx, hz, season.day};
        int dist = (int)hypot2(hx - E.player.pos.x, hz - E.player.pos.z);
        actions::notify(std::string("Kalyan: \"") + (wildlife::isPredator(sp) ? "Fresh tracks - " : "I saw ") + wildlife::speciesName(sp) + (wildlife::isPredator(sp) ? " about " : " about ") + std::to_string(dist) + " m from here. I've marked it on your map.\"");
        break;
      }
      if (E.hunterTip.day != season.day) { E.hunterTip.day = season.day; actions::notify("Kalyan: \"Nothing worth the walk today. Ask me tomorrow.\""); }
    }
  }
  if (!s.recruited) {
    float w2 = 210;
    if (button({r.x + r.w - 24 - w2, by, w2, 36}, ok ? "Recruit to the village" : "Recruit (need more)", ok ? ST_AMBER : ST_STONE, 12)) app::recruit(A.dialogue);
    if (A.dialogue >= 0 && button({r.x + r.w - 24 - w2 - 12 - 110, by, 110, 36}, "Farewell", ST_STONE, 12)) A.dialogue = -1;
  } else if (button({r.x + r.w - 24 - 110, by, 110, 36}, "Farewell", ST_STONE, 12)) A.dialogue = -1;
}

// ---------------------------------------------------------------- tab contents
float tabInventory(float x, float y, float w) {
  float y0 = y;
  if (g_invSection == 1) {
  Rect fr{x, y, w, 52};
  card(fr, "#2f2a25", "#1a1714", 0.7f);
  text("Fletching", x + 14, y + 26, 13, C("#d6d3d1"));
  float bw2 = std::min(220.0f, (w - 140) / 2);
  if (button({x + w - 12 - bw2, y + 10, bw2, 32}, "+25 arrows (2 timber, 1 fibre)", ST_EMERALD, bw2 < 200 ? 9.5f : 11)) app::craftArrows(true);
  if (button({x + w - 12 - bw2 * 2 - 8, y + 10, bw2, 32}, "+10 arrows (1 timber)", ST_AMBER, 11)) app::craftArrows(false);
  y += 52 + 14;
  }

  if (g_invSection == 2) {
  bool market = false;
  for (auto& s : A.structures) if (s.kind == SK_MARKET_STALL) market = true;
  int cols = w > 520 ? 2 : 1;
  int rows = (9 + cols - 1) / cols;
  float th = 40 + rows * 30 + 6;
  card({x, y, w, th}, "#2f2a25", "#1a1714", 0.7f);
  text("Market trades", x + 14, y + 20, 13, C("#e7e5e4"));
  if (!market) text("Build a Market Stall to trade", x + w - 14, y + 20, 11, C("#fdba74"), SANS, 2);
  float cw = (w - 28 - (cols - 1) * 6) / cols;
  for (int i = 0; i < 9; i++) {
    const Trade& t = TRADES[i];
    Rect r{x + 14 + (i % cols) * (cw + 6), y + 38 + (i / cols) * 30, cw, 26};
    bool ok = market && app::has(t.give);
    bool hot = ok && !g_block && hovered(r);
    rect(r, ok ? C(hot ? "#292524" : "#1c1917") : C("#0c0a09", 0), 5);
    border(r, ok ? C("#b45309") : C("#292524"), 1, 5);
    std::string g = costText(t.give, " + "), r2 = costText(t.get, " + ");
    float gx = text(g + "  ->  ", r.x + 8, r.y + 13, 11, ok ? C("#e7e5e4") : C("#78716c"), SANS);
    text(r2, r.x + 8 + gx, r.y + 13, 11, ok ? C("#6ee7b7") : C("#78716c"), SANS);
    if (ok && !g_block && clicked(r)) app::trade(t);
  }
  y += th + 14;
  float cx_, cy_, cz_, cw_;
  if (events::traderPos(cx_, cy_, cz_, cw_)) {
    // the caravan: rare goods, today only
    bool big = events::caravanBig();
    int cn = big ? CARAVAN_N : CARAVAN_BASIC;
    float ch = 40 + cn * 30 + 6;
    card({x, y, w, ch}, "#5c4a2a", "#1a1714", 0.75f);
    text(big ? "Seasonal caravan · across your bridge, today only" : "Travelling trader · rare goods, today only", x + 14, y + 20, 13, C("#fbbf24"));
    for (int i = 0; i < cn; i++) {
      const Trade& t = CARAVAN[i];
      Rect r{x + 14, y + 38 + i * 30, w - 28, 26};
      bool once = i >= CARAVAN_BASIC, sold = once && events::caravanSold(i);
      bool ok = !sold && app::has(t.give);
      if (once) text(sold ? "taken" : i == 6 ? "standing order" : i == 7 ? "teaching" : "once", r.x + r.w - 8, r.y + 13, 10, sold ? C("#78716c") : C("#fdba74"), SANS, 2);
      bool hot = ok && !g_block && hovered(r);
      rect(r, ok ? C(hot ? "#292524" : "#1c1917") : C("#0c0a09", 0), 5);
      border(r, ok ? C("#f59e0b") : C("#292524"), 1, 5);
      float gx = text(costText(t.give, " + ") + "  ->  ", r.x + 8, r.y + 13, 11, ok ? C("#e7e5e4") : C("#78716c"), SANS);
      text(costText(t.get, " + "), r.x + 8 + gx, r.y + 13, 11, ok ? C("#fcd34d") : C("#78716c"), SANS);
      if (ok && !g_block && clicked(r)) { app::trade(t); if (once) events::caravanMarkSold(i); }
    }
    y += ch + 14;
  }
  }

  if (g_invSection == 1) {
  float gh = 36 + GEAR_COUNT * 62;
  card({x, y, w, gh}, "#2f2a25", "#1a1714", 0.7f);
  text("Craft gear", x + 14, y + 20, 13, C("#e7e5e4"));
  for (int i = 0; i < GEAR_COUNT; i++) {
    const GearDef& g = GEAR[i];
    float gy = y + 38 + i * 62;
    bool owned = invCount(g.id) > 0, ok = !owned && app::has(g.cost);
    float tx = text(g.name, x + 14, gy + 8, 13, C("#fbbf24"));
    if (owned) text(" · worn", x + 14 + tx, gy + 8, 11, C("#6ee7b7"), SANS);
    text(ellipsize(g.blurb, 11, w - 140, SANS), x + 14, gy + 26, 11, C("#a8a29e"), SANS);
    if (!owned) text("Needs " + costText(g.cost, " + "), x + 14, gy + 43, 11, C("#d6d3d1"), SANS);
    if (button({x + w - 14 - 84, gy + 6, 84, 32}, owned ? "Owned" : "Craft", ok ? ST_AMBER : ST_OFF, 12)) app::craftGear(g);
  }
  y += gh + 14;
  }

  if (g_invSection == 0) {
  int ic = w > 560 ? 3 : 2;
  float iw = (w - (ic - 1) * 12) / ic, ih = 104;
  for (int i = 0; i < ITEM_COUNT; i++) {
    std::string id = ITEM_ORDER[i];
    int n = invCount(id);
    Rect r{x + (i % ic) * (iw + 12), y + (i / ic) * (ih + 12), iw, ih};
    float a = n ? 1 : 0.6f;
    rect(r, C("#0c0a09", 0.8f * a), 6);
    border(r, n ? C("#44403c") : C("#292524"), 1, 6);
    itemIcon(id, r.x + 24, r.y + 24, 13);
    std::string cnt = "x" + std::to_string(n);
    float cw2 = textWidth(cnt, 11, SANS) + 16;
    Rect pr{r.x + r.w - 12 - cw2, r.y + 12, cw2, 20};
    rect(pr, C("#451a03", 0.6f), 10);
    border(pr, C("#b45309", 0.5f), 1, 10);
    text(cnt, pr.x + cw2 / 2, pr.y + 10, 11, C("#fbbf24", a), SANS, 1);
    text(itemName(id), r.x + 12, r.y + 52, 12, C("#e7e5e4", a));
    auto lines = wrap(itemDesc(id), 10, iw - 24, SANS);
    for (size_t k = 0; k < lines.size() && k < 3; k++) text(lines[k], r.x + 12, r.y + 70 + k * 13, 10, C("#a8a29e", a), SANS);
  }
  y += ((ITEM_COUNT + ic - 1) / ic) * (ih + 12);
  }
  return y - y0;
}

// ---- skill tree: three branches side by side, five skills each, learned top to bottom
float tabSkills(float x, float y, float w) {
  float y0 = y;
  int L = skills::level(), pts = skills::points();
  int lo = skills::levelFloor(L), hi = skills::levelFloor(L + 1);
  // header: level, renown progress, points to spend
  Rect hd{x, y, w, 64};
  rect(hd, C("#0c0a09", 0.8f), 6);
  border(hd, C("#44403c"), 1, 6);
  text("Level " + std::to_string(L), hd.x + 18, hd.y + 22, 20, C("#fbbf24"));
  text(std::to_string(A.score) + " / " + std::to_string(hi) + " renown to level " + std::to_string(L + 1), hd.x + 18, hd.y + 46, 11, C("#a8a29e"), SANS);
  float bx = hd.x + 250, bw = std::max(60.0f, hd.w - 250 - 190);
  rect({bx, hd.y + 28, bw, 8}, C("#292524"), 4);
  rect({bx, hd.y + 28, bw * clampf((float)(A.score - lo) / std::max(1, hi - lo), 0, 1), 8}, C("#f59e0b"), 4);
  std::string pt = std::to_string(pts) + (pts == 1 ? " skill point" : " skill points");
  Rect pr{hd.x + hd.w - 170, hd.y + 16, 152, 32};
  rect(pr, pts > 0 ? C("#451a03", 0.8f) : C("#1c1917", 0.8f), 16);
  border(pr, pts > 0 ? C("#f59e0b") : C("#44403c"), 1, 16);
  text(pt, pr.x + pr.w / 2, pr.y + 16, 12, pts > 0 ? C("#fbbf24") : C("#a8a29e"), SANS, 1);
  y += 64 + 16;

  const float gap = 14, cw = (w - gap * 2) / 3, nh = 96, vg = 18;
  static const char* BCOL[3] = {"#f59e0b", "#f87171", "#6ee7b7"};
  for (int b = 0; b < skills::BRANCHES; b++) {
    float cx = x + b * (cw + gap);
    text(skills::BRANCH_NAMES[b], cx + 4, y + 10, 16, C(BCOL[b]));
    text(skills::BRANCH_BLURB[b], cx + 4, y + 30, 10.5f, C("#a8a29e"), SANS);
    line(cx, y + 44, cx + cw, y + 44, 2, C(BCOL[b], 0.55f));
    for (int i = 0; i < skills::COUNT; i++) {
      const skills::Def& d = skills::DEFS[i];
      if (d.branch != b) continue;
      float ny = y + 58 + d.tier * (nh + vg);
      Rect r{cx, ny, cw, nh};
      bool own = skills::owned(i), lock = skills::locked(i), can = skills::canBuy(i);
      if (d.tier > 0) line(cx + 22, ny - vg, cx + 22, ny, 2, own ? C(BCOL[b], 0.8f) : C("#44403c"));   // link to the skill above
      rect(r, own ? C("#1c1917", 0.95f) : C("#0c0a09", lock ? 0.5f : 0.85f), 10);
      border(r, own ? C(BCOL[b]) : can ? C("#b45309") : C("#292524"), own ? 1.5f : 1, 10);
      float ta = lock ? 0.45f : 1.0f;
      // tier pip
      ellipse(r.x + 22, r.y + 22, 11, 11, own ? C(BCOL[b]) : C("#292524"));
      text(std::to_string(d.tier + 1), r.x + 22, r.y + 22, 11, own ? C("#0c0a09") : C("#a8a29e", ta), SANS, 1);
      text(d.name, r.x + 42, r.y + 22, 13.5f, own ? C(BCOL[b]) : C("#e7e5e4", ta));
      auto lines = wrap(d.desc, 10.5f, cw - 24, SANS);
      for (size_t k = 0; k < lines.size() && k < 2; k++) text(lines[k], r.x + 12, r.y + 47 + k * 14, 10.5f, C("#a8a29e", ta), SANS);
      std::string lab = own ? "Learned" : lock ? "Locked" : "Learn · " + std::to_string(d.cost) + (d.cost == 1 ? " pt" : " pts");
      float lw = 96;
      if (own) text(lab, r.x + r.w - 12, r.y + nh - 15, 10.5f, C(BCOL[b]), SANS, 2);
      else if (button({r.x + r.w - 10 - lw, r.y + nh - 28, lw, 22}, lab, can ? ST_AMBER : ST_OFF, 10.5f, nullptr, SANS)) skills::buy(i);
    }
  }
  y += 58 + skills::TIERS * (nh + vg);
  text("Renown raises your level; each level gives one skill point. The travelling caravan also sells a teaching.", x, y + 4, 10.5f, C("#78716c"), SANS);
  y += 24;
  return y - y0;
}

float tabQuests(float x, float y, float w) {
  float y0 = y;
  const Quest* aq = activeQuest();
  y += sectionLabel("STORY", x, y, w, std::to_string((int)std::count_if(A.quests.begin(), A.quests.end(), [](const Quest& q) { return q.completed; })) + " of " + std::to_string(A.quests.size()) + " chapters complete");
  // the chapter in hand first, then what lies ahead, finished chapters last
  std::vector<const Quest*> order;
  for (auto& q : A.quests) if (&q == aq) order.push_back(&q);
  for (auto& q : A.quests) if (&q != aq && !q.completed) order.push_back(&q);
  for (auto& q : A.quests) if (&q != aq && q.completed) order.push_back(&q);
  for (const Quest* qp : order) {
    const Quest& q = *qp;
    bool act = &q == aq;
    auto dl = wrap(q.desc, 12, w - 32, SANS);
    float h = 16 + 34 + dl.size() * 16 + 8 + 18 + (act && E.questTarget.valid ? 18 : 0) + 12;
    Rect r{x, y, w, h};
    float a = q.completed || act ? 1 : 0.7f;
    rect(r, q.completed ? C("#10201a", 0.55f) : act ? C("#2a2015", 0.9f) : C("#1a1714", 0.88f), 6);
    border(r, q.completed ? C("#1f4a3a", 0.7f) : act ? C("#8a6a2c") : C("#2f2a25"), 1, 6);
    if (act) rect({r.x, r.y + 8, 3, r.h - 16}, C("#d9a441"), 1.5f);
    text(q.title, x + 16, y + 24, act ? 16 : 14, C(q.completed ? "#9fd8c0" : "#f2c35b", a));
    text("From: " + q.giver, x + 16, y + 42, 10, C("#a8a29e", a), SANS);
    std::string badge = q.completed ? "DONE" : std::to_string(q.progress) + "/" + std::to_string(q.target);
    float bw = textWidth(badge, 10, SANS) + 20;
    Rect br{x + w - 16 - bw, y + 14, bw, 22};
    rect(br, q.completed ? C("#064e3b", 0.6f) : C("#78350f", 0.6f), 11);
    text(badge, br.x + bw / 2, br.y + 11, 10, q.completed ? C("#6ee7b7") : C("#fcd34d"), SANS, 1);
    float yy = y + 58;
    for (auto& l : dl) { text(l, x + 16, yy, 12, C("#d6d3d1", a), SANS); yy += 16; }
    yy += 6;
    float ow = text("Objective: ", x + 16, yy, 11, C("#d6d3d1", a), SANS);
    text(q.objective, x + 16 + ow, yy, 11, C("#a8a29e", a), SANS);
    if (act && E.questTarget.valid) {
      yy += 18;
      text("Next: " + E.questTarget.label + " — follow the gold marker on your compass.", x + 16, yy, 11, C("#fcd34d"), SANS);
    }
    y += h + 8;
  }
  y += 10;
  y += sectionLabel("VILLAGE", x, y, w);
  {
    // bounty board
    const auto& bs = extras::bounties();
    int acc = 0;
    for (auto& b : bs) acc += b.accepted;
    float h = 40 + std::max(1, acc) * 34;
    card({x, y, w, h});
    text("Today's tasks", x + 14, y + 20, 14, C("#f2c35b"));
    text("Take and turn in tasks at the notice board by the hearth", x + w - 14, y + 20, 10.5f, C("#a8a29e"), SANS, 2);
    if (!acc) text("No tasks taken. Read the notice board by the hearth [E] to pick some.", x + 14, y + 46, 11, C("#a8a29e"), SANS);
    int row = 0;
    for (size_t i = 0; i < bs.size(); i++) {
      const auto& b = bs[i];
      if (!b.accepted) continue;
      float by = y + 38 + (row++) * 34;
      bool ready = b.kind == 0 ? invCount(b.item) >= b.need : b.have >= b.need;
      std::string prog = b.kind == 0 ? std::to_string(std::min(invCount(b.item), b.need)) + "/" + std::to_string(b.need) : std::to_string(b.have) + "/" + std::to_string(b.need);
      text(b.text + "  (" + prog + ")", x + 14, by + 14, 12, ready ? C("#6ee7b7") : C("#e7e5e4"), SANS);
      text("+" + std::to_string(b.renown) + " renown, " + costText(b.bonus), x + w - 190, by + 14, 10.5f, C("#a8a29e"), SANS, 2);
      text(ready ? "ready: turn in at the board" : "in progress", x + w - 14, by + 14, 10.5f, ready ? C("#6ee7b7") : C("#78716c"), SANS, 2);
    }
    y += h + 10;
  }
  {
    // trophy rack
    const char* T[5] = {"deer_pelt", "boar_hide", "goral_horn", "wolf_fur", "bear_hide"};
    float h = 76;
    card({x, y, w, h});
    text("Trophy rack by the hearth", x + 14, y + 20, 14, C("#f2c35b"));
    text("Each mounted trophy: +2 village appeal (" + std::to_string(extras::trophyAppeal()) + " now)", x + w - 14, y + 20, 11, C("#a8a29e"), SANS, 2);
    float bw = (w - 28 - 4 * 8) / 5;
    for (int i = 0; i < 5; i++) {
      Rect br{x + 14 + i * (bw + 8), y + 36, bw, 30};
      bool ok = invCount(T[i]) > 0;
      std::string lab = std::string(itemLabel(T[i])) + " (" + std::to_string(extras::mounted(T[i])) + ")";
      if (button(br, ok ? "Mount " + lab : lab, ok ? ST_STONE : ST_OFF, 10.5f)) if (ok) extras::mount(T[i]);
    }
    y += h + 10;
  }
  y += 8;
  {
    // collectibles: count only, no locations (they're meant to be found)
    y += sectionLabel("RECORDS", x, y, w);
    Rect r{x, y, w, 52};
    card(r);
    text("Lost prayer wheels", x + 16, y + 19, 14, C("#f2c35b"));
    text("Hidden off the roads: high, deep and out of the way", x + 16, y + 37, 10.5f, C("#8f877b"), SANS);
    text(std::to_string(relics::count()) + " / " + std::to_string(relics::total()), x + w - 16, y + 18, 13, C("#ebe5d8"), SANS, 2);
    progressBar({x + w - 16 - 180, y + 32, 180, 6}, relics::total() ? (float)relics::count() / relics::total() : 0);
    y += 60;
  }
  {
    // achievements and stats
    auto ach = extras::achievements();
    int got = 0;
    for (auto& a : ach) got += a.got;
    int cols = w > 640 ? 2 : 1, rows = ((int)ach.size() + cols - 1) / cols;
    float h = 46 + rows * 22 + 46;
    card({x, y, w, h});
    text("Achievements", x + 14, y + 20, 14, C("#f2c35b"));
    text(std::to_string(got) + " / " + std::to_string(ach.size()), x + w - 14, y + 18, 13, C("#ebe5d8"), SANS, 2);
    progressBar({x + w - 14 - 180 - 50, y + 16, 180, 6}, ach.empty() ? 0 : (float)got / ach.size());
    float cw = (w - 28) / cols;
    for (size_t i = 0; i < ach.size(); i++) {
      float ax = x + 14 + (i % cols) * cw, ay = y + 46 + (i / cols) * 22;
      checkBox(ax, ay + 8, ach[i].got);
      text(ach[i].name, ax + 20, ay + 8, 12, ach[i].got ? C("#f2c35b") : C("#c9c2b5"), SANS);
      text(ach[i].desc, ax + 180, ay + 8, 10.5f, ach[i].got ? C("#c9c2b5") : C("#7d766b"), SANS);
    }
    char st[300];
    std::snprintf(st, sizeof st, "Animals hunted %.0f  ·  Wolves %.0f  ·  Distance walked %.1f km  ·  Nights slept %.0f  ·  Festivals %.0f  ·  Raids repelled %.0f  ·  Bounties %.0f",
                  extras::getStat("kills"), extras::getStat("kill_wolf"), extras::getStat("walked") / 1000, extras::getStat("slept"), extras::getStat("festivals"), extras::getStat("raids"), extras::getStat("bounties"));
    text(ellipsize(st, 10.5f, w - 28, SANS), x + 14, y + h - 18, 10.5f, C("#a8a29e"), SANS);
    y += h + 10;
  }
  return y - y0;
}

float stageCard(float x, float y, float w) {
  StageInfo st = computeStage();
  int cap = app::capacity();
  float h = 36;
  std::string nx = st.next.empty() ? "Temple Town: the highest tier. Keep shaping it." : "";
  for (size_t i = 0; i < st.next.size(); i++) nx += (i ? " · " : "Next stage needs: ") + st.next[i];
  auto nl = wrap(nx, 10.5f, w - 28, SANS);
  h += nl.size() * 14;
  std::string extra = cap == 0 ? "Build a home so settlers can move in." : A.population >= cap ? "All beds are taken. Build more homes to welcome new settlers." : "";
  if (!extra.empty()) h += 14;
  h += 8;
  card({x, y, w, h}, "#5c4a2a");
  text(st.name, x + 14, y + 18, 14, C("#fbbf24"));
  text("Residents " + std::to_string(A.population) + "/" + std::to_string(cap) + " · Appeal " + std::to_string(villageAppeal()), x + w - 14, y + 18, 11, C("#d6d3d1"), SANS, 2);
  float yy = y + 38;
  for (auto& l : nl) { text(l, x + 14, yy, 10.5f, st.next.empty() ? C("#6ee7b7") : C("#a8a29e"), SANS); yy += 14; }
  if (!extra.empty()) text(extra, x + 14, yy, 10.5f, C("#7dd3fc"), SANS);
  return h;
}

float catalog(float x, float y, float w, KindGroup group) {
  float y0 = y;
  int stage = computeStage().level;
  const char* STAGE_SHORT[5] = {"Clearing", "Growing Village", "Established", "Market Town", "Temple Town"};
  for (int k = 0; k < SK_COUNT; k++) {
    const KindInfo& info = KINDS[k];
    if (info.group != group) continue;
    bool locked = stage < UNLOCK[k];
    bool afford = app::has(info.cost);
    bool open = g_openKind == k;
    Look look = A.drafts.count((StructureKind)k) ? A.drafts[(StructureKind)k] : app::defaultLookFor((StructureKind)k);
    float edH = 0;
    if (open) edH = (float)info.options.size() * 26 + 10 + (info.options.size() && std::find(info.options.begin(), info.options.end(), LO_DECO) != info.options.end() ? 24 : 0);
    auto bl = wrap(info.blurb, 11, w - 160, SANS);
    float h = 14 + 20 + bl.size() * 15 + 30 + edH + 6;
    card({x, y, w, h});
    text(info.name, x + 14, y + 22, 14, C("#fbbf24"));
    float yy = y + 40;
    for (auto& l : bl) { text(l, x + 14, yy, 11, C("#a8a29e"), SANS); yy += 15; }
    float px = x + 14;
    for (auto& e : info.cost) {
      bool ok = invCount(e.first) >= e.second;
      px += pill(px, yy - 2, std::to_string(invCount(e.first)) + "/" + std::to_string(e.second) + " " + itemLabel(e.first), ok ? "#047857" : "#991b1b", ok ? "#6ee7b7" : "#fca5a5", 10) + 4;
    }
    if (info.capacity > 0) px += pill(px, yy - 2, "Beds " + std::to_string(info.capacity), "#075985", "#7dd3fc", 10) + 4;
    if (info.appeal > 0) pill(px, yy - 2, "Appeal +" + std::to_string(info.appeal), "#92400e", "#fcd34d", 10);
    float bx = x + w - 14 - 130;
    if (button({bx, y + 12, 130, 30}, locked ? std::string("Needs ") + STAGE_SHORT[UNLOCK[k]] : "Place", locked ? ST_OFF : afford ? ST_AMBER : ST_STONE, locked ? 10 : 12)) app::startStructure((StructureKind)k);
    if (!info.options.empty() && !locked && button({bx, y + 46, 130, 24}, open ? "Hide style" : "Style", ST_STONE, 10)) g_openKind = open ? -1 : k;
    if (open) {
      bool ch = false;
      lookEditor(x + 14, y + h - edH - 2, w - 28, (StructureKind)k, look, false, ch);
      if (ch) A.drafts[(StructureKind)k] = look;
    }
    y += h + 8;
  }
  return y - y0;
}

float peoplePanel(float x, float y, float w) {
  float y0 = y;
  int pop = A.population, cap = app::capacity();
  int used = 0;
  for (int j = 0; j < JOB_COUNT; j++) used += A.jobs[j];
  int idle = pop - used;
  int food = invCount("food"), fcap = foodCap(), need = dailyNeed(pop, season.index == 3);
  float def = villageDefense();
  card({x, y, w, 96});
  float cw = (w - 28) / 2;
  auto stat = [&](int i, const std::string& a, const std::string& b, uint32_t col) {
    float sx = x + 14 + (i % 2) * cw, sy = y + 12 + (i / 2) * 42;
    text(a, sx, sy + 6, 10, C("#a8a29e"), SANS);
    text(b, sx, sy + 24, 12, col, SANS);
  };
  stat(0, "Residents", std::to_string(pop) + "/" + std::to_string(cap) + " · " + std::to_string(idle) + " idle", C("#7dd3fc"));
  stat(1, "Food (stored safely)", std::to_string(food) + " (" + std::to_string(fcap) + ")", food < need ? C("#fca5a5") : food > fcap ? C("#fdba74") : C("#fcd34d"));
  std::string lasts = need > 0 ? " · lasts " + std::to_string(food / need) + (food / need == 1 ? " day" : " days") : "";
  stat(2, "Eaten each dawn", std::to_string(need) + " food" + lasts, C("#e7e5e4"));
  char db[64];
  std::snprintf(db, sizeof db, "%g/%g%s", std::round(def * 10) / 10, SAFE_DEFENSE, def >= SAFE_DEFENSE ? " · safe from raids" : "");
  stat(3, "Night defence", db, def >= SAFE_DEFENSE ? C("#6ee7b7") : C("#fdba74"));
  y += 96 + 8;
  if (A.hungerDays > 0) {
    std::string m = "The village is hungry: workers produce half and no settlers arrive. Two hungry days in a row and families start leaving. Hunt, assign hunters or trade for food.";
    auto l = wrap(m, 11, w - 24, SANS);
    float h = l.size() * 15 + 16;
    rect({x, y, w, h}, C("#450a0a", 0.4f), 8);
    border({x, y, w, h}, C("#7f1d1d"), 1, 8);
    paragraph(m, x + 12, y + 8, w - 24, 11, C("#fca5a5"), SANS, 1.36f);
    y += h + 8;
  }
  for (int j = 0; j < JOB_COUNT; j++) {
    card({x, y, w, 52});
    text(JOBS[j].name, x + 14, y + 18, 13, C("#fbbf24"));
    text(std::string(JOBS[j].blurb) + " each", x + 14, y + 36, 10, C("#a8a29e"), SANS);
    float bx = x + w - 14 - 28;
    if (button({bx, y + 12, 28, 28}, "+", idle > 0 ? ST_AMBER : ST_OFF, 14, nullptr, SANS)) app::setJob(j, A.jobs[j] + 1);
    text(std::to_string(A.jobs[j]), bx - 18, y + 26, 13, C("#e7e5e4"), SANS, 1);
    if (button({bx - 64, y + 12, 28, 28}, "-", A.jobs[j] > 0 ? ST_STONE : ST_OFF, 14, nullptr, SANS)) app::setJob(j, A.jobs[j] - 1);
    y += 52 + 8;
  }
  y += paragraph("Lantern posts, fences, the Hunter's Lodge and the Watchtower raise night defence. Wolves raid the food store on cold nights when defence is low.", x, y + 4, w, 10, C("#78716c"), SANS, 1.36f) + 6;
  return y - y0;
}

float myVillage(float x, float y, float w) {
  float y0 = y;
  if (A.structures.empty()) {
    text("Nothing built yet. Start with a Small Cottage from the Homes tab.", x + w / 2, y + 30, 12, C("#a8a29e"), SANS, 1);
    return 60;
  }
  int decor = 0;
  int removeUid = -1, moveUid = -1;
  for (auto& s : A.structures) {
    const KindInfo& info = KINDS[s.kind];
    if (info.group == KG_DECOR) { decor++; continue; }
    bool open = g_openUid == s.uid;
    float edH = open ? (float)info.options.size() * 26 + 34 : 0;
    float h = 58 + edH;
    card({x, y, w, h});
    text(info.name, x + 14, y + 20, 14, C("#fbbf24"));
    std::string sub = std::to_string((int)std::lround(hypot2(s.x, s.z))) + " m from the hearth" + (info.capacity ? " · " + std::to_string(info.capacity) + " beds" : "");
    text(sub, x + 14, y + 40, 10, C("#a8a29e"), SANS);
    float bx = x + w - 14;
    bx -= 70;
    if (button({bx, y + 15, 70, 28}, "Remove", ST_RED, 10)) removeUid = s.uid;
    bx -= 66;
    if (button({bx, y + 15, 60, 28}, "Move", ST_STONE, 10)) moveUid = s.uid;
    if (!info.options.empty()) {
      bx -= 76;
      if (button({bx, y + 15, 70, 28}, "Restyle", ST_STONE, 10)) g_openUid = open ? -1 : s.uid;
    }
    if (open) {
      Look l = s.look;
      bool ch = false;
      lookEditor(x + 14, y + 60, w - 28, s.kind, l, false, ch);
      if (ch) { app::restyleStructure(s.uid, l); break; }
    }
    y += h + 8;
  }
  if (decor > 0) {
    card({x, y, w, 48});
    text(std::to_string(decor) + " paths, fences and decorations", x + 14, y + 24, 12, C("#d6d3d1"), SANS);
    if (button({x + w - 14 - 110, y + 10, 110, 28}, "Remove last", ST_STONE, 10)) {
      for (auto it = A.structures.rbegin(); it != A.structures.rend(); ++it)
        if (KINDS[it->kind].group == KG_DECOR) { removeUid = it->uid; break; }
    }
    y += 56;
  }
  if (moveUid >= 0) app::moveStructure(moveUid);
  if (removeUid >= 0) app::removeStructure(removeUid);
  return y - y0;
}

float workshops(float x, float y, float w) {
  float y0 = y;
  int cols = w > 560 ? 2 : 1;
  float cw = (w - (cols - 1) * 12) / cols;
  std::vector<Building*> list;
  for (auto& b : A.buildings) if (b.type != "campfire") list.push_back(&b);
  float rowH = 0;
  for (size_t i = 0; i < list.size(); i++) {
    Building& b = *list[i];
    const Production* prod = production(b.id);
    float h = 150;
    if ((int)i % cols == 0 && i) { y += rowH + 12; rowH = 0; }
    rowH = std::max(rowH, h);
    float cx = x + (i % cols) * (cw + 12);
    card({cx, y, cw, h});
    text(ellipsize(b.name, 13, cw - 110), cx + 14, y + 20, 13, C("#fbbf24"));
    std::string badge = b.built ? "Level " + std::to_string(b.level) : "Not built";
    float bw = textWidth(badge, 10, SANS) + 16;
    rect({cx + cw - 14 - bw, y + 10, bw, 20}, b.built ? C("#064e3b") : C("#292524"), 10);
    text(badge, cx + cw - 14 - bw / 2, y + 20, 10, b.built ? C("#6ee7b7") : C("#a8a29e"), SANS, 1);
    float yy = y + 40;
    auto dl = wrap(b.desc, 11, cw - 28, SANS);
    for (size_t k = 0; k < dl.size() && k < 2; k++) { text(dl[k], cx + 14, yy, 11, C("#a8a29e"), SANS); yy += 15; }
    if (prod) { text(std::string("Produces ") + prod->label + (b.level > 1 ? " x" + std::to_string(b.level) : ""), cx + 14, yy, 11, C("#6ee7b7"), SANS); yy += 15; }
    if (!b.built) costPills(cx + 14, yy, cw - 28, b.cost, 10);
    bool canAfford = app::has(b.cost);
    float by = y + h - 12 - 32;
    bool up = b.built && prod && b.level < b.maxLevel;
    float bw1 = up ? (cw - 28 - 8) / 2 : cw - 28;
    if (button({cx + 14, by, bw1, 32}, b.built ? "Move" : "Place blueprint", b.built ? ST_STONE : canAfford ? ST_AMBER : ST_OFF, 12)) app::placeWorkshop(b.id);
    if (!b.built && !canAfford && !g_block && clicked({cx + 14, by, bw1, 32})) app::placeWorkshop(b.id);
    if (up) {
      Cost uc = app::upgradeCost(b);
      if (button({cx + 14 + bw1 + 8, by, bw1, 32}, "Upgrade", app::has(uc) ? ST_EMERALD : ST_OFF, 12)) app::upgrade(b);
      text(ellipsize(costText(uc), 9, bw1, SANS), cx + 14 + bw1 + 8 + bw1 / 2, by - 8, 10, C("#a8a29e"), SANS, 1);
    }
  }
  y += rowH;
  return y - y0;
}

float tabBuildings(float x, float y, float w) {
  float y0 = y;
  y += stageCard(x, y, w) + 14;
  switch (A.buildSection) {
    case 1: y += catalog(x, y, w, KG_HOME); break;
    case 2: y += catalog(x, y, w, KG_VILLAGE); break;
    case 3: y += catalog(x, y, w, KG_DECOR); break;
    case 0: y += workshops(x, y, w); break;
    case 4: y += peoplePanel(x, y, w); break;
    default: y += myVillage(x, y, w); break;
  }
  return y - y0;
}

float tabMap(float x, float y, float w) {
  float y0 = y;
  buildMap();
  float s = std::min(w, 540.0f);
  float mx = x + (w - s) / 2, my = y;
  image((season.snow > 0.5f ? g_mapTexWinter : season.autumn > 0.5f ? g_mapTexAutumn : g_mapTex).id, {mx, my, s, s});
  border({mx, my, s, s}, C("#78350f", 0.6f), 2, 10);
  auto P = [&](float wx, float wz) { return Vec2{mx + (0.5f + wx / MAP_HALF * 0.5f) * s, my + (0.5f + wz / MAP_HALF * 0.5f) * s}; };
  {
    // settlement edges: green = animals kept out, amber = how far you can build
    Vec2 c = P(0, 0);
    float k = 0.5f * s / MAP_HALF;
    auto circ = [&](float R, float wdt, uint32_t col, bool dashed) {
      const int N = 64;
      for (int i = 0; i < N; i++) {
        if (dashed && (i & 1)) continue;
        float a0 = i * TAU / N, a1 = (i + 1) * TAU / N;
        line(c.x + std::cos(a0) * R, c.y + std::sin(a0) * R, c.x + std::cos(a1) * R, c.y + std::sin(a1) * R, wdt, col);
      }
    };
    circ(settlementSafe() * k, 2.5f, C("#4ade80", 0.9f), false);
    circ(settlementLimit() * k, 2.0f, C("#f59e0b", 0.95f), true);
  }
  for (auto& pl : world::PLACES) { Vec2 p = P(pl.x, pl.z); textShadowed(pl.name, p.x, p.y, 9.5f, C("#f5efe0", 0.92f), SANS, 1); }   // the outer lands and the gates to them
  std::vector<Marker> ms;
  collectMarkers(ms);
  for (auto& m : ms)
    if (m.icon <= MI_HERB) { Vec2 p = P(m.x, m.z); circle(p.x, p.y, 3, C("#000000", 0.4f)); circle(p.x, p.y, 2.2f, C(ICON_HEX[m.icon])); }
  for (auto& b : A.buildings)
    if (b.built) { Vec2 p = P(b.pos[0], b.pos[2]); rect({p.x - 5, p.y - 5, 10, 10}, C("#1c1917")); rect({p.x - 4, p.y - 4, 8, 8}, C("#fef3c7")); }
  std::string tip;
  for (auto& m : ms)
    if (m.icon == MI_RECRUIT || m.icon == MI_CLUE || m.icon == MI_HARVEST || m.icon == MI_BANDIT) {
      Vec2 p = P(m.x, m.z);
      glyph(m.icon, p.x, p.y, 9);
      if (hypot2(mouse().x - p.x, mouse().y - p.y) < 9) tip = m.label;
    }
  if (E.questTarget.valid) {
    Vec2 p = P(E.questTarget.x, E.questTarget.z);
    glyph(MI_QUEST, p.x, p.y, 11 + std::sin(E.clock * 4) * 1.2f);
    if (hypot2(mouse().x - p.x, mouse().y - p.y) < 11) tip = E.questTarget.label;
  }
  if (E.hunterTip.valid) {
    Vec2 p = P(E.hunterTip.x, E.hunterTip.z);
    glyph(MI_TRACK, p.x, p.y, 10);
    if (hypot2(mouse().x - p.x, mouse().y - p.y) < 10) tip = std::string(wildlife::speciesName((Species)E.hunterTip.sp)) + " (Kalyan's tip)";
  }
  // waypoint: click the map to place it, click it again to remove it
  {
    Rect mr{mx, my, s, s};
    bool onWp = false;
    if (E.waypoint.valid) {
      Vec2 p = P(E.waypoint.x, E.waypoint.z);
      glyph(MI_WAYPOINT, p.x, p.y, 10);
      onWp = hypot2(mouse().x - p.x, mouse().y - p.y) < 10;
      if (onWp) tip = "Waypoint " + std::to_string((int)hypot2(E.waypoint.x - E.player.pos.x, E.waypoint.z - E.player.pos.z)) + " m (click to remove)";
    }
    if (clicked(mr)) {
      if (onWp) E.waypoint.valid = false;
      else {
        float wx = ((mouse().x - mx) / s - 0.5f) * 2 * MAP_HALF, wz = ((mouse().y - my) / s - 0.5f) * 2 * MAP_HALF;
        E.waypoint = {true, wx, wz};
      }
    }
  }
  Vec2 pp = P(E.player.pos.x, E.player.pos.z);
  float a = -E.player.yaw;
  auto rot = [&](float lx, float ly) { return Vec2{pp.x + lx * std::cos(a) - ly * std::sin(a), pp.y + lx * std::sin(a) + ly * std::cos(a)}; };
  uint32_t ink = C("#1c1917"), fill = C("#fff7d6");
  tri(rot(0, -10), rot(7.5f, 8.5f), rot(0, 4), ink);
  tri(rot(0, -10), rot(0, 4), rot(-7.5f, 8.5f), ink);
  tri(rot(0, -8), rot(6, 7), rot(0, 3), fill);
  tri(rot(0, -8), rot(0, 3), rot(-6, 7), fill);
  textShadowed("N", mx + s / 2, my + 12, 12, C("#fca5a5"), SANS, 1);
  if (!tip.empty()) {
    float tw = textWidth(tip, 11, SANS) + 14;
    Rect tr{mouse().x + 12, mouse().y - 24, tw, 20};
    rect(tr, C("#0c0a09", 0.9f), 5);
    text(tip, tr.x + 7, tr.y + 10, 11, C("#fde68a"), SANS);
  }
  y += s + 14;
  const char* lab[4] = {"Timber", "Slate", "Nettle fibre", "Herbs"};
  float lw = 0;
  for (int i = 0; i < 4; i++) lw += textWidth(lab[i], 11, SANS) + 26;
  lw += 3 * (textWidth("Specialist", 11, SANS) + 30);
  float lx = x + std::max(0.0f, (w - lw) / 2);
  for (int i = 0; i < 4; i++) {
    circle(lx + 5, y + 8, 4, C(ICON_HEX[i]));
    lx += 14 + text(lab[i], lx + 14, y + 8, 11, C("#d6d3d1"), SANS) + 12;
  }
  y += 18;
  lx = x + std::max(0.0f, (w - 330) / 2);
  ring(lx + 6, y + 8, 5, 2, C("#4ade80"));
  lx += 16 + text("Safe from animals", lx + 16, y + 8, 11, C("#d6d3d1"), SANS) + 16;
  ring(lx + 6, y + 8, 5, 1.5f, C("#f59e0b"));
  lx += 16 + text("Build limit", lx + 16, y + 8, 11, C("#d6d3d1"), SANS) + 12;
  y -= 18;
  lx = x + std::max(0.0f, (w - lw) / 2);
  for (int i = 0; i < 4; i++) lx += 14 + textWidth(lab[i], 11, SANS) + 12;
  MarkerIcon gi[3] = {MI_RECRUIT, MI_CLUE, MI_QUEST};
  const char* gl[3] = {"Specialist", "Landmark", "Objective"};
  for (int i = 0; i < 3; i++) {
    glyph(gi[i], lx + 7, y + 8, 7);
    lx += 18 + text(gl[i], lx + 18, y + 8, 11, C("#d6d3d1"), SANS) + 12;
  }
  y += 42;
  text(E.waypoint.valid ? "Click the flag to remove your waypoint" : "Click anywhere on the map to set a waypoint", x + w / 2, y + 8, 11, C("#7dd3fc"), SANS, 1);
  y += 20;
  if (E.questTarget.valid) { text("Objective: " + E.questTarget.label, x + w / 2, y + 8, 12, C("#fcd34d"), SERIF, 1); y += 22; }
  return y - y0;
}

void drawTabs(float W, float H) {
  if (A.tab == Tab::None) return;
  static int lastSec = -99;
  int secKey = A.tab == Tab::Inventory ? g_invSection : A.tab == Tab::Buildings ? 10 + A.buildSection : -1;
  if (A.tab != g_lastTab || secKey != lastSec) { g_scroll = 0; g_lastTab = A.tab; lastSec = secKey; }
  backdrop(W, H, 0.6f);
  float mw = std::min(940.0f, W - 32), mh = std::min(H * 0.9f, H - 32);
  Rect r = modal(W, H, mw, mh);
  struct TD { Tab t; const char* l; const char* k; };
  TD tabs[5] = {{Tab::Inventory, "Pouch", "Tab"}, {Tab::Quests, "Journal", "J"}, {Tab::Buildings, "Build", "B"}, {Tab::Skills, "Skills", "K"}, {Tab::Map, "Map", "M"}};
  {
    // tab strip: plain labels with their key, the open one in gold over an underline
    float tx = r.x + 22;
    for (int i = 0; i < 5; i++) {
      bool on = A.tab == tabs[i].t;
      float lw = textWidth(tabs[i].l, 16), kw = textWidth(tabs[i].k, 9.5f, SANS) + 10;
      Rect tr{tx, r.y + 6, lw + kw + 34, 48};
      bool hot = !g_block && hovered(tr);
      if (hot && !on) rect({tr.x, tr.y + 6, tr.w, tr.h - 12}, C("#ffffff", 0.05f), 5);
      text(tabs[i].l, tx + 12, r.y + 30, 16, on ? C("#f2c35b") : hot ? C("#f5f1e8") : C("#a39c90"));
      Rect kr{tx + 12 + lw + 8, r.y + 22, kw, 16};
      border(kr, on ? C("#d9a441", 0.7f) : C("#4a4238"), 1, 3);
      text(tabs[i].k, kr.x + kr.w / 2, kr.y + 8, 9.5f, on ? C("#f2c35b") : C("#8f877b"), SANS, 1);
      if (on) rect({tx + 8, r.y + 53, lw + kw + 18, 3}, C("#d9a441"), 1.5f);
      if (!g_block && !on && clicked(tr)) { audio::crispClick(); A.tab = tabs[i].t; }
      tx += tr.w + 4;
    }
  }
  if (button({r.x + r.w - 20 - 92, r.y + 16, 92, 28}, "Close", ST_STONE, 11, "Esc", SANS)) { A.tab = Tab::None; return; }
  line(r.x + 1, r.y + 56, r.x + r.w - 1, r.y + 56, 1, C("#2e2924"));
  {
    // status footer: where and when you are, and what you have to spend
    float fy = r.y + r.h - 30;
    line(r.x + 1, fy, r.x + r.w - 1, fy, 1, C("#2e2924"));
    rect({r.x + 1, fy + 1, r.w - 2, 28}, C("#0d0c0b", 0.6f), 0);
    std::string st = std::string(SEASON_NAMES[season.index]) + ", day " + std::to_string(season.dayOfSeason) + "   ·   " + formatClock(E.time).time + "   ·   " + std::to_string(A.score) + " renown";
    text(st, r.x + 22, fy + 15, 10.5f, C("#8f877b"), SANS);
    int sp = skills::points();
    text(sp > 0 ? std::to_string(sp) + (sp == 1 ? " skill point to spend  [K]" : " skill points to spend  [K]") : "Mouse wheel scrolls", r.x + r.w - 22, fy + 15, 10.5f, sp > 0 ? C("#f2c35b") : C("#8f877b"), SANS, 2);
  }
  Rect body{r.x + 2, r.y + 57, r.w - 4, r.h - 59 - 30};

  bool side = A.tab == Tab::Inventory || A.tab == Tab::Buildings;
  std::string sectionTitle;
  if (side) {
    float sw = 190;
    Rect sb{body.x, body.y, sw, body.h};
    rect(sb, C("#0d0c0b", 0.5f), 0);
    line(sb.x + sw, sb.y, sb.x + sw, sb.y + sb.h, 1, C("#2e2924"));
    float y = sb.y + 16;
    auto item = [&](const char* label, const char* sub, bool on) {
      Rect b{sb.x + 10, y, sw - 20, 46};
      bool hot = !g_block && hovered(b);
      rect(b, on ? C("#d9a441", 0.14f) : C("#ffffff", hot ? 0.05f : 0), 5);
      if (on) rect({b.x, b.y + 6, 3, b.h - 12}, C("#d9a441"), 1.5f);
      text(label, b.x + 14, b.y + 17, 14, on ? C("#f2c35b") : C("#ebe5d8"));
      text(sub, b.x + 14, b.y + 34, 10.5f, C("#8f877b"), SANS);
      y += 52;
      if (!g_block && clicked(b)) { audio::crispClick(); return true; }
      return false;
    };
    auto group = [&](const char* g) { text(g, sb.x + 22, y + 8, 9.5f, C("#b9a37a"), SANS); y += 22; };
    if (A.tab == Tab::Inventory) {
      const char* L[3] = {"Items", "Crafting", "Market"};
      const char* S[3] = {"Everything you carry", "Arrows and gear", "Trade trophies"};
      for (int i = 0; i < 3; i++) if (item(L[i], S[i], g_invSection == i)) g_invSection = i;
      sectionTitle = L[g_invSection];
    } else {
      struct SD { int id; const char* l; const char* s; };
      SD build[4] = {{1, "Homes", "Beds for settlers"}, {2, "Village", "Market, hall, stores"}, {3, "Paths & Decor", "Fences, lamps, flags"}, {0, "Workshops", "Production buildings"}};
      SD manage[2] = {{4, "Villagers", "Jobs and food"}, {5, "My Village", "Move, restyle, remove"}};
      group("CONSTRUCT");
      for (auto& d : build) if (item(d.l, d.s, A.buildSection == d.id)) A.buildSection = d.id;
      y += 6;
      group("MANAGE");
      for (auto& d : manage) if (item(d.l, d.s, A.buildSection == d.id)) A.buildSection = d.id;
      for (auto& d : build) if (d.id == A.buildSection) sectionTitle = d.l;
      for (auto& d : manage) if (d.id == A.buildSection) sectionTitle = d.l;
    }
    body = {body.x + sw + 1, body.y, body.w - sw - 1, body.h};
  }

  if (hovered(body)) g_scroll -= mouse().wheel * 60;
  float maxS = std::max(0.0f, g_contentH - (body.h - 32));
  g_scroll = clampf(g_scroll, 0, maxS);
  pushClip(body);
  float cx = body.x + 20, cy = body.y + 16 - g_scroll, cw = body.w - 40 - (maxS > 0 ? 8 : 0);
  float h = 0;
  if (!sectionTitle.empty()) {
    text(sectionTitle, cx, cy + 14, 22, C("#f2c35b"));
    line(cx, cy + 34, cx + cw, cy + 34, 1, C("#332d26"));
    rect({cx, cy + 33, 46, 2}, C("#d9a441"), 1);
    cy += 48;
    h += 48;
  }
  bool wasBlock = g_block;
  switch (A.tab) {
    case Tab::Inventory: h += tabInventory(cx, cy, cw); break;
    case Tab::Quests: h += tabQuests(cx, cy, cw); break;
    case Tab::Buildings: h += tabBuildings(cx, cy, cw); break;
    case Tab::Map: h += tabMap(cx, cy, cw); break;
    case Tab::Skills: h += tabSkills(cx, cy, cw); break;
    default: break;
  }
  g_block = wasBlock;
  popClip();
  g_contentH = h;
  if (maxS > 0) {
    float th = std::max(30.0f, body.h * (body.h - 32) / std::max(1.0f, g_contentH));
    float ty = body.y + (body.h - th) * (g_scroll / maxS);
    rect({body.x + body.w - 8, ty + 4, 4, th - 8}, C("#78716c", 0.6f), 2);
  }
}

// ---------------------------------------------------------------- menus
const char* HOWTO[] = {
    "Move: WASD · Shift sprint (loud) · C crouch (quiet) · Space jump. Click the view to capture the mouse, Esc to release and pause.",
    "Bow: hold left mouse to draw — the ring fills, green means full power — release to shoot. Hold right mouse to aim. Headshots deal double damage.",
    "Finding things: the compass shows your gold objective plus the nearest timber, slate, nettle and herbs with distances. The radar (bottom left) shows everything within 70 m. Floating icons mark resources up close.",
    "Gather: walk up and press E. Each node gives several harvests and regrows later.",
    "Build: B opens blueprints. The preview turns green where you can build. Built workshops produce materials for you, and can be upgraded.",
    "Predators: wolves hunt in packs, black bears rear up and charge, leopards stalk and pounce. They have far more health than deer, so aim for the head. The red fang icon on your compass and radar marks them. Your health recovers when you stay out of fights, and fastest in the village.",
    "Shortcuts: Tab pouch · J journal · B build · M map · E gather / talk · R craft 10 arrows · F11 fullscreen · F3 performance stats · F2 screenshot.",
};

void drawHowTo(float W, float H) {
  backdrop(W, H, 0.9f);
  float mw = std::min(560.0f, W - 32), inner = mw - 48;
  float th = 0;
  for (auto s : HOWTO) th += wrap(s, 12, inner, SANS).size() * 17 + 8;
  Rect r = modal(W, H, mw, 24 + 40 + th + 12 + 44 + 24);
  text("HOW TO PLAY", r.x + 24, r.y + 40, 24, C("#fbbf24"));
  float y = r.y + 72;
  for (auto s : HOWTO) y += paragraph(s, r.x + 24, y, inner, 12, C("#d6d3d1"), SANS, 1.4f) + 8;
  if (button({r.x + 24, r.y + r.h - 24 - 40, inner, 40}, "Close", ST_AMBER, 14)) A.howToOpen = false;
}

bool g_options = false;
int g_titlePage = 0;
const void* g_drag = nullptr;
bool g_settingsDirty = false;

void menuBackdrop(float W, float H, float a) {
  rect({0, 0, W, H}, C("#000000", a));
  const int N = 40;
  for (int i = 0; i < N; i++) {
    float t = (float)i / N;
    float x0 = std::floor(W * 0.7f * t), x1 = std::floor(W * 0.7f * (i + 1) / N);  // abutting strips: no overlap seams
    rect({x0, 0, x1 - x0, H}, C("#0c0a09", 0.6f * (1 - t * t)));
  }
}

bool menuItem(float x, float y, float w, const std::string& label, const std::string& sub = "", bool primary = false, bool enabled = true) {
  float h = sub.empty() ? 44 : 56;
  Rect r{x, y, w, h};
  bool hot = enabled && !g_block && hovered(r);
  if (hot) rect(r, C("#ffffff", 0.07f), 8);
  if (hot || primary) rect({r.x, r.y + 8, 3, h - 16}, C(primary ? "#f59e0b" : "#fbbf24", hot ? 1 : 0.7f), 1.5f);
  uint32_t col = !enabled ? C("#57534e") : primary ? C("#fbbf24") : hot ? C("#ffffff") : C("#d6d3d1");
  text(label, r.x + 18, r.y + (sub.empty() ? h / 2 : 21), 20, col, SERIF, 0, 1.5f);
  if (!sub.empty()) text(sub, r.x + 18, r.y + 41, 11, C("#a8a29e"), SANS, 0, 1);
  if (enabled && !g_block && clicked(r)) { audio::crispClick(); return true; }
  return false;
}

bool slider(float x, float y, float w, const char* label, float& v, float lo, float hi, const char* fmt, float mul = 1) {
  text(label, x, y + 10, 12, C("#d6d3d1"), SANS);
  char b[32];
  std::snprintf(b, sizeof b, fmt, v * mul);
  text(b, x + w, y + 10, 12, C("#fbbf24"), SANS, 2);
  Rect track{x, y + 24, w, 6};
  rect(track, C("#292524"), 3);
  float t = clampf((v - lo) / (hi - lo), 0, 1);
  rect({x, y + 24, w * t, 6}, C("#d97706"), 3);
  circle(x + w * t, y + 27, 8, C("#fbbf24"));
  Rect hit{x - 8, y + 14, w + 16, 26};
  const MouseState& m = mouse();
  if (!g_block && m.pressed && hovered(hit)) { g_drag = &v; consumeClick(); }
  if (!m.down && g_drag == &v) g_drag = nullptr;
  if (g_drag == &v) {
    float nv = lo + clampf((m.x - x) / w, 0, 1) * (hi - lo);
    if (nv != v) { v = nv; return true; }
  }
  return false;
}

bool toggle(float x, float y, float w, const char* label, bool on, const char* onTxt = "On", const char* offTxt = "Off") {
  text(label, x, y + 14, 12, C("#d6d3d1"), SANS);
  Rect r{x + w - 90, y + 2, 90, 26};
  return button(r, on ? onTxt : offTxt, on ? ST_ACTIVE : ST_STONE, 11, nullptr, SANS);
}

// ---- options: categories down the left, one setting per row, the hovered row explained in the footer
int g_optCat = 0;
int g_capture = -1;   // Controls: index into BINDS waiting for a key

struct OptCtx { float x, y, w; std::string hint; };
static bool optRowBg(OptCtx& o, const char* label, const char* hint) {
  Rect r{o.x - 12, o.y, o.w + 24, 40};
  bool hot = !g_block && hovered(r);
  if (hot) { rect(r, C("#ffffff", 0.045f), 5); o.hint = hint; }
  text(label, o.x, o.y + 20, 13, hot ? C("#f5f1e8") : C("#d8d1c4"), SANS);
  line(o.x - 12, o.y + 40, o.x + o.w + 12, o.y + 40, 1, C("#211e1b"));
  return hot;
}
static bool optSlider(OptCtx& o, const char* label, float& v, float lo, float hi, const char* fmt, float mul, const char* hint) {
  optRowBg(o, label, hint);
  float tw = std::min(230.0f, o.w * 0.42f), tx = o.x + o.w - tw - 58, ty = o.y + 17;
  char b[32];
  std::snprintf(b, sizeof b, fmt, v * mul);
  text(b, o.x + o.w, o.y + 20, 12.5f, C("#f2c35b"), SANS, 2);
  float t = clampf((v - lo) / (hi - lo), 0, 1);
  rect({tx, ty, tw, 6}, C("#2b2622"), 3);
  rect({tx, ty, tw * t, 6}, C("#d9a441"), 3);
  circle(tx + tw * t, ty + 3, 8, C("#17120a"));
  circle(tx + tw * t, ty + 3, 6, C("#f2c35b"));
  Rect hit{tx - 8, o.y + 4, tw + 16, 32};
  const MouseState& m = mouse();
  bool ch = false;
  if (!g_block && m.pressed && hovered(hit)) { g_drag = &v; consumeClick(); }
  if (!m.down && g_drag == &v) g_drag = nullptr;
  if (g_drag == &v) {
    float nv = lo + clampf((m.x - tx) / tw, 0, 1) * (hi - lo);
    if (nv != v) { v = nv; ch = true; }
  }
  o.y += 41;
  return ch;
}
static bool optSwitch(OptCtx& o, const char* label, bool on, const char* hint) {
  optRowBg(o, label, hint);
  Rect sw{o.x + o.w - 46, o.y + 9, 46, 22};
  rect(sw, on ? C("#d9a441") : C("#2b2622"), 11);
  if (!on) border(sw, C("#4a4238"), 1, 11);
  circle(on ? sw.x + sw.w - 11 : sw.x + 11, sw.y + 11, 8, on ? C("#17120a") : C("#8f877b"));
  text(on ? "On" : "Off", sw.x - 10, o.y + 20, 11.5f, on ? C("#f2c35b") : C("#8f877b"), SANS, 2);
  Rect hit{o.x - 12, o.y, o.w + 24, 40};
  bool c = !g_block && clicked(hit);
  if (c) audio::crispClick();
  o.y += 41;
  return c;
}
// returns -1 / +1 when the value should step back / forward
static int optChoice(OptCtx& o, const char* label, const std::string& value, const char* hint) {
  optRowBg(o, label, hint);
  float bw = 150;
  Rect l{o.x + o.w - bw, o.y + 7, 26, 26}, rr{o.x + o.w - 26, o.y + 7, 26, 26};
  int d = 0;
  for (int k = 0; k < 2; k++) {
    const Rect& b = k ? rr : l;
    bool hot = !g_block && hovered(b);
    rect(b, C(hot ? "#3a332b" : "#27231f"), 4);
    border(b, C(hot ? "#6b5d49" : "#463e34"), 1, 4);
    float cx = b.x + 13, cy = b.y + 13, sgn = k ? 1.0f : -1.0f;
    tri({cx + sgn * 4, cy}, {cx - sgn * 3, cy - 5}, {cx - sgn * 3, cy + 5}, C(hot ? "#f2c35b" : "#c9c2b5"));
    if (!g_block && clicked(b)) { audio::crispClick(); d = k ? 1 : -1; }
  }
  text(value, o.x + o.w - bw / 2, o.y + 20, 12.5f, C("#f2c35b"), SANS, 1);
  o.y += 41;
  return d;
}
static void optNote(OptCtx& o, const std::string& t) {
  o.y += 8;
  o.y += paragraph(t, o.x, o.y + 8, o.w, 11.5f, C("#8f877b"), SANS, 1.45f) + 10;
}

void drawOptions(float W, float H) {
  backdrop(W, H, 0.72f);
  Rect r = modal(W, H, 880, 620, "#b45309");
  text("Options", r.x + 28, r.y + 34, 24, C("#f2c35b"));
  text("Changes apply at once and are kept in config.ini next to the game", r.x + 30 + textWidth("Options", 24) + 14, r.y + 37, 11, C("#8f877b"), SANS);
  line(r.x + 1, r.y + 62, r.x + r.w - 1, r.y + 62, 1, C("#2e2924"));
  Settings& st = g_settings;
  const float SW = 196, FH = 66;
  Rect sb{r.x + 2, r.y + 63, SW, r.h - 65 - FH};
  rect(sb, C("#0d0c0b", 0.5f), 0);
  line(sb.x + SW, sb.y, sb.x + SW, sb.y + sb.h, 1, C("#2e2924"));
  const char* CN[6] = {"Display", "Graphics", "Performance", "Audio", "Controls", "HUD"};
  const char* CS[6] = {"Screen and view", "Detail and effects", "Holding the frame rate", "Music and effects", "Mouse and keys", "What shows on screen"};
  for (int i = 0; i < 6; i++) {
    Rect b{sb.x + 10, sb.y + 14 + i * 52.0f, SW - 20, 46};
    bool on = g_optCat == i, hot = !g_block && hovered(b);
    rect(b, on ? C("#d9a441", 0.14f) : C("#ffffff", hot ? 0.05f : 0), 5);
    if (on) rect({b.x, b.y + 6, 3, b.h - 12}, C("#d9a441"), 1.5f);
    text(CN[i], b.x + 14, b.y + 17, 14, on ? C("#f2c35b") : C("#ebe5d8"));
    text(CS[i], b.x + 14, b.y + 34, 10.5f, C("#8f877b"), SANS);
    if (!g_block && !on && clicked(b)) { audio::crispClick(); g_optCat = i; g_capture = -1; }
  }
  OptCtx o{r.x + SW + 40, r.y + 80, r.w - SW - 80, ""};
  text(CN[g_optCat], o.x, o.y + 8, 20, C("#f2c35b"));
  rect({o.x, o.y + 26, 46, 2}, C("#d9a441"), 1);
  o.y += 40;
  auto dirty = [] { g_settingsDirty = true; };
  if (g_optCat == 0) {
    if (optSwitch(o, "Fullscreen", platform::isFullscreen(), "Fill the whole screen. F11 does the same at any time.")) platform::toggleFullscreen();
    if (optSwitch(o, "VSync", st.vsync, "Match the frame rate to the monitor. Removes tearing; can add a little input delay.")) { platform::setVsync(!st.vsync); dirty(); }
    if (optSlider(o, "Field of view", st.fov, 60, 100, "%.0f", 1, "How wide the view is. Wider shows more but makes distant things smaller.")) dirty();
    if (optSlider(o, "Interface size", st.uiScale, 0.8f, 1.4f, "%.2f", 1, "Scales every menu and the on-screen display.")) dirty();
    {  // v1.0.1: render resolution presets; above the window size the view is supersampled (sharper, costs more)
      static const int RR[8] = {0, 480, 600, 720, 900, 1080, 1440, 2160};
      int ri = 0; for (int k = 0; k < 8; k++) if (RR[k] == st.renderRes) ri = k;
      std::string lb = ri == 0 ? std::string("Native (slider)") : std::to_string(RR[ri]) + "p";
      if (int d = optChoice(o, "Render resolution", lb, "Draw the 3D view at this height and scale it to the window. 480p-900p: faster. Above your screen: supersampled, sharper but slower. Native uses the slider below.")) { st.renderRes = RR[(ri + d + 8) % 8]; dirty(); }
    }
    if (optSlider(o, st.adaptiveQuality ? "Resolution scale (upper limit)" : "Resolution scale", st.renderScale, 0.5f, 1.0f, "%.0f%%", 100, "Render the 3D view below screen resolution for speed. With dynamic resolution on, this is the ceiling.")) dirty();
    if (optSwitch(o, "Edge-aware upscaling", st.edgeUpscale, "Below 100% resolution scale, rebuild edges sharply (FSR 1 style) instead of a plain blur. ~0.3-0.6 ms.")) { st.edgeUpscale = !st.edgeUpscale; dirty(); }
    {
      int mi = st.msaa >= 4 ? 3 : st.msaa >= 2 ? 2 : st.fxaa ? 1 : 0;
      const char* MSN[4] = {"Off", "FXAA", "MSAA 2x", "MSAA 4x"};
      if (int d = optChoice(o, "Anti-aliasing", MSN[mi], "Smooths jagged edges. FXAA is nearly free; MSAA is sharper, costs more, and needs a restart.")) {
        int nm = (mi + d + 4) % 4;
        st.fxaa = nm == 1; st.msaa = nm == 2 ? 2 : nm == 3 ? 4 : 0; dirty();
      }
    }
    {
      const int FL[8] = {30, 40, 45, 60, 90, 120, 144, 0};
      int fi = 3;
      for (int i = 0; i < 8; i++) if (FL[i] == st.fpsLimit) fi = i;
      char lb[16];
      std::snprintf(lb, sizeof lb, FL[fi] ? "%d fps" : "Unlimited", FL[fi]);
      if (int d = optChoice(o, "Frame rate limit", lb, "Caps the frame rate. A lower cap keeps the graphics card cooler and quieter.")) { st.fpsLimit = FL[(fi + d + 8) % 8]; dirty(); }
    }
  } else if (g_optCat == 1) {
    {
      const char* PN[3] = {"Low", "Medium", "High"};
      int cur = (st.drawDistance <= 1.55f && st.shadowSize <= 1024) ? 0 : (st.drawDistance > 1.55f && st.drawDistance <= 2.05f && st.shadowSize == 1536) ? 1 : (st.drawDistance >= 2.95f && st.shadowSize >= 2048) ? 2 : -1;
      optRowBg(o, "Quality preset", "Sets draw distance, shadows, grass and anti-aliasing together. Tuned for entry-level to mid-range cards.");
      for (int i = 0; i < 3; i++) {
        if (button({o.x + o.w - (3 - i) * 84.0f + 4, o.y + 7, 80, 26}, PN[i], cur == i ? ST_ACTIVE : ST_STONE, 11.5f, nullptr, SANS)) {
          static const float DD[3] = {1.5f, 2.0f, 3.0f}, GR[3] = {26, 32, 36};
          static const int SHS[3] = {1024, 1536, 2048}, MS[3] = {0, 0, 2}, FPS[3] = {45, 60, 60};
          st.drawDistance = DD[i]; st.shadowSize = SHS[i]; st.msaa = MS[i]; st.fxaa = true; st.grassRadius = GR[i]; st.fpsLimit = FPS[i];
          // v0.9.93: Low really drops the costly extras (vegetation density untouched): no volumetric light or fog,
          // no water reflections, no ambient occlusion, and the leaf pre-pass forced on
          if (i == 0) { st.volumetric = false; st.volFog = false; st.waterRefl = false; st.ssao = false; st.leafPrepass = 1; st.surfaceFx = 0; st.adaptiveDetail = true; }
          else if (i == 1) { st.volFog = false; st.ssao = false; st.leafPrepass = 2; st.surfaceFx = 1; }
          else st.surfaceFx = 2;
          dirty();
          actions::notify(std::string(PN[i]) + " quality preset applied. Anti-aliasing changes take effect after a restart.");
        }
      }
      o.y += 41;
    }
    if (optSlider(o, st.fullMap ? "Draw distance (full map is on)" : "Draw distance", st.drawDistance, 1.0f, 3.0f, "%.1fx", 1, "How far grass, rocks, trees and villagers are drawn in full detail.")) dirty();
    {
      const int SH[3] = {1024, 1536, 2048};
      const char* SHN[3] = {"Low", "Medium", "High"};
      int si = st.shadowSize >= 2048 ? 2 : st.shadowSize >= 1536 ? 1 : 0;
      if (int d = optChoice(o, "Shadow quality", SHN[si], "Sharpness of sun shadows near you.")) { st.shadowSize = SH[(si + d + 3) % 3]; dirty(); }
    }
    {
      const char* SFN[3] = {"Low", "Medium", "High"};
      int sf = std::max(0, std::min(2, st.surfaceFx));
      if (int d = optChoice(o, "Surface detail", SFN[sf], "3D relief on the ground and rocks (pebbles, gravel, cracks). Low turns it off: about 1-3 ms faster on entry-level cards.")) { st.surfaceFx = (sf + d + 3) % 3; dirty(); }
    }
    if (optSwitch(o, "Volumetric light", st.volumetric, "Sun beams through the trees, the mist and over ridges, strongest at dawn and dusk. About 1 ms on entry-level cards.")) { st.volumetric = !st.volumetric; dirty(); }
    if (optSwitch(o, "Water reflections", st.waterRefl, "Lakes and rivers mirror the trees, banks, houses and sky. About 1 ms while water is on screen.")) { st.waterRefl = !st.waterRefl; dirty(); }
    if (optSwitch(o, "Volumetric fog", st.volFog, "Drifting ground fog that catches the sun, lanterns and campfires, thickest in the morning and in rain. About 0.4 ms.")) { st.volFog = !st.volFog; dirty(); }
    if (optSwitch(o, "Ambient occlusion", st.ssao, "Soft contact shading in corners and under objects.")) { st.ssao = !st.ssao; dirty(); }
    if (optSwitch(o, "Temporal upscaling", st.temporalUpscale, "Renders fewer pixels and rebuilds the image over several frames. Faster and smoother edges, slightly softer picture.")) { st.temporalUpscale = !st.temporalUpscale; dirty(); }
    if (optSwitch(o, "Render the full map", st.fullMap, "Draws the whole valley at once. For high-end graphics cards only.")) { st.fullMap = !st.fullMap; dirty(); }
    {
      const char* PN[3] = {"Off", "On", "Auto"};
      int lp = std::max(0, std::min(2, st.leafPrepass));
      if (int d = optChoice(o, "Leaf pre-pass", PN[lp], "A speed-up for dense foliage. Turn it off if leaves show speckles on your graphics card.")) { st.leafPrepass = (lp + d + 3) % 3; dirty(); }
    }
  } else if (g_optCat == 2) {
    if (optSwitch(o, "Dynamic resolution", st.adaptiveQuality, "Lowers the render resolution when the frame rate dips and restores it when there is headroom.")) { st.adaptiveQuality = !st.adaptiveQuality; dirty(); }
    if (optSwitch(o, "Dynamic detail", st.adaptiveDetail, "Thins distant undergrowth and pulls tree detail closer to hold the frame rate. Off keeps full detail at all times.")) { st.adaptiveDetail = !st.adaptiveDetail; if (!st.adaptiveDetail) st.detailScale = 1; dirty(); }
    {
      float tb = st.triBudget / 1000.0f;
      if (optSlider(o, "Forest triangle budget", tb, 0, 1500, st.triBudget ? "%.0fk" : "Off", 1, "The most forest geometry dynamic detail will allow per frame. 0 turns the limit off.")) { st.triBudget = (int)(std::round(tb / 50) * 50) * 1000; dirty(); }
    }
    if (optSwitch(o, "Eco mode", st.eco, "Keeps the graphics card at roughly half load: cooler and quieter, lower frame rate.")) { st.eco = !st.eco; dirty(); }
    optNote(o, "Press F3 in the game to show frame rate, CPU and GPU time, and what each part of the frame costs.");
  } else if (g_optCat == 3) {
    if (optSlider(o, "Music volume", st.musicVolume, 0, 1, "%.0f%%", 100, "Volume of the music.")) { audio::setMusicVolume(st.musicVolume); dirty(); }
    if (optSlider(o, "Effects volume", st.sfxVolume, 0, 1, "%.0f%%", 100, "Volume of the bow, animals, weather and the forest.")) { audio::setSfxVolume(st.sfxVolume); dirty(); }
  } else if (g_optCat == 4) {
    float sens = st.mouseSensitivity * 1000;
    if (optSlider(o, "Mouse sensitivity", sens, 0.5f, 6, "%.1f", 1, "How far the view turns for a given mouse movement.")) { st.mouseSensitivity = sens / 1000; dirty(); }
    o.y += 10;
    text("KEYS  ·  click one, then press the new key (Esc cancels)", o.x, o.y + 8, 10.5f, C("#b9a37a"), SANS);
    o.y += 22;
    if (g_capture >= 0) {
      int k = platform::takeLastRawKey();
      if (k == 256) g_capture = -1;                                   // Esc
      else if (k > 0 && !(k >= 290 && k <= 314)) {                    // not F1..F25 (fixed)
        platform::setBind(platform::BINDS[g_capture].key, k);
        g_capture = -1; audio::crispClick(); dirty();
      }
    }
    float cw2 = (o.w - 16) / 2;
    for (int i = 0; i < platform::BIND_COUNT; i++) {
      float kx = o.x + (i % 2) * (cw2 + 16), ky = o.y + (i / 2) * 31.0f;
      int act = platform::BINDS[i].key;
      bool cap = g_capture == i, changed = st.binds[act] && st.binds[act] != platform::BINDS[i].def;
      text(platform::BINDS[i].name, kx, ky + 13, 11.5f, C("#c9c2b5"), SANS);
      std::string kname = cap ? "press a key..." : platform::actionKeyName(act);
      Rect kr{kx + cw2 - 110, ky + 1, 110, 24};
      if (button(kr, kname.c_str(), cap ? ST_ACTIVE : changed ? ST_GHOSTON : ST_STONE, 11, nullptr, SANS)) { platform::takeLastRawKey(); g_capture = cap ? -1 : i; }
    }
    o.y += ((platform::BIND_COUNT + 1) / 2) * 31.0f + 8;
    if (button({o.x, o.y, 170, 30}, "Reset to defaults", ST_STONE, 12, nullptr, SANS)) { platform::resetBinds(); g_capture = -1; dirty(); actions::notify("Controls reset to defaults."); }
    text("Fixed: Esc pause, F2 screenshot, F3 stats, F11 fullscreen, mouse to aim and shoot", o.x + 186, o.y + 15, 10.5f, C("#8f877b"), SANS);
  } else {
    if (optSwitch(o, "Show the HUD", st.hudOn, "Hide or show everything on screen at once. H does the same in the game.")) { st.hudOn = !st.hudOn; dirty(); }
    if (optSwitch(o, "Minimal HUD", st.minimalHud, "The top bar (clock, renown, stores) fades away while nothing in it changes, and comes back when it does, in the village or with a menu open.")) { st.minimalHud = !st.minimalHud; dirty(); }
    o.y += 8;
    text("ITEMS  ·  click to show or hide each one", o.x, o.y + 8, 10.5f, C("#b9a37a"), SANS);
    o.y += 24;
    float cw2 = (o.w - 16) / 2;
    for (int i = 0; i < HUD_ITEM_COUNT; i++) {
      float kx = o.x + (i % 2) * (cw2 + 16), ky = o.y + (i / 2) * 36.0f;
      bool on = !(st.hudHide & (1u << i));
      std::string lab = std::string(on ? "[x]  " : "[  ]  ") + HUD_ITEM_NAMES[i];
      if (button({kx, ky, cw2, 30}, lab.c_str(), on ? ST_GHOSTON : ST_STONE, 12, nullptr, SANS)) { st.hudHide ^= 1u << i; audio::crispClick(); dirty(); }
    }
    o.y += ((HUD_ITEM_COUNT + 1) / 2) * 36.0f + 6;
    if (button({o.x, o.y, 150, 30}, "Show all", ST_STONE, 12, nullptr, SANS)) { st.hudHide = 0; st.hudOn = true; dirty(); }
  }
  // footer: what the hovered setting does, and the way out
  float fy = r.y + r.h - FH;
  line(r.x + 1, fy, r.x + r.w - 1, fy, 1, C("#2e2924"));
  rect({r.x + 1, fy + 1, r.w - 2, FH - 2}, C("#0d0c0b", 0.6f), 0);
  std::string hint = o.hint.empty() ? "Save file: " + platform::saveDir() + "/save.json" : o.hint;
  paragraph(hint, r.x + 28, fy + 20, r.w - 28 - 220, 11.5f, o.hint.empty() ? C("#6f685e") : C("#c9c2b5"), SANS, 1.4f);
  if (button({r.x + r.w - 28 - 160, fy + 14, 160, 38}, "Save & Close", ST_AMBER, 14, "Esc")) {
    platform::saveSettings();
    g_settingsDirty = false;
    g_options = false;
  }
}

void drawMenu(float W, float H) {
  menuBackdrop(W, H, 0.45f);
  float x = std::max(48.0f, W * 0.08f), w = 360, y = H * 0.24f;
  text("PAUSED", x + 18, y, 40, C("#fbbf24"), SERIF, 0, 2);
  text(std::string(SEASON_NAMES[season.index]) + ", day " + std::to_string(season.dayOfSeason) + "  ·  " + formatClock(E.time).time + "  ·  " + std::to_string(A.score) + " renown", x + 18, y + 38, 12, C("#a8a29e"), SANS, 0, 1);
  y += 78;
  if (menuItem(x, y, w, "Resume", "", true)) A.menuOpen = false;
  y += 50;
  static double savedAt = -10;
  if (menuItem(x, y, w, "Save Game", now() - savedAt < 2.5 ? "Saved." : "Writes your village to disk")) {
    app::saveNow();
    savedAt = now();
    audio::confirmSelect();
  }
  y += 62;
  if (menuItem(x, y, w, "Options")) g_options = true;
  y += 50;
  if (menuItem(x, y, w, "How to Play")) A.howToOpen = true;
  y += 50;
  if (menuItem(x, y, w, std::string("Music: ") + (A.musicMuted ? "Off" : "On"))) A.musicMuted = !A.musicMuted;
  y += 50;
  if (menuItem(x, y, w, std::string("Sound: ") + (A.sfxMuted ? "Off" : "On"))) A.sfxMuted = audio::toggleSfxMute();
  y += 62;
  if (menuItem(x, y, w, "Quit to Title", "Saves first")) { app::quitToTitle(); g_titlePage = 0; }
  y += 62;
  if (menuItem(x, y, w, "Exit Game", "Saves and closes")) { app::saveNow(); platform::requestClose(); }
}

void drawTitle(float W, float H) {
  menuBackdrop(W, H, 0.35f);
  static std::string summary, slotSum[3];
  static int latest = 0;
  static double summaryAt = -10;
  if (now() - summaryAt > 2) {
    summaryAt = now();
    latest = app::latestSlot();
    for (int k = 0; k < 3; k++) if (!app::readSaveSummary(slotSum[k], k)) slotSum[k].clear();
    summary = slotSum[latest];
  }
  bool hasSave = !summary.empty();
  float x = std::max(48.0f, W * 0.08f), w = 380, y = H * 0.2f;
  text(HW_VERSION_FULL, 16, H - 16, 10, C("#a8a29e", 0.7f), SANS);  // build id for bug reports
  text("Map: Supin valley, Uttarakhand. Data: \xC2\xA9 OpenStreetMap contributors (ODbL), ESA WorldCover 2021 (CC BY 4.0), Copernicus DEM GLO-30", 16, H - 30, 10, C("#a8a29e", 0.7f), SANS);   // v1.3.30 required attribution
  text("HIMALAYAN", x + 18, y, 54, C("#fbbf24"), SERIF, 0, 2.5f);
  text("WILDS", x + 18, y + 54, 54, C("#fef3c7"), SERIF, 0, 2.5f);
  y += 110;
  if (g_titlePage == 0) {
    paragraph("Hunt, gather, recruit four specialists and grow a struggling camp into a thriving Kath-Kuni village.", x + 18, y, w, 12, C("#d6d3d1"), SANS, 1.4f);
    y += 56;
    if (menuItem(x, y, w, "Continue", hasSave ? "Slot " + std::to_string(latest + 1) + " · " + summary : "No saved village yet", hasSave, hasSave)) { audio::confirmSelect(); app::g_pendingContinue = latest; return; }
    y += 66;
    if (menuItem(x, y, w, "Save Slots", "Load a village or start a new one in any of 3 slots", !hasSave)) g_titlePage = 2;
    y += 66;
    if (menuItem(x, y, w, "Options")) g_options = true;
    y += 54;
    if (menuItem(x, y, w, "How to Play")) A.howToOpen = true;
    y += 54;
    if (menuItem(x, y, w, "Exit")) platform::requestClose();
    return;
  }
  if (g_titlePage == 2) {
    text("SAVE SLOTS", x + 18, y + 4, 12, C("#a8a29e"), SANS, 0, 1);
    y += 28;
    for (int k = 0; k < 3; k++) {
      bool has = !slotSum[k].empty();
      std::string lab = "Slot " + std::to_string(k + 1) + (has ? "" : " · empty");
      if (menuItem(x, y, w, lab, has ? slotSum[k] : "Start a new village here", has)) {
        audio::confirmSelect();
        if (has) { app::g_pendingContinue = k; g_titlePage = 0; return; }
        A.saveSlot = k;
        g_titlePage = 1;
        return;
      }
      if (has && button({x + w + 12, y + 6, 120, 40}, "New here", ST_STONE, 12)) { A.saveSlot = k; g_titlePage = 1; return; }
      y += 66;
    }
    if (button({x + 18, y + 8, 120, 42}, "Back", ST_STONE, 14)) g_titlePage = 0;
    return;
  }
  text("CHOOSE A STARTING SEASON", x + 18, y + 4, 12, C("#a8a29e"), SANS, 0, 1);
  y += 24;
  float cw = std::min(170.0f, (W - x - 60) / 4 - 10);
  for (int i = 0; i < 4; i++) {
    Rect b{x + 18 + i * (cw + 10), y, cw, 190};
    bool on = A.startSeason == i, hot = hovered(b);
    rect(b, C("#0c0a09", on ? 0.75f : hot ? 0.6f : 0.45f), 6);
    border(b, on ? C("#f59e0b") : C("#57534e", 0.6f), on ? 2 : 1, 6);
    seasonGlyph(i, b.x + cw / 2, b.y + 44, 22);
    text(SEASON_NAMES[i], b.x + cw / 2, b.y + 92, 17, on ? C("#fbbf24") : C("#e7e5e4"), SERIF, 1);
    paragraph(SEASON_NOTES[i], b.x + 12, b.y + 116, cw - 24, 10.5f, C("#a8a29e"), SANS, 1.35f, 1);
    if (clicked(b)) { A.startSeason = i; audio::crispClick(); }
  }
  y += 214;
  if (button({x + 18, y, 200, 46}, "BEGIN", ST_AMBER, 16)) { g_titlePage = 0; app::newGame(); return; }
  text("Saves to slot " + std::to_string(A.saveSlot + 1) + (slotSum[A.saveSlot].empty() ? "" : " (replaces the village there)"), x + 370, y + 23, 11, C("#a8a29e"), SANS);
  if (button({x + 230, y, 120, 46}, "Back", ST_STONE, 14)) g_titlePage = 0;
}

void drawVictory(float W, float H) {
  backdrop(W, H, 0.6f);
  Rect r = modal(W, H, 520, 250, "#f59e0b");
  text("MOUNTAIN HAVEN RESTORED", r.x + r.w / 2, r.y + 56, 26, C("#fbbf24"), SERIF, 1);
  paragraph("All 8 chapters complete! Final renown: " + std::to_string(A.score) + ". Keep exploring the valley.", r.x + 32, r.y + 96, r.w - 64, 13, C("#e7e5e4"), SANS, 1.4f, 1);
  if (button({r.x + 32, r.y + r.h - 32 - 48, r.w - 64, 48}, "CONTINUE", ST_AMBER, 16)) A.status = Status::Playing;
}

std::string g_passGpu, g_passCpu;
void drawStats(float W) {
  char b[256];
  std::snprintf(b, sizeof b, "v" HW_VERSION "  |  %.0f fps  %.1f ms  |  CPU %.1f ms  GPU %.1f ms  |  scale %.0f%%  detail %.0f%%  budget %d  |  %d draws  %dk tris  |  RAM %.0f MB  %s %.0f MB", g_fs.fps, g_fs.ms, g_fs.cpuMs, g_fs.gpuMs, g_fs.renderScale * 100, forest::detailLevel() * 100, (g_budgetShadowCap < (1 << 30) ? 1 : 0) + (g_budgetLeafThin > 0.3f ? 1 : 0) + (g_budgetLeafThin > 0.5f ? 1 : 0) + (g_budgetLeafThin > 0.65f ? 1 : 0), g_fs.drawCalls, g_fs.tris / 1000, g_fs.ramMB, g_fs.vramExact == 1 ? "VRAM" : g_fs.vramExact == 2 ? "VRAM (all apps)" : "VRAM (est.)", g_fs.gpuMB);
  char r[200];
  { const Vec3& P = E.player.pos; std::snprintf(r, sizeof r, "X %.1f  Y %.1f  Z %.1f   |   %s", P.x, P.y, P.z, (const char*)glGetString(GL_RENDERER)); }
  float w = textWidth(b, 11, SANS) + 16;
  rect({W - w - 8, 60, w, 22}, C("#000000", 0.6f), 6);
  text(b, W - w, 71, 11, C("#a7f3d0"), SANS);
  float rw = textWidth(r, 11, SANS) + 16;
  rect({W - rw - 8, 84, rw, 20}, C("#000000", 0.6f), 6);
  text(r, W - rw, 94, 11, C("#fde68a"), SANS);
  float y = 108;
  for (const std::string* t : {&g_passGpu, &g_passCpu}) {
    if (t->empty()) continue;
    float tw = textWidth(*t, 11, SANS) + 16;
    rect({W - tw - 8, y, tw, 20}, C("#000000", 0.6f), 6);
    text(*t, W - tw, y + 10, 11, C("#bae6fd"), SANS);
    y += 24;
  }
}

}  // namespace

namespace screens {

void init() {}

void toggleStats() { g_stats = !g_stats; }
bool statsVisible() { return g_stats; }
void setPassText(const std::string& g, const std::string& c) { g_passGpu = g; g_passCpu = c; }
bool optionsOpen() { return g_options; }
void openOptions(bool on) { g_options = on; }
void openMarket() { A.tab = Tab::Inventory; g_invSection = 2; }
void setTitlePage(int p) { g_titlePage = p; }
bool takeSettingsChanged() { bool d = g_settingsDirty; g_settingsDirty = false; return d; }
void setStats(const FrameStats& s) { g_fs = s; }

bool escape() {
  if (g_capture >= 0) { g_capture = -1; return true; }
  if (A.howToOpen) { A.howToOpen = false; return true; }
  if (g_options) { platform::saveSettings(); g_options = false; return true; }
  if (A.status == Status::Start && g_titlePage) { g_titlePage = 0; return true; }
  if (A.dialogue >= 0) { A.dialogue = -1; return true; }
  if (A.boardOpen) { A.boardOpen = false; return true; }
  if (A.tab != Tab::None) { A.tab = Tab::None; return true; }
  if (A.menuOpen) { A.menuOpen = false; return true; }
  if (A.status == Status::Playing && !E.world.placing.empty()) { actions::cancelPlacement(); return true; }
  if (A.status == Status::Playing) { A.menuOpen = true; return true; }
  return false;
}

// ---------------------------------------------------------------- notice board
static void drawBoard(float W, float H) {
  backdrop(W, H, 0.55f);
  const auto& bs = extras::bounties();
  float mh = 150 + std::max(1, (int)bs.size()) * 74;
  Rect r = modal(W, H, 640, mh, "#92400e");
  text("NOTICE BOARD", r.x + 28, r.y + 38, 22, C("#fbbf24"));
  text("New tasks every morning · take any you like, then come back here to turn them in", r.x + 28, r.y + 62, 11, C("#a8a29e"), SANS);
  if (bs.empty()) text("Every notice has been taken care of today. New ones go up at dawn.", r.x + 28, r.y + 104, 12, C("#d6d3d1"), SANS);
  for (size_t i = 0; i < bs.size(); i++) {
    const auto& b = bs[i];
    Rect c{r.x + 24, r.y + 84 + i * 74, r.w - 48, 64};
    rect(c, C("#f5f0e1", b.accepted ? 0.14f : 0.09f), 8);
    border(c, b.accepted ? C("#f59e0b", 0.7f) : C("#57534e", 0.7f), 1, 8);
    bool ready = b.kind == 0 ? invCount(b.item) >= b.need : b.have >= b.need;
    std::string prog = b.kind == 0 ? "You have " + std::to_string(std::min(invCount(b.item), 999)) + "/" + std::to_string(b.need)
                                   : (b.accepted ? "Hunted " + std::to_string(b.have) + "/" + std::to_string(b.need) : "Hunts count once you take the task");
    text(b.text, c.x + 14, c.y + 20, 14, C("#fde68a"));
    text("Reward: " + std::to_string(b.renown) + " renown + " + costText(b.bonus) + "   ·   " + prog, c.x + 14, c.y + 44, 10.5f, ready && b.accepted ? C("#6ee7b7") : C("#a8a29e"), SANS);
    Rect br{c.x + c.w - 128, c.y + 16, 114, 32};
    if (!b.accepted) { if (button(br, "Take task", ST_AMBER, 12)) extras::accept((int)i); }
    else if (button(br, ready ? "Turn in" : "In progress", ready ? ST_AMBER : ST_OFF, 12)) { if (ready) { extras::deliver((int)i); return; } }
  }
  if (button({r.x + r.w - 28 - 120, r.y + r.h - 28 - 40, 120, 40}, "Close", ST_STONE, 13)) A.boardOpen = false;
}

static bool g_photoWas = false;
static void drawInner(float dt, bool cursorFree);
void draw(float dt, bool cursorFree) {
  drawInner(dt, cursorFree);
  if (float f = extras::sleepFade()) {  // sleeping: fade to black and back
    rect({0, 0, width(), height()}, C("#000000", f), 0);
    if (f > 0.6f) text("Zzz", width() / 2, height() / 2, 28, C("#fde68a", (f - 0.6f) * 2.5f), SERIF, 1);
  }
}
static void drawInner(float, bool cursorFree) {
  float W = width(), H = height();
  if (E.photo && A.status == Status::Playing) {
    // photo mode: no HUD, just a fading key reminder
    static double since = -1;
    if (!g_photoWas) since = now();
    g_photoWas = true;
    float a = clampf(1.5f - (float)(now() - since) / 3.0f, 0, 1);
    if (a > 0) textShadowed("PHOTO MODE   WASD fly · Q/E down/up · Shift fast · Left/Right time of day · Up/Down zoom · F2 screenshot · P exit", W / 2, H - 30, 12, C("#fde68a", a), SANS, 1);
    return;
  }
  g_photoWas = false;
  g_block = !cursorFree;
  bool playing = A.status == Status::Playing;
  bool cut = E.cutscene.dur > 0;
  drawCutscene(W, H);
  bool modalOpen = A.tab != Tab::None || A.dialogue >= 0 || A.boardOpen || A.menuOpen || A.howToOpen || A.status != Status::Playing;
  setTextShadow(0.09f);
  if (playing && !cut && !modalOpen) drawHud(W, H);
  else E.events.clear();
  if (playing && !cut) {
    bool b = g_block;
    g_block = b || modalOpen;
    {
      // v1.3.34 minimal HUD: the top bar (clock, renown, stores, tabs) shows when something in it changes, while a
      // menu is open, or near the village centre; otherwise it fades out after a few seconds
      static float shown = 8.0f, alpha = 1.0f;
      static long long lastSig = -1;
      long long sig = A.score * 31 + A.population;
      for (auto& kv : A.inv) sig = sig * 1000003 + kv.second;
      static double lastT = now();
      float dt = (float)std::min(0.1, now() - lastT); lastT = now();
      bool want = modalOpen || !g_settings.minimalHud || std::hypot(E.player.pos.x, E.player.pos.z) < 40.0f;
      if (sig != lastSig) { lastSig = sig; shown = 6.0f; }
      shown -= dt;
      float tgt = (want || shown > 0) ? 1.0f : 0.0f;
      alpha += (tgt - alpha) * std::min(1.0f, dt * (tgt > alpha ? 8.0f : 2.0f));
      if (alpha > 0.01f) {
        size_t mk = ui::vertMark();
        float b = ui::scale(); ui::setScale(b * TOPBAR_K); drawTopBar(W / TOPBAR_K); ui::setScale(b);
        if (alpha < 0.99f) ui::fadeFrom(mk, alpha);
      }
    }
    if (!modalOpen) drawNotification(W);
    if (!modalOpen && E.world.placing.empty()) if (const char* h = tutorial::hint()) {
      // tutorial hint: one short line above the health bar
      float maxW = std::min(W - 80, 620.0f);
      auto ls = wrap(h, 13, maxW, SANS);
      float tw = 0;
      for (auto& l : ls) tw = std::max(tw, textWidth(l, 13, SANS));
      tw += 40;
      float bh = 14 + ls.size() * 18;
      Rect r{(W - tw) / 2, H - 116 - bh, tw, bh};
      rect(r, C("#0c0a09", 0.62f), 8);
      border(r, C("#f59e0b", 0.55f), 1, 8);
      for (size_t i = 0; i < ls.size(); i++) text(ls[i], W / 2, r.y + 16 + i * 18, 13, C("#fde68a"), SANS, 1);
    }
    setTextShadow(0);
    drawPlacement(W, H);
    g_block = b;
  }
  setTextShadow(0);
  if (playing) {
    bool b = g_block;
    g_block = b || A.menuOpen || A.howToOpen || g_options;
    if (A.dialogue >= 0) drawDialogue(W, H);
    if (A.boardOpen) drawBoard(W, H);
    drawTabs(W, H);
    g_block = b;
    if (A.menuOpen) {
      g_block = b || A.howToOpen || g_options;
      drawMenu(W, H);
      g_block = b;
    }
  }
  if (A.status == Status::Start) {
    bool b = g_block;
    g_block = b || A.howToOpen || g_options;
    drawTitle(W, H);
    g_block = b;
  }
  if (A.status == Status::Victory) drawVictory(W, H);
  if (g_options && !A.howToOpen) drawOptions(W, H);
  if (A.howToOpen) drawHowTo(W, H);
  if (g_stats) drawStats(W);
}

void prebuildMap() { buildMap(); }
bool capturingKey() { return g_capture >= 0; }
void setOptCat(int c) { g_optCat = c; g_capture = -1; }
void shutdown() { g_mapTex.destroy(); g_mapTexWinter.destroy(); g_mapTexAutumn.destroy(); }

}  // namespace screens

const char* HUD_ITEM_NAMES[HUD_ITEM_COUNT] = {"Clock & season", "Renown & population", "Arrows", "Resources", "Objective", "Menu buttons", "Compass",
                                              "Minimap", "Crosshair", "Health bar", "Prompts", "Notifications", "World markers", "Damage popups"};
