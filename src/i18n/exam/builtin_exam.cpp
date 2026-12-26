// SPDX-License-Identifier: AGPL-3.0-only
#include "i18n/exam/builtin_exam.h"

namespace fs::i18n {

const char* const BUILTIN_EXAM_LANGS[] = {
    "en", "ar", "bg", "bn", "cs", "de", "el", "es", "fa", "fr", "hi", "hr", "hu", "id",
    "it", "ja", "ko", "nl", "pl", "pt", "ro", "ru", "sq", "tr", "uk", "ur", "vi", "zh",
};
const size_t BUILTIN_EXAM_LANG_COUNT = sizeof BUILTIN_EXAM_LANGS / sizeof BUILTIN_EXAM_LANGS[0];

namespace {
const char EXAM_EN_JSON[] =
#include "i18n/exam/builtin_en.inc"
    ;
}  // namespace

const BuiltinText BUILTIN_EXAM_EN = {"en", EXAM_EN_JSON, sizeof EXAM_EN_JSON - 1};

}  // namespace fs::i18n
