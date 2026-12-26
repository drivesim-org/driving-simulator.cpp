// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.5 (the world editor, G1): a lesson of a patch says its title and introduction itself – `lessonTitle` and
 * `lessonIntro` ask `lessonWordsHook()` first. The game sets it (`game/game_editor.cpp`, from `game/lessonextra.h`);
 * it answers null where the game's own text holds.
 */
#pragma once

#include <functional>
#include <string>
#include <string_view>

namespace fs {

inline std::function<const std::string*(const std::string& id, const std::string& lang, bool intro)>& lessonWordsHook() {
  static auto* hook = new std::function<const std::string*(const std::string&, const std::string&, bool)>();
  return *hook;
}

std::string lessonTitle(std::string_view id, std::string_view lang);
std::string lessonIntro(std::string_view id, std::string_view lang);

}  // namespace fs
