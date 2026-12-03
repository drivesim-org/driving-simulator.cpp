// SPDX-License-Identifier: AGPL-3.0-only
// 2.1.2 (not in 1.7.7): see ui/mapreport.h
#include "ui/mapreport.h"

#include <cmath>
#include <vector>

#include "core/js.h"
#include "game/spawnplace.h"
#include "platform/intl.h"
#include "platform/plat.h"
#include "ui/closex.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

/** a tap: let go within this time (ms) and this distance (px) of where it came down (as ui/worldtap.cpp) */
const double TAP_MS = 450;
const double TAP_PX = 10;

/** the tiles' meshes a report can be about, and what each is */
const char* hitOf(const std::string& name) {
  if (name == "bldg") return "building";
  if (name == "ground" || name == "mark" || name == "struct") return "road";
  return nullptr;
}

/** the meshes of the map that are shown, under `o` */
void mapMeshes(Object3D& o, std::vector<ObjectPtr>& out) {
  if (!o.visible) return;
  for (const ObjectPtr& c : o.children) {
    if (!c || !c->visible) continue;
    if (c->type == ObjectType::Mesh && hitOf(c->name)) out.push_back(c);
    else mapMeshes(*c, out);
  }
}

std::string degrees(double v) { return toFixed(v, 5); }

}  // namespace

std::optional<MapSpot> pickMapSpot(const Vector3& origin, const Vector3& dir, Object3D* world, const std::function<double(double x, double z)>& heightAt, double max) {
  std::optional<MapSpot> best;
  double bestD = max;
  if (world) {
    std::vector<ObjectPtr> meshes;
    world->updateMatrixWorld();
    mapMeshes(*world, meshes);
    const Raycaster ray(origin, dir, 0, max);
    for (const Intersection& i : ray.intersectObjects(meshes, false)) {
      if (!i.object || i.distance > bestD) continue;
      best = MapSpot{i.point.x, i.point.y, i.point.z, hitOf(i.object->name)};
      bestD = i.distance;
      break;
    }
  }
  if (heightAt) {
    const std::optional<GroundPoint> g = rayGround(origin.x, origin.y, origin.z, dir.x, dir.y, dir.z, heightAt, max);
    if (g) {
      const double d = std::hypot(g->x - origin.x, g->y - origin.y, g->z - origin.z);
      // (the ground in front of what the meshes met – or nothing met at all)
      if (!best || d < bestD) best = MapSpot{g->x, g->y, g->z, "ground"};
    }
  }
  return best;
}

// ---------------------------------------------------------------------------------------------

MapReportPick::MapReportPick(MapReportPickHost host_) : host(std::move(host_)) {
  bar = el("div", "mr-bar");
  bar.hidden(true);
  bar.setAttribute("role", "status");
  hint = el("span", "mr-hint");
  cancel = el("button", "btn mr-cancel", "✕");
  cancel.type("button");
  cancel.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  cancel.onclick([this](dom::Event& e) {
    e.stopPropagation();
    stop();
  });
  bar.append(el("span", "mr-flag", "🚩"), hint, cancel);
  host.ui.append(bar);
  const std::shared_ptr<bool> live = alive;
  host.canvas.on("pointerdown", [this, live](dom::Event& e) {
    if (!*live || !on) return;
    if (e.pointerType == "mouse" && e.button != 0) return;
    multi = !downs.empty();
    downs[e.pointerId] = Down{e.clientX, e.clientY, plat::nowMs()};
  });
  const auto up = [this, live](dom::Event& e, bool cancelled) {
    if (!*live) return;
    const auto it = downs.find(e.pointerId);
    if (it == downs.end()) return;
    const Down d = it->second;
    downs.erase(it);
    if (!on || cancelled || multi) return;
    if (plat::nowMs() - d.t > TAP_MS || std::hypot(e.clientX - d.x, e.clientY - d.y) > TAP_PX) return;
    tap(e.clientX, e.clientY);
  };
  dom::window().on("pointerup", [up](dom::Event& e) { up(e, false); });
  dom::window().on("pointercancel", [up](dom::Event& e) { up(e, true); });
}

MapReportPick::~MapReportPick() {
  *alive = false;
  bar.remove();
}

void MapReportPick::start() {
  on = true;
  downs.clear();
  // (the words of the language in use now)
  const std::string text = host.t("mapReport.pickHint", {});
  hint.textContent(text);
  const std::string close = host.t("mapReport.cancel", {});
  cancel.title(close);
  cancel.setAttribute("aria-label", close);
  bar.hidden(false);
}

void MapReportPick::stop() {
  on = false;
  downs.clear();
  bar.hidden(true);
}

bool MapReportPick::tap(double cx, double cy) {
  if (!on) return false;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  if (r.width == 0 || r.height == 0) return false;
  Vector2 ndc(((cx - r.left) / r.width) * 2 - 1, -((cy - r.top) / r.height) * 2 + 1);
  Raycaster ray;
  ray.setFromCamera(ndc, *host.camera);
  const std::optional<MapSpot> spot = pickMapSpot(ray.ray.origin, ray.ray.direction, host.world ? host.world() : nullptr, host.heightAt);
  // (the sky: nothing there – the bar stays, another tap may meet something)
  if (!spot) return false;
  stop();
  if (host.picked) host.picked(*spot);
  return true;
}

// ---------------------------------------------------------------------------------------------

dom::El mapReportForm(const MapSpot& spot, double lat, double lon, MapReportT t, std::function<void(const std::string& category, const std::string& note)> save,
                      std::function<void()> cancel) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow mr-form");
  p.append(closeX(t("mapReport.cancel", {}), cancel), el("h1", "", t("mapReport.what", {})));
  p.append(el("p", "note mr-where", t("mapReport.hit." + spot.hit, {}) + " · " + degrees(lat) + ", " + degrees(lon)));
  // the categories: one tap each, the one chosen pressed
  El cats = el("div", "mr-cats");
  cats.setAttribute("role", "group");
  cats.setAttribute("aria-label", t("mapReport.what", {}));
  auto chosen = std::make_shared<std::string>();
  El ok = el("button", "btn", t("mapReport.save", {}));
  ok.type("button");
  ok.set("disabled", true);
  auto buttons = std::make_shared<std::vector<std::pair<std::string, El>>>();
  for (const char* c : MAP_REPORT_CATEGORIES) {
    const std::string cat = c;
    El b = el("button", "btn ghost mr-cat", t("mapReport.cat." + cat, {}));
    b.type("button");
    b.setAttribute("aria-pressed", "false");
    b.onclick([cat, chosen, ok, all = buttons] {
      *chosen = cat;
      ok.set("disabled", false);
      for (const auto& [id, x] : *all) {
        x.toggleClass("on", id == cat);
        x.setAttribute("aria-pressed", id == cat ? "true" : "false");
      }
    });
    buttons->push_back({cat, b});
    cats.append(b);
  }
  // the building that was tapped: the category is likely that one
  p.append(cats);
  El label = el("label", "mr-note");
  label.append(el("span", "", t("mapReport.note", {})));
  El note = el("textarea");
  note.set("rows", 2);
  note.set("maxLength", static_cast<double>(MAP_REPORT_NOTE));
  note.set("spellcheck", true);
  label.append(note);
  p.append(label);
  El b = el("div", "buttons");
  El no = el("button", "btn ghost", t("mapReport.cancel", {}));
  no.type("button");
  no.onclick(cancel);
  ok.onclick([chosen, note, save] {
    if (chosen->empty()) return;
    save(*chosen, note.value());
  });
  b.append(no, ok);
  p.append(b);
  o.append(p);
  return o;
}

dom::El mapReportList(const MapReportListHost& h) {
  const MapReportT t = h.t;
  El o = el("div", "overlay");
  El p = el("div", "panel mr-list-panel");
  p.append(closeX(t("back", {}), h.back), el("h1", "", t("mapReport.title", {})));
  if (!h.message.empty()) p.append(el("p", "note mr-message", h.message));
  // what happens to them: sent to the server, or kept here
  const std::string server = mapReportServer(h.server);
  p.append(el("p", "note", server.empty() ? t("mapReport.noServer", {}) : t("mapReport.serverNote", {{"server", server}})));
  El pick = el("button", "btn mr-pick", "🚩 " + t("mapReport.pick", {}));
  pick.type("button");
  pick.onclick(h.pick);
  p.append(pick);
  El list = el("ul", "mr-list");
  const std::shared_ptr<MapReports> reports = h.reports;
  if (!reports || reports->list.empty()) p.append(el("p", "note", t("mapReport.empty", {})));
  else {
    for (const MapReport& r : reports->list) {
      El li = el("li", "mr-item");
      El text = el("div", "mr-text");
      text.append(el("b", "", t("mapReport.cat." + r.category, {})));
      std::string where = (r.hit.empty() ? std::string() : t("mapReport.hit." + r.hit, {}) + " · ") + degrees(r.lat) + ", " + degrees(r.lon);
      if (!r.region.empty()) where += " · " + r.region;
      text.append(el("small", "", where));
      if (!r.note.empty()) text.append(el("span", "mr-note-text", r.note));
      text.append(el("small", r.sent ? "mr-sent" : "mr-local",
                     plat::formatDate(r.time, h.locale, {.dateStyle = "medium", .timeStyle = "short"}) + " · " + t(r.sent ? "mapReport.sent" : "mapReport.local", {})));
      El del = el("button", "btn ghost mr-del", "✕");
      del.type("button");
      const std::string label = t("mapReport.delete", {});
      del.title(label);
      del.setAttribute("aria-label", label + ": " + t("mapReport.cat." + r.category, {}));
      const std::string id = r.id;
      del.onclick([reports, id] { reports->remove(id); });
      li.append(text, del);
      list.append(li);
    }
    p.append(list);
  }
  El b = el("div", "buttons");
  if (!server.empty() && reports && reports->pending() > 0 && h.send) {
    El send = el("button", "btn", t("mapReport.send", {}));
    send.type("button");
    send.onclick(h.send);
    b.append(send);
  }
  if (reports && !reports->list.empty()) {
    El copy = el("button", "btn ghost", t("mapReport.copy", {}));
    copy.type("button");
    copy.onclick([reports, copy, t] {
      plat::copyText(mapReportsGeoJson(reports->list));
      copy.textContent(t("mapReport.copied", {}));
    });
    b.append(copy);
  }
  El back = el("button", "btn ghost", t("back", {}));
  back.type("button");
  back.onclick(h.back);
  b.append(back);
  p.append(b);
  // the server's address (the same setting as for an account – net/client.ts): typed once, kept
  if (h.setServer) {
    El row = el("label", "mr-server");
    row.append(el("span", "", t("mapReport.serverAddress", {})));
    El field = el("input");
    field.type("url");
    field.placeholder("https://");
    // (2.2: the address in use – the official server when none is typed; emptied, the field brings that back)
    field.value(server);
    field.set("autocomplete", "off");
    field.set("spellcheck", false);
    const std::function<void(const std::string&)> set = h.setServer;
    field.onchange([field, set] { set(field.value().empty() ? std::string() : mapReportServer(field.value())); });
    row.append(field);
    p.append(row);
    if (!server.empty()) {
      El off = el("button", "btn ghost mr-server-off", t("mapReport.serverOff", {}));
      off.type("button");
      off.onclick([set] { set(NO_SERVER); });
      p.append(off);
    }
  }
  o.append(p);
  return o;
}

}  // namespace fs
