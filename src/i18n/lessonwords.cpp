// SPDX-License-Identifier: AGPL-3.0-only
#include "i18n/lessonwords.h"

#include "i18n/index.h"

namespace fs {

std::string lessonTitle(std::string_view id, std::string_view lang) {
  if (lessonWordsHook())
    if (const std::string* w = lessonWordsHook()(std::string(id), std::string(lang), false)) return *w;
  return tr("lesson." + std::string(id) + ".title", lang);
}

std::string lessonIntro(std::string_view id, std::string_view lang) {
  if (lessonWordsHook())
    if (const std::string* w = lessonWordsHook()(std::string(id), std::string(lang), true)) return *w;
  return tr("lesson." + std::string(id) + ".intro", lang);
}

}  // namespace fs
