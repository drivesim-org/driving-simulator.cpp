// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/hud.ts @ v1.7.7
/** What the files of the Hud share (hud.cpp, hud_menu.cpp, hud_settings.cpp, hud_touch.cpp) – not for anybody else. */
#pragma once

#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "core/task.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/plat.h"
#include "sim/rules.h"
#include "ui/addresspicker.h"

namespace fs {

namespace hudParts {

/** the original's `el(tag, cls, html)` where it is given markup (dom::el takes a text) */
dom::El html(const char* tag, const std::string& cls, const std::string& markup);

/** `el('h1', '', 'Fahrsim <span>Baunatal</span>')` – the game's name in the language (i18n: gameNameHtml) */
dom::El title(std::string_view lang);

/** the values of a fault (sim/rules.h Violation::data, game/faultlog.h FaultEntry::data) as tr() takes them */
TrParams params(const ViolationData& data);

/** `text.split(/\s+/).filter(Boolean)` */
std::vector<std::string> words(const std::string& text);

/**
 * `new Date(text)` for the moments the game writes: "2026-11-21T19:27:22Z" (UTC) and
 * "2026-11-23T12:00:00" (the reader's own time) – NaN for anything else.
 */
double dateOf(const std::string& text);

/** `load: () => this.loadAddresses()` as the address field takes it: the search of the list, once it is there */
Task<AddressSearchOf<AddressHit>> searchOf(std::function<Task<AddressIndex*>()> load);

/** call a hook of the Hud (a copy of it: what it does may put another in its place) */
template <class F, class... Args>
void run(const F& hook, Args&&... args) {
  const F copy = hook;
  copy(std::forward<Args>(args)...);
}

}  // namespace hudParts

}  // namespace fs
