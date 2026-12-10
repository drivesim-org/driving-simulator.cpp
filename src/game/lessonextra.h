// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (not in 1.7.7; the world editor, docs/EDITOR.md 5.8 "Lessons", G1): the lessons as the game offers them –
 * its own (game/nav.h LESSONS) and those of the patches in use: new ones, one of the game's own changed (other
 * steps, another title, other vehicles) or not offered at all – and the test places the patches lay out (a
 * practice yard put anywhere, with the drill yard's kit: cones, lines, kerbs, parked cars, a ramp; a lesson of
 * kind 'place' is driven from its start into its goal box, one of kind 'yard' has its basic tasks there).
 * Whoever knows the patches sets `customLessonsHook` (game/game_editor.cpp contentHooks).
 *
 * Everything that reads the lessons asks `lessonList()` in place of `LESSONS`; a lesson's pointer stays valid
 * while the game runs (a list made anew keeps the old one).  A lesson of a patch says its title and introduction
 * itself (i18n `lessonTitle` asks `lessonWordsHook`, which the game sets as well).
 *
 * (Everything here is inline, as game/routeextra.h: the menus of ui/ read it and are linked without the game's
 * library in some tests.)
 */
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "game/nav.h"
#include "game/routepresets.h"
#include "world/types.h"

namespace fs {

/** A lesson of a patch. */
struct CustomLesson {
  /** what it is (its id "u-…", or the id of the game's own one it changes – `replaces`) */
  LessonDef def;
  std::string replaces;
  /** with `replaces`: that lesson is not offered */
  bool off = false;
  /** its title and introduction in the author's language, and lang → {title, intro} in others */
  std::string title;
  std::string intro;
  std::map<std::string, std::pair<std::string, std::string>> words;
  // --- 2.6 lane x: when it is failed – a fault of these kinds (sim/rules.cpp ids) at once; more faults than `most` (-1: as the game judges) ---
  std::vector<std::string> fails;
  int most = -1;
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor: a route drawn for it alone (id "lesson:<its id>", game/routeextra.h lessonRouteHook; no places: none) ---
  RoutePreset way;
  // --- 2.6.x lane editor: end ---
};

/** A thing of the kit on a test place (patch/content.h YardPiece): in the place's frame. */
struct TestPlacePiece {
  /** 'cone' | 'line' | 'kerb' | 'car' | 'ramp' */
  std::string k;
  double u = 0, w = 0, u1 = 0, w1 = 0, yaw = 0, h = 0;
};

/** A test place of a patch. */
struct TestPlace {
  std::string id;
  std::string name;
  /** where it lies: its middle, its quarter turns, its length and width (game/ce.h YardFrame reads it) */
  YardJson yard;
  /** 'line' | 'kerb' */
  std::string edge = "line";
  /** the start (u, w, yaw) and the goal box (u0, u1, w0, w1) in its frame */
  double su = 0, sw = 0, syaw = 0;
  std::array<double, 4> goal = {0, 0, 0, 0};
  std::vector<TestPlacePiece> pieces;
};

struct CustomLessons {
  /** counts up whenever the lists changed */
  uint64_t version = 0;
  std::vector<CustomLesson> list;
  std::vector<TestPlace> places;
};

/** The lessons and test places of the patches in use (null, or it answers null: none). */
inline std::function<const CustomLessons*()>& customLessonsHook() {
  static auto* hook = new std::function<const CustomLessons*()>();
  return *hook;
}

namespace lessonextra {

struct State {
  bool made = false;
  const CustomLessons* from = nullptr;
  uint64_t version = 0;
  /** the list now – and those before it, kept: a lesson running holds a pointer into one */
  std::vector<std::unique_ptr<std::vector<LessonDef>>> lists;
  /** the lessons that say their words themselves */
  std::map<std::string, const CustomLesson*> words;
};

inline State& state() {
  static auto* s = new State();
  const CustomLessons* custom = customLessonsHook() ? customLessonsHook()() : nullptr;
  if (s->made && s->from == custom && (!custom || s->version == custom->version)) return *s;
  s->made = true;
  s->from = custom;
  s->version = custom ? custom->version : 0;
  s->words.clear();
  auto all = std::make_unique<std::vector<LessonDef>>();
  for (const LessonDef& own : LESSONS) {
    const CustomLesson* instead = nullptr;
    if (custom)
      for (const CustomLesson& c : custom->list)
        if (c.replaces == own.id || (c.replaces.empty() && c.def.id == own.id)) instead = &c;
    if (!instead) {
      all->push_back(own);
      continue;
    }
    if (instead->off) continue;
    LessonDef d = instead->def;
    d.id = own.id;
    all->push_back(std::move(d));
    if (!instead->title.empty() || !instead->intro.empty() || !instead->words.empty()) s->words[own.id] = instead;
  }
  if (custom)
    for (const CustomLesson& c : custom->list) {
      if (!c.replaces.empty() || c.off) continue;
      bool own = false;
      for (const LessonDef& l : LESSONS) own = own || l.id == c.def.id;
      if (own) continue;
      all->push_back(c.def);
      s->words[c.def.id] = &c;
    }
  s->lists.push_back(std::move(all));
  return *s;
}

}  // namespace lessonextra

/** The lessons offered now (the game's own, changed or not, then those of the patches). */
inline const std::vector<LessonDef>& lessonList() { return *lessonextra::state().lists.back(); }

/** The lesson of an id (null: none is offered under it). */
inline const LessonDef* lessonById(const std::string& id) {
  for (const LessonDef& l : lessonList())
    if (l.id == id) return &l;
  return nullptr;
}

/** Is it a lesson of a patch (a new one – not one of the game's own)? */
inline bool customLesson(const std::string& id) {
  for (const LessonDef& l : LESSONS)
    if (l.id == id) return false;
  return lessonById(id) != nullptr;
}

/** A lesson's title or introduction where a patch says it, in a language (else its author's) – null: the game's text. */
inline const std::string* lessonWordOf(const std::string& id, const std::string& lang, bool intro) {
  const lessonextra::State& s = lessonextra::state();
  const auto it = s.words.find(id);
  if (it == s.words.end()) return nullptr;
  const CustomLesson& c = *it->second;
  const auto in = c.words.find(lang);
  if (in != c.words.end()) {
    const std::string& w = intro ? in->second.second : in->second.first;
    if (!w.empty()) return &w;
  }
  const std::string& w = intro ? c.intro : c.title;
  // (one of the game's own that a patch did not give this word keeps the game's text; a new one says it, empty or not)
  if (w.empty() && !c.replaces.empty()) return nullptr;
  return &w;
}

/** (2.6 lane x) What a patch says fails a lesson (its fault kinds, how many faults at most) – null: as the game judges. */
inline const CustomLesson* lessonPassOf(const std::string& id) {
  const CustomLessons* custom = customLessonsHook() ? customLessonsHook()() : nullptr;
  if (!custom || id.empty()) return nullptr;
  const CustomLesson* found = nullptr;
  for (const CustomLesson& c : custom->list)
    if (!c.off && (c.replaces == id || (c.replaces.empty() && c.def.id == id))) found = &c;
  return found && (!found->fails.empty() || found->most >= 0) ? found : nullptr;
}

/** A test place of the patches (null: none of that id). */
inline const TestPlace* testPlaceById(const std::string& id) {
  const CustomLessons* custom = customLessonsHook() ? customLessonsHook()() : nullptr;
  if (!custom || id.empty()) return nullptr;
  for (const TestPlace& p : custom->places)
    if (p.id == id) return &p;
  return nullptr;
}

}  // namespace fs
