// SPDX-License-Identifier: AGPL-3.0-only
#include "render/partmodels.h"

#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>

#include "core/task.h"
#include "engine/gltf.h"
#include "platform/plat.h"
#include "render/vehiclestream.h"

namespace fs::partmodel {

namespace {

struct Slot {
  bool asked = false;
  bool failed = false;
  std::shared_ptr<gltf::HierarchyModel> model;
  gltf::BuiltHierarchy built;
};

std::map<std::string, Slot>& slots() {
  static std::map<std::string, Slot> s;
  return s;
}

uint64_t& versionRef() {
  static uint64_t v = 1;
  return v;
}

bool take(Slot& slot, const Bytes& bytes) {
  auto model = std::make_shared<gltf::HierarchyModel>();
  if (!gltf::isGlb(bytes) || !gltf::parseGlbHierarchy(bytes, *model) || !model->triangles) return false;
  slot.model = model;
  slot.built = gltf::buildHierarchy(*model, vehicleMaterialMaker(model));
  return slot.built.root != nullptr;
}

#ifndef __EMSCRIPTEN__
bool readFile(const std::string& path, Bytes& out) {
  std::ifstream in(path, std::ios::binary | std::ios::ate);
  if (!in.is_open()) return false;
  const std::streamsize sz = in.tellg();
  if (sz <= 0 || sz > 16 * 1024 * 1024) return false;
  in.seekg(0, std::ios::beg);
  out.resize(static_cast<size_t>(sz));
  return static_cast<bool>(in.read(reinterpret_cast<char*>(out.data()), sz));
}
#endif

Task<void> load(std::string file) {
#ifndef __EMSCRIPTEN__
  // (a computer: the game's own game_assets beside the program, as the other bundled models)
  std::vector<std::string> dirs;
  if (const char* env = std::getenv("FS_EXPERIMENTAL_ASSETS"); env && *env) dirs.emplace_back(env);
  dirs.insert(dirs.end(), {"web/game_assets", "game_assets"});
  for (const std::string& dir : dirs) {
    Bytes bytes;
    if (readFile(dir + "/" + file, bytes) && take(slots()[file], bytes)) {
      versionRef()++;
      co_return;
    }
  }
#endif
  const plat::Response res = co_await plat::within(plat::fetch(plat::locationBase() + "game_assets/" + file), 20000);
  Slot& slot = slots()[file];
  if (!res.ok() || !take(slot, res.body)) slot.failed = true;
  versionRef()++;
}

}  // namespace

uint64_t version() { return versionRef(); }

bool failed(const std::string& file) {
  const auto it = slots().find(file);
  return it != slots().end() && it->second.failed;
}

ObjectPtr instance(const std::string& file, bool cloneMaterials) {
  if (file.empty()) return nullptr;
  Slot& slot = slots()[file];
  if (!slot.asked) {
    slot.asked = true;
    load(file).detach();
  }
  if (!slot.built.root) return nullptr;
  gltf::BuiltHierarchy copy = gltf::cloneHierarchy(slot.built);
  if (cloneMaterials && copy.root) {
    copy.root->traverse([](Object3D& o) {
      if (o.type != ObjectType::Mesh) return;
      auto& m = static_cast<Mesh&>(o);
      if (m.material) m.material = m.material->clone();
    });
  }
  return copy.root;
}

}  // namespace fs::partmodel
