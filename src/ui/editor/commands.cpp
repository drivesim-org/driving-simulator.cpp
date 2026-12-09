// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/commands.h"

#include <cstdint>
#include <sstream>

namespace fs::ed {

std::string searchFold(const std::string& s) {
  std::string out;
  bool blank = true;
  for (size_t i = 0; i < s.size();) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
      i++;
      if (c == ' ' || c == '\t' || c == '\n') {
        if (!blank) out.push_back(' ');
        blank = true;
        continue;
      }
      out.push_back(c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : static_cast<char>(c));
      blank = false;
      continue;
    }
    blank = false;
    // (two bytes: U+0080 … U+07FF – the capital letters of Latin-1, Greek and Cyrillic made small)
    if ((c & 0xe0) == 0xc0 && i + 1 < s.size()) {
      uint32_t u = (static_cast<uint32_t>(c & 0x1f) << 6) | (static_cast<unsigned char>(s[i + 1]) & 0x3f);
      if ((u >= 0xc0 && u <= 0xde && u != 0xd7) || (u >= 0x391 && u <= 0x3a9) || (u >= 0x410 && u <= 0x42f)) u += 0x20;
      else if (u >= 0x400 && u <= 0x40f) u += 0x50;
      out.push_back(static_cast<char>(0xc0 | (u >> 6)));
      out.push_back(static_cast<char>(0x80 | (u & 0x3f)));
      i += 2;
      continue;
    }
    // (longer ones as they are)
    const size_t n = (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 1;
    out.append(s, i, n);
    i += n;
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

bool commandMatches(const ShellCommand& c, const std::string& query, const std::function<std::string(const std::string& key)>& t) {
  const std::string q = searchFold(query);
  if (q.empty()) return true;
  const std::string hay = searchFold((t ? t(c.key) : c.key) + " " + (c.hint.empty() || !t ? std::string() : t(c.hint)) + " " + c.words);
  std::istringstream words(q);
  std::string w;
  while (words >> w)
    if (hay.find(w) == std::string::npos) return false;
  return true;
}

}  // namespace fs::ed
