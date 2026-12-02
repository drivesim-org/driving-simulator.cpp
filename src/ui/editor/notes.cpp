// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/notes.h"

#include <cmath>

#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

}  // namespace

double tapeLength(const std::vector<double>& p) {
  double len = 0;
  for (size_t i = 3; i + 2 < p.size(); i += 3) {
    const double dy = p[i + 1] == p[i + 1] && p[i - 2] == p[i - 2] ? p[i + 1] - p[i - 2] : 0;
    len += std::hypot(p[i] - p[i - 3], dy, p[i + 2] - p[i - 1]);
  }
  return len;
}

double tapeArea(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  if (n < 3) return 0;
  double sum = 0;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    sum += p[i * 3] * p[j * 3 + 2] - p[j * 3] * p[i * 3 + 2];
  }
  return std::abs(sum) / 2;
}

NotesPanel::NotesPanel(NotesHost host_) : host(std::move(host_)) {}

std::string NotesPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void NotesPanel::again() {
  if (host.redraw) host.redraw();
}

void NotesPanel::beginMeasure() {
  measuring = true;
  tape.clear();
  again();
}

void NotesPanel::endMeasure() {
  measuring = false;
  tape.clear();
  again();
}

bool NotesPanel::tapped(double x, double y, double z) {
  if (!measuring) return false;
  tape.insert(tape.end(), {std::round(x * 100) / 100, std::round(y * 100) / 100, std::round(z * 100) / 100});
  again();
  return true;
}

std::string NotesPanel::measured() const {
  // (to a tenth of a metre; an area from three points on)
  std::string out = t("ed.measure.length", {{"n", std::round(tapeLength(tape) * 10) / 10}});
  if (tape.size() >= 9) out += " · " + t("ed.measure.area", {{"n", std::round(tapeArea(tape))}});
  return out;
}

bool NotesPanel::keepAsNote() {
  if (tape.size() < 6) return false;
  double x = 0, z = 0;
  const size_t n = tape.size() / 3;
  for (size_t i = 0; i < n; i++) {
    x += tape[i * 3];
    z += tape[i * 3 + 2];
  }
  const bool kept = host.editor->addNote(x / static_cast<double>(n), z / static_cast<double>(n), measured());
  if (kept) {
    measuring = false;
    tape.clear();
  }
  again();
  return kept;
}

void NotesPanel::toolBar(const dom::El& into) {
  if (!measuring) return;
  into.append(el("span", "ed-tool-words", tape.size() < 6 ? t("ed.measure.hint") : measured()));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] {
    if (tape.size() >= 3) tape.resize(tape.size() - 3);
    again();
  });
  back.disabled(tape.empty());
  const dom::El keep = iconButton("ed-tool-keep", "note", t("ed.measure.asNote"), "", [this] { keepAsNote(); });
  keep.disabled(tape.size() < 6);
  into.append(back, keep, iconButton("ed-tool-cancel", "close", "", t("ed.closePanel"), [this] { endMeasure(); }));
}

void NotesPanel::panel(const dom::El& into) {
  Editor& ed = *host.editor;
  into.append(el("h3", "", t("ed.note.title")));
  // a new note, where the view looks
  const dom::El input = el("input", "ed-text ed-note-text");
  input.type("text");
  input.placeholder(t("ed.note.placeholder"));
  input.setAttribute("maxlength", "500");
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  into.append(input);
  into.append(iconButton("ed-wide ed-check ed-note-add", "note", t("ed.note.add"), "", [this, input] {
    const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
    host.editor->addNote(at[0], at[1], input.value());
    again();
  }));
  into.append(iconButton("ed-wide ed-check ed-measure-begin", "measure", t("ed.measure.title"), "", [this] { beginMeasure(); }));
  const std::vector<patch::Note> notes = ed.notes();
  if (notes.empty()) into.append(el("p", "ed-muted", t("ed.note.none")));
  for (size_t i = notes.size(); i-- > 0;) {
    const patch::Note& n = notes[i];
    if (n.id.empty()) continue;
    const std::string p = n.patch + ":" + n.id;
    const std::string words = n.text;
    const bool done = n.done;
    const double x = n.x, z = n.z;
    const dom::El card = el("div", std::string("ed-card ed-note") + (done ? " ed-note-done" : ""));
    card.dataset("note", p);
    card.append(el("span", "ed-note-words", words));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El state = iconButton(std::string("ed-note-state") + (done ? " on" : ""), done ? "check" : "", t(done ? "ed.note.done" : "ed.note.open"), "", [this, p, words, done] {
      host.editor->setNote(p, words, !done);
      again();
    });
    state.setAttribute("role", "switch");
    state.setAttribute("aria-checked", done ? "true" : "false");
    acts.append(state, iconButton("ed-note-goto", "goto", t("ed.pm.goto"), "", [this, x, z] {
                  if (host.goTo) host.goTo(x, z);
                }),
                iconButton("ed-danger ed-note-delete", "delete", "", t("ed.delete"), [this, p] {
                  host.editor->removeNote(p);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
}

std::vector<ShellOutline> NotesPanel::outlines() const {
  std::vector<ShellOutline> out;
  // (asked every picture: the notes are read out of the patches anew only when those changed)
  const std::shared_ptr<patch::PatchSet>& set = host.editor->host().patches;
  if (set && seen != set->version) {
    seen = set->version;
    cached = set->notes();
  }
  for (const patch::Note& n : cached) {
    ShellOutline o;
    o.xz = {n.x, n.z};
    o.pin = true;
    o.active = !n.done;
    out.push_back(std::move(o));
  }
  if (measuring && !tape.empty()) {
    ShellOutline o;
    for (size_t i = 0; i + 2 < tape.size(); i += 3) {
      o.xz.push_back(tape[i]);
      o.xz.push_back(tape[i + 2]);
    }
    o.closed = false;
    o.active = true;
    o.corners = true;
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
