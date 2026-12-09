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

// --- 2.6 lane x ---
double areaFactor(const AreaRules& rules, const char* name, double x, double z) {
  if (rules.list.empty()) return 1;
  const double f = rules.factor(name, x, z);
  return f == f ? std::max(0.0, std::min(3.0, f)) : 1;
}

AreaDensity areaDensity(const AreaRules& rules, const char* name, double x, double z, double radius) {
  AreaDensity d;
  if (rules.list.empty()) return d;
  double sum = areaFactor(rules, name, x, z);
  // (the middle counts as one place of the innermost ring would: the traffic comes into being away from the player)
  double most = sum;
  int n = 1;
  for (int ring = 1; ring <= 3; ring++) {
    const double r = radius * ring / 3;
    for (int k = 0; k < 12; k++) {
      const double a = (k + (ring % 2) * 0.5) * 6.283185307179586 / 12;
      const double f = areaFactor(rules, name, x + std::cos(a) * r, z + std::sin(a) * r);
      // (a ring stands for the band it lies in: the outer ones for more ground)
      sum += f * ring;
      n += ring;
      most = std::max(most, f);
    }
  }
  d.mean = sum / n;
  d.most = most;
  return d;
}
// --- 2.6 lane x: end ---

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
