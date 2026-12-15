// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.2 (not in 1.7.7; the world editor, docs/EDITOR.md 5.8 "Routes"): the set routes as the game
 * offers them – its own (game/routepresets.h ROUTE_PRESETS) and those of the patches in use: new
 * ones, one of the game's own with other places or another name, one of them not offered at all.
 * Whoever knows the patches sets `customRoutesHook`.
 *
 * A route of a patch says its name and description itself (`routeNameOf`); one of the game's own
 * is named by the texts "routes.<id>.name" and "routes.<id>.desc" as before.
 *
 * (Everything here is inline: ui/lessonroutes.cpp reads it and is linked without the game's library
 * in some tests.  In a header of its own: game/routepresets.h is read by nearly everything.)
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "game/routepresets.h"

namespace fs {

/** A set route of a patch. */
struct CustomRoute {
  /** its id (not one of the game's own unless `replaces` says so) and its places */
  RoutePreset preset;
  std::string name;
  std::string desc;
  /** the id of one of the game's own routes that this one takes the place of ('' none) */
  std::string replaces;
  /** with `replaces`: that route is not offered */
  bool off = false;
  // --- 2.6 lane x: 'exam' (judged as strictly as the test) | '' ; its name and description in other languages (lang → {name, desc}) ---
  std::string kind;
  std::unordered_map<std::string, std::pair<std::string, std::string>> words;
  // --- 2.6 lane x: end ---
};

struct CustomRoutes {
  /** counts up whenever the list changed */
  uint64_t version = 0;
  std::vector<CustomRoute> list;
};

/** The routes of the patches in use (null, or it answers null: none). */
inline std::function<const CustomRoutes*()>& customRoutesHook() {
  static auto* hook = new std::function<const CustomRoutes*()>();
  return *hook;
}

namespace routeextra {

struct State {
  bool made = false;
  const CustomRoutes* from = nullptr;
  uint64_t version = 0;
  std::vector<RoutePreset> all;
  /** name and description of the routes that say them themselves */
  std::unordered_map<std::string, std::pair<std::string, std::string>> words;
  /** the game's own routes that are offered as the game has them: `all` holds them, and they are themselves */
  std::vector<const RoutePreset*> plain;
  /** (2.6 lane x) the kind of each route a patch says one of, and its words in other languages */
  std::unordered_map<std::string, std::string> kinds;
  std::unordered_map<std::string, std::unordered_map<std::string, std::pair<std::string, std::string>>> langWords;
};

inline State& state() {
  static auto* s = new State();
  const CustomRoutes* custom = customRoutesHook() ? customRoutesHook()() : nullptr;
  if (s->made && s->from == custom && (!custom || s->version == custom->version)) return *s;
  s->made = true;
  s->from = custom;
  s->version = custom ? custom->version : 0;
  s->all.clear();
  s->words.clear();
  s->plain.clear();
  s->kinds.clear();
  s->langWords.clear();
  const auto say = [&](const std::string& id, const CustomRoute& c) {
    if (!c.name.empty() || !c.desc.empty()) s->words[id] = {c.name, c.desc};
    // (2.6 lane x)
    if (!c.kind.empty()) s->kinds[id] = c.kind;
    if (!c.words.empty()) s->langWords[id] = c.words;
  };
  for (const RoutePreset& own : ROUTE_PRESETS) {
    const CustomRoute* instead = nullptr;
    if (custom)
      for (const CustomRoute& c : custom->list)
        if (c.replaces == own.id || (c.replaces.empty() && c.preset.id == own.id)) instead = &c;
    if (!instead) {
      s->all.push_back(own);
      s->plain.push_back(&own);
    } else if (!instead->off && instead->preset.points.size() >= 2) {
      RoutePreset r;
      r.id = own.id;
      r.points = instead->preset.points;
      s->all.push_back(std::move(r));
      say(own.id, *instead);
    } else if (!instead->off) {
      s->all.push_back(own);
      say(own.id, *instead);
    }
  }
  if (custom) {
    for (const CustomRoute& c : custom->list) {
      if (!c.replaces.empty() || c.off || c.preset.points.size() < 2) continue;
      bool own = false;
      for (const RoutePreset& r : ROUTE_PRESETS) own = own || r.id == c.preset.id;
      if (own) continue;
      s->all.push_back(c.preset);
      s->words[c.preset.id] = {c.name, c.desc};
      say(c.preset.id, c);  // (2.6 lane x: its kind and other languages)
    }
  }
  return *s;
}

}  // namespace routeextra

/** The set routes offered now (valid until the patches' routes change). */
inline const std::vector<RoutePreset>& routePresets() { return routeextra::state().all; }

// --- 2.6.x lane editor: a lesson's own route ("lesson:<the lesson's id>" – game/testplace.cpp sets the hook) ---
/** The route drawn for a lesson alone (null: none). */
inline std::function<const RoutePreset*(const std::string& id)>& lessonRouteHook() {
  static auto* hook = new std::function<const RoutePreset*(const std::string& id)>();
  return *hook;
}
inline std::string lessonRouteId(const std::string& lessonId) { return "lesson:" + lessonId; }
// --- 2.6.x lane editor: end ---

/** The route of an id (null: none is offered under it). */
inline const RoutePreset* routePreset(const std::string& id) {
  // --- 2.6.x lane editor: a lesson's own route is not offered, it is found by its id ---
  if (id.rfind("lesson:", 0) == 0) return lessonRouteHook() ? lessonRouteHook()(id) : nullptr;
  // --- 2.6.x lane editor: end ---
  // (the Baunatal red-zone tour is a film preset of its own, not one of ROUTE_PRESETS)
  if (id == BAUNATAL_RED_ZONE_PRESET.id) return &BAUNATAL_RED_ZONE_PRESET;
  const routeextra::State& s = routeextra::state();
  // (one of the game's own that no patch changed is the game's own object, as ever)
  for (const RoutePreset* r : s.plain)
    if (r->id == id) return r;
  for (const RoutePreset& r : s.all)
    if (r.id == id) return &r;
  return nullptr;
}

/** A route's name / description where a patch says it (null: the game's text "routes.<id>.name" / ".desc"); (2.6 lane x) in `lang` where the patch has it in that language. */
inline const std::string* routeNameOf(const std::string& id, const std::string& lang = "") {
  const routeextra::State& s = routeextra::state();
  if (!lang.empty())
    if (const auto in = s.langWords.find(id); in != s.langWords.end())
      if (const auto w = in->second.find(lang); w != in->second.end() && !w->second.first.empty()) return &w->second.first;
  const auto it = s.words.find(id);
  if (it != s.words.end() && !it->second.first.empty()) return &it->second.first;
  if (id == BAUNATAL_RED_ZONE_PRESET.id) {
    static const std::string name = "Baunatal Red-Zone All-Streets Tour";
    return &name;
  }
  return nullptr;
}
inline const std::string* routeDescOf(const std::string& id, const std::string& lang = "") {
  const routeextra::State& s = routeextra::state();
  if (!lang.empty())
    if (const auto in = s.langWords.find(id); in != s.langWords.end())
      if (const auto w = in->second.find(lang); w != in->second.end() && !w->second.second.empty()) return &w->second.second;
  const auto it = s.words.find(id);
  if (it != s.words.end()) {
    // (a route of a patch without a description has none – there is no text of the game for it)
    bool own = false;
    for (const RoutePreset& r : ROUTE_PRESETS) own = own || r.id == id;
    return it->second.second.empty() && own ? nullptr : &it->second.second;
  }
  if (id == BAUNATAL_RED_ZONE_PRESET.id) {
    static const std::string desc =
        "All streets inside the Baunatal red zone: Theodor-Heuss-Allee, Rudolf-Diesel-Strasse, ZOB, Altenbauna / Europaplatz, Stadtpark / Altenritter Strasse, West Ring / Parkstadion, "
        "Friedrich-Ebert-Allee";
    return &desc;
  }
  return nullptr;
}

/** (2.6 lane x) A route's kind where a patch says it: 'exam' – the drive along it is judged as strictly as the test; '' none. */
inline std::string routeKindOf(const std::string& id) {
  const routeextra::State& s = routeextra::state();
  const auto it = s.kinds.find(id);
  return it == s.kinds.end() ? std::string() : it->second;
}

}  // namespace fs
