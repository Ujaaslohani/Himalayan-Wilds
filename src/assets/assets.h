#pragma once
#include "../gfx/gfx.h"
#include <string>
#include <vector>

enum class SeasonKind { None, Leaf, Pine, Plant, Grass, Flower, Bark, Rock, Ground, Build, Mush };

struct AssetMaterial {
  std::string name;
  const Texture* tex = nullptr;
  Color base{1, 1, 1};
  bool cutout = false;
  SeasonKind kind = SeasonKind::Plant;
};

struct AssetPart {
  Mesh mesh;
  Mesh lod;
  bool cardLod = false;   // leaf cards carry a centre + rank: one mesh serves every distance (the crown thins continuously)
  AssetMaterial mat;
  Mat4 local;
  bool identity = true;
};

struct Asset {
  std::string file;
  std::vector<AssetPart> parts;
  int tris = 0;
  Vec3 bmin{1e9f, 1e9f, 1e9f}, bmax{-1e9f, -1e9f, -1e9f};
  bool ok() const { return !parts.empty(); }
};

struct AssetRequest {
  std::string file;
  std::string layer;
  float colorFloor = -1;
};

namespace assets {
void dumpAll(const char* dir);   // HW_DUMPASSETS
void loadAll(const std::vector<AssetRequest>& reqs);
const Asset* get(const std::string& file);
std::vector<std::string> missing();
SeasonKind kindFor(const std::string& matName, const std::string& layer);
void shutdown();
void buildProcTrees();
std::vector<uint8_t> loadImageRGBA(const std::string& rel, int& w, int& h);
// v1.1.15: a Blender-made prop (tools/blender_*.py): HWM1 (AO byte, tinted by c from aoLo..aoHi) or HWM2 (UV + colour)
MeshData loadHwm(const std::string& rel, Color c, float aoLo, float aoHi);
std::vector<std::string> procTreeFiles();
std::vector<std::string> procOverrides();
}
