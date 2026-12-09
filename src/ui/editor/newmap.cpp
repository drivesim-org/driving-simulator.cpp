// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (lane nm – G2): "More" → "This map" (see newmap.h).
#include "ui/editor/newmap.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "editor/mapshare.h"
#include "platform/plat.h"
#include "ui/editor/icons.h"

namespace fs::ed {

namespace {
using dom::el;
}  // namespace

NewMapUi::NewMapUi(NewMapUiHost host_) : host(std::move(host_)) {}

std::string NewMapUi::t(const std::string& key, const TrParams& params) const { return host.t ? host.t(key, params) : key; }

void NewMapUi::again() {
  if (host.redraw) host.redraw();
}

bool NewMapUi::startHere() {
  std::optional<NewMapSpec> m = newMapById(host.id);
  if (!m || !host.center) return false;
  const std::array<double, 2> at = host.center();
  // (2.6 lane x: on the map, wherever it lies, 10 m inside its edge)
  if (!(std::abs(at[0] - m->cx) < newMapHalfX(*m) - 10 && std::abs(at[1] - m->cz) < newMapHalfZ(*m) - 10)) return false;
  m->startX = std::round(at[0] * 100) / 100;
  m->startZ = std::round(at[1] * 100) / 100;
  m->startYaw = host.viewYaw ? host.viewYaw() : 0;
  if (!saveNewMap(*m)) return false;
  if (host.changed) host.changed(*m);
  return true;
}

// --- 2.6 lane x: its size and shape, where it lies, maps merged ---

bool NewMapUi::resize(double wKm, double dKm) {
  std::optional<NewMapSpec> m = newMapById(host.id);
  if (!m) return false;
  const double w = std::clamp(std::round(wKm * 2) / 2, NEW_MAP_MIN_KM, NEW_MAP_MAX_KM), d = std::clamp(std::round(dKm * 2) / 2, NEW_MAP_MIN_KM, NEW_MAP_MAX_KM);
  if (std::abs(w * 500 - newMapHalfX(*m)) < 1 && std::abs(d * 500 - newMapHalfZ(*m)) < 1) return false;
  m->w = w;
  m->d = d;
  if (!onNewMap(*m, m->startX, m->startZ)) {
    m->startX = m->cx;
    m->startZ = m->cz;
  }
  if (!saveNewMap(*m)) return false;
  if (host.changed) host.changed(*m);
  return true;
}

bool NewMapUi::middleHere() {
  std::optional<NewMapSpec> m = newMapById(host.id);
  if (!m || !host.center) return false;
  const std::array<double, 2> at = host.center();
  const double x = std::round(at[0]), z = std::round(at[1]);
  if (std::abs(x - m->cx) < 1 && std::abs(z - m->cz) < 1) return false;
  // (the box keeps its size; it takes over what it had at the place it was)
  if (m->w <= 0) m->w = m->size;
  if (m->d <= 0) m->d = m->size;
  m->cx = x;
  m->cz = z;
  if (!onNewMap(*m, m->startX, m->startZ)) {
    m->startX = x;
    m->startZ = z;
  }
  if (!saveNewMap(*m)) return false;
  if (host.changed) host.changed(*m);
  return true;
}

Task<bool> NewMapUi::mergeFile() {
  const std::optional<NewMapSpec> m = newMapById(host.id);
  if (!m || !host.merge) co_return false;
  std::optional<plat::PickedFile> file = host.pick ? co_await host.pick(".fspatch,.json,.gz") : co_await plat::pickFile(".fspatch,.json,.gz");
  if (!file) co_return false;
  std::string why;
  const std::optional<NewMapSpec> merged = host.merge(file->bytes, &why);
  message = merged ? t("ed.x26.nm.merged", {{"w", merged->w}, {"d", merged->d}}) : t("ed.x26.nm.notMerged." + (why.empty() ? std::string("not-map") : why));
  if (merged && host.changed) host.changed(*merged);
  again();
  co_return merged.has_value();
}

// --- 2.6 lane x: end ---

std::shared_ptr<patch::PatchDoc> NewMapUi::saveFile() {
  const std::optional<NewMapSpec> m = newMapById(host.id);
  if (!m || !host.share) return nullptr;
  std::shared_ptr<patch::PatchDoc> doc = host.share(*m);
  if (!doc) return nullptr;
  const Bytes file = newMapFile(*m, *doc);
  const bool json = !file.empty() && file[0] == '{';
  plat::saveFile(newMapFileName(*m, *doc), json ? "application/json" : "application/octet-stream", file);
  return doc;
}

void NewMapUi::panel(const dom::El& into) {
  const std::optional<NewMapSpec> spec = newMapById(host.id);
  into.append(el("h3", "", t("ed.nm.title")));
  if (!spec) return;
  const NewMapSpec m = *spec;
  // its name
  {
    const dom::El input = el("input", "ed-text ed-nm-name");
    input.type("text");
    input.value(m.name);
    input.setAttribute("maxlength", "60");
    input.setAttribute("aria-label", t("ed.nm.name"));
    input.on("keydown", [](dom::Event& e) { e.stopPropagation(); });
    input.onpointerdown([](dom::Event& e) { e.stopPropagation(); });
    const std::string id = host.id;
    input.onchange([this, input, id] {
      std::optional<NewMapSpec> now = newMapById(id);
      const std::string name = trim(input.value());
      if (!now || name.empty() || name == now->name) return;
      now->name = name;
      if (saveNewMap(*now) && host.changed) host.changed(*now);
    });
    into.append(el("label", "ed-label", t("ed.nm.name")), input);
  }
  into.append(el("p", "ed-muted ed-nm-about",
                 t("ed.nm.about", {{"size", m.size}, {"ground", t("ed.nm.ground." + m.ground)}, {"cover", t("ed.nm.cover." + m.cover)}})));
  if (!message.empty()) into.append(el("p", "ed-message", message));
  // --- 2.6 lane x: its width and depth, its middle, another map merged into it ---
  {
    const double w = newMapHalfX(m) / 500, d = newMapHalfZ(m) / 500;
    const auto row = [&](const char* key, const std::string& label, double v, bool across) {
      const dom::El r = el("div", "ed-row ed-nm-dim");
      r.dataset("dim", key);
      const dom::El ctl = el("div", "ed-ctl");
      const auto by = [this, w, d, across](double step) {
        message = resize(across ? w + step : w, across ? d : d + step) ? t("ed.x26.nm.later") : "";
        again();
      };
      const dom::El less = iconButton("ed-step ed-nm-less", "", "−", t("ed.x26.nm.smaller"), [by] { by(-0.5); });
      const dom::El more = iconButton("ed-step ed-nm-more", "", "+", t("ed.x26.nm.larger"), [by] { by(0.5); });
      less.disabled(v <= NEW_MAP_MIN_KM);
      more.disabled(v >= NEW_MAP_MAX_KM);
      ctl.append(less, el("output", "", t("ed.x26.nm.km", {{"n", v}})), more);
      r.append(el("label", "", label), ctl);
      into.append(r);
    };
    row("w", t("ed.x26.nm.width"), w, true);
    row("d", t("ed.x26.nm.depth"), d, false);
    into.append(iconButton("ed-wide ed-nm-middle", "move", t("ed.x26.nm.middle"), "", [this] {
      message = middleHere() ? t("ed.x26.nm.later") : "";
      again();
    }));
    if (host.merge) into.append(iconButton("ed-wide ed-nm-merge", "import", t("ed.x26.nm.merge"), "", [this] { mergeFile().detach(); }));
  }
  // --- 2.6 lane x: end ---
  into.append(iconButton("ed-wide ed-nm-start", "goto", t("ed.nm.start"), t("ed.nm.startTitle"), [this] {
    message = startHere() ? t("ed.nm.started") : t("ed.nm.outside");
    again();
  }));
  into.append(iconButton("ed-wide ed-nm-save", "download", t("ed.nm.save"), "", [this] {
    const std::shared_ptr<patch::PatchDoc> doc = saveFile();
    message = doc ? t("ed.nm.saved", {{"n", static_cast<double>(doc->ops.size())}}) : "";
    again();
  }));
  if (host.canSend && host.canSend() && host.send && host.share) {
    into.append(iconButton("ed-wide ed-nm-send", "upload", t("ed.nm.send"), "", [this] {
      const std::optional<NewMapSpec> now = newMapById(host.id);
      if (!now) return;
      std::shared_ptr<const patch::PatchDoc> doc = host.share(*now);
      message = t("ed.nm.sending");
      again();
      [](NewMapUi* self, std::shared_ptr<const patch::PatchDoc> doc) -> Task<void> {
        const patch::PatchSent sent = co_await self->host.send(std::move(doc));
        self->message = sent.ok ? self->t("ed.nm.sent") : sent.unsupported ? self->t("ed.nm.noServer") : self->t("ed.nm.notSent", {{"why", sent.error.empty() ? std::to_string(sent.status) : sent.error}});
        self->again();
      }(this, std::move(doc)).detach();
    }));
  }
  into.append(el("p", "ed-muted ed-nm-bake", t("ed.nm.bake")));
}

}  // namespace fs::ed
