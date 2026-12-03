// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.2 (not in 1.7.7 – issue #1, item 3): map problems reported from the
 * picture – the game's side.  The pause menu's "Report a map problem" shows
 * the list (ui/mapreport.h mapReportList); "Mark a spot" goes back to the
 * drive with taps marking a spot (MapReportPick); the spot tapped pauses the
 * game and asks what is wrong there (mapReportForm); the report is kept
 * (game/mapreports.h) and sent where a server is set (Settings.server).
 */
#include <memory>
#include <string>

#include "core/js.h"
#include "game/game.h"
#include "game/mapreports.h"
#include "game/releases.h"
#include "game/settings.h"
#include "geo/utm.h"
#include "i18n/index.h"
#include "render/tiles.h"
#include "ui/hud.h"
#include "ui/mapreport.h"

namespace fs {

void Game::showMapReports() {
  const MapReportT t = [this](const std::string& k, const TrParams& v) { return tr(k, settings.lang, v); };
  if (!mapReports) {
    mapReports = std::make_shared<MapReports>();
    // (the list drawn again when one is deleted or sent while it is shown)
    mapReports->onChange = [this] {
      if (mapReportShown && mapReportShown.isConnected()) showMapReports();
    };
    // (what was kept from an earlier time and not sent yet goes now, where a server is set)
    if (mapReports->pending() > 0) sendMapReportsNow();
  }
  if (!mapReportPick) {
    MapReportPickHost host;
    host.canvas = app.canvas;
    host.camera = app.camera;
    host.ui = ui;
    host.world = [this]() -> Object3D* { return app.tiles ? app.tiles->group.get() : nullptr; };
    host.heightAt = [this](double x, double z) { return app.tiles ? app.tiles->heightAt(x, z) : JS_NAN; };
    host.t = t;
    host.picked = [this](const MapSpot& spot) { mapReportPicked(spot); };
    mapReportPick = std::make_unique<MapReportPick>(std::move(host));
  }
  mapReportPick->stop();
  MapReportListHost h;
  h.t = t;
  h.locale = localeOf(settings.lang);
  h.reports = mapReports;
  h.server = settings.server;
  h.message = mapReportMessage;
  h.pick = [this] {
    mapReportMessage.clear();
    resume();
    mapReportPick->start();
  };
  h.send = [this] { sendMapReportsNow(); };
  h.setServer = [this](const std::string& server) {
    settings.server = server;
    saveSettings(settings);
    mapReportMessage.clear();
    if (mapReports) mapReports->askedServer.clear();
    sendMapReportsNow();
    showMapReports();
  };
  h.back = [this] {
    mapReportMessage.clear();
    mapReportShown = dom::El();
    hud->showPause();
  };
  const dom::El node = mapReportList(h);
  mapReportShown = node;
  hud->showPanel(node);
}

void Game::mapReportPicked(const MapSpot& spot) {
  // (a tap that came as the drive ended)
  if (state != "drive") return;
  pause();
  const auto [lat, lon] = worldToLatLon(spot.x, spot.z);
  const MapReportT t = [this](const std::string& k, const TrParams& v) { return tr(k, settings.lang, v); };
  const dom::El form = mapReportForm(
      spot, lat, lon, t,
      [this, spot, lat, lon](const std::string& category, const std::string& note) {
        MapReport r;
        r.x = spot.x;
        r.y = spot.y;
        r.z = spot.z;
        r.lat = lat;
        r.lon = lon;
        r.hit = spot.hit;
        r.region = app.regionId;
        r.category = category;
        r.note = note;
        r.version = VERSION;
        mapReports->add(std::move(r));
        mapReportMessage.clear();
        showMapReports();
        sendMapReportsNow();
      },
      [this] { showMapReports(); });
  mapReportShown = dom::El();
  hud->showPanel(form);
}

void Game::sendMapReportsNow() {
  if (!mapReports || mapReportServer(settings.server).empty() || mapReports->sending) return;
  [](Game* self, std::shared_ptr<MapReports> reports, std::string server) -> Task<void> {
    const MapReportSend s = co_await sendMapReports(reports, server);
    const std::string lang = self->settings.lang;
    self->mapReportMessage = s.unsupported ? tr("mapReport.unsupported", lang)
                             : s.failed    ? tr("mapReport.failed", lang)
                             : s.sent      ? tr("mapReport.sentNow", lang, {{"n", s.sent}})
                                           : "";
    if (self->mapReportShown && self->mapReportShown.isConnected()) self->showMapReports();
  }(this, mapReports, settings.server)
      .detach();
}

}  // namespace fs
