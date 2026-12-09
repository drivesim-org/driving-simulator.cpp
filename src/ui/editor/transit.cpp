// SPDX-License-Identifier: AGPL-3.0-only
// Rails, stops and lines on the screen (docs/EDITOR.md 5.8; N3, N4 – 2.4, lane t).
#include "ui/editor/transit.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

#include "core/js.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

std::string num(double v) { return jsNumberText(std::round(v * 10) / 10); }

/** a row of choices: label, each value with its words, which is on, what a press does */
template <class V>
void choices(const dom::El& into, const std::string& cls, const std::string& label, const std::vector<std::pair<V, std::string>>& list, const V& now, const std::function<void(const V&)>& press) {
  const dom::El r = el("div", "ed-row " + cls);
  r.append(el("label", "", label));
  const dom::El set = el("div", "ed-choices");
  for (const auto& [value, words] : list) {
    const bool is = value == now;
    const V v = value;
    const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", words, "", [press, v] { press(v); });
    b.setAttribute("aria-pressed", is ? "true" : "false");
    // (2.4 look: a line's colours – each dot in its colour; all six were white)
    if constexpr (std::is_same_v<V, std::string>)
      if (cls == "ed-tr-colour") b.style("color", value);
    set.append(b);
  }
  r.append(set);
  into.append(r);
}

/** a text field that says its value when it is changed */
dom::El textField(const std::string& cls, const std::string& value, const std::string& label, std::function<void(const std::string&)> changed) {
  const dom::El in = el("input", "ed-text " + cls);
  in.type("text");
  in.value(value);
  in.placeholder(label);
  in.setAttribute("maxlength", "60");
  in.setAttribute("aria-label", label);
  in.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  in.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  in.onchange([in, changed] { changed(in.value()); });
  return in;
}

const std::vector<std::string>& lineColours() {
  static const auto* list = new std::vector<std::string>{"#e3000f", "#0069b4", "#00954b", "#f39200", "#8e44ad", "#8b5a2b"};
  return *list;
}

}  // namespace

TransitUi::TransitUi(TransitUiHost host_) : host(std::move(host_)) {}

std::string TransitUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void TransitUi::again() {
  if (host.redraw) host.redraw();
}

RailEditor* TransitUi::rails() const { return host.rails ? host.rails() : nullptr; }

std::string TransitUi::whyText(const std::string& why) const {
  if (why == "short") return t("ed.tr.short");
  if (why == "twin") return t("ed.tr.twin");
  if (why == "way") return t("ed.tr.noWay");
  if (why == "stops") return t("ed.tr.needStops");
  if (why == "name") return t("ed.tr.noName");
  return t("ed.tr.nothing");
}

void TransitUi::begin(const std::string& what) {
  tool = what;
  points.clear();
  picked.clear();
  message.clear();
  again();
}

void TransitUi::cancel() {
  tool.clear();
  points.clear();
  picked.clear();
  message.clear();
  lineFor = -1;
  again();
}

bool TransitUi::finish() {
  RailEditor* re = rails();
  if (!re) return false;
  bool ok = false;
  std::string why;
  if (tool == "track") ok = re->addTrack(points, trackKind, wire, &why);
  else if (tool == "line") ok = re->addLine(picked, re->freeRef(), colour, every, back, &why);
  if (!ok) {
    message = whyText(why);
    again();
    return false;
  }
  tool.clear();
  points.clear();
  picked.clear();
  message.clear();
  again();
  return true;
}

bool TransitUi::tapped(double x, double y, double z) {
  RailEditor* re = rails();
  if (!re) return false;
  if (tool == "track") {
    const size_t n = points.size();
    if (n >= 2 && std::hypot(points[n - 2] - x, points[n - 1] - z) < 1) return true;
    points.push_back(std::round(x * 100) / 100);
    points.push_back(std::round(z * 100) / 100);
    message.clear();
    again();
    return true;
  }
  if (tool == "stop") {
    std::string name = host.streetName ? host.streetName(x, z) : "";
    if (name.empty()) name = t("ed.kind.stop");
    std::string why;
    if (!re->addStop(x, z, name, stopKind, stopLook, &why)) message = whyText(why);
    else {
      tool.clear();
      message.clear();
    }
    again();
    return true;
  }
  // (2.5.0, lane z: a point of a track moved – picked by a first tap, put where the second one is)
  if (tool == "point") {
    if (pointK < 0) {
      pointK = re->pointNear(pointPiece, x, z, std::max(12.0, host.reach ? host.reach() * 3 : 12));
      message = pointK < 0 ? t("ed.tr.noPoint") : "";
    } else {
      const int k = pointK;
      pointK = -1;
      if (!re->movePoint(pointPiece, k, x, z)) message = t("ed.tr.nothing");
      else {
        tool.clear();
        message.clear();
      }
    }
    again();
    return true;
  }
  if (tool == "line" || tool == "call") {
    const int place = re->stopNear(x, z, std::max(25.0, host.reach ? host.reach() * 3 : 25));
    if (place < 0) {
      message = t("ed.tr.noStop");
      again();
      return true;
    }
    message.clear();
    if (tool == "call") {
      if (!re->addCall(lineFor, place)) message = t("ed.tr.nothing");
      else tool.clear();
    } else if (picked.empty() || picked.back() != place)
      picked.push_back(place);
    again();
    return true;
  }
  if (!tool.empty()) return false;
  // nothing armed: a track or a stop where one taps beside the roads (on a road the road is meant – its sheet has "The track here")
  if (host.onRoad && host.onRoad(x, y, z)) return false;
  const double reach = std::clamp(host.reach ? host.reach() : 1.5, 0.8, 3.0);
  const int place = re->stopNear(x, z, reach + 1);
  if (place >= 0) {
    if (std::optional<Thing> th = re->stopThing(place)) {
      host.editor->select(std::move(*th));
      return true;
    }
  }
  const int piece = re->railNear(x, z, reach);
  if (piece >= 0) {
    if (std::optional<Thing> th = re->railThing(piece, x, y, z)) {
      host.editor->select(std::move(*th));
      return true;
    }
  }
  return false;
}

void TransitUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  std::string hint = tool == "point" ? t(pointK < 0 ? "ed.tr.pointHint" : "ed.tr.pointWhere") : tool == "track" ? t("ed.tr.trackHint") : tool == "stop" ? t("ed.tr.stopHint") : tool == "call" ? t("ed.tr.callHint") : t("ed.tr.lineHint", {{"n", static_cast<double>(picked.size())}});
  into.append(el("span", "ed-tool-words ed-tr-words", message.empty() ? hint : message));
  if (tool == "track" || tool == "line") {
    const dom::El undo = iconButton("ed-tool-back", "undo", "", t("ed.area.undoCorner"), [this] {
      if (tool == "track" && points.size() >= 2) points.resize(points.size() - 2);
      if (tool == "line" && !picked.empty()) picked.pop_back();
      message.clear();
      again();
    });
    undo.disabled(tool == "track" ? points.empty() : picked.empty());
    const dom::El done = iconButton("ed-done ed-tool-finish ed-tr-finish", "check", t("ed.finish"), "", [this] { finish(); });
    done.disabled(tool == "track" ? points.size() < 4 : picked.size() < 2);
    into.append(undo, done);
  }
  into.append(iconButton("ed-tool-cancel ed-tr-cancel", "close", "", t("ed.cancel"), [this] { cancel(); }));
}

void TransitUi::headwayRows(const dom::El& into, const patch::Headway& h, const std::function<void(const patch::Headway&)>& changed) {
  std::vector<std::pair<int, std::string>> evs;
  for (const int m : {5, 7, 10, 15, 20, 30, 60}) evs.emplace_back(m, t("ed.tr.minutes", {{"n", static_cast<double>(m)}}));
  choices<int>(into, "ed-tr-every", t("ed.tr.every"), evs, static_cast<int>(std::lround(h.every)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.every = v;
    changed(n);
  });
  std::vector<std::pair<int, std::string>> firsts, lasts;
  for (const int hr : {5, 6, 7, 8}) firsts.emplace_back(hr * 3600, t("ed.tr.hour", {{"n", static_cast<double>(hr)}}));
  for (const int hr : {18, 20, 22, 24}) lasts.emplace_back(hr * 3600, t("ed.tr.hour", {{"n", static_cast<double>(hr)}}));
  choices<int>(into, "ed-tr-first", t("ed.tr.from"), firsts, static_cast<int>(std::lround(h.from)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.from = v;
    changed(n);
  });
  choices<int>(into, "ed-tr-last", t("ed.tr.to"), lasts, static_cast<int>(std::lround(h.to)), [h, changed](const int& v) {
    patch::Headway n = h;
    n.to = v;
    changed(n);
  });
}

void TransitUi::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.tr.title")));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  RailEditor* re = rails();
  // ---- a new track
  into.append(el("p", "ed-park-head", t("ed.tr.newTrack")));
  choices<int>(into, "ed-tr-kind", t("ed.tr.kind"), {{RAIL_TRAM, t("ed.tr.tram")}, {RAIL_LIGHT, t("ed.tr.light")}, {RAIL_TRAIN, t("ed.tr.train")}}, trackKind, [this](const int& v) {
    trackKind = v;
    again();
  });
  choices<int>(into, "ed-tr-wire", t("ed.tr.wire"), {{1, t("ed.tr.yes")}, {0, t("ed.tr.no")}}, wire ? 1 : 0, [this](const int& v) {
    wire = v == 1;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-tr-track", "rail", t("ed.tr.newTrack"), "", [this] { begin("track"); }));
  // ---- a new stop
  into.append(el("p", "ed-park-head", t("ed.tr.newStop")));
  choices<int>(into, "ed-tr-calls", t("ed.tr.calls"), {{STOP_FLAG_TRAM, t("ed.tr.tram")}, {STOP_FLAG_BUS, t("ed.tr.bus")}, {STOP_FLAG_TRAM | STOP_FLAG_BUS, t("ed.tr.both")}}, stopKind, [this](const int& v) {
    stopKind = v;
    again();
  });
  {
    const dom::El r = el("div", "ed-row ed-tr-look");
    r.append(el("label", "", t("ed.tr.look")));
    const dom::El set = el("div", "ed-choices");
    for (const auto& [bit, name] : stopLooks()) {
      const int b = bit;
      const bool on = (stopLook & b) != 0;
      const dom::El btn = iconButton(std::string("ed-choice") + (on ? " on" : ""), "", t("ed.tr." + name), "", [this, b] {
        stopLook ^= b;
        again();
      });
      btn.setAttribute("aria-pressed", on ? "true" : "false");
      set.append(btn);
    }
    r.append(set);
    into.append(r);
  }
  into.append(iconButton("ed-wide ed-check ed-tr-stop", "stop", t("ed.tr.newStop"), "", [this] { begin("stop"); }));
  // ---- a new line
  into.append(el("p", "ed-park-head", t("ed.tr.newLine")));
  headwayRows(into, every, [this](const patch::Headway& h) {
    every = h;
    again();
  });
  {
    std::vector<std::pair<std::string, std::string>> cs;
    for (const std::string& c : lineColours()) cs.emplace_back(c, "●");
    choices<std::string>(into, "ed-tr-colour", t("ed.tr.colour"), cs, colour, [this](const std::string& v) {
      colour = v;
      again();
    });
  }
  choices<int>(into, "ed-tr-back", t("ed.tr.back"), {{1, t("ed.tr.yes")}, {0, t("ed.tr.no")}}, back ? 1 : 0, [this](const int& v) {
    back = v == 1;
    again();
  });
  into.append(iconButton("ed-wide ed-check ed-tr-line", "line", t("ed.tr.newLine"), "", [this] { begin("line"); }));
  // ---- the lines there are
  if (!re) return;
  const patch::TransitResult& r = re->now();
  if (!r.lines || r.lines->lines.empty()) return;
  into.append(el("p", "ed-park-head", t("ed.tr.lines")));
  const dom::El list = el("div", "ed-actions ed-wrap ed-tr-lines");
  for (size_t i = 0; i < r.lines->lines.size(); i++) {
    const LineJson& l = r.lines->lines[i];
    if (l.stops.empty() && std::find(r.broken.begin(), r.broken.end(), static_cast<int>(i)) == r.broken.end()) continue;
    const int li = static_cast<int>(i);
    list.append(iconButton("ed-choice ed-tr-lineBtn", "", t("ed.tr.lineOf", {{"ref", l.ref}, {"to", l.to}}), "", [this, li] {
      RailEditor* e = rails();
      if (!e) return;
      if (std::optional<Thing> th = e->lineThing(li)) {
        host.editor->select(std::move(*th));
        if (host.goTo) host.goTo(host.editor->selected->x, host.editor->selected->z);
      }
    }));
  }
  into.append(list);
}

void TransitUi::railInspector(const dom::El& into, const Thing& thing) {
  RailEditor* re = rails();
  if (!re) return;
  const patch::TransitResult& r = re->now();
  const int piece = patch::findRail(r, thing.ref);
  if (piece < 0) return;
  const RailJson& rj = (*r.rails)[static_cast<size_t>(piece)];
  if (!message.empty()) into.append(el("p", "ed-message", message));
  choices<int>(into, "ed-tr-kind", t("ed.tr.kind"), {{RAIL_TRAM, t("ed.tr.tram")}, {RAIL_LIGHT, t("ed.tr.light")}, {RAIL_TRAIN, t("ed.tr.train")}}, rj.k, [this, piece](const int& v) {
    message = rails()->setTrack(piece, "k", v) ? "" : t("ed.tr.nothing");
    again();
  });
  choices<int>(into, "ed-tr-wire", t("ed.tr.wire"), {{1, t("ed.tr.yes")}, {0, t("ed.tr.no")}}, rj.e && *rj.e ? 1 : 0, [this, piece](const int& v) {
    message = rails()->setTrack(piece, "e", v) ? "" : t("ed.tr.nothing");
    again();
  });
  const dom::El acts = el("div", "ed-actions ed-wrap ed-tr-acts");
  const bool twin = re->twinOf(piece) >= 0;
  acts.append(iconButton("ed-wide ed-tr-double", "rail", t(twin ? "ed.tr.single" : "ed.tr.second"), "", [this, piece, twin] {
    std::string why;
    const bool ok = twin ? rails()->singleTrack(piece) : rails()->secondTrack(piece, &why);
    message = ok ? "" : why == "short" ? t("ed.tr.tooShort") : whyText(why);
    again();
  }));
  acts.append(iconButton("ed-wide ed-tr-heights", "ramp", t("ed.tr.heights"), "", [this, piece] {
    message = rails()->layHeights(piece) ? "" : t("ed.tr.nothing");
    again();
  }));
  // (2.5.0, lane z: a point of its line moved – the track bends there)
  acts.append(iconButton("ed-wide ed-tr-point", "move", t("ed.tr.movePoint"), "", [this, piece] {
    pointPiece = piece;
    pointK = -1;
    begin("point");
  }));
  into.append(acts);
  // a bridge of its own: here (around where it was tapped), its ends moved, none
  const std::vector<patch::RailDeck> decks = re->decks(piece);
  const double s = thing.record.at("s").asNum();
  if (decks.empty()) {
    into.append(iconButton("ed-wide ed-tr-bridge", "road", t("ed.tr.bridge"), "", [this, piece, s] {
      message = rails()->bridge(piece, (s == s ? s : 0) - 25, (s == s ? s : 0) + 25) ? "" : t("ed.tr.nothing");
      again();
    }));
  } else {
    const patch::RailDeck d = decks[0];
    const auto stepper = [&](const std::string& cls, const std::string& label, double v, std::function<void(double)> set) {
      const dom::El row = el("div", "ed-row " + cls);
      row.append(el("label", "", label + " · " + num(v) + " m"));
      const dom::El set2 = el("div", "ed-choices");
      set2.append(iconButton("ed-choice", "", "−10 m", "", [set, v] { set(v - 10); }), iconButton("ed-choice", "", "+10 m", "", [set, v] { set(v + 10); }));
      row.append(set2);
      into.append(row);
    };
    stepper("ed-tr-from", t("ed.tr.bridgeFrom"), d.s0, [this, piece, d](double v) {
      message = rails()->bridge(piece, v, d.s1) ? "" : t("ed.tr.nothing");
      again();
    });
    stepper("ed-tr-to", t("ed.tr.bridgeTo"), d.s1, [this, piece, d](double v) {
      message = rails()->bridge(piece, d.s0, v) ? "" : t("ed.tr.nothing");
      again();
    });
    into.append(iconButton("ed-wide ed-tr-nobridge", "delete", t("ed.tr.noBridge"), "", [this, piece] {
      message = rails()->bridge(piece, 0, 0) ? "" : t("ed.tr.nothing");
      again();
    }));
  }
  // the lines on it
  std::string list;
  for (int l : re->linesOn(piece)) {
    const std::string& ref = r.lines->lines[static_cast<size_t>(l)].ref;
    if (list.find(ref) == std::string::npos) list += (list.empty() ? "" : ", ") + ref;
  }
  into.append(el("small", "ed-muted ed-tr-on", list.empty() ? t("ed.tr.noLines") : t("ed.tr.linesOn", {{"list", list}})));
  into.append(iconButton("ed-wide ed-danger ed-tr-delete", "delete", t("ed.tr.deleteTrack"), "", [this, piece] {
    message.clear();
    rails()->deleteTrack(piece);
    again();
  }));
}

void TransitUi::stopInspector(const dom::El& into, const Thing& thing) {
  RailEditor* re = rails();
  if (!re) return;
  const patch::TransitResult& r = re->now();
  const int place = patch::findStop(r, thing.ref);
  if (place < 0) return;
  const auto& pl = r.stops->places[static_cast<size_t>(place)];
  if (!message.empty()) into.append(el("p", "ed-message", message));
  {
    const dom::El row = el("div", "ed-row ed-tr-name");
    row.append(el("label", "", t("ed.tr.name")));
    row.append(textField("ed-tr-nameIn", std::get<0>(pl), t("ed.tr.name"), [this, place](const std::string& v) {
      message = rails()->renameStop(place, v) ? "" : t("ed.tr.noName");
      again();
    }));
    into.append(row);
  }
  const int look = thing.record.at("look").isNumber() ? static_cast<int>(thing.record.at("look").number) : 0;
  const dom::El row = el("div", "ed-row ed-tr-look");
  row.append(el("label", "", t("ed.tr.look")));
  const dom::El set = el("div", "ed-choices");
  for (const auto& [bit, name] : stopLooks()) {
    const int b = bit;
    const bool on = (look & b) != 0;
    const dom::El btn = iconButton(std::string("ed-choice ed-tr-look-") + name + (on ? " on" : ""), "", t("ed.tr." + name), "", [this, place, b, on] {
      message = rails()->setLook(place, b, !on) ? "" : t("ed.tr.nothing");
      again();
    });
    btn.setAttribute("aria-pressed", on ? "true" : "false");
    set.append(btn);
  }
  row.append(set);
  into.append(row);
  std::string list;
  for (int l : re->linesAt(place)) {
    const std::string& ref = r.lines->lines[static_cast<size_t>(l)].ref;
    if (list.find(ref) == std::string::npos) list += (list.empty() ? "" : ", ") + ref;
  }
  into.append(el("small", "ed-muted ed-tr-calling", list.empty() ? t("ed.tr.noLines") : t("ed.tr.linesOn", {{"list", list}})));
  into.append(iconButton("ed-wide ed-danger ed-tr-deleteStop", "delete", t("ed.tr.deleteStop"), "", [this, place] {
    message.clear();
    rails()->deleteStop(place);
    again();
  }));
}

void TransitUi::lineInspector(const dom::El& into, const Thing& thing) {
  RailEditor* re = rails();
  if (!re) return;
  const patch::TransitResult& r = re->now();
  const int line = patch::findLine(r, thing.ref);
  if (line < 0) return;
  const LineJson& l = r.lines->lines[static_cast<size_t>(line)];
  if (!message.empty()) into.append(el("p", "ed-message", message));
  if (std::find(r.broken.begin(), r.broken.end(), line) != r.broken.end()) into.append(el("p", "ed-message ed-tr-broken", t("ed.tr.broken")));
  {
    const dom::El row = el("div", "ed-row ed-tr-ref");
    row.append(el("label", "", t("ed.tr.ref")));
    row.append(textField("ed-tr-refIn", l.ref, t("ed.tr.ref"), [this, line](const std::string& v) {
      message = rails()->setLine(line, "ref", v) ? "" : t("ed.tr.nothing");
      again();
    }));
    into.append(row);
  }
  {
    std::vector<std::pair<std::string, std::string>> cs;
    for (const std::string& c : lineColours()) cs.emplace_back(c, "●");
    choices<std::string>(into, "ed-tr-colour", t("ed.tr.colour"), cs, l.colour, [this, line](const std::string& v) {
      message = rails()->setLine(line, "colour", v) ? "" : t("ed.tr.nothing");
      again();
    });
  }
  // its stops: each can be taken out
  into.append(el("p", "ed-park-head", t("ed.tr.stops")));
  const std::vector<patch::LineCall>& calls = r.calls[static_cast<size_t>(line)];
  const dom::El list = el("div", "ed-tr-calls");
  for (size_t k = 0; k < calls.size(); k++) {
    const int kk = static_cast<int>(k);
    const dom::El row = el("div", "ed-row ed-tr-call");
    row.append(el("span", "", std::to_string(k + 1) + ". " + (calls[k].name.empty() ? t("ed.kind.stop") : calls[k].name)));
    if (askLine == line && askCall == kk) {
      // asked: with or without the stop itself
      const dom::El ask = el("div", "ed-actions ed-wrap ed-tr-ask");
      ask.append(el("small", "", t("ed.tr.removeAsk", {{"name", calls[k].name}})));
      ask.append(iconButton(std::string("ed-choice ed-tr-withStop") + (askWithStop ? " on" : ""), askWithStop ? "tickOn" : "tickOff", t("ed.tr.withStop"), "", [this] {
        askWithStop = !askWithStop;
        again();
      }));
      ask.append(iconButton("ed-danger ed-tr-removeOk", "check", t("ed.tr.ok"), "", [this, line, kk] {
        message = rails()->removeCall(line, kk, askWithStop) ? "" : t("ed.tr.nothing");
        askLine = askCall = -1;
        again();
      }));
      ask.append(iconButton("ed-tr-removeNo", "close", "", t("ed.cancel"), [this] {
        askLine = askCall = -1;
        again();
      }));
      row.append(ask);
    } else if (calls.size() > 2) {
      row.append(iconButton("ed-small ed-tr-remove", "delete", "", t("ed.tr.remove"), [this, line, kk] {
        askLine = line;
        askCall = kk;
        askWithStop = false;
        again();
      }));
    }
    list.append(row);
  }
  into.append(list);
  into.append(iconButton("ed-wide ed-tr-addCall", "add", t("ed.tr.addCall"), "", [this, line] {
    lineFor = line;
    begin("call");
  }));
  // its timetable: the map's, or every n minutes
  const std::vector<patch::Headway>& h = r.headways[static_cast<size_t>(line)];
  into.append(el("p", "ed-park-head", t("ed.tr.timetable")));
  if (h.empty()) into.append(el("small", "ed-muted", t("ed.tr.mapTimes")));
  // --- 2.6 lane n --- (a timetable per day type: every day alike, or Monday to Friday, Saturday, Sundays by themselves)
  choices<int>(into, "ed-tr-day", t("ed.n26.bus.days"), {{-1, t("ed.n26.bus.all")}, {0, t("ed.n26.bus.week")}, {1, t("ed.n26.bus.sat")}, {2, t("ed.n26.bus.sun")}}, day, [this](const int& v) {
    day = v;
    again();
  });
  const bool differ = h.size() == 3 && (h[0].every != h[1].every || h[0].from != h[1].from || h[0].to != h[1].to || h[0].every != h[2].every || h[0].from != h[2].from || h[0].to != h[2].to);
  if (day < 0 && differ) into.append(el("small", "ed-muted ed-tr-differ", t("ed.n26.bus.differ")));
  const int shown = day >= 0 && h.size() == 3 ? day : 0;
  headwayRows(into, h.empty() ? every : h[static_cast<size_t>(shown)], [this, line](const patch::Headway& n) {
    message = rails()->setHeadway(line, n, day) ? "" : t("ed.tr.nothing");
    again();
  });
  // --- lane n: end ---
  into.append(iconButton("ed-wide ed-danger ed-tr-deleteLine", "delete", t("ed.tr.deleteLine"), "", [this, line] {
    message.clear();
    rails()->deleteLine(line);
    again();
  }));
}

void TransitUi::roadExtra(const dom::El& into, const Thing& thing) {
  if (thing.kind != "edge") return;
  RailEditor* re = rails();
  if (!re) return;
  const int piece = re->railNear(thing.x, thing.z, 4);
  if (piece < 0) return;
  const double x = thing.x, y = thing.y, z = thing.z;
  into.append(iconButton("ed-wide ed-tr-here", "rail", t("ed.tr.trackHere"), "", [this, piece, x, y, z] {
    if (std::optional<Thing> th = rails()->railThing(piece, x, y, z)) host.editor->select(std::move(*th));
  }));
}

std::vector<ShellOutline> TransitUi::outlines() const {
  std::vector<ShellOutline> out;
  RailEditor* re = rails();
  // (2.5.0, lane z: the point picked to be moved)
  if (tool == "point" && pointK >= 0 && re) {
    const patch::TransitResult& r = re->now();
    if (r.rails && pointPiece >= 0 && pointPiece < static_cast<int>(r.rails->size())) {
      const std::vector<double>& p = (*r.rails)[static_cast<size_t>(pointPiece)].p;
      if (static_cast<size_t>(pointK) * 3 + 2 < p.size()) {
        ShellOutline o;
        o.pin = true;
        o.active = true;
        o.xz = {p[static_cast<size_t>(pointK) * 3], p[static_cast<size_t>(pointK) * 3 + 2]};
        out.push_back(std::move(o));
      }
    }
  }
  if (tool == "track" && !points.empty()) {
    ShellOutline o;
    o.active = true;
    o.closed = false;
    o.corners = true;
    if (re && points.size() >= 4) {
      const std::vector<double> line = re->trackLine(points);
      for (size_t i = 0; i + 2 < line.size(); i += 3) o.xz.insert(o.xz.end(), {line[i], line[i + 2]});
      out.push_back(o);
      ShellOutline taps;
      taps.closed = false;
      taps.corners = true;
      taps.dashed = true;
      taps.xz = points;
      out.push_back(std::move(taps));
    } else {
      o.xz = points;
      out.push_back(std::move(o));
    }
  }
  if (!re) return out;
  const patch::TransitResult& r = re->now();
  for (const int p : picked)
    if (r.stops && p >= 0 && p < static_cast<int>(r.stops->places.size())) {
      ShellOutline pin;
      pin.pin = true;
      pin.active = true;
      pin.xz = {std::get<3>(r.stops->places[static_cast<size_t>(p)]), std::get<4>(r.stops->places[static_cast<size_t>(p)])};
      out.push_back(std::move(pin));
    }
  const std::optional<Thing>& sel = host.editor->selected;
  if (!sel) return out;
  if (sel->kind == "rail" && r.rails) {
    const int piece = patch::findRail(r, sel->ref);
    if (piece >= 0) {
      ShellOutline o;
      o.active = true;
      o.closed = false;
      const std::vector<double>& p = (*r.rails)[static_cast<size_t>(piece)].p;
      for (size_t i = 0; i + 2 < p.size(); i += 3) o.xz.insert(o.xz.end(), {p[i], p[i + 2]});
      out.push_back(std::move(o));
    }
  } else if (sel->kind == "line" && r.lines && r.rails) {
    const int line = patch::findLine(r, sel->ref);
    if (line >= 0) {
      ShellOutline o;
      o.closed = false;
      o.dashed = true;
      o.active = true;
      for (const auto& [p, d] : r.lines->lines[static_cast<size_t>(line)].paths) {
        if (p < 0 || p >= static_cast<int>(r.rails->size())) continue;
        const std::vector<double>& pts = (*r.rails)[static_cast<size_t>(p)].p;
        const size_t n = pts.size() / 3;
        for (size_t i = 0; i < n; i++) {
          const size_t k = d > 0 ? i : n - 1 - i;
          o.xz.insert(o.xz.end(), {pts[k * 3], pts[k * 3 + 2]});
        }
      }
      out.push_back(std::move(o));
      for (const patch::LineCall& c : r.calls[static_cast<size_t>(line)]) {
        ShellOutline pin;
        pin.pin = true;
        pin.xz = {c.x, c.z};
        out.push_back(std::move(pin));
      }
    }
  }
  return out;
}

}  // namespace fs::ed
