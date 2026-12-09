// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/notes.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include "editor/pick.h"  // (2.6 lane x)
#include "editor/schema.h"  // (2.6 lane x: kindLabel)
#include "platform/plat.h"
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

double tapeStraight(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  if (n < 2) return 0;
  const size_t l = (n - 1) * 3;
  const double dy = p[l + 1] == p[l + 1] && p[1] == p[1] ? p[l + 1] - p[1] : 0;
  return std::hypot(p[l] - p[0], dy, p[l + 2] - p[2]);
}

double tapeRise(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  if (n < 2) return JS_NAN;
  return p[(n - 1) * 3 + 1] - p[1];
}

double tapeSlope(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  if (n < 2) return JS_NAN;
  const size_t l = (n - 1) * 3;
  const double level = std::hypot(p[l] - p[0], p[l + 2] - p[2]);
  const double rise = tapeRise(p);
  return level > 0.05 && rise == rise ? rise / level * 100 : JS_NAN;
}

double tapeAngle(const std::vector<double>& p) {
  const size_t n = p.size() / 3;
  if (n < 3) return JS_NAN;
  const size_t a = (n - 3) * 3, b = (n - 2) * 3, c = (n - 1) * 3;
  const double ux = p[a] - p[b], uz = p[a + 2] - p[b + 2], vx = p[c] - p[b], vz = p[c + 2] - p[b + 2];
  const double lu = std::hypot(ux, uz), lv = std::hypot(vx, vz);
  if (!(lu > 1e-6) || !(lv > 1e-6)) return JS_NAN;
  return std::acos(std::max(-1.0, std::min(1.0, (ux * vx + uz * vz) / (lu * lv)))) * 180 / 3.14159265358979323846;
}

NotesPanel::NotesPanel(NotesHost host_) : host(std::move(host_)) {
  if (const std::optional<std::string> kept = plat::localStorage().getItem(SNAP_KEY)) snap = SnapSettings::fromText(*kept);
  // (2.6 lane x: the dimension lines kept for this map)
  if (const std::optional<std::string> kept = plat::localStorage().getItem(DIMLINES_KEY)) {
    Json all;
    if (host.editor && Json::parse(*kept, all) && all.at("region").asStr() == host.editor->session.region && all.at("lines").isArray())
      for (const Json& l : all.at("lines").array) {
        KeptLine k;
        if (l.at("p").isArray())
          for (const Json& v : l.at("p").array) k.xz.push_back(v.asNum());
        k.words = l.at("w").asStr();
        if (k.xz.size() >= 4 && k.xz.size() % 2 == 0) keptLines.push_back(std::move(k));
      }
  }
}

// --- 2.6 lane x: dimension lines that stay ---

void NotesPanel::storeLines() const {
  if (keptLines.empty()) {
    plat::localStorage().removeItem(DIMLINES_KEY);
    return;
  }
  Json all = Json::makeObject();
  all.set("region", Json(host.editor->session.region));
  Json lines = Json::makeArray();
  for (const KeptLine& k : keptLines) {
    Json l = Json::makeObject();
    Json p = Json::makeArray();
    for (double v : k.xz) p.push(Json(std::round(v * 100) / 100));
    l.set("p", std::move(p));
    l.set("w", Json(k.words));
    lines.push(std::move(l));
  }
  all.set("lines", std::move(lines));
  plat::localStorage().setItem(DIMLINES_KEY, all.stringify());
}

bool NotesPanel::keepAsLine() {
  if (tape.size() < 6) return false;
  KeptLine k;
  for (size_t i = 0; i + 2 < tape.size(); i += 3) {
    k.xz.push_back(tape[i]);
    k.xz.push_back(tape[i + 2]);
  }
  k.words = t("ed.x26.dim.m", {{"n", std::round(tapeLength(tape) * 100) / 100}});
  keptLines.push_back(std::move(k));
  storeLines();
  measuring = false;
  tape.clear();
  again();
  return true;
}

void NotesPanel::clearLines() {
  keptLines.clear();
  storeLines();
  again();
}

// --- 2.6 lane x: end ---

void NotesPanel::snapPanel(const dom::El& into) {
  into.append(el("h3", "", t("ed.snap.title")), el("p", "ed-muted", t("ed.snap.hint")));
  const auto put = [this](const SnapSettings& now) {
    snap = now;
    plat::localStorage().setItem(SNAP_KEY, snap.toText());
    if (host.snapChanged) host.snapChanged(snap);
    again();
  };
  const auto flag = [&](const char* name, const std::string& words, bool is, const std::function<void(SnapSettings&)>& turn) {
    const SnapSettings now = snap;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-snap-flag") + (is ? " on" : ""), is ? "check" : "", words, "", [put, now, turn] {
      SnapSettings next = now;
      turn(next);
      put(next);
    });
    b.dataset("snap", name);
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  };
  flag("nodes", t("ed.snap.nodes"), snap.nodes, [](SnapSettings& s) { s.nodes = !s.nodes; });
  flag("corners", t("ed.snap.corners"), snap.corners, [](SnapSettings& s) { s.corners = !s.corners; });
  flag("lines", t("ed.snap.lines"), snap.lines, [](SnapSettings& s) { s.lines = !s.lines; });
  flag("edges", t("ed.snap.edges"), snap.edges, [](SnapSettings& s) { s.edges = !s.edges; });
  const auto steps = [&](const char* name, const std::string& label, double is, const std::vector<std::pair<double, std::string>>& choices, const std::function<void(SnapSettings&, double)>& set) {
    const dom::El r = el("div", "ed-row ed-snap-steps");
    r.dataset("snap", name);
    r.append(el("label", "", label));
    const dom::El row = el("div", "ed-choices");
    for (const auto& [value, words] : choices) {
      const SnapSettings now = snap;
      const double v = value;
      const dom::El b = iconButton(std::string("ed-choice") + (is == v ? " on" : ""), "", words, "", [put, now, set, v] {
        SnapSettings next = now;
        set(next, v);
        put(next);
      });
      b.setAttribute("aria-pressed", is == v ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  };
  steps("angle", t("ed.snap.angle"), snap.angle, {{0, t("ed.snap.off")}, {90, "90°"}, {15, "15°"}, {5, "5°"}}, [](SnapSettings& s, double v) { s.angle = v; });
  steps("grid", t("ed.snap.grid"), snap.grid, {{0, t("ed.snap.off")}, {0.1, "0.1 m"}, {0.5, "0.5 m"}, {1, "1 m"}}, [](SnapSettings& s, double v) { s.grid = v; });
}

std::string NotesPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void NotesPanel::again() {
  if (host.redraw) host.redraw();
}

void NotesPanel::beginMeasure() {
  measuring = true;
  roadHere = JS_NAN;
  tape.clear();
  again();
}

void NotesPanel::endMeasure() {
  measuring = false;
  roadHere = JS_NAN;
  tape.clear();
  again();
}

bool NotesPanel::tapped(double x, double y, double z) {
  if (!measuring) return false;
  tape.insert(tape.end(), {std::round(x * 100) / 100, std::round(y * 100) / 100, std::round(z * 100) / 100});
  // (a point on a road: how wide the road is there)
  roadHere = host.roadWidth ? host.roadWidth(x, z) : JS_NAN;
  again();
  return true;
}

std::string NotesPanel::measured() const {
  // (to a tenth of a metre; an area from three points on)
  std::string out = t("ed.measure.length", {{"n", std::round(tapeLength(tape) * 10) / 10}});
  // (S6, richer measuring) straight from the first point to the last, where the tape has a bend; how much higher the
  // last point lies, and the slope between them; the angle at the last bend
  const size_t n = tape.size() / 3;
  if (n >= 3) out += " · " + t("ed.measure.straight", {{"n", std::round(tapeStraight(tape) * 10) / 10}});
  const double rise = tapeRise(tape), slope = tapeSlope(tape), angle = tapeAngle(tape);
  if (n >= 2 && rise == rise && std::abs(rise) >= 0.05) out += " · " + t("ed.measure.rise", {{"n", std::round(rise * 10) / 10}});
  if (n >= 2 && slope == slope && std::abs(slope) >= 0.05) out += " · " + t("ed.measure.slope", {{"n", std::round(slope * 10) / 10}});
  if (angle == angle) out += " · " + t("ed.measure.angle", {{"n", std::round(angle)}});
  if (n >= 3) out += " · " + t("ed.measure.area", {{"n", std::round(tapeArea(tape))}});
  if (roadHere == roadHere) out += " · " + t("ed.measure.road", {{"n", std::round(roadHere * 10) / 10}});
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
  into.append(el("span", "ed-tool-words", tape.size() >= 6 ? measured() : roadHere == roadHere ? t("ed.measure.road", {{"n", std::round(roadHere * 10) / 10}}) : t("ed.measure.hint")));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] {
    if (tape.size() >= 3) tape.resize(tape.size() - 3);
    roadHere = JS_NAN;
    again();
  });
  back.disabled(tape.empty());
  const dom::El keep = iconButton("ed-tool-keep", "note", t("ed.measure.asNote"), "", [this] { keepAsNote(); });
  keep.disabled(tape.size() < 6);
  // (2.6 lane x: kept as a dimension line that stays on the picture)
  const dom::El line = iconButton("ed-tool-keepline", "measure", t("ed.x26.dim.keep"), "", [this] { keepAsLine(); });
  line.disabled(tape.size() < 6);
  into.append(back, keep, line, iconButton("ed-tool-cancel", "close", "", t("ed.closePanel"), [this] { endMeasure(); }));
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
  // --- 2.6 lane x: its kind (the colour of its pin), "to myself only", and – while a thing is selected – "about what
  //     is selected" (the note stands at the thing and leads to it) ---
  const auto catName = [this](const std::string& cat) { return t("ed.x26.note.cat." + (cat.empty() ? std::string("none") : cat)); };
  {
    const dom::El kinds = el("div", "ed-choices ed-note-cats");
    for (const std::string& cat : Editor::noteCats()) {
      const dom::El b = iconButton(std::string("ed-choice ed-note-cat ed-note-cat-") + (cat.empty() ? "none" : cat) + (newCat == cat ? " on" : ""), "", catName(cat), "", [this, cat] {
        newCat = cat;
        again();
      });
      b.dataset("cat", cat.empty() ? "none" : cat);
      b.setAttribute("aria-pressed", newCat == cat ? "true" : "false");
      kinds.append(b);
    }
    into.append(kinds);
    const dom::El own = iconButton(std::string("ed-wide ed-check ed-note-own") + (newOwn ? " on" : ""), newOwn ? "tickOn" : "tickOff", t("ed.x26.note.own"), "", [this] {
      newOwn = !newOwn;
      again();
    });
    own.setAttribute("aria-pressed", newOwn ? "true" : "false");
    into.append(own);
    if (ed.selected && ed.selected->editable()) {
      const dom::El of = iconButton(std::string("ed-wide ed-check ed-note-of") + (newOfSelected ? " on" : ""), newOfSelected ? "tickOn" : "tickOff", t("ed.x26.note.ofSel", {{"what", ed.selected->label}}), "", [this] {
        newOfSelected = !newOfSelected;
        again();
      });
      of.setAttribute("aria-pressed", newOfSelected ? "true" : "false");
      into.append(of);
    }
  }
  into.append(iconButton("ed-wide ed-check ed-note-add", "note", t("ed.note.add"), "", [this, input] {
    const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
    Editor& e = *host.editor;
    patch::Note n;
    n.x = at[0];
    n.z = at[1];
    n.text = input.value();
    n.cat = newCat;
    n.own = newOwn;
    if (newOfSelected && e.selected && e.selected->editable()) {
      // (about the thing: it stands where the thing is – a road: where it was met)
      n.of = patch::refToJson(e.selected->ref);
      n.x = e.selected->x;
      n.z = e.selected->z;
    }
    e.addNote(n);
    again();
  }));
  // --- 2.6 lane x: end ---
  into.append(iconButton("ed-wide ed-check ed-measure-begin", "measure", t("ed.measure.title"), "", [this] { beginMeasure(); }));
  // (2.6 lane x: the dimension lines that stay, taken away)
  if (!keptLines.empty()) into.append(iconButton("ed-wide ed-dimlines-clear", "close", t("ed.x26.dim.clear", {{"n", static_cast<double>(keptLines.size())}}), "", [this] { clearLines(); }));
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
    // --- 2.6 lane x: what it is about; its kind (a tap: the next kind); "to myself only" ---
    const patch::Note note = n;
    if (!note.cat.empty()) card.addClass("ed-note-cat-" + note.cat);
    card.dataset("cat", note.cat.empty() ? "none" : note.cat);
    if (note.of.isObject()) {
      const patch::Ref about = patch::refFromJson(note.of);
      const std::optional<Thing> thing = findThing(about, ed.world());
      card.append(el("span", "ed-muted ed-note-about", t("ed.x26.note.of", {{"what", thing && !thing->label.empty() ? thing->label : t(kindLabel(about.k))}})));
    }
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El state = iconButton(std::string("ed-note-state") + (done ? " on" : ""), done ? "check" : "", t(done ? "ed.note.done" : "ed.note.open"), "", [this, p, words, done] {
      host.editor->setNote(p, words, !done);
      again();
    });
    state.setAttribute("role", "switch");
    state.setAttribute("aria-checked", done ? "true" : "false");
    const dom::El kind = iconButton("ed-note-kind", "", catName(note.cat), "", [this, p, note] {
      const std::vector<std::string>& cats = Editor::noteCats();
      const size_t at = static_cast<size_t>(std::find(cats.begin(), cats.end(), note.cat) - cats.begin());
      patch::Note now = note;
      now.cat = cats[(at + 1) % cats.size()];
      host.editor->putNote(p, now);
      again();
    });
    const dom::El own = iconButton(std::string("ed-note-private") + (note.own ? " on" : ""), note.own ? "tickOn" : "tickOff", t("ed.x26.note.own"), "", [this, p, note] {
      patch::Note now = note;
      now.own = !note.own;
      host.editor->putNote(p, now);
      again();
    });
    own.setAttribute("role", "switch");
    own.setAttribute("aria-checked", note.own ? "true" : "false");
    acts.append(kind, own);
    // --- 2.6 lane x: end ---
    acts.append(state, iconButton("ed-note-goto", "goto", t("ed.pm.goto"), "", [this, x, z, note] {
                  if (host.goTo) host.goTo(x, z);
                  // (2.6 lane x: a note about a thing leads to the thing)
                  if (note.of.isObject())
                    if (const std::optional<Thing> thing = findThing(patch::refFromJson(note.of), host.editor->world())) {
                      host.editor->others.clear();
                      host.editor->select(thing);
                    }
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
    // (2.6 lane x: its kind's colour; one to the player alone has a dashed rim)
    if (!n.cat.empty()) o.cls = "note-" + n.cat;
    if (n.own) o.cls += std::string(o.cls.empty() ? "" : " ") + "note-own";
    out.push_back(std::move(o));
  }
  // (2.6 lane x: the dimension lines that stay, dimmed, each with its length)
  for (const KeptLine& k : keptLines) {
    ShellOutline o;
    o.xz = k.xz;
    o.closed = false;
    o.dashed = true;
    o.cls = "dim kept";
    o.label = k.words;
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
    if (tape.size() >= 6) o.label = t("ed.x26.dim.m", {{"n", std::round(tapeLength(tape) * 100) / 100}});  // (2.6 lane x)
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
