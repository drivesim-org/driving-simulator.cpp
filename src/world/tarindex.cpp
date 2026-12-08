// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/world/tarindex.ts @ v1.7.7
#include "world/tarindex.h"

#include <algorithm>
#include <cmath>
#include <map>

#include "core/js.h"

namespace fs {

namespace {

constexpr size_t BLOCK = 512;
/** the most a long name or a pax header may take (they are kept whole) */
constexpr double META_MAX = 1 << 20;

std::string cString(const uint8_t* b, size_t from, size_t len, size_t limit) {
  size_t end = from;
  while (end < from + len && end < limit && b[end] != 0) end++;
  return std::string(reinterpret_cast<const char*>(b) + std::min(from, limit), reinterpret_cast<const char*>(b) + end);
}

/** A number of a header: octal digits – or, for big ones, base 256 (the first byte's top bit set). */
double headerNumber(const uint8_t* b, size_t from, size_t len) {
  if (b[from] & 0x80) {
    double n = b[from] & 0x7f;
    for (size_t i = from + 1; i < from + len; i++) n = n * 256 + b[i];
    return n;
  }
  const std::string s = trim(cString(b, from, len, from + len));
  if (s.empty()) return 0;
  if (s.find_first_not_of("01234567") != std::string::npos) throw TarError("not a tar archive (a size of \"" + s + "\")");
  double n = 0;
  for (char c : s) n = n * 8 + (c - '0');
  return n;
}

/** pax records: "<length> <key>=<value>\n" */
std::map<std::string, std::string> paxRecords(const std::vector<uint8_t>& b) {
  std::map<std::string, std::string> out;
  const std::string text(b.begin(), b.end());
  size_t i = 0;
  while (i < text.size()) {
    const size_t sp = text.find(' ', i);
    if (sp == std::string::npos) break;
    const double len = jsNumber(text.substr(i, sp - i));
    if (!(len > 0)) break;
    // (the length counts bytes, the text characters: take the line up to its newline)
    const size_t nl = text.find('\n', sp);
    const std::string rec = text.substr(sp + 1, (nl == std::string::npos ? text.size() : nl) - sp - 1);
    const size_t eq = rec.find('=');
    if (eq != std::string::npos && eq > 0) out[rec.substr(0, eq)] = rec.substr(eq + 1);
    i = nl == std::string::npos ? text.size() : nl + 1;
  }
  return out;
}

}  // namespace

std::string mapPath(const std::string& name) {
  std::string p = replaceAll(name, "\\", "/");
  for (;;) {
    std::string q = p;
    if (startsWith(q, "./")) q = q.substr(2);
    size_t s = 0;
    while (s < q.size() && q[s] == '/') s++;
    q = q.substr(s);
    if (q == p) break;
    p = q;
  }
  if (startsWith(p, "map/")) p = p.substr(4);
  return p;
}

TarIndexer::TarIndexer(std::function<void(const TarIndexEntry&)> onEntry, double base) : pos(base), onEntry_(std::move(onEntry)) {}

void TarIndexer::push(const uint8_t* chunk, size_t length) {
  size_t i = 0;
  while (i < length && !ended) {
    if (skip_ > 0) {
      const size_t n = static_cast<size_t>(std::min(skip_, static_cast<double>(length - i)));
      if (meta_ && metaHave_ < meta_->size()) {
        const size_t m = std::min(n, meta_->size() - metaHave_);
        std::copy(chunk + i, chunk + i + m, meta_->begin() + static_cast<long>(metaHave_));
        metaHave_ += m;
      }
      skip_ -= static_cast<double>(n);
      i += n;
      pos += static_cast<double>(n);
      if (skip_ == 0 && meta_) endMeta();
      continue;
    }
    const size_t n = std::min(BLOCK - have_, length - i);
    std::copy(chunk + i, chunk + i + n, header_.begin() + static_cast<long>(have_));
    have_ += n;
    i += n;
    pos += static_cast<double>(n);
    if (have_ == BLOCK) {
      have_ = 0;
      readHeader();
    }
  }
  // (after the end: only the zeros that fill up the last record – counted, not looked at)
  if (ended) pos += static_cast<double>(length - i);
}

void TarIndexer::finish() {
  if (ended) return;
  if (skip_ > 0 || have_ > 0) throw TarError("the archive breaks off in the middle of a file (is a part missing?)");
  // (no end blocks: tolerated – some writers leave them out)
}

void TarIndexer::readHeader() {
  const uint8_t* h = header_.data();
  if (std::all_of(header_.begin(), header_.end(), [](uint8_t v) { return v == 0; })) {
    ended = true;
    return;
  }
  // the checksum: the sum of the header's bytes, its own field counted as spaces
  double sum = 0;
  for (size_t k = 0; k < BLOCK; k++) sum += k >= 148 && k < 156 ? 32 : h[k];
  if (headerNumber(h, 148, 8) != sum) throw TarError("not a tar archive (a header does not add up)");
  const char type = h[156] ? static_cast<char>(h[156]) : '0';
  double size = headerNumber(h, 124, 12);
  const double padded = std::ceil(size / BLOCK) * BLOCK;
  if (type == 'L' || type == 'x') {
    if (size > META_MAX) throw TarError("not a tar archive (a header of its own is too big)");
    meta_ = std::vector<uint8_t>(static_cast<size_t>(size));
    metaHave_ = 0;
    metaKind_ = type;
    skip_ = padded;
    if (padded == 0) endMeta();
    return;
  }
  if (type == '0' || type == '7') {
    std::string name = cString(h, 0, 100, BLOCK);
    // ustar: a prefix before the name
    if (cString(h, 257, 5, BLOCK) == "ustar") {
      const std::string prefix = cString(h, 345, 155, BLOCK);
      if (!prefix.empty()) name = prefix + "/" + name;
    }
    if (longName_) name = *longName_;
    if (paxPath_) name = *paxPath_;
    if (paxSize_) size = *paxSize_;
    const std::string path = mapPath(name);
    if (!path.empty() && path.back() != '/') {
      onEntry_({path, pos, size});
      count++;
    }
    skip_ = std::ceil(size / BLOCK) * BLOCK;
  } else {
    // folders, links, global pax headers …: nothing to keep
    skip_ = padded;
  }
  longName_.reset();
  paxPath_.reset();
  paxSize_.reset();
}

void TarIndexer::endMeta() {
  std::vector<uint8_t> b = std::move(*meta_);
  meta_.reset();
  if (metaKind_ == 'L') longName_ = cString(b.data(), 0, b.size(), b.size());
  else {
    const std::map<std::string, std::string> rec = paxRecords(b);
    if (auto p = rec.find("path"); p != rec.end()) paxPath_ = p->second;
    if (auto s = rec.find("size"); s != rec.end() && !s->second.empty() && s->second.find_first_not_of("0123456789") == std::string::npos) paxSize_ = jsNumber(s->second);
  }
}

}  // namespace fs
