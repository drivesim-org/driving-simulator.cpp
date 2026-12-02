// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/texts.h"

#include <unordered_map>
#include <utility>

#include "platform/json.h"
#include "platform/plat.h"

namespace fs::ed {

namespace {

struct Texts {
  std::vector<std::string> keys;
  /** the texts by language, then by key */
  std::unordered_map<std::string, std::unordered_map<std::string, std::string>> dicts;
  /** the languages on their way */
  std::unordered_map<std::string, Task<bool>> loading;
};

Texts& texts() {
  // (never destroyed: asked for while the program ends, too)
  static auto* t = [] {
    static const std::pair<const char*, const char*> ENGLISH[] = {
#include "ui/editor/texts_en.inc"
    };
    auto* made = new Texts();
    auto& en = made->dicts["en"];
    for (const auto& [key, value] : ENGLISH) {
      made->keys.emplace_back(key);
      en.emplace(key, value);
    }
    return made;
  }();
  return *t;
}

Task<bool> fetchTexts(std::string lang) {
  const plat::Response res = co_await plat::fetch(i18n::langUrl("editor/" + lang + ".json"));
  co_return res.ok() && putTexts(lang, res.text());
}

}  // namespace

bool haveTexts(std::string_view lang) { return texts().dicts.count(std::string(lang)) > 0; }

bool putTexts(const std::string& lang, std::string_view json) {
  Json j;
  if (!Json::parse(json, j) || !j.isObject()) return false;
  std::unordered_map<std::string, std::string> dict;
  for (const auto& m : j.object)
    if (m.second.isString()) dict.emplace(m.first, m.second.str);
  if (dict.empty()) return false;
  texts().dicts[lang] = std::move(dict);
  return true;
}

Task<bool> loadTexts(std::string lang) {
  Texts& t = texts();
  if (haveTexts(lang)) co_return true;
  auto it = t.loading.find(lang);
  if (it == t.loading.end()) it = t.loading.emplace(lang, fetchTexts(lang)).first;
  // (asked for again while it is on its way: the same fetch)
  const Task<bool> task = it->second;
  const bool ok = co_await task;
  texts().loading.erase(lang);
  co_return ok;
}

std::string text(std::string_view key, std::string_view lang, const TrParams& params) {
  const Texts& t = texts();
  const std::string k(key);
  const std::string* found = nullptr;
  for (const std::string_view code : {lang, std::string_view("en")}) {
    const auto dict = t.dicts.find(std::string(code));
    if (dict == t.dicts.end()) continue;
    const auto it = dict->second.find(k);
    if (it != dict->second.end()) {
      found = &it->second;
      break;
    }
  }
  if (!found) return k;
  std::string out = *found;
  for (const TrParam& p : params) {
    const std::string hole = "{" + p.name + "}";
    for (size_t at = out.find(hole); at != std::string::npos; at = out.find(hole, at + p.value.size())) out.replace(at, hole.size(), p.value);
  }
  return out;
}

const std::vector<std::string>& textKeys() { return texts().keys; }

}  // namespace fs::ed
