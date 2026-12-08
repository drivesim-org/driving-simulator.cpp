// LINK: net ui reality render engine game world geo sim i18n audio input core platform
// SPDX-License-Identifier: AGPL-3.0-only
// Origin: tests/net/net.test.ts @ v1.7.7 ("images") – and the rest of 2.4's lane p
/**
 * The players' photos (net/images.h): the server's objects read, the checks before an upload,
 * the upload's multipart body, the pictures round a place fetched by squares, the addresses of
 * private pictures – and on the native page: the upload panel (a picture chosen, its preview, the
 * place from the game, sent), the big map's layer of the photos, the viewer of a photo and of a
 * panorama, the server's pictures for the reality view.  Against a fake server in the process
 * (net_server_test does the upload against the real one, where CI starts it).
 *
 *   tools/t.sh net_images_test
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <chrono>
#include <mutex>
#include <thread>
#include <string>

#include "game/settings.h"
#include "geo/utm.h"
#include "net/images.h"
#include "net/online.h"
#include "platform/canvas.h"
#include "platform/native/dom_native.h"
#include "platform/native/native.h"
#include "platform/plat.h"
#include "ui/maplayers.h"
#include "ui/netpanels.h"
#include "ui/photoviewer.h"

using namespace fs;
using namespace fs::net;

namespace {

/** run the host until `done` or `ms` passed (real time: the network's threads and the timers take their own) */
bool pumpUntil(const std::function<bool()>& done, double ms = 15000) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(static_cast<long>(ms));
  while (!done()) {
    if (std::chrono::steady_clock::now() > end) return false;
    if (plat::native::pump() == 0) std::this_thread::sleep_for(std::chrono::milliseconds(2));
  }
  return true;
}

template <class T>
T run(Task<T> t) {
  const bool ok = pumpUntil([&] { return t.done(); });
  assert(ok);
  if constexpr (!std::is_void_v<T>) return t.get();
  else t.get();
}

plat::Response json(int status, const std::string& body) {
  plat::Response r;
  r.status = status;
  r.body.assign(body.begin(), body.end());
  r.contentType = "application/json";
  return r;
}

std::string header(const plat::Request& r, const std::string& name) {
  for (const auto& [k, v] : r.headers)
    if (k == name) return v;
  return "";
}

std::string text(const Bytes& b) { return std::string(b.begin(), b.end()); }

const char* INFO = R"({"name":"Test","server":"1.0.0","api":1,"capabilities":["accounts","images","images360","progress"],"limits":{"imageBytes":1000000},"registration":true})";

/** a JPEG of w × h made by the native canvas */
Bytes jpeg(int w, int h) {
  Canvas c(w, h);
  Ctx2D g = c.getContext2D();
  g.fillStyle("#3a7bd5");
  g.fillRect(0, 0, w, h);
  g.fillStyle("#ffcc00");
  g.fillRect(w / 4.0, h / 4.0, w / 2.0, h / 2.0);
  return dataUrlBytes(c.toDataURL("image/jpeg", 0.9));
}

void drain() {
  for (int i = 0; i < 50; i++) plat::native::pump();
  plat::native::drain();
}

/** the fake server the native network answers for (on its own thread) */
struct Fake {
  std::mutex m;
  std::vector<plat::Request> asked;
  std::vector<std::string> stored;  // the images it holds, as JSON objects
  int nextId = 1;
};
Fake fake;

plat::Response answer(const plat::Request& r) {
  std::lock_guard<std::mutex> lock(fake.m);
  fake.asked.push_back(r);
  const std::string api = "https://srv.test/api/v1";
  if (r.url == api + "/info") return json(200, INFO);
  if (r.url == api + "/me") return json(200, R"({"id":"a1","name":"Anna","admin":false,"created":"2026-01-01"})");
  if (r.url.rfind(api + "/images?bbox=", 0) == 0) {
    std::string list = "[";
    for (const std::string& s : fake.stored) list += (list.size() > 1 ? "," : "") + s;
    return json(200, R"({"images":)" + list + "]}");
  }
  if (r.url == api + "/images" && r.method == "POST") {
    const std::string body = text(r.body);
    // (the meta part, as the game wrote it)
    const size_t at = body.find("name=\"meta\"\r\n\r\n");
    assert(at != std::string::npos);
    const size_t from = at + 15;
    Json meta;
    assert(Json::parse(body.substr(from, body.find("\r\n", from) - from), meta));
    const std::string id = std::to_string(fake.nextId++);
    Json img = meta;
    img.set("id", id);
    img.set("owner", "a1");
    img.set("ownerName", "Anna");
    img.set("width", 64);
    img.set("height", 32);
    img.set("thumb", body.find("name=\"thumb\"") != std::string::npos ? Json("/api/v1/images/" + id + "/thumb") : Json());
    fake.stored.push_back(img.stringify());
    Json out = Json::makeObject();
    out.set("image", img);
    return json(201, out.stringify());
  }
  if (r.url.rfind(api + "/images/", 0) == 0 && r.url.find("/file") != std::string::npos) {
    plat::Response res;
    res.status = 200;
    res.body = jpeg(64, 32);
    res.contentType = "image/jpeg";
    return res;
  }
  if (r.url.rfind(api + "/images/", 0) == 0 && r.method == "DELETE") {
    fake.stored.clear();
    return json(200, "{}");
  }
  return json(404, R"({"error":"not_found","message":"Not found"})");
}

}  // namespace

int main() {
  plat::native::setNetwork(answer);
  plat::native::useNetwork(true);

  std::printf("  images: the server's objects read, the checks before an upload (1.7.7's test)\n");
  {
    Json j;
    assert(Json::parse(R"({"image":{"id":7,"lat":51.25,"lon":9.4,"kind":"pano360","visibility":"public","owner":"a1","ownerName":"Anna","heading":null,"thumb":null,"width":4000,"height":2000}})", j));
    const std::optional<ServerImage> img = parseImage(j);
    assert(img && img->id == "7" && img->kind == "pano360" && std::isnan(img->heading) && !img->hasThumb && img->visibility == "public");
    Json bad;
    assert(Json::parse(R"({"id":1,"lat":"x","lon":9})", bad));
    assert(!parseImage(bad));
    Json owned;
    assert(Json::parse(R"({"id":"9","lat":51,"lon":9,"owner":{"id":"b2","name":"Bea"},"thumb":"/api/v1/images/9/thumb"})", owned));
    const std::optional<ServerImage> o = parseImage(owned);
    assert(o && o->owner == "b2" && o->ownerName == "Bea" && o->hasThumb && o->kind == "photo" && o->visibility == "private");
    assert(twoToOne(4000, 2000) && twoToOne(4001, 2000) && !twoToOne(4000, 2100));
    UploadMeta meta;
    meta.lat = 51;
    meta.lon = 9;
    assert(checkUpload("image/jpeg", 10, meta, 1000, 10, 10).empty());
    assert(checkUpload("image/gif", 10, meta, 1000, 10, 10) == "net.imgBadType");
    assert(checkUpload("image/png", 2000, meta, 1000, 10, 10) == "net.imgTooBig");
    UploadMeta nowhere = meta;
    nowhere.lat = JS_NAN;
    assert(checkUpload("image/png", 10, nowhere, 1000, 10, 10) == "net.imgNoPlace");
    UploadMeta pano = meta;
    pano.kind = "pano360";
    assert(checkUpload("image/png", 10, pano, 1000, 300, 200) == "net.imgNot21");
    ImageMeta m;
    m.width = 4000;
    m.height = 2000;
    assert(kindOf(m) == "pano360");
    m.pano = false;
    assert(kindOf(m) == "photo");
    assert(sniffImageType(jpeg(8, 8)) == "image/jpeg");
    const Bytes three = {1, 2, 3, 4, 5};
    assert(dataUrlBytes(dataUrl("image/png", three)) == three);
  }

  std::printf("  the upload's body: the meta, the file and the preview as parts\n");
  {
    const Bytes body = multipartBody("XyZ", {{"meta", "", "", Bytes{'{', '}'}}, {"file", "a\"b.jpg", "image/jpeg", Bytes{1, 2}}});
    const std::string t = text(body);
    assert(t.find("--XyZ\r\nContent-Disposition: form-data; name=\"meta\"\r\n\r\n{}\r\n") == 0);
    assert(t.find("name=\"file\"; filename=\"a_b.jpg\"\r\nContent-Type: image/jpeg\r\n\r\n\x01\x02\r\n--XyZ--\r\n") != std::string::npos);
  }

  // the client of the fake server
  ClientOptions co;
  co.fetch = [](plat::Request r) -> Task<plat::Response> {
    // (an answer comes later, as the network's does: the requests under way can be counted)
    co_await plat::sleep(0);
    co_return answer(r);
  };
  ServerClient c(co);
  c.setServer("https://srv.test");
  c.setToken("tok-0123456789");
  assert(run(c.connect()) && c.has("images"));

  std::printf("  uploading: the token, a multipart body, the image back\n");
  {
    UploadMeta meta;
    meta.lat = 51.3;
    meta.lon = 9.45;
    meta.heading = 123.456;
    meta.title = "Rathaus";
    meta.visibility = "public";
    const std::optional<ServerImage> img = run(uploadImage(c, jpeg(64, 32), "rathaus.jpg", "image/jpeg", meta, jpeg(8, 4)));
    assert(img && img->id == "1" && img->title == "Rathaus" && img->hasThumb && std::abs(img->heading - 123.5) < 1e-9);
    const plat::Request& post = fake.asked.back();
    assert(header(post, "Authorization") == "Bearer tok-0123456789");
    assert(header(post, "Content-Type").rfind("multipart/form-data; boundary=----fahrsim", 0) == 0);
  }

  std::printf("  the pictures round a place: by squares, at most 9 and 2 at a time, once in a while\n");
  {
    ImageCache cache(c);
    int changes = 0;
    cache.onChange = [&] { changes++; };
    const size_t before = fake.asked.size();
    cache.want(9.4, 51.25, 9.5, 51.35, 1000);  // 3 × 3 squares: 2 at once
    assert(cache.busy() == 2);
    drain();
    assert(cache.busy() == 0 && fake.asked.size() == before + 2);
    assert(cache.all().size() == 1 && changes >= 1);
    cache.want(9.4, 51.25, 9.5, 51.35, 2000);  // the others now
    drain();
    assert(fake.asked.size() == before + 4);
    cache.want(9.4, 51.25, 9.5, 51.35, 3000);
    cache.want(9.4, 51.25, 9.5, 51.35, 3500);  // (2 under way: nothing more meanwhile)
    drain();
    assert(fake.asked.size() == before + 6);
    cache.want(9.4, 51.25, 9.5, 51.35, 4000);
    drain();
    cache.want(9.4, 51.25, 9.5, 51.35, 5000);
    drain();
    assert(fake.asked.size() == before + 9);
    cache.want(9.4, 51.25, 9.5, 51.35, 6000);  // all fetched a moment ago
    drain();
    assert(fake.asked.size() == before + 9);
    cache.want(0, 40, 1, 41, 7000);  // (far too much at once: nothing)
    assert(cache.busy() == 0);
    assert(cache.near(51.3, 9.45, 50).size() == 1 && cache.near(51.31, 9.45, 50).empty());
  }

  std::printf("  addresses: a public one straight from the server, a private one fetched with the token\n");
  {
    ImageUrls urls(c);
    ServerImage pub;
    pub.id = "1";
    pub.visibility = "public";
    pub.hasThumb = false;
    assert(run(urls.url(pub, "thumb")) == "https://srv.test/api/v1/images/1/file");
    ServerImage priv = pub;
    priv.id = "2";
    priv.visibility = "private";
    const size_t before = fake.asked.size();
    const std::string a = run(urls.url(priv, "file"));
    assert(a.rfind("data:image/jpeg;base64,", 0) == 0);
    assert(run(urls.url(priv, "file")) == a && fake.asked.size() == before + 1);  // (kept)
    assert(header(fake.asked.back(), "Authorization") == "Bearer tok-0123456789");
    urls.forget("2");
    run(urls.url(priv, "file"));
    assert(fake.asked.size() == before + 2);
  }

  std::printf("  the viewer: a photo (zoomed by the wheel), a panorama (the map steps aside)\n");
  {
    const dom::El root = dom::el("div", "ui");
    dom::body().append(root);
    int closed = 0;
    ViewerOptions o;
    o.url = dataUrl("image/jpeg", jpeg(64, 32));
    o.caption = "Rathaus · Anna";
    o.closeLabel = "Back";
    o.onClose = [&] { closed++; };
    PhotoViewer v(o);
    root.append(v.node);
    drain();
    assert(root.querySelector(".net-viewer .net-viewer-photo"));
    assert(root.querySelector(".net-viewer-cap").textContent() == "Rathaus · Anna");
    assert(!root.querySelector(".net-viewer .btn.warn") && "no delete button for another's picture");
    dom::Event wheel;
    wheel.type = "wheel";
    wheel.deltaY = -300;
    dom::native::dispatch(root.querySelector(".net-viewer-stage"), wheel);
    assert(v.zoomK() > 1.5);
    root.querySelector(".net-viewer .x-close").click();
    assert(closed == 1 && v.closed() && !root.querySelector(".net-viewer"));

    std::vector<bool> covered;
    int deleted = 0;
    ViewerOptions p;
    p.url = dataUrl("image/jpeg", jpeg(128, 64));
    p.pano = true;
    p.heading = 90;
    p.deleteLabel = "Delete";
    p.onDelete = [&] { deleted++; };
    p.cover = [&](bool on) { covered.push_back(on); };
    PhotoViewer pv(p);
    root.append(pv.node);
    assert(pumpUntil([&] { return pv.status() != "loading"; }));
    assert(pv.status() == "shown" && pv.panoActive());
    assert(std::abs(pv.sphere()->yaw + M_PI / 2) < 1e-9 && "the player looks north first");
    assert(covered == std::vector<bool>{true});
    root.querySelector(".net-viewer .btn.warn").click();
    assert(deleted == 1);
    pv.close();
    assert(covered == (std::vector<bool>{true, false}));
    root.remove();
  }

  std::printf("  in the game: the upload panel, the map's layer, the viewer, the reality view\n");
  {
    // (the page's client talks to the fake server through the native network)
    Settings s;
    s.server = "https://srv.test";
    s.lang = "en";
    plat::localStorage().setItem("fahrsim.server.tokens", R"({"https://srv.test":"tok-0123456789"})");
    const dom::El root = dom::el("div", "ui");
    dom::body().append(root);
    dom::El shown;
    OnlineHost h;
    h.settings = &s;
    h.ui = root;
    h.show = [&](dom::El node) {
      if (shown) shown.remove();
      shown = node;
      if (node) root.append(node);
    };
    h.message = [](const std::string&, const std::string&) {};
    const auto [gx, gz] = latLonToWorld(51.31, 9.46);
    h.where = [gx = gx, gz = gz]() -> std::optional<OnlineHost::Where> { return OnlineHost::Where{gx, gz, -M_PI / 2}; };
    std::function<void(double, double)> picked;
    h.pickOnMap = [&](std::function<void(double, double)> done) { picked = std::move(done); };
    std::vector<bool> covered;
    h.cover = [&](bool on) { covered.push_back(on); };
    int photosChanged = 0;
    h.photosChanged = [&] { photosChanged++; };
    {
      std::lock_guard<std::mutex> lock(fake.m);
      fake.stored.clear();
    }
    Online on(h);
    assert(pumpUntil([&] { return on.client.has("images") && on.client.signedIn(); }));
    assert(extraLayers.photos);

    // the account panel offers the upload
    on.account([] {});
    drain();
    dom::El go;
    for (const dom::El& b : root.querySelectorAll(".net-panel .btn"))
      if (b.textContent() == on.t("net.upload")) go = b;
    assert(go && "the account panel has the upload");
    go.click();
    drain();
    assert(root.querySelector(".net-panel h1").textContent() == on.t("net.upload"));
    // a picture chosen: its preview, its size, the place where the player is (it carries none)
    plat::native::filesToPick.push_back({"Marktplatz.jpg", jpeg(64, 32)});
    root.querySelector(".net-panel .net-file").click();
    assert(pumpUntil([&] { return static_cast<bool>(root.querySelector(".net-panel .net-thumb")); }));
    const std::string panel = root.querySelector(".net-panel").textContent();
    assert(panel.find("64×32") != std::string::npos);
    assert(panel.find("51.31000, 9.46000") != std::string::npos && "the place where the player is");
    assert(root.querySelector(".net-panel input[type=number]").value() == "90" && "the direction the player looks (east)");
    assert(root.querySelectorAll(".net-panel input.net-input")[1].value() == "Marktplatz");
    // the place picked on the map instead
    for (const dom::El& b : root.querySelectorAll(".net-panel .btn.small"))
      if (b.textContent() == on.t("net.placeMap")) b.click();
    assert(picked);
    const auto [mx, mz] = latLonToWorld(51.3, 9.45);
    picked(mx, mz);
    drain();
    assert(root.querySelector(".net-panel").textContent().find("51.30000, 9.45000") != std::string::npos);
    dom::native::choose(root.querySelectorAll(".net-panel select")[1], "public");
    // sent
    for (const dom::El& b : root.querySelectorAll(".net-panel .btn"))
      if (b.textContent() == on.t("net.uploadGo")) b.click();
    assert(pumpUntil([&] { return root.querySelector(".net-panel").textContent().find(on.t("net.uploaded")) != std::string::npos; }));
    {
      std::lock_guard<std::mutex> lock(fake.m);
      assert(fake.stored.size() == 1);
      Json img;
      assert(Json::parse(fake.stored[0], img));
      assert(img.at("visibility").str == "public" && img.at("kind").str == "photo" && std::abs(img.at("lat").number - 51.3) < 1e-6);
      assert(img.at("title").str == "Marktplatz" && img.at("heading").number == 90 && !img.at("thumb").isNull());
    }
    assert(on.images.all().size() == 1 && photosChanged >= 1);

    // the map's layer: drawn where it was taken, a tap there opens it
    const MapScale sx = [](double x) { return 200 + x * 0.5; };
    const MapScale sy = [](double z) { return 200 + z * 0.5; };
    const double px = sx(mx), py = sy(mz);
    Canvas mapCanvas(400, 400);
    on.drawPhotos(mapCanvas.getContext2D(), 400, 400, 0.5, sx, sy);
    assert(!on.photoAt(px + 40, py, 0.5, sx, sy) && "nothing far from it");
    assert(!on.photoAt(px, py, 0.01, sx, sy) && "not when the map is far out");
    std::function<void()> open = on.photoAt(px + 3, py - 2, 0.5, sx, sy);
    assert(open);
    open();
    assert(pumpUntil([&] { return static_cast<bool>(on.viewer); }));
    // (a public picture straight from the server's address – the page's <img> loads it; the native page loads none)
    const dom::El photo = root.querySelector(".net-viewer .net-viewer-photo");
    assert(photo);
    const std::string src = photo.get("src").empty() ? photo.getAttribute("src") : photo.get("src");
    std::printf("    the viewer shows %s\n", src.c_str());
    const std::string id = on.images.all().begin()->first;  // (the fake server counts on from the uploads above)
    assert(src == "https://srv.test/api/v1/images/" + id + "/file");
    assert(root.querySelector(".net-viewer-cap").textContent().find("Marktplatz") != std::string::npos);
    assert(root.querySelector(".net-viewer .btn.warn") && "the own picture can be deleted");
    on.viewer->close();
    assert(!root.querySelector(".net-viewer"));

    // the reality view: the server's pictures near the car
    const std::vector<StreetImage> near = run(on.realityImages(51.3001, 9.4501));
    assert(near.size() == 1 && near[0].id == "server:" + id && near[0].title == "Marktplatz" && near[0].located);
    assert(near[0].url == "https://srv.test/api/v1/images/" + id + "/file" && near[0].thumb == "https://srv.test/api/v1/images/" + id + "/thumb");
    assert(run(on.realityImages(52.5, 13.4)).empty());
    root.remove();
  }

  std::printf("ok\n");
  return 0;
}
