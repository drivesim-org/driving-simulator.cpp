// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/asset.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "editor/tools/building.h"
#include "engine/gltf.h"
#include "platform/canvas.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

std::string lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool endsWith(const std::string& s, const std::string& end) { return s.size() >= end.size() && s.compare(s.size() - end.size(), end.size(), end) == 0; }

/** a file's name without its folder and its ending: what the library calls it */
std::string plainName(const std::string& file) {
  std::string n = file.substr(file.find_last_of("/\\") == std::string::npos ? 0 : file.find_last_of("/\\") + 1);
  const size_t dot = n.find_last_of('.');
  if (dot != std::string::npos && dot > 0) n = n.substr(0, dot);
  return n.empty() ? std::string("asset") : n.substr(0, 80);
}

/** the bytes of a data: address (base64) */
Bytes dataBytes(const std::string& url) {
  const size_t comma = url.find(',');
  return comma == std::string::npos ? Bytes() : base64Decode(url.substr(comma + 1));
}

double r2(double v) { return std::round(v * 100) / 100; }

/** "#rrggbb" of a colour 0 … 1, darkened by a light */
std::string css(double r, double g, double b, double light) {
  char s[8];
  const auto c = [&](double v) { return std::clamp(static_cast<int>(std::lround(std::clamp(v, 0.0, 1.0) * light * 255)), 0, 255); };
  std::snprintf(s, sizeof s, "#%02x%02x%02x", c(r), c(g), c(b));
  return s;
}

}  // namespace

std::string importKind(const std::string& name, const Bytes& bytes) {
  if (gltf::isGlb(bytes)) return "model";
  if (!gltf::imageMime(bytes).empty()) return "texture";
  const std::string n = lower(name);
  if (endsWith(n, ".gltf") && !bytes.empty() && bytes[0] == '{') return "gltf";
  return "";
}

std::optional<patch::Licence> licenceOfName(const std::string& name, std::string* slug) {
  // Poly Haven names its files <slug>_<res>.glb / .gltf, <slug>_<map>_<res>.<jpg|png|exr>, <slug>_<res>.blend …:
  // a resolution of 1k, 2k, 4k, 8k (16k for some HDRIs) at the end
  std::string n = plainName(name);
  const size_t last = n.find_last_of('_');
  if (last == std::string::npos) return std::nullopt;
  const std::string res = n.substr(last + 1);
  if (!(res == "1k" || res == "2k" || res == "4k" || res == "8k" || res == "16k")) return std::nullopt;
  n = n.substr(0, last);
  static const char* const MAPS[] = {"_diff", "_col", "_nor_gl", "_nor_dx", "_rough", "_arm", "_ao", "_disp", "_spec", "_metal", "_mask", "_bump", "_alpha"};
  for (const char* m : MAPS)
    if (endsWith(n, m)) {
      n = n.substr(0, n.size() - std::string(m).size());
      break;
    }
  if (n.empty() || !std::all_of(n.begin(), n.end(), [](char c) { return std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '_'; })) return std::nullopt;
  if (slug) *slug = n;
  patch::Licence l;
  l.spdx = "CC0-1.0";
  l.author = "Poly Haven";
  l.source = "https://polyhaven.com/a/" + n;
  return l;
}

Imported importModel(const std::string& name, Bytes glb, bool phone) {
  Imported im;
  im.meta.kind = "model";
  im.meta.mime = "model/gltf-binary";
  im.meta.name = plainName(name);
  gltf::Model m;
  std::string why;
  if (!gltf::parseGlb(glb, m, &why)) {
    im.why = "ed.asset.why.model";
    im.notes.push_back(why);
    return im;
  }
  im.meta.triangles = m.triangles;
  im.meta.box = m.box;
  im.notes = m.ignored;
  // (2.6, lane t: the limits are the player's – world/assets.h ImportLimits; 0: none)
  const patch::ImportLimits lim = patch::importLimits(phone);
  if (patch::ImportLimits::over(static_cast<double>(m.triangles), lim.triangles)) im.why = "ed.asset.why.triangles";
  else if (patch::ImportLimits::over(static_cast<double>(glb.size()), lim.modelBytes)) im.why = "ed.asset.why.big";
  // (a model of a few kilometres, or of millimetres: made in other units – said, the size can be set when placing)
  const double extent = std::max({m.box[3] - m.box[0], m.box[4] - m.box[1], m.box[5] - m.box[2]});
  if (extent > 500) im.notes.push_back("large");
  if (extent < 0.05) im.notes.push_back("small");
  if (const std::optional<patch::Licence> l = licenceOfName(name)) {
    im.meta.licence = *l;
    im.meta.from = "polyhaven:" + l->source.substr(l->source.find_last_of('/') + 1);
  } else im.meta.from = "file:" + name;
  im.bytes = std::move(glb);
  return im;
}

Task<Imported> readImport(std::string name, Bytes bytes, bool phone) {
  const std::string kind = importKind(name, bytes);
  if (kind == "model") co_return importModel(name, std::move(bytes), phone);
  if (kind == "gltf") {
    // (a .gltf alone: only what is inside it – its buffers and pictures as data: addresses)
    std::string why;
    const std::string text(bytes.begin(), bytes.end());
    Bytes glb = gltf::packGlb(text, nullptr, &why);
    if (glb.empty()) {
      Imported im;
      im.meta.kind = "model";
      im.meta.name = plainName(name);
      im.why = "ed.asset.why.gltf";
      im.notes.push_back(why);
      co_return im;
    }
    co_return importModel(name, std::move(glb), phone);
  }
  Imported im;
  im.meta.name = plainName(name);
  if (kind != "texture") {
    im.why = "ed.asset.why.kind";
    co_return im;
  }
  im.meta.kind = "texture";
  im.meta.mime = gltf::imageMime(bytes);
  if (const std::optional<patch::Licence> l = licenceOfName(name)) {
    im.meta.licence = *l;
    im.meta.from = "polyhaven:" + l->source.substr(l->source.find_last_of('/') + 1);
  } else im.meta.from = "file:" + name;
  Image img = co_await decodeImage(bytes, im.meta.mime);
  if (!img) {
    im.why = "ed.asset.why.picture";
    co_return im;
  }
  // (2.6, lane t: the limits are the player's; no limit on the side: as it is)
  const patch::ImportLimits lim = patch::importLimits(phone);
  const int side = lim.textureSide > 0 ? static_cast<int>(lim.textureSide) : 1 << 30;
  im.meta.w = img.width;
  im.meta.h = img.height;
  if (std::max(img.width, img.height) > side) {
    // made smaller: the longer side to the limit, as a JPEG
    const double f = static_cast<double>(side) / std::max(img.width, img.height);
    const int w = std::max(1, static_cast<int>(std::lround(img.width * f))), h = std::max(1, static_cast<int>(std::lround(img.height * f)));
    Canvas c(w, h);
    Ctx2D g = c.getContext2D();
    g.drawImage(img, 0, 0, w, h);
    Bytes smaller = dataBytes(c.toDataURL("image/jpeg", 0.88));
    if (!smaller.empty()) {
      bytes = std::move(smaller);
      im.meta.mime = "image/jpeg";
      im.meta.w = w;
      im.meta.h = h;
      im.notes.push_back("smaller");
    }
  }
  freeImage(img);
  if (patch::ImportLimits::over(static_cast<double>(bytes.size()), lim.textureBytes)) im.why = "ed.asset.why.big";
  // (a picture of a wall: 3 m by default; Poly Haven's textures are of 2 m mostly – their page says the real size)
  im.meta.tile = 3;
  im.bytes = std::move(bytes);
  co_return im;
}

Task<bool> ensureThumb(std::string id) {
  const patch::AssetMeta* m = patch::Assets::get().meta(id);
  if (!m) co_return false;
  if (!m->thumb.empty()) co_return true;
  const std::shared_ptr<const Bytes> b = patch::Assets::get().bytes(id);
  if (!b) co_return false;
  const patch::AssetMeta meta = *m;
  const std::string thumb = co_await thumbnail(meta, *b);
  // (it may have gone meanwhile)
  if (!patch::Assets::get().meta(id) || thumb.empty()) co_return false;
  patch::Assets::get().change(id, [&](patch::AssetMeta& a) { a.thumb = thumb; });
  co_return true;
}

Task<std::string> thumbnail(patch::AssetMeta meta, Bytes bytes) {
  const int S = 96;
  Canvas c(S, S);
  Ctx2D g = c.getContext2D();
  g.fillStyle("#e8ebee");
  g.fillRect(0, 0, S, S);
  if (meta.kind == "texture") {
    Image img = co_await decodeImage(bytes, meta.mime);
    if (img) {
      // (the middle of it, square)
      const double side = std::min(img.width, img.height);
      g.drawImage(img, (img.width - side) / 2, (img.height - side) / 2, side, side, 0, 0, S, S);
      freeImage(img);
    }
    co_return c.toDataURL("image/png");
  }
  gltf::Model m;
  if (!gltf::parseGlb(bytes, m)) co_return c.toDataURL("image/png");
  // the model seen from the front right and a little above, its triangles from the back to the front
  const double yaw = 0.6, pitch = 0.45;
  const double cy = std::cos(yaw), sy = std::sin(yaw), cp = std::cos(pitch), sp = std::sin(pitch);
  struct Tri {
    double depth;
    double x[3], y[3];
    std::string fill;
  };
  std::vector<Tri> tris;
  double minX = 1e300, maxX = -1e300, minY = 1e300, maxY = -1e300;
  const double lx = 0.4, ly = 0.8, lz = 0.45;
  for (const gltf::Primitive& p : m.prims) {
    std::array<double, 4> base{0.8, 0.8, 0.8, 1};
    if (p.material >= 0) base = m.materials[p.material].base;
    for (size_t i = 0; i + 2 < p.index.size() && tris.size() < 40000; i += 3) {
      Tri t{};
      double wp[3][3];
      for (int k = 0; k < 3; k++) {
        const size_t v = p.index[i + static_cast<size_t>(k)];
        const double x = p.pos[v * 3], y = p.pos[v * 3 + 1], z = p.pos[v * 3 + 2];
        wp[k][0] = x;
        wp[k][1] = y;
        wp[k][2] = z;
        const double rx = x * cy - z * sy, rz = x * sy + z * cy;
        const double ry = y * cp - rz * sp, d = y * sp + rz * cp;
        t.x[k] = rx;
        t.y[k] = -ry;
        t.depth += d / 3;
        minX = std::min(minX, rx);
        maxX = std::max(maxX, rx);
        minY = std::min(minY, -ry);
        maxY = std::max(maxY, -ry);
      }
      const double ax = wp[1][0] - wp[0][0], ay = wp[1][1] - wp[0][1], az = wp[1][2] - wp[0][2], bx = wp[2][0] - wp[0][0], by = wp[2][1] - wp[0][1], bz = wp[2][2] - wp[0][2];
      double nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
      const double len = std::hypot(nx, ny, nz);
      if (len < 1e-12) continue;
      nx /= len;
      ny /= len;
      nz /= len;
      const double light = 0.45 + 0.55 * std::abs(nx * lx + ny * ly + nz * lz);
      t.fill = css(std::pow(base[0], 1 / 2.2), std::pow(base[1], 1 / 2.2), std::pow(base[2], 1 / 2.2), light);
      tris.push_back(std::move(t));
    }
  }
  std::sort(tris.begin(), tris.end(), [](const Tri& a, const Tri& b) { return a.depth > b.depth; });
  const double span = std::max(maxX - minX, maxY - minY);
  const double f = span > 0 ? (S - 12) / span : 1, ox = (S - (maxX - minX) * f) / 2 - minX * f, oy = (S - (maxY - minY) * f) / 2 - minY * f;
  for (const Tri& t : tris) {
    g.fillStyle(t.fill);
    g.beginPath();
    g.moveTo(t.x[0] * f + ox, t.y[0] * f + oy);
    g.lineTo(t.x[1] * f + ox, t.y[1] * f + oy);
    g.lineTo(t.x[2] * f + ox, t.y[2] * f + oy);
    g.closePath();
    g.fill();
  }
  co_return c.toDataURL("image/png");
}

// --- 2.6 lane t: what an import costs, and an import made smaller ---

double importMemory(const Imported& im) {
  if (im.meta.kind == "texture") return patch::pictureMemory(im.meta.w, im.meta.h);
  gltf::Model m;
  if (im.bytes.empty() || !gltf::parseGlb(im.bytes, m)) return patch::modelMemory(static_cast<double>(im.meta.triangles), 0);
  return patch::modelMemory(static_cast<double>(m.triangles), gltf::picturePixels(m));
}

int importSide(const Imported& im) {
  if (im.meta.kind == "texture") return std::max(im.meta.w, im.meta.h);
  gltf::Model m;
  int side = 0;
  if (im.bytes.empty() || !gltf::parseGlb(im.bytes, m)) return 0;
  for (const gltf::Image& i : m.images) {
    int w = 0, h = 0;
    if (!i.bytes.empty() && gltf::imageSize(i.bytes, w, h)) side = std::max(side, std::max(w, h));
  }
  return side;
}

namespace {

/** a picture's bytes drawn smaller (its longer side `side`): a JPEG stays one, anything else becomes a PNG (it may be see-through); empty: it could not be done, or it is small enough */
Task<Bytes> smallerPicture(Bytes bytes, std::string mime, int side, int* w = nullptr, int* h = nullptr) {
  Image img = co_await decodeImage(bytes, mime);
  if (!img) co_return Bytes();
  if (std::max(img.width, img.height) <= side) {
    freeImage(img);
    co_return Bytes();
  }
  const double f = static_cast<double>(side) / std::max(img.width, img.height);
  const int nw = std::max(1, static_cast<int>(std::lround(img.width * f))), nh = std::max(1, static_cast<int>(std::lround(img.height * f)));
  Canvas c(nw, nh);
  Ctx2D g = c.getContext2D();
  g.drawImage(img, 0, 0, nw, nh);
  freeImage(img);
  if (w) *w = nw;
  if (h) *h = nh;
  co_return dataBytes(mime == "image/jpeg" ? c.toDataURL("image/jpeg", 0.88) : c.toDataURL("image/png"));
}

}  // namespace

Task<Imported> reduceImport(Imported im, bool phone, int side) {
  side = std::max(64, side);
  if (im.bytes.empty()) co_return im;
  if (im.meta.kind == "texture") {
    int w = 0, h = 0;
    Bytes smaller = co_await smallerPicture(im.bytes, im.meta.mime, side, &w, &h);
    if (smaller.empty()) co_return im;
    if (gltf::imageMime(smaller) == "image/jpeg") im.meta.mime = "image/jpeg";
    else im.meta.mime = "image/png";
    im.meta.w = w;
    im.meta.h = h;
    im.bytes = std::move(smaller);
    im.why = patch::ImportLimits::over(static_cast<double>(im.bytes.size()), patch::importLimits(phone).textureBytes) ? "ed.asset.why.big" : "";
    if (std::find(im.notes.begin(), im.notes.end(), "smaller") == im.notes.end()) im.notes.push_back("smaller");
    co_return im;
  }
  gltf::Model m;
  if (!gltf::parseGlb(im.bytes, m)) co_return im;
  std::vector<Bytes> made(m.images.size());
  bool anyTex = false;
  for (size_t i = 0; i < m.images.size(); i++) {
    if (m.images[i].bytes.empty()) continue;
    made[i] = co_await smallerPicture(m.images[i].bytes, m.images[i].mime, side);
    anyTex = anyTex || !made[i].empty();
  }
  Bytes glb = im.bytes;
  std::string why;
  bool changed = false;
  if (anyTex) {
    Bytes rebuilt = gltf::rebuildGlb(glb, [&](size_t i) -> const Bytes* { return i < made.size() && !made[i].empty() ? &made[i] : nullptr; }, &why);
    if (!rebuilt.empty()) {
      glb = std::move(rebuilt);
      changed = true;
    }
  }
  // 2.7.0: Also decimate heavy meshes (such as Poly Haven trees) when they exceed the active triangle limit.
  const patch::ImportLimits lim = patch::importLimits(phone);
  if (lim.triangles > 0 && static_cast<double>(m.triangles) > lim.triangles) {
    const size_t target = std::max<size_t>(500, static_cast<size_t>(lim.triangles * 0.9));
    Bytes dec = gltf::decimateGlb(glb, target, &why);
    if (!dec.empty()) {
      glb = std::move(dec);
      changed = true;
    }
  }
  if (!changed) co_return im;
  Imported out = importModel(im.meta.name + ".glb", std::move(glb), phone);
  out.meta.name = im.meta.name;
  out.meta.licence = im.meta.licence;
  out.meta.from = im.meta.from;
  if (std::find(out.notes.begin(), out.notes.end(), "smaller") == out.notes.end()) out.notes.push_back("smaller");
  co_return out;
}

// --- lane t: end ---

}  // namespace fs::ed
