// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's notes (docs/EDITOR.md 4.8; lane C, S6): a few words at a place, for later – a
 * `content` operation of kind `note` ({x, z, text, done}).  They are never shown in play; they
 * travel in the patch, so whoever reviews it reads them.  A note changed is written anew (the
 * old one deleted), like an area; in one patch the pair folds away when the patch is saved.
 */
#include <algorithm>
#include "editor/editor.h"

#include <cmath>

namespace fs::ed {

namespace {

patch::Op noteOp(const std::string& id, double x, double z, const std::string& text, bool done) {
  patch::Op o;
  o.op = "content";
  o.k = "note";
  o.id = id;
  o.v = Json::makeObject();
  o.v.set("x", Json(std::round(x * 100) / 100));
  o.v.set("z", Json(std::round(z * 100) / 100));
  o.v.set("text", Json(text));
  if (done) o.v.set("done", Json(true));
  return o;
}

/** (2.6 lane x) … with its kind, the thing it is about and "to myself only" – members a game of 2.5 passes over */
patch::Op noteOp(const std::string& id, const patch::Note& n, const std::string& words) {
  patch::Op o = noteOp(id, n.x, n.z, words, n.done);
  const std::vector<std::string>& cats = Editor::noteCats();
  if (!n.cat.empty() && std::find(cats.begin(), cats.end(), n.cat) != cats.end()) o.v.set("cat", Json(n.cat));
  if (n.of.isObject()) o.v.set("of", n.of);
  if (n.own) o.v.set("own", Json(true));
  return o;
}

patch::Op noteGone(const std::string& p) {
  patch::Op o;
  o.op = "del";
  o.t.k = "note";
  o.t.p = p;
  return o;
}

/** a note's text as it is kept: no line breaks or other control characters, at most 500 characters' worth of bytes */
std::string cleanNote(const std::string& text) {
  std::string out;
  for (char c : text) out += static_cast<unsigned char>(c) < 0x20 ? ' ' : c;
  while (!out.empty() && out.back() == ' ') out.pop_back();
  size_t from = 0;
  while (from < out.size() && out[from] == ' ') from++;
  out = out.substr(from);
  if (out.size() > 2000) {
    out.resize(2000);
    // (not in the middle of a character)
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

}  // namespace

std::vector<patch::Note> Editor::notes() const { return host_.patches ? host_.patches->notes() : std::vector<patch::Note>(); }

bool Editor::addNote(double x, double z, const std::string& text) {
  const std::string words = cleanNote(text);
  if (words.empty() || !(x == x) || !(z == z)) return false;
  Step s;
  s.label = "ed.step.add";
  s.what = "note";
  s.ops = {noteOp(session.newThingId(), x, z, words, false)};
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::setNote(const std::string& p, const std::string& text, bool done) {
  // (2.6 lane x: what else the note says – its kind, its thing, "to myself only" – stays)
  for (const patch::Note& n : notes()) {
    if (n.patch + ":" + n.id != p) continue;
    patch::Note now = n;
    now.text = text;
    now.done = done;
    return putNote(p, now);
  }
  return false;
}

// --- 2.6 lane x ---

const std::vector<std::string>& Editor::noteCats() {
  static const auto* cats = new std::vector<std::string>{"", "todo", "ask", "fix", "idea"};
  return *cats;
}

bool Editor::addNote(const patch::Note& note) {
  const std::string words = cleanNote(note.text);
  const patch::Note& n = note;
  if (words.empty() || !(n.x == n.x) || !(n.z == n.z)) return false;
  Step s;
  s.label = "ed.step.add";
  s.what = "note";
  s.ops = {noteOp(session.newThingId(), n, words)};
  commit(std::move(s));
  changed();
  return true;
}

bool Editor::putNote(const std::string& p, const patch::Note& now) {
  const std::string words = cleanNote(now.text);
  if (words.empty()) return false;
  const std::vector<std::string>& cats = noteCats();
  for (const patch::Note& n : notes()) {
    if (n.patch + ":" + n.id != p) continue;
    patch::Note to = now;
    to.x = n.x;
    to.z = n.z;
    to.of = n.of;
    if (std::find(cats.begin(), cats.end(), to.cat) == cats.end()) to.cat.clear();
    if (n.text == words && n.done == to.done && n.cat == to.cat && n.own == to.own) return false;
    Step s;
    s.label = "ed.step.set";
    s.what = words;
    s.ops = {noteGone(p), noteOp(session.newThingId(), to, words)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

// --- 2.6 lane x: end ---

bool Editor::removeNote(const std::string& p) {
  for (const patch::Note& n : notes()) {
    if (n.patch + ":" + n.id != p) continue;
    Step s;
    s.label = "ed.step.delete";
    s.what = n.text;
    s.ops = {noteGone(p)};
    commit(std::move(s));
    changed();
    return true;
  }
  return false;
}

}  // namespace fs::ed
