// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.6.0, lane c (request 14: "at specific camera flight/path"): camera paths (src/editor/tools/campath.*).
 *
 *  - the flight: it is at each key at the key's time, between them it moves without a jump or a kink (the speed
 *    changes little from one sixtieth of a second to the next), eased at its ends; the heading turns the short
 *    way round; with a place to look at the eye flies the path and looks there;
 *  - written as JSON and read back; its keys put in order; a path through views;
 *  - in the editor: saved as a `content` operation of the patch (one step), written anew, deleted, there again
 *    when the map is loaded with the patch.
 */
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "editor/tools/campath.h"
#include "editor/tools/views.h"
#include "editor_townmap.h"

using namespace fs;
using namespace fs::ed;
using edtest::TownMap;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

CamKey key(double t, double x, double y, double z, double yaw, double pitch = -0.2, double fov = 50) {
  CamKey k;
  k.t = t;
  k.pose = CamPose{x, y, z, yaw, pitch, fov};
  return k;
}

double gap(const CamPose& a, const CamPose& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

void flight() {
  CamPath p;
  p.id = "c-1";
  p.name = "Round the square";
  p.ease = "linear";
  // (uneven in time and space: 2 s, then 6 s, then 1 s)
  p.keys = {key(0, 0, 10, 0, 0), key(2, 20, 12, 0, 0.4), key(8, 20, 30, -60, 3.0, -0.6, 40), key(9, 0, 30, -80, -3.0, -0.6, 40)};
  CHECK(pathDuration(p) == 9, "its length: %.1f s", pathDuration(p));
  for (const CamKey& k : p.keys) {
    const CamPose at = samplePath(p, k.t);
    CHECK(gap(at, k.pose) < 1e-6 && std::abs(std::remainder(at.yaw - k.pose.yaw, 2 * 3.14159265358979)) < 1e-6 && std::abs(at.pitch - k.pose.pitch) < 1e-6 && std::abs(at.fov - k.pose.fov) < 1e-6,
          "at %.0f s it is not at its key (%.3f m off)", k.t, gap(at, k.pose));
  }
  CHECK(gap(samplePath(p, -5), p.keys.front().pose) < 1e-9 && gap(samplePath(p, 99), p.keys.back().pose) < 1e-9, "before its start and after its end it stands at its ends");
  // no jump, no kink: the way gone in a sixtieth of a second changes little from one to the next
  double worstStep = 0, worstChange = 0, last = -1;
  CamPose before = samplePath(p, 0);
  for (double t = 1.0 / 60; t <= 9; t += 1.0 / 60) {
    const CamPose now = samplePath(p, t);
    const double step = gap(now, before);
    worstStep = std::max(worstStep, step);
    if (last >= 0) worstChange = std::max(worstChange, std::abs(step - last));
    last = step;
    before = now;
  }
  std::printf("the flight: at most %.2f m a picture, the step changes by at most %.3f m\n", worstStep, worstChange);
  CHECK(worstStep < 1.2, "a jump of %.2f m in one picture", worstStep);
  CHECK(worstChange < 0.08, "a kink: the step changes by %.3f m from one picture to the next", worstChange);
  // the heading the short way: from 3.0 to −3.0 is 0.28 rad through π, not 6 rad back through 0
  const CamPose mid = samplePath(p, 8.5);
  CHECK(std::abs(std::abs(mid.yaw) - 3.14159265358979) < 0.2, "the heading at 8.5 s is %.2f – it turned the long way", mid.yaw);
  // eased: slow at the ends
  p.ease = "inout";
  CHECK(easeAt("inout", 0) == 0 && easeAt("inout", 1) == 1 && easeAt("inout", 0.5) == 0.5 && easeAt("in", 0.5) == 0.25 && easeAt("out", 0.5) == 0.75 && easeAt("linear", 0.3) == 0.3 && easeAt("inout", 7) == 1, "the easings");
  const double first = gap(samplePath(p, 0.1), samplePath(p, 0));
  p.ease = "linear";
  const double even = gap(samplePath(p, 0.1), samplePath(p, 0));
  CHECK(first < even * 0.2, "eased in, the first tenth of a second goes %.3f m (even: %.3f m)", first, even);
  // a place to look at: the eye flies the path, the camera looks there
  p.look = CamTarget{"place", 10, 0, -30};
  const CamPose looking = samplePath(p, 4);
  p.look = CamTarget{};
  const CamPose plain = samplePath(p, 4);
  const double dx = 10 - looking.x, dy = 0 - looking.y, dz = -30 - looking.z;
  const double fx = -std::sin(looking.yaw) * std::cos(looking.pitch), fy = std::sin(looking.pitch), fz = -std::cos(looking.yaw) * std::cos(looking.pitch);
  const double cosine = (dx * fx + dy * fy + dz * fz) / std::hypot(dx, dy, dz);
  CHECK(gap(looking, plain) < 1e-9 && cosine > 0.9999, "it does not look at the place (cos %.5f)", cosine);
  // a pose turned to a point straight below keeps its heading
  CamPose down{5, 20, 5, 1.2, 0, 50};
  lookAtPoint(down, 5, 0, 5);
  CHECK(down.yaw == 1.2 && std::abs(down.pitch + 3.14159265358979 / 2) < 1e-9, "straight down: yaw %.2f, pitch %.2f", down.yaw, down.pitch);
}

void data() {
  CamPath p;
  p.id = "c-2";
  p.name = "Fly-by";
  p.ease = "out";
  p.look = CamTarget{"car", 0, 0, 0};
  p.keys = {key(5, 1.234, 2, 3, 0.12346), key(2, 4, 5, 6, 1), key(2.02, 7, 8, 9, 2)};
  p.keys[0].view = "Roof";
  CamPath read;
  CHECK(pathOf(pathJson(p), read), "written and read");
  // (in order, from 0, none nearer than a tenth of a second to the one before)
  CHECK(read.keys.size() == 3 && read.keys[0].t == 0 && read.keys[0].pose.x == 4 && std::abs(read.keys[1].t - 0.1) < 1e-9 && read.keys[2].t == 3 && read.keys[2].view == "Roof" && read.keys[2].pose.x == 1.23 &&
            std::abs(read.keys[2].pose.yaw - 0.1235) < 1e-9,
        "the keys in order: %.2f, %.2f, %.2f", read.keys[0].t, read.keys.size() > 1 ? read.keys[1].t : -1, read.keys.size() > 2 ? read.keys[2].t : -1);
  CHECK(read.ease == "out" && read.look.k == "car" && read.name == "Fly-by" && read.id == "c-2", "its ease and what it looks at");
  CamPath one = p;
  one.keys.resize(1);
  CHECK(!pathOf(pathJson(one), read) && !pathOf(Json(), read), "a path of one key is none");
  // through views
  std::vector<SavedView> views(3);
  for (size_t i = 0; i < 3; i++) {
    views[i].id = "v-" + std::to_string(i);
    views[i].name = "View " + std::to_string(i + 1);
    views[i].pose.x = static_cast<double>(i) * 10;
  }
  const CamPath through = pathOfViews(views, 4);
  CHECK(through.keys.size() == 3 && through.keys[2].t == 8 && through.keys[1].pose.x == 10 && through.keys[1].view == "View 2" && pathDuration(through) == 8, "a path through three views, 4 s apart");
}

void inEditor() {
  edtest::forgetDevice();
  patch::PatchStore store;
  std::string id;
  {
    TownMap m;
    Editor ed(m.host(&store));
    CamPath p;
    p.name = "  Along the main road ";
    p.keys = {key(0, 100, 130, 160, 0), key(4, 120, 125, 100, 0.5)};
    CamPath lonely = p;
    lonely.keys.resize(1);
    CHECK(allPaths(ed).empty() && savePath(ed, lonely).empty(), "no paths; none of one key");
    id = savePath(ed, p);
    std::vector<CamPath> list = allPaths(ed);
    CHECK(!id.empty() && id.rfind("c-", 0) == 0 && list.size() == 1 && list[0].name == "Along the main road" && static_cast<int>(ed.session.cursor) == 1, "saved: one step (%d)", static_cast<int>(ed.session.cursor));
    // changed: written anew under its id; the same again is no step
    CamPath changed = list[0];
    changed.keys.push_back(key(9, 140, 120, 60, 1));
    changed.ease = "linear";
    CHECK(savePath(ed, changed) == id && allPaths(ed).size() == 1 && allPaths(ed)[0].keys.size() == 3 && allPaths(ed)[0].p != list[0].p, "written anew");
    const int steps = static_cast<int>(ed.session.cursor);
    CHECK(savePath(ed, allPaths(ed)[0]) == id && static_cast<int>(ed.session.cursor) == steps, "the same again is no step");
    CamPath other;
    other.name = "Second";
    other.keys = {key(0, 0, 50, 0, 0), key(3, 30, 50, 0, 0)};
    const std::string second = savePath(ed, other);
    CHECK(allPaths(ed).size() == 2 && removePath(ed, second) && allPaths(ed).size() == 1 && !removePath(ed, "c-nosuch"), "a second one, deleted again");
    CHECK(ed.undo() && allPaths(ed).size() == 2 && ed.redo() && allPaths(ed).size() == 1, "undone and done again");
    CHECK(ed.finish("Paths", false).has_value(), "the patch is finished");
  }
  {
    TownMap again(&store);
    const std::vector<CamPath> list = readPaths(*again.set);
    CHECK(list.size() == 1 && list[0].id == id && list[0].keys.size() == 3 && list[0].ease == "linear" && std::abs(pathDuration(list[0]) - 9) < 1e-9, "loaded again: %zu paths", list.size());
    CHECK(again.set->count(patch::OpState::Unsupported) == 0 && again.set->count(patch::OpState::Orphaned) == 0, "the applier knows a camera path: %s", again.set->reportText().c_str());
  }
  edtest::forgetDevice();
}

}  // namespace

int main() {
  flight();
  data();
  inEditor();
  if (failures) {
    std::printf("campath_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("campath_test: ok\n");
  return 0;
}
