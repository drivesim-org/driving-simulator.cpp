// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/hud.ts @ v1.7.7 (showAssetProgress … confirmTileVersion, the settings' devMap part)
/**
 * 2.4 (lane p): the developer mode's part of the HUD (settings: devMap) – the small bar of a map
 * part being downloaded, the corner label on a tile that has several versions, its list of
 * versions and the question when a chosen one is loaded, and the settings that switch it on.
 *
 * (the port's) The list is shown in an overlay of its own (the original puts the bare panel in the
 * overlay's place); the label is at least 44 px high (a finger's tap); the bar is shown when a
 * download begins (the original's showAssetProgress was never called, so its bar never showed).
 */
#include <algorithm>
#include <cmath>

#include "game/netstats.h"
#include "game/settings.h"
#include "platform/dom.h"
#include "ui/hud.h"
#include "ui/hud_parts.h"

namespace fs {

using dom::El;
using dom::el;

void Hud::showAssetProgress(const std::string& title) {
  if (!settings.devMapProgress || !hud) return;
  hideAssetProgress();
  const El box = el("div", "asset-progress");
  const El bar = el("div", "progress");
  bar.append(el("i"));
  const El pct = el("small", "progress-pct", "");
  box.append(el("span", "", title), bar, pct);
  hud.append(box);
  assetBar_ = {box, bar, pct};
}

void Hud::setAssetProgress(double share) {
  const AssetBar& a = assetBar_;
  if (!a.box) return;
  const int p = static_cast<int>(std::lround(std::max(0.0, std::min(1.0, share)) * 100));
  a.bar.addClass("known");
  if (const El fill = a.bar.firstElementChild()) fill.style("width", std::to_string(p) + "%");
  a.pct.textContent(std::to_string(p) + " % · " + formatBytes(downloaded(), localeOf(settings.lang)));
}

void Hud::hideAssetProgress() {
  if (assetBar_.box) assetBar_.box.remove();
  assetBar_ = {};
}

void Hud::setTileVersions(const std::string& key, const std::vector<TileVersionItem>& versions) {
  if (!settings.devMap || key.empty() || versions.size() < 2) {
    hideTileLabel();
    return;
  }
  if (!tileLabel_ && hud) {
    tileLabel_ = el("button", "tile-versions");
    tileLabel_.type("button");
    tileLabel_.onclick([this] { openTileVersions(); });
    tileLabelText_ = el("span", "", "");
    tileLabel_.append(tileLabelText_);
    hud.append(tileLabel_);
  }
  if (!tileLabel_) return;
  if (key != tileLabelKey_) {
    tileLabelKey_ = key;
    tileVersions_ = versions;
    const std::string label = t("devMap.label");
    tileLabelText_.textContent(label);
    tileLabel_.set("title", label);
    tileLabel_.setAttribute("aria-label", label);
  }
  tileLabel_.style("display", "");
}

void Hud::hideTileLabel() {
  tileLabelKey_ = "";
  tileVersions_.clear();
  if (tileLabel_) tileLabel_.style("display", "none");
}

void Hud::openTileVersions() {
  const std::string key = tileLabelKey_;
  if (key.empty()) return;
  const El o = el("div", "overlay");
  const El box = el("div", "panel narrow tile-versions-list");
  box.append(el("h2", "", t("devMap.listTitle")));
  for (const TileVersionItem& v : tileVersions_) {
    const El b = el("button", std::string("btn") + (v.loaded ? " ghost" : ""), v.label + (v.loaded ? " · " + t("devMap.loaded") : ""));
    b.type("button");
    b.set("disabled", v.loaded);
    b.onclick([this, key, v] { confirmTileVersion(key, v); });
    box.append(b);
  }
  const El back = el("button", "btn ghost", t("back"));
  back.onclick([this] { hideOverlay(); });
  box.append(back);
  o.append(box);
  setOverlay(o);
}

void Hud::confirmTileVersion(const std::string& tile, const TileVersionItem& v) {
  const El o = el("div", "overlay");
  const El box = el("div", "panel narrow tile-versions-list");
  box.append(el("h2", "", t("devMap.when", {{"what", v.label}})), el("p", "note", t("devMap.whenNote")));
  const El now = el("button", "btn", t("devMap.now"));
  now.onclick([this, tile, n = v.n] {
    hideOverlay();
    if (onTileVersion) onTileVersion(tile, n, "now");
  });
  const El next = el("button", "btn ghost", t("devMap.next"));
  next.onclick([this, tile, n = v.n] {
    hideOverlay();
    if (onTileVersion) onTileVersion(tile, n, "next");
  });
  const El back = el("button", "btn ghost", t("back"));
  back.onclick([this] { hideOverlay(); });
  box.append(now, next, back);
  o.append(box);
  setOverlay(o);
}

void Hud::devMapSettings(const El& target) {
  Settings& s = settings;
  target.append(el("h2", "", t("devMap.title")));
  const auto check = [this, &target](const std::string& label, bool value, std::function<void(bool)> set) {
    // (2.4 look: the whole line is the label – a tap on its words ticks the box, not only on the 18 px box)
    const El row = el("label", "row check-row");
    const El c = el("input");
    c.type("checkbox");
    c.checked(value);
    c.onchange([this, c, set] {
      set(c.checked());
      saveSettings(settings);
      if (onSettingsChanged) onSettingsChanged();
    });
    row.append(c, el("span", "", label));
    target.append(row);
  };
  const auto select = [this, &target](const std::string& label, const std::string& value, const std::vector<std::pair<std::string, std::string>>& options,
                                      std::function<void(const std::string&)> set) {
    const El row = el("div", "row");
    const El sel = el("select");
    for (const auto& [v, text] : options) {
      const El op = el("option", "", text);
      op.value(v);
      sel.append(op);
    }
    sel.value(value);
    sel.onchange([this, sel, set] {
      set(sel.value());
      saveSettings(settings);
      if (onSettingsChanged) onSettingsChanged();
    });
    row.append(el("label", "", label), sel);
    target.append(row);
  };
  check(t("devMap"), s.devMap, [this](bool v) { settings.devMap = v; });
  std::vector<std::pair<std::string, std::string>> fetches;
  for (const char* k : {"repo", "site", "pack"}) fetches.push_back({k, t(std::string("devMapFetch.") + k)});
  select(t("devMapFetch"), s.devMapFetch, fetches, [this](const std::string& v) { settings.devMapFetch = v; });
  target.append(el("p", "note", t("devMapFetch.note")));
  {
    const El row = el("label", "row dev-repo");
    const El input = el("input");
    input.type("text");
    input.set("autocomplete", "off");
    input.set("spellcheck", false);
    input.value(s.devMapRepo);
    input.onchange([this, input] {
      const std::string v = trim(input.value());
      settings.devMapRepo = v.empty() ? Settings{}.devMapRepo : v;
      saveSettings(settings);
      if (onSettingsChanged) onSettingsChanged();
    });
    // (2.4 look: its words above the field – beside it a phone cut them off)
    row.append(el("span", "", t("devMapRepo")), input);
    target.append(row);
  }
  std::vector<std::pair<std::string, std::string>> rams;
  for (const int mb : {64, 128, 256, 512, 1024}) rams.push_back({std::to_string(mb), std::to_string(mb) + " MB"});
  select(t("devMapRam"), jsStr(s.devMapRam), rams, [this](const std::string& v) { settings.devMapRam = jsNumber(v); });
  check(t("devMapProgress"), s.devMapProgress, [this](bool v) { settings.devMapProgress = v; });
  target.append(el("p", "note", t("devMap.note")));
}

}  // namespace fs
