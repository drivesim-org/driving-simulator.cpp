// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * The applier (src/patch/apply.h): every kind of operation of this stage on a small piece of
 * road network and on a tile's lists; a target found by its number, by its source ids and by
 * its place after a "rebuild" (other numbers, shifted geometry); the table of conflicts
 * (docs/EDITOR.md 3.4); applied twice is applied once; a real tile container through applyTile.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <memory>
#include <string>

#include "patch/apply.h"
#include "patch/refresh.h"
#include "world/grid.h"
#include "world/world.h"
#include "world/worldjson.h"

using namespace fs;
using namespace fs::patch;

namespace {

const char* const BUILD = "2026-11-12T10:00:00.000Z";

/** two streets that meet at a junction, and a third parallel to the first, 40 m away */
WorldChunkJson town(int firstId, double shift) {
  WorldChunkJson c;
  const auto node = [&](int id, double x, double z, int64_t osm) {
    NodeJson n;
    n.x = x + shift;
    n.z = z;
    n.o = osm;
    c.nodes.emplace_back(firstId + id, n);
  };
  node(0, 0, 0, 9000);
  node(1, 200, 0, 9001);
  node(2, 200, 150, 9002);
  node(3, 0, 40, 9003);
  node(4, 200, 40, 9004);
  const auto edge = [&](int id, int a, int b, int64_t way, std::vector<double> p, const char* name) {
    EdgeJson e;
    e.a = firstId + a;
    e.b = firstId + b;
    e.c = RESIDENTIAL;
    e.n = name;
    for (size_t i = 0; i < p.size(); i += 3) p[i] += shift;
    e.p = std::move(p);
    e.lf = e.lb = 1;
    e.lw = 3;
    e.w = 6;
    e.mf = e.mb = 50;
    e.o = way;
    c.edges.emplace_back(firstId + id, e);
  };
  edge(0, 0, 1, 700, {0, 0, 0, 100, 0, 0, 200, 0, 0}, "Schulstraße");
  edge(1, 1, 2, 701, {200, 0, 0, 200, 0, 150}, "Bergweg");
  edge(2, 3, 4, 702, {0, 0, 40, 200, 0, 40}, "Gartenweg");
  SignalControllerJson s;
  s.x = 200 + shift;
  s.z = 0;
  s.groups = 2;
  s.phases = {{20, "GR"}, {3, "AR"}, {20, "RG"}, {3, "RA"}};
  c.signals.emplace_back(firstId + 0, s);
  return c;
}

EdgeJson& edgeNamed(WorldChunkJson& c, const char* name) {
  for (auto& e : c.edges)
    if (e.second.n == name) return e.second;
  assert(false);
  return c.edges[0].second;
}

std::shared_ptr<PatchDoc> doc(const std::string& opsJson, const char* id = "p-apply001", const char* generated = BUILD) {
  auto d = std::make_shared<PatchDoc>();
  std::string why;
  const std::string text = std::string("{\"fspatch\":1,\"id\":\"") + id + "\",\"title\":\"t\",\"base\":[{\"region\":\"\",\"generated\":\"" + generated + "\"}],\"ops\":[" + opsJson + "]}";
  if (!parsePatch(text, *d, &why)) {
    std::printf("patch: %s\n%s\n", why.c_str(), text.c_str());
    assert(false);
  }
  return d;
}

OpState stateOf(const PatchSet& set, size_t patch, size_t op) { return set.patches[patch].report[op].state; }

/** the road "Schulstraße" by every key: number 0 of the first build, way 700 between nodes 9000 and 9001, three anchors */
const char* const SCHUL = R"({"k":"edge","n":0,"osm":[700,9000,9001],"at":[[50,0],[100,0],[150,0]],"len":200,"cls":11})";

}  // namespace

int main() {
  const std::string limit30 = std::string("{\"op\":\"set\",\"t\":") + SCHUL + ",\"v\":{\"mf\":30,\"mb\":30,\"z\":30},\"was\":{\"mf\":50,\"mb\":50,\"z\":0}}";

  // --- a road by its number: the build the patch was made on ---
  {
    PatchSet set;
    set.generated = BUILD;
    set.add(doc(limit30));
    WorldChunkJson c = town(0, 0);
    set.applyNet(c, "50_50");
    const EdgeJson& e = edgeNamed(c, "Schulstraße");
    assert(e.mf == 30 && e.mb == 30 && e.z == 30 && e.lw == 3 && e.p.size() == 9 && e.o == 700);
    assert(edgeNamed(c, "Bergweg").mf == 50 && edgeNamed(c, "Gartenweg").mf == 50);
    assert(stateOf(set, 0, 0) == OpState::Applied);
    // applied twice is applied once (the second time it is there already – and the report does not get worse)
    const std::string once = jsonText(c);
    set.applyNet(c, "50_50");
    assert(jsonText(c) == once && stateOf(set, 0, 0) == OpState::Applied);
  }

  // --- after a rebuild: other numbers (the patch's number 0 is another road now) – found by its OSM ids ---
  {
    PatchSet set;
    set.generated = "2027-01-01T00:00:00.000Z";
    set.add(doc(limit30));
    WorldChunkJson c = town(1000, 0);
    // (numbers shuffled as well: the road the patch means is no longer the first)
    std::swap(c.edges[0], c.edges[2]);
    set.applyNet(c, "50_50");
    assert(edgeNamed(c, "Schulstraße").mf == 30 && edgeNamed(c, "Gartenweg").mf == 50 && edgeNamed(c, "Bergweg").mf == 50);
    assert(stateOf(set, 0, 0) == OpState::Applied);
  }

  // --- the way was mapped anew (another id), the road lies 3 m further east: found by its place ---
  {
    PatchSet set;
    set.generated = "2027-01-01T00:00:00.000Z";
    set.add(doc(limit30));
    WorldChunkJson c = town(1000, 3);
    for (auto& e : c.edges) e.second.o += 50000;
    for (auto& n : c.nodes) n.second.o += 50000;
    set.applyNet(c, "50_50");
    assert(edgeNamed(c, "Schulstraße").mf == 30 && edgeNamed(c, "Gartenweg").mf == 50);
    assert(stateOf(set, 0, 0) == OpState::Applied);
  }

  // --- nothing like it there (the road is gone), or two it could be: orphaned, never a guess ---
  {
    PatchSet set;
    set.generated = "2027-01-01T00:00:00.000Z";
    set.add(doc(limit30));
    WorldChunkJson c = town(1000, 0);
    c.edges.erase(c.edges.begin());
    set.applyNet(c, "50_50");
    assert(edgeNamed(c, "Gartenweg").mf == 50 && edgeNamed(c, "Bergweg").mf == 50);
    assert(stateOf(set, 0, 0) == OpState::Orphaned);

    PatchSet two;
    two.generated = "2027-01-01T00:00:00.000Z";
    two.add(doc(limit30));
    WorldChunkJson twin = town(1000, 0);
    for (auto& e : twin.edges) e.second.o += 50000;
    // (a second carriageway 0.2 m beside the first)
    EdgeJson copy = edgeNamed(twin, "Schulstraße");
    for (size_t i = 2; i < copy.p.size(); i += 3) copy.p[i] += 0.2;
    copy.n = "Schulstraße (2)";
    twin.edges.emplace_back(1999, copy);
    two.applyNet(twin, "50_50");
    assert(edgeNamed(twin, "Schulstraße").mf == 50 && edgeNamed(twin, "Schulstraße (2)").mf == 50);
    assert(stateOf(two, 0, 0) == OpState::Orphaned);
    // (another chunk, far away, says nothing about it)
    PatchSet far;
    far.generated = "2027-01-01T00:00:00.000Z";
    far.add(doc(limit30));
    WorldChunkJson empty;
    far.applyNet(empty, "80_80");
    assert(stateOf(far, 0, 0) == OpState::Pending);
  }

  // --- the table of conflicts ---
  {
    // the map says so already: obsolete
    PatchSet set;
    set.generated = BUILD;
    set.add(doc(limit30));
    WorldChunkJson c = town(0, 0);
    EdgeJson& e = edgeNamed(c, "Schulstraße");
    e.mf = e.mb = 30;
    e.z = 30;
    set.applyNet(c, "50_50");
    assert(stateOf(set, 0, 0) == OpState::Obsolete);
    // the value is neither the one seen nor the new one: applied, and said
    PatchSet other;
    other.generated = BUILD;
    other.add(doc(limit30));
    WorldChunkJson c2 = town(0, 0);
    edgeNamed(c2, "Schulstraße").mf = 70;
    other.applyNet(c2, "50_50");
    assert(edgeNamed(c2, "Schulstraße").mf == 30 && stateOf(other, 0, 0) == OpState::Conflict);
    assert(other.reportText().find("conflict") != std::string::npos && other.reportText().find("mf: was 50 when edited, is 70") != std::string::npos);
    // two patches on the same member: the later one wins, and is a conflict (it saw 50, finds 30)
    PatchSet both;
    both.generated = BUILD;
    both.add(doc(limit30));
    both.add(doc(std::string("{\"op\":\"set\",\"t\":") + SCHUL + ",\"v\":{\"mf\":20},\"was\":{\"mf\":50}}", "p-apply002"));
    WorldChunkJson c3 = town(0, 0);
    both.applyNet(c3, "50_50");
    assert(edgeNamed(c3, "Schulstraße").mf == 20 && edgeNamed(c3, "Schulstraße").mb == 30);
    assert(stateOf(both, 0, 0) == OpState::Applied && stateOf(both, 1, 0) == OpState::Conflict);
    // (a patch of the same id takes the place of the one before, in its place)
    both.add(doc(limit30, "p-apply002"));
    assert(both.patches.size() == 2 && both.patches[1].report.size() == 1);
  }

  // --- a member inside a member, a member taken away; a junction and its lights ---
  {
    PatchSet set;
    set.generated = BUILD;
    set.add(doc(std::string("{\"op\":\"set\",\"t\":") + SCHUL + ",\"v\":{\"xl.p\":1,\"xl.pw\":2.2,\"sl\":1.8}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"node\",\"n\":1,\"osm\":[9001],\"at\":[[200,0]]},\"v\":{\"t\":3,\"tc\":4.5}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"signal\",\"n\":0,\"at\":[[201,1]]},\"v\":{\"off\":12,\"phases\":[{\"d\":30,\"s\":\"GR\"},{\"d\":3,\"s\":\"AR\"},{\"d\":15,\"s\":\"RG\"},{\"d\":3,\"s\":\"RA\"}]},\"was\":{\"off\":0}}"));
    WorldChunkJson c = town(0, 0);
    set.applyNet(c, "50_50");
    const EdgeJson& e = edgeNamed(c, "Schulstraße");
    assert(e.xl && e.xl->p && *e.xl->p == 1 && e.xl->pw && *e.xl->pw == 2.2 && !e.xl->c && e.sl == 1.8 && !e.xr);
    assert(c.nodes[1].second.t == 3 && c.nodes[1].second.tc == 4.5 && c.nodes[1].second.o == 9001);
    assert(c.signals[0].second.off == 12 && c.signals[0].second.phases.size() == 4 && c.signals[0].second.phases[0].d == 30 && c.signals[0].second.groups == 2);
    // … and taken away again by a later patch, found by their places on another build
    PatchSet undo;
    undo.generated = "another build";
    undo.add(doc(std::string("{\"op\":\"set\",\"t\":") + SCHUL + ",\"v\":{\"xl\":null}}," + "{\"op\":\"set\",\"t\":{\"k\":\"node\",\"n\":77,\"at\":[[201,1]]},\"v\":{\"tc\":0}}," +
                 "{\"op\":\"set\",\"t\":{\"k\":\"signal\",\"n\":77,\"at\":[[196,3]]},\"v\":{\"off\":0}}"));
    undo.applyNet(c, "50_50");
    assert(!edgeNamed(c, "Schulstraße").xl && c.nodes[1].second.tc == 0 && c.signals[0].second.off == 0);
    assert(undo.count(OpState::Applied) == 3);
  }

  // --- an area with rules: the roads whose middle lies in it ---
  {
    PatchSet set;
    set.add(doc("{\"op\":\"area\",\"id\":\"z\",\"p\":[[-10,-10],[210,-10],[210,20],[-10,20]],\"rule\":{\"zone\":30,\"urban\":true,\"lit\":false}},"
                "{\"op\":\"area\",\"id\":\"q\",\"p\":[[0,0],[1,0],[1,1]],\"rule\":{\"cover\":\"forest\"}},"
                "{\"op\":\"area\",\"id\":\"t\",\"p\":[[0,0],[1,0],[1,1]],\"rule\":{\"traffic\":0.5}}"));
    WorldChunkJson c = town(0, 0);
    edgeNamed(c, "Schulstraße").f = EF_LIT | EF_MARKED;
    set.applyNet(c, "50_50");
    const EdgeJson& e = edgeNamed(c, "Schulstraße");
    assert(e.z == 30 && e.mf == 30 && e.mb == 30 && e.f == (EF_URBAN | EF_MARKED));
    // (Bergweg's middle is at z = 75, Gartenweg at z = 40: outside)
    assert(edgeNamed(c, "Bergweg").z == 0 && edgeNamed(c, "Gartenweg").mf == 50);
    assert(stateOf(set, 0, 0) == OpState::Applied && stateOf(set, 0, 1) == OpState::Unsupported);
    // (2.2 lane C: how much traffic an area has is asked by place – patch/arearules.h –: in force as it stands)
    assert(stateOf(set, 0, 2) == OpState::Applied);
  }

  // --- a tile's lists ---
  const auto lists = [](std::vector<SignPost>& signs, std::vector<TileObject>& objects, std::vector<float>& trees) {
    signs.clear();
    objects.clear();
    SignPost a;
    a.x = 10;
    a.z = 10;
    a.s = {"274-50"};
    a.h = 2.2;
    SignPost b = a;
    b.x = 60;
    b.s = {"205", "1002-12"};
    SignPost c = a;
    c.x = 61.2;
    c.s = {"306"};
    signs = {a, b, c};
    TileObject lamp;
    lamp.k = "lamp";
    lamp.x = 30;
    lamp.z = 5;
    objects = {lamp};
    trees = {100, 0, 100, 12, 0, 140, 0, 100, 8, 1};
  };
  const auto ground = [](double, double) { return 7.0; };
  // (the tile whose corner is the world's origin: its middle is at 250, 250)
  const std::string key = tileKey(gridIndex(10, TILE), gridIndex(10, TILE));
  {
    PatchSet set;
    set.generated = BUILD;
    set.add(doc(std::string("{\"op\":\"set\",\"t\":{\"k\":\"sign\",\"tile\":\"") + key + "\",\"n\":0,\"at\":[[10,10]],\"code\":\"274-50\"},\"v\":{\"s\":[\"274-30\"],\"x\":12},\"was\":{\"s\":[\"274-50\"],\"x\":10}}," +
                "{\"op\":\"del\",\"t\":{\"k\":\"sign\",\"tile\":\"" + key + "\",\"n\":1,\"at\":[[60,10]],\"code\":\"205\"}}," +
                "{\"op\":\"add\",\"id\":\"s9\",\"k\":\"sign\",\"v\":{\"x\":200,\"z\":200,\"yaw\":1.5,\"s\":[\"206\"],\"h\":2}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"sign\",\"p\":\"p-apply001:s9\",\"at\":[[200,200]]},\"v\":{\"yaw\":3}}," +
                "{\"op\":\"del\",\"t\":{\"k\":\"object\",\"tile\":\"" + key + "\",\"n\":0,\"at\":[[30,5]],\"code\":\"lamp\"}}," +
                "{\"op\":\"add\",\"id\":\"l1\",\"k\":\"object\",\"v\":{\"k\":\"lamp\",\"x\":33,\"z\":6}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"tree\",\"tile\":\"" + key + "\",\"n\":1,\"at\":[[140,100]]},\"v\":{\"x\":150,\"h\":20}}," +
                "{\"op\":\"del\",\"t\":{\"k\":\"tree\",\"tile\":\"" + key + "\",\"n\":0,\"at\":[[100,100]]}}," +
                "{\"op\":\"add\",\"id\":\"t1\",\"k\":\"tree\",\"v\":{\"x\":300,\"z\":300,\"h\":15,\"kind\":1}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"sign\",\"tile\":\"" + key + "\",\"n\":2,\"at\":[[61.2,10]],\"code\":\"306\"},\"v\":{\"x\":-5}}"));
    std::vector<SignPost> signs;
    std::vector<TileObject> objects;
    std::vector<float> trees;
    std::vector<int32_t> treeIds;
    lists(signs, objects, trees);
    set.applyLists(key, 250, 250, 500, signs, objects, trees, treeIds, ground);
    // the first sign changed and moved (its height: the ground's there), the second gone, the third stays, a new one
    assert(signs.size() == 3);
    assert(signs[0].ed == 0 && signs[0].s.size() == 1 && signs[0].s[0] == "274-30" && signs[0].x == 12 && signs[0].y == 7 && signs[0].h == 2.2);
    assert(signs[1].ed == 2 && signs[1].s[0] == "306" && signs[1].x == 61.2);
    assert(signs[2].ed <= -2 && signs[2].s[0] == "206" && signs[2].yaw == 3 && signs[2].y == 7);
    assert(set.madeBy(signs[2].ed).p == "p-apply001:s9" && set.madeBy(signs[2].ed).k == "sign" && set.madeBy(0).empty());
    assert(objects.size() == 1 && objects[0].x == 33 && objects[0].k == "lamp" && objects[0].ed <= -2 && objects[0].y == 7);
    assert(trees.size() == 10 && treeIds.size() == 2 && treeIds[0] == 1 && trees[0] == 150 && trees[3] == 20 && trees[4] == 1);
    assert(treeIds[1] <= -2 && trees[5] == 300 && trees[6] == 7 && trees[8] == 15 && trees[9] == 1);
    for (size_t i = 0; i < 9; i++) assert(stateOf(set, 0, i) == OpState::Applied);
    // (moved out of its tile: not done – the editor writes that as del + add)
    assert(stateOf(set, 0, 9) == OpState::Unsupported);
    // from the base lists again: the same
    std::vector<SignPost> signs2;
    std::vector<TileObject> objects2;
    std::vector<float> trees2;
    std::vector<int32_t> ids2;
    lists(signs2, objects2, trees2);
    set.applyLists(key, 250, 250, 500, signs2, objects2, trees2, ids2, ground);
    assert(jsonText(signs2) == jsonText(signs) && jsonText(objects2) == jsonText(objects) && trees2 == trees && ids2 == treeIds && signs2[2].ed == signs[2].ed);
    // another tile: nothing of it
    lists(signs2, objects2, trees2);
    set.applyLists("1_1", 250, 250, 500, signs2, objects2, trees2, ids2, ground);
    assert(signs2.size() == 3 && signs2[0].s[0] == "274-50" && objects2[0].x == 30 && trees2.size() == 10);
  }
  {
    // on another build: by their places – the post with the same top plate within 2 m; two posts 1.2 m apart are told apart by it
    PatchSet set;
    set.generated = "another build";
    set.add(doc(std::string("{\"op\":\"del\",\"t\":{\"k\":\"sign\",\"tile\":\"") + key + "\",\"n\":0,\"at\":[[60.5,10.3]],\"code\":\"306\"}}," +
                "{\"op\":\"set\",\"t\":{\"k\":\"sign\",\"tile\":\"" + key + "\",\"n\":2,\"at\":[[11,11]],\"code\":\"274-60\"},\"v\":{\"h\":3}}," +
                "{\"op\":\"del\",\"t\":{\"k\":\"tree\",\"tile\":\"" + key + "\",\"n\":0,\"at\":[[120,100]]}}," + "{\"op\":\"del\",\"t\":{\"k\":\"object\",\"at\":[[30.5,5.5]],\"code\":\"bench\"}}"));
    std::vector<SignPost> signs;
    std::vector<TileObject> objects;
    std::vector<float> trees;
    std::vector<int32_t> treeIds;
    lists(signs, objects, trees);
    set.applyLists(key, 250, 250, 500, signs, objects, trees, treeIds, ground);
    assert(signs.size() == 2 && signs[1].s[0] == "205" && stateOf(set, 0, 0) == OpState::Applied);
    // (its plates were changed by somebody – no "274-60" there – but it is the only post within 5 m)
    assert(signs[0].h == 3 && stateOf(set, 0, 1) == OpState::Applied);
    // (no tree within a metre; a lamp is no bench)
    assert(trees.size() == 10 && stateOf(set, 0, 2) == OpState::Orphaned && objects.size() == 1 && stateOf(set, 0, 3) == OpState::Orphaned);
  }

  // --- a tile as it is read: the container, the trees from their packed form, the ground from its heights ---
  {
    TileHeader h;
    h.v = 2;
    h.ix = gridIndex(10, TILE);
    h.iz = gridIndex(10, TILE);
    h.cx = 250;
    h.cz = 250;
    h.size = 500;
    h.terrainN = 2;
    h.terrainMin = 100;
    h.terrainScale = 0.04;
    SignPost s;
    s.x = 10;
    s.z = 10;
    s.s = {"274-50"};
    h.signs = {s};
    SectionList sections;
    sections.emplace_back("hgt", SectionData(SectionArray(std::vector<uint16_t>{0, 0, 50, 50})));
    UnpackedTile bare = unpackTile(packTile(h, sections));
    PatchSet set;
    set.add(doc("{\"op\":\"add\",\"id\":\"t1\",\"k\":\"tree\",\"v\":{\"x\":250,\"z\":250,\"h\":9}},{\"op\":\"add\",\"id\":\"s1\",\"k\":\"sign\",\"v\":{\"x\":250,\"z\":0,\"s\":[\"205\"]}},"
                "{\"op\":\"content\",\"k\":\"note\",\"id\":\"n1\",\"v\":{\"x\":5,\"z\":6,\"text\":\"the kerb is wrong here\"}}"));
    set.applyTile(bare);
    // (a tile without trees has one now, standing on the ground: half way down the slope from 100 m to 102 m)
    const SectionArray* trees = bare.get("trees");
    assert(trees && trees->f32.size() == 5 && trees->f32[0] == 250 && std::abs(trees->f32[1] - 101) < 1e-4 && trees->f32[3] == 9 && bare.treeIds.size() == 1 && bare.treeIds[0] <= -2);
    assert(bare.header.signs.size() == 2 && bare.header.signs[0].ed == 0 && bare.header.signs[1].y == 100 && bare.header.signs[1].ed <= -2);
    assert(set.count(OpState::Applied) == 3);
    const std::vector<Note> notes = set.notes();
    assert(notes.size() == 1 && notes[0].text == "the kerb is wrong here" && notes[0].x == 5 && notes[0].patch == "p-apply001");
    // … and a tile with trees keeps them, numbered
    sections.emplace_back("treeXZ", SectionData(SectionArray(std::vector<int16_t>{-1000, -1000, 500, 0})));
    sections.emplace_back("treeHK", SectionData(SectionArray(std::vector<uint8_t>{50, 40, 0, 1})));
    UnpackedTile wooded = unpackTile(packTile(h, sections));
    set.applyTile(wooded);
    assert(wooded.get("trees")->f32.size() == 15 && wooded.treeIds.size() == 3 && wooded.treeIds[0] == 0 && wooded.treeIds[1] == 1 && wooded.treeIds[2] == bare.treeIds[0]);
    assert(wooded.get("trees")->f32[0] == 150 && wooded.get("trees")->f32[3] == 10);
  }

  // --- (lane C, S5) refresh: after a rebuild the patch's refs are written anew for the new build ---
  {
    const char* const NEW = "2027-01-01T00:00:00.000Z";
    const std::string light = "{\"op\":\"set\",\"t\":{\"k\":\"signal\",\"n\":0,\"at\":[200,0]},\"v\":{\"out\":3}}";
    const std::string lost = "{\"op\":\"set\",\"t\":{\"k\":\"edge\",\"n\":77,\"osm\":[999,1,2],\"at\":[[900,900],[950,900],[990,900]],\"len\":90,\"cls\":11},\"v\":{\"mf\":30}}";
    const std::string made = "{\"op\":\"del\",\"t\":{\"k\":\"area\",\"p\":\"p-apply001:a1\"}}";
    std::shared_ptr<PatchDoc> d = doc(limit30 + "," + light + "," + lost + "," + made);
    PatchSet set;
    set.generated = NEW;
    set.add(d);
    WorldChunkJson c = town(1000, 2);
    std::swap(c.edges[0], c.edges[2]);
    std::vector<std::pair<size_t, Ref>> found;
    resolvedHook() = [&](const PatchDoc& of, size_t op, const Ref& now) {
      if (&of == d.get()) found.emplace_back(op, now);
    };
    set.applyNet(c, "50_50");
    resolvedHook() = nullptr;
    assert(found.size() == 2 && found[0].first == 0 && found[1].first == 1);
    PatchDoc fresh = *d;
    const int changed = refreshRefs(fresh, found, "", NEW, "");
    // the road: its number in the new build, the same way and nodes, anchors 2 m further east; the lights likewise
    const Ref& road = fresh.ops[0].t;
    assert(changed == 2 && road.n == 1000 && road.osm == (std::vector<int64_t>{700, 9000, 9001}) && road.at == (std::vector<double>{52, 0, 102, 0, 152, 0}) && road.len == 200 && road.cls == RESIDENTIAL && road.name == "Schulstraße");
    assert(fresh.ops[1].t.n == 1000 && fresh.ops[1].t.at == (std::vector<double>{202, 0}));
    // what was not found keeps its ref; what a patch made is named by the patch
    assert(fresh.ops[2].t.n == 77 && fresh.ops[2].t.osm[0] == 999 && fresh.ops[3].t.p == "p-apply001:a1");
    assert(fresh.base.size() == 1 && fresh.base[0].generated == NEW);
    // the refreshed patch applies on the new build by its numbers – also when the ids of the source are gone
    PatchSet again;
    again.generated = NEW;
    again.add(std::make_shared<PatchDoc>(fresh));
    WorldChunkJson c2 = town(1000, 2);
    std::swap(c2.edges[0], c2.edges[2]);
    for (auto& e : c2.edges) e.second.o = 0;
    again.applyNet(c2, "50_50");
    assert(edgeNamed(c2, "Schulstraße").mf == 30 && edgeNamed(c2, "Gartenweg").mf == 50 && stateOf(again, 0, 0) == OpState::Applied && stateOf(again, 0, 1) == OpState::Applied);
    // refreshed twice is refreshed once
    assert(refreshRefs(fresh, found, "", NEW, "") == 0);
  }

  // --- (lane C, S5) merge: what each patch made keeps a name of its own, and a ref from one patch to another's thing follows ---
  {
    const std::shared_ptr<PatchDoc> a = doc("{\"op\":\"area\",\"id\":\"a1\",\"p\":[0,0,10,0,10,10,0,10],\"rule\":{\"zone\":30}},{\"op\":\"content\",\"k\":\"note\",\"id\":\"a2\",\"v\":{\"x\":1,\"z\":2,\"text\":\"first\"}}", "p-merge00001");
    const std::shared_ptr<PatchDoc> b = doc("{\"op\":\"del\",\"t\":{\"k\":\"area\",\"p\":\"p-merge00001:a1\"}},{\"op\":\"content\",\"k\":\"note\",\"id\":\"a2\",\"v\":{\"x\":3,\"z\":4,\"text\":\"second\"}}," + limit30, "p-merge00002");
    Json::parse("[{\"id\":\"he\",\"name\":\"HVBG\"}]", a->sources);
    Json::parse("[{\"id\":\"he\",\"name\":\"HVBG\"},{\"id\":\"own\",\"name\":\"mine\"}]", b->sources);
    std::vector<std::string> notes;
    const std::shared_ptr<PatchDoc> all = mergePatches({a, b}, "", &notes);
    assert(all && validPatchId(all->id) && all->id != a->id && all->title == "t + t" && all->more.at("merged").array.size() == 2 && notes.empty());
    // (the area and the `del` of it – from the other patch – fold away; the two notes are two, under their own names)
    assert(all->ops.size() == 3 && all->ops[0].id == "m1-a2" && all->ops[1].id == "m2-a2" && all->ops[2].op == "set");
    assert(all->sources.array.size() == 2);
    PatchSet set;
    set.generated = BUILD;
    set.add(all);
    assert(set.notes().size() == 2 && set.notes()[0].text == "first" && set.notes()[1].text == "second");
    assert(!mergePatches({}));
  }

  std::puts("patch_apply_test: ok");
  return 0;
}
