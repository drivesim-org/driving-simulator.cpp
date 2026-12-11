// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/polyhaven.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>
#include <optional>

#include "engine/gltf.h"
#include "platform/json.h"
#include "world/assets.h"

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
  PolyOptions how;
  how.phone = phone;
  PolySet set = co_await polyImportSet(std::move(slug), std::move(type), how, std::move(progress));
  co_return std::move(set.main);
}

// --- 2.6 lane t ---

namespace {

std::string lowered(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool slugOk(const std::string& slug) {
  return !slug.empty() && slug.size() <= 120 && std::all_of(slug.begin(), slug.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '-'; });
}

/** 'models' | 'textures' | 'hdris' of /info's `type` (0 HDRI, 1 texture, 2 model) */
std::string typeName(const Json& t) {
  if (!t.isNumber()) return "";
  return t.number == 0 ? "hdris" : t.number == 1 ? "textures" : t.number == 2 ? "models" : "";
}

std::string typeOf(const std::string& type) { return type == "textures" ? "textures" : type == "hdris" ? "hdris" : "models"; }

std::string thumbOf(const std::string& slug) { return "https://cdn.polyhaven.com/asset_img/thumbs/" + slug + ".png?width=128&height=128"; }

/** the `/assets` answers kept while the game runs, by their address */
std::map<std::string, Json>& listsKept() {
  static auto* m = new std::map<std::string, Json>();
  return *m;
}

/** the folder of an address: up to and with its last '/' (the query left out) */
std::string folderOf(const std::string& url) {
  const std::string plain = url.substr(0, url.find_first_of("?#"));
  const size_t slash = plain.find_last_of('/');
  return slash == std::string::npos ? plain + "/" : plain.substr(0, slash + 1);
}

std::string fileOf(const std::string& url) {
  const std::string plain = url.substr(0, url.find_first_of("?#"));
  const size_t slash = plain.find_last_of('/');
  return slash == std::string::npos ? plain : plain.substr(slash + 1);
}

/** %41 → A (a file's name in an address) */
std::string unpercent(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size(); i++) {
    if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
      out += static_cast<char>(std::stoi(s.substr(i + 1, 2), nullptr, 16));
      i += 2;
    } else out += s[i];
  }
  return out;
}

bool endsWithCi(const std::string& s, const char* suf) {
  const std::string lo = lowered(s);
  const std::string e = lowered(suf);
  return lo.size() >= e.size() && lo.compare(lo.size() - e.size(), e.size(), e) == 0;
}

std::string stemOfFile(const std::string& path) {
  std::string f = lowered(fileOf(path));
  const size_t dot = f.find_last_of('.');
  if (dot != std::string::npos) f.resize(dot);
  return f;
}

std::string stripResTag(std::string stem) {
  for (const char* tag : {"_1k", "_2k", "_4k", "_8k"}) {
    const std::string t(tag);
    if (stem.size() > t.size() && stem.compare(stem.size() - t.size(), t.size(), t) == 0) {
      stem.resize(stem.size() - t.size());
      break;
    }
  }
  return stem;
}

/**
 * Поиск PNG-диффуза с альфа-каналом в дереве файлов Poly Haven, чтобы материалы
 * с alphaMode == "MASK"/"BLEND" не получали 3-канальный JPEG (чёрные квадраты листвы).
 */
std::string findAlphaPngUrl(const Json& files, const Json& gInclude, const std::string& uri, const std::string& res) {
  const std::string stem = stemOfFile(uri);
  const std::string core = stripResTag(stem);
  const auto stemMatches = [&](const std::string& candPath) -> bool {
    if (!endsWithCi(candPath, ".png")) return false;
    const std::string cs = stemOfFile(candPath);
    if (cs == stem) return true;
    const std::string cc = stripResTag(cs);
    return cc == core || cc == core + "_alpha" || cc == core + "_opacity";
  };
  const auto scanInclude = [&](const Json& inc) -> std::string {
    if (!inc.isObject()) return "";
    for (const auto& [k, v] : inc.object) {
      const std::string u = v.at("url").asStr();
      if (u.empty()) continue;
      if (stemMatches(k) || stemMatches(u)) return u;
    }
    return "";
  };
  if (std::string hit = scanInclude(gInclude); !hit.empty()) return hit;
  for (const char* fmt : {"gltf", "fbx", "blend"}) {
    if (!files.has(fmt)) continue;
    const Json& atRes = atResolution(files.at(fmt), res).at(fmt);
    if (std::string hit = scanInclude(atRes.at("include")); !hit.empty()) return hit;
    for (const char* r : {"1k", "2k"}) {
      if (files.at(fmt).has(r)) {
        if (std::string hit = scanInclude(files.at(fmt).at(r).at(fmt).at("include")); !hit.empty()) return hit;
      }
    }
  }
  for (const char* key : {"Diffuse", "diff", "BaseColor", "albedo"}) {
    if (!files.has(key)) continue;
    const Json& node = atResolution(files.at(key), res);
    const std::string u = node.at("png").at("url").asStr();
    if (!u.empty() && (stemMatches(u) || core.find("diff") != std::string::npos)) return u;
  }
  return "";
}

}  // namespace

PolyLink parseLink(const std::string& text) {
  PolyLink link;
  // (one word: a pasted address – white space round it away; anything with a space inside is words)
  size_t a = 0, b = text.size();
  while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) a++;
  while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) b--;
  const std::string t = text.substr(a, b - a);
  if (t.empty() || t.size() > 2000 || std::any_of(t.begin(), t.end(), [](char c) { return std::isspace(static_cast<unsigned char>(c)) || static_cast<unsigned char>(c) < 0x20; })) return link;
  const std::string low = lowered(t);
  std::string rest = t;
  bool scheme = false;
  for (const char* s : {"https://", "http://"})
    if (low.rfind(s, 0) == 0) {
      rest = t.substr(std::string(s).size());
      scheme = true;
    }
  const size_t slash = rest.find('/');
  std::string host = lowered(slash == std::string::npos ? rest : rest.substr(0, slash));
  // (a port or a user in the address: not theirs)
  if (host.rfind("www.", 0) == 0) host = host.substr(4);
  std::string path = slash == std::string::npos ? std::string() : rest.substr(slash);
  path = path.substr(0, path.find_first_of("?#"));
  if (host == "polyhaven.com") {
    // /a/<slug> – or /<language>/a/<slug>
    std::vector<std::string> parts;
    size_t at = 0;
    while (at < path.size()) {
      const size_t next = path.find('/', at);
      const std::string part = path.substr(at, next == std::string::npos ? std::string::npos : next - at);
      if (!part.empty()) parts.push_back(part);
      if (next == std::string::npos) break;
      at = next + 1;
    }
    size_t i = 0;
    if (parts.size() == 3 && parts[0].size() <= 5 && std::all_of(parts[0].begin(), parts[0].end(), [](char c) { return std::isalpha(static_cast<unsigned char>(c)) || c == '-'; })) i = 1;
    if (parts.size() == i + 2 && parts[i] == "a" && slugOk(parts[i + 1])) {
      link.kind = "polyhaven";
      link.slug = parts[i + 1];
      link.url = polyPage(link.slug);
    }
    return link;
  }
  if (!scheme || host.empty() || host.find('.') == std::string::npos || host.find('@') != std::string::npos) return link;
  const std::string lowPath = lowered(path);
  for (const char* end : {".glb", ".gltf", ".png", ".jpg", ".jpeg", ".webp"}) {
    const std::string e = end;
    if (lowPath.size() > e.size() && lowPath.compare(lowPath.size() - e.size(), e.size(), e) == 0) {
      link.kind = "file";
      link.url = t;
      return link;
    }
  }
  return link;
}

Task<PolyInfo> polyInfo(std::string slug) {
  PolyInfo out;
  out.slug = slug;
  out.name = polyName(slug);
  if (!slugOk(slug)) {
    out.why = "ed.t26.link.unknown";
    co_return out;
  }
  plat::Response r = co_await ask(std::string(POLYHAVEN_API) + "/info/" + slug);
  Json j;
  if (r.status == 404 || r.status == 400) {
    out.why = "ed.t26.link.unknown";
    co_return out;
  }
  if (!r.ok() || !Json::parse(r.text(), j) || !j.isObject()) {
    out.why = "ed.ph.offline";
    co_return out;
  }
  out.type = typeName(j.at("type"));
  if (out.type.empty()) {
    out.why = "ed.t26.link.unknown";
    co_return out;
  }
  if (j.at("name").isString()) out.name = j.at("name").str.substr(0, 80);
  for (const auto& [name, what] : j.at("authors").object) out.authors += (out.authors.empty() ? "" : ", ") + name;
  for (const Json& c : j.at("categories").array)
    if (c.isString()) out.categories.push_back(c.str);
  out.polycount = j.at("polycount").isNumber() ? j.at("polycount").number : 0;
  co_return out;
}

PolyPage polyPageOf(const Json& assets, const PolyQuery& q) {
  PolyPage page;
  if (!assets.isObject()) {
    page.why = "ed.ph.offline";
    return page;
  }
  struct Row {
    std::string slug, name;
    double downloads = 0, published = 0;
    double polycount = 0;  // (2.6.13 lane trees)
  };
  std::vector<Row> rows;
  // the words: each must be in the name, the slug, a tag or a category
  std::vector<std::string> words;
  {
    std::string w;
    for (char c : lowered(q.words) + " ") {
      if (std::isspace(static_cast<unsigned char>(c)) || c == ',') {
        if (!w.empty()) words.push_back(w);
        w.clear();
      } else w += c;
    }
  }
  for (const auto& [slug, e] : assets.object) {
    if (!slugOk(slug) || !e.isObject()) continue;
    if (!words.empty()) {
      std::string hay = lowered(slug) + " " + lowered(e.at("name").asStr());
      for (const char* list : {"tags", "categories"})
        for (const Json& t : e.at(list).array) hay += " " + lowered(t.asStr());
      bool all = true;
      for (const std::string& w : words) all = all && hay.find(w) != std::string::npos;
      if (!all) continue;
    }
    Row r;
    r.slug = slug;
    r.name = e.at("name").isString() ? e.at("name").str.substr(0, 80) : polyName(slug);
    r.downloads = e.at("download_count").isNumber() ? e.at("download_count").number : 0;
    r.published = e.at("date_published").isNumber() ? e.at("date_published").number : 0;
    r.polycount = e.at("polycount").isNumber() ? e.at("polycount").number : 0;
    rows.push_back(std::move(r));
  }
  if (q.sort == "new") std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.published != b.published ? a.published > b.published : a.slug < b.slug; });
  else if (q.sort == "name") std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return lowered(a.name) != lowered(b.name) ? lowered(a.name) < lowered(b.name) : a.slug < b.slug; });
  else std::stable_sort(rows.begin(), rows.end(), [](const Row& a, const Row& b) { return a.downloads != b.downloads ? a.downloads > b.downloads : a.slug < b.slug; });
  page.total = rows.size();
  const size_t per = std::max<size_t>(1, q.per);
  for (size_t i = q.page * per; i < rows.size() && page.hits.size() < per; i++) {
    PolyHit h;
    h.slug = rows[i].slug;
    h.name = rows[i].name;
    h.thumb = thumbOf(h.slug);
    h.polycount = rows[i].polycount;  // (2.6.13 lane trees)
    page.hits.push_back(std::move(h));
  }
  if (rows.empty()) page.why = "ed.ph.none";
  return page;
}

Task<PolyPage> polyBrowse(PolyQuery q) {
  std::string cat;
  for (unsigned char c : q.category.substr(0, 60)) {
    if (std::isalnum(c) || c == '-' || c == '_') cat += static_cast<char>(c);
    else {
      char hex[4];
      std::snprintf(hex, sizeof hex, "%%%02X", c);
      cat += hex;
    }
  }
  const std::string url = std::string(POLYHAVEN_API) + "/assets?t=" + typeOf(q.type) + (cat.empty() ? "" : "&c=" + cat);
  auto& kept = listsKept();
  auto it = kept.find(url);
  if (it == kept.end()) {
    Json j = co_await askJson(url);
    if (!j.isObject()) {
      PolyPage none;
      none.why = "ed.ph.offline";
      co_return none;
    }
    // (a few lists only: a phone's memory)
    if (kept.size() >= 6) kept.clear();
    it = kept.emplace(url, std::move(j)).first;
  }
  co_return polyPageOf(it->second, q);
}

Task<std::vector<std::pair<std::string, int>>> polyCategories(std::string type) {
  std::vector<std::pair<std::string, int>> out;
  const Json j = co_await askJson(std::string(POLYHAVEN_API) + "/categories/" + typeOf(type));
  if (!j.isObject()) co_return out;
  for (const auto& [name, n] : j.object) {
    if (name == "all" || name.rfind("collection:", 0) == 0 || !n.isNumber() || name.size() > 40) continue;
    out.emplace_back(name, static_cast<int>(n.number));
  }
  std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.second != b.second ? a.second > b.second : a.first < b.first; });
  co_return out;
}

// --- 2.6.x lane editor: a category as a fill set ---
Task<std::vector<std::string>> polyCategoryModels(std::string category, bool phone, std::function<void(size_t i, size_t n, const std::string& name)> progress, size_t most) {
  std::vector<std::string> ids;
  PolyQuery q;
  q.type = "models";
  q.category = category;
  q.sort = "popular";
  q.per = std::clamp<size_t>(most, 1, 48);
  const PolyPage page = co_await polyBrowse(q);
  const std::vector<PolyHit> hits = page.hits;
  for (size_t i = 0; i < hits.size(); i++) {
    if (progress) progress(i + 1, hits.size(), hits[i].name);
    // (in the library already: as it is)
    std::string have;
    for (const patch::AssetMeta& m : patch::Assets::get().mine())
      if (m.kind == "model" && m.from == "polyhaven:" + hits[i].slug) have = m.id;
    if (!have.empty()) {
      ids.push_back(have);
      continue;
    }
    PolyOptions how;
    how.phone = phone;
    PolySet set = co_await polyImportSet(hits[i].slug, "models", how);
    if (!set.main.ok()) continue;
    const std::optional<patch::AssetMeta> kept = patch::Assets::get().keep(set.main.meta, set.main.bytes, phone);
    if (kept && kept->kind == "model") ids.push_back(kept->id);
  }
  co_return ids;
}
// --- 2.6.x lane editor: end ---

std::string polyFitRes(const std::function<double(const std::string&)>& bytesAt, const std::string& want, bool phone) {
  const patch::ImportLimits lim = patch::importLimits(phone);
  static const std::pair<const char*, double> SIDES[] = {{"4k", 4096}, {"2k", 2048}, {"1k", 1024}};
  bool reached = false;
  for (const auto& [res, side] : SIDES) {
    reached = reached || want == res;
    if (!reached) continue;
    if (std::string(res) == "1k") return res;
    if (lim.textureSide > 0 && side > lim.textureSide) continue;
    const double bytes = bytesAt ? bytesAt(res) : 0;
    if (bytes > 0 && patch::ImportLimits::over(bytes, lim.textureBytes)) continue;
    return res;
  }
  return "1k";
}

Task<PolySet> polyImportSet(std::string slug, std::string type, PolyOptions how, std::function<void(double, double)> progress) {
  PolySet set;
  const bool phone = how.phone;
  const auto failed = [&](const char* key, const std::string& note = "") {
    PolySet f;
    f.main.meta.name = polyName(slug);
    f.main.meta.kind = type == "textures" ? "texture" : "model";
    f.main.why = key;
    if (!note.empty()) f.main.notes.push_back(note);
    return f;
  };
  if (!slugOk(slug)) co_return failed("ed.t26.link.unknown");
  const Json info = co_await askJson(std::string(POLYHAVEN_API) + "/info/" + slug);
  const Json files = co_await askJson(std::string(POLYHAVEN_API) + "/files/" + slug);
  if (!info.isObject() || !files.isObject()) co_return failed("ed.ph.offline");
  patch::Licence licence;
  licence.spdx = "CC0-1.0";
  licence.source = polyPage(slug);
  for (const auto& [name, what] : info.at("authors").object) licence.author += (licence.author.empty() ? "" : ", ") + name;
  licence.author = licence.author.empty() ? std::string("Poly Haven") : licence.author + " (Poly Haven)";
  const std::string res = how.res == "1k" || how.res == "2k" || how.res == "4k" ? how.res : phone ? "1k" : "2k";
  const std::string name = info.at("name").isString() ? info.at("name").str.substr(0, 80) : polyName(slug);
  if (type == "textures") {
    // the colour map, and (where the detailed materials are drawn) its normal map – OpenGL's way – and its ARM map
    struct Want {
      const char* map;
      const char* role;
      const char* file;
    };
    std::vector<Want> wants;
    if (how.colour) wants.push_back({"Diffuse", "", "_diff"});
    if (how.maps) {
      wants.push_back({"nor_gl", "nor", "_nor_gl"});
      if (how.arm) wants.push_back({"arm", "arm", "_arm"});
    }
    const auto pickTexNode = [](const Json& resNode, std::string& extOut) -> const Json& {
      if (!resNode.at("jpg").at("url").asStr().empty()) {
        extOut = ".jpg";
        return resNode.at("jpg");
      }
      if (!resNode.at("png").at("url").asStr().empty()) {
        extOut = ".png";
        return resNode.at("png");
      }
      extOut = ".jpg";
      return resNode.at("jpg");
    };
    // (2.6 fix: each file at the resolution the limits take as it is – the look fetched three textures at 2k, the
    //  limit refused them, and fetched them again at 1k)
    const auto fit = [&](const Want& w) {
      return polyFitRes([&](const std::string& r) {
        std::string ext;
        const Json& size = pickTexNode(files.at(w.map).at(r), ext).at("size");
        return size.isNumber() ? size.number : 0.0;
      }, res, phone);
    };
    double total = 0, got = 0;
    for (const Want& w : wants) {
      std::string ext;
      const Json& size = pickTexNode(atResolution(files.at(w.map), fit(w)), ext).at("size");
      total += size.isNumber() ? size.number : 0;
    }
    for (const Want& w : wants) {
      std::string ext;
      const std::string url = pickTexNode(atResolution(files.at(w.map), fit(w)), ext).at("url").asStr();
      const bool colour = std::string(w.role).empty();
      if (url.empty()) {
        if (colour) co_return failed("ed.ph.nofile");
        continue;
      }
      const double before = got;
      plat::Response r = co_await ask(url, progress ? std::function<void(double, double)>([&progress, before, total](double g, double) { progress(before + g, total); }) : nullptr);
      if (!r.ok()) {
        if (colour) co_return failed("ed.ph.offline");
        continue;
      }
      got += static_cast<double>(r.body.size());
      Imported im = co_await readImport(slug + w.file + "_" + fit(w) + ext, std::move(r.body), phone);
      im.meta.licence = licence;
      im.meta.from = "polyhaven:" + slug;
      im.meta.role = w.role;
      // (how much of a surface one picture covers: the asset's own size, in millimetres – to the centimetre: Poly Haven
      //  says 3000.000238418579, which the sheet showed as "3.000000238418579 m")
      if (info.at("dimensions").isArray() && !info.at("dimensions").array.empty() && info.at("dimensions").array[0].asNum() > 0)
        im.meta.tile = std::clamp(std::round(info.at("dimensions").array[0].asNum() / 10) / 100, 0.25, 50.0);
      if (colour) {
        im.meta.name = name;
        set.main = std::move(im);
        if (!set.main.ok()) co_return set;
      } else if (im.ok()) {
        im.meta.name = name + (std::string(w.role) == "nor" ? " (normal)" : " (ARM)");
        set.maps.push_back(std::move(im));
      }
    }
    co_return set;
  }
  if (type == "hdris") co_return failed("ed.t26.link.hdri");
  const Json& g = atResolution(files.at("gltf"), res).at("gltf");
  const std::string url = g.at("url").asStr();
  if (url.empty()) co_return failed("ed.ph.nofile");
  // the .gltf and its files; without the maps only what is drawn
  double total = g.at("size").isNumber() ? g.at("size").number : 0, got = 0;
  std::vector<std::pair<std::string, std::string>> want;
  for (const auto& [uri, f] : g.at("include").object) {
    if (!how.maps && unusedMap(uri)) continue;
    want.emplace_back(uri, f.at("url").asStr());
    if (f.at("size").isNumber()) total += f.at("size").number;
  }
  plat::Response main = co_await ask(url);
  if (!main.ok()) co_return failed("ed.ph.offline");
  got += static_cast<double>(main.body.size());
  if (progress) progress(got, total);

  // Определяем текстуры, привязанные к материалам с alphaMode == "MASK"/"BLEND":
  // для них предпочитаем PNG с альфа-каналом вместо 3-канального JPEG.
  std::vector<std::string> alphaUris;
  {
    Json doc;
    if (Json::parse(main.text(), doc) && doc.isObject() && doc.at("materials").isArray() && doc.at("textures").isArray() && doc.at("images").isArray()) {
      const auto& texs = doc.at("textures").array;
      const auto& imgs = doc.at("images").array;
      for (const Json& mat : doc.at("materials").array) {
        const std::string am = mat.at("alphaMode").asStr();
        if (am != "MASK" && am != "BLEND") continue;
        const Json& idx = mat.at("pbrMetallicRoughness").at("baseColorTexture").at("index");
        if (!idx.isNumber()) continue;
        const size_t ti = static_cast<size_t>(idx.number);
        if (ti >= texs.size() || !texs[ti].at("source").isNumber()) continue;
        const size_t ii = static_cast<size_t>(texs[ti].at("source").number);
        if (ii >= imgs.size()) continue;
        const std::string imgUri = unpercent(imgs[ii].at("uri").asStr());
        if (!imgUri.empty()) alphaUris.push_back(imgUri);
      }
    }
  }

  std::map<std::string, Bytes> parts;
  for (const auto& [uri, u] : want) {
    const bool needsAlpha = std::find(alphaUris.begin(), alphaUris.end(), uri) != alphaUris.end();
    plat::Response p;
    bool loadedAlphaPng = false;
    if (needsAlpha && (endsWithCi(uri, ".jpg") || endsWithCi(uri, ".jpeg"))) {
      const std::string pngUrl = findAlphaPngUrl(files, g.at("include"), uri, res);
      if (!pngUrl.empty()) {
        p = co_await ask(pngUrl);
        if (p.ok() && !p.body.empty()) loadedAlphaPng = true;
      }
    }
    if (!loadedAlphaPng) {
      p = co_await ask(u);
      if (!p.ok()) co_return failed("ed.ph.offline");
    }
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
  set.main = importModel(slug + ".glb", std::move(glb), phone);
  set.main.meta.name = name;
  set.main.meta.licence = licence;
  set.main.meta.from = "polyhaven:" + slug;
  co_return set;
}

Task<Imported> linkImport(std::string url, bool phone) {
  const std::string file = unpercent(fileOf(url));
  const auto failed = [&](const char* key, const std::string& note = "") {
    Imported im;
    im.meta.name = file;
    im.meta.kind = "model";
    im.why = key;
    if (!note.empty()) im.notes.push_back(note);
    return im;
  };
  if (parseLink(url).kind != "file") co_return failed("ed.t26.link.unknown");
  plat::Response r = co_await ask(url);
  if (!r.ok()) co_return failed("ed.t26.link.unreachable");
  Imported im;
  if (importKind(file, r.body) == "gltf") {
    // a .gltf: its buffers and pictures beside it, at the same address
    Json doc;
    const std::string text = r.text();
    if (!Json::parse(text, doc) || !doc.isObject()) co_return failed("ed.asset.why.model");
    std::map<std::string, Bytes> parts;
    for (const char* list : {"buffers", "images"})
      for (const Json& e : doc.at(list).array) {
        const std::string uri = e.at("uri").asStr();
        if (uri.empty() || uri.rfind("data:", 0) == 0 || parts.count(uri)) continue;
        // (only files beside it: no address of its own, no way out of the folder)
        if (uri.find("://") != std::string::npos || uri.find("..") != std::string::npos || uri[0] == '/' || parts.size() >= 64) co_return failed("ed.asset.why.gltf");
        plat::Response p = co_await ask(folderOf(url) + uri);
        if (!p.ok()) co_return failed("ed.t26.link.unreachable", uri);
        parts[uri] = std::move(p.body);
      }
    std::string why;
    Bytes glb = gltf::packGlb(text, [&](const std::string& uri) -> const Bytes* {
      const auto it = parts.find(uri);
      return it == parts.end() ? nullptr : &it->second;
    }, &why);
    if (glb.empty()) co_return failed("ed.asset.why.model", why);
    im = importModel(file, std::move(glb), phone);
  } else {
    im = co_await readImport(file, std::move(r.body), phone);
  }
  // (where it comes from is known; whose it is and under which licence the player says)
  if (im.meta.licence.spdx.empty()) im.meta.licence.source = url.substr(0, url.find_first_of("?#"));
  if (im.meta.from.rfind("polyhaven:", 0) != 0) im.meta.from = "url:" + url.substr(0, 300);
  co_return im;
}

// --- an HDRI as the sky ---

PolySky skyOfHdr(const Bytes& hdr) {
  PolySky sky;
  sky.why = "ed.t26.sky.unreadable";
  // the head: lines of text up to an empty one, then "-Y <height> +X <width>"
  size_t at = 0;
  const auto line = [&]() {
    std::string l;
    while (at < hdr.size() && hdr[at] != '\n') l += static_cast<char>(hdr[at++]);
    at++;
    return l;
  };
  const std::string magic = line();
  if (magic.rfind("#?", 0) != 0) return sky;
  bool rgbe = false;
  for (int n = 0; n < 64 && at < hdr.size(); n++) {
    const std::string l = line();
    if (l.empty()) break;
    if (l.find("FORMAT=32-bit_rle_rgbe") != std::string::npos) rgbe = true;
  }
  int w = 0, h = 0;
  if (!rgbe || std::sscanf(line().c_str(), "-Y %d +X %d", &h, &w) != 2 || w < 8 || h < 4 || w > 8192 || h > 4096) return sky;
  std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
  for (int y = 0; y < h; y++) {
    uint8_t* row = px.data() + static_cast<size_t>(y) * static_cast<size_t>(w) * 4;
    if (at + 4 > hdr.size()) return sky;
    if (hdr[at] == 2 && hdr[at + 1] == 2 && (hdr[at + 2] & 0x80) == 0 && ((hdr[at + 2] << 8) | hdr[at + 3]) == w) {
      // run-length coded: the four channels one after the other
      at += 4;
      for (int c = 0; c < 4; c++) {
        int x = 0;
        while (x < w) {
          if (at >= hdr.size()) return sky;
          int count = hdr[at++];
          if (count > 128) {
            count -= 128;
            if (at >= hdr.size() || x + count > w) return sky;
            const uint8_t v = hdr[at++];
            for (int k = 0; k < count; k++) row[static_cast<size_t>(x++) * 4 + static_cast<size_t>(c)] = v;
          } else {
            if (count == 0 || at + static_cast<size_t>(count) > hdr.size() || x + count > w) return sky;
            for (int k = 0; k < count; k++) row[static_cast<size_t>(x++) * 4 + static_cast<size_t>(c)] = hdr[at++];
          }
        }
      }
    } else {
      if (at + static_cast<size_t>(w) * 4 > hdr.size()) return sky;
      std::copy(hdr.begin() + static_cast<long>(at), hdr.begin() + static_cast<long>(at + static_cast<size_t>(w) * 4), row);
      at += static_cast<size_t>(w) * 4;
    }
  }
  // tone-mapped (Reinhard on the brightness, then the screen's curve); the brightest place is the sun
  auto out = std::make_shared<std::vector<uint8_t>>(px.size());
  double best = -1;
  int bx = 0, by = 0;
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) {
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
      const double f = px[i + 3] ? std::ldexp(1.0, static_cast<int>(px[i + 3]) - 136) : 0;
      const double r = px[i] * f, g = px[i + 1] * f, b = px[i + 2] * f;
      const double lum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
      if (lum > best) {
        best = lum;
        bx = x;
        by = y;
      }
      const double k = 1 / (1 + lum * 0.6);
      const auto to8 = [&](double v) { return static_cast<uint8_t>(std::clamp(std::pow(std::clamp(v * k * 1.1, 0.0, 1.0), 1 / 2.2) * 255 + 0.5, 0.0, 255.0)); };
      (*out)[i] = to8(r);
      (*out)[i + 1] = to8(g);
      (*out)[i + 2] = to8(b);
      (*out)[i + 3] = 255;
    }
  sky.w = w;
  sky.h = h;
  sky.rgba = std::move(out);
  sky.sunTurn = (bx + 0.5) / w * 2 * 3.14159265358979323846;
  sky.sunUp = (0.5 - (by + 0.5) / h) * 3.14159265358979323846;
  sky.why.clear();
  return sky;
}

Task<PolySky> polySky(std::string slug) {
  PolySky none;
  none.name = polyName(slug);
  none.why = "ed.ph.offline";
  if (!slugOk(slug)) co_return none;
  const Json info = co_await askJson(std::string(POLYHAVEN_API) + "/info/" + slug);
  const Json files = co_await askJson(std::string(POLYHAVEN_API) + "/files/" + slug);
  if (!info.isObject() || !files.isObject()) co_return none;
  const std::string url = atResolution(files.at("hdri"), "1k").at("hdr").at("url").asStr();
  if (url.empty()) {
    none.why = "ed.ph.nofile";
    co_return none;
  }
  plat::Response r = co_await ask(url);
  if (!r.ok()) co_return none;
  PolySky sky = skyOfHdr(r.body);
  sky.name = info.at("name").isString() ? info.at("name").str.substr(0, 80) : polyName(slug);
  co_return sky;
}

// --- favourites ---

// --- 2.6.13 lane trees ---
namespace {
std::map<std::string, double>& bytesKept() {
  static auto* kept = new std::map<std::string, double>();
  return *kept;
}
}  // namespace

double polyModelBytesKnown(const std::string& slug, const std::string& res, bool maps) {
  const auto it = bytesKept().find(slug + "|" + res + (maps ? "|m" : ""));
  return it == bytesKept().end() ? -1 : it->second;
}

Task<double> polyModelBytes(std::string slug, std::string res, bool maps) {
  const std::string key = slug + "|" + res + (maps ? "|m" : "");
  if (const auto it = bytesKept().find(key); it != bytesKept().end()) co_return it->second;
  if (!slugOk(slug)) {
    bytesKept()[key] = 0.0;
    co_return 0.0;
  }
  const Json files = co_await askJson(std::string(POLYHAVEN_API) + "/files/" + slug);
  if (!files.isObject()) {
    bytesKept()[key] = 0.0;
    co_return 0.0;
  }
  const Json& g = atResolution(files.at("gltf"), res).at("gltf");
  double total = g.at("size").isNumber() ? g.at("size").number : 0;
  for (const auto& [uri, f] : g.at("include").object)
    if ((maps || !unusedMap(uri)) && f.at("size").isNumber()) total += f.at("size").number;
  bytesKept()[key] = total;
  co_return total;
}
// --- lane trees: end ---

std::vector<std::string> polyFavourites() {
  std::vector<std::string> out;
  const std::optional<std::string> text = plat::localStorage().getItem(POLY_FAVS_KEY);
  Json j;
  if (!text || !Json::parse(*text, j) || !j.isArray()) return out;
  for (const Json& e : j.array) {
    const std::string s = e.asStr();
    const size_t bar = s.find('/');
    if (bar != std::string::npos && slugOk(s.substr(bar + 1)) && out.size() < 200) out.push_back(s);
  }
  return out;
}

bool polyFavourite(const std::string& type, const std::string& slug) {
  const std::vector<std::string> all = polyFavourites();
  return std::find(all.begin(), all.end(), typeOf(type) + "/" + slug) != all.end();
}

void setPolyFavourite(const std::string& type, const std::string& slug, bool on) {
  std::vector<std::string> all = polyFavourites();
  const std::string key = typeOf(type) + "/" + slug;
  std::erase(all, key);
  if (on) all.insert(all.begin(), key);
  Json j = Json::makeArray();
  for (const std::string& s : all) j.push(Json(s));
  plat::localStorage().setItem(POLY_FAVS_KEY, j.stringify());
}

// --- lane t: end ---

}  // namespace fs::ed
