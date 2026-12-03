// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.2 – issue #1, items 3 and 4 (neither is in 1.7.7, so there is no test of the original to mirror):
 *
 *   the order of the regions (A–Z, Z–A, or as the index gives them): regionOrder, the search of regions,
 *     the choice kept (MapPrefs.regionSort), the settings' list drawn in it;
 *   map problems reported from the picture: the list kept (add, delete, stored and read back, broken entries
 *     left out, GeoJSON for the developer), the spot met by a ray from the camera on a test scene (a building, a
 *     road, the ground, the sky), a tap on the picture in the marking mode, the form and the list, and the
 *     upload: the server's address, its request and body, asking the server first, marking what was sent.
 *
 *   tools/t.sh mapreport_test
 */
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

#include "core/task.h"
#include "engine/engine.h"
#include "engine/geometries.h"
#include "game/mapreports.h"
#include "game/settings.h"
#include "i18n/index.h"
#include "platform/dom.h"
#include "platform/json.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/mapreport.h"
#include "ui/mapstyle.h"
#include "ui/placesearch.h"
#include "ui/regions.h"
#include "world/regions.h"

using namespace fs;
using dom::El;

namespace {

int failures = 0;

void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) failures++;
}

bool near(double a, double b, double tol = 1e-6) { return std::abs(a - b) <= tol; }

std::string text(const El& e) { return dom::native::text(e); }

MapReportT tEn() {
  return [](const std::string& k, const TrParams& v) { return tr(k, "en", v); };
}

std::vector<std::string> names(const std::vector<std::string>& all, const std::vector<size_t>& order) {
  std::vector<std::string> out;
  for (size_t i : order) out.push_back(all[i]);
  return out;
}

/** a fake server: what it was asked, and what it answers */
struct FakeServer {
  std::vector<plat::Request> asked;
  bool takes = true;
  int status = 201;
  int n = 0;
  MapReportFetch fetch() {
    return [this](plat::Request req) -> Task<plat::Response> {
      asked.push_back(req);
      plat::Response res;
      std::string body;
      if (req.url.ends_with("/api/v1/info")) {
        res.status = 200;
        body = takes ? R"({"api":1,"capabilities":["accounts","mapReports"]})" : R"({"api":1,"capabilities":["accounts"]})";
      } else {
        res.status = status;
        if (status >= 200 && status < 300) body = R"({"report":{"id":"srv)" + std::to_string(++n) + R"(","done":false}})";
      }
      res.body.assign(body.begin(), body.end());
      co_return res;
    };
  }
};

MapReport sample(const std::string& id, const std::string& category) {
  MapReport r;
  r.id = id;
  r.x = 120.5;
  r.y = 181.25;
  r.z = -340.25;
  r.lat = 51.2563;
  r.lon = 9.4181;
  r.hit = "road";
  r.region = "kassel";
  r.category = category;
  r.note = "Hier gilt 30, nicht 50";
  r.version = "2.1.1";
  r.time = 1795977000000;   // 2026-11-29T18:30:00.000Z
  return r;
}

}  // namespace

int main() {
  plat::native::manualClock(true);

  // ---------------------------------------------------------------- item 4: the order of the regions
  {
    const std::vector<std::string> all = {"Südwest-Hessen", "Köln", "aachen", "Bonn", "Zwickau", "Aichach", "Ölbronn"};
    check(names(all, regionOrder(all, "")) == all, "as listed: the index's order (the default)");
    check(names(all, regionOrder(all, "az")) == std::vector<std::string>{"aachen", "Aichach", "Bonn", "Köln", "Ölbronn", "Südwest-Hessen", "Zwickau"},
          "A–Z: as German sorts (small and capital letters together, Ö beside O)");
    check(names(all, regionOrder(all, "za")) == std::vector<std::string>{"Zwickau", "Südwest-Hessen", "Ölbronn", "Köln", "Bonn", "Aichach", "aachen"}, "Z–A: the other way");
    check(names(all, regionOrder(all, "nonsense")) == all, "an unknown order: as listed");

    const std::vector<RegionSource> regions = {{"hamm", "Hamm", "Deutschland", 0, 0},       {"hersfeld", "Bad Hersfeld", "Deutschland", 0, 0},
                                               {"hamburg", "Hamburg", "Deutschland", 0, 0}, {"hannover", "Hannover", "Deutschland", 0, 0},
                                               {"bonn", "Bonn", "Deutschland", 0, 0}};
    const auto labels = [](const std::vector<PlaceHit>& hits) {
      std::vector<std::string> out;
      for (const PlaceHit& h : hits) out.push_back(h.label);
      return out;
    };
    const auto plain = [](const RegionSource& r) { return r.name; };
    check(labels(searchRegions("ha", regions, 3, plain)) == std::vector<std::string>{"Hamm", "Hamburg", "Hannover"}, "the search: the best fits first, as before");
    check(labels(searchRegions("ha", regions, 3, plain, "az")) == std::vector<std::string>{"Hamburg", "Hamm", "Hannover"}, "the search A–Z");
    check(labels(searchRegions("ha", regions, 3, plain, "za")) == std::vector<std::string>{"Hannover", "Hamm", "Hamburg"}, "the search Z–A");
    check(labels(searchRegions("deutschland", regions, 2, plain, "az")) == std::vector<std::string>{"Bad Hersfeld", "Bonn"}, "a country: its regions A–Z, the limit kept");
    check(labels(searchRegions("deutschland", regions, 2, plain, "za")) == std::vector<std::string>{"Hannover", "Hamm"}, "… and Z–A");

    // the choice is kept with the map's preferences; something else stored is no choice
    plat::localStorage().removeItem("fahrsim2.mapPrefs");
    check(loadMapPrefs().regionSort.empty(), "nothing chosen: as listed");
    MapPrefs p = loadMapPrefs();
    p.regionSort = "za";
    saveMapPrefs(p);
    check(loadMapPrefs().regionSort == "za" && loadMapPrefs().style == "dark", "Z–A kept, the rest as it was");
    plat::localStorage().setItem("fahrsim2.mapPrefs", R"({"style":"light","online":true,"regionSort":"zz"})");
    check(loadMapPrefs().regionSort.empty() && loadMapPrefs().style == "light", "an unknown order stored: as listed");
    plat::localStorage().removeItem("fahrsim2.mapPrefs");

    // the settings' list of regions: drawn in the order chosen there (the site's own map stays first)
    const std::string dir = (std::filesystem::temp_directory_path() / "fahrsim-mapreport-test").string();
    std::filesystem::create_directories(dir);
    {
      std::ofstream f(dir + "/regions.json");
      f << R"({"latest":"koeln","regions":[{"id":"suedwest","name":"Südwest-Hessen","box":[0,0,1,1]},{"id":"koeln","name":"Köln","box":[0,0,1,1]},)"
        << R"({"id":"aichach","name":"Aichach","box":[0,0,1,1]},{"id":"bonn","name":"Bonn","box":[0,0,1,1]}]})";
    }
    plat::native::mount("map-assets/", dir + "/");
    // (the index read through the settings' own loader – 2.1.2: it never was, natively: the question asked as a ternary inside co_await came back unanswered)
    {
      const std::optional<RegionIndex> idx = plat::native::wait(loadRegionIndex(true, "map-assets/"));
      check(idx && idx->regions.size() == 4, "the settings read the index of regions");
    }
    Settings s;
    El box = regionSettings(s, tEn());
    dom::body().append(box);
    plat::native::drain();
    const auto options = [&box] {
      std::vector<std::string> out;
      for (const El& o : box.querySelector("select").children()) out.push_back(o.value());
      return out;
    };
    check(options() == std::vector<std::string>{"", "suedwest", "koeln", "aichach", "bonn"}, "the settings' list: as the index gives it");
    std::vector<El> chips = box.querySelectorAll(".region-sort .btn.chip");
    check(chips.size() == 3 && chips[0].getAttribute("aria-pressed") == "true", "three orders offered, the default pressed");
    if (chips.size() == 3) {
      chips[1].click();
      check(options() == std::vector<std::string>{"", "aichach", "bonn", "koeln", "suedwest"}, "A–Z chosen: the list A–Z");
      check(loadMapPrefs().regionSort == "az" && chips[1].getAttribute("aria-pressed") == "true", "… kept and pressed");
      chips[2].click();
      check(options() == std::vector<std::string>{"", "suedwest", "koeln", "bonn", "aichach"}, "Z–A chosen: the list Z–A");
    }
    El again = regionSettings(s, tEn());
    plat::native::drain();
    check(again.querySelectorAll(".region-sort .btn.chip")[2].getAttribute("aria-pressed") == "true", "the settings opened again: Z–A still chosen");
    box.remove();
    plat::native::unmountAll();
    plat::localStorage().removeItem("fahrsim2.mapPrefs");
  }

  // ---------------------------------------------------------------- item 3: the list of reports
  {
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
    MapReports reports;
    check(reports.list.empty(), "nothing reported yet");
    MapReport a = sample("", "speed_limit");
    a.time = 0;
    a.note = "  Tempo\t30  ";
    const MapReport& added = reports.add(a);
    check(added.id.size() >= 8 && added.id.starts_with("mr-"), "a report gets an id of its own");
    check(added.time == plat::dateMs() && added.note == "Tempo 30", "… the time, and its note cleaned");
    reports.add(sample("mr-second-one", "building"));
    check(reports.list.size() == 2 && reports.list[0].id == "mr-second-one", "newest first");
    check(reports.pending() == 2, "neither sent");
    MapReports read;
    check(read.list.size() == 2 && read.list[0].category == "building" && read.list[1].category == "speed_limit" && near(read.list[0].x, 120.5) && near(read.list[0].z, -340.25) &&
              read.list[0].region == "kassel" && read.list[0].hit == "road" && read.list[0].note == "Hier gilt 30, nicht 50",
          "kept on the device and read back as it was");
    check(reports.remove("mr-second-one") && !reports.remove("mr-second-one"), "deleted once");
    check(MapReports().list.size() == 1, "… also from the device");
    // an unknown category is 'other'; only so many are kept
    reports.add(sample("mr-odd-category", "weather"));
    check(reports.list[0].category == "other", "an unknown category: other");
    for (int i = 0; i < static_cast<int>(MAP_REPORTS_KEPT) + 5; i++) reports.add(sample("mr-many-" + std::to_string(i), "other"));
    check(reports.list.size() == MAP_REPORTS_KEPT && reports.list[0].id == "mr-many-" + std::to_string(MAP_REPORTS_KEPT + 4), "only the newest are kept");

    // broken entries stored are left out
    const std::vector<MapReport> fromText = mapReportsFromJson(
        R"([{"id":"mr-good-entry","category":"road_missing","x":1,"y":2,"z":3,"lat":51,"lon":9,"ms":5,"sent":true,"serverId":"abc"},)"
        R"({"id":"short","category":"other","x":1,"y":2,"z":3,"lat":51,"lon":9,"ms":5},)"
        R"({"id":"mr-no-place-x","category":"other","x":"one","y":2,"z":3,"lat":51,"lon":9,"ms":5},)"
        R"({"id":"mr-bad-category","category":"weather","x":1,"y":2,"z":3,"lat":51,"lon":9,"ms":5},7])");
    check(fromText.size() == 1 && fromText[0].id == "mr-good-entry" && fromText[0].sent && fromText[0].serverId == "abc", "broken entries are left out");
    check(mapReportsFromJson("not json").empty() && mapReportsFromJson("{}").empty(), "no list: none");

    // the copy for the developer: GeoJSON, longitude first
    Json g;
    check(Json::parse(mapReportsGeoJson({sample("mr-geojson-one", "road_wrong")}), g), "GeoJSON is JSON");
    const Json& f0 = g.at("features").array.at(0);
    check(g.at("type").str == "FeatureCollection" && f0.at("geometry").at("type").str == "Point" && near(f0.at("geometry").at("coordinates").array[0].number, 9.4181) &&
              near(f0.at("geometry").at("coordinates").array[1].number, 51.2563) && f0.at("properties").at("category").str == "road_wrong",
          "a point each, [lon, lat], its fields as properties");
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
  }

  // ---------------------------------------------------------------- item 3: the upload's request
  {
    check(mapReportTime(1795977000000) == "2026-11-29T18:30:00.000Z", "the time as ISO-8601 in UTC");
    check(mapReportBody(sample("mr-body-0001", "speed_limit")) ==
              R"({"id":"mr-body-0001","lat":51.2563,"lon":9.4181,"x":120.5,"y":181.25,"z":-340.25,"region":"kassel","category":"speed_limit","note":"Hier gilt 30, nicht 50","version":"2.1.1","time":"2026-11-29T18:30:00.000Z"})",
          "the body of POST /api/v1/map-reports (server/PROTOCOL.md)");
    MapReport longNote = sample("mr-body-0002", "other");
    longNote.note = std::string(600, 'x');
    Json b;
    check(Json::parse(mapReportBody(longNote), b) && b.at("note").str.size() == MAP_REPORT_NOTE, "a note is cut to the server's limit");

    check(mapReportServer("") == OFFICIAL_SERVER && mapReportServer("  ") == OFFICIAL_SERVER, "nothing set: the official server");
    check(mapReportServer("none") == "" && mapReportServer(" None ") == "", "none: no server");
    check(mapReportServer("  fahrsim.example.org/ ") == "https://fahrsim.example.org", "https:// added, the slash gone");
    check(mapReportServer("localhost:8080") == "http://localhost:8080", "http:// for localhost");
    check(mapReportServer("192.168.1.20:8080/api/v1/") == "http://192.168.1.20:8080", "… and an IP address; /api/v1 taken off");
    check(mapReportServer("https://Example.org/fahrsim/?x=1#y") == "https://example.org/fahrsim", "no query, no fragment, the path kept");
    check(mapReportServer("ftp://example.org") == "" && mapReportServer("https://user@example.org") == "", "not an address the game may use");

    plat::localStorage().setItem("fahrsim.server.tokens", R"({"https://fahrsim.example.org":"Abc-123_xyz.0","https://other.org":"bad token!"})");
    check(mapReportToken("https://fahrsim.example.org") == "Abc-123_xyz.0", "the token stored for the server (net/client.ts)");
    check(mapReportToken("https://other.org") == "" && mapReportToken("https://none.org") == "", "no usable token: none");
    const plat::Request req = mapReportRequest(sample("mr-body-0001", "speed_limit"), "https://fahrsim.example.org", "Abc-123_xyz.0");
    bool json = false, auth = false;
    for (const auto& [k, v] : req.headers) {
      if (k == "Content-Type" && v == "application/json") json = true;
      if (k == "Authorization" && v == "Bearer Abc-123_xyz.0") auth = true;
    }
    check(req.url == "https://fahrsim.example.org/api/v1/map-reports" && req.method == "POST" && json && auth &&
              std::string(req.body.begin(), req.body.end()) == mapReportBody(sample("mr-body-0001", "speed_limit")),
          "POST to the server, JSON, the token as Bearer");
    plat::localStorage().removeItem("fahrsim.server.tokens");

    // sending: the server asked first; what is sent is marked; nothing twice
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
    auto reports = std::make_shared<MapReports>(false);
    reports->add(sample("mr-send-0001", "road_missing"));
    reports->add(sample("mr-send-0002", "building"));
    FakeServer srv;
    srv.takes = false;
    MapReportSend r = plat::native::wait(sendMapReports(reports, "fahrsim.example.org", srv.fetch()));
    check(r.unsupported && r.sent == 0 && srv.asked.size() == 1 && srv.asked[0].url == "https://fahrsim.example.org/api/v1/info", "a server without map reports: asked, nothing sent");
    srv.takes = true;
    reports->askedServer.clear();
    srv.asked.clear();
    int changed = 0;
    reports->onChange = [&changed] { changed++; };
    r = plat::native::wait(sendMapReports(reports, "fahrsim.example.org", srv.fetch()));
    check(r.sent == 2 && r.failed == 0 && srv.asked.size() == 3, "asked, then both sent");
    check(srv.asked.size() == 3 && srv.asked[1].method == "POST" && std::string(srv.asked[1].body.begin(), srv.asked[1].body.end()).find("\"id\":\"mr-send-0001\"") != std::string::npos,
          "the oldest first");
    check(reports->pending() == 0 && reports->byId("mr-send-0001")->serverId == "srv1" && reports->byId("mr-send-0002")->serverId == "srv2", "marked as sent, with the server's id");
    check(MapReports().pending() == 0 && changed == 1, "… kept so, and the list told");
    srv.asked.clear();
    r = plat::native::wait(sendMapReports(reports, "fahrsim.example.org", srv.fetch()));
    check(r.sent == 0 && srv.asked.empty(), "nothing left: nothing asked (the server's answer remembered)");
    // no answer: the rest waits
    reports->add(sample("mr-send-0003", "other"));
    reports->add(sample("mr-send-0004", "other"));
    srv.status = 0;
    r = plat::native::wait(sendMapReports(reports, "fahrsim.example.org", srv.fetch()));
    check(r.failed == 1 && r.sent == 0 && srv.asked.size() == 1 && reports->pending() == 2, "no answer: one tried, the rest waits, nothing marked");
    r = plat::native::wait(sendMapReports(reports, NO_SERVER, srv.fetch()));
    check(r.unsupported && srv.asked.size() == 1, "no server: nothing leaves the device");
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
  }

  // ---------------------------------------------------------------- item 3: the spot, by a ray from the camera
  {
    // a test scene: flat ground at y = 0, a building (10 m cube) 25…35 m ahead, a road (4 m wide, 10 cm high) to the right
    const auto world = make<Group>();
    const auto bldg = make<Mesh>(boxGeometry(10, 10, 10), basic());
    bldg->name = "bldg";
    bldg->position.set(0, 5, -30);
    world->add(bldg);
    const auto road = make<Mesh>(boxGeometry(4, 0.1, 40), basic());
    road->name = "ground";
    road->position.set(40, 0.05, -20);
    world->add(road);
    // (a mesh of another kind – a sign, a tree – is not the map)
    const auto other = make<Mesh>(boxGeometry(2, 2, 2), basic());
    other->name = "sign";
    other->position.set(-20, 1, -10);
    world->add(other);
    const std::function<double(double, double)> flat = [](double, double) { return 0.0; };

    std::optional<MapSpot> s = pickMapSpot(Vector3(0, 2, 0), Vector3(0, 0, -1), world.get(), flat);
    check(s && s->hit == "building" && near(s->z, -25, 1e-6) && near(s->y, 2, 1e-6) && near(s->x, 0), "straight ahead: the building's wall, 25 m away");
    Vector3 down(0, -2, -20);
    down.normalize();
    s = pickMapSpot(Vector3(20, 2, 0), down, world.get(), flat);
    check(s && s->hit == "ground" && near(s->z, -20, 0.05) && near(s->y, 0, 0.05) && near(s->x, 20), "beside it, looking down: the ground where the ray meets it");
    s = pickMapSpot(Vector3(40, 2, 0), down, world.get(), flat);
    check(s && s->hit == "road" && near(s->y, 0.1, 1e-6) && near(s->z, -19, 0.05), "on the road: its surface, before the ground under it");
    Vector3 toSign(-20, -1, -10);
    toSign.normalize();
    s = pickMapSpot(Vector3(0, 2, 0), toSign, world.get(), flat);
    check(s && s->hit == "ground", "a sign in the way is no part of the map: the ground behind it");
    s = pickMapSpot(Vector3(0, 2, 0), Vector3(0, 1, 0), world.get(), flat);
    check(!s, "the sky: nothing");
    bldg->visible = false;
    s = pickMapSpot(Vector3(0, 2, 0), Vector3(0, 0, -1), world.get(), flat);
    check(!s, "a building not shown is not met (and straight ahead never meets the ground)");
    bldg->visible = true;
    const std::function<double(double, double)> unknown = [](double, double) { return std::nan(""); };
    s = pickMapSpot(Vector3(20, 2, 0), down, world.get(), unknown);
    check(!s, "the ground not loaded: nothing");

    // the marking mode: a tap in the middle of the picture, through the camera
    const auto camera = perspectiveCamera(60, 2, 0.1, 3000);
    camera->position.set(0, 2, 0);
    camera->lookAt(0, 2, -1);
    camera->updateMatrixWorld();
    const El ui = dom::el("div");
    const El canvas = dom::el("canvas");
    dom::body().append(canvas, ui);
    dom::native::setRect(canvas, {0, 0, 800, 400});
    std::vector<MapSpot> picked;
    MapReportPickHost host;
    host.canvas = canvas;
    host.camera = camera;
    host.ui = ui;
    host.world = [&world]() -> Object3D* { return world.get(); };
    host.heightAt = flat;
    host.t = tEn();
    host.picked = [&picked](const MapSpot& spot) { picked.push_back(spot); };
    MapReportPick pick(host);
    const auto tapAt = [&canvas](double x, double y) {
      for (const char* type : {"pointerdown", "pointerup"}) {
        dom::Event e;
        e.type = type;
        e.clientX = x;
        e.clientY = y;
        e.pointerId = 3;
        e.pointerType = "touch";
        dom::native::dispatch(canvas, e);
      }
    };
    tapAt(400, 200);
    check(picked.empty(), "not marking: a tap is no spot");
    pick.start();
    El bar = ui.querySelector(".mr-bar");
    check(bar && !bar.hidden() && text(bar).find("Tap the place where the map is wrong") != std::string::npos, "marking: the bar says what to do");
    tapAt(400, 200);
    check(picked.size() == 1 && picked[0].hit == "building" && near(picked[0].z, -25, 1e-3), "a tap in the middle: the building straight ahead");
    check(!pick.active() && bar.hidden(), "one spot: the mode ends");
    pick.start();
    tapAt(400, 0);
    check(picked.size() == 1 && pick.active(), "the sky tapped: no spot, still marking");
    // a drag is no tap
    {
      dom::Event d;
      d.type = "pointerdown";
      d.clientX = 400;
      d.clientY = 300;
      d.pointerId = 4;
      d.pointerType = "touch";
      dom::native::dispatch(canvas, d);
      d.type = "pointerup";
      d.clientX = 460;
      dom::native::dispatch(canvas, d);
      check(picked.size() == 1, "a drag that looks round: no spot");
    }
    ui.querySelector(".mr-cancel").click();
    check(!pick.active() && bar.hidden(), "✕: marking ends");

    // the form: a category must be chosen; the note may stay empty
    std::string gotCat = "-", gotNote = "-";
    bool cancelled = false;
    El form = mapReportForm(MapSpot{1, 2, 3, "road"}, 51.25, 9.42, tEn(), [&](const std::string& c, const std::string& n) { gotCat = c, gotNote = n; },
                            [&cancelled] { cancelled = true; });
    dom::body().append(form);
    check(text(form).find("Road · 51.25000, 9.42000") != std::string::npos, "the form says what was met, and where");
    std::vector<El> cats = form.querySelectorAll(".mr-cat");
    check(cats.size() == 5 && text(cats[2]) == "Wrong speed limit", "the categories as buttons");
    El save = form.querySelectorAll(".buttons .btn")[1];
    save.click();
    check(gotCat == "-", "nothing chosen: nothing saved");
    if (cats.size() == 5) cats[2].click();
    check(cats.size() == 5 && cats[2].getAttribute("aria-pressed") == "true", "chosen: pressed");
    dom::native::type(form.querySelector("textarea"), "Zone 30 seit 2025");
    save.click();
    check(gotCat == "speed_limit" && gotNote == "Zone 30 seit 2025", "saved with the category and the note");
    form.querySelectorAll(".buttons .btn")[0].click();
    check(cancelled, "Cancel");
    form.remove();

    // the list: each report, ✕ deletes it, the copy for the developer
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
    auto reports = std::make_shared<MapReports>(false);
    reports->add(sample("mr-list-0001", "building"));
    reports->add(sample("mr-list-0002", "road_missing"));
    reports->list[1].sent = true;
    int picks = 0, backs = 0;
    MapReportListHost lh;
    lh.t = tEn();
    lh.locale = "en-GB";
    lh.reports = reports;
    lh.pick = [&picks] { picks++; };
    lh.back = [&backs] { backs++; };
    lh.server = NO_SERVER;
    El list = mapReportList(lh);
    dom::body().append(list);
    check(list.querySelectorAll(".mr-item").size() == 2, "both listed");
    check(text(list).find("Road missing") != std::string::npos && text(list).find("only on this device") != std::string::npos && text(list).find("sent") != std::string::npos,
          "each with its category and whether the server has it");
    check(text(list).find("No server is set") != std::string::npos && list.querySelectorAll(".buttons .btn").size() == 2, "no server: kept here, no \"Send now\", Copy and Back");
    list.querySelector(".mr-pick").click();
    check(picks == 1, "\"Mark a spot\"");
    list.querySelectorAll(".mr-del")[0].click();
    check(reports->list.size() == 1 && reports->list[0].id == "mr-list-0001", "✕ deletes that one");
    list.remove();
    lh.server = "fahrsim.example.org";
    El withServer = mapReportList(lh);
    check(text(withServer).find("Reports are sent to https://fahrsim.example.org.") != std::string::npos && text(withServer).find("Send now") == std::string::npos,
          "a server, nothing waiting: no \"Send now\"");
    reports->list[0].sent = false;
    int sends = 0;
    lh.send = [&sends] { sends++; };
    El waiting = mapReportList(lh);
    for (const El& b : waiting.querySelectorAll(".buttons .btn"))
      if (text(b) == "Send now") b.click();
    check(sends == 1, "a server and one waiting: \"Send now\"");
    plat::localStorage().removeItem(MAP_REPORTS_KEY);
  }

  std::printf("%s\n", failures == 0 ? "mapreport_test: all passed" : "mapreport_test: FAILED");
  return failures == 0 ? 0 : 1;
}
