// SPDX-License-Identifier: AGPL-3.0-only
// 2.5 (lane nm – G2): "More" → "This map" (see newmap.h).
#include "ui/editor/newmap.h"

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
  const double half = newMapHalf(*m) - 10;
  if (!(std::abs(at[0]) < half && std::abs(at[1]) < half)) return false;
  m->startX = std::round(at[0] * 100) / 100;
  m->startZ = std::round(at[1] * 100) / 100;
  m->startYaw = host.viewYaw ? host.viewYaw() : 0;
  if (!saveNewMap(*m)) return false;
  if (host.changed) host.changed(*m);
  return true;
}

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
