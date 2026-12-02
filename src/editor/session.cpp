// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/session.h"

#include <algorithm>
#include <cstdlib>

#include "platform/plat.h"

namespace fs::ed {

Session::Session(std::string region_, std::string generated_, std::string patched_)
    : id(patch::newPatchId()), region(std::move(region_)), generated(std::move(generated_)), patched(std::move(patched_)) {}

void Session::push(Step step) {
  if (step.ops.empty()) return;
  steps.resize(cursor);
  steps.push_back(std::move(step));
  cursor = steps.size();
  // (a very long session: its oldest steps become one, which can still be undone as a whole)
  if (steps.size() > SESSION_MAX_STEPS) {
    const size_t fold = steps.size() - SESSION_MAX_STEPS + 1;
    Step first;
    first.label = "ed.step.earlier";
    for (size_t i = 0; i < fold; i++) first.ops.insert(first.ops.end(), steps[i].ops.begin(), steps[i].ops.end());
    steps.erase(steps.begin(), steps.begin() + static_cast<long>(fold));
    steps.insert(steps.begin(), std::move(first));
    cursor = steps.size();
  }
  save();
}

const Step* Session::undo() {
  if (!canUndo()) return nullptr;
  cursor--;
  save();
  return &steps[cursor];
}

const Step* Session::redo() {
  if (!canRedo()) return nullptr;
  cursor++;
  save();
  return &steps[cursor - 1];
}

void Session::addSource(const std::string& sourceId, const std::string& name, const std::string& licence, int derive) {
  if (sourceId.empty()) return;
  Json entry = Json::makeObject();
  entry.set("id", Json(sourceId));
  entry.set("name", Json(name));
  if (!licence.empty()) entry.set("licence", Json(licence));
  if (derive >= 0) entry.set("derive", Json(derive > 0));
  if (!sources.isArray()) sources = Json::makeArray();
  for (Json& have : sources.array)
    if (have.at("id").asStr() == sourceId) {
      if (have.stringify() == entry.stringify()) return;
      have = std::move(entry);
      save();
      return;
    }
  sources.push(std::move(entry));
  save();
}

void Session::adopt(const patch::PatchDoc& doc) {
  id = doc.id;
  title = doc.title;
  sources = doc.sources;
  steps.clear();
  Step all;
  all.label = "ed.step.earlier";
  all.ops = doc.ops;
  // (what is added from now on gets ids the patch does not have yet)
  counter_ = 0;
  for (const patch::Op& o : doc.ops)
    if (o.id.size() > 1 && o.id[0] == 'a') counter_ = std::max(counter_, std::atoi(o.id.c_str() + 1));
  steps.push_back(std::move(all));
  cursor = 1;
  save();
}

std::string Session::newThingId() { return "a" + std::to_string(++counter_); }

patch::Ref Session::madeRef(const std::string& kind, const std::string& thingId) const {
  patch::Ref r;
  r.k = kind;
  r.p = id + ":" + thingId;
  return r;
}

std::vector<patch::Op> Session::ops() const {
  std::vector<patch::Op> out;
  for (size_t i = 0; i < cursor; i++) out.insert(out.end(), steps[i].ops.begin(), steps[i].ops.end());
  return out;
}

std::shared_ptr<patch::PatchDoc> Session::doc(bool compacted, const std::string& game) const {
  auto d = std::make_shared<patch::PatchDoc>();
  d->id = id;
  d->title = title;
  d->created = patch::patchTime(plat::dateMs());
  d->game = game;
  d->licence = "CC0-1.0";
  d->base.push_back(patch::Base{region, generated, patched});
  d->ops = ops();
  if (compacted) patch::compact(d->ops);
  // (lane C, S6: the sources its operations name – those of steps that were undone are not listed)
  if (sources.isArray()) {
    Json used = Json::makeArray();
    for (const Json& s : sources.array) {
      bool named = false;
      for (const patch::Op& o : d->ops) named = named || (!o.src.empty() && o.src == s.at("id").asStr());
      if (named) used.push(s);
    }
    if (!used.array.empty()) d->sources = std::move(used);
  }
  patch::describe(*d);
  return d;
}

std::string Session::toText() const {
  Json j = Json::makeObject();
  j.set("v", Json(1));
  j.set("id", Json(id));
  j.set("title", Json(title));
  j.set("region", Json(region));
  j.set("generated", Json(generated));
  j.set("patched", Json(patched));
  j.set("cursor", Json(static_cast<double>(cursor)));
  j.set("counter", Json(counter_));
  Json list = Json::makeArray();
  for (const Step& s : steps) {
    Json e = Json::makeObject();
    e.set("label", Json(s.label));
    e.set("what", Json(s.what));
    Json ops = Json::makeArray();
    for (const patch::Op& o : s.ops) ops.push(patch::opToJson(o));
    e.set("ops", std::move(ops));
    list.push(std::move(e));
  }
  j.set("steps", std::move(list));
  if (sources.isArray() && !sources.array.empty()) j.set("sources", sources);
  return j.stringify();
}

bool Session::fromText(const std::string& text) {
  Json j;
  if (!Json::parse(text, j) || !j.isObject() || j.at("v").asNum() != 1) return false;
  // (a session of another map – another region, or the map was built anew – is not this one's)
  if (j.at("region").asStr() != region || j.at("generated").asStr() != generated) return false;
  if (!patch::validPatchId(j.at("id").asStr()) || !j.at("steps").isArray()) return false;
  // (the operations are read the way a patch's are)
  std::vector<Step> read;
  for (const Json& e : j.at("steps").array) {
    Step s;
    s.label = e.at("label").asStr();
    s.what = e.at("what").asStr();
    Json wrap = Json::makeObject();
    wrap.set("fspatch", Json(patch::FORMAT));
    wrap.set("id", Json(j.at("id").asStr()));
    wrap.set("ops", e.at("ops"));
    patch::PatchDoc d;
    if (!patch::parsePatch(wrap.stringify(), d)) return false;
    s.ops = std::move(d.ops);
    read.push_back(std::move(s));
  }
  id = j.at("id").asStr();
  title = j.at("title").asStr();
  sources = j.at("sources").isArray() ? j.at("sources") : Json();
  steps = std::move(read);
  cursor = static_cast<size_t>(std::max(0.0, std::min(static_cast<double>(steps.size()), j.at("cursor").asNum())));
  counter_ = static_cast<int>(j.at("counter").asNum());
  return true;
}

void Session::save() const { plat::localStorage().setItem(SESSION_KEY, toText()); }

bool Session::restore() {
  const std::optional<std::string> text = plat::localStorage().getItem(SESSION_KEY);
  return text && fromText(*text);
}

void Session::forget() { plat::localStorage().removeItem(SESSION_KEY); }

}  // namespace fs::ed
