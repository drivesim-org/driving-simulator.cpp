// SPDX-License-Identifier: AGPL-3.0-only
#include "patch/arearules.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

#include "core/geom.h"

namespace fs::patch {

bool AreaRule::contains(double x, double z) const { return x >= x0 && x <= x1 && z >= z0 && z <= z1 && pointInRing(x, z, ring); }

std::vector<AreaRule> areaRulesOf(const PatchSet& set) {
  // what was deleted (by anybody: a later patch may take an earlier one's area away)
  std::unordered_set<std::string> gone;
  for (const Loaded& l : set.patches)
    for (const Op& o : l.doc->ops)
      if (o.op == "del" && o.t.k == "area" && !o.t.p.empty()) gone.insert(o.t.p);
  std::vector<AreaRule> out;
  for (const Loaded& l : set.patches) {
    for (const Op& o : l.doc->ops) {
      if (o.op != "area" || o.p.size() < 6 || !o.rule.isObject()) continue;
      AreaRule a;
      a.p = o.id.empty() ? std::string() : l.doc->id + ":" + o.id;
      if (!a.p.empty() && gone.count(a.p)) continue;
      a.ring = o.p;
      a.x0 = a.x1 = o.p[0];
      a.z0 = a.z1 = o.p[1];
      for (size_t i = 0; i + 1 < o.p.size(); i += 2) {
        a.x0 = std::min(a.x0, o.p[i]);
        a.x1 = std::max(a.x1, o.p[i]);
        a.z0 = std::min(a.z0, o.p[i + 1]);
        a.z1 = std::max(a.z1, o.p[i + 1]);
      }
      a.rule = o.rule;
      a.mine = l.mine;
      out.push_back(std::move(a));
    }
  }
  return out;
}

bool AreaRules::sync(const PatchSet& set) {
  if (version_ == set.version) return false;
  version_ = set.version;
  list = areaRulesOf(set);
  return true;
}

double AreaRules::factor(const char* name, double x, double z, double otherwise) const {
  double f = otherwise;
  for (const AreaRule& a : list) {
    const Json& v = a.rule.at(name);
    if (v.isNumber() && a.contains(x, z)) f = v.number;
  }
  return f;
}

void ringMiddle(const std::vector<double>& ring, double& x, double& z) {
  x = z = 0;
  const size_t n = ring.size() / 2;
  if (n == 0) return;
  for (size_t i = 0; i < n; i++) {
    x += ring[i * 2];
    z += ring[i * 2 + 1];
  }
  x /= static_cast<double>(n);
  z /= static_cast<double>(n);
}

double ringArea(const std::vector<double>& ring) {
  double sum = 0;
  const size_t n = ring.size() / 2;
  for (size_t i = 0; i < n; i++) {
    const size_t j = (i + 1) % n;
    sum += ring[i * 2] * ring[j * 2 + 1] - ring[j * 2] * ring[i * 2 + 1];
  }
  return std::abs(sum) / 2;
}

}  // namespace fs::patch
