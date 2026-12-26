// SPDX-License-Identifier: AGPL-3.0-only
/** DriveSim's built-in driving-exam language table and English fallback JSON payload. */
#pragma once

#include <cstddef>

#include "i18n/builtin.h"

namespace fs::i18n {

extern const char* const BUILTIN_EXAM_LANGS[];
extern const size_t BUILTIN_EXAM_LANG_COUNT;
extern const BuiltinText BUILTIN_EXAM_EN;

}  // namespace fs::i18n
