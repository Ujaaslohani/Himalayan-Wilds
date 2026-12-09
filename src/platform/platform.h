#pragma once
#include <string>
#include <vector>
#include <cstdint>

struct Settings {
  int width = 1600;
  int height = 900;
  bool fullscreen = false;
  bool vsync = true;
  int msaa = 0;
  bool fxaa = true;
  bool edgeUpscale = true;  // edge-adaptive (FSR1-style) upscaling when the 3D view renders below screen resolution
  bool ssao = false;  // screen-space contact shadows: off by default (baked AO now covers trees, rocks, buildings and the forest floor)
  int shadowSize = 1536;  // medium
  float mouseSensitivity = 0.0024f;
  float playerSpeed = 4.8f;
  float sprintMultiplier = 1.75f;
  float fov = 75.0f;
  float gravity = -18.0f;
  float musicVolume = 0.22f;
  float sfxVolume = 0.6f;
  float grassRadius = 36.0f;
  float grassAuto = 1.0f;
  int weather = 0;  // 0 auto (showers come and go), 1 always rain, 2 never rain  // runtime grass detail trimmed by per-system auto detail
  float undergrowthRadius = 60.0f;
  float treeRadius = 110.0f;
  float rockRadius = 110.0f;
  int textureSize = 1024;
  bool adaptiveQuality = true;
  bool adaptiveDetail = true;
  float detailScale = 1.0f;
  int triBudget = 300000;
  float uiScale = 1.0f;
  float renderScale = 1.0f;
  int renderRes = 0;         // v1.0.1: render resolution preset (height in pixels); 0 = native, use renderScale
  float drawDistance = 3.0f;
  bool fullMap = false;
  int fpsLimit = 60;
  int menuFps = 30;
  int surfaceFx = 2;         // v1.3.5: surface detail. 0 low (no parallax relief), 1 medium (relief only within ~5 m), 2 high (~10 m)
  int leafPrepass = 2;       // leaf depth pre-pass: 0 off, 1 on, 2 auto (timed on this GPU, the faster wins)
  bool eco = false;  // Eco: automatic quality keeps the GPU at most ~half busy (cooler, quieter laptop)
  bool temporalUpscale = false;  // off by default: sharper; the player found it soft  // render low-res with sub-pixel jitter and rebuild detail from previous frames
  bool volumetric = false;
  bool volFog = false;
  bool waterRefl = true;     // screen-space reflections on lakes and rivers (~0.8-1.2 ms when water is on screen)       // volumetric fog: drifting ground fog that catches sun and firelight; off by default   // volumetric light: full god rays (quarter-res, 48 samples) also in open ground; off by default
  bool hudOn = true;          // H: hide / show the whole HUD
  bool minimalHud = true;     // v1.3.34: the top bar fades while nothing in it changes
  uint32_t hudHide = 0;       // per-element hide bits (HudItem)
  int binds[64] = {};         // physical key (GLFW code) for each rebindable action; 0 = default
  float drawDist() const { return fullMap ? 8.0f : drawDistance; }
};

extern Settings g_settings;
// v1.3.18: GPU time budget (main.cpp): runtime-only limits, never written to config.ini
inline int g_budgetShadowCap = 1 << 30;   // shadow map size cap while the GPU is over budget
inline float g_budgetLeafThin = 0.0f;    // extra leaf-card thinning (0 none .. 0.6) while over budget
inline float g_budgetGrassNear = 8.0f;   // v1.3.21: where the dense near grass hands over to the mid clumps (8 m, 5 m on budget)
inline float g_budgetImpK = 1.0f;        // v1.3.20: tree picture distance factor (1 .. 0.65) while over budget
inline int effShadowSize() { return g_settings.shadowSize < g_budgetShadowCap ? g_settings.shadowSize : g_budgetShadowCap; }

// HUD pieces the player can hide one by one (Options > HUD)
enum HudItem { HUD_CLOCK, HUD_RENOWN, HUD_ARROWS, HUD_RESOURCES, HUD_OBJECTIVE, HUD_BUTTONS, HUD_COMPASS, HUD_MINIMAP,
               HUD_CROSSHAIR, HUD_HEALTH, HUD_PROMPTS, HUD_NOTES, HUD_MARKERS, HUD_POPUPS, HUD_ITEM_COUNT };
extern const char* HUD_ITEM_NAMES[HUD_ITEM_COUNT];
inline bool hudShows(int item) { return g_settings.hudOn && !(g_settings.hudHide & (1u << item)); }

enum Key {
  K_W, K_A, K_S, K_D, K_Q, K_E, K_R, K_F, K_C, K_J, K_B, K_M, K_I, K_TAB, K_SPACE, K_SHIFT, K_CTRL,
  K_ESC, K_ENTER, K_UP, K_DOWN, K_LEFT, K_RIGHT, K_1, K_2, K_3, K_4, K_5, K_6, K_F2, K_F3, K_F4, K_F11, K_P, K_L, K_K, K_H, K_COUNT
};

struct Input {
  bool down[K_COUNT] = {};
  bool pressed[K_COUNT] = {};
  bool mouseDown[3] = {};
  bool mousePressed[3] = {};
  bool mouseReleased[3] = {};
  float mx = 0, my = 0;
  float dx = 0, dy = 0;
  float wheel = 0;
  bool captured = false;
  bool focusLost = false;
};

namespace platform {
// rebindable controls: action keys (enum Key) -> physical key
struct BindDef { int key; const char* name; int def; };
extern const BindDef BINDS[];
extern const int BIND_COUNT;
int boundKey(int action);                 // physical key for an action
std::string keyName(int physical);        // "W", "Space", "Left Shift"...
std::string actionKeyName(int action);    // name of the key bound to an action
void setBind(int action, int physical);   // swaps with any action already on that key
void resetBinds();
int takeLastRawKey();                     // last physical key pressed (for 'press a key'), -1 none
bool init(int argc, char** argv);
void shutdown();
bool shouldClose();
void requestClose();
void pollEvents();
// set during loading: long load steps call loadPump() so the window keeps answering the OS (no 'Not Responding')
extern void (*loadPump)();
inline void pumpLoad() { if (loadPump) loadPump(); }
void swap();
int width();
int height();
double time();
float pixelRatio();
bool focused();
bool minimized();
void* glProc(const char* name);
int refreshRate();
void setCapture(bool on);
Input& input();
void clearFrameInput();
void toggleFullscreen();
bool isFullscreen();
void setVsync(bool on);
void setSwapInterval(int n);   // 1 = every refresh, 2 = every other (an exact 30 fps on a 60 Hz screen)
bool saveSettings();
std::string assetPath(const std::string& rel);
std::string findAsset(const std::string& name);
std::string saveDir();
bool readFile(const std::string& path, std::vector<uint8_t>& out);
bool writeFile(const std::string& path, const std::string& data);
bool fileExists(const std::string& path);
std::vector<std::string> listFiles(const std::string& dir, const std::string& ext);
void loadSettings();
const std::vector<std::string>& args();
bool hasArg(const std::string& a);
std::string argValue(const std::string& a, const std::string& def = "");
}  // namespace platform
