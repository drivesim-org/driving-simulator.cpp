// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/sign.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "core/geom.h"
#include "render/signart.h"

namespace fs::ed {

namespace {

/** the number a code begins with ("274.1-20" → 274) */
int numberOf(const std::string& code) { return std::atoi(code.c_str()); }

std::string groupOf(const std::string& code) {
  const int n = numberOf(code);
  if (n >= 1000) return "plates";
  if (n < 200) return "danger";
  if (n <= 208 || n == 301 || n == 306 || n == 307 || n == 308) return "priority";
  if (n < 250) return "mandatory";
  if (n < 300) return "ban";
  if (n < 400) return "info";
  return "guide";
}

std::string lower(const std::string& s) {
  std::string out = s;
  for (char& c : out)
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  return out;
}

/** the names of the signs render/signart draws with words of one's own (German, as the catalogue of signs names them) */
const char* guideTitle(const std::string& code) {
  static const std::pair<const char*, const char*> NAMES[] = {
      {"310", "Ortstafel"},
      {"311", "Ortstafel (Ortsende)"},
      {"385", "Ortshinweistafel"},
      {"401", "Bundesstraßennummer"},
      {"405", "Autobahnnummer"},
      {"406", "Nummer der Anschlussstelle"},
      {"410", "Europastraße"},
      {"415-10", "Wegweiser Bundesstraße (links)"},
      {"415-20", "Wegweiser Bundesstraße (rechts)"},
      {"418-10", "Wegweiser (links)"},
      {"418-20", "Wegweiser (rechts)"},
      {"419-10", "Wegweiser Ortsteil (links)"},
      {"419-20", "Wegweiser Ortsteil (rechts)"},
      {"430-10", "Wegweiser zur Autobahn (links)"},
      {"430-20", "Wegweiser zur Autobahn (rechts)"},
      {"432-10", "Wegweiser innerorts (links)"},
      {"432-20", "Wegweiser innerorts (rechts)"},
      {"437", "Straßenname"},
      {"448", "Ankündigung Autobahnausfahrt"},
      {"449", "Vorwegweiser Autobahn"},
      {"262", "Tatsächliche Masse"},
      {"263", "Achslast"},
      {"264", "Breite"},
      {"265", "Höhe"},
      {"266", "Länge"},
      {"273", "Mindestabstand"},
  };
  for (const auto& [c, name] : NAMES)
    if (code == c) return name;
  return nullptr;
}

std::vector<std::string> usualValues(const std::string& code, SignValue value) {
  if (code == "262" || code == "1052-35" || code == "1053-33") return {"2.8", "3.5", "7.5", "12", "16"};
  if (code == "263") return {"5", "8", "10"};
  if (code == "264") return {"2", "2.3", "2.5", "3"};
  if (code == "265") return {"2.8", "3.2", "3.8", "4"};
  if (code == "266") return {"10", "12", "16"};
  if (code == "273") return {"50", "70"};
  if (value == SignValue::Time) return {"22:00-06:00", "06:00-22:00", "Mo-Fr 07:00-17:00", "07:00-19:00"};
  if (value == SignValue::Number) return {"50", "100", "200", "400", "800"};
  return {};
}

bool codeLess(const SignEntry& a, const SignEntry& b) {
  const int na = numberOf(a.code), nb = numberOf(b.code);
  return na != nb ? na < nb : a.code < b.code;
}

Json platesJson(const std::vector<std::string>& plates) {
  Json a = Json::makeArray();
  for (const std::string& p : plates) a.push(Json(p));
  return a;
}

bool isSign(const Editor& ed) { return ed.selected && ed.selected->kind == "sign" && ed.selected->editable(); }

bool putPlates(Editor& ed, const std::vector<std::string>& plates, bool back) {
  if (!back) return ed.set("s", platesJson(plates));
  // (a back without a plate is no back: the member goes)
  return ed.set("b", plates.empty() ? Json() : platesJson(plates));
}

}  // namespace

const std::vector<SignGroup>& signGroups() {
  // (never destroyed: asked for while the program ends, too)
  static const auto* groups = new std::vector<SignGroup>{{"danger", "ed.signs.danger"},       {"priority", "ed.signs.priority"}, {"mandatory", "ed.signs.mandatory"}, {"ban", "ed.signs.ban"},
                                                         {"info", "ed.signs.info"},           {"guide", "ed.signs.guide"},       {"plates", "ed.signs.plates"}};
  return *groups;
}

SignCatalogue::SignCatalogue(const Json& manifest) {
  const auto at = [this](const std::string& code) -> SignEntry& {
    for (SignEntry& e : entries)
      if (e.code == code) return e;
    entries.emplace_back();
    entries.back().code = code;
    entries.back().group = groupOf(code);
    return entries.back();
  };
  for (const SignArtInfo& a : signArtList()) {
    SignEntry& e = at(a.code);
    e.title = a.words;
    e.value = a.value == SignArtValue::Number ? SignValue::Number : a.value == SignArtValue::Time ? SignValue::Time : a.value == SignArtValue::Text ? SignValue::Text : SignValue::None;
  }
  // (the town's name on its sign is drawn by render/signs itself)
  for (const char* town : {"310", "311"}) at(town).value = SignValue::Text;
  if (manifest.isObject()) {
    for (const auto& m : manifest.object) {
      SignEntry& e = at(m.first);
      e.picture = true;
      const std::string title = m.second.at("title").asStr();
      if (!title.empty()) e.title = title;
    }
  }
  // (the panel "from … to …" has a graphic and takes a time all the same)
  for (SignEntry& e : entries) {
    if (e.code == "1040-30" || e.code == "1042-33") e.value = SignValue::Time;
    if (const char* name = guideTitle(e.code); name && (e.title.empty() || !e.picture)) e.title = name;
    if (e.title.empty()) e.title = "Zeichen " + e.code;
    e.values = usualValues(e.code, e.value);
  }
  std::sort(entries.begin(), entries.end(), codeLess);
}

std::vector<const SignEntry*> SignCatalogue::search(const std::string& query, const std::string& group) const {
  std::vector<std::string> words;
  std::string word;
  for (const char c : lower(query) + " ") {
    if (c == ' ' || c == ',') {
      if (!word.empty()) words.push_back(word);
      word.clear();
    } else word += c;
  }
  std::vector<const SignEntry*> out;
  for (const SignEntry& e : entries) {
    if (!group.empty() && e.group != group) continue;
    const std::string hay = lower(e.code + " " + e.title);
    bool all = true;
    for (const std::string& w : words) all = all && hay.find(w) != std::string::npos;
    if (all) out.push_back(&e);
  }
  // (a number typed: the signs that begin with it first)
  if (words.size() == 1)
    std::stable_partition(out.begin(), out.end(), [&](const SignEntry* e) { return e->code.rfind(words[0], 0) == 0; });
  return out;
}

const SignEntry* SignCatalogue::find(const std::string& code) const {
  const std::string base = splitCode(code).first;
  for (const SignEntry& e : entries)
    if (e.code == base) return &e;
  return nullptr;
}

std::string SignCatalogue::title(const std::string& code) const {
  const auto [base, arg] = splitCode(code);
  const SignEntry* e = find(base);
  std::string out = e ? e->title : "Zeichen " + base;
  if (!arg.empty()) {
    std::string shown = arg;
    std::replace(shown.begin(), shown.end(), '|', ' ');
    out += ": " + shown;
  }
  return out;
}

std::string signPictureUrl(const std::string& code) { return "signs/svg/" + splitCode(code).first + ".svg"; }

std::string signCode(const std::string& code, const std::string& value) {
  const std::string base = splitCode(code).first;
  // (what would part the plates of a post, or the code from its words, cannot be among the words)
  std::string v;
  for (const char c : value)
    if (c != ',' && c != ';' && c != '\n' && c != '\t') v += c;
  while (!v.empty() && v.back() == ' ') v.pop_back();
  while (!v.empty() && v.front() == ' ') v.erase(v.begin());
  return v.empty() ? base : base + ":" + v;
}

// --- the plates -------------------------------------------------------------------------------------------

std::vector<std::string> signPlates(const Editor& ed, bool back) {
  std::vector<std::string> out;
  if (!ed.selected || ed.selected->kind != "sign") return out;
  const Json& list = ed.selected->record.at(back ? "b" : "s");
  if (list.isArray())
    for (const Json& p : list.array) out.push_back(p.asStr());
  return out;
}

bool signAddPlate(Editor& ed, const std::string& code, int at, bool back) {
  if (!isSign(ed) || code.empty()) return false;
  std::vector<std::string> plates = signPlates(ed, back);
  if (plates.size() >= 6) return false;
  if (at < 0 || at > static_cast<int>(plates.size())) at = static_cast<int>(plates.size());
  plates.insert(plates.begin() + at, code);
  return putPlates(ed, plates, back);
}

bool signReplacePlate(Editor& ed, int at, const std::string& code, bool back) {
  if (!isSign(ed) || code.empty()) return false;
  std::vector<std::string> plates = signPlates(ed, back);
  if (at < 0 || at >= static_cast<int>(plates.size())) return false;
  plates[static_cast<size_t>(at)] = code;
  return putPlates(ed, plates, back);
}

bool signRemovePlate(Editor& ed, int at, bool back) {
  if (!isSign(ed)) return false;
  std::vector<std::string> plates = signPlates(ed, back);
  if (at < 0 || at >= static_cast<int>(plates.size())) return false;
  plates.erase(plates.begin() + at);
  // (a post without a plate is no sign)
  if (plates.empty() && !back) return ed.remove();
  return putPlates(ed, plates, back);
}

bool signMovePlate(Editor& ed, int at, int by, bool back) {
  if (!isSign(ed)) return false;
  std::vector<std::string> plates = signPlates(ed, back);
  const int to = at + by;
  if (at < 0 || at >= static_cast<int>(plates.size()) || to < 0 || to >= static_cast<int>(plates.size()) || to == at) return false;
  std::swap(plates[static_cast<size_t>(at)], plates[static_cast<size_t>(to)]);
  return putPlates(ed, plates, back);
}

bool signIsTwoSided(const Editor& ed) { return !signPlates(ed, true).empty(); }

bool signTwoSided(Editor& ed, bool on) {
  if (!isSign(ed) || on == signIsTwoSided(ed)) return false;
  return putPlates(ed, on ? signPlates(ed, false) : std::vector<std::string>(), true);
}

// --- the rule a sign stands for -------------------------------------------------------------------------

std::optional<Json> signMeaning(const std::string& code, bool forward, std::string* kind, double* number) {
  const std::string base = splitCode(code).first;
  Json v = Json::makeObject();
  std::string k;
  double n = 0;
  if (base.rfind("274-", 0) == 0 && numberOf(base.substr(4)) > 0) {
    k = "limit";
    n = numberOf(base.substr(4));
    v.set(forward ? "mf" : "mb", Json(n));
  } else if (base == "274.1" || base.rfind("274.1-", 0) == 0) {
    // the beginning of a zone: 30 where the sign names no other speed
    k = "zone";
    n = base.size() > 6 && numberOf(base.substr(6)) > 0 ? numberOf(base.substr(6)) : 30;
    v.set("z", Json(n));
    v.set("mf", Json(n));
    v.set("mb", Json(n));
  } else if (base == "325.1") {
    k = "walk";
    n = 7;
    v.set("z", Json(7));
    v.set("mf", Json(7));
    v.set("mb", Json(7));
  } else if (base == "310") {
    k = "urban";
    v.set("urban", Json(true));
  } else if (base == "311") {
    k = "rural";
    v.set("urban", Json(false));
  } else if (base == "1020-30") {
    k = "residents";
    v.set("ac", Json(static_cast<int>(ACCESS_DESTINATION)));
  } else {
    return std::nullopt;
  }
  if (kind) *kind = k;
  if (number) *number = n;
  return v;
}

std::optional<SignRule> signRuleOffer(const Editor& ed) {
  if (!ed.selected || ed.selected->kind != "sign") return std::nullopt;
  const PickWorld w = ed.world();
  if (!w.world) return std::nullopt;
  const Thing& sign = *ed.selected;
  // the road it stands at: the nearest centre line within reach
  const Edge* road = nullptr;
  PolyProjection best;
  best.d2 = 20.0 * 20.0;
  PolyProjection proj;
  w.world->edgesInBox(sign.x - 20, sign.z - 20, sign.x + 20, sign.z + 20, [&](const Edge& e) {
    projectOnPolyline(e.pl, sign.x, sign.z, proj);
    // (a road on another level – a bridge overhead – is not the sign's road)
    PolySample at;
    samplePolyline(e.pl, proj.s, at);
    if (std::abs(at.y - sign.y) > 4) return;
    if (proj.d2 < best.d2) {
      best = proj;
      road = &e;
    }
  });
  if (!road) return std::nullopt;
  // which way the traffic goes that reads it: against the way the plates face
  PolySample at;
  samplePolyline(road->pl, best.s, at);
  const double yaw = sign.record.at("yaw").asNum();
  const bool forward = at.tx * std::sin(yaw) + at.tz * std::cos(yaw) > 0;
  const Thing roadThing = edgeThing(*road, at.x, at.y, at.z);
  SignRule rule;
  rule.road = roadThing.ref;
  rule.roadName = roadThing.label;
  rule.v = Json::makeObject();
  rule.was = Json::makeObject();
  for (const std::string& plate : signPlates(ed)) {
    std::string kind;
    double number = 0;
    const std::optional<Json> says = signMeaning(plate, forward, &kind, &number);
    if (!says) continue;
    bool news = false;
    for (const auto& m : says->object) {
      Json now, to = m.second;
      std::string key = m.first;
      if (key == "urban") {
        // (the built-up area is one of the road's flags)
        key = "f";
        now = Json(road->flags);
        to = Json(m.second.boolean ? (road->flags | static_cast<int>(EF_URBAN)) : (road->flags & ~static_cast<int>(EF_URBAN)));
      } else {
        now = patch::memberAt(roadThing.record, key);
      }
      if (patch::sameValue(now, to)) continue;
      rule.v.set(key, to);
      rule.was.set(key, now);
      news = true;
    }
    if (news && rule.kind.empty()) {
      rule.kind = kind;
      rule.number = number;
    }
  }
  if (rule.kind.empty()) return std::nullopt;
  return rule;
}

bool signApplyRule(Editor& ed, const SignRule& rule) {
  if (!rule.v.isObject() || rule.v.object.empty() || rule.road.empty()) return false;
  patch::Op o;
  o.op = "set";
  o.t = rule.road;
  o.v = rule.v;
  o.was = rule.was;
  Step s;
  s.label = "ed.step.rule";
  s.what = rule.roadName;
  s.ops = {o};
  return ed.apply(std::move(s));
}

}  // namespace fs::ed
