// SPDX-License-Identifier: AGPL-3.0-only
// 2.6.0, lane c: the panel "Views" – see views.h
#include "ui/editor/views.h"

#include <algorithm>
#include <cmath>

#include "core/task.h"
#include "ui/editor/icons.h"
#include "spatial/grid.h"

namespace fs::ed {

namespace {

using dom::el;

const char* const BLOB_PREFIX = "ed/views/";

}  // namespace

ViewsUi::ViewsUi(ViewsHost host_) : host(std::move(host_)) {
  // the views whose last picture the device still has (asked once; the answer draws the panel anew)
  [](ViewsUi* self, std::shared_ptr<bool> alive) -> Task<void> {
    std::vector<std::string> keys = co_await plat::blobs().keys(BLOB_PREFIX);
    if (!*alive) co_return;
    for (std::string& k : keys) {
      std::string id = k.substr(std::string(BLOB_PREFIX).size());
      if (id.size() > 4 && id.substr(id.size() - 4) == ".png") id.resize(id.size() - 4);
      self->kept_.push_back(std::move(id));
    }
    if (!self->kept_.empty()) self->again();
  }(this, alive_).detach();
}

std::string ViewsUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void ViewsUi::again() {
  if (host.redraw) host.redraw();
}

bool ViewsUi::hasLast(const std::string& id) const { return last.count(id) > 0 || std::find(kept_.begin(), kept_.end(), id) != kept_.end(); }

dom::El ViewsUi::barButton(const std::function<void()>& open, bool on) const {
  const dom::El b = iconButton(std::string("ed-bar-btn ed-c26-views-btn") + (on ? " on" : ""), "camera", "", t("ed.c26.views.title"), open);
  b.setAttribute("aria-pressed", on ? "true" : "false");
  return b;
}

bool ViewsUi::goTo(const std::string& id) {
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  if (!cam) return false;
  for (const SavedView& v : allViews(*host.editor)) {
    if (v.id != id) continue;
    cameraToView(*cam, v);
    if (v.hour >= 0 && host.setHour) host.setHour(v.hour);
    return true;
  }
  return false;
}

std::string ViewsUi::saveNew(const std::string& name) {
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  if (!cam) return "";
  SavedView v = viewOfCamera(*cam, name);
  v.device = onDevice;
  if (withHour && host.hourNow) v.hour = host.hourNow();
  return saveView(*host.editor, std::move(v));
}

void ViewsUi::took(const std::string& id, const SavedView* v, Bytes png) {
  if (!png.empty()) {
    SavedView unnamed;
    unnamed.name = t("ed.c26.views.fileNow");
    const std::string file = viewFileName(v ? *v : unnamed);
    if (plat::saveFile(file, "image/png", png)) files.push_back(file);
    taken++;
    if (!id.empty()) {
      // (kept for "Compare": while the game runs, and on the device)
      plat::blobs().put(BLOB_PREFIX + id + ".png", png).detach();
      if (std::find(kept_.begin(), kept_.end(), id) == kept_.end()) kept_.push_back(id);
    }
    last[id] = std::move(png);
  } else if (host.say) host.say(t("ed.c26.views.failed"));
}

void ViewsUi::next() {
  if (queue.empty()) {
    busy = false;
    if (host.say && taken > 0) host.say(t("ed.c26.views.savedN", {{"n", static_cast<double>(taken)}}));
    again();
    return;
  }
  busy = true;
  const std::string id = queue.front();
  queue.erase(queue.begin());
  std::optional<SavedView> view;
  if (!id.empty())
    for (const SavedView& v : allViews(*host.editor))
      if (v.id == id) view = v;
  if ((!id.empty() && !view) || !host.shoot) {
    next();
    return;
  }
  if (view && view->hour >= 0 && host.setHour) host.setHour(view->hour);
  const std::shared_ptr<bool> alive = alive_;
  host.shoot(view ? &*view : nullptr, [this, alive, id, view](Bytes png) {
    if (!*alive) return;
    took(id, view ? &*view : nullptr, std::move(png));
    next();
  });
  again();
}

bool ViewsUi::picture(const std::string& id) {
  if (busy) return false;
  // (a picture is of the world, not of the last picture laid over it)
  compare("");
  queue = {id};
  taken = 0;
  next();
  return true;
}

int ViewsUi::pictureAll() {
  if (busy) return 0;
  compare("");
  queue.clear();
  for (const SavedView& v : allViews(*host.editor)) queue.push_back(v.id);
  const int n = static_cast<int>(queue.size());
  taken = 0;
  if (n > 0) next();
  return n;
}

void ViewsUi::showBlink(const Bytes& png) {
  if (blink_) blink_.remove();
  blink_ = dom::El();
  if (png.empty() || !host.overlay) return;
  const dom::El layer = host.overlay();
  if (!layer) return;
  blink_ = el("img", "ed-c26-blink");
  blink_.setAttribute("alt", "");
  blink_.setAttribute("src", "data:image/png;base64," + base64Encode(png));
  layer.append(blink_);
}

void ViewsUi::compare(const std::string& id) {
  if (id.empty() || id == comparing) {
    if (comparing.empty()) return;
    comparing.clear();
    showBlink({});
    again();
    return;
  }
  if (!hasLast(id) || !goTo(id)) return;
  comparing = id;
  const auto have = last.find(id);
  if (have != last.end()) showBlink(have->second);
  else {
    // (from the device: a picture of an earlier visit)
    [](ViewsUi* self, std::shared_ptr<bool> alive, std::string id) -> Task<void> {
      std::optional<Bytes> png = co_await plat::blobs().get(BLOB_PREFIX + id + ".png");
      if (!*alive || self->comparing != id) co_return;
      if (!png || png->empty()) {
        self->comparing.clear();
        self->kept_.erase(std::remove(self->kept_.begin(), self->kept_.end(), id), self->kept_.end());
      } else {
        self->last[id] = *png;
        self->showBlink(*png);
      }
      self->again();
    }(this, alive_, id).detach();
  }
  again();
}

void ViewsUi::panel(const dom::El& into) {
  Editor& ed = *host.editor;
  EditCamera* cam = host.camera ? host.camera() : nullptr;
  into.append(el("h3", "", t("ed.c26.views.title")), el("p", "ed-muted", t("ed.c26.views.hint")));

  // ---- the camera
  {
    const dom::El r = el("div", "ed-row ed-c26-cams");
    r.append(el("label", "", t("ed.c26.cam")));
    const dom::El row = el("div", "ed-choices");
    const std::string now = cam ? cam->mode() : "orbit";
    for (const char* m : {"top", "orbit", "fly", "walk"}) {
      const std::string mode = m;
      const std::string name = mode == "top" ? "ed.camTop" : mode == "orbit" ? "ed.camOrbit" : "ed.c26.cam." + mode;
      const dom::El b = iconButton(std::string("ed-choice") + (now == mode ? " on" : ""), "", t(name), "", [this, mode] {
        if (EditCamera* c = host.camera ? host.camera() : nullptr) c->setMode(mode.c_str());
        // (the two new cameras say how they are moved)
        if (host.say && (mode == "fly" || mode == "walk")) host.say(t("ed.c26.cam." + mode + ".how"));
        again();
      });
      b.dataset("cam", mode);
      b.setAttribute("aria-pressed", now == mode ? "true" : "false");
      row.append(b);
    }
    r.append(row);
    into.append(r);
  }

  // ---- the drive-check camera: along the road where the camera looks, at its limit
  if (host.driveRoad && host.drivingRoad) {
    if (host.drivingRoad()) {
      into.append(iconButton("ed-wide ed-c26-road-stop", "close", t("ed.c26.views.roadStop"), "", [this] {
        if (host.stopRoad) host.stopRoad();
        again();
      }));
    } else {
      into.append(iconButton("ed-wide ed-check ed-c26-road-drive", "play", t("ed.c26.views.roadDrive"), "", [this] {
        if (!host.driveRoad() && host.say) host.say(t("ed.c26.views.noRoad"));
        again();
      }));
    }
  }

  // ---- a picture of what is seen now
  const dom::El shot = iconButton("ed-wide ed-check ed-c26-shot", "picture", t("ed.c26.views.shotNow"), "", [this] { picture(""); });
  shot.disabled(busy);
  into.append(shot);
  if (busy) {
    const dom::El p = el("p", "ed-muted ed-c26-busy", t("ed.c26.views.busy", {{"n", static_cast<double>(taken + 1)}, {"m", static_cast<double>(taken + 1 + static_cast<int>(queue.size()))}}));
    p.setAttribute("role", "status");
    into.append(p);
  }

  // ---- this view saved
  const dom::El input = el("input", "ed-text ed-c26-view-name");
  input.type("text");
  input.placeholder(t("ed.c26.views.name"));
  input.setAttribute("maxlength", "60");
  input.value(typed);
  input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
  input.on("input", [this, input](dom::Event&) { typed = input.value(); });
  input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
  into.append(input);
  const auto flag = [&](const char* name, const std::string& words, bool is, const std::function<void()>& turn) {
    const dom::El b = iconButton(std::string("ed-wide ed-check ed-c26-flag") + (is ? " on" : ""), is ? "check" : "", words, "", [this, turn] {
      turn();
      again();
    });
    b.dataset("flag", name);
    b.setAttribute("role", "switch");
    b.setAttribute("aria-checked", is ? "true" : "false");
    into.append(b);
  };
  flag("device", t("ed.c26.views.device"), onDevice, [this] { onDevice = !onDevice; });
  if (host.hourNow) flag("hour", t("ed.c26.views.hour"), withHour, [this] { withHour = !withHour; });
  into.append(iconButton("ed-wide ed-check ed-c26-view-save", "add", t("ed.c26.views.save"), "", [this, input] {
    std::string name = input.value();
    if (cleanViewName(name).empty()) name = t("ed.c26.views.unnamed", {{"n", static_cast<double>(allViews(*host.editor).size() + 1)}});
    if (!saveNew(name).empty()) typed.clear();
    again();
  }));

  // ---- the views there are
  const std::vector<SavedView> views = allViews(ed);
  if (views.empty()) into.append(el("p", "ed-muted", t("ed.c26.views.none")));
  for (size_t i = 0; i < views.size(); i++) {
    const SavedView& v = views[i];
    const std::string id = v.id;
    const dom::El card = el("div", std::string("ed-card ed-c26-view") + (comparing == id ? " on" : ""));
    card.dataset("view", id);
    const dom::El head = el("div", "ed-c26-view-head");
    head.append(el("span", "ed-c26-view-title", v.name));
    std::string where = t(v.device ? "ed.c26.views.onDevice" : "ed.c26.views.inPatch");
    if (v.hour >= 0) {
      const int h = static_cast<int>(std::floor(v.hour)), m = static_cast<int>(std::floor((v.hour - h) * 60 + 0.5));
      where += " · " + std::to_string(h) + ":" + (m < 10 ? "0" : "") + std::to_string(m);
    }
    head.append(el("span", "ed-muted ed-c26-view-where", where));
    card.append(head);
    const dom::El acts = el("div", "ed-actions ed-wrap");
    acts.append(iconButton("ed-c26-view-go", "goto", t("ed.pm.goto"), "", [this, id] {
      compare("");
      goTo(id);
      again();
    }));
    const dom::El pic = iconButton("ed-c26-view-shot", "picture", t("ed.c26.views.shot"), "", [this, id] { picture(id); });
    pic.disabled(busy);
    acts.append(pic);
    if (hasLast(id)) {
      const bool on = comparing == id;
      const dom::El cmp = iconButton(std::string("ed-c26-view-compare") + (on ? " on" : ""), "compare", t(on ? "ed.c26.views.compareEnd" : "ed.c26.views.compare"), "", [this, id] { compare(id); });
      cmp.setAttribute("aria-pressed", on ? "true" : "false");
      acts.append(cmp);
    }
    acts.append(iconButton("ed-c26-view-over", "edit", "", t("ed.c26.views.overwrite"), [this, id] {
      EditCamera* c = host.camera ? host.camera() : nullptr;
      if (!c) return;
      for (const SavedView& old : allViews(*host.editor)) {
        if (old.id != id) continue;
        SavedView now = viewOfCamera(*c, old.name);
        now.id = old.id;
        now.device = old.device;
        now.hour = old.hour >= 0 && host.hourNow ? host.hourNow() : old.hour;
        saveView(*host.editor, std::move(now));
      }
      again();
    }));
    const dom::El up = iconButton("ed-c26-view-up", "up", "", t("ed.signs.up"), [this, id] {
      moveView(*host.editor, id, -1);
      again();
    });
    up.disabled(i == 0);
    const dom::El down = iconButton("ed-c26-view-down", "down", "", t("ed.signs.down"), [this, id] {
      moveView(*host.editor, id, 1);
      again();
    });
    down.disabled(i + 1 == views.size());
    acts.append(up, down, iconButton("ed-danger ed-c26-view-delete", "delete", "", t("ed.delete"), [this, id] {
                  if (comparing == id) compare("");
                  removeView(*host.editor, id);
                  again();
                }));
    card.append(acts);
    into.append(card);
  }
  if (views.size() > 1) {
    const dom::El all = iconButton("ed-wide ed-check ed-c26-shot-all", "picture", t("ed.c26.views.shotAll", {{"n", static_cast<double>(views.size())}}), "", [this] { pictureAll(); });
    all.disabled(busy);
    into.append(all);
  }
}

}  // namespace fs::ed
