// SPDX-License-Identifier: AGPL-3.0-only
// LINK: patch world core platform geo
/**
 * The editor's patch as a document (src/patch/format.h): JSON ⇄ struct ⇄ container, members
 * this game does not know kept, what is refused, compaction, what a patch says of itself.
 */
#include <cassert>
#include <cstdio>
#include <string>

#include "patch/format.h"

using namespace fs;
using namespace fs::patch;

namespace {

const char* const SAMPLE = R"({
  "fspatch": 1,
  "id": "p-test0001",
  "title": "Schulstraße: 30",
  "author": "",
  "created": "2026-12-02T18:30:00Z",
  "game": "2.2.0",
  "licence": "CC0-1.0",
  "base": [{"region": "", "generated": "2026-11-12T10:00:00.000Z"}],
  "future": {"a": [1, 2, 3]},
  "ops": [
    {"op":"set","t":{"k":"edge","n":124101,"osm":[23456789,2139918666,1564084019],"at":[[10,20],[30,40],[50,60]],"len":182.4,"cls":11,"name":"Schulstraße"},"v":{"mf":30,"z":30},"was":{"mf":50,"z":0},"later":true},
    {"op":"add","id":"17","k":"sign","v":{"x":101.5,"z":-20.25,"yaw":1.5,"s":["274-30","1040-30:22:00-06:00"],"h":2.2}},
    {"op":"del","t":{"k":"tree","tile":"400_400","n":7,"at":[[120,-33]]}},
    {"op":"content","k":"note","id":"n1","v":{"x":1,"z":2,"text":"look again"}}
  ]
})";

Op setOp(const Ref& t, const char* key, double v, double was) {
  Op o;
  o.op = "set";
  o.t = t;
  o.v = Json::makeObject();
  o.v.set(key, Json(v));
  o.was = Json::makeObject();
  o.was.set(key, Json(was));
  return o;
}

}  // namespace

int main() {
  // --- reading, and writing the same again ---
  PatchDoc d;
  std::string why;
  assert(parsePatch(SAMPLE, d, &why));
  assert(d.id == "p-test0001" && d.title == "Schulstraße: 30" && d.ops.size() == 4);
  assert(d.base.size() == 1 && d.base[0].generated == "2026-11-12T10:00:00.000Z");
  const Op& e = d.ops[0];
  assert(e.op == "set" && e.t.k == "edge" && e.t.n == 124101 && e.t.osm.size() == 3 && e.t.osm[1] == 2139918666);
  assert(e.t.at.size() == 6 && e.t.at[4] == 50 && e.t.len == 182.4 && e.t.cls == 11 && e.t.name == "Schulstraße");
  assert(e.v.at("mf").number == 30 && e.was.at("z").number == 0);
  // (what this game does not know is kept: of the document and of an operation)
  assert(d.more.at("future").at("a").array.size() == 3 && e.more.at("later").boolean);
  assert(d.ops[1].k == "sign" && d.ops[1].id == "17" && d.ops[1].v.at("s").array.size() == 2);
  assert(d.ops[2].t.tile == "400_400" && d.ops[2].t.n == 7);

  const std::string text = patchText(d);
  // one operation per line
  assert(text.find("\n    {\"op\":\"set\"") != std::string::npos && text.find("\n    {\"op\":\"add\"") != std::string::npos);
  PatchDoc again;
  assert(parsePatch(text, again, &why));
  assert(patchText(again) == text);
  assert(again.more.at("future").at("a").array.size() == 3 && again.ops[0].more.at("later").boolean);

  // --- the container: the same document, with sections ---
  assert(patchFileEnding(d) == ".fspatch.json");
  d.sections.emplace_back("asset:a-1", Bytes{1, 2, 3, 250, 0, 7});
  assert(patchFileEnding(d) == ".fspatch");
  const Bytes packed = patchFile(d);
  assert(packed.size() > 8 && packed[0] == 'F' && packed[1] == 'S' && packed[2] == 'B' && packed[3] == '1');
  PatchDoc unpacked;
  assert(readPatch(packed, unpacked, &why));
  assert(unpacked.sections.size() == 1 && unpacked.sections[0].first == "asset:a-1" && unpacked.sections[0].second == Bytes({1, 2, 3, 250, 0, 7}));
  unpacked.sections.clear();
  assert(patchText(unpacked) == text);
  // (plain text is read by the same door)
  PatchDoc plain;
  assert(readPatch(Bytes(text.begin(), text.end()), plain, &why) && plain.ops.size() == 4);

  // --- what is refused ---
  PatchDoc bad;
  assert(!parsePatch("[1, 2]", bad, &why) && why == "not JSON");
  assert(!parsePatch("{\"id\": \"p-test0001\", \"ops\": []}", bad, &why));
  assert(!parsePatch("{\"fspatch\": 2, \"id\": \"p-test0001\", \"ops\": []}", bad, &why) && why == "a patch of a newer format");
  assert(!parsePatch("{\"fspatch\": 1, \"id\": \"short\", \"ops\": []}", bad, &why));
  assert(!parsePatch("{\"fspatch\": 1, \"id\": \"p-test0001\"}", bad, &why));
  assert(!parsePatch("{\"fspatch\": 1, \"id\": \"p-test0001\", \"ops\": [7]}", bad, &why));
  assert(!readPatch(Bytes{'F', 'S', 'B', '1', 9, 9, 9, 9, 1}, bad, &why));
  assert(validPatchId(newPatchId()) && newPatchId() != newPatchId());
  assert(patchTime(0) == "1970-01-01T00:00:00Z");

  // --- members by their path ---
  Json rec = Json::makeObject();
  setMemberAt(rec, "xl.p", Json(2));
  setMemberAt(rec, "mf", Json(30));
  assert(memberAt(rec, "xl.p").number == 2 && memberAt(rec, "mf").number == 30 && memberAt(rec, "xr.p").isNull());
  setMemberAt(rec, "xl.p", Json());
  assert(memberAt(rec, "xl.p").isNull() && memberAt(rec, "xl").isObject());
  assert(sameValue(Json(0.1 + 0.2), Json(0.3)) && !sameValue(Json(1), Json("1")) && sameValue(Json(), Json()));

  // --- compaction ---
  Ref road;
  road.k = "edge";
  road.n = 5;
  Ref other = road;
  other.n = 6;
  {
    // sets of one thing fold, the first `was` stays; another thing is left alone
    std::vector<Op> ops{setOp(road, "mf", 40, 50), setOp(other, "mf", 70, 100), setOp(road, "mf", 30, 40), setOp(road, "z", 30, 0)};
    compact(ops);
    assert(ops.size() == 2);
    assert(ops[0].v.at("mf").number == 30 && ops[0].was.at("mf").number == 50 && ops[0].v.at("z").number == 30 && ops[0].was.at("z").number == 0);
    assert(ops[1].t.n == 6);
  }
  {
    // back to what it was: no operation at all
    std::vector<Op> ops{setOp(road, "mf", 40, 50), setOp(road, "mf", 50, 40)};
    compact(ops);
    assert(ops.empty());
  }
  {
    // add, then changed: one add; add, then deleted: nothing
    Op add;
    add.op = "add";
    add.id = "3";
    add.k = "sign";
    add.v = Json::makeObject();
    add.v.set("x", Json(1));
    add.v.set("z", Json(2));
    Ref made;
    made.k = "sign";
    made.p = "p-test0001:3";
    std::vector<Op> ops{add, setOp(made, "x", 5, 1)};
    compact(ops);
    assert(ops.size() == 1 && ops[0].op == "add" && ops[0].v.at("x").number == 5 && ops[0].was.isNull());
    Op del;
    del.op = "del";
    del.t = made;
    ops.push_back(del);
    compact(ops);
    assert(ops.empty());
  }
  {
    // a thing of the map changed and then deleted: only the delete stays
    Op del;
    del.op = "del";
    del.t = road;
    std::vector<Op> ops{setOp(road, "mf", 40, 50), del};
    compact(ops);
    assert(ops.size() == 1 && ops[0].op == "del");
  }

  // --- what a patch says of itself ---
  PatchDoc self;
  assert(parsePatch(SAMPLE, self, &why));
  describe(self);
  assert(self.box.size() == 4 && self.box[0] == 1 && self.box[1] == -33 && self.box[2] == 120 && self.box[3] == 60);
  assert(self.needs.size() == 2 && self.needs[0] == "net" && self.needs[1] == "tile-attr");
  // (the sign and the tree lie in the same tile; the road's anchors in one chunk)
  assert(self.tiles.size() == 1 && self.tiles[0] == "400_399" && self.chunks.size() == 1 && self.chunks[0] == "50_50");

  std::puts("patch_format_test: ok");
  return 0;
}
