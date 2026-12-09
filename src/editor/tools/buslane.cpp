// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/tools/buslane.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "core/geom.h"
#include "editor/editor.h"
#include "world/types.h"
#include "world/world.h"

namespace fs::ed {

namespace {

double busCm2(double v) { return std::round(v * 100) / 100; }

std::string busPlateBase(const std::string& plate) { return plate.substr(0, plate.find(':')); }

/** a plate of a bus lane's sign */
bool busFamily(const std::string& plate) {
  const std::string base = busPlateBase(plate);
  // (2.6 lane n: and the panel of its times – on a post with a 245 it is the bus lane's)
  return base == "245" || base == "1026-30" || base == "1022-10" || base == "1042-33";
}

}  // namespace

std::vector<std::string> busLanePlates(int bl) {
  std::vector<std::string> out = {"245"};
  if (bl & BL_TAXI) out.push_back("1026-30");
  if (bl & BL_BICYCLE) out.push_back("1022-10");
  // --- 2.6 lane n --- (a bus lane at times only: the panel with its days and hours)
  if (*busLaneTimes(bl)) out.push_back(std::string("1042-33:") + busLaneTimes(bl));
  // --- lane n: end ---
  return out;
}

std::vector<patch::Op> busLaneSignOps(const Editor& ed, const Edge& e, int bl, int lf, int lb) {
  std::vector<patch::Op> out;
  const PickWorld w = ed.world();
  if (!w.tiles || w.tiles->tiles.empty() || e.pl.len < 10) return out;
  for (const int dir : {1, -1}) {
    const bool want = (bl & (dir > 0 ? BL_FORWARD : BL_BACKWARD)) != 0 && (dir > 0 ? lf : lb) >= 2;
    const std::vector<std::string> plates = busLanePlates(bl);
    // where the lane begins, as it is driven
    const double begin = dir > 0 ? e.cutA : e.len - e.cutB;
    // the posts read by who drives that way within 40 m of it that carry a 245
    bool there = false;
    for (auto& entry : w.tiles->tiles) {
      const LoadedTile& tile = *entry.second;
      for (size_t k = 0; k < tile.header.signs.size(); k++) {
        const SignPost& p = tile.header.signs[k];
        bool has245 = false;
        for (const std::string& s : p.s) has245 = has245 || busPlateBase(s) == "245";
        if (!has245) continue;
        PolyProjection proj;
        projectOnPolyline(e.pl, p.x, p.z, proj);
        if (std::abs(proj.s - begin) > 40 || proj.d2 > (e.width / 2 + 6) * (e.width / 2 + 6)) continue;
        PolySample ps;
        samplePolyline(e.pl, proj.s, ps);
        if ((ps.tx * std::sin(p.yaw) + ps.tz * std::cos(p.yaw) > 0) != (dir > 0)) continue;
        const Thing post = signThing(tile, k, w.patches);
        if (!post.editable()) continue;
        const Json was = post.record.at("s");
        if (!was.isArray()) continue;
        // its plates: the bus lane's as wanted, the others kept
        Json now = Json::makeArray();
        for (const Json& j : was.array)
          if (!(j.isString() && busFamily(j.str))) now.push(j);
        if (want && !there) {
          Json lead = Json::makeArray();
          for (const std::string& s : plates) lead.push(Json(s));
          for (const Json& j : now.array) lead.push(j);
          now = std::move(lead);
          there = true;
        }
        patch::Op o;
        o.t = post.ref;
        if (now.array.empty()) {
          o.op = "del";
        } else {
          if (patch::sameValue(now, was)) continue;
          o.op = "set";
          o.v = Json::makeObject();
          o.v.set("s", std::move(now));
          o.was = Json::makeObject();
          o.was.set("s", was);
        }
        out.push_back(std::move(o));
      }
    }
    if (!want || there) continue;
    // a new post: 3 m into the lane, on the right of who drives it, beyond the kerb
    const double s = dir > 0 ? std::min(e.cutA + 3, e.len / 2) : std::max(e.len - e.cutB - 3, e.len / 2);
    PolySample at;
    samplePolyline(e.pl, s, at);
    const double nx = at.tz, nz = -at.tx;
    const double side = e.width / 2 + (dir > 0 ? e.swR : e.swL) * 0.5 + 0.6;
    const double x = busCm2(at.x - dir * nx * side), z = busCm2(at.z - dir * nz * side);
    patch::Op o;
    o.op = "add";
    o.k = "sign";
    o.v = Json::makeObject();
    o.v.set("x", Json(x));
    o.v.set("z", Json(z));
    const double y = ed.standAt(x, z, at.y);
    if (y == y) o.v.set("y", Json(busCm2(y)));
    o.v.set("yaw", Json(std::round(std::atan2(dir * at.tx, dir * at.tz) * 10000) / 10000));
    o.v.set("h", Json(2.2));
    Json list = Json::makeArray();
    for (const std::string& p : plates) list.push(Json(p));
    o.v.set("s", std::move(list));
    out.push_back(std::move(o));
  }
  return out;
}

}  // namespace fs::ed
