// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/aerial.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>

#include "core/js.h"
#include "editor/tools/baked.h"  // (2.6 lane x: the buildings' outlines)
#include "spatial/grid.h"
#include "geo/utm.h"
#include "platform/json.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {

using dom::el;

const double PI = 3.14159265358979323846;
/** metres a pixel of Web Mercator's zoom 0 at the equator */
const double MERC_RES0 = 156543.03392804097;
/** the finest zoom tiles of the player's own are asked at */
const int OWN_MAX_ZOOM = 20;

std::string trimmed(const std::string& text, size_t max) {
  std::string out;
  for (char c : text)
    if (static_cast<unsigned char>(c) >= 0x20) out += c;
  while (!out.empty() && out.back() == ' ') out.pop_back();
  size_t from = 0;
  while (from < out.size() && out[from] == ' ') from++;
  out = out.substr(from);
  if (out.size() > max) {
    out.resize(max);
    while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80) out.pop_back();
    if (!out.empty() && (static_cast<unsigned char>(out.back()) & 0x80) != 0) out.pop_back();
  }
  return out;
}

std::string px(double v) { return jsNumberText(std::round(v * 10) / 10) + "px"; }

}  // namespace

// --- what is kept ---------------------------------------------------------------------------------------

std::string AerialPrefs::toText() const {
  Json j = Json::makeObject();
  j.set("source", Json(source));
  j.set("address", Json(address));
  j.set("layer", Json(layer));
  j.set("name", Json(name));
  j.set("licence", Json(licence));
  j.set("derive", Json(derive));
  j.set("mode", Json(mode));
  j.set("opacity", Json(opacity));
  j.set("swipe", Json(swipe));
  // (2.6 lane x)
  if (crs != "EPSG:25832") j.set("crs", Json(crs));
  if (!outlines) j.set("outlines", Json(false));
  if (!file.empty() && fileFit) {
    j.set("file", Json(file));
    Json m = Json::makeArray();
    for (double v : *fileFit) m.push(Json(v));
    j.set("fit", std::move(m));
    if (fileDerive >= 0) j.set("fileDerive", Json(fileDerive));
  }
  return j.stringify();
}

AerialPrefs AerialPrefs::fromText(const std::string& text) {
  AerialPrefs p;
  Json j;
  if (!Json::parse(text, j) || !j.isObject()) return p;
  const std::string source = j.at("source").asStr();
  if (source == "own" || source == "file") p.source = source;
  p.address = trimmed(j.at("address").asStr(), 600);
  p.layer = trimmed(j.at("layer").asStr(), 200);
  p.name = trimmed(j.at("name").asStr(), 120);
  p.licence = trimmed(j.at("licence").asStr(), 200);
  const double derive = j.at("derive").asNum();
  p.derive = derive == 1 ? 1 : derive == 0 ? 0 : -1;
  const std::string mode = j.at("mode").asStr();
  if (mode == "swipe" || mode == "blink" || mode == "ground" /* 2.6.x lane editor */) p.mode = mode;
  const double opacity = j.at("opacity").asNum(), swipe = j.at("swipe").asNum();
  if (opacity == opacity) p.opacity = std::max(0.1, std::min(1.0, opacity));
  if (swipe == swipe) p.swipe = std::max(0.0, std::min(1.0, swipe));
  // (2.6 lane x)
  const std::string crs = j.at("crs").asStr();
  if (crs == "EPSG:3857" || crs == "EPSG:4326") p.crs = crs;
  p.outlines = !(j.at("outlines").isBool() && !j.at("outlines").boolean);
  if (j.at("fit").isArray() && j.at("fit").array.size() == 6 && !j.at("file").asStr().empty()) {
    std::array<double, 6> m{};
    bool good = true;
    for (size_t i = 0; i < 6; i++) {
      m[i] = j.at("fit").array[i].asNum();
      good = good && std::isfinite(m[i]);
    }
    if (good) {
      p.file = trimmed(j.at("file").asStr(), 120);
      p.fileFit = m;
      const double d = j.at("fileDerive").asNum();
      p.fileDerive = d == 1 ? 1 : d == 0 ? 0 : -1;
    }
  }
  return p;
}

bool aerialAddressTiles(const std::string& address) { return address.find("{z}") != std::string::npos || address.find("{bbox") != std::string::npos; }

bool aerialAddressOk(const std::string& address) {
  if (address.rfind("https://", 0) != 0 && address.rfind("http://", 0) != 0) return false;
  if (address.size() < 12 || address.find(' ') != std::string::npos) return false;
  const bool z = address.find("{z}") != std::string::npos, x = address.find("{x}") != std::string::npos, y = address.find("{y}") != std::string::npos;
  // (tiles name all three; a WMS none of them)
  return (z && x && y) || (!z && !x && !y);
}

std::optional<std::array<double, 6>> parseWorldFile(const std::string& text) {
  std::array<double, 6> out{};
  size_t n = 0, at = 0;
  while (at < text.size() && n < 6) {
    size_t end = text.find_first_of("\r\n", at);
    if (end == std::string::npos) end = text.size();
    std::string line = text.substr(at, end - at);
    at = end + 1;
    while (!line.empty() && (line.back() == ' ' || line.back() == '\t')) line.pop_back();
    size_t from = 0;
    while (from < line.size() && (line[from] == ' ' || line[from] == '\t')) from++;
    line = line.substr(from);
    if (line.empty()) continue;
    // (a decimal comma, as some programs of the surveys write it)
    for (char& c : line)
      if (c == ',') c = '.';
    char* stop = nullptr;
    const double v = std::strtod(line.c_str(), &stop);
    if (!stop || *stop != 0 || !std::isfinite(v)) return std::nullopt;
    out[n++] = v;
  }
  if (n < 6) return std::nullopt;
  // (a picture without a size on the ground is none)
  if (std::abs(out[0] * out[3] - out[1] * out[2]) < 1e-12) return std::nullopt;
  return out;
}

PictureFit fitFromWorldFile(const std::array<double, 6>& w, double originE, double originN) {
  // the file: E = A·px + B·py + C, N = D·px + E·py + F – its lines are A, D, B, E, C, F, and C, F are the middle of the
  // first pixel; the world: x east of the origin, z south of it
  const double A = w[0], D = w[1], B = w[2], E = w[3], C = w[4], F = w[5];
  return {A, B, C - originE - (A + B) / 2, -D, -E, originN - F + (D + E) / 2};
}

std::optional<PictureFit> refit(const PictureFit& fit, const std::array<double, 2>& a1, const std::array<double, 2>& a2, const std::array<double, 2>& b1, const std::array<double, 2>& b2) {
  // a move, a turn and a scale – as one complex factor k and a shift: p ↦ k·(p − a1) + a2
  const double ux = b1[0] - a1[0], uz = b1[1] - a1[1], vx = b2[0] - a2[0], vz = b2[1] - a2[1];
  const double l2 = ux * ux + uz * uz;
  if (l2 < 1e-6 || vx * vx + vz * vz < 1e-6) return std::nullopt;
  const double kr = (vx * ux + vz * uz) / l2, ki = (vz * ux - vx * uz) / l2;
  const auto turn = [&](double x, double z) { return std::array<double, 2>{kr * x - ki * z, ki * x + kr * z}; };
  const std::array<double, 2> col0 = turn(fit[0], fit[3]), col1 = turn(fit[1], fit[4]), shift = turn(fit[2] - a1[0], fit[5] - a1[1]);
  return PictureFit{col0[0], col1[0], shift[0] + a2[0], col0[1], col1[1], shift[1] + a2[1]};
}

// --- the panel ------------------------------------------------------------------------------------------

AerialPanel::AerialPanel(AerialHost host_) : host(std::move(host_)) {
  if (const std::optional<std::string> kept = plat::localStorage().getItem(AERIAL_KEY)) prefs = AerialPrefs::fromText(*kept);
  // (2.6 lane x: a picture file kept from the last visit is read back from the device; without one the source is the open pictures)
  if (prefs.source == "file" && (prefs.file.empty() || !prefs.fileFit)) prefs.source = "open";
  layer = el("div", "ed-aerial");
  layer.hidden(true);
  picture = el("canvas", "ed-aerial-picture");
  layer.append(picture);
  creditEl = el("div", "ed-aerial-credit");
  creditEl.hidden(true);
  divider = el("div", "ed-aerial-divider");
  divider.hidden(true);
  divider.append(el("span", "ed-aerial-knob"));
  // (first look) "alone": the button to hold lies on the picture too – the one of the panel is under the panel, which
  // covers a phone's picture: nothing of the change was to be seen
  holdEl = iconButton("ed-aerial-hold-float", "aerial", "", t("ed.aerial.hold"), [] {});
  holdEl.hidden(true);
  {
    const std::shared_ptr<bool> live = alive_;
    holdEl.on("pointerdown", [this, live](dom::Event& e) {
      e.stopPropagation();
      if (*live) held = true;
    });
    for (const char* type : {"pointerup", "pointercancel", "pointerleave"})
      holdEl.on(type, [this, live](dom::Event&) {
        if (*live) held = false;
      });
  }
  if (host.root) {
    host.root.prepend(layer);
    if (host.above) {
      host.root.insertBefore(creditEl, host.above);
      host.root.insertBefore(divider, host.above);
      host.root.insertBefore(holdEl, host.above);
    } else {
      host.root.append(creditEl, divider, holdEl);
    }
  }
  // the divider goes with the finger that holds it
  const std::shared_ptr<bool> live = alive_;
  divider.on("pointerdown", [this, live](dom::Event& e) {
    if (!*live) return;
    e.stopPropagation();
    e.preventDefault();
    dragging_ = true;
  });
  dom::window().on("pointermove", [this, live](dom::Event& e) {
    if (!*live || !dragging_) return;
    const dom::Rect r = host.canvas.getBoundingClientRect();
    if (r.width <= 0) return;
    prefs.swipe = std::max(0.0, std::min(1.0, (e.clientX - r.left) / r.width));
    dirty_ = true;
  });
  const auto up = [this, live](dom::Event&) {
    if (!*live || !dragging_) return;
    dragging_ = false;
    save();
  };
  dom::window().on("pointerup", up);
  dom::window().on("pointercancel", up);
  newCache();
  // (2.6 lane x: the picture file of the last visit)
  if (prefs.source == "file") restorePicture().detach();
}

AerialPanel::~AerialPanel() {
  *alive_ = false;
  if (drape_ && host.scene) host.scene->remove(drape_->group);  // (2.6.x lane editor)
  layer.remove();
  creditEl.remove();
  divider.remove();
  holdEl.remove();
  if (image_) freeImage(image_);
}

std::string AerialPanel::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void AerialPanel::again() {
  if (host.redraw) host.redraw();
}

void AerialPanel::save() const {
  // (2.6 lane x: the picture file, where there is one, with how it lies – its bytes are kept apart, AERIAL_PICTURE_BLOB)
  AerialPrefs p = prefs;
  if (fit && image_ && !fileName.empty()) {
    p.file = fileName;
    p.fileFit = *fit;
    p.fileDerive = fileDerive;
  }
  plat::localStorage().setItem(AERIAL_KEY, p.toText());
}

void AerialPanel::newCache() {
  const std::shared_ptr<bool> live = alive_;
  cache_ = std::make_unique<AerialCache>([this, live] {
    if (*live) dirty_ = true;
  }, 64);
  if (host.load) cache_->load = host.load;
  // (the player's own service as a source of the game's tile cache: a WMS in the map's own frame, or tiles by {z}/{x}/{y})
  own_ = AerialSource();
  own_.id = "own";
  own_.name = prefs.name.empty() ? std::string("WMS") : prefs.name;
  own_.attribution = own_.name + (prefs.licence.empty() ? "" : " (" + prefs.licence + ")");
  own_.wms = prefs.address;
  own_.layer = prefs.layer;
  // (2.6 lane x: a WMS in another frame than the map's is asked as tiles of Web Mercator, each by its box in that frame)
  if (!aerialAddressTiles(prefs.address) && prefs.crs != "EPSG:25832" && aerialAddressOk(prefs.address)) own_.wms = wmsTiles(prefs.address, prefs.layer, prefs.crs);
  own_.licence = prefs.licence;
  dirty_ = true;
}

void AerialPanel::setOn(bool now) {
  if (on == now) return;
  on = now;
  message.clear();
  dirty_ = true;
  // (a picture lies true to scale only under the view from above – 2.6.x lane editor: or laid onto the ground)
  if (on && prefs.mode != "ground" && host.setTop && host.view && host.view() && !host.view()->top) {
    host.setTop(true);
    message = t("ed.aerial.top");
  }
  if (!on) {
    layer.hidden(true);
    creditEl.hidden(true);
    divider.hidden(true);
    holdEl.hidden(true);
  }
  again();
}

void AerialPanel::close() {
  held = false;
  dragging_ = false;
  fitting = false;
  fitTaps.clear();
  layer.hidden(true);
  creditEl.hidden(true);
  divider.hidden(true);
  holdEl.hidden(true);
  hideGround();  // (2.6.x lane editor)
  // (off until the player switches it on again: every picture asks a service)
  on = false;
}

std::vector<TraceSource> AerialPanel::tracing() const {
  std::vector<TraceSource> out;
  const EditCamera* view = host.view ? host.view() : nullptr;
  if (!on || !view || !view->top) return out;
  if (prefs.source == "own") {
    if (!aerialAddressOk(prefs.address)) return out;
    out.push_back(TraceSource{"own", prefs.name.empty() ? std::string("own service") : prefs.name, prefs.licence, prefs.derive});
  } else if (prefs.source == "file") {
    if (!fit || !image_) return out;
    out.push_back(TraceSource{"file", fileName.empty() ? std::string("own picture") : fileName, "", fileDerive});
  } else {
    // the state whose pictures lie where the view looks (the surveys' open data all allow deriving map data, with their credit)
    const std::array<double, 2> origin = host.origin ? host.origin() : std::array<double, 2>{0, 0};
    const auto [lat, lon] = utm32ToLatLon(origin[0] + view->x, origin[1] - view->z);
    if (const AerialState* state = aerialStateAt(lat, lon)) out.push_back(TraceSource{state->source.id, state->source.name, state->source.licence, 1});
    // (Sentinel-2 alone – 10 m a pixel – is no picture to trace from: nothing is noted)
  }
  return out;
}

std::array<double, 2> AerialPanel::pageOf(double x, double z) const {
  const double dx = (x - cx_) * scale_, dy = (z - cz_) * scale_;
  return {midX_ + dx * m_[0] + dy * m_[2], midY_ + dx * m_[1] + dy * m_[3]};
}

// --- the picture ------------------------------------------------------------------------------------------

std::vector<std::string> AerialPanel::drawOwn(const Ctx2D& g, const AerialView& v) {
  std::vector<std::string> credits;
  if (!aerialAddressOk(prefs.address) || !cache_) return credits;
  cache_->newFrame();
  cache_->beginFrame();
  const double minX = v.cx - v.width / 2 / v.scale, maxX = v.cx + v.width / 2 / v.scale;
  const double minZ = v.cz - v.height / 2 / v.scale, maxZ = v.cz + v.height / 2 / v.scale;
  const double e0 = minX + v.originE, e1 = maxX + v.originE;
  const double n0 = v.originN - maxZ, n1 = v.originN - minZ;
  const auto sx = [&](double e) { return v.width / 2 + (e - v.originE - v.cx) * v.scale; };
  const auto sy = [&](double n) { return v.height / 2 + (v.originN - n - v.cz) * v.scale; };
  bool any = false;
  if (!aerialAddressTiles(prefs.address)) {
    // a WMS in the map's own frame: the grid of the game's layer, a coarse level first
    int level = aerialLevel(v.scale * v.dpr);
    while (level < AERIAL_MAX_LEVEL && ((e1 - e0) / aerialTileSize(level) + 1) * ((n1 - n0) / aerialTileSize(level) + 1) > 30) level++;
    const int levels[2] = {level + 3 <= AERIAL_MAX_LEVEL ? level + 3 : AERIAL_MAX_LEVEL, level};
    g.setTransform(v.dpr, 0, 0, v.dpr, 0, 0);
    for (const int l : levels) {
      for (AerialTile tile : aerialTiles(l, e0, n0, e1, n1)) {
        tile.src = &own_;
        const Image* img = cache_->get(tile);
        if (img) {
          g.drawImage(*img, sx(tile.minE), sy(tile.minN + tile.size), tile.size * v.scale, tile.size * v.scale);
          any = true;
        }
      }
      if (l == level) break;
    }
  } else {
    // tiles of Web Mercator: each laid onto the map's frame by its corners
    double south = 90, north = -90, west = 180, east = -180;
    for (double fx : {0.0, 0.5, 1.0}) {
      for (double fy : {0.0, 0.5, 1.0}) {
        const auto [lat, lon] = utm32ToLatLon(e0 + (e1 - e0) * fx, n0 + (n1 - n0) * fy);
        south = std::min(south, lat);
        north = std::max(north, lat);
        west = std::min(west, lon);
        east = std::max(east, lon);
      }
    }
    if (north > south && east > west) {
      const double want = 1 / std::max(v.scale * v.dpr, 1e-9);
      int zoom = static_cast<int>(std::min<double>(OWN_MAX_ZOOM, std::max(0.0, std::ceil(std::log2(MERC_RES0 * std::cos((south + north) / 2 * PI / 180) / want) - 0.35))));
      while (zoom > 0 && s2Tiles(zoom, south, west, north, east).size() > 40) zoom--;
      const int zooms[2] = {std::max(0, zoom - 3), zoom};
      for (const int z : zooms) {
        const int pieces = z <= 7 ? 4 : z <= 10 ? 2 : 1;
        for (AerialTile tile : s2Tiles(z, south, west, north, east)) {
          tile.src = &own_;
          const Image* img = cache_->get(tile);
          if (!img) continue;
          any = true;
          const double step = 1.0 / pieces;
          const double pw = static_cast<double>(img->width) / pieces, ph = static_cast<double>(img->height) / pieces;
          for (int j = 0; j < pieces; j++) {
            for (int i = 0; i < pieces; i++) {
              const auto at = [&](double fx, double fy) {
                const auto ll = s2TileLatLon(z, tile.col + fx, tile.row + fy);
                const auto [e, n] = latLonToUtm32(ll[0], ll[1]);
                return std::array<double, 2>{sx(e), sy(n)};
              };
              const auto p00 = at(i * step, j * step), p10 = at((i + 1) * step, j * step), p01 = at(i * step, (j + 1) * step);
              g.setTransform(v.dpr * (p10[0] - p00[0]), v.dpr * (p10[1] - p00[1]), v.dpr * (p01[0] - p00[0]), v.dpr * (p01[1] - p00[1]), v.dpr * p00[0], v.dpr * p00[1]);
              g.drawImage(*img, i * pw, j * ph, pw, ph, 0, 0, 1.004, 1.004);
            }
          }
        }
        if (z == zoom) break;
      }
    }
  }
  if (any) credits.push_back(own_.attribution);
  return credits;
}

void AerialPanel::drawFile(const Ctx2D& g, const AerialView& v) {
  if (!fit || !image_) return;
  const PictureFit& m = *fit;
  // pixel → world → the layer's pixels
  const double ox = v.width / 2 - v.cx * v.scale, oy = v.height / 2 - v.cz * v.scale;
  g.setTransform(v.dpr * m[0] * v.scale, v.dpr * m[3] * v.scale, v.dpr * m[1] * v.scale, v.dpr * m[4] * v.scale, v.dpr * (m[2] * v.scale + ox), v.dpr * (m[5] * v.scale + oy));
  g.drawImage(image_, 0, 0);
}

void AerialPanel::draw(double size, double dpr) {
  const Canvas canvas(picture);
  const int want = static_cast<int>(std::ceil(size * dpr));
  if (canvas.width() != want || canvas.height() != want) {
    canvas.width(want);
    canvas.height(want);
  }
  const Ctx2D g = canvas.getContext2D();
  if (!g) return;
  g.setTransform(1, 0, 0, 1, 0, 0);
  g.clearRect(0, 0, want, want);
  const std::array<double, 2> origin = host.origin ? host.origin() : std::array<double, 2>{0, 0};
  AerialView v;
  v.cx = cx_;
  v.cz = cz_;
  v.scale = scale_;
  v.width = size;
  v.height = size;
  v.dpr = dpr;
  v.originE = origin[0];
  v.originN = origin[1];
  std::vector<std::string> credits;
  if (prefs.source == "own") {
    credits = drawOwn(g, v);
  } else if (prefs.source == "file") {
    drawFile(g, v);
    if (fit && image_ && !fileName.empty()) credits.push_back(fileName);
  } else if (cache_) {
    credits = drawAerial(g, *cache_, v);
  }
  g.setTransform(1, 0, 0, 1, 0, 0);
  credit_.clear();
  for (const std::string& c : credits) credit_ += (credit_.empty() ? "" : " · ") + c;
}

// --- 2.6.x lane editor: the picture draped onto the terrain ---
void AerialPanel::hideGround() {
  if (drape_) drape_->show(false);
}

void AerialPanel::frameGround(const EditCamera& view) {
  layer.hidden(true);
  divider.hidden(true);
  holdEl.hidden(true);
  if (!host.scene) return;
  if (!drape_) {
    drape_ = std::make_unique<AerialDrape>();
    host.scene->add(drape_->group);
  }
  const dom::Rect r = host.canvas.getBoundingClientRect();
  const double mpp = host.metresPerPixel ? host.metresPerPixel() : 0;
  if (r.width <= 0 || r.height <= 0 || !(mpp > 0)) return;
  // the square round the place looked at: about twice what the screen shows there, in steps of √2 (a zoom does not
  // draw it anew at every picture), its middle in steps of a quarter of it
  const double want = std::clamp(std::max(r.width, r.height) * mpp * 2, 160.0, 3000.0);
  const double side = 160 * std::pow(std::sqrt(2.0), std::ceil(std::log(want / 160) / std::log(std::sqrt(2.0)) - 1e-9));
  const double q = side / 4;
  const double size = 1024;
  cx_ = std::round(view.x / q) * q;
  cz_ = std::round(view.z / q) * q;
  scale_ = size / side;
  const std::string key = jsNumberText(cx_) + " " + jsNumberText(cz_) + " " + jsNumberText(side) + " " + prefs.source + " g";
  const double now = plat::nowMs();
  if (key != drawn_ || (dropAgainAt_ >= 0 && now >= dropAgainAt_)) {
    dirty_ = false;
    drawn_ = key;
    draw(size, 1);
    const bool complete = drape_->lay(Canvas(picture), cx_, cz_, side, host.heightAt);
    // (ground not loaded yet under part of it: laid again in a second)
    dropAgainAt_ = complete ? -1 : now + 1000;
    dropSide_ = side;
  } else if (dirty_) {
    // (more of the picture arrived: the same square, drawn again)
    dirty_ = false;
    draw(size, 1);
    drape_->pictureChanged();
  }
  drape_->strength(held ? 0 : prefs.opacity);
  drape_->show(true);
  creditEl.hidden(credit_.empty());
  if (creditEl.textContent() != credit_) creditEl.textContent(credit_);
}
// --- 2.6.x lane editor: end ---

void AerialPanel::frame(Camera& cam) {
  const EditCamera* view = host.view ? host.view() : nullptr;
  // --- 2.6.x lane editor: "on the ground" – from any view ---
  if (on && view && prefs.mode == "ground") {
    frameGround(*view);
    return;
  }
  hideGround();
  // --- 2.6.x lane editor: end ---
  const bool show = on && view && view->top;
  if (!show) {
    if (!layer.hidden()) {
      layer.hidden(true);
      creditEl.hidden(true);
      divider.hidden(true);
      holdEl.hidden(true);
    }
    return;
  }
  const dom::Rect r = host.canvas.getBoundingClientRect();
  const dom::Rect u = host.ui.getBoundingClientRect();
  const double mpp = host.metresPerPixel ? host.metresPerPixel() : 0;
  if (r.width <= 0 || r.height <= 0 || !(mpp > 0)) return;
  // a square as wide as the picture's diagonal, turned as the view is: it covers the picture however it is turned
  const double size = std::ceil(std::hypot(r.width, r.height));
  const double dpr = std::max(1.0, std::min(2.0, plat::devicePixelRatio()));
  const double left = r.left - u.left, top = r.top - u.top;
  cx_ = view->x;
  cz_ = view->z;
  scale_ = 1 / mpp;
  // where the camera sees the place looked at and two places beside it (east and south of it, on its level): the
  // picture – drawn north up, `scale_` pixels a metre – is laid onto the page by exactly that, however the view is turned
  const double reach = std::max(1.0, r.height * mpp * 0.25);
  const auto seen = [&](double x, double z) {
    Vector3 p(x, view->y, z);
    p.project(cam);
    return std::array<double, 2>{r.left + (p.x + 1) / 2 * r.width, r.top + (1 - p.y) / 2 * r.height};
  };
  const std::array<double, 2> p0 = seen(cx_, cz_), pe = seen(cx_ + reach, cz_), ps = seen(cx_, cz_ + reach);
  midX_ = p0[0];
  midY_ = p0[1];
  m_ = {(pe[0] - p0[0]) / (reach * scale_), (pe[1] - p0[1]) / (reach * scale_), (ps[0] - p0[0]) / (reach * scale_), (ps[1] - p0[1]) / (reach * scale_)};
  for (double& v : m_)
    if (!std::isfinite(v)) v = 0;
  const std::string mode = prefs.mode;
  const double strength = mode == "over" ? prefs.opacity : mode == "blink" && held ? 0 : 1;
  const std::string key = jsNumberText(std::round(cx_ * 20) / 20) + " " + jsNumberText(std::round(cz_ * 20) / 20) + " " + jsNumberText(std::round(scale_ * 1000) / 1000) + " " + jsNumberText(size) + " " + prefs.source;
  if (dirty_ || key != drawn_) {
    dirty_ = false;
    drawn_ = key;
    draw(size, dpr);
  }
  layer.hidden(false);
  layer.style("left", px(left));
  layer.style("top", px(top));
  layer.style("width", px(r.width));
  layer.style("height", px(r.height));
  layer.style("opacity", jsNumberText(std::round(strength * 100) / 100));
  // "side by side": the picture left of the divider, the world right of it
  layer.style("clip-path", mode == "swipe" ? "inset(0 " + jsNumberText(std::round((1 - prefs.swipe) * 1000) / 10) + "% 0 0)" : "none");
  picture.style("left", px(midX_ - r.left - size / 2));
  picture.style("top", px(midY_ - r.top - size / 2));
  picture.style("width", px(size));
  picture.style("height", px(size));
  const auto num = [](double v) { return jsNumberText(std::round(v * 100000) / 100000); };
  picture.style("transform", "matrix(" + num(m_[0]) + "," + num(m_[1]) + "," + num(m_[2]) + "," + num(m_[3]) + ",0,0)");
  divider.hidden(mode != "swipe");
  if (mode == "swipe") {
    divider.style("left", px(left + r.width * prefs.swipe));
    divider.style("top", px(top));
    divider.style("height", px(r.height));
  }
  creditEl.hidden(credit_.empty());
  if (creditEl.textContent() != credit_) creditEl.textContent(credit_);
  holdEl.hidden(mode != "blink");
}

// --- the player's own picture -------------------------------------------------------------------------------

Task<bool> AerialPanel::takePicture(plat::PickedFile file) {
  const std::shared_ptr<bool> live = alive_;
  const Bytes kept = file.bytes;  // (2.6 lane x: kept on the device for the next visit)
  std::string lower = file.name;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const bool png = lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".png") == 0;
  Image img = co_await decodeImage(std::move(file.bytes), png ? "image/png" : "image/jpeg");
  if (!*live) {
    if (img) freeImage(img);
    co_return false;
  }
  if (!img || img.width <= 0 || img.height <= 0) {
    message = t("ed.aerial.noPicture");
    again();
    co_return false;
  }
  if (image_) freeImage(image_);
  image_ = img;
  fileName = trimmed(file.name, 120);
  fileDerive = -1;
  // until it is fitted: in the middle of the view, six tenths of the picture wide, north up
  const EditCamera* view = host.view ? host.view() : nullptr;
  const dom::Rect r = host.canvas.getBoundingClientRect();
  const double mpp = host.metresPerPixel ? host.metresPerPixel() : 0;
  const double wide = mpp > 0 && r.width > 0 ? r.width * mpp * 0.6 : 200;
  const double m = wide / img.width;
  const double x = view ? view->x : 0, z = view ? view->z : 0;
  fit = PictureFit{m, 0, x - m * img.width / 2, 0, m, z - m * img.height / 2};
  prefs.source = "file";
  message.clear();
  dirty_ = true;
  // (2.6 lane x: its bytes kept on the device – the picture and how it lies are there at the next visit; a store that
  //  is full keeps it for this visit only, and says so)
  const bool stored = co_await plat::blobs().put(AERIAL_PICTURE_BLOB, kept);
  if (!*live) co_return true;
  if (!stored) message = t("ed.x26.aerial.notKept");
  save();
  again();
  co_return true;
}

bool AerialPanel::takeWorldFile(const std::string& text) {
  const std::optional<std::array<double, 6>> w = parseWorldFile(text);
  if (!w || !image_) {
    message = t("ed.aerial.noWorld");
    again();
    return false;
  }
  const std::array<double, 2> origin = host.origin ? host.origin() : std::array<double, 2>{0, 0};
  fit = fitFromWorldFile(*w, origin[0], origin[1]);
  message.clear();
  dirty_ = true;
  save();  // (2.6 lane x: kept for the next visit)
  again();
  return true;
}

Task<void> AerialPanel::pickPicture() {
  const std::shared_ptr<bool> live = alive_;
  std::optional<plat::PickedFile> file = host.pick ? co_await host.pick(".jpg,.jpeg,.png,image/jpeg,image/png") : co_await plat::pickFile(".jpg,.jpeg,.png,image/jpeg,image/png");
  if (!*live || !file) co_return;
  co_await takePicture(std::move(*file));
}

Task<void> AerialPanel::pickWorldFile() {
  const std::shared_ptr<bool> live = alive_;
  std::optional<plat::PickedFile> file = host.pick ? co_await host.pick(".jgw,.pgw,.wld,.jpgw,.pngw,.txt") : co_await plat::pickFile(".jgw,.pgw,.wld,.jpgw,.pngw,.txt");
  if (!*live || !file) co_return;
  takeWorldFile(std::string(file->bytes.begin(), file->bytes.end()));
}

void AerialPanel::beginFit() {
  if (!fit || !image_) return;
  fitting = true;
  fitTaps.clear();
  message.clear();
  again();
}

void AerialPanel::cancelFit() {
  fitting = false;
  fitTaps.clear();
  again();
}

bool AerialPanel::tapped(double x, double, double z) {
  if (!fitting) return false;
  fitTaps.push_back(x);
  fitTaps.push_back(z);
  if (fitTaps.size() >= 8) {
    const std::optional<PictureFit> next = fit ? refit(*fit, {fitTaps[0], fitTaps[1]}, {fitTaps[2], fitTaps[3]}, {fitTaps[4], fitTaps[5]}, {fitTaps[6], fitTaps[7]}) : std::nullopt;
    if (next) fit = next;
    fitting = false;
    fitTaps.clear();
    dirty_ = true;
    save();  // (2.6 lane x: kept for the next visit)
  }
  again();
  return true;
}

void AerialPanel::toolBar(const dom::El& into) {
  if (!fitting) return;
  const size_t step = fitTaps.size() / 2;
  into.append(el("span", "ed-tool-words", jsNumberText(static_cast<double>(step + 1)) + "/4 · " + t(step % 2 == 0 ? "ed.aerial.fit1" : "ed.aerial.fit2")));
  const dom::El back = iconButton("ed-tool-back", "undo", "", t("ed.undo"), [this] {
    if (fitTaps.size() >= 2) fitTaps.resize(fitTaps.size() - 2);
    again();
  });
  back.disabled(fitTaps.empty());
  into.append(back, iconButton("ed-tool-cancel", "close", "", t("ed.cancel"), [this] { cancelFit(); }));
}

void AerialPanel::panel(const dom::El& into) {
  into.append(el("h3", "", t("ed.aerial.title")));
  {
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-aerial-on") + (on ? " on" : ""), on ? "check" : "", t("ed.aerial.show"), "", [this] { setOn(!on); });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", on ? "true" : "false");
    into.append(b);
  }
  if (!message.empty()) into.append(el("p", "ed-message", message));
  into.append(el("p", "ed-muted ed-aerial-note", t("ed.aerial.note")));
  // where the picture comes from
  {
    const dom::El r = el("div", "ed-row ed-aerial-source");
    r.append(el("label", "", t("ed.aerial.source")));
    const dom::El row = el("div", "ed-choices");
    for (const auto& [id, key] : {std::pair<const char*, const char*>{"open", "ed.aerial.open"}, {"own", "ed.aerial.own"}, {"file", "ed.aerial.file"}}) {
      const std::string source = id;
      const bool is = prefs.source == source;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", t(key), "", [this, source] {
        prefs.source = source;
        message.clear();
        save();
        newCache();
        again();
      });
      b.dataset("source", source);
      b.setAttribute("aria-pressed", is ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  }
  const auto typed = [&](const char* cls, const std::string& label, const std::string& value, const std::function<void(const std::string&)>& put) {
    const dom::El input = el("input", std::string("ed-text ") + cls);
    input.type("text");
    input.value(value);
    input.placeholder(label);
    input.setAttribute("aria-label", label);
    input.setAttribute("maxlength", "600");
    input.setAttribute("autocapitalize", "off");
    input.setAttribute("spellcheck", "false");
    input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    input.onchange([this, input, put] {
      put(input.value());
      save();
      newCache();
      again();
    });
    const dom::El wrap = el("label", "ed-name", label);
    wrap.append(input);
    into.append(wrap);
  };
  const auto deriveRow = [&](int now, const std::function<void(int)>& put) {
    const dom::El r = el("div", "ed-row ed-aerial-derive");
    r.append(el("label", "", t("ed.aerial.derive")));
    const dom::El row = el("div", "ed-choices");
    for (const auto& [value, key] : {std::pair<int, const char*>{1, "ed.area.yes"}, {0, "ed.area.no"}}) {
      const int v = value;
      const dom::El b = iconButton(std::string("ed-choice") + (now == v ? " on" : ""), "", t(key), "", [this, put, v] {
        put(v);
        save();
        again();
      });
      b.setAttribute("aria-pressed", now == v ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  };
  if (prefs.source == "open") {
    // whose pictures these are, and where none are open
    into.append(el("p", "ed-muted ed-aerial-open", aerialLayerName()));
    std::string none;
    for (const AerialNotFree& n : AERIAL_NOT_FREE()) none += (none.empty() ? "" : " · ") + n.iso + ": " + n.info;
    if (!none.empty()) into.append(el("p", "ed-muted ed-aerial-none", t("ed.aerial.notOpen") + " " + none));
  } else if (prefs.source == "own") {
    typed("ed-aerial-address", t("ed.aerial.address"), prefs.address, [this](const std::string& v) { prefs.address = trimmed(v, 600); });
    if (!prefs.address.empty() && !aerialAddressOk(prefs.address)) into.append(el("p", "ed-message ed-aerial-bad", t("ed.aerial.bad")));
    if (!aerialAddressTiles(prefs.address)) typed("ed-aerial-layer", t("ed.aerial.layer"), prefs.layer, [this](const std::string& v) { prefs.layer = trimmed(v, 200); });
    typed("ed-aerial-name", t("ed.aerial.name"), prefs.name, [this](const std::string& v) { prefs.name = trimmed(v, 120); });
    typed("ed-aerial-licence", t("ed.aerial.licence"), prefs.licence, [this](const std::string& v) { prefs.licence = trimmed(v, 200); });
    deriveRow(prefs.derive, [this](int v) { prefs.derive = v; });
    // --- 2.6 lane x: a WMTS's layers read from its capabilities; a WMS in another frame; the neighbours' open services ---
    if (wmtsAddress(prefs.address) && !aerialAddressTiles(prefs.address)) {
      into.append(iconButton("ed-wide ed-check ed-aerial-wmts", "import", t("ed.x26.aerial.wmts"), "", [this] { readWmts().detach(); }));
      for (const WmtsLayer& l : wmtsLayers) {
        const WmtsLayer layer = l;
        const dom::El b = iconButton("ed-wide ed-aerial-wmts-layer", "", l.title, "", [this, layer] { takeWmts(layer); });
        b.dataset("layer", l.id);
        into.append(b);
      }
    } else if (aerialAddressOk(prefs.address) && !aerialAddressTiles(prefs.address)) {
      const dom::El r = el("div", "ed-row ed-aerial-crs");
      r.append(el("label", "", t("ed.x26.aerial.crs")));
      const dom::El row = el("div", "ed-choices");
      for (const auto& [id, key] : {std::pair<const char*, const char*>{"EPSG:25832", "ed.x26.aerial.crsMap"}, {"EPSG:3857", "ed.x26.aerial.crsMerc"}, {"EPSG:4326", "ed.x26.aerial.crsLatLon"}}) {
        const std::string crs = id;
        const bool is = prefs.crs == crs;
        const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", t(key), "", [this, crs] {
          prefs.crs = crs;
          save();
          newCache();
          again();
        });
        b.dataset("crs", crs);
        b.setAttribute("aria-pressed", is ? "true" : "false");
        row.append(b);
      }
      r.append(row);
      into.append(r);
    }
    into.append(el("p", "ed-muted", t("ed.aerial.keyNote")));
    into.append(el("h4", "", t("ed.x26.aerial.abroad")));
    for (const AerialAbroad& a : AERIAL_ABROAD()) {
      const AerialAbroad one = a;
      const bool is = prefs.address == a.address;
      const dom::El b = iconButton(std::string("ed-wide ed-aerial-abroad") + (is ? " on" : ""), "", a.country + " · " + a.name, a.licence, [this, one] { takeAbroad(one); });
      b.dataset("country", a.country);
      into.append(b);
    }
    // --- 2.6 lane x: end ---
  } else {
    into.append(iconButton("ed-wide ed-check ed-aerial-pick", "import", fileName.empty() ? t("ed.aerial.pick") : fileName, "", [this] { pickPicture().detach(); }));
    if (fit && image_) {
      into.append(iconButton("ed-wide ed-check ed-aerial-world", "import", t("ed.aerial.world"), "", [this] { pickWorldFile().detach(); }));
      into.append(iconButton("ed-wide ed-check ed-aerial-fit", "move", t("ed.aerial.fit"), "", [this] {
        if (!on) setOn(true);
        beginFit();
      }));
      deriveRow(fileDerive, [this](int v) { fileDerive = v; });
      // (2.6 lane x: kept on this device until forgotten)
      into.append(el("p", "ed-muted ed-aerial-kept", t("ed.x26.aerial.kept")));
      into.append(iconButton("ed-wide ed-aerial-forget", "close", t("ed.x26.aerial.forget"), "", [this] { forgetPicture(); }));
    }
    into.append(el("p", "ed-muted", t("ed.aerial.worldNote")));
  }
  // the same place somewhere else – other maps and pictures, to look at (not sources of this editor)
  if (const EditCamera* view = host.view ? host.view() : nullptr) {
    const std::array<double, 2> origin = host.origin ? host.origin() : std::array<double, 2>{0, 0};
    const auto [lat, lon] = utm32ToLatLon(origin[0] + view->x, origin[1] - view->z);
    if (std::isfinite(lat) && std::isfinite(lon)) {
      const dom::El p = el("p", "ed-muted ed-aerial-else", t("ed.aerial.elsewhere") + " ");
      const auto link = [&](const char* name, const std::string& address) {
        const dom::El a = el("a", "ed-link", name);
        a.setAttribute("href", address);
        a.setAttribute("target", "_blank");
        a.setAttribute("rel", "noopener noreferrer");
        p.append(a);
      };
      link("OpenStreetMap", "https://www.openstreetmap.org/#map=18/" + toFixed(lat, 5) + "/" + toFixed(lon, 5));
      link("OpenAerialMap", "https://map.openaerialmap.org/#/" + toFixed(lon, 5) + "," + toFixed(lat, 5) + ",17");
      into.append(p);
    }
  }
  // how it is shown
  {
    const dom::El r = el("div", "ed-row ed-aerial-mode");
    r.append(el("label", "", t("ed.aerial.mode")));
    const dom::El row = el("div", "ed-choices");
    for (const auto& [id, key] : {std::pair<const char*, const char*>{"over", "ed.aerial.over"}, {"swipe", "ed.aerial.swipe"}, {"blink", "ed.aerial.blink"},
                                  {"ground", "ed.e26.aerial.ground"} /* 2.6.x lane editor */}) {
      const std::string mode = id;
      const bool is = prefs.mode == mode;
      const dom::El b = iconButton(std::string("ed-choice") + (is ? " on" : ""), "", t(key), "", [this, mode] {
        prefs.mode = mode;
        held = false;
        save();
        again();
      });
      b.dataset("mode", mode);
      b.setAttribute("aria-pressed", is ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  }
  // (2.6 lane x: the world's buildings and kerbs as lines over the picture)
  {
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-aerial-outlines") + (prefs.outlines ? " on" : ""), prefs.outlines ? "check" : "", t("ed.x26.aerial.outlines"), "", [this] {
      prefs.outlines = !prefs.outlines;
      save();
      again();
    });
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", prefs.outlines ? "true" : "false");
    into.append(b);
  }
  if (prefs.mode == "blink") {
    // held: the world alone; let go: the picture again
    const dom::El hold = iconButton("ed-wide ed-aerial-hold", "aerial", t("ed.aerial.hold"), "", [] {});
    const std::shared_ptr<bool> live = alive_;
    hold.on("pointerdown", [this, live](dom::Event& e) {
      e.stopPropagation();
      if (*live) held = true;
    });
    for (const char* type : {"pointerup", "pointercancel", "pointerleave"})
      hold.on(type, [this, live](dom::Event&) {
        if (*live) held = false;
      });
    into.append(hold);
  } else {
    const bool over = prefs.mode == "over" || prefs.mode == "ground";  // (2.6.x lane editor: the strength of the picture on the ground too)
    const dom::El r = el("div", "ed-row ed-aerial-slide");
    r.append(el("label", "", t(over ? "ed.aerial.opacity" : "ed.aerial.swipe")));
    const dom::El range = el("input", "ed-range");
    range.type("range");
    range.setAttribute("min", over ? "10" : "0");
    range.setAttribute("max", "100");
    range.setAttribute("step", "5");
    range.setAttribute("aria-label", t(over ? "ed.aerial.opacity" : "ed.aerial.swipe"));
    range.value(jsNumberText(std::round((over ? prefs.opacity : prefs.swipe) * 100)));
    range.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    range.oninput([this, range, over] {
      const double v = jsNumber(range.value()) / 100;
      if (!(v == v)) return;
      if (over) prefs.opacity = std::max(0.1, std::min(1.0, v));
      else prefs.swipe = std::max(0.0, std::min(1.0, v));
      dirty_ = true;
      save();
    });
    r.append(range);
    into.append(r);
  }
}

// --- 2.6 lane x: other services, the picture kept, the world's outlines over the picture ---------------------------

namespace {

/** the text between <tag …> and </tag> (a tag with or without its prefix, "ows:Identifier" or "Identifier") from `from`; `at` where it ends */
std::string between(const std::string& xml, const std::string& tag, size_t from, size_t until, size_t* at = nullptr) {
  for (const std::string& name : {tag, "ows:" + tag}) {
    size_t open = from;
    while (true) {
      open = xml.find("<" + name, open);
      if (open == std::string::npos || open >= until) break;
      const char next = open + 1 + name.size() < xml.size() ? xml[open + 1 + name.size()] : '>';
      if (next != '>' && next != ' ' && next != '/') {
        open++;
        continue;
      }
      const size_t gt = xml.find('>', open);
      if (gt == std::string::npos || gt >= until) break;
      if (xml[gt - 1] == '/') return "";
      const size_t close = xml.find("</" + name, gt);
      if (close == std::string::npos || close > until) break;
      if (at) *at = close;
      return xml.substr(gt + 1, close - gt - 1);
    }
  }
  return "";
}

/** an attribute of the first <tag …> from `from` */
std::string attribute(const std::string& xml, const std::string& tag, const std::string& name, size_t from, size_t until) {
  const size_t open = xml.find("<" + tag, from);
  if (open == std::string::npos || open >= until) return "";
  const size_t gt = xml.find('>', open);
  const std::string head = xml.substr(open, gt == std::string::npos ? std::string::npos : gt - open);
  const size_t a = head.find(" " + name + "=\"");
  if (a == std::string::npos) return "";
  const size_t v = a + name.size() + 3, end = head.find('"', v);
  return end == std::string::npos ? "" : head.substr(v, end - v);
}

std::string unescaped(std::string s) {
  const std::pair<const char*, const char*> ents[] = {{"&amp;", "&"}, {"&lt;", "<"}, {"&gt;", ">"}, {"&quot;", "\""}, {"&apos;", "'"}};
  for (const auto& [from, to] : ents)
    for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + 1)) s.replace(at, std::string(from).size(), to);
  return trimmed(s, 2000);
}

void replaceAll(std::string& s, const std::string& from, const std::string& to) {
  for (size_t at = s.find(from); at != std::string::npos; at = s.find(from, at + to.size())) s.replace(at, from.size(), to);
}

/** the blocks <tag>…</tag> of a part of the text (not nested in each other) */
std::vector<std::pair<size_t, size_t>> blocks(const std::string& xml, const std::string& tag, size_t from, size_t until) {
  std::vector<std::pair<size_t, size_t>> out;
  size_t at = from;
  while (true) {
    size_t open = xml.find("<" + tag, at);
    if (open == std::string::npos || open >= until) break;
    const char next = open + 1 + tag.size() < xml.size() ? xml[open + 1 + tag.size()] : '>';
    if (next != '>' && next != ' ') {
      at = open + 1;
      continue;
    }
    const size_t close = xml.find("</" + tag + ">", open);
    if (close == std::string::npos || close > until) break;
    out.emplace_back(open, close);
    at = close + tag.size() + 3;
  }
  return out;
}

}  // namespace

bool wmtsAddress(const std::string& address) {
  std::string lower = address;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return lower.find("wmtscapabilities") != std::string::npos || lower.find("service=wmts") != std::string::npos;
}

std::vector<WmtsLayer> parseWmtsCapabilities(const std::string& xml) {
  std::vector<WmtsLayer> out;
  const size_t contents = xml.find("<Contents");
  if (contents == std::string::npos) return out;
  const size_t contentsEnd = std::min(xml.find("</Contents>", contents), xml.size());
  // the tile matrix sets in Web Mercator: their ids, and the id of their zoom 0 (a number, or "<prefix>0")
  struct Set {
    std::string id, prefix;
    int first = 0;
  };
  std::vector<Set> mercator;
  for (const auto& [a, b] : blocks(xml, "TileMatrixSet", contents, contentsEnd)) {
    // (a set's definition has TileMatrix children; a layer's link only names one)
    if (xml.find("<TileMatrix>", a) > b && xml.find("<TileMatrix ", a) > b) continue;
    const std::string crs = between(xml, "SupportedCRS", a, b), wkss = between(xml, "WellKnownScaleSet", a, b);
    const bool merc = crs.find("3857") != std::string::npos || crs.find("900913") != std::string::npos || wkss.find("GoogleMapsCompatible") != std::string::npos;
    if (!merc) continue;
    size_t idEnd = 0;
    const std::string id = unescaped(between(xml, "Identifier", a, b, &idEnd));
    const size_t firstMatrix = xml.find("<TileMatrix", idEnd);
    if (id.empty() || firstMatrix == std::string::npos || firstMatrix > b) continue;
    std::string zoom0 = unescaped(between(xml, "Identifier", firstMatrix, b));
    // (the scale of the first matrix says its zoom: 559 082 264 at zoom 0, halved at each step)
    const double scale = jsNumber(between(xml, "ScaleDenominator", firstMatrix, b));
    const int first = scale > 0 ? static_cast<int>(std::lround(std::log2(559082264.0287178 / scale))) : 0;
    Set s;
    s.id = id;
    s.first = first;
    size_t digits = zoom0.size();
    while (digits > 0 && std::isdigit(static_cast<unsigned char>(zoom0[digits - 1]))) digits--;
    s.prefix = zoom0.substr(0, digits);
    if (digits == zoom0.size()) continue;  // (no number: not a zoom)
    mercator.push_back(s);
  }
  if (mercator.empty()) return out;
  // GetTile by key and value: where the service says it answers
  std::string kvp;
  {
    const size_t op = xml.find("\"GetTile\"");
    if (op != std::string::npos) {
      const size_t get = xml.find("Get", op + 9);
      const bool ows = get != std::string::npos && get >= 5 && xml.compare(get - 4, 4, "ows:") == 0;
      const std::string href = get == std::string::npos || get < 5 ? "" : attribute(xml, ows ? "ows:Get" : "Get", "xlink:href", get - 5, xml.size());
      kvp = unescaped(href);
    }
  }
  for (const auto& [a, b] : blocks(xml, "Layer", contents, contentsEnd)) {
    WmtsLayer l;
    l.id = unescaped(between(xml, "Identifier", a, b));
    l.title = unescaped(between(xml, "Title", a, b));
    if (l.id.empty()) continue;
    if (l.title.empty()) l.title = l.id;
    // its style (the default one, else the first) and format
    std::string style;
    for (const auto& [sa, sb] : blocks(xml, "Style", a, b)) {
      const std::string id = unescaped(between(xml, "Identifier", sa, sb));
      if (style.empty() || attribute(xml, "Style", "isDefault", sa, sb) == "true") style = id;
    }
    const std::string format = unescaped(between(xml, "Format", a, b));
    // the first of its matrix sets that is one of Web Mercator
    const Set* set = nullptr;
    for (const auto& [la, lb] : blocks(xml, "TileMatrixSetLink", a, b)) {
      const std::string id = unescaped(between(xml, "TileMatrixSet", la, lb));
      for (const Set& s : mercator)
        if (!set && s.id == id) set = &s;
    }
    if (!set) continue;
    const std::string z = set->prefix + "{z}";
    std::string tiles;
    // a template of its own (REST), else by key and value
    for (size_t at = xml.find("<ResourceURL", a); at != std::string::npos && at < b; at = xml.find("<ResourceURL", at + 1)) {
      if (attribute(xml, "ResourceURL", "resourceType", at, b) != "tile") continue;
      tiles = unescaped(attribute(xml, "ResourceURL", "template", at, b));
      if (!tiles.empty()) break;
    }
    if (!tiles.empty()) {
      replaceAll(tiles, "{TileMatrixSet}", set->id);
      replaceAll(tiles, "{Style}", style.empty() ? std::string("default") : style);
      replaceAll(tiles, "{TileMatrix}", z);
      replaceAll(tiles, "{TileRow}", "{y}");
      replaceAll(tiles, "{TileCol}", "{x}");
    } else if (!kvp.empty()) {
      tiles = kvp + (kvp.find('?') == std::string::npos ? "?" : (kvp.back() == '?' || kvp.back() == '&') ? "" : "&");
      tiles += "SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=" + l.id + "&STYLE=" + (style.empty() ? std::string("default") : style) + "&FORMAT=" + (format.empty() ? std::string("image/jpeg") : format) +
               "&TILEMATRIXSET=" + set->id + "&TILEMATRIX=" + z + "&TILEROW={y}&TILECOL={x}";
    }
    // (a set whose zoom 0 is not the first matrix: its numbers are the zooms anyway – the prefix carries them)
    if (tiles.empty() || !aerialAddressOk(tiles)) continue;
    l.tiles = tiles;
    out.push_back(std::move(l));
  }
  return out;
}

std::string wmsTiles(const std::string& base, const std::string& layer, const std::string& crs) {
  const bool latLon = crs == "EPSG:4326";
  return base + (base.find('?') == std::string::npos ? "?" : (base.back() == '?' || base.back() == '&') ? "" : "&") + "SERVICE=WMS&VERSION=1.3.0&REQUEST=GetMap&LAYERS=" + layer +
         "&STYLES=&CRS=" + (latLon ? "EPSG:4326" : "EPSG:3857") + "&BBOX=" + (latLon ? "{bbox4326}" : "{bbox}") + "&WIDTH=256&HEIGHT=256&FORMAT=image/jpeg";
}

const std::vector<AerialAbroad>& AERIAL_ABROAD() {
  // (open orthophotos of the neighbouring countries, as their providers publish them: tiles of Web Mercator, each
  //  licence as the provider states it – docs/EDITOR.md "Picture from the air", as built 2.6.0)
  static const auto* list = new std::vector<AerialAbroad>{
      {"AT", "basemap.at Orthofoto", "https://maps.wien.gv.at/basemap/bmaporthofoto30cm/normal/google3857/{z}/{y}/{x}.jpeg", "CC BY 4.0, basemap.at"},
      {"CH", "swisstopo SWISSIMAGE", "https://wmts.geo.admin.ch/1.0.0/ch.swisstopo.swissimage/default/current/3857/{z}/{x}/{y}.jpeg", "© swisstopo (OGD, source to be named)"},
      {"NL", "PDOK Luchtfoto (Beeldmateriaal Nederland)", "https://service.pdok.nl/hwh/luchtfotorgb/wmts/v1_0/Actueel_orthoHR/EPSG:3857/{z}/{x}/{y}.jpeg", "CC BY 4.0, Beeldmateriaal.nl"},
      {"FR", "IGN BD ORTHO (Géoplateforme)", "https://data.geopf.fr/wmts?SERVICE=WMTS&REQUEST=GetTile&VERSION=1.0.0&LAYER=ORTHOIMAGERY.ORTHOPHOTOS&STYLE=normal&TILEMATRIXSET=PM&FORMAT=image/jpeg&TILEMATRIX={z}&TILEROW={y}&TILECOL={x}", "Licence Ouverte 2.0, © IGN"},
      {"LU", "Geoportail Luxembourg Orthophoto", "https://wmts1.geoportail.lu/opendata/wmts/ortho_latest/GLOBAL_WEBMERCATOR_4_V3/{z}/{x}/{y}.jpeg", "CC0, © ACT"},
      {"CZ", "ČÚZK Ortofoto", "https://ags.cuzk.cz/arcgis1/rest/services/ORTOFOTO_WM/MapServer/tile/{z}/{y}/{x}", "CC BY 4.0, © ČÚZK"},
  };
  return *list;
}

Task<bool> AerialPanel::readWmts() {
  const std::shared_ptr<bool> live = alive_;
  wmtsLayers.clear();
  message = t("ed.x26.aerial.reading");
  again();
  const plat::Response r = co_await plat::fetch(prefs.address);
  if (!*live) co_return false;
  wmtsLayers = r.ok() ? parseWmtsCapabilities(r.text()) : std::vector<WmtsLayer>();
  message = wmtsLayers.empty() ? t("ed.x26.aerial.noLayers") : std::string();
  again();
  co_return !wmtsLayers.empty();
}

void AerialPanel::takeWmts(const WmtsLayer& l) {
  prefs.address = l.tiles;
  prefs.layer.clear();
  if (prefs.name.empty()) prefs.name = trimmed(l.title, 120);
  wmtsLayers.clear();
  message.clear();
  save();
  newCache();
  again();
}

void AerialPanel::takeAbroad(const AerialAbroad& a) {
  prefs.source = "own";
  prefs.address = a.address;
  prefs.layer.clear();
  prefs.name = a.name;
  prefs.licence = a.licence;
  // (each of them allows it, with its credit)
  prefs.derive = 1;
  message.clear();
  save();
  newCache();
  again();
}

Task<bool> AerialPanel::restorePicture() {
  const std::shared_ptr<bool> live = alive_;
  const AerialPrefs was = prefs;
  std::optional<Bytes> bytes = co_await plat::blobs().get(AERIAL_PICTURE_BLOB);
  if (!*live) co_return false;
  if (!bytes || bytes->empty() || !was.fileFit) {
    if (prefs.source == "file" && !image_) prefs.source = "open";
    again();
    co_return false;
  }
  std::string lower = was.file;
  for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  const bool png = lower.size() > 4 && lower.compare(lower.size() - 4, 4, ".png") == 0;
  Image img = co_await decodeImage(std::move(*bytes), png ? "image/png" : "image/jpeg");
  if (!*live) {
    if (img) freeImage(img);
    co_return false;
  }
  if (!img || img.width <= 0 || img.height <= 0) {
    if (img) freeImage(img);
    co_return false;
  }
  if (image_) freeImage(image_);
  image_ = img;
  fileName = was.file;
  fit = *was.fileFit;
  fileDerive = was.fileDerive;
  dirty_ = true;
  again();
  co_return true;
}

void AerialPanel::forgetPicture() {
  plat::blobs().remove(AERIAL_PICTURE_BLOB).detach();
  if (image_) freeImage(image_);
  image_ = Image();
  fit.reset();
  fileName.clear();
  fileDerive = -1;
  prefs.file.clear();
  prefs.fileFit.reset();
  prefs.fileDerive = -1;
  save();
  dirty_ = true;
  again();
}

std::vector<ShellOutline> AerialPanel::outlines() const {
  std::vector<ShellOutline> out;
  const EditCamera* view = host.view ? host.view() : nullptr;
  if (!on || !prefs.outlines || !view || !view->top || !host.editor) return out;
  const PickWorld pw = host.editor->world();
  // (round the place looked at, as far as the screen reaches – at most 400 m)
  const dom::Rect r = host.canvas ? host.canvas.getBoundingClientRect() : dom::Rect();
  const double mpp = host.metresPerPixel ? host.metresPerPixel() : 0;
  const double reach = std::clamp(mpp > 0 && r.width > 0 ? std::hypot(r.width, r.height) * mpp / 2 : 200, 30.0, 400.0);
  const double x0 = view->x - reach, x1 = view->x + reach, z0 = view->z - reach, z1 = view->z + reach;
  // the buildings: their outlines (not those the patches took away)
  if (pw.tiles) {
    size_t n = 0;
    for (int ix = gridIndex(x0, TILE); ix <= gridIndex(x1, TILE); ix++)
      for (int iz = gridIndex(z0, TILE); iz <= gridIndex(z1, TILE); iz++) {
        const auto it = pw.tiles->tiles.find(tileKey(ix, iz));
        if (it == pw.tiles->tiles.end() || !it->second) continue;
        const LoadedTile& tile = *it->second;
        const std::vector<size_t> gone = pw.patches ? bakedGone(*pw.patches, tile).rings : std::vector<size_t>();
        for (size_t k = 0, count = buildingCount(tile); k < count && n < 600; k++) {
          if (std::find(gone.begin(), gone.end(), k) != gone.end()) continue;
          std::vector<double> ring = buildingRing(tile, k);
          if (ring.size() < 6 || ring[0] < x0 || ring[0] > x1 || ring[1] < z0 || ring[1] > z1) continue;
          ShellOutline o;
          o.xz = std::move(ring);
          o.cls = "aerial-ol";
          out.push_back(std::move(o));
          n++;
        }
      }
  }
  // the kerbs: both edges of every carriageway
  if (pw.world) {
    size_t n = 0;
    pw.world->edgesInBox(x0, z0, x1, z1, [&](const Edge& e) {
      const std::vector<double>& pl = e.pl.pts;
      if (n >= 300 || e.width < 0.5 || pl.size() < 6) return;
      n++;
      for (const double side : {1.0, -1.0}) {
        ShellOutline o;
        const size_t m = pl.size() / 3;
        for (size_t i = 0; i < m; i++) {
          // (the direction of the line there: from the point before to the point after)
          const size_t a = i == 0 ? 0 : i - 1, b = i + 1 < m ? i + 1 : m - 1;
          double tx = pl[b * 3] - pl[a * 3], tz = pl[b * 3 + 2] - pl[a * 3 + 2];
          const double l = std::hypot(tx, tz);
          if (l < 1e-6) continue;
          tx /= l;
          tz /= l;
          o.xz.push_back(pl[i * 3] + tz * side * e.width / 2);
          o.xz.push_back(pl[i * 3 + 2] - tx * side * e.width / 2);
        }
        if (o.xz.size() < 4) continue;
        o.closed = false;
        o.cls = "aerial-ol kerb";
        out.push_back(std::move(o));
      }
    });
  }
  return out;
}

// --- 2.6 lane x: end ---

}  // namespace fs::ed
