// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/lessons.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/tools/lesson.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

/** a switch: a button that is on or off */
dom::El toggle(const std::string& cls, bool on, const std::string& words, std::function<void()> run) {
  const dom::El b = iconButton(cls + " ed-check" + (on ? " on" : ""), on ? "check" : "", words, "", std::move(run));
  b.setAttribute("role", "switch");
  b.setAttribute("aria-checked", on ? "true" : "false");
  return b;
}

}  // namespace

LessonsUi::LessonsUi(LessonsHost host_) : host(std::move(host_)) {}

std::string LessonsUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void LessonsUi::again() {
  if (host.redraw) host.redraw();
}

const std::vector<std::string>& LessonsUi::vehicleKinds() {
  static const std::vector<std::string> kinds = {"car", "carTrailer", "motorcycle", "lightTruck", "minibus", "bus", "truck", "semi", "tractor"};
  return kinds;
}

const patch::LessonRule* LessonsUi::findLesson(const std::string& id) const {
  return id.empty() ? nullptr : host.editor->content().lesson(id);
}

const patch::TestPlaceRule* LessonsUi::findPlace(const std::string& id) const {
  return id.empty() ? nullptr : host.editor->content().place(id);
}

void LessonsUi::change(const patch::LessonRule& l) {
  message.clear();
  if (!host.editor->putLesson(l)) message = t("ed.les.cannot");
  again();
}

void LessonsUi::changePlace(const patch::TestPlaceRule& p) {
  message.clear();
  if (!host.editor->putTestPlace(p)) message = t("ed.les.notOn");
  again();
}

dom::El LessonsUi::textInput(const std::string& cls, const std::string& value, const std::string& label, size_t max, bool lines, std::function<void(const std::string&)> done) const {
  const dom::El input = el(lines ? "textarea" : "input", "ed-text " + cls);
  if (!lines) input.type("text");
  input.value(value);
  input.placeholder(label);
  input.setAttribute("maxlength", std::to_string(max));
  input.setAttribute("aria-label", label);
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  input.onchange([input, done] { done(input.value()); });
  return input;
}

// --- the panel ------------------------------------------------------------------------------------------

void LessonsUi::panel(const dom::El& into) {
  if (const patch::TestPlaceRule* p = findPlace(place)) {
    placeSheet(into, *p);
    return;
  }
  place.clear();
  if (const patch::LessonRule* l = findLesson(lesson)) {
    lessonSheet(into, *l);
    return;
  }
  lesson.clear();
  listPanel(into);
}

void LessonsUi::listPanel(const dom::El& into) {
  Editor& ed = *host.editor;
  const patch::Content& content = ed.content();
  into.append(el("h3", "", t("ed.les.title")));
  into.append(iconButton("ed-wide ed-check ed-les-new", "lesson", t("ed.les.new"), "", [this] {
    size_t n = 1;
    for (const patch::LessonRule& r : host.editor->content().lessons) n += r.replaces.empty() ? 1 : 0;
    patch::LessonRule l = patch::newLesson(Editor::newContentId("u-"), t("ed.les.unnamed", {{"n", static_cast<double>(n)}}));
    const std::string id = l.id;
    if (host.editor->putLesson(std::move(l))) lesson = id;
    again();
  }));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // the lessons of the patches (new ones)
  for (size_t i = content.lessons.size(); i-- > 0;) {
    const patch::LessonRule& r = content.lessons[i];
    if (!r.replaces.empty() || r.p.empty()) continue;
    const std::string id = r.id, p = r.p;
    const dom::El card = el("div", "ed-card ed-les");
    card.dataset("lesson", id);
    card.append(el("span", "ed-card-title", r.title.empty() ? id : r.title));
    card.append(el("small", "ed-muted", t("ed.les.k." + r.kind)));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(iconButton("ed-les-open", "edit", t("ed.les.open"), "", [this, id] {
                  lesson = id;
                  message.clear();
                  again();
                }),
                iconButton("ed-les-play", "play", t("ed.les.play"), "", [this, id] {
                  if (host.play) host.play(id);
                }),
                iconButton("ed-danger ed-les-delete", "delete", "", t("ed.delete"), [this, p] {
                  host.editor->removeLesson(p);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
  // the test places
  into.append(el("h3", "ed-les-places-title", t("ed.les.places")));
  into.append(iconButton("ed-wide ed-check ed-les-newplace", "yard", t("ed.les.newPlace"), "", [this] {
    const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
    const patch::TestPlaceRule p = patch::newTestPlace(Editor::newContentId("y-"), t("ed.les.placeName", {{"n", static_cast<double>(host.editor->content().places.size() + 1)}}), at[0], at[1]);
    const std::string id = p.id;
    if (host.editor->putTestPlace(p)) place = id;
    again();
  }));
  for (const patch::TestPlaceRule& r : content.places) {
    const std::string id = r.id;
    const double x = r.x, z = r.z;
    const dom::El b = iconButton("ed-wide ed-les-place", "yard", (r.name.empty() ? id : r.name) + " · " + t("ed.les.size", {{"l", std::round(r.len)}, {"w", std::round(r.wid)}}), "", [this, id, x, z] {
      place = id;
      message.clear();
      if (host.goTo) host.goTo(x, z);
      again();
    });
    b.dataset("place", id);
    into.append(b);
  }
  // the game's own: offered or not, changed, as in the game
  const std::vector<std::pair<std::string, std::string>> own = host.ownLessons ? host.ownLessons() : std::vector<std::pair<std::string, std::string>>();
  if (!own.empty()) into.append(el("h3", "ed-les-own-title", t("ed.les.own")));
  for (const auto& [id, title] : own) {
    const patch::LessonRule* change = nullptr;
    for (const patch::LessonRule& r : content.lessons)
      if (r.replaces == id) change = &r;
    const bool off = change && change->off;
    const std::string lessonId = id, p = change ? change->p : std::string();
    const dom::El card = el("div", std::string("ed-card ed-les ed-les-own") + (off ? " ed-les-off" : ""));
    card.dataset("own", id);
    card.append(el("span", "ed-card-title", change && !off && !change->title.empty() ? change->title : title));
    if (change && !off) card.append(el("small", "ed-muted", t("ed.route.changed")));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(toggle("ed-les-offered", !off, t("ed.route.offered"), [this, lessonId, p, off] {
      if (off) host.editor->removeLesson(p);
      else {
        if (!p.empty()) host.editor->removeLesson(p);
        patch::LessonRule r;
        r.id = r.replaces = lessonId;
        r.off = true;
        host.editor->putLesson(std::move(r));
      }
      again();
    }));
    if (!off)
      acts.append(iconButton("ed-les-change", "edit", t("ed.les.change"), "", [this, lessonId, p] {
        if (p.empty() && host.ownLesson) {
          patch::LessonRule r = host.ownLesson(lessonId);
          r.id = r.replaces = lessonId;
          if (!host.editor->putLesson(std::move(r))) {
            message = t("ed.les.cannot");
            again();
            return;
          }
        }
        lesson = lessonId;
        again();
      }));
    if (change && !off)
      acts.append(iconButton("ed-les-asGame", "undo", t("ed.route.asGame"), "", [this, p] {
        host.editor->removeLesson(p);
        again();
      }));
    card.append(acts);
    into.append(card);
  }
}

// --- a lesson's sheet -------------------------------------------------------------------------------------

void LessonsUi::lessonSheet(const dom::El& into, const patch::LessonRule& l) {
  const patch::LessonRule now = l;
  into.append(iconButton("ed-wide ed-les-back", "back", t("ed.les.all"), "", [this] {
    lesson.clear();
    message.clear();
    again();
  }));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // the words
  into.append(el("label", "ed-label", t("ed.les.name")));
  into.append(textInput("ed-les-name", l.title, t("ed.les.name"), 120, false, [this, now](const std::string& v) {
    patch::LessonRule next = now;
    next.title = v;
    change(next);
  }));
  into.append(el("label", "ed-label", t("ed.les.intro")));
  into.append(textInput("ed-les-intro", l.intro, t("ed.les.intro"), 1200, true, [this, now](const std::string& v) {
    patch::LessonRule next = now;
    next.intro = v;
    change(next);
  }));
  // what it is
  into.append(el("label", "ed-label", t("ed.les.kind")));
  {
    const dom::El kinds = el("div", "ed-actions ed-wrap ed-les-kinds");
    for (const std::string k : {"route", "exam", "yard", "place"}) {
      const dom::El b = toggle("ed-les-kind", l.kind == k, t("ed.les.k." + k), [this, now, k] {
        patch::LessonRule next = now;
        if (next.kind == k) return;
        next.kind = k;
        // (what the kind needs, as a start)
        if ((k == "route" || k == "exam") && next.targets.empty() && next.route.empty()) next.targets = {"rbl", "home"};
        if (k == "yard" && next.drills.empty() && next.tasks.empty()) next.drills = {"parallel"};
        if (k == "place" && next.yard.empty() && !host.editor->content().places.empty()) next.yard = host.editor->content().places.back().id;
        change(next);
      });
      b.dataset("kind", k);
      kinds.append(b);
    }
    into.append(kinds);
  }
  if (l.kind == "route" || l.kind == "exam") {
    // the steps, in order: each taken out by a tap
    into.append(el("label", "ed-label", t("ed.les.steps", {{"n", static_cast<double>(l.targets.size())}})));
    const dom::El steps = el("div", "ed-actions ed-wrap ed-les-steps");
    for (size_t i = 0; i < l.targets.size(); i++) {
      const dom::El b = iconButton("ed-les-step", "close", std::to_string(i + 1) + " · " + t("ed.les.t." + l.targets[i]), t("ed.delete"), [this, now, i] {
        patch::LessonRule next = now;
        if (i < next.targets.size()) next.targets.erase(next.targets.begin() + static_cast<long>(i));
        change(next);
      });
      b.dataset("step", l.targets[i]);
      steps.append(b);
    }
    into.append(steps);
    into.append(el("label", "ed-label", t("ed.les.addStep")));
    const dom::El add = el("div", "ed-actions ed-wrap ed-les-add");
    for (const std::string& k : patch::LESSON_TARGETS) {
      const dom::El b = iconButton("ed-les-addstep", "add", t("ed.les.t." + k), "", [this, now, k] {
        patch::LessonRule next = now;
        if (next.targets.size() < 12) next.targets.push_back(k);
        change(next);
      });
      b.dataset("target", k);
      b.disabled(l.targets.size() >= 12);
      add.append(b);
    }
    into.append(add);
    // a set route driven first (an exam route)
    into.append(el("label", "ed-label", t("ed.les.route")));
    const dom::El routes = el("div", "ed-actions ed-wrap ed-les-routes");
    routes.append(toggle("ed-les-route", l.route.empty() && l.way.empty(), t("ed.les.noRoute"), [this, now] {
      patch::LessonRule next = now;
      next.route.clear();
      next.way.clear();  // (2.6.x lane editor)
      change(next);
    }));
    for (const auto& [id, name] : host.routes ? host.routes() : std::vector<std::pair<std::string, std::string>>()) {
      const std::string rid = id;
      const dom::El b = toggle("ed-les-route", l.route == id && l.way.empty(), name, [this, now, rid] {
        patch::LessonRule next = now;
        next.route = rid;
        next.way.clear();  // (2.6.x lane editor)
        change(next);
      });
      b.dataset("route", id);
      routes.append(b);
    }
    into.append(routes);
    // --- 2.6.x lane editor: a route of its own, drawn (or tapped) for this lesson alone ---
    if (host.drawRoute) {
      const dom::El own = el("div", "ed-actions ed-wrap ed-les-own");
      const auto draw = [this, now] {
        host.drawRoute([this, now](std::vector<patch::RoutePlace> places) {
          if (places.size() < 2) return;
          patch::LessonRule next = now;
          next.way = std::move(places);
          next.route.clear();
          reopen = true;
          change(next);
        });
      };
      const dom::El b = toggle("ed-les-ownroute", !l.way.empty(),
                               l.way.empty() ? t("ed.e26.les.ownRoute") : t("ed.e26.les.ownRouteN", {{"n", static_cast<double>(l.way.size())}}), draw);
      own.append(b);
      if (!l.way.empty()) own.append(iconButton("ed-les-ownroute-again", "route", t("ed.e26.les.drawAgain"), "", draw));
      into.append(own);
    }
    // --- 2.6.x lane editor: end ---
  }
  if (l.kind == "yard") {
    into.append(el("label", "ed-label", t("ed.les.tasks")));
    const dom::El tasks = el("div", "ed-actions ed-wrap ed-les-drills");
    for (const std::string& d : patch::LESSON_DRILLS) {
      const bool on = std::find(l.drills.begin(), l.drills.end(), d) != l.drills.end();
      const dom::El b = toggle("ed-les-drill", on, d == "exam" ? t("ed.les.drillExam") : host.drillName ? host.drillName(d) : d, [this, now, d, on] {
        patch::LessonRule next = now;
        if (on) std::erase(next.drills, d);
        else if (next.drills.size() < 8) next.drills.push_back(d);
        next.tasks.clear();
        change(next);
      });
      b.dataset("drill", d);
      tasks.append(b);
    }
    // (the tasks of class CE: on the map's own yard only)
    if (l.yard.empty())
      for (const std::string& k : patch::LESSON_TASKS) {
        const bool on = std::find(l.tasks.begin(), l.tasks.end(), k) != l.tasks.end();
        const dom::El b = toggle("ed-les-task", on, host.taskName ? host.taskName(k) : k, [this, now, k, on] {
          patch::LessonRule next = now;
          if (on) std::erase(next.tasks, k);
          else next.tasks.push_back(k);
          next.drills.clear();
          change(next);
        });
        b.dataset("task", k);
        tasks.append(b);
      }
    into.append(tasks);
  }
  if (l.kind == "yard" || l.kind == "place") {
    into.append(el("label", "ed-label", t("ed.les.yard")));
    const dom::El yards = el("div", "ed-actions ed-wrap ed-les-yards");
    if (l.kind == "yard")
      yards.append(toggle("ed-les-yard", l.yard.empty(), t("ed.les.mapYard"), [this, now] {
        patch::LessonRule next = now;
        next.yard.clear();
        change(next);
      }));
    for (const patch::TestPlaceRule& p : host.editor->content().places) {
      const std::string pid = p.id;
      const dom::El b = toggle("ed-les-yard", l.yard == p.id, p.name.empty() ? p.id : p.name, [this, now, pid] {
        patch::LessonRule next = now;
        next.yard = pid;
        change(next);
      });
      b.dataset("yard", pid);
      yards.append(b);
    }
    if (host.editor->content().places.empty()) yards.append(el("small", "ed-muted", t("ed.les.noPlace")));
    into.append(yards);
  }
  // the vehicles it is for (none chosen: as the game has it)
  into.append(el("label", "ed-label", t("ed.les.vehicles")));
  {
    const dom::El kinds = el("div", "ed-actions ed-wrap ed-les-vehicles");
    kinds.append(toggle("ed-les-vehicle", l.vehicles.empty(), t("ed.les.allVehicles"), [this, now] {
      patch::LessonRule next = now;
      next.vehicles.clear();
      change(next);
    }));
    for (const std::string& k : vehicleKinds()) {
      const bool on = std::find(l.vehicles.begin(), l.vehicles.end(), k) != l.vehicles.end();
      const dom::El b = toggle("ed-les-vehicle", on, host.vehicleName ? host.vehicleName(k) : k, [this, now, k, on] {
        patch::LessonRule next = now;
        if (on) std::erase(next.vehicles, k);
        else next.vehicles.push_back(k);
        change(next);
      });
      b.dataset("vehicle", k);
      kinds.append(b);
    }
    into.append(kinds);
  }
  // translations
  into.append(el("label", "ed-label", t("ed.les.words")));
  for (const auto& [code, w] : l.words) {
    const std::string c = code;
    const dom::El row = el("div", "ed-row ed-les-word");
    row.dataset("lang", code);
    row.append(el("span", "", code + " · " + (w.first.empty() ? w.second : w.first)));
    row.append(iconButton("ed-danger ed-les-word-delete", "delete", "", t("ed.delete"), [this, now, c] {
      patch::LessonRule next = now;
      next.words.erase(c);
      change(next);
    }));
    into.append(row);
  }
  const std::vector<std::pair<std::string, std::string>> langs = host.languages ? host.languages() : std::vector<std::pair<std::string, std::string>>();
  if (!langs.empty()) {
    if (lang >= langs.size()) lang = 0;
    const std::string code = langs[lang].first;
    const dom::El pick = el("div", "ed-ctl ed-les-lang");
    pick.append(iconButton("ed-step ed-les-lang-prev", "left", "", t("ed.les.lang"), [this, n = langs.size()] {
                  lang = (lang + n - 1) % n;
                  again();
                }),
                el("output", "", langs[lang].second), iconButton("ed-step ed-les-lang-next", "right", "", t("ed.les.lang"), [this, n = langs.size()] {
                  lang = (lang + 1) % n;
                  again();
                }));
    into.append(pick);
    const auto it = l.words.find(code);
    into.append(textInput("ed-les-word-title", it == l.words.end() ? "" : it->second.first, t("ed.les.name") + " · " + langs[lang].second, 120, false, [this, now, code](const std::string& v) {
      patch::LessonRule next = now;
      next.words[code].first = v;
      change(next);
    }));
    into.append(textInput("ed-les-word-intro", it == l.words.end() ? "" : it->second.second, t("ed.les.intro") + " · " + langs[lang].second, 1200, true, [this, now, code](const std::string& v) {
      patch::LessonRule next = now;
      next.words[code].second = v;
      change(next);
    }));
  }
  // --- 2.6 lane x: when it is failed – a fault of these kinds at once; more faults than so many ---
  if (!l.off) {
    into.append(el("label", "ed-label", t("ed.x26.les.fails")));
    const dom::El fails = el("div", "ed-actions ed-wrap ed-les-fails");
    for (const std::string& k : patch::LESSON_FAULTS) {
      const bool on = std::find(l.fails.begin(), l.fails.end(), k) != l.fails.end();
      const dom::El b = toggle("ed-les-fail", on, host.faultName ? host.faultName(k) : k, [this, now, k, on] {
        patch::LessonRule next = now;
        if (on) std::erase(next.fails, k);
        else next.fails.push_back(k);
        change(next);
      });
      b.dataset("fault", k);
      fails.append(b);
    }
    into.append(fails);
    const dom::El row = el("div", "ed-row ed-les-most");
    row.append(el("label", "", t("ed.x26.les.most")));
    const dom::El ctl = el("div", "ed-ctl");
    const int most = l.most;
    const auto setMost = [this, now](int v) {
      patch::LessonRule next = now;
      next.most = std::max(-1, std::min(99, v));
      change(next);
    };
    const dom::El less = iconButton("ed-step ed-les-most-less", "", "−", t("ed.x26.les.fewer"), [setMost, most] { setMost(most - 1); });
    less.disabled(most < 0);
    ctl.append(less, el("output", "", most < 0 ? t("ed.x26.les.mostGame") : std::to_string(most)), iconButton("ed-step ed-les-most-more", "", "+", t("ed.x26.les.more"), [setMost, most] { setMost(most + 1); }));
    row.append(ctl);
    into.append(row);
    into.append(el("small", "ed-muted", t("ed.x26.les.failsHint")));
  }
  // --- 2.6 lane x: end ---
  const std::string id = l.id;
  into.append(iconButton("ed-wide ed-done ed-les-play", "play", t("ed.les.play"), "", [this, id] {
    if (host.play) host.play(id);
  }));
}

// --- a test place's sheet ---------------------------------------------------------------------------------

void LessonsUi::placeSheet(const dom::El& into, const patch::TestPlaceRule& p) {
  const patch::TestPlaceRule now = p;
  into.append(iconButton("ed-wide ed-les-back", "back", t("ed.les.all"), "", [this] {
    place.clear();
    cancel();
  }));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  into.append(textInput("ed-les-placename", p.name, t("ed.les.placeNameLabel"), 120, false, [this, now](const std::string& v) {
    patch::TestPlaceRule next = now;
    next.name = v;
    changePlace(next);
  }));
  // the size
  const auto stepper = [&](const std::string& cls, const std::string& label, double value, std::function<void(patch::TestPlaceRule&, double)> set, double lo, double hi) {
    const dom::El row = el("div", "ed-row " + cls);
    row.append(el("label", "", label));
    const dom::El ctl = el("div", "ed-ctl");
    const dom::El less = iconButton("ed-step ed-les-less", "", "−5", label + " −5 m", [this, now, set, value] {
      patch::TestPlaceRule next = now;
      set(next, value - 5);
      changePlace(next);
    });
    less.disabled(value - 5 < lo);
    const dom::El more = iconButton("ed-step ed-les-more", "", "+5", label + " +5 m", [this, now, set, value] {
      patch::TestPlaceRule next = now;
      set(next, value + 5);
      changePlace(next);
    });
    more.disabled(value + 5 > hi);
    ctl.append(less, el("output", "", jsNumberText(std::round(value)) + " m"), more);
    row.append(ctl);
    into.append(row);
  };
  stepper("ed-les-length", t("ed.les.length"), p.len, [](patch::TestPlaceRule& r, double v) { r.len = v; }, 20, 300);
  stepper("ed-les-width", t("ed.les.width"), p.wid, [](patch::TestPlaceRule& r, double v) { r.wid = v; }, 10, 200);
  {
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(iconButton("ed-les-turn", "rotate", t("ed.les.turn"), "", [this, now] {
                  patch::TestPlaceRule next = now;
                  // (turned about its middle: what is on it turns with it)
                  next.rot = (next.rot + 1) % 4;
                  changePlace(next);
                }),
                iconButton("ed-les-movehere", "move", t("ed.les.moveHere"), "", [this, now] {
                  patch::TestPlaceRule next = now;
                  const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{now.x, now.z};
                  next.x = std::round(at[0] * 100) / 100;
                  next.z = std::round(at[1] * 100) / 100;
                  changePlace(next);
                }),
                toggle("ed-les-edge", p.edge == "kerb", t("ed.les.edgeKerb"), [this, now] {
                  patch::TestPlaceRule next = now;
                  next.edge = next.edge == "kerb" ? "line" : "kerb";
                  changePlace(next);
                }));
    into.append(acts);
  }
  // the kit: a tap on the picture puts the piece armed
  into.append(el("label", "ed-label", t("ed.les.kit") + " · " + t("ed.les.pieces", {{"n", static_cast<double>(p.pieces.size())}})));
  {
    const dom::El kit = el("div", "ed-actions ed-wrap ed-les-kit");
    for (const std::string k : {"cone", "car", "line", "kerb", "ramp", "start", "goal", "remove"}) {
      const dom::El b = toggle("ed-les-piece", tool == k, t("ed.les.p." + k), [this, k] { arm(k); });
      b.dataset("piece", k);
      kit.append(b);
    }
    into.append(kit);
  }
  const std::string pid = p.id, pp = p.p;
  into.append(iconButton("ed-wide ed-les-placelesson", "lesson", t("ed.les.lessonHere"), "", [this, pid] {
    patch::LessonRule l = patch::newLesson(Editor::newContentId("u-"), t("ed.les.unnamed", {{"n", static_cast<double>(host.editor->content().lessons.size() + 1)}}));
    l.kind = "place";
    l.targets.clear();
    l.yard = pid;
    const std::string id = l.id;
    if (host.editor->putLesson(std::move(l))) {
      place.clear();
      lesson = id;
    }
    cancel();
  }));
  into.append(iconButton("ed-wide ed-danger ed-les-placedelete", "delete", t("ed.delete"), "", [this, pp] {
    host.editor->removeTestPlace(pp);
    place.clear();
    cancel();
  }));
}

// --- the tool -----------------------------------------------------------------------------------------------

void LessonsUi::arm(const std::string& kind) {
  if (tool == kind) reopen = true;
  tool = tool == kind ? "" : kind;
  first.clear();
  message.clear();
  again();
}

void LessonsUi::cancel() {
  if (!tool.empty()) reopen = true;
  tool.clear();
  first.clear();
  message.clear();
  again();
}

bool LessonsUi::tapped(double x, double, double z) {
  if (tool.empty()) return false;
  const patch::TestPlaceRule* now = findPlace(place);
  if (!now) {
    cancel();
    return false;
  }
  patch::TestPlaceRule next = *now;
  message.clear();
  if (tool == "remove") {
    const int i = pieceNear(next, x, z, 3);
    if (i < 0) {
      message = t("ed.les.noPiece");
      again();
      return true;
    }
    next.pieces.erase(next.pieces.begin() + i);
    changePlace(next);
    return true;
  }
  const bool second = first.size() >= 2;
  if (!placeTap(next, tool, x, z, first)) {
    message = t("ed.les.notOn");
    again();
    return true;
  }
  // (a first tap of two only marks the place)
  if ((tool == "line" || tool == "kerb" || tool == "ramp") && !second) {
    again();
    return true;
  }
  changePlace(next);
  return true;
}

void LessonsUi::toolBar(const dom::El& into) {
  if (tool.empty()) return;
  const std::string words = !message.empty() ? message : first.size() >= 2 ? t("ed.les.tapSecond") : tool == "remove" ? t("ed.les.tapRemove") : t("ed.les.tapPlace");
  into.append(el("span", "ed-tool-words", t("ed.les.p." + tool) + " · " + words));
  into.append(iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { cancel(); }));
}

std::vector<ShellOutline> LessonsUi::outlines() const {
  std::vector<ShellOutline> out;
  for (const patch::TestPlaceRule& p : host.editor->content().places) {
    const bool open = p.id == place;
    ShellOutline o;
    o.xz = placeOutline(p);
    o.active = open;
    o.cls = "yard";
    out.push_back(std::move(o));
    if (!open) continue;
    ShellOutline g;
    g.xz = placeGoalOutline(p);
    g.active = true;
    g.dashed = true;
    out.push_back(std::move(g));
    ShellOutline s;
    const std::array<double, 2> at = placeToWorld(p, p.su, p.sw);
    s.xz = {at[0], at[1]};
    s.pin = true;
    s.active = true;
    out.push_back(std::move(s));
    for (const patch::YardPiece& pc : p.pieces) {
      ShellOutline k;
      const std::array<double, 2> a = placeToWorld(p, pc.u, pc.w);
      if (pc.k == "cone" || pc.k == "car") {
        k.xz = {a[0], a[1]};
        k.pin = true;
      } else {
        const std::array<double, 2> b = placeToWorld(p, pc.u1, pc.w1);
        k.xz = {a[0], a[1], b[0], b[1]};
        k.closed = false;
      }
      out.push_back(std::move(k));
    }
    if (first.size() >= 2) {
      ShellOutline f;
      const std::array<double, 2> a = placeToWorld(p, first[0], first[1]);
      f.xz = {a[0], a[1]};
      f.pin = true;
      f.corners = true;
      out.push_back(std::move(f));
    }
  }
  return out;
}

}  // namespace fs::ed
