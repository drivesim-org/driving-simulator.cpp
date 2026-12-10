// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.13 (lane trees): Poly Haven's tree and plant models as the picker of a tree's model asks for them, answered
 * from tests/fixtures/polyhaven (recorded 2026-12-10, cut down – no test reaches polyhaven.com): the lists of the
 * categories "trees" and "plants", the Jacaranda Tree's files (215 MB at 1k – over every default limit: it must be
 * refused before anything is fetched), and the Sorrel Shrub (3 319 triangles) – its own .gltf and .bin, its three
 * pictures made 64 × 64.  Every address asked is counted.  (tests/editor_treemodel_test.cpp,
 * tests/game_trees_realmap_test.cpp)
 */
#pragma once

#include <cassert>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "platform/json.h"
#include "platform/native/native.h"

namespace fs::phtrees {

inline const std::string SHRUB = "shrub_sorrel_01";
inline const std::string JACARANDA = "jacaranda_tree";

inline Bytes read(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  assert(f && "a fixture of tests/fixtures/polyhaven");
  return Bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

inline std::mutex& lock() {
  static auto* m = new std::mutex();
  return *m;
}
/** every address the game asked for */
inline std::vector<std::string>& asked() {
  static auto* a = new std::vector<std::string>();
  return *a;
}
inline bool wasAsked(const std::string& part) {
  std::lock_guard<std::mutex> hold(lock());
  for (const std::string& u : asked())
    if (u.find(part) != std::string::npos) return true;
  return false;
}

/** Poly Haven's API and download servers, answered from the fixtures (anything else: 404) */
inline void network() {
  static auto* served = new std::map<std::string, Bytes>();
  const std::string F = "tests/fixtures/polyhaven/", api = "https://api.polyhaven.com";
  (*served)[api + "/assets?t=models&c=trees"] = read(F + "assets_models_trees.json");
  (*served)[api + "/assets?t=models&c=plants"] = read(F + "assets_models_plants.json");
  (*served)[api + "/info/" + SHRUB] = read(F + "info_" + SHRUB + ".json");
  (*served)[api + "/files/" + JACARANDA] = read(F + "files_" + JACARANDA + ".json");
  const Bytes files = read(F + "files_" + SHRUB + ".json");
  (*served)[api + "/files/" + SHRUB] = files;
  Json doc;
  const bool ok = Json::parse(std::string(files.begin(), files.end()), doc);
  assert(ok && "a fixture that is JSON");
  (void)ok;
  const Json& g = doc.at("gltf").at("1k").at("gltf");
  (*served)[g.at("url").asStr()] = read(F + SHRUB + "/" + SHRUB + "_1k.gltf");
  for (const auto& [uri, f] : g.at("include").object) (*served)[f.at("url").asStr()] = read(F + SHRUB + "/" + uri);
  {
    std::lock_guard<std::mutex> hold(lock());
    asked().clear();
  }
  plat::native::useNetwork(true);
  plat::native::setNetwork([](const plat::Request& q) {
    plat::Response r;
    std::lock_guard<std::mutex> hold(lock());
    asked().push_back(q.url);
    const auto it = served->find(q.url);
    r.status = it == served->end() ? 404 : 200;
    if (it != served->end()) r.body = it->second;
    return r;
  });
}

}  // namespace fs::phtrees
