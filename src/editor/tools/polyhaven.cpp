// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/polyhaven.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "engine/gltf.h"
#include "platform/json.h"

namespace fs::ed {

namespace {

/** A call of the API (or a download of their CDN): named as the terms ask – the browser sends the page as Referer itself. */
Task<plat::Response> ask(const std::string& url, std::function<void(double, double)> progress = nullptr) {
  plat::Request r;
  r.url = url;
#ifndef __EMSCRIPTEN__
  r.headers.emplace_back("User-Agent", "DriveSim-YourStreets-editor (https://drivesim.org)");
#endif
  r.progress = std::move(progress);
  co_return co_await plat::within(plat::fetch(std::move(r)), 90000);
}

Task<Json> askJson(const std::string& url) {
  plat::Response r = co_await ask(url);
  Json j;
  if (!r.ok() || !Json::parse(r.text(), j)) co_return Json();
  co_return j;
}

/** a resolution a file tree has: the wanted one, else the nearest smaller, else the smallest */
const Json& atResolution(const Json& tree, const std::string& want) {
  static const char* const ORDER[] = {"1k", "2k", "4k", "8k"};
  if (tree.has(want)) return tree.at(want);
  for (int i = 3; i >= 0; i--)
    if (std::string(ORDER[i]) < want && tree.has(ORDER[i])) return tree.at(ORDER[i]);
  for (const char* r : ORDER)
    if (tree.has(r)) return tree.at(r);
  static const Json none;
  return none;
}

/** a picture a phone does not need of a model (the renderer draws the colour map only) */
bool unusedMap(const std::string& uri) {
  const std::string n = uri.substr(uri.find_last_of('/') == std::string::npos ? 0 : uri.find_last_of('/') + 1);
  for (const char* m : {"_nor", "_arm", "_rough", "_ao_", "_disp", "_metal", "_spec", "_bump"})
    if (n.find(m) != std::string::npos) return true;
  return false;
}

}  // namespace

std::string polyPage(const std::string& slug) { return std::string(POLYHAVEN_SITE) + "/a/" + slug; }
std::string polyLibrary(const std::string& type) { return std::string(POLYHAVEN_SITE) + "/" + (type == "textures" ? "textures" : "models"); }

std::string polyName(const std::string& slug) {
  std::string n;
  for (char c : slug) n += c == '_' ? ' ' : c;
  if (!n.empty()) n[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(n[0])));
  return n;
}

Task<std::vector<PolyHit>> polySearch(std::string words, std::string type, size_t max, std::string* why) {
  std::vector<PolyHit> out;
  std::string q;
  for (unsigned char c : words.substr(0, 100)) {
    if (std::isalnum(c) || c == '-' || c == '_' || c == '.') q += static_cast<char>(c);
    else {
      char hex[4];
      std::snprintf(hex, sizeof hex, "%%%02X", c);
      q += hex;
    }
  }
  const std::string t = type == "textures" ? "textures" : "models";
  const Json j = co_await askJson(std::string(POLYHAVEN_API) + "/search?q=" + q + "&t=" + t);
  if (!j.isObject()) {
    if (why) *why = "ed.ph.offline";
    co_return out;
  }
  for (const Json& r : j.at("results").array) {
    const std::string slug = r.at("slug").asStr();
    if (slug.empty() || !std::all_of(slug.begin(), slug.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; })) continue;
    PolyHit h;
    h.slug = slug;
    h.name = polyName(slug);
    h.thumb = "https://cdn.polyhaven.com/asset_img/thumbs/" + slug + ".png?width=128&height=128";
    out.push_back(std::move(h));
    if (out.size() >= max) break;
  }
  if (out.empty() && why) *why = "ed.ph.none";
  co_return out;
}

Task<Imported> polyImport(std::string slug, std::string type, bool phone, std::function<void(double, double)> progress) {
  const auto failed = [&](const char* key, const std::string& note = "") {
    Imported im;
    im.meta.name = polyName(slug);
    im.meta.kind = type == "textures" ? "texture" : "model";
    im.why = key;
    if (!note.empty()) im.notes.push_back(note);
    return im;
  };
  const Json info = co_await askJson(std::string(POLYHAVEN_API) + "/info/" + slug);
  const Json files = co_await askJson(std::string(POLYHAVEN_API) + "/files/" + slug);
  if (!info.isObject() || !files.isObject()) co_return failed("ed.ph.offline");
  patch::Licence licence;
  licence.spdx = "CC0-1.0";
  licence.source = polyPage(slug);
  for (const auto& [name, what] : info.at("authors").object) licence.author += (licence.author.empty() ? "" : ", ") + name;
  licence.author = licence.author.empty() ? std::string("Poly Haven") : licence.author + " (Poly Haven)";
  const std::string res = phone ? "1k" : "2k";
  Imported im;
  if (type == "textures") {
    const Json& diff = atResolution(files.at("Diffuse"), res);
    const std::string url = diff.at("jpg").at("url").asStr();
    if (url.empty()) co_return failed("ed.ph.nofile");
    plat::Response r = co_await ask(url, progress);
    if (!r.ok()) co_return failed("ed.ph.offline");
    im = co_await readImport(slug + "_diff.jpg", std::move(r.body), phone);
    // (how much of a wall one picture covers: the asset's own size, in millimetres)
    if (info.at("dimensions").isArray() && !info.at("dimensions").array.empty() && info.at("dimensions").array[0].asNum() > 0)
      im.meta.tile = std::clamp(info.at("dimensions").array[0].asNum() / 1000, 0.25, 50.0);
  } else {
    const Json& g = atResolution(files.at("gltf"), res).at("gltf");
    const std::string url = g.at("url").asStr();
    if (url.empty()) co_return failed("ed.ph.nofile");
    // the .gltf and its files; on a phone only what is drawn
    double total = g.at("size").isNumber() ? g.at("size").number : 0, got = 0;
    std::vector<std::pair<std::string, std::string>> want;
    for (const auto& [uri, f] : g.at("include").object) {
      if (phone && unusedMap(uri)) continue;
      want.emplace_back(uri, f.at("url").asStr());
      if (f.at("size").isNumber()) total += f.at("size").number;
    }
    plat::Response main = co_await ask(url);
    if (!main.ok()) co_return failed("ed.ph.offline");
    got += static_cast<double>(main.body.size());
    if (progress) progress(got, total);
    std::map<std::string, Bytes> parts;
    for (const auto& [uri, u] : want) {
      plat::Response p = co_await ask(u);
      if (!p.ok()) co_return failed("ed.ph.offline");
      got += static_cast<double>(p.body.size());
      if (progress) progress(got, total);
      parts[uri] = std::move(p.body);
    }
    std::string why;
    Bytes glb = gltf::packGlb(main.text(), [&](const std::string& uri) -> const Bytes* {
      const auto it = parts.find(uri);
      return it == parts.end() ? nullptr : &it->second;
    }, &why, [&](const std::string& uri) { return parts.count(uri) > 0; });
    if (glb.empty()) co_return failed("ed.asset.why.model", why);
    im = importModel(slug + ".glb", std::move(glb), phone);
  }
  im.meta.name = info.at("name").isString() ? info.at("name").str.substr(0, 80) : polyName(slug);
  im.meta.licence = licence;
  im.meta.from = "polyhaven:" + slug;
  co_return im;
}

}  // namespace fs::ed
