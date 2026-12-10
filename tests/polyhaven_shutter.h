// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Issue #10: Poly Haven's "Rollershutter Window 01" – a metal – imported the game's way (`polyImportSet`), with
 * Poly Haven's API and download servers answered from tests/fixtures/polyhaven (the answers recorded, the model's own
 * .gltf and .bin, its pictures made 64 × 64 – no test reaches polyhaven.com), and kept in the device's library.
 * (tests/polyhaven_metal_test.cpp, tests/game_metal_realmap_test.cpp)
 */
#pragma once

#include <cassert>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <string>

#include "editor/tools/polyhaven.h"
#include "engine/gltf.h"
#include "patch/assets.h"
#include "platform/json.h"
#include "platform/native/native.h"

namespace fs::shutter {

inline const std::string SLUG = "rollershutter_window_01";

inline Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

/** Poly Haven's API and download servers, answered from the fixtures (anything else: 404) */
inline void network() {
  static auto* served = new std::map<std::string, Bytes>();
  static auto* lock = new std::mutex();
  const std::string F = "tests/fixtures/polyhaven/", api = "https://api.polyhaven.com";
  (*served)[api + "/info/" + SLUG] = read(F + "info_" + SLUG + ".json");
  const Bytes files = read(F + "files_" + SLUG + ".json");
  (*served)[api + "/files/" + SLUG] = files;
  Json doc;
  const bool ok = Json::parse(std::string(files.begin(), files.end()), doc);
  assert(ok && "a fixture that is JSON");
  (void)ok;
  const Json& g = doc.at("gltf").at("1k").at("gltf");
  (*served)[g.at("url").asStr()] = read(F + SLUG + "/" + SLUG + "_1k.gltf");
  // (the files the .gltf names, under their recorded addresses)
  for (const auto& [uri, f] : g.at("include").object) (*served)[f.at("url").asStr()] = read(F + SLUG + "/" + uri);
  plat::native::useNetwork(true);
  plat::native::setNetwork([](const plat::Request& q) {
    plat::Response r;
    std::lock_guard<std::mutex> hold(*lock);
    const auto it = served->find(q.url);
    r.status = it == served->end() ? 404 : 200;
    if (it != served->end()) r.body = it->second;
    return r;
  });
}

struct Imported {
  ed::PolySet set;
  /** the asset kept in the library (null: not imported or not kept) */
  std::optional<patch::AssetMeta> kept;
};

/** imported (with its maps, at 1k) and kept */
inline Imported import() {
  network();
  ed::PolyOptions how;
  how.maps = true;
  how.res = "1k";
  Imported out;
  out.set = plat::native::wait(ed::polyImportSet(SLUG, "models", how));
  if (out.set.main.ok()) out.kept = patch::Assets::get().keep(out.set.main.meta, out.set.main.bytes, false);
  return out;
}

}  // namespace fs::shutter
