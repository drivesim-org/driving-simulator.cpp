// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Live 3D license plate editing wired into Game: click the front/rear plate of
 * the vehicle in the menu 3D showcase or while driving/walking/free-cam to open
 * the plate editor modal; settings/plate changes refresh all vehicle roots.
 */
#include <cmath>

#include "audio/audio.h"
#include "game/game.h"
#include "game/spawncar.h"
#include "i18n/index.h"
#include "input/input.h"
#include "render/car.h"
#include "render/plate_editor.h"
#include "render/props.h"
#include "ui/bigmap.h"
#include "ui/crashinspector.h"
#include "ui/healthpanel.h"
#include "ui/hud.h"
#include "ui/mapreport.h"
#include "ui/plateclick.h"
#include "ui/plateeditor.h"
#include "ui/worldtap.h"

namespace fs {

bool Game::plateEditorOpen() const { return plateEditor && plateEditor->isOpen(); }

Object3D* Game::plateTargetRoot() {
  if (state == "menu") {
    if (previewRoot_ && previewRoot_->visible) return previewRoot_;
    return nullptr;
  }
  if (state == "drive") {
    if (PlayerCar* pc = playerCar(); pc && pc->root && pc->root->visible) return pc->root.get();
  }
  return nullptr;
}

void Game::refreshPlateRoots(bool force) {
  plate::setLicensePlate(settings.licensePlate);
  if (previewRoot_) plate::refreshPlateMeshes(*previewRoot_, force);
  if (car.root) plate::refreshPlateMeshes(*car.root, force);
  for (const auto& [key, model] : models) {
    if (model && model->root) plate::refreshPlateMeshes(*model->root, force);
  }
}

void Game::initPlateUi() {
  plateEditor = std::make_unique<PlateEditorModal>(ui, settings, [this] { return settings.lang; });
  plateEditor->onApplied = [this](const std::string& next) {
    settings.licensePlate = next;
    refreshPlateRoots(true);
    if (audio) audio->click("tick");
  };
  plateEditor->onClosed = [this] { onPlateEditorClosed(); };

  PlateClickHost host;
  host.canvas = app.canvas;
  host.camera = app.camera;
  host.root = [this]() -> Object3D* { return plateTargetRoot(); };
  host.allowed = [this]() -> bool {
    if (plateEditorOpen()) return false;
    if (healthPanel && healthPanel->isOpen()) return false;
    if (crashInspectorPanel && crashInspectorPanel->isOpen()) return false;
    if (bigMap && bigMap->isOpen()) return false;
    if (mapReportPick && mapReportPick->active()) return false;
    if (spawnCars && spawnCars->picking) return false;
    if (state == "menu") return previewRoot_ != nullptr;
    if (state == "drive") {
      if (hud && (hud->menuOpen() || hud->layout.arranging())) return false;
      return playerCar() != nullptr;
    }
    return false;
  };
  host.tapped = [this](double, double, const plate::PlateHit& hit) { openPlateEditor(hit.rear); };
  host.hovered = [this](bool onPlate) {
    if (app.canvas) app.canvas.style("cursor", onPlate ? "pointer" : "");
    const dom::El swipe = dom::querySelector(".st-swipe");
    if (swipe) swipe.style("cursor", onPlate ? "pointer" : "");
  };
  plateClick = std::make_unique<PlateClickPicker>(std::move(host));
}

void Game::openPlateEditor(bool rear) {
  (void)rear;
  if (!plateEditor || plateEditor->isOpen()) return;
  if (state != "drive" && state != "menu") return;
  if (!plateTargetRoot()) return;
  plateEditorPrevInputEnabled_ = input ? input->enabled : true;
  if (input) {
    input->enabled = false;
    input->clearHeld();
    input->setFreeMouseLook(settings.freeMouseLook, false);
  }
  keys.clear();
  if (worldTap) worldTap->hide();
  if (plateClick) plateClick->hideHover();
  plateEditor->open(settings.licensePlate);
}

void Game::onPlateEditorClosed() {
  keys.clear();
  if (input) {
    input->clearHeld();
    if (state == "drive") input->enabled = plateEditorPrevInputEnabled_;
    else if (state == "menu") input->enabled = false;
  }
  if (app.canvas) app.canvas.focus();
}

void Game::cancelPlateEditor() {
  if (plateEditor && plateEditor->isOpen()) plateEditor->cancel();
}

void Game::closeTreeHeightPopup() {
  if (treeHeightBox_) {
    treeHeightBox_.remove();
    treeHeightBox_ = dom::El();
  }
}

void Game::openTreeHeightPopup() {
  if (state != "drive" || !props || !ui) return;
  closeTreeHeightPopup();
  const std::string& lang = settings.lang;
  dom::El box = dom::el("div", "tree-height-pill");
  dom::El title = dom::el("b", "thp-title", "🌲 " + tr("treeHeight.title", lang));
  dom::El pctEl = dom::el("span", "thp-val", std::to_string(static_cast<int>(std::lround(settings.treeHeightScale * 100.0))) + "%");

  dom::El slider = dom::el("input", "thp-range");
  slider.type("range");
  slider.set("min", "25");
  slider.set("max", "250");
  slider.set("step", "5");
  slider.value(std::to_string(static_cast<int>(std::lround(settings.treeHeightScale * 100.0))));

  auto applyScale = [this, pctEl, slider](double next) {
    const double clamped = std::clamp(std::round(next * 20.0) / 20.0, 0.25, 2.5);
    settings.treeHeightScale = clamped;
    const int pct = static_cast<int>(std::lround(clamped * 100.0));
    pctEl.textContent(std::to_string(pct) + "%");
    slider.value(std::to_string(pct));
    if (props) props->setTreeHeightScale(clamped);
    saveSettings(settings);
  };

  slider.on("input", [slider, applyScale](dom::Event&) {
    const double pct = std::atof(slider.value().c_str());
    if (pct >= 20.0 && pct <= 260.0) applyScale(pct * 0.01);
  });

  dom::El minusBtn = dom::el("button", "btn ghost thp-btn", "−");
  minusBtn.type("button");
  minusBtn.onclick([this, applyScale] { applyScale(settings.treeHeightScale - 0.15); });

  dom::El plusBtn = dom::el("button", "btn ghost thp-btn", "+");
  plusBtn.type("button");
  plusBtn.onclick([this, applyScale] { applyScale(settings.treeHeightScale + 0.15); });

  dom::El resetBtn = dom::el("button", "btn ghost thp-btn", "100%");
  resetBtn.type("button");
  resetBtn.onclick([applyScale] { applyScale(1.0); });

  dom::El transBtn = dom::el("button", settings.transparentTrees ? "btn thp-btn on" : "btn ghost thp-btn", "👁");
  transBtn.type("button");
  transBtn.title(tr("transparentTrees", lang));
  transBtn.setAttribute("aria-label", tr("transparentTrees", lang));
  transBtn.onclick([this, transBtn] {
    settings.transparentTrees = !settings.transparentTrees;
    transBtn.toggleClass("on", settings.transparentTrees);
    transBtn.toggleClass("ghost", !settings.transparentTrees);
    if (props) props->setTreeTransparency(settings.transparentTrees);
    saveSettings(settings);
  });

  dom::El closeBtn = dom::el("button", "btn ghost thp-btn", "✕");
  closeBtn.type("button");
  closeBtn.setAttribute("aria-label", tr("realityClose", lang));
  closeBtn.onclick([this] { closeTreeHeightPopup(); });

  dom::El topRow = dom::el("div", "thp-row");
  topRow.append(title, pctEl, transBtn, resetBtn, closeBtn);
  dom::El ctrlRow = dom::el("div", "thp-row");
  ctrlRow.append(minusBtn, slider, plusBtn);
  box.append(topRow, ctrlRow);
  ui.append(box);
  treeHeightBox_ = box;
  if (audio) audio->click("tick");
}

}  // namespace fs
