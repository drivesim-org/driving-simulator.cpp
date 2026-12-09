// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/gamedata.h"
#include "editor/tools/content26.h"  // (2.6 lane x)

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "ui/editor/icons.h"
#include "world/world.h"

namespace fs::ed {

namespace {

using dom::el;

std::string stationKey(const StationInfo& s) { return !s.osm.empty() ? s.osm : "@" + jsNumberText(std::round(s.x)) + "," + jsNumberText(std::round(s.z)); }

/** the nearest place on a road's line within 12 m of (x, z): the place, the unit vector to the left of the line there, how far left (x, z) is */
bool lineNear(const World& world, double x, double z, double& px, double& pz, double& nx, double& nz, double& off) {
  double best = 12;
  bool found = false;
  world.segmentsInBox(x - 12, z - 12, x + 12, z + 12, [&](Edge& e, int seg) {
    const std::vector<double>& p = e.pl.pts;
    const size_t i = static_cast<size_t>(seg) * 3;
    if (i + 5 >= p.size()) return;
    const double ax = p[i], az = p[i + 2], dx = p[i + 3] - ax, dz = p[i + 5] - az;
    const double l = std::hypot(dx, dz);
    if (!(l > 0)) return;
    const double t = std::max(0.0, std::min(1.0, ((x - ax) * dx + (z - az) * dz) / (l * l)));
    const double qx = ax + dx * t, qz = az + dz * t;
    const double d = std::hypot(x - qx, z - qz);
    if (d >= best) return;
    best = d;
    found = true;
    px = qx;
    pz = qz;
    nx = dz / l;
    nz = -dx / l;
    off = (x - ax) * nx + (z - az) * nz;
  });
  return found;
}

}  // namespace

bool worksPlace(const World& world, double& x, double& z, bool flip) {
  double px = 0, pz = 0, nx = 0, nz = 0, off = 0;
  if (!lineNear(world, x, z, px, pz, nx, nz, off)) return false;
  // (a tap onto the line itself: the side of those who drive a → b, to the right of it)
  double side = std::abs(off) < 0.3 ? -1 : off > 0 ? 1 : -1;
  if (flip) side = -side;
  x = std::round((px + nx * side * 1.5) * 100) / 100;
  z = std::round((pz + nz * side * 1.5) * 100) / 100;
  return true;
}

GameDataPanel::GameDataPanel(GameDataHost host_) : host(std::move(host_)) {}

std::string GameDataPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void GameDataPanel::again() {
  if (host.redraw) host.redraw();
}

std::string GameDataPanel::num(double v, int digits) const { return host.number ? host.number(v, digits) : toFixed(v, digits); }

// --- fuel prices ----------------------------------------------------------------------------------------

void GameDataPanel::stationSheet(const dom::El& into, const StationInfo& s) {
  Editor& ed = *host.editor;
  into.append(iconButton("ed-wide ed-price-back", "back", t("ed.price.all"), "", [this] {
    station.clear();
    again();
  }));
  into.append(el("h3", "ed-price-name", s.name.empty() ? t("ed.price.station") : s.name));
  const patch::FuelPriceRule* set = ed.content().station(s.osm, s.x, s.z);
  const StationInfo info = s;
  for (const std::string& fuel : s.fuels) {
    const double now = host.price ? host.price(s, fuel) : JS_NAN;
    if (!(now == now)) continue;
    const bool fixed = set && set->prices.count(fuel) > 0;
    const dom::El row = el("div", std::string("ed-row ed-price-row") + (fixed ? " ed-price-set" : ""));
    row.dataset("fuel", fuel);
    row.append(el("label", "", host.fuelName ? host.fuelName(fuel) : fuel));
    const dom::El ctl = el("div", "ed-ctl");
    const auto put = [this, info, fuel](double price) {
      // (a pump's price ends in a tenth of a cent – 9, as the signs say; it is kept as it is counted here)
      host.editor->setFuelPrice(info.osm, info.x, info.z, fuel, std::max(0.009, std::round(price * 1000) / 1000));
      again();
    };
    const dom::El lessTen = iconButton("ed-step ed-price-less10", "", "−10", t("ed.price.less", {{"n", 10.0}}), [put, now] { put(now - 0.10); });
    const dom::El less = iconButton("ed-step ed-price-less", "", "−1", t("ed.price.less", {{"n", 1.0}}), [put, now] { put(now - 0.01); });
    const dom::El more = iconButton("ed-step ed-price-more", "", "+1", t("ed.price.more", {{"n", 1.0}}), [put, now] { put(now + 0.01); });
    const dom::El moreTen = iconButton("ed-step ed-price-more10", "", "+10", t("ed.price.more", {{"n", 10.0}}), [put, now] { put(now + 0.10); });
    lessTen.disabled(now <= 0.11);
    less.disabled(now <= 0.02);
    ctl.append(lessTen, less, el("output", "", num(now, 3) + " €"), more, moreTen);
    row.append(ctl);
    if (fixed)
      row.append(iconButton("ed-price-usual", "undo", t("ed.price.usual"), "", [this, info, fuel] {
        host.editor->setFuelPrice(info.osm, info.x, info.z, fuel, std::nullopt);
        again();
      }));
    into.append(row);
    // --- 2.6 lane x: an offset from the price it would have (today's, else the typical one) ---
    if (!fixed) {
      const double off = set && set->off.count(fuel) ? set->off.at(fuel) : 0;
      const dom::El orow = el("div", "ed-row ed-price-off");
      orow.dataset("fuel", fuel);
      orow.append(el("label", "", t("ed.x26.price.off")));
      const dom::El octl = el("div", "ed-ctl");
      const auto shift = [this, info, fuel, off](double by) {
        setFuelOffset(*host.editor, info.osm, info.x, info.z, fuel, off + by);
        again();
      };
      octl.append(iconButton("ed-step ed-price-off-less", "", "−1", t("ed.price.less", {{"n", 1.0}}), [shift] { shift(-0.01); }),
                  el("output", "", (off > 0 ? "+" : "") + num(off * 100, 1) + " ct"), iconButton("ed-step ed-price-off-more", "", "+1", t("ed.price.more", {{"n", 1.0}}), [shift] { shift(0.01); }));
      orow.append(octl);
      into.append(orow);
    }
    // --- 2.6 lane x: end ---
  }
  into.append(el("p", "ed-muted", t("ed.price.hint")));
  // --- 2.6 lane x: what it sells ---
  if (host.allFuels) {
    into.append(el("label", "ed-label", t("ed.x26.price.sells")));
    const dom::El sells = el("div", "ed-actions ed-wrap ed-price-sells");
    const std::vector<std::string> has = s.fuels;
    for (const std::string& fuel : host.allFuels()) {
      const bool on = std::find(has.begin(), has.end(), fuel) != has.end();
      const dom::El b = iconButton(std::string("ed-choice ed-price-sell") + (on ? " on" : ""), on ? "check" : "", host.fuelName ? host.fuelName(fuel) : fuel, "", [this, info, has, fuel, on] {
        std::vector<std::string> next = has;
        if (on) std::erase(next, fuel);
        else next.push_back(fuel);
        // (a station sells something: the last one stays)
        if (!next.empty()) setStationSells(*host.editor, info.osm, info.x, info.z, next);
        again();
      });
      b.dataset("fuel", fuel);
      b.setAttribute("aria-pressed", on ? "true" : "false");
      sells.append(b);
    }
    into.append(sells);
    if (set && !set->sells.empty())
      into.append(iconButton("ed-price-sells-usual", "undo", t("ed.x26.price.sellsMap"), "", [this, info] {
        setStationSells(*host.editor, info.osm, info.x, info.z, {});
        again();
      }));
  }
  // --- 2.6 lane x: end ---
  // --- 2.6.x lane editor: the price sign moved – tapped where it is to stand, turned by 15°, back where the map has it ---
  {
    const std::optional<std::array<double, 3>> now = set && set->sign ? set->sign : s.sign;
    into.append(el("label", "ed-label", t("ed.e26.sign.title")));
    const dom::El row = el("div", "ed-actions ed-wrap ed-price-sign");
    row.append(iconButton("ed-price-sign-move", "move", t("ed.e26.sign.move"), "", [this, info] {
      signFor = info;
      message.clear();
      again();
    }));
    if (now) {
      const auto turn = [this, info, now](double by) {
        std::array<double, 3> next = *now;
        next[2] += by;
        setStationSign(*host.editor, info.osm, info.x, info.z, next);
        again();
      };
      row.append(iconButton("ed-step ed-price-sign-left", "rotate", "", t("ed.e26.sign.turnLeft"), [turn] { turn(0.2617993877991494 /* 15° */); }),
                 iconButton("ed-step ed-price-sign-right", "rotate", "", t("ed.e26.sign.turnRight"), [turn] { turn(-0.2617993877991494); }));
    }
    if (set && set->sign)
      row.append(iconButton("ed-price-sign-map", "undo", t("ed.e26.sign.asMap"), "", [this, info] {
        setStationSign(*host.editor, info.osm, info.x, info.z, std::nullopt);
        again();
      }));
    into.append(row);
    if (!now) into.append(el("p", "ed-muted", t("ed.e26.sign.none")));
  }
  // --- 2.6.x lane editor: end ---
}

void GameDataPanel::pricesPanel(const dom::El& into) {
  std::vector<StationInfo> all = host.stations ? host.stations() : std::vector<StationInfo>();
  if (!station.empty()) {
    for (const StationInfo& s : all)
      if (stationKey(s) == station) {
        stationSheet(into, s);
        return;
      }
    station.clear();
  }
  into.append(el("h3", "", t("ed.kind.price")));
  const std::array<double, 2> at = host.center ? host.center() : std::array<double, 2>{0, 0};
  std::sort(all.begin(), all.end(), [&](const StationInfo& a, const StationInfo& b) { return std::hypot(a.x - at[0], a.z - at[1]) < std::hypot(b.x - at[0], b.z - at[1]); });
  if (all.empty()) into.append(el("p", "ed-muted", t("ed.price.none")));
  const patch::Content& content = host.editor->content();
  for (size_t i = 0; i < all.size() && i < 12; i++) {
    const StationInfo& s = all[i];
    const double d = std::hypot(s.x - at[0], s.z - at[1]);
    const std::string far = d < 950 ? num(std::round(d / 10) * 10, 0) + " m" : num(d / 1000, 1) + " km";
    const bool set = content.station(s.osm, s.x, s.z) != nullptr;
    const std::string key = stationKey(s);
    const double x = s.x, z = s.z;
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-price-station") + (set ? " on" : ""), "fuel", (s.name.empty() ? t("ed.price.station") : s.name) + " · " + far + (set ? " · " + t("ed.price.set") : ""), "",
                                 [this, key, x, z] {
                                   station = key;
                                   if (host.goTo) host.goTo(x, z);
                                   again();
                                 });
    b.dataset("station", key);
    into.append(b);
  }
}

void GameDataPanel::stationExtra(const dom::El& into, const Thing& thing, const std::function<void()>& open) {
  if (!host.stations || thing.kind == "area") return;
  for (const StationInfo& s : host.stations()) {
    if (std::hypot(s.x - thing.x, s.z - thing.z) > 45) continue;
    const std::string key = stationKey(s);
    into.append(iconButton("ed-wide ed-price-here", "fuel", t("ed.price.here"), "", [this, key, open] {
      station = key;
      if (open) open();
    }));
    return;
  }
}

// --- set routes -----------------------------------------------------------------------------------------

void GameDataPanel::beginRoute(const std::string& what) {
  drawing = true;
  places.clear();
  target = what;
  message.clear();
  host.editor->select(std::nullopt);
  again();
}

void GameDataPanel::cancelRoute() {
  drawing = false;
  places.clear();
  target.clear();
  line.clear();
  onPlaces = nullptr;
  again();
}

// --- 2.6.x lane editor: a route drawn with the finger; a lesson's own route ---
void GameDataPanel::beginRouteFor(std::function<void(std::vector<patch::RoutePlace>)> done) {
  beginRoute("lesson");
  onPlaces = std::move(done);
}

bool GameDataPanel::dragged(int phase, double x, double, double z) {
  if (!drawing || !stroke) return false;
  if (phase == 0) {
    line = {x, z};
    return true;
  }
  if (line.empty()) return false;
  if (phase == 1) {
    const size_t n = line.size();
    if (std::hypot(line[n - 2] - x, line[n - 1] - z) >= 2 && line.size() < 20000) line.insert(line.end(), {x, z});
    return true;
  }
  if (phase == 3) {
    line.clear();
    again();
    return true;
  }
  // (put down: the line laid onto the roads, its places after those tapped or drawn before)
  line.insert(line.end(), {x, z});
  const std::vector<patch::RoutePlace> got = host.strokePlaces && line.size() >= 4 ? host.strokePlaces(line) : std::vector<patch::RoutePlace>();
  line.clear();
  if (got.empty()) message = t("ed.e26.stroke.none");
  else {
    message.clear();
    for (const patch::RoutePlace& p : got)
      if (places.size() < 40 && (places.empty() || std::hypot(places.back().x - p.x, places.back().z - p.z) >= 2)) places.push_back(p);
  }
  again();
  return true;
}
// --- 2.6.x lane editor: end ---

void GameDataPanel::undoPlace() {
  if (!places.empty()) places.pop_back();
  again();
}

bool GameDataPanel::tapped(double x, double, double z) {
  // --- 2.6.x lane editor: the price sign put where one taps (facing as before; a new one faces north) ---
  if (signFor) {
    const StationInfo s = *signFor;
    const patch::FuelPriceRule* set = host.editor->content().station(s.osm, s.x, s.z);
    const std::optional<std::array<double, 3>> now = set && set->sign ? set->sign : s.sign;
    if (std::hypot(x - s.x, z - s.z) >= 150) {
      message = t("ed.e26.sign.far");
      again();
      return true;
    }
    signFor.reset();
    message.clear();
    setStationSign(*host.editor, s.osm, s.x, s.z, std::array<double, 3>{x, z, now ? (*now)[2] : 0.0});
    again();
    return true;
  }
  // --- 2.6.x lane editor: end ---
  if (!drawing) return false;
  if (!places.empty() && std::hypot(places.back().x - x, places.back().z - z) < 2) return true;
  if (places.size() >= 40) return true;
  patch::RoutePlace p;
  p.x = std::round(x * 100) / 100;
  p.z = std::round(z * 100) / 100;
  if (host.roadKind) p.road = host.roadKind(x, z);
  places.push_back(std::move(p));
  again();
  return true;
}

bool GameDataPanel::finishRoute() {
  if (!drawing) return false;
  if (places.size() < 2) {
    message = t("ed.route.need");
    again();
    return false;
  }
  // --- 2.6.x lane editor: a lesson's own route – its places go to the lesson ---
  if (target == "lesson") {
    std::function<void(std::vector<patch::RoutePlace>)> done = std::move(onPlaces);
    std::vector<patch::RoutePlace> got = std::move(places);
    onPlaces = nullptr;
    drawing = false;
    places.clear();
    target.clear();
    message.clear();
    if (done) done(std::move(got));
    again();
    return true;
  }
  // --- 2.6.x lane editor: end ---
  Editor& ed = *host.editor;
  patch::RouteRule r;
  if (target.rfind("p:", 0) == 0) {
    // one of a patch, laid through other places: its name and what else it says stay
    for (const patch::RouteRule& old : ed.content().routes)
      if (old.p == target.substr(2)) r = old;
    if (r.p.empty()) r.name = t("ed.route.unnamed", {{"n", static_cast<double>(ed.content().routes.size() + 1)}});
  } else if (target.rfind("own:", 0) == 0) {
    r.replaces = r.id = target.substr(4);
  } else {
    r.name = t("ed.route.unnamed", {{"n", static_cast<double>(ed.content().routes.size() + 1)}});
  }
  r.points = places;
  r.off = false;
  drawing = false;
  places.clear();
  target.clear();
  message.clear();
  const bool made = ed.putRoute(std::move(r));
  again();
  return made;
}

void GameDataPanel::toolBar(const dom::El& into) {
  // --- 2.6.x lane editor: the price sign being moved ---
  if (signFor) {
    into.append(el("span", "ed-tool-words", !message.empty() ? message : t("ed.e26.sign.hint")));
    into.append(iconButton("ed-tool-cancel ed-price-sign-cancel", "close", "", t("ed.cancel"), [this] {
      signFor.reset();
      message.clear();
      again();
    }));
    return;
  }
  // --- 2.6.x lane editor: end ---
  if (!drawing) return;
  into.append(el("span", "ed-tool-words", !message.empty() ? message : places.empty() ? t(stroke ? "ed.e26.stroke.hint" : "ed.route.hint") : t("ed.route.places", {{"n", static_cast<double>(places.size())}})));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.route.undoPlace"), [this] { undoPlace(); });
  back.disabled(places.empty());
  const dom::El done = iconButton("ed-done ed-tool-finish", "check", t("ed.finish"), "", [this] { finishRoute(); });
  done.disabled(places.size() < 2);
  // --- 2.6.x lane editor: one finger draws the way (on) or moves the view (off: places are tapped) ---
  const dom::El pen = iconButton(std::string("ed-tool-stroke") + (stroke ? " on" : ""), "path", "", t("ed.e26.stroke.pen"), [this] {
    stroke = !stroke;
    again();
  });
  pen.setAttribute("aria-pressed", stroke ? "true" : "false");
  into.append(pen);
  // --- 2.6.x lane editor: end ---
  into.append(back, done, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancelRoute(); }));
}

void GameDataPanel::routesPanel(const dom::El& into) {
  Editor& ed = *host.editor;
  into.append(el("h3", "", t("ed.route.title")));
  into.append(iconButton("ed-wide ed-check ed-route-new", "route", t("ed.route.new"), "", [this] { beginRoute(""); }));
  const patch::Content& content = ed.content();
  const auto facts = [&](const std::vector<patch::RoutePlace>& pts) {
    std::string words = t("ed.route.places", {{"n", static_cast<double>(pts.size())}});
    const double m = host.routeLength ? host.routeLength(pts) : -1;
    if (m != m) words += " · " + t("ed.route.noWay");
    else if (m > 0) words += " · " + num(m / 1000, 1) + " km";
    return words;
  };
  // the routes of the patches (those that are no change of one of the game's own)
  for (size_t i = content.routes.size(); i-- > 0;) {
    const patch::RouteRule& r = content.routes[i];
    if (!r.replaces.empty() || r.p.empty()) continue;
    const std::string p = r.p;
    const patch::RouteRule route = r;
    const dom::El card = el("div", "ed-card ed-route");
    card.dataset("route", p);
    const dom::El name = el("input", "ed-text ed-route-name");
    name.type("text");
    name.value(r.name);
    name.placeholder(t("ed.route.name"));
    name.setAttribute("maxlength", "80");
    name.setAttribute("aria-label", t("ed.route.name"));
    name.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    name.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    name.onchange([this, route, name] {
      patch::RouteRule next = route;
      next.name = name.value();
      if (next.name.empty()) next.name = route.name;
      host.editor->putRoute(std::move(next));
      again();
    });
    card.append(name, el("small", "ed-muted", facts(r.points)));
    // --- 2.6 lane x: its description, "exam route", its name and description in another language ---
    {
      const auto field = [&](const char* cls, const std::string& value, const std::string& label, size_t max, std::function<void(patch::RouteRule&, const std::string&)> put) {
        const dom::El in = el("input", std::string("ed-text ") + cls);
        in.type("text");
        in.value(value);
        in.placeholder(label);
        in.setAttribute("maxlength", std::to_string(max));
        in.setAttribute("aria-label", label);
        in.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
        in.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
        in.onchange([this, route, in, put] {
          patch::RouteRule next = route;
          put(next, in.value());
          host.editor->putRoute(std::move(next));
          again();
        });
        card.append(in);
      };
      field("ed-route-desc", r.desc, t("ed.x26.route.desc"), 400, [](patch::RouteRule& n, const std::string& v) { n.desc = v; });
      const bool exam = r.kind == "exam";
      const dom::El ex = iconButton(std::string("ed-wide ed-check ed-route-exam") + (exam ? " on" : ""), exam ? "check" : "", t("ed.x26.route.exam"), "", [this, route, exam] {
        patch::RouteRule next = route;
        next.kind = exam ? "" : "exam";
        host.editor->putRoute(std::move(next));
        again();
      });
      ex.setAttribute("role", "switch");
      ex.setAttribute("aria-checked", exam ? "true" : "false");
      card.append(ex);
      const std::vector<std::pair<std::string, std::string>> langs = host.languages ? host.languages() : std::vector<std::pair<std::string, std::string>>();
      if (!langs.empty()) {
        if (routeLang >= langs.size()) routeLang = 0;
        const std::string code = langs[routeLang].first;
        const dom::El pick = el("div", "ed-ctl ed-route-lang");
        pick.append(iconButton("ed-step ed-route-lang-prev", "left", "", t("ed.les.lang"), [this, n = langs.size()] {
                      routeLang = (routeLang + n - 1) % n;
                      again();
                    }),
                    el("output", "", langs[routeLang].second), iconButton("ed-step ed-route-lang-next", "right", "", t("ed.les.lang"), [this, n = langs.size()] {
                      routeLang = (routeLang + 1) % n;
                      again();
                    }));
        card.append(pick);
        const auto it = r.words.find(code);
        field("ed-route-word-name", it == r.words.end() ? "" : it->second.first, t("ed.route.name") + " · " + langs[routeLang].second, 80,
              [code](patch::RouteRule& n, const std::string& v) { n.words[code].first = v; });
        field("ed-route-word-desc", it == r.words.end() ? "" : it->second.second, t("ed.x26.route.desc") + " · " + langs[routeLang].second, 400,
              [code](patch::RouteRule& n, const std::string& v) { n.words[code].second = v; });
      }
    }
    // --- 2.6 lane x: end ---
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const double x = r.points.empty() ? 0 : r.points[0].x, z = r.points.empty() ? 0 : r.points[0].z;
    acts.append(iconButton("ed-route-goto", "goto", t("ed.pm.goto"), "", [this, x, z] {
                  if (host.goTo) host.goTo(x, z);
                }),
                iconButton("ed-route-relay", "edit", t("ed.route.relay"), "", [this, p] { beginRoute("p:" + p); }), iconButton("ed-danger ed-route-delete", "delete", "", t("ed.delete"), [this, p] {
                  host.editor->removeRoute(p);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
  // the game's own: offered or not, or laid through other places
  const std::vector<std::pair<std::string, std::string>> own = host.ownRoutes ? host.ownRoutes() : std::vector<std::pair<std::string, std::string>>();
  if (!own.empty()) into.append(el("h3", "ed-route-own-title", t("ed.route.own")));
  for (const auto& [id, title] : own) {
    const patch::RouteRule* change = nullptr;
    for (const patch::RouteRule& r : content.routes)
      if (r.replaces == id) change = &r;
    const bool off = change && change->off;
    const std::string routeId = id, p = change ? change->p : std::string();
    const dom::El card = el("div", std::string("ed-card ed-route ed-route-own") + (off ? " ed-route-off" : ""));
    card.dataset("own", id);
    card.append(el("span", "ed-card-title", title));
    if (change && !off) card.append(el("small", "ed-muted", t("ed.route.changed") + " · " + facts(change->points)));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El offered = iconButton(std::string("ed-route-offered") + (off ? "" : " on"), off ? "" : "check", t("ed.route.offered"), "", [this, routeId, p, off] {
      if (off) {
        host.editor->removeRoute(p);
      } else {
        // (not offered: whatever places a patch gave it are of no use any more)
        if (!p.empty()) host.editor->removeRoute(p);
        patch::RouteRule r;
        r.id = r.replaces = routeId;
        r.off = true;
        host.editor->putRoute(std::move(r));
      }
      again();
    });
    offered.setAttribute("role", "switch");
    offered.setAttribute("aria-checked", off ? "false" : "true");
    acts.append(offered);
    if (!off) acts.append(iconButton("ed-route-relay", "edit", t("ed.route.relay"), "", [this, routeId] { beginRoute("own:" + routeId); }));
    if (change && !off)
      acts.append(iconButton("ed-route-asGame", "undo", t("ed.route.asGame"), "", [this, p] {
        host.editor->removeRoute(p);
        again();
      }));
    card.append(acts);
    into.append(card);
  }
}

// --- road works at an exact place -------------------------------------------------------------------------

void GameDataPanel::roadExtra(const dom::El& into, const Thing& road) {
  if (road.kind != "edge") return;
  Editor& ed = *host.editor;
  const World* world = ed.world().world;
  if (!world) return;
  const double x = road.x, z = road.z;
  into.append(iconButton("ed-wide ed-works-here", "add", t("ed.works.here"), "", [this, x, z] {
    Editor& e = *host.editor;
    const World* w = e.world().world;
    double px = x, pz = z;
    if (!w || !worksPlace(*w, px, pz, false)) return;
    e.addWorks(px, pz, 30);
    again();
  }));
  // the sites on this stretch: those within 60 m of where the road was tapped
  for (const patch::WorksSite& s : ed.content().works) {
    if (s.p.empty() || std::hypot(s.x - x, s.z - z) > 60) continue;
    const std::string p = s.p;
    const double sx = s.x, sz = s.z, len = s.len;
    const dom::El card = el("div", "ed-card ed-works");
    card.dataset("works", p);
    const bool shown = !host.worksShown || host.worksShown(sx, sz);
    card.append(el("span", "ed-card-title", t("ed.works.site", {{"n", std::round(len)}})));
    if (!shown) card.append(el("small", "ed-message", t("ed.works.noRoom")));
    const dom::El acts = el("div", "ed-actions ed-wrap");
    const dom::El shorter = iconButton("ed-step ed-works-shorter", "", "−10 m", t("ed.works.shorter"), [this, p, sx, sz, len] {
      host.editor->setWorks(p, sx, sz, len - 10);
      again();
    });
    shorter.disabled(len <= 10);
    const dom::El longer = iconButton("ed-step ed-works-longer", "", "+10 m", t("ed.works.longer"), [this, p, sx, sz, len] {
      host.editor->setWorks(p, sx, sz, len + 10);
      again();
    });
    longer.disabled(len >= 400);
    acts.append(shorter, longer, iconButton("ed-works-side", "move", t("ed.works.otherSide"), "", [this, p, sx, sz, len] {
                  Editor& e = *host.editor;
                  const World* w = e.world().world;
                  double px = sx, pz = sz;
                  if (!w || !worksPlace(*w, px, pz, true)) return;
                  e.setWorks(p, px, pz, len);
                  again();
                }),
                iconButton("ed-danger ed-works-delete", "delete", "", t("ed.delete"), [this, p] {
                  host.editor->removeWorks(p);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
}

std::vector<ShellOutline> GameDataPanel::outlines() const {
  std::vector<ShellOutline> out;
  if (drawing && !places.empty()) {
    ShellOutline o;
    for (const patch::RoutePlace& p : places) {
      o.xz.push_back(p.x);
      o.xz.push_back(p.z);
    }
    // (a round trip: back to where it began)
    o.closed = false;
    o.active = true;
    o.corners = true;
    o.dashed = true;
    out.push_back(std::move(o));
  }
  // (2.6.x lane editor: the line being drawn with the finger)
  if (drawing && line.size() >= 4) {
    ShellOutline o;
    o.xz = line;
    o.closed = false;
    o.active = true;
    out.push_back(std::move(o));
  }
  for (const patch::WorksSite& s : host.editor->content().works) {
    ShellOutline o;
    o.xz = {s.x, s.z};
    o.pin = true;
    o.active = true;
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
