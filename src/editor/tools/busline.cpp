// SPDX-License-Identifier: AGPL-3.0-only
// The city buses' lines in the editor (editor/tools/busline.h – 2.5.0, lane z).
#include "editor/tools/busline.h"

#include <algorithm>
#include <cmath>
#include <memory>

#include "patch/format.h"

namespace fs::ed {

namespace {

Json members(std::initializer_list<std::pair<const char*, Json>> list) {
  Json o = Json::makeObject();
  for (const auto& [k, v] : list) o.set(k, v);
  return o;
}

}  // namespace

BusLineEditor::BusLineEditor(Editor& editor, patch::BusEdits& edits) : ed_(editor), be_(edits) {}

const patch::BusResult& BusLineEditor::now() {
  if (ed_.host().patches) be_.sync(*ed_.host().patches);
  return be_.result;
}

int BusLineEditor::stopNear(double x, double z, double reach) {
  if (!be_.base.stops) return -1;
  return patch::busPlaceNear(*be_.base.stops, x, z, reach);
}

std::optional<patch::LineCall> BusLineEditor::callFor(int place) {
  const StopsJson* s = be_.base.stops.get();
  if (!s || place < 0 || place >= static_cast<int>(s->places.size())) return std::nullopt;
  const auto& p = s->places[static_cast<size_t>(place)];
  if (!(std::get<2>(p) & STOP_FLAG_BUS)) return std::nullopt;
  return patch::LineCall{std::round(std::get<3>(p) * 100) / 100, std::round(std::get<4>(p) * 100) / 100, std::get<0>(p)};
}

bool BusLineEditor::runs(int line) {
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  return !r.lines->lines[static_cast<size_t>(line)].w.empty();
}

std::vector<int> BusLineEditor::linesNear(double x, double z, double reach, size_t max) {
  const patch::BusResult& r = now();
  std::vector<std::pair<double, int>> found;
  for (size_t i = 0; i < r.calls.size(); i++) {
    if (std::find(r.gone.begin(), r.gone.end(), static_cast<int>(i)) != r.gone.end()) continue;
    double best = reach;
    for (const patch::LineCall& c : r.calls[i]) best = std::min(best, std::hypot(c.x - x, c.z - z));
    if (best < reach) found.emplace_back(best, static_cast<int>(i));
  }
  std::sort(found.begin(), found.end());
  std::vector<int> out;
  for (const auto& f : found)
    if (out.size() < max) out.push_back(f.second);
  return out;
}

std::optional<Thing> BusLineEditor::lineThing(int line) {
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return std::nullopt;
  if (std::find(r.gone.begin(), r.gone.end(), line) != r.gone.end()) return std::nullopt;
  const BusLineJson& l = r.lines->lines[static_cast<size_t>(line)];
  Thing t;
  t.kind = "busline";
  t.ref = patch::busLineRef(r, line);
  const std::vector<patch::LineCall>& calls = r.calls[static_cast<size_t>(line)];
  if (!calls.empty()) {
    t.x = calls[0].x;
    t.z = calls[0].z;
    const double y = ed_.standAt(t.x, t.z);
    t.y = y == y ? y : 0;
  }
  t.record = members({{"ref", Json(l.ref)}, {"colour", Json(l.colour)}, {"to", Json(l.to)}});
  t.label = l.ref + (l.to.empty() ? "" : " → " + l.to);
  return t;
}

std::optional<Thing> BusLineEditor::find(const patch::Ref& ref) { return lineThing(patch::findBusLine(now(), ref)); }

std::string BusLineEditor::freeRef() {
  const patch::BusResult& r = now();
  for (int k = 1; k < 1000; k++) {
    const std::string ref = "B" + std::to_string(k);
    bool used = false;
    if (r.lines)
      for (const BusLineJson& l : r.lines->lines) used = used || l.ref == ref;
    if (!used) return ref;
  }
  return "B";
}

bool BusLineEditor::step(const std::string& label, const std::string& what, std::vector<patch::Op> ops, const patch::Ref& select) {
  if (ops.empty()) return false;
  Step s;
  s.label = label;
  s.what = what;
  s.ops = std::move(ops);
  return ed_.apply(std::move(s), select);
}

bool BusLineEditor::routes(const std::vector<patch::Op>& ops) {
  const patch::BusResult& r = now();
  if (!ed_.host().patches) return true;
  patch::PatchSet trial = *ed_.host().patches;
  auto doc = std::make_shared<patch::PatchDoc>();
  doc->id = "busTrial000";
  doc->ops = ops;
  trial.add(doc);
  const patch::BusResult t = patch::applyBusLines(trial, be_.base, be_.router);
  for (int b : t.broken)
    if (std::find(r.broken.begin(), r.broken.end(), b) == r.broken.end()) return false;
  return true;
}

bool BusLineEditor::addLine(const std::vector<int>& places, const std::string& ref, const std::string& colour, const patch::Headway& every, bool back, std::string* whyOut) {
  why.clear();
  std::vector<patch::LineCall> calls;
  for (int p : places)
    if (const std::optional<patch::LineCall> c = callFor(p)) calls.push_back(*c);
  if (calls.size() < 2 || calls.size() != places.size()) why = "stops";
  const std::string number = ref.empty() ? freeRef() : ref;
  const auto op = [&](std::vector<patch::LineCall> cs) {
    patch::Op o;
    o.op = "add";
    o.k = "busline";
    o.id = ed_.session.newThingId();
    const std::vector<patch::Headway> tt{every, every, every};
    o.v = members({{"ref", Json(number)}, {"colour", Json(colour)}, {"calls", patch::callsJson(cs)}, {"tt", patch::headwayJson(tt)}});
    return o;
  };
  std::vector<patch::Op> ops;
  if (why.empty()) {
    ops.push_back(op(calls));
    if (back) ops.push_back(op(std::vector<patch::LineCall>(calls.rbegin(), calls.rend())));
    if (!routes(ops)) why = "way";
  }
  if (!why.empty()) {
    if (whyOut) *whyOut = why;
    return false;
  }
  patch::Ref select;
  select.k = "busline";
  select.p = ed_.session.id + ":" + ops[0].id;
  select.name = number;
  return step("ed.step.busLine", number, std::move(ops), select);
}

bool BusLineEditor::setCalls(int line, const std::vector<patch::LineCall>& calls, std::string* whyOut) {
  why.clear();
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size()) || calls.size() < 2) {
    why = "stops";
    if (whyOut) *whyOut = why;
    return false;
  }
  patch::Op o;
  o.op = "set";
  o.t = patch::busLineRef(r, line);
  o.v = members({{"calls", patch::callsJson(calls)}});
  o.was = members({{"calls", patch::callsJson(r.calls[static_cast<size_t>(line)])}});
  if (!routes({o})) {
    why = "way";
    if (whyOut) *whyOut = why;
    return false;
  }
  const patch::Ref t = o.t;
  return step("ed.step.busLine", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, t);
}

bool BusLineEditor::removeCall(int line, int k) {
  const patch::BusResult& r = now();
  if (line < 0 || line >= static_cast<int>(r.calls.size())) return false;
  std::vector<patch::LineCall> calls = r.calls[static_cast<size_t>(line)];
  if (k < 0 || k >= static_cast<int>(calls.size()) || calls.size() <= 2) return false;
  calls.erase(calls.begin() + k);
  return setCalls(line, calls);
}

bool BusLineEditor::addCall(int line, int place) {
  const patch::BusResult& r = now();
  const std::optional<patch::LineCall> c = callFor(place);
  if (!c || line < 0 || line >= static_cast<int>(r.calls.size())) return false;
  const std::vector<patch::LineCall> now_ = r.calls[static_cast<size_t>(line)];
  for (const patch::LineCall& x : now_)
    if (std::hypot(x.x - c->x, x.z - c->z) < 1) return false;
  // (where it fits best: the shortest way over all of them)
  int bestAt = -1;
  double best = 1e300;
  for (size_t at = 0; at <= now_.size(); at++) {
    std::vector<patch::LineCall> cs = now_;
    cs.insert(cs.begin() + static_cast<long>(at), *c);
    const std::optional<patch::BusRoute> way = be_.router ? be_.router(cs) : std::nullopt;
    if (!way || way->metres.empty()) continue;
    if (way->metres.back() < best) {
      best = way->metres.back();
      bestAt = static_cast<int>(at);
    }
  }
  if (bestAt < 0) {
    why = "way";
    return false;
  }
  std::vector<patch::LineCall> cs = now_;
  cs.insert(cs.begin() + bestAt, *c);
  return setCalls(line, cs);
}

bool BusLineEditor::setHeadway(int line, const patch::Headway& every, int day) {
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::busLineRef(r, line);
  std::vector<patch::Headway> tt{every, every, every};
  // --- 2.6 lane n --- (one day type's timetable: the other two stay)
  const std::vector<patch::Headway>& had = r.headways[static_cast<size_t>(line)];
  if (day >= 0 && day < 3 && had.size() == 3) {
    tt = had;
    tt[static_cast<size_t>(day)] = every;
  }
  // --- lane n: end ---
  o.v = members({{"tt", patch::headwayJson(tt)}});
  o.was = members({{"tt", patch::headwayJson(r.headways[static_cast<size_t>(line)])}});
  // (a line of the map gets its calls with it: a timetable of its own counts on its stops as they are)
  if (r.ids[static_cast<size_t>(line)].rfind("n:", 0) == 0 && r.metres[static_cast<size_t>(line)].empty()) {
    if (r.calls[static_cast<size_t>(line)].size() < 2) return false;
    o.v.set("calls", patch::callsJson(r.calls[static_cast<size_t>(line)]));
  }
  const patch::Ref t = o.t;
  return step("ed.step.busLine", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, t);
}

bool BusLineEditor::setLine(int line, const std::string& key, const std::string& value) {
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size()) || (key != "ref" && key != "colour")) return false;
  const BusLineJson& l = r.lines->lines[static_cast<size_t>(line)];
  const std::string was = key == "ref" ? l.ref : l.colour;
  if (was == value || (key == "ref" && value.empty())) return false;
  patch::Op o;
  o.op = "set";
  o.t = patch::busLineRef(r, line);
  o.v = members({{key.c_str(), Json(value)}});
  o.was = members({{key.c_str(), Json(was)}});
  patch::Ref t = o.t;
  if (key == "ref") t.name = value;
  return step("ed.step.busLine", key == "ref" ? value : l.ref, {std::move(o)}, t);
}

bool BusLineEditor::deleteLine(int line) {
  const patch::BusResult& r = now();
  if (!r.lines || line < 0 || line >= static_cast<int>(r.lines->lines.size())) return false;
  patch::Op o;
  o.op = "del";
  o.t = patch::busLineRef(r, line);
  ed_.selected = std::nullopt;
  return step("ed.step.busLineDel", r.lines->lines[static_cast<size_t>(line)].ref, {std::move(o)}, patch::Ref());
}

}  // namespace fs::ed
