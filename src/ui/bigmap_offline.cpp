// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 3.1.2: Google Maps / CoMaps-grade Offline Map Areas drawer & canvas overlays for BigMap.
 *
 * Features:
 *  - Two-tab Offline Maps sheet ("Download area" + "Saved areas (N)") with live storage quota bar.
 *  - Editable area name (auto-populated from nearest town/city), interactive corner-drag + move
 *    selection box on map, quick presets (2x2, 4x4, 8x8, 15x15 km), and "Fit current view".
 *  - Selectable content layers with live per-layer & total MB breakdown:
 *    (1) 3D Map, Roads & Routing, (2) Transit & Timetables, (3) Satellite Imagery (Off / Standard / Detailed / HD).
 *  - Direct on-device Save (persists MapPack + offline satellite tile cache into `plat::blobs()`,
 *    usable immediately offline) AND portable `.tar` archive export (from online OR saved offline blobs!).
 *  - Saved Areas manager: toggle green saved-area outlines on map, View on map, 1-tap Use Offline,
 *    in-place Update, Export `.tar`, and Delete with reference-counted tile cleanup.
 */
#include "ui/bigmap.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "core/js.h"
#include "net/netstats.h"
#include "game/offlineareas.h"
#include "platform/plat.h"
#include "reality/aerial.h"
#include "spatial/mappack.h"
#include "ui/mapwindow.h"

namespace fs {

using dom::El;
using dom::el;

void BigMap::setExportMode(bool on) {
  if (!host.exportSource) on = false;
  if (exportMode == on) return;
  exportMode = on;
  exportDrag = 0;
  exportCollapsed = false;
  if (exportBtn) {
    exportBtn.toggleClass("on", on);
    exportBtn.setAttribute("aria-pressed", on ? "true" : "false");
  }
  if (!on) {
    if (exportCancel) *exportCancel = true;
    exportCard.hidden(true);
    exportCard.removeClass("collapsed");
    if (exportMiniBarEl) exportMiniBarEl.hidden(true);
    if (exportTabsEl) exportTabsEl.hidden(false);
    if (exportBodyEl) exportBodyEl.hidden(false);
    redraw();
    return;
  }
  spot.reset();
  spotBar.hidden(true);
  regionBar.hidden(true);
  planBox.hidden(true);
  closeTrackPreview(false);
  if (transit) transit->showLines(false);
  exportCard.hidden(false);
  setExportCollapsed(false);
  offlineStatusText.clear();
  offlineNameEdited = false;
  if (!exportBox.valid()) {
    const double half = 2000.0;
    exportBox.minX = cx - half;
    exportBox.maxX = cx + half;
    exportBox.minZ = cz - half;
    exportBox.maxZ = cz + half;
    exportBox.normalize();
  }
  if (host.exportSource) {
    offlineOpt.name = suggestOfflineAreaName(host.exportSource(), exportBox);
  }
  refreshOfflineStorageQuota().detach();
  renderExportCard();
  redraw();
}

void BigMap::setExportCollapsed(bool collapsed) {
  exportCollapsed = collapsed;
  if (exportCard) exportCard.toggleClass("collapsed", collapsed);
  if (exportTabsEl) exportTabsEl.hidden(collapsed);
  if (exportBodyEl) exportBodyEl.hidden(collapsed);
  if (exportMiniBarEl) exportMiniBarEl.hidden(!collapsed);
  if (exportCollapseBtn) {
    exportCollapseBtn.textContent(collapsed ? "▴" : "▾");
    const std::string lbl = t(collapsed ? "mapExport.expandPanel" : "mapExport.collapsePanel");
    exportCollapseBtn.title(lbl);
    exportCollapseBtn.setAttribute("aria-label", lbl);
    exportCollapseBtn.setAttribute("aria-expanded", collapsed ? "false" : "true");
  }
  updateExportCard();
  clampMovedWindow(exportCard, node);
  redraw();
}

void BigMap::setExportPresetKm(double km) {
  const double half = std::max(500.0, km * 500.0);
  exportBox.minX = cx - half;
  exportBox.maxX = cx + half;
  exportBox.minZ = cz - half;
  exportBox.maxZ = cz + half;
  exportBox.normalize();
  if (!offlineNameEdited && host.exportSource) {
    offlineOpt.name = suggestOfflineAreaName(host.exportSource(), exportBox);
    renderExportCard();
  } else {
    updateExportCard();
  }
  redraw();
}

void BigMap::fitExportToView() {
  if (!canvas) {
    setExportPresetKm(4.0);
    return;
  }
  const dom::Rect r = canvas.el().getBoundingClientRect();
  const double w = std::max(240.0, r.width);
  const double h = std::max(240.0, r.height);
  const double s = std::max(1e-4, activeEffScale());
  // Frame 76% of the currently visible viewport (just like Google Maps Offline Maps)
  const double halfW = std::clamp((w * 0.38) / s, 300.0, 20000.0);
  const double halfH = std::clamp((h * 0.38) / s, 300.0, 20000.0);
  exportBox.minX = cx - halfW;
  exportBox.maxX = cx + halfW;
  exportBox.minZ = cz - halfH;
  exportBox.maxZ = cz + halfH;
  exportBox.normalize();
  if (!offlineNameEdited && host.exportSource) {
    offlineOpt.name = suggestOfflineAreaName(host.exportSource(), exportBox);
    renderExportCard();
  } else {
    updateExportCard();
  }
  redraw();
}

int BigMap::hitExportHandle(double px, double py) const {
  if (!exportMode || exportTab != "download" || !canvas) return 0;
  const dom::Rect r = canvas.el().getBoundingClientRect();
  const double lx = px - r.left;
  const double ly = py - r.top;
  const std::array<std::pair<double, double>, 4> corners = {{
      worldToScreen(exportBox.minX, exportBox.minZ, r.width, r.height),
      worldToScreen(exportBox.maxX, exportBox.minZ, r.width, r.height),
      worldToScreen(exportBox.minX, exportBox.maxZ, r.width, r.height),
      worldToScreen(exportBox.maxX, exportBox.maxZ, r.width, r.height),
  }};
  const double hitR = 24.0;
  for (int i = 0; i < 4; i++) {
    if (std::hypot(lx - corners[static_cast<size_t>(i)].first, ly - corners[static_cast<size_t>(i)].second) <= hitR) {
      return i + 1;
    }
  }
  const auto [wx, wz] = screenToWorld(lx, ly, r.width, r.height);
  if (wx >= exportBox.minX && wx <= exportBox.maxX && wz >= exportBox.minZ && wz <= exportBox.maxZ) return 5;
  return 0;
}

Task<void> BigMap::refreshOfflineStorageQuota() {
  const std::shared_ptr<bool> guard = alive;
  std::optional<plat::StorageRoom> room = co_await storageEstimate();
  if (!*guard) co_return;
  offlineQuota = room;
  if (exportMode && exportCard && !exportCard.hidden()) {
    renderExportCard();
  }
}

void BigMap::renderExportCard() {
  if (!exportCard || !exportBodyEl || !host.exportSource) return;
  const std::string loc = localeOf(host.lang());
  const std::vector<SavedOfflineArea> saved = loadOfflineAreas();

  if (exportTabDlBtn) {
    exportTabDlBtn.toggleClass("on", exportTab == "download");
    exportTabDlBtn.setAttribute("aria-pressed", exportTab == "download" ? "true" : "false");
  }
  if (exportTabSavedBtn) {
    exportTabSavedBtn.textContent(t("mapExport.tabSaved", {{"n", static_cast<double>(saved.size())}}));
    exportTabSavedBtn.toggleClass("on", exportTab == "saved");
    exportTabSavedBtn.setAttribute("aria-pressed", exportTab == "saved" ? "true" : "false");
  }

  exportBodyEl.replaceChildren();
  exportStatsEl = El();
  exportBreakdownEl = El();
  exportWarnEl = El();
  exportProgWrapEl = El();
  exportProgFillEl = El();
  exportSaveBtn = El();
  exportDownloadBtn = El();
  exportCancelBtn = El();
  exportStatusEl = El();

  // Compact storage quota summary bar (used by offline areas + device free space)
  {
    const size_t offlineBytes = totalOfflineAreasBytes(saved);
    El qBox = el("div", "bm-offline-quota");
    std::string qTxt = t("mapExport.storageUsed", {{"used", formatBytes(static_cast<double>(offlineBytes), loc)}});
    if (offlineQuota && offlineQuota->quota > 0.0) {
      const double freeBytes = std::max(0.0, offlineQuota->quota - offlineQuota->usage);
      qTxt += " · " + t("mapExport.storageFree", {{"free", formatBytes(freeBytes, loc)}});
      const double pct = std::clamp(100.0 * offlineQuota->usage / std::max(1.0, offlineQuota->quota), 0.0, 100.0);
      El bar = el("div", "bm-export-prog sm");
      El fill = el("i");
      fill.style("width", toFixed(pct, 1) + "%");
      bar.append(fill);
      qBox.append(el("small", "", qTxt), bar);
    } else {
      qBox.append(el("small", "", qTxt));
    }
    exportBodyEl.append(qBox);
  }

  if (exportTab == "saved") {
    // Tab 2: Saved Offline Areas manager
    El visLbl = el("label", "bm-check");
    El visChk = el("input");
    visChk.type("checkbox");
    visChk.checked(showSavedOfflineOnMap);
    visChk.onchange([this, visChk] {
      showSavedOfflineOnMap = visChk.checked();
      redraw();
    });
    visLbl.append(visChk, el("span", "", t("mapExport.showSavedOnMap")));
    exportBodyEl.append(visLbl);

    if (saved.empty()) {
      exportBodyEl.append(el("small", "bm-offline-empty", t("mapExport.noSaved")));
      El goDl = el("button", "btn primary", "⬇ " + t("mapExport.tabDownload"));
      goDl.type("button");
      goDl.onclick([this] {
        exportTab = "download";
        renderExportCard();
        redraw();
      });
      exportBodyEl.append(goDl);
    } else {
      const std::string activePack = host.activeOfflinePackId ? host.activeOfflinePackId() : std::string();
      El listEl = el("div", "bm-offline-list");
      for (const SavedOfflineArea& area : saved) {
        const bool isActive = !area.packId.empty() && area.packId == activePack;
        const bool isBusy = exporting && offlineBusyAreaId == area.id;
        El card = el("div", isActive ? "bm-offline-item active" : "bm-offline-item");
        El head = el("div", "bm-offline-item-head");
        head.append(el("b", "", area.name.empty() ? area.mapName : area.name));
        if (isActive) {
          head.append(el("span", "bm-badge", "✓ " + t("mapExport.activeBadge")));
        }
        card.append(head);

        std::string meta = toFixed(area.areaKm2, 1) + " km² · " +
                           formatBytes(static_cast<double>(area.totalBytes), loc);
        if (area.updatedAtIso.size() >= 10) meta += " · " + area.updatedAtIso.substr(0, 10);
        card.append(el("small", "", meta));

        El badges = el("div", "bm-offline-badges");
        if (area.includeMapAndRouting) {
          badges.append(el("span", "bm-badge",
                           "🗺 " + t("mapExport.badgeMap", {{"n", static_cast<double>(area.mapTileCount)}})));
        }
        if (area.includeTransit) {
          badges.append(el("span", "bm-badge", "🚋 " + t("mapExport.badgeTransit")));
        }
        if (area.satTier > OFFLINE_SAT_OFF && area.satTileCount > 0) {
          badges.append(el("span", "bm-badge",
                           "🛰 " + t("mapExport.badgeSat", {{"n", static_cast<double>(area.satTileCount)}})));
        }
        card.append(badges);

        El acts = el("div", "bm-offline-acts");
        El viewBtn = el("button", "btn ghost chip", "👁 " + t("mapExport.viewArea"));
        viewBtn.type("button");
        viewBtn.onclick([this, b = area.bounds] {
          const std::vector<float> boxPts = {
              static_cast<float>(b.minX), static_cast<float>(b.minZ),
              static_cast<float>(b.maxX), static_cast<float>(b.minZ),
              static_cast<float>(b.maxX), static_cast<float>(b.maxZ),
              static_cast<float>(b.minX), static_cast<float>(b.maxZ),
          };
          showAll(boxPts);
          redraw();
        });
        acts.append(viewBtn);

        if (!area.packId.empty() && host.activateOfflinePack) {
          El useBtn = el("button", isActive ? "btn ghost chip" : "btn primary chip",
                         isActive ? t("mapExport.useOnline") : ("▶ " + t("mapExport.useOffline")));
          useBtn.type("button");
          useBtn.disabled(exporting);
          useBtn.onclick([this, pid = isActive ? std::string() : area.packId] {
            runOfflineActivatePack(pid).detach();
          });
          acts.append(useBtn);
        }

        El updBtn = el("button", "btn ghost chip", isBusy ? "…" : ("↻ " + t("mapExport.updateArea")));
        updBtn.type("button");
        updBtn.disabled(exporting);
        updBtn.onclick([this, area] {
          exportBox = area.bounds;
          offlineOpt.name = area.name;
          offlineOpt.includeMapAndRouting = area.includeMapAndRouting;
          offlineOpt.includeTransit = area.includeTransit;
          offlineOpt.satTier = area.satTier;
          offlineNameEdited = true;
          runOfflineSaveArea(area.id).detach();
        });
        acts.append(updBtn);

        if (!area.packId.empty()) {
          El tarBtn = el("button", "btn ghost chip", "📦 .tar");
          tarBtn.type("button");
          tarBtn.disabled(exporting);
          tarBtn.onclick([this, area] { runOfflineExportSavedTar(area).detach(); });
          acts.append(tarBtn);
        }

        El delBtn = el("button", "btn ghost chip bm-offline-del", "🗑");
        delBtn.type("button");
        delBtn.title(t("mapExport.deleteArea"));
        delBtn.setAttribute("aria-label", t("mapExport.deleteArea"));
        delBtn.disabled(exporting);
        delBtn.onclick([this, id = area.id] { runOfflineDeleteArea(id).detach(); });
        acts.append(delBtn);

        card.append(acts);
        listEl.append(card);
      }
      exportBodyEl.append(listEl);
    }

    exportProgWrapEl = el("div", "bm-export-prog");
    exportProgFillEl = el("i");
    exportProgWrapEl.append(exportProgFillEl);
    exportProgWrapEl.hidden(!exporting);

    exportStatusEl = el("small", "bm-export-status", offlineStatusText);
    exportStatusEl.hidden(offlineStatusText.empty());
    exportBodyEl.append(exportProgWrapEl, exportStatusEl);
    return;
  }

  // Tab 1: Download new Offline Map Area
  exportBodyEl.append(el("small", "", t("mapExport.hint")));

  // Editable area name input
  {
    El nameRow = el("label", "bm-export-name");
    nameRow.append(el("span", "", t("mapExport.areaName")));
    El nameIn = el("input");
    nameIn.type("text");
    nameIn.set("maxlength", "64");
    nameIn.value(offlineOpt.name);
    nameIn.placeholder(t("mapExport.areaNamePlaceholder"));
    nameIn.oninput([this, nameIn] {
      offlineOpt.name = nameIn.value();
      offlineNameEdited = !offlineOpt.name.empty();
    });
    nameRow.append(nameIn);
    exportBodyEl.append(nameRow);
  }

  // Size presets + Fit current map view
  {
    El exPresets = el("div", "bm-export-presets");
    for (const double km : {2.0, 4.0, 8.0, 15.0}) {
      const std::string lbl = std::to_string(static_cast<int>(km)) + "×" + std::to_string(static_cast<int>(km)) + " km";
      El pb = el("button", "btn ghost chip", lbl);
      pb.type("button");
      pb.disabled(exporting);
      pb.onclick([this, km] { setExportPresetKm(km); });
      exPresets.append(pb);
    }
    El fitBtn = el("button", "btn ghost chip bm-export-fit-btn", "⛶ " + t("mapExport.fitView"));
    fitBtn.type("button");
    fitBtn.disabled(exporting);
    fitBtn.onclick([this] { fitExportToView(); });
    El adjBtn = el("button", "btn ghost chip bm-export-adjust-btn", "🗺 " + t("mapExport.adjustOnMap"));
    adjBtn.type("button");
    adjBtn.disabled(exporting);
    adjBtn.onclick([this] { setExportCollapsed(true); });
    exPresets.append(fitBtn, adjBtn);
    exportBodyEl.append(exPresets);
  }

  // Selectable content layers (3D Map & Routing, Transit, Satellite detail tier)
  {
    El layerSec = el("div", "bm-export-layers");
    El mapLbl = el("label", "bm-check");
    El mapChk = el("input");
    mapChk.type("checkbox");
    mapChk.checked(offlineOpt.includeMapAndRouting);
    mapChk.disabled(exporting);
    mapChk.onchange([this, mapChk] {
      offlineOpt.includeMapAndRouting = mapChk.checked();
      if (!offlineOpt.includeMapAndRouting) offlineOpt.includeTransit = false;
      renderExportCard();
    });
    mapLbl.append(mapChk, el("span", "", "🗺 " + t("mapExport.layerMap")));

    El trLbl = el("label", "bm-check");
    El trChk = el("input");
    trChk.type("checkbox");
    trChk.checked(offlineOpt.includeTransit && offlineOpt.includeMapAndRouting);
    trChk.disabled(exporting || !offlineOpt.includeMapAndRouting);
    trChk.onchange([this, trChk] {
      offlineOpt.includeTransit = trChk.checked();
      updateExportCard();
    });
    trLbl.append(trChk, el("span", "", "🚋 " + t("mapExport.layerTransit")));
    layerSec.append(mapLbl, trLbl);

    El satRow = el("div", "bm-export-sat-row");
    satRow.append(el("span", "", "🛰 " + t("mapExport.layerSatellite")));
    const std::array<std::pair<int, const char*>, 4> TIERS = {{
        {OFFLINE_SAT_OFF, "mapExport.satOff"},
        {OFFLINE_SAT_STANDARD, "mapExport.satStandard"},
        {OFFLINE_SAT_DETAILED, "mapExport.satDetailed"},
        {OFFLINE_SAT_HD, "mapExport.satHd"},
    }};
    for (const auto& [tierVal, tierKey] : TIERS) {
      El ch = el("button", offlineOpt.satTier == tierVal ? "btn ghost chip on" : "btn ghost chip", t(tierKey));
      ch.type("button");
      ch.disabled(exporting);
      ch.setAttribute("aria-pressed", offlineOpt.satTier == tierVal ? "true" : "false");
      ch.onclick([this, tierVal] {
        offlineOpt.satTier = tierVal;
        renderExportCard();
      });
      satRow.append(ch);
    }
    layerSec.append(satRow);
    exportBodyEl.append(layerSec);
  }

  exportStatsEl = el("div", "bm-export-stats");
  exportBreakdownEl = el("small", "bm-export-breakdown");
  exportWarnEl = el("div", "bm-export-warn");
  exportWarnEl.hidden(true);

  exportProgWrapEl = el("div", "bm-export-prog");
  exportProgFillEl = el("i");
  exportProgWrapEl.append(exportProgFillEl);
  exportProgWrapEl.hidden(!exporting);

  El exActs = el("div", "bm-export-acts");
  exportSaveBtn = el("button", "btn primary bm-export-save-btn", "⬇ " + t("mapExport.saveDevice"));
  exportSaveBtn.type("button");
  exportSaveBtn.onclick([this] { runOfflineSaveArea("").detach(); });

  exportDownloadBtn = el("button", "btn ghost bm-export-tar-btn", "📦 " + t("mapExport.download"));
  exportDownloadBtn.type("button");
  exportDownloadBtn.onclick([this] { runOfflineExport().detach(); });

  exportCancelBtn = el("button", "btn ghost", t("mapExport.cancel"));
  exportCancelBtn.type("button");
  exportCancelBtn.hidden(!exporting);
  exportCancelBtn.onclick([this] {
    if (exportCancel) *exportCancel = true;
  });
  exActs.append(exportSaveBtn, exportDownloadBtn, exportCancelBtn);

  exportStatusEl = el("small", "bm-export-status", offlineStatusText);
  exportStatusEl.hidden(offlineStatusText.empty());
  exportBodyEl.append(exportStatsEl, exportBreakdownEl, exportWarnEl, exportProgWrapEl, exActs, exportStatusEl);

  updateExportCard();
}

void BigMap::updateExportCard() {
  if (!exportCard || !host.exportSource || exportTab != "download") return;
  const RegionExportSource src = host.exportSource();
  offlineOpt.bounds = exportBox;
  const OfflineAreaEstimate est = estimateOfflineArea(src, offlineOpt);
  const std::string loc = localeOf(host.lang());
  const std::string km2Str = toFixed(est.areaKm2, 1);
  const std::string sizeStr = formatBytes(static_cast<double>(est.totalBytes), loc);
  if (exportStatsEl) {
    exportStatsEl.textContent(t("mapExport.stats", {
        {"km2", km2Str},
        {"tiles", static_cast<double>(est.mapTileCount)},
        {"size", sizeStr},
    }));
  }
  if (exportBreakdownEl) {
    std::vector<std::string> parts;
    if (offlineOpt.includeMapAndRouting && est.mapBytes > 0) {
      parts.push_back("🗺 " + formatBytes(static_cast<double>(est.mapBytes), loc));
    }
    if (offlineOpt.includeTransit && est.transitBytes > 0) {
      parts.push_back("🚋 " + formatBytes(static_cast<double>(est.transitBytes), loc));
    }
    if (offlineOpt.satTier > OFFLINE_SAT_OFF && est.satTileCount > 0) {
      parts.push_back("🛰 " + formatBytes(static_cast<double>(est.satBytes), loc) +
                      " (" + std::to_string(est.satTileCount) + ")");
    }
    std::string joined;
    for (size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) joined += " · ";
      joined += parts[i];
    }
    exportBreakdownEl.textContent(joined);
    exportBreakdownEl.hidden(joined.empty());
  }
  if (exportWarnEl) {
    if (est.empty) {
      exportWarnEl.textContent(t("mapExport.empty"));
      exportWarnEl.hidden(false);
    } else if (est.exceedsLimit) {
      exportWarnEl.textContent(t("mapExport.tooBig"));
      exportWarnEl.hidden(false);
    } else {
      exportWarnEl.hidden(true);
    }
  }
  if (exportSaveBtn) {
    exportSaveBtn.disabled(exporting || !est.ok());
  }
  if (exportDownloadBtn) {
    const bool tarOk = offlineOpt.includeMapAndRouting && est.mapEst.ok();
    exportDownloadBtn.disabled(exporting || !tarOk);
  }
  if (exportMiniBarEl) {
    exportMiniBarEl.replaceChildren();
    char dimBuf[64];
    std::snprintf(dimBuf, sizeof dimBuf, "%.1f×%.1f km", exportBox.widthM() / 1000.0, exportBox.heightM() / 1000.0);
    const std::string nm = !offlineOpt.name.empty() ? offlineOpt.name : t("mapExport.title");
    exportMiniBarEl.append(el("span", "bm-export-mini-info", nm + " · " + dimBuf + " · " + sizeStr));
    El expBtn = el("button", "btn ghost chip bm-export-expand-btn", "▴ " + t("mapExport.expandPanel"));
    expBtn.type("button");
    expBtn.onclick([this] { setExportCollapsed(false); });
    El svBtn = el("button", "btn primary chip", "⬇ " + t("mapExport.saveDevice"));
    svBtn.type("button");
    svBtn.disabled(exporting || !est.ok());
    svBtn.onclick([this] {
      setExportCollapsed(false);
      runOfflineSaveArea("").detach();
    });
    exportMiniBarEl.append(expBtn, svBtn);
  }
}

void BigMap::drawSavedOfflineAreas(const Ctx2D& g, double W, double H, double s) {
  const std::vector<SavedOfflineArea> saved = loadOfflineAreas();
  if (saved.empty()) return;
  const std::string loc = localeOf(host.lang());
  g.save();
  for (const SavedOfflineArea& area : saved) {
    const auto [x0, y0] = worldToScreen(area.bounds.minX, area.bounds.minZ, W, H);
    const auto [x1, y1] = worldToScreen(area.bounds.maxX, area.bounds.maxZ, W, H);
    const double lx = std::min(x0, x1);
    const double rx = std::max(x0, x1);
    const double ty = std::min(y0, y1);
    const double by = std::max(y0, y1);
    if (rx < -40.0 || lx > W + 40.0 || by < -40.0 || ty > H + 40.0) continue;
    const double rw = std::max(4.0, rx - lx);
    const double rh = std::max(4.0, by - ty);

    g.fillStyle("rgba(46, 230, 107, 0.10)");
    g.fillRect(lx, ty, rw, rh);
    g.strokeStyle("rgba(46, 230, 107, 0.82)");
    g.lineWidth(2.0);
    g.setLineDash({6, 4});
    g.strokeRect(lx, ty, rw, rh);
    g.setLineDash({});

    if (rw >= 48.0) {
      const std::string lbl = "✓ " + (area.name.empty() ? area.mapName : area.name) + " · " +
                              formatBytes(static_cast<double>(area.totalBytes), loc);
      const double mx = 0.5 * (lx + rx);
      const double ly = std::clamp(ty + 14.0, 18.0, H - 18.0);
      g.font("700 11px system-ui, sans-serif");
      g.textAlign("center");
      g.textBaseline("middle");
      g.lineWidth(3.0);
      g.strokeStyle("rgba(8, 16, 26, 0.90)");
      g.strokeText(lbl, mx, ly);
      g.fillStyle("#9bf5b7");
      g.fillText(lbl, mx, ly);
    }
  }
  (void)s;
  g.restore();
}

void BigMap::drawExportBox(const Ctx2D& g, double W, double H, double /*s*/) {
  const auto p00 = worldToScreen(exportBox.minX, exportBox.minZ, W, H);
  const auto p10 = worldToScreen(exportBox.maxX, exportBox.minZ, W, H);
  const auto p11 = worldToScreen(exportBox.maxX, exportBox.maxZ, W, H);
  const auto p01 = worldToScreen(exportBox.minX, exportBox.maxZ, W, H);

  g.save();
  g.beginPath();
  g.moveTo(p00.first, p00.second);
  g.lineTo(p10.first, p10.second);
  g.lineTo(p11.first, p11.second);
  g.lineTo(p01.first, p01.second);
  g.closePath();
  g.fillStyle("rgba(56, 182, 255, 0.16)");
  g.fill();
  g.strokeStyle("#38b6ff");
  g.lineWidth(2.5);
  g.setLineDash({9, 5});
  g.stroke();
  g.setLineDash({});

  // 4 draggable corner handles (always crisp upright squares)
  const double hs = 13.0;
  const std::array<std::pair<double, double>, 4> corners = {{p00, p10, p01, p11}};
  for (const auto& [hx, hy] : corners) {
    g.fillStyle("#ffffff");
    g.strokeStyle("#0a1929");
    g.lineWidth(2);
    g.fillRect(hx - hs * 0.5, hy - hs * 0.5, hs, hs);
    g.strokeRect(hx - hs * 0.5, hy - hs * 0.5, hs, hs);
  }

  // Crisp dimension pill at the top center of the selection box
  char dimBuf[64];
  std::snprintf(dimBuf, sizeof dimBuf, "%.1f × %.1f km", exportBox.widthM() / 1000.0, exportBox.heightM() / 1000.0);
  const double mx = 0.25 * (p00.first + p10.first + p11.first + p01.first);
  const double minY = std::min({p00.second, p10.second, p11.second, p01.second});
  const double ty = std::max(24.0, minY - 12.0);
  g.font("700 12px system-ui, sans-serif");
  g.textAlign("center");
  g.textBaseline("middle");
  g.lineWidth(3.5);
  g.strokeStyle("rgba(8, 16, 26, 0.90)");
  g.strokeText(dimBuf, mx, ty);
  g.fillStyle("#e8f6ff");
  g.fillText(dimBuf, mx, ty);
  g.restore();
}

Task<void> BigMap::runOfflineSaveArea(std::string replaceAreaId) {
  if (exporting || !host.exportSource) co_return;
  const std::shared_ptr<bool> guard = alive;
  exporting = true;
  offlineBusyAreaId = replaceAreaId;
  exportCancel = std::make_shared<bool>(false);
  const std::shared_ptr<bool> cancelFlag = exportCancel;
  const std::string loc = localeOf(host.lang());

  offlineStatusText = t("mapExport.savingStage", {
      {"pct", 0.0},
      {"size", "0 B"},
  });
  renderExportCard();

  const RegionExportSource src = host.exportSource();
  OfflineAreaOptions opt = offlineOpt;
  opt.bounds = exportBox;

  const OfflineAreaSaveResult res = co_await downloadAndSaveOfflineArea(
      src, opt,
      [this, guard, loc](const std::string& stage, size_t done, size_t total, size_t bytes) {
        if (!*guard) return;
        const double pct = std::clamp(100.0 * static_cast<double>(done) / static_cast<double>(std::max<size_t>(1, total)), 0.0, 100.0);
        if (exportProgWrapEl) exportProgWrapEl.hidden(false);
        if (exportProgFillEl) exportProgFillEl.style("width", toFixed(pct, 1) + "%");
        const std::string key = (stage == "sat") ? "mapExport.savingSat" : "mapExport.savingStage";
        offlineStatusText = t(key, {
            {"pct", std::round(pct)},
            {"size", formatBytes(static_cast<double>(bytes), loc)},
        });
        if (exportStatusEl) {
          exportStatusEl.hidden(false);
          exportStatusEl.textContent(offlineStatusText);
        }
      },
      cancelFlag, replaceAreaId);

  if (!*guard) co_return;
  exporting = false;
  offlineBusyAreaId.clear();
  exportCancel.reset();

  if (res.cancelled) {
    offlineStatusText = t("mapExport.cancelled");
  } else if (!res.ok) {
    offlineStatusText = t("mapExport.failed", {{"detail", res.error}});
  } else {
    offlineStatusText = t("mapExport.savedOk", {
        {"name", res.area.name},
        {"size", formatBytes(static_cast<double>(res.area.totalBytes), loc)},
    });
    if (photos) photos->clearFailed();
    exportTab = "saved";
    refreshOfflineStorageQuota().detach();
  }
  renderExportCard();
  redraw();
}

Task<void> BigMap::runOfflineExport() {
  if (exporting || !host.exportSource) co_return;
  const std::shared_ptr<bool> guard = alive;
  exporting = true;
  exportCancel = std::make_shared<bool>(false);
  const std::shared_ptr<bool> cancelFlag = exportCancel;
  const std::string loc = localeOf(host.lang());

  offlineStatusText = t("mapExport.packing", {{"done", 0.0}, {"total", 1.0}, {"size", "0 B"}});
  renderExportCard();

  const RegionExportSource src = host.exportSource();
  RegionExportSpec spec;
  spec.bounds = exportBox;
  spec.label = offlineOpt.name;
  spec.maxTiles = offlineOpt.maxMapTiles;
  spec.maxBytes = offlineOpt.maxTotalBytes;
  spec.includeChunks = true;
  spec.includeExtras = offlineOpt.includeTransit;
  RegionExportStats stats;

  Bytes archive = co_await exportMapRegionTar(
      src, spec,
      [this, guard, loc](size_t done, size_t total, size_t bytes) {
        if (!*guard) return;
        const double pct = std::clamp(100.0 * static_cast<double>(done) / static_cast<double>(std::max<size_t>(1, total)), 0.0, 100.0);
        if (exportProgWrapEl) exportProgWrapEl.hidden(false);
        if (exportProgFillEl) exportProgFillEl.style("width", toFixed(pct, 1) + "%");
        offlineStatusText = t("mapExport.packing", {
            {"done", static_cast<double>(done)},
            {"total", static_cast<double>(std::max<size_t>(1, total))},
            {"size", formatBytes(static_cast<double>(bytes), loc)},
        });
        if (exportStatusEl) {
          exportStatusEl.hidden(false);
          exportStatusEl.textContent(offlineStatusText);
        }
      },
      cancelFlag, &stats);

  if (!*guard) co_return;
  exporting = false;
  exportCancel.reset();

  if (stats.cancelled) {
    offlineStatusText = t("mapExport.cancelled");
  } else if (archive.empty()) {
    offlineStatusText = t("mapExport.failed", {{"detail", stats.error}});
  } else {
    const bool saved = plat::saveFile(stats.filename, "application/x-tar", archive);
    if (saved) {
      offlineStatusText = t("mapExport.done", {
          {"tiles", static_cast<double>(stats.tilesWritten)},
          {"size", formatBytes(static_cast<double>(archive.size()), loc)},
      });
    } else {
      offlineStatusText = t("mapExport.failed", {{"detail", "download blocked"}});
    }
  }
  renderExportCard();
}

Task<void> BigMap::runOfflineExportSavedTar(SavedOfflineArea area) {
  if (exporting) co_return;
  const std::shared_ptr<bool> guard = alive;
  exporting = true;
  offlineBusyAreaId = area.id;
  const std::string loc = localeOf(host.lang());
  renderExportCard();

  Bytes archive = co_await exportSavedOfflineAreaTar(area);
  if (!*guard) co_return;
  exporting = false;
  offlineBusyAreaId.clear();

  if (archive.empty()) {
    offlineStatusText = t("mapExport.failed", {{"detail", "pack missing"}});
  } else {
    const std::string fname = exportTarFilename(area.mapName, area.name);
    const bool saved = plat::saveFile(fname, "application/x-tar", archive);
    offlineStatusText = saved
                            ? t("mapExport.done", {
                                  {"tiles", static_cast<double>(area.mapTileCount)},
                                  {"size", formatBytes(static_cast<double>(archive.size()), loc)},
                              })
                            : t("mapExport.failed", {{"detail", "download blocked"}});
  }
  renderExportCard();
}

Task<void> BigMap::runOfflineDeleteArea(std::string areaId) {
  if (exporting) co_return;
  const std::shared_ptr<bool> guard = alive;
  exporting = true;
  offlineBusyAreaId = areaId;
  renderExportCard();

  const std::vector<SavedOfflineArea> before = loadOfflineAreas();
  std::string removedPackId;
  for (const SavedOfflineArea& a : before) {
    if (a.id == areaId) {
      removedPackId = a.packId;
      break;
    }
  }
  const bool ok = co_await deleteOfflineArea(areaId);
  if (!*guard) co_return;
  if (ok && !removedPackId.empty() && host.activeOfflinePackId && host.activateOfflinePack &&
      host.activeOfflinePackId() == removedPackId) {
    co_await host.activateOfflinePack("");
    if (!*guard) co_return;
  }
  exporting = false;
  offlineBusyAreaId.clear();
  offlineStatusText = ok ? t("mapExport.deletedOk") : "";
  refreshOfflineStorageQuota().detach();
  renderExportCard();
  redraw();
}

Task<void> BigMap::runOfflineActivatePack(std::string packId) {
  if (exporting || !host.activateOfflinePack) co_return;
  const std::shared_ptr<bool> guard = alive;
  exporting = true;
  renderExportCard();

  const bool ok = co_await host.activateOfflinePack(packId);
  if (!*guard) co_return;
  exporting = false;
  if (ok) {
    offlineStatusText = packId.empty() ? t("mapExport.onlineNow") : t("mapExport.offlineNow");
  } else {
    offlineStatusText = t("mapExport.failed", {{"detail", "offline pack unavailable"}});
  }
  renderExportCard();
  redraw();
}

}  // namespace fs
