// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/reality.ts @ v1.7.7
#include "ui/reality.h"

#include <algorithm>
#include <cmath>

#include "core/date.h"
#include "core/js.h"
#include "i18n/index.h"
#include "platform/canvas.h"
#include "reality/imagemeta.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

const std::vector<std::string> REMOTE = {"panoramax", "kartaview", "mapillary"};
/** search radius in metres: first close by, then further out */
constexpr double NEAR = 90;
constexpr double FAR = 300;

/** A Mapillary client token the operator of this copy built in (optional; players can enter their own). */
#ifdef FS_MAPILLARY_TOKEN
const std::string BUILT_IN_TOKEN = FS_MAPILLARY_TOKEN;
#else
const std::string BUILT_IN_TOKEN;
#endif

El link(const std::string& href, const std::string& text) {
  El a = el("a", "", text);
  a.href(href);
  a.setAttribute("target", "_blank");
  a.setAttribute("rel", "noopener noreferrer");
  return a;
}

bool& serviceOn(Settings::Reality& r, const std::string& s) {
  if (s == "panoramax") return r.panoramax;
  if (s == "kartaview") return r.kartaview;
  return r.mapillary;
}

/** text.slice(0, n) on UTF-8 (never cut into a character) */
std::string sliceText(const std::string& s, size_t n) {
  if (s.size() <= n) return s;
  size_t end = n;
  while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0) == 0x80) end--;
  return s.substr(0, end);
}

std::string joinNonEmpty(const std::vector<std::string>& parts, const std::string& sep) {
  std::vector<std::string> kept;
  for (const std::string& p : parts)
    if (!p.empty()) kept.push_back(p);
  return join(kept, sep);
}

Task<void> setSrcWhenReady(El pic, std::shared_ptr<Task<std::string>> job) { pic.src(co_await *job); }

}  // namespace

RealityPanel::RealityPanel(El root, RealityHost host) : root_(std::move(root)), host_(std::move(host)), radius_(NEAR) {}

RealityPanel::~RealityPanel() {
  *alive_ = false;  // 2.4 (lane p)
  close();
}

std::string RealityPanel::t(const std::string& key, const TrParams& p) const { return tr(key, host_.settings->lang, p); }

std::string RealityPanel::token() const {
  const std::string own = trim(host_.settings->reality.mapillaryToken);
  return own.empty() ? BUILT_IN_TOKEN : own;
}

// ------------------------------------------------------------------ opening
void RealityPanel::open(const RealityPlace& place) {
  close();
  place_ = place;
  placeId_++;
  found_.clear();
  status_.clear();
  current_ = nullptr;
  radius_ = NEAR;
  note_.clear();
  picked_ = false;
  openedAt_ = plat::nowMs();
  build();
  (void)loadHosted();
  (void)loadExtra(place, placeId_);
  for (const std::string& s : REMOTE)
    if (serviceOn(host_.settings->reality, s)) (void)search(s);
  refresh();
}

void RealityPanel::close() {
  pano.close();
  panoShown_ = false;
  // 2.4 (lane p): no more drops awaited on the panel that goes
  if (node_) plat::stopDrops(node_.handle());
  if (node_) node_.remove();
  node_ = El();
  statusNodes_.clear();
}

void RealityPanel::render(Renderer& renderer, const El& canvas) {
  if (!node_ || !pano.active() || !panoShown_) return;
  const dom::Rect r = view_.getBoundingClientRect();
  const dom::Rect c = canvas.getBoundingClientRect();
  pano.render(renderer, {r.left - c.left, r.top - c.top, r.width, r.height});
}

void RealityPanel::build() {
  const El o = el("div", "overlay reality");
  const El head = el("header", "rv-head");
  const El title = el("div", "rv-title");
  title.append(el("b", "", t("reality")), el("span", "", t("realitySub")));
  const El where = el("div", "rv-where", (place_.name.empty() ? "" : place_.name + " · ") + toFixed(place_.lat, 5) + ", " + toFixed(place_.lon, 5));
  const El closeBtn = el("button", "btn", t("realityClose") + " (Esc)");
  closeBtn.onclick([this] {
    if (host_.close) host_.close();
  });
  head.append(title, where, closeBtn);

  view_ = el("div", "rv-view");
  photo_ = el("img", "rv-photo");
  photo_.setAttribute("alt", "");
  photo_.setAttribute("referrerpolicy", "no-referrer");
  photo_.setAttribute("draggable", "false");
  message_ = el("div", "rv-msg");
  caption_ = el("div", "rv-cap");
  photo_.hidden(true);
  view_.append(photo_, message_, caption_);
  bindView();

  const El side = el("aside", "rv-side");
  // this place: its coordinates, the same spot at the imagery services and from above
  side.append(el("h2", "", t("realityPlace")));
  const std::string coords = toFixed(place_.lat, 6) + ", " + toFixed(place_.lon, 6);
  const El coordRow = el("div", "rv-coords");
  const El code = el("code", "", coords);
  const El copy = el("button", "btn ghost", t("realityCopy"));
  copy.onclick([this, copy, coords] {
    // (the clipboard: the host's – it needs the player's click, which this is)
    plat::copyText(coords);
    copy.textContent(t("realityCopied"));
    plat::setTimeout([this, copy] { copy.textContent(t("realityCopy")); }, 1600);
  });
  coordRow.append(code, copy);
  side.append(coordRow);
  const El links = el("div", "rv-links");
  for (const PlaceLink& l : placeLinks(place_.lat, place_.lon, place_.heading)) links.append(link(l.url, l.label + " ↗"));
  side.append(links);
  const El aerial = el("button", "btn ghost", t("realityAerial"));
  aerial.onclick([this] {
    if (host_.openAerial) host_.openAerial();
  });
  const El aerialRow = el("div", "buttons");
  aerialRow.append(aerial);
  side.append(aerialRow);

  side.append(el("h2", "", t("realitySources")));
  for (const std::string& s : REMOTE) side.append(sourceRow(s));
  side.append(el("p", "rv-note", t("realityPrivacy")));

  side.append(el("h2", "", t("realityOwn")));
  side.append(el("p", "rv-note", t("realityOwnText")));
  const El pick = el("div", "buttons");
  // (the device's file dialog – files, or a folder and all in it: plat::pickFiles)
  const El bf = el("button", "btn ghost", t("realityPickFiles"));
  bf.onclick([this] { (void)pickAndImport(false); });
  const El bd = el("button", "btn ghost", t("realityPickFolder"));
  bd.onclick([this] { (void)pickAndImport(true); });
  pick.append(bf, bd);
  noteNode_ = el("p", "rv-note");
  side.append(pick, noteNode_);

  side.append(el("h2", "", t("realityNearby")));
  thumbs_ = el("div", "rv-thumbs");
  side.append(thumbs_);

  const El main = el("div", "rv-main");
  main.append(view_, side);
  o.append(head, main);
  // Esc while typing the access token (the game's key handling leaves text fields alone)
  o.on("keydown", [this](dom::Event& e) {
    if (e.key == "Escape" && e.target().matches("input") && host_.close) host_.close();
  });
  root_.append(o);
  node_ = o;
  closeBtn.focus();
  // 2.4 (lane p): pictures dropped anywhere on the panel (a desktop browser; a folder brings all in it)
  takeDrops(o, alive_).detach();
}

Task<void> RealityPanel::takeDrops(El node, std::shared_ptr<bool> alive) {
  for (;;) {
    std::optional<std::vector<plat::ChosenFile>> files = co_await plat::dropFiles(node.handle(), 512 * 1024, LIST_FILE);
    if (!*alive || !files || node_ != node) co_return;
    co_await importFiles(std::move(*files));
    if (!*alive || node_ != node) co_return;
  }
}

El RealityPanel::sourceRow(const std::string& s) {
  Settings::Reality& cfg = host_.settings->reality;
  const El row = el("div", "rv-source");
  const El label = el("label");
  const El box = el("input");
  box.type("checkbox");
  box.checked(serviceOn(cfg, s));
  const El status = el("em");
  statusNodes_[s] = status;
  label.append(box, el("b", "", sourceName(s)), el("small", "", s == "mapillary" && BUILT_IN_TOKEN.empty() ? t("realityToken") : t("realityFree")), status);
  row.append(label);
  El tokenRow;
  if (s == "mapillary") {
    tokenRow = el("div", "rv-token");
    const El input = el("input");
    input.type("text");
    input.placeholder("MLY|…");
    input.set("spellcheck", false);
    input.setAttribute("autocomplete", "off");
    input.value(cfg.mapillaryToken);
    input.onchange([this, input] {
      Settings::Reality& c = host_.settings->reality;
      c.mapillaryToken = trim(input.value());
      if (host_.saveSettings) host_.saveSettings();
      cacheDrop("mapillary");
      if (c.mapillary) (void)search("mapillary");
    });
    const El help = el("small");
    help.append(link("https://www.mapillary.com/dashboard/developers", t("realityTokenHelp")));
    help.append(" · " + t("realityTokenStored"));
    tokenRow.append(input, help);
    tokenRow.hidden(!cfg.mapillary);
    row.append(tokenRow);
  }
  box.onchange([this, s, box, tokenRow] {
    const bool on = box.checked();
    serviceOn(host_.settings->reality, s) = on;
    if (host_.saveSettings) host_.saveSettings();
    if (tokenRow) tokenRow.hidden(!on);
    if (on) (void)search(s);
    else {
      found_.erase(s);
      status_.erase(s);
      if (current_ && current_->source == s) current_ = nullptr;
      refresh();
    }
  });
  return row;
}

// ---------------------------------------------------------------- services
std::string RealityPanel::cacheKey(const std::string& s, double radius) const {
  return s + ":" + toFixed(place_.lat, 4) + ":" + toFixed(place_.lon, 4) + ":" + jsStr(radius);
}

void RealityPanel::cacheDrop(const std::string& s) {
  for (auto it = cache_.begin(); it != cache_.end();) {
    if (startsWith(it->first, s + ":")) it = cache_.erase(it);
    else ++it;
  }
}

Task<void> RealityPanel::search(std::string s) {
  if (s == "mapillary" && token().empty()) {
    status_[s] = t("realityNeedToken");
    found_.erase(s);
    refresh();
    co_return;
  }
  const El node = node_;
  status_[s] = t("realityLoading");
  refresh();
  std::vector<StreetImagePtr> list;
  std::string error;
  for (const double radius : {NEAR, FAR}) {
    const std::string key = cacheKey(s, radius);
    auto hit = cache_.find(key);
    if (hit == cache_.end()) {
      SearchOptions opts;
      opts.token = token();
      opts.fetch = host_.fetch;
      SearchResult got = co_await searchImages(s, {place_.lat, place_.lon, radius}, opts);
      if (!got.ok()) {
        error = got.error;
        break;
      }
      std::vector<StreetImagePtr> imgs;
      for (StreetImage& i : got.images) imgs.push_back(std::make_shared<StreetImage>(std::move(i)));
      hit = cache_.insert_or_assign(key, std::move(imgs)).first;
    }
    list = hit->second;
    if (radius == FAR) radius_ = FAR;
    if (!list.empty()) break;
  }
  if (!error.empty()) {
    // (the original's abort: a panel closed or opened elsewhere meanwhile hears nothing of it)
    if (node_ != node) co_return;
    found_.erase(s);
    status_[s] = t("realityError", {{"e", error == "token" ? t("realityNeedToken") : sliceText(error, 90)}});
    refresh();
    co_return;
  }
  if (node_ != node || !serviceOn(host_.settings->reality, s)) co_return;
  found_[s] = list;
  status_[s] = t("realityCount", {{"n", static_cast<double>(list.size())}});
  refresh();
}

// ------------------------------------------------------------ own pictures
Task<void> RealityPanel::loadExtra(RealityPlace place, int id) {
  if (!host_.extraImages) co_return;
  // (no server, or it did not answer: nothing more to show)
  std::vector<StreetImage> imgs = co_await host_.extraImages(place.lat, place.lon);
  std::set<std::string> have;
  for (const StreetImagePtr& i : own_) have.insert(i->id);
  std::vector<StreetImagePtr> add;
  for (StreetImage& i : imgs)
    if (!have.count(i.id)) add.push_back(std::make_shared<StreetImage>(std::move(i)));
  if (add.empty() || placeId_ != id) co_return;
  own_.insert(own_.end(), add.begin(), add.end());
  refresh();
}

Task<void> RealityPanel::loadHosted() {
  if (hostedLoaded_) co_return;
  hostedLoaded_ = true;
  // new URL('panos/', document.baseURI)
  std::string base = plat::locationBase();
  if (const size_t slash = base.rfind('/'); slash != std::string::npos) base = base.substr(0, slash + 1);
  base += "panos/";
  plat::Request q;
  q.url = base + "index.json";
  q.cache = "no-cache";
  const plat::Response res = co_await plat::fetch(std::move(q));
  if (!res.ok()) co_return;  // no such folder: nothing to show
  Json index;
  if (!Json::parse(res.text(), index)) co_return;
  std::vector<StreetImage> imgs = imagesFromIndex(index, base);
  if (imgs.empty()) co_return;
  for (StreetImage& i : imgs) own_.push_back(std::make_shared<StreetImage>(std::move(i)));
  refresh();
}

Task<void> RealityPanel::pickAndImport(bool folder) {
  // (only the first half megabyte of a picture comes over – the metadata is at its start; a list comes whole)
  std::vector<plat::ChosenFile> files = co_await plat::pickFiles("image/*,.json,.geojson,.csv,.tsv", folder, 512 * 1024, LIST_FILE);
  co_await importFiles(std::move(files));
}

Task<void> RealityPanel::importFiles(std::vector<plat::ChosenFile> files) {
  std::vector<ListEntry> lists;
  for (const plat::ChosenFile& f : files) {
    if (isListFile(f.name) && f.size < 30e6) {
      // (an unreadable list: the pictures may still place themselves)
      const std::vector<ListEntry> got = parseList(std::string(f.bytes.begin(), f.bytes.end()));
      lists.insert(lists.end(), got.begin(), got.end());
    }
  }
  int n = 0;
  int placed = 0;
  for (const plat::ChosenFile& f : files) {
    if (!isImageFile(f.name) && !startsWith(f.type, "image/")) continue;
    const std::string& name = f.name;
    if (files_.count(name)) continue;
    // (an unreadable start: the file name tells what it can)
    const ImageMeta meta = readImageMeta(f.bytes);
    const Plausible plausible = host_.plausible ? Plausible(host_.plausible) : Plausible();
    auto img = std::make_shared<StreetImage>(describeLocal({name, meta, f.url, std::string()}, lists, plausible));
    files_.insert(name);
    own_.push_back(img);
    n++;
    if (img->located) placed++;
  }
  if (n > 0) {
    note_ = t("realityImported", {{"n", n}, {"p", placed}});
    // show the best match again, which may now be one of these
    current_ = nullptr;
    picked_ = false;
  }
  refresh();
  co_return;
}

std::shared_ptr<Task<std::string>> RealityPanel::ownThumb(StreetImagePtr img) {
  auto it = thumbJobs_.find(img->id);
  if (it != thumbJobs_.end()) return it->second;
  const bool own = files_.count(img->id) > 0;
  auto make = [](StreetImagePtr img, bool own) -> Task<std::string> {
    if (!own) co_return img->url;
    Image bmp = co_await loadImage(img->url);
    if (!bmp || bmp.width <= 0) co_return img->url;
    // createImageBitmap(file, { resizeWidth: 240 })
    const int w = 240;
    const int h = std::max(1, static_cast<int>(jsRound(bmp.height * 240.0 / bmp.width)));
    Canvas c(w, h);
    Ctx2D g = c.getContext2D();
    if (!g) {
      freeImage(bmp);
      co_return img->url;
    }
    g.drawImage(bmp, 0, 0, w, h);
    freeImage(bmp);
    img->thumb = c.toDataURL("image/jpeg", 0.7);
    co_return img->thumb.empty() ? img->url : img->thumb;
  };
  auto job = std::make_shared<Task<std::string>>(make(img, own));
  thumbJobs_[img->id] = job;
  return job;
}

// ------------------------------------------------------------------ showing
std::vector<StreetImagePtr> RealityPanel::all() const {
  std::vector<StreetImagePtr> out = own_;
  for (const std::string& s : REMOTE) {
    auto it = found_.find(s);
    if (it != found_.end()) out.insert(out.end(), it->second.begin(), it->second.end());
  }
  return out;
}

void RealityPanel::refresh() {
  if (!node_) return;
  for (const auto& [s, node] : statusNodes_) {
    auto st = status_.find(s);
    node.textContent(st == status_.end() ? "" : st->second);
  }
  noteNode_.textContent(note_);
  std::vector<RankedImage> ranked = rankImages(all(), place_.lat, place_.lon, place_.heading);
  std::erase_if(ranked, [](const RankedImage& r) { return r.dist > FAR * 1.5; });
  thumbs_.replaceChildren();
  for (size_t i = 0; i < ranked.size() && i < 24; i++)
    thumbs_.append(thumbButton(ranked[i].image, formatUnit(jsRound(ranked[i].dist), Unit::Meter, host_.settings->lang)));
  std::vector<StreetImagePtr> loose;
  for (const StreetImagePtr& i : own_)
    if (!i->located) loose.push_back(i);
  if (!loose.empty()) {
    thumbs_.append(el("div", "rv-group", t("realityUnplaced", {{"n", static_cast<double>(loose.size())}})));
    for (size_t i = 0; i < loose.size() && i < 12; i++) thumbs_.append(thumbButton(loose[i], ""));
  }
  // Show the best match – and, until the player has chosen one, a better one that a slower service brings
  const StreetImagePtr best = ranked.empty() ? nullptr : ranked[0].image;
  if (best && (!current_ || (!picked_ && best != current_ && plat::nowMs() - openedAt_ < 6000))) select(best);
  else if (!current_) showEmpty();
}

El RealityPanel::thumbButton(const StreetImagePtr& image, const std::string& distance) {
  const El b = el("button", std::string("rv-thumb") + (image == current_ ? " on" : ""));
  const El pic = el("img");
  pic.setAttribute("alt", "");
  pic.setAttribute("loading", "lazy");
  pic.setAttribute("referrerpolicy", "no-referrer");
  if (!image->thumb.empty()) pic.src(image->thumb);
  else (void)setSrcWhenReady(pic, ownThumb(image));
  const std::string year = std::isfinite(image->time) ? std::to_string(utcFields(image->time).year) : "";
  const std::string from = image->source == "local" ? t("realityOwnPicture") : sourceName(image->source);
  const std::string line = joinNonEmpty({distance, year}, " · ");
  b.append(pic, el("span", "", line.empty() ? from : line), el("span", "rv-from", from));
  if (image->pano) b.append(el("i", "", "360°"));
  b.title(joinNonEmpty({image->title, distance, year, from}, " · "));
  b.onclick([this, image] {
    picked_ = true;
    select(image);
  });
  return b;
}

void RealityPanel::showEmpty() {
  pano.close();
  panoShown_ = false;
  view_.removeClass("pano");
  photo_.hidden(true);
  caption_.replaceChildren();
  bool anyOn = false;
  bool busy = false;
  for (const std::string& s : REMOTE) {
    anyOn = anyOn || serviceOn(host_.settings->reality, s);
    auto st = status_.find(s);
    busy = busy || (st != status_.end() && st->second == t("realityLoading"));
  }
  message_.hidden(false);
  message_.textContent(busy ? t("realityLoading") : anyOn || !own_.empty() ? t("realityNoneFound", {{"r", radius_}}) : t("realityNone"));
}

void RealityPanel::select(StreetImagePtr image) {
  current_ = image;
  zoom_ = Zoom();
  applyZoom();
  for (const El& b : thumbs_.querySelectorAll(".rv-thumb.on")) b.removeClass("on");
  setCaption(image);
  message_.hidden(true);
  if (image->pano) (void)showPano(image);
  else showFlat(image);
  refreshMarks();
}

Task<void> RealityPanel::showPano(StreetImagePtr image) {
  photo_.hidden(true);
  message_.hidden(false);
  message_.textContent(t("realityLoading"));
  const bool mobile = plat::matchMedia("(pointer: coarse)");
  const std::string src = image->full.empty() ? image->url : image->full;
  const bool ok = co_await pano.show(src, std::min(host_.maxTexture, mobile ? 4096 : 8192));
  if (current_ != image || !node_) co_return;
  if (!ok) {
    // may not be used as a texture or failed to decode: show it flat instead
    showFlat(image);
    co_return;
  }
  // look the way the car faces
  pano.yaw = std::isfinite(image->heading) ? ((place_.heading - image->heading) * M_PI) / 180 : 0;
  panoShown_ = true;
  view_.addClass("pano");
  message_.hidden(true);
}

void RealityPanel::refreshMarks() {
  // cheap: rebuild the list so the chosen picture is marked
  std::vector<RankedImage> ranked = rankImages(all(), place_.lat, place_.lon, place_.heading);
  std::erase_if(ranked, [](const RankedImage& r) { return r.dist > FAR * 1.5; });
  std::vector<StreetImagePtr> order;
  for (size_t i = 0; i < ranked.size() && i < 24; i++) order.push_back(ranked[i].image);
  int loose = 0;
  for (const StreetImagePtr& i : own_)
    if (!i->located && loose < 12) {
      order.push_back(i);
      loose++;
    }
  const std::vector<El> buttons = thumbs_.querySelectorAll(".rv-thumb");
  for (size_t i = 0; i < buttons.size(); i++) buttons[i].toggleClass("on", i < order.size() && order[i] == current_);
}

void RealityPanel::showFlat(const StreetImagePtr& image) {
  pano.close();
  panoShown_ = false;
  view_.removeClass("pano");
  message_.hidden(true);
  photo_.hidden(false);
  photo_.handler("error", [this, image](dom::Event&) {
    if (current_ != image) return;
    photo_.hidden(true);
    message_.hidden(false);
    message_.textContent(t("realityError", {{"e", "image"}}));
  });
  photo_.src(image->url);
}

void RealityPanel::setCaption(const StreetImagePtr& image) {
  const El c = caption_;
  c.replaceChildren();
  const std::string date = std::isfinite(image->time) ? formatMonth(image->time, host_.settings->lang) : "";
  if (image->source == "local") {
    c.append(el("span", "", joinNonEmpty({t("realityOwnPicture"), image->title, date}, " · ")));
    if (!image->located) {
      const El pin = el("button", "btn ghost small", t("realityPinHere"));
      pin.onclick([this, image] {
        image->lat = place_.lat;
        image->lon = place_.lon;
        image->located = true;
        if (!image->pano && std::isnan(image->heading)) image->heading = place_.heading;
        refresh();
        setCaption(image);
      });
      c.append(pin);
    }
  } else {
    const std::string who = !image->author.empty() ? "© " + image->author : t("realityContributors", {{"s", sourceName(image->source)}});
    c.append(el("span", "", joinNonEmpty({who, date, image->licence, sourceName(image->source)}, " · ")));
    if (!image->page.empty()) c.append(link(image->page, t("realityOriginal") + " ↗"));
  }
  if (image->pano) c.append(el("small", "", t("realityDragHint")));
}

// ------------------------------------------------------- looking and zooming
void RealityPanel::applyZoom() {
  photo_.style("transform", "translate(" + jsStr(zoom_.x) + "px, " + jsStr(zoom_.y) + "px) scale(" + jsStr(zoom_.k) + ")");
}

void RealityPanel::bindView() {
  const El v = view_;
  struct Drag {
    bool down = false;
    double lx = 0, ly = 0;
  };
  auto d = std::make_shared<Drag>();
  v.on("pointerdown", [d, v](dom::Event& e) {
    if (e.target().closest(".rv-cap")) return;
    d->down = true;
    d->lx = e.clientX;
    d->ly = e.clientY;
    v.setPointerCapture(e.pointerId);
  });
  v.on("pointermove", [this, d, v](dom::Event& e) {
    if (!d->down) return;
    const double dx = e.clientX - d->lx;
    const double dy = e.clientY - d->ly;
    d->lx = e.clientX;
    d->ly = e.clientY;
    if (panoShown_) pano.drag(dx, dy, v.clientHeight());
    else if (zoom_.k > 1) {
      zoom_.x += dx;
      zoom_.y += dy;
      applyZoom();
    }
  });
  v.on("pointerup", [d] { d->down = false; });
  v.on("pointercancel", [d] { d->down = false; });
  v.on(
      "wheel",
      [this, v](dom::Event& e) {
        e.preventDefault();
        if (panoShown_) pano.zoom(e.deltaY);
        else {
          const double k = std::max(1.0, std::min(8.0, zoom_.k * std::exp(-e.deltaY * 0.0015)));
          // keep the point under the pointer where it is
          const dom::Rect r = v.getBoundingClientRect();
          const double px = e.clientX - r.left - r.width / 2;
          const double py = e.clientY - r.top - r.height / 2;
          const double f = k / zoom_.k;
          zoom_.x = px - (px - zoom_.x) * f;
          zoom_.y = py - (py - zoom_.y) * f;
          zoom_.k = k;
          if (k == 1) zoom_.x = zoom_.y = 0;
          applyZoom();
        }
      },
      {.passive = false});
  v.on("dblclick", [this] {
    zoom_ = Zoom();
    applyZoom();
    pano.fov = 75;
  });
}

Json RealityPanel::debugInfo() const {
  Json o = Json::makeObject();
  o.set("open", isOpen());
  o.set("own", static_cast<double>(own_.size()));
  Json found = Json::makeObject();
  for (const auto& [k, v] : found_) found.set(k, static_cast<double>(v.size()));
  o.set("found", found);
  Json status = Json::makeObject();
  for (const auto& [k, v] : status_) status.set(k, v);
  o.set("status", status);
  if (current_) {
    Json cur = Json::makeObject();
    cur.set("source", current_->source);
    cur.set("pano", current_->pano);
    cur.set("title", current_->title);
    o.set("current", cur);
  } else o.set("current", Json());
  o.set("panoActive", pano.active());
  o.set("note", note_);
  return o;
}

}  // namespace fs
