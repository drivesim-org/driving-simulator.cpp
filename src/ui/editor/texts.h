// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's texts (docs/EDITOR.md 5.10): their own files, lang/editor/<code>.json beside
 * the page, fetched when the editor first opens – the game's start does not pay for them.
 * English is part of the program (texts_en.inc, written by tools/editor-texts.mjs), so the
 * editor has words at once and a text missing in a language falls back to it.
 */
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "core/task.h"
#include "i18n/index.h"

namespace fs::ed {

/** Fetch the editor's texts of a language (nothing to do: English, or they are here).  False: that failed – English is used. */
Task<bool> loadTexts(std::string lang);
/** Are the texts of a language here? */
bool haveTexts(std::string_view lang);
/** The texts of a language from JSON text ({ "ed.title": "…", … }); false: it is none.  (loadTexts uses it; tests too.) */
bool putTexts(const std::string& lang, std::string_view json);

/** A text of the editor: `{name}` is replaced by the value of that name.  A key that is none comes back as it is. */
std::string text(std::string_view key, std::string_view lang, const TrParams& params = {});

/** Every key there is (those of English), in the order of the file. */
const std::vector<std::string>& textKeys();

}  // namespace fs::ed
