// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/hud.ts @ v1.7.7
/** The Hud's pages: the main menu, what's new, about, the pause menu, the result, the log of faults. */
#include <algorithm>
#include <cmath>
#include <cstdio>

#include "sim/vehicle/carmodels.h"
#include "core/date.h"
#include "core/js.h"
#include "core/version.h"
#include "game/lessonextra.h"
#include "game/nav.h"
#include "game/releases.h"
#include "i18n/lessonwords.h"
#include "i18n/violations.h"
#include "platform/intl.h"
#include "platform/plat.h"
#include "ui/newmap.h"  // 2.5 (lane nm)
#include "ui/addresspicker.h"
#include "ui/blog.h"
#include "ui/closex.h"
#include "ui/hud.h"
#include "ui/hud_parts.h"
#include "ui/learn.h"
#include "ui/stage.h"

namespace fs {

using dom::El;
using dom::el;
using hudParts::html;
using hudParts::run;

namespace {

/** `String(i)` of a place in a list */
std::string indexText(size_t i) { return std::to_string(i); }

/** `list[Number(text)]`: the place a select's value names (-1: none) */
int indexOf(const std::string& text, size_t size) {
  const double i = jsNumber(text);
  if (!(i >= 0) || i >= static_cast<double>(size) || i != std::floor(i)) return -1;
  return static_cast<int>(i);
}

/** what the main menu's rows choose between them */
struct MenuState {
  int spawn = 0;
  std::optional<AddressHit> address;
  std::optional<TramStopChoice> stop;
  std::optional<RunwayChoice> runway;
};

/** One selectable model/variant card inside a category of the in-game vehicle picker. */
struct VehPickerOption {
  VehicleKind kind{};
  std::string carModel{};
  std::string tramSet{};
  std::string title{};
  std::string subtitle{};
  std::string licence{};
  std::string drivetrain{};
  std::string powerText{};
  std::string key{};
  bool active = false;
};

std::string vehGroupIcon(const std::string& gid) {
  static const std::map<std::string, std::string> kIcons = {
      {"car", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M4.5 16.5H3v-3.4c0-.7.5-1.3 1.2-1.5L7 11l2.3-3.3c.3-.4.8-.7 1.3-.7h4.8c.5 0 .9.2 1.2.6L19.3 11l1.6.5c.7.2 1.1.8 1.1 1.5v3.5h-1.5M8.5 16.5h6.5M7 11h12.3M12.8 7v4"/><circle cx="6.5" cy="16.5" r="2"/><circle cx="17" cy="16.5" r="2"/></svg>)"},
      {"moto", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="5.5" cy="16" r="3.2"/><circle cx="18.5" cy="16" r="3.2"/><path d="M5.5 16l3.3-5h6.4l-2.7 5H9.2M8.8 11L7.5 9.3H5M15.2 11l1.6-4.5H19M16.8 6.5l1.7 9.5"/></svg>)"},
      {"bike", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="5.5" cy="16.5" r="3.2"/><circle cx="18.5" cy="16.5" r="3.2"/><path d="M5.5 16.5l4.8-6.5h4.9l3.3 6.5M10.3 10L9 7.5H7.2M10.3 10l2.2 6.5H5.5M15.2 10l1.1-3h2.2"/></svg>)"},
      {"truck", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3.5 16.5H2.5v-10h11v10M13.5 9h4.4l3.6 3.9v3.6h-1.5M8 16.5h7.5M15.5 9v4h6"/><circle cx="5.8" cy="16.5" r="2"/><circle cx="17.8" cy="16.5" r="2"/></svg>)"},
      {"bus", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M4.8 17H3.5a1 1 0 0 1-1-1V6.5A1.5 1.5 0 0 1 4 5h16a1.5 1.5 0 0 1 1.5 1.5V16a1 1 0 0 1-1 1h-1.3M9.2 17h5.6M2.5 11.5h19M7.5 5v6.5M12.5 5v6.5M17.5 5v12"/><circle cx="7" cy="17" r="2"/><circle cx="17" cy="17" r="2"/></svg>)"},
      {"tractor", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="7" cy="15.5" r="4.5"/><circle cx="7" cy="15.5" r="1.3"/><circle cx="18.5" cy="17.5" r="2.5"/><path d="M4 10.5V4.5h6.5l1.2 6M11.7 10.5H19l1.5 2.6V15M11.5 17.5H16M17.5 10.5V7"/></svg>)"},
      {"tram", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M7 2.5h10M12 2.5L9.5 5.5h5z"/><rect x="5.5" y="5.5" width="13" height="13.5" rx="3"/><path d="M5.5 12h13M8.5 16h.01M15.5 16h.01M8 21.5l1.8-2.5M16 21.5l-1.8-2.5"/></svg>)"},
      {"plane", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M12 2.5c.8 0 1.3.8 1.3 1.8V9l7.2 4.2v2.1l-7.2-2.2v4.6l2.2 1.7v1.7L12 20.2l-3.5.9v-1.7l2.2-1.7v-4.6l-7.2 2.2v-2.1L10.7 9V4.3c0-1 .5-1.8 1.3-1.8z"/></svg>)"},
      {"foot", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><circle cx="13.5" cy="4.3" r="2"/><path d="M9.5 21l2.6-6-1.6-3.5.9-4.5 3 2.6 3 1.2M11.4 7.5L8.2 9.3l-1 3.4M12.1 15l3 2.2.9 3.8"/></svg>)"},
      {"forklift", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M3 17V12h12v5M6 12V6h8v6M17 3.5V19.5M17 19.5h5M17 15h4"/><circle cx="6" cy="18" r="1.8"/><circle cx="12.5" cy="18" r="1.8"/></svg>)"},
      {"crane", R"(<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round" aria-hidden="true"><path d="M2.5 17.5V13h12v4.5M14.5 13.5h3.8l2.7 2.4v1.6H2.5M4.5 13L16 4l1.5 1.3L7 13M17.2 5.2V10M16 10h2.4"/><circle cx="5" cy="18" r="1.6"/><circle cx="10" cy="18" r="1.6"/><circle cx="17.5" cy="18" r="1.6"/></svg>)"},
  };
  const auto it = kIcons.find(gid);
  return it != kIcons.end() ? it->second : kIcons.at("car");
}

/** The name of a category in the picker, matching the Stage main menu. */
std::string pickGroupLabel(const StageGroup& g, const Lang& lang) {
  static const std::map<std::string, std::string> kNames = {
      {"car", "stageCars"}, {"moto", "stageMotorcycles"}, {"bike", "stageBicycles"}, {"truck", "stageTrucks"}, {"bus", "stageBuses"}, {"tractor", "stageTractors"}, {"crane", "stageCranes"}};
  const auto it = kNames.find(g.id);
  if (it != kNames.end() && g.kinds.size() > 1) return tr(it->second, lang);
  if (g.kinds.empty()) return g.id;
  const VehicleDef& d = VEHICLES.at(g.kinds[0]);
  return shortName(tr(d.name, lang), d.licence);
}

/** All selectable model cards within one StageGroup (e.g. all Class B car models + trailer, or all trucks/buses/etc.). */
std::vector<VehPickerOption> groupPickOptions(const StageGroup& g, const Settings& s) {
  std::vector<VehPickerOption> out;
  if (g.id == "car") {
    const VehicleDef& baseCar = VEHICLES.at("car");
    const double basePs = powerOf(baseCar, s.powers);
    const VehicleSpec baseSpec = baseCar.spec("manual", basePs);
    const std::string baseDrive = baseSpec.awd ? "AWD" : baseSpec.rearDrive ? "RWD" : "FWD";
    out.push_back(VehPickerOption{.kind = "car",
                                  .carModel = "",
                                  .title = tr("carModelSchool", s.lang),
                                  .licence = baseCar.licence,
                                  .drivetrain = baseDrive,
                                  .powerText = jsStr(basePs) + " PS",
                                  .key = "veh-opt-car",
                                  .active = s.vehicle == "car" && s.carModel.empty()});
    for (const CarModel& cm : carModels()) {
      const VehicleDef* mdef = carModelDef(cm.id);
      const double ps = mdef ? powerOf(*mdef, s.powers) : cm.power;
      const std::string drive = cm.spec.awd ? "AWD" : cm.spec.rearDrive ? "RWD" : "FWD";
      out.push_back(VehPickerOption{.kind = "car",
                                    .carModel = cm.id,
                                    .title = cm.name,
                                    .subtitle = cm.years,
                                    .licence = "B",
                                    .drivetrain = drive,
                                    .powerText = jsStr(ps) + " PS",
                                    .key = "veh-opt-car-" + cm.id,
                                    .active = s.vehicle == "car" && s.carModel == cm.id});
    }
    for (const VehicleKind& vk : g.kinds) {
      if (vk == "car") continue;
      const VehicleDef* d = VEHICLES.find(vk);
      if (!d) continue;
      const VehicleSpec sp = d->spec("manual", powerOf(*d, s.powers));
      out.push_back(VehPickerOption{.kind = vk,
                                    .title = shortName(tr(d->name, s.lang), d->licence),
                                    .licence = d->licence,
                                    .drivetrain = sp.awd ? "AWD" : sp.rearDrive ? "RWD" : "",
                                    .powerText = d->powers.empty() ? "" : jsStr(powerOf(*d, s.powers)) + " PS",
                                    .key = "veh-opt-" + vk,
                                    .active = s.vehicle == vk});
    }
    return out;
  }
  if (g.id == "tram") {
    static const std::vector<std::pair<std::string, std::string>> kSets = {
        {"single", "tramSetSingle"}, {"double", "tramSetDouble"}, {"trailer", "tramSetTrailer"}};
    const VehicleDef* d = VEHICLES.find("tram");
    for (const auto& [setId, labelKey] : kSets) {
      out.push_back(VehPickerOption{.kind = "tram",
                                    .tramSet = setId,
                                    .title = tr(labelKey, s.lang),
                                    .subtitle = d ? shortName(tr(d->name, s.lang), d->licence) : "",
                                    .licence = d ? d->licence : "",
                                    .key = "veh-opt-tram-" + setId,
                                    .active = s.vehicle == "tram" && s.tramSet == setId});
    }
    return out;
  }
  for (const VehicleKind& vk : g.kinds) {
    const VehicleDef* d = VEHICLES.find(vk);
    if (!d) continue;
    const std::string shortT = shortName(tr(d->name, s.lang), d->licence);
    std::string sub;
    if (d->model == "motorcycle" || d->model == "car") {
      const VehicleSpec sp = d->spec("manual", powerOf(*d, s.powers));
      if (sp.awd) sub = "AWD";
      else if (sp.rearDrive) sub = "RWD";
    }
    out.push_back(VehPickerOption{.kind = vk,
                                  .title = shortT,
                                  .subtitle = sub,
                                  .licence = d->licence,
                                  .powerText = d->powers.empty() ? "" : jsStr(powerOf(*d, s.powers)) + " PS",
                                  .key = "veh-opt-" + vk,
                                  .active = s.vehicle == vk});
  }
  return out;
}

}  // namespace

namespace hudParts {

/**
 * `new Date(text)` for the moments the releases are written as: "2026-11-21T19:27:22Z" (UTC) and
 * "2026-11-23T12:00:00" (the reader's own time) – NaN for anything else.
 */
double dateOf(const std::string& text) {
  int year = 0, month = 0, day = 0, hours = 0, minutes = 0, seconds = 0;
  char zone = 0;
  const int n = std::sscanf(text.c_str(), "%4d-%2d-%2dT%2d:%2d:%2d%c", &year, &month, &day, &hours, &minutes, &seconds, &zone);
  if (n < 6) return JS_NAN;
  const double utc = utcMs(year, month - 1, day, hours, minutes, seconds);
  if (n == 7 && zone == 'Z') return utc;
  // (local time: the moment that reads so on the reader's clock)
  return utc + plat::timezoneOffsetMin(utc + plat::timezoneOffsetMin(utc) * 60000) * 60000;
}

}  // namespace hudParts

using hudParts::dateOf;

using hudParts::searchOf;

Task<AddressSearchOf<AddressHit>> hudParts::searchOf(std::function<Task<AddressIndex*>()> load) {
  AddressIndex* index = co_await load();
  if (!index) co_return nullptr;
  co_return [index](const std::string& query, size_t limit, const std::optional<AddressIndex::Near>& near) { return index->search(query, limit, near); };
}

void Hud::showMenu(const std::vector<SpawnJson>& spawnList) {
  if (settings.menuStyle == "stage") {
    showStage(spawnList);
    return;
  }
  if (settings.menuStyle == "carousel") {
    showCarousel(spawnList);
    return;
  }
  run(onMenuPreview, nullptr);
  // (the pages opened from here come back to this menu: they keep the start points)
  const auto spawns = std::make_shared<const std::vector<SpawnJson>>(spawnList);
  const std::function<void()> again = [this, spawns] { showMenu(*spawns); };
  El o = el("div", "overlay");
  El p = el("div", "panel");
  // the top header: game title alongside the 1-click menu style switcher and language picker
  El classicTop = el("div", "classic-top");
  El classicTools = el("div", "classic-top-tools");
  classicTools.append(
      menuStyleSwitcher(
          tFn(), settings.menuStyle,
          [this, again](const std::string& v) {
            if (settings.menuStyle == v) return;
            settings.menuStyle = v;
            saveSettings(settings);
            again();
          },
          "classic-menupicker"),
      languagePicker(again));
  classicTop.append(hudParts::title(lang()), classicTools);
  p.append(classicTop, el("p", "", t("subtitle")));
  // where the last drive began – also after the page was closed
  Settings::LastStart& last = settings.lastStart;
  const auto st = std::make_shared<MenuState>();
  st->spawn = std::min(last.spawn, std::max(0, static_cast<int>(spawns->size()) - 1));
  const std::function<void()> remember = [this, st] {
    settings.lastStart.spawn = st->spawn;
    settings.lastStart.address = st->address;
    saveSettings(settings);
  };

  El opts = el("div");
  El rowSpawn = el("div", "row");
  El selSpawn = el("select");
  // (a large map has hundreds of them: grouped by town, in the order the map lists them)
  {
    El group;
    std::string groupLabel;
    for (size_t i = 0; i < spawns->size(); i++) {
      const SpawnJson& s = (*spawns)[i];
      El op = el("option");
      op.value(indexText(i));
      op.textContent(s.name);
      if (!s.g.empty() && (!group || groupLabel != s.g)) {
        group = el("optgroup");
        group.set("label", s.g);
        groupLabel = s.g;
        selSpawn.append(group);
      } else if (s.g.empty()) group = El();
      (group ? group : selSpawn).append(op);
    }
  }
  selSpawn.value(std::to_string(st->spawn));
  st->address = last.address;
  El atAddress = el("option");
  atAddress.value("address");
  if (st->address) {
    atAddress.textContent(st->address->label);
    selSpawn.append(atAddress);
    selSpawn.value("address");
  }
  selSpawn.onchange([selSpawn, st, remember] {
    if (selSpawn.value() == "address") return;
    st->spawn = static_cast<int>(jsNumber(selSpawn.value()));
    st->address = std::nullopt;
    remember();
  });
  rowSpawn.append(el("label", "", t("startPoint")), selSpawn);
  // the tram starts at one of its stops: those of the map, by town (the car parks above are for road vehicles)
  const VehicleDef* chosen = VEHICLES.find(settings.vehicle);
  const VehicleDef& def = chosen ? *chosen : VEHICLES.at("car");
  const bool tramMode = def.kind == "tram";
  const bool planeMode = def.kind == "plane";
  const bool craneMode = def.kind == "mobileCrane" || def.kind == "loaderCrane" || def.kind == "towerCrane";
  El rowStop = el("div", "row");
  if (planeMode) {
    // the aeroplane begins at the end of a runway of one of the map's airfields
    El sel = el("select");
    if (!runways || runways->empty()) {
      El op = el("option");
      op.textContent(runways ? "–" : t("realityLoading"));
      op.disabled(true);
      sel.append(op);
    } else {
      const auto list = std::make_shared<const std::vector<RunwayChoice>>(*runways);
      El g;
      std::string label;
      for (size_t i = 0; i < list->size(); i++) {
        const RunwayChoice& r = (*list)[i];
        if (!g || label != r.field) {
          g = el("optgroup");
          g.set("label", r.field);
          label = r.field;
          sel.append(g);
        }
        El op = el("option");
        op.value(indexText(i));
        op.textContent(t("runwayEnd", {{"end", r.end}}));
        g.append(op);
      }
      auto key = [](const RunwayChoice& r) { return r.field + "|" + r.end; };
      size_t at = 0;
      for (size_t i = 0; i < list->size(); i++)
        if (last.runway && key((*list)[i]) == *last.runway) {
          at = i;
          break;
        }
      st->runway = (*list)[at];
      sel.value(indexText(at));
      sel.onchange([this, sel, st, list, key] {
        const int i = indexOf(sel.value(), list->size());
        if (i >= 0) st->runway = (*list)[static_cast<size_t>(i)];
        else st->runway = std::nullopt;
        if (st->runway) settings.lastStart.runway = key(*st->runway);
        else settings.lastStart.runway = std::nullopt;
        saveSettings(settings);
      });
    }
    rowStop.append(el("label", "", t("startPoint")), sel);
  } else if (tramMode) {
    El selStop = el("select");
    if (!tramStops || tramStops->empty()) {
      El op = el("option");
      op.textContent(tramStops ? "–" : t("realityLoading"));
      op.disabled(true);
      selStop.append(op);
    } else {
      const auto stops = std::make_shared<const std::vector<TramStopChoice>>(*tramStops);
      El g;
      std::string label;
      for (size_t i = 0; i < stops->size(); i++) {
        const TramStopChoice& s = (*stops)[i];
        El op = el("option");
        op.value(indexText(i));
        op.textContent(s.name);
        if (!g || label != s.town) {
          g = el("optgroup");
          g.set("label", s.town);
          label = s.town;
          selStop.append(g);
        }
        g.append(op);
      }
      // (the stop of the last drive – else one in the middle of Kassel)
      auto key = [](const TramStopChoice& s) { return s.name + "|" + s.town; };
      int at = -1;
      for (size_t i = 0; i < stops->size(); i++)
        if (last.tramStop && key((*stops)[i]) == *last.tramStop) {
          at = static_cast<int>(i);
          break;
        }
      if (at < 0) {
        for (size_t i = 0; i < stops->size(); i++)
          if ((*stops)[i].name == "Königsplatz") {
            at = static_cast<int>(i);
            break;
          }
        at = std::max(0, at);
      }
      st->stop = (*stops)[static_cast<size_t>(at)];
      selStop.value(std::to_string(at));
      selStop.onchange([this, selStop, st, stops, key] {
        const int i = indexOf(selStop.value(), stops->size());
        if (i >= 0) st->stop = (*stops)[static_cast<size_t>(i)];
        else st->stop = std::nullopt;
        if (st->stop) settings.lastStart.tramStop = key(*st->stop);
        else settings.lastStart.tramStop = std::nullopt;
        saveSettings(settings);
      });
    }
    rowStop.append(el("label", "", t("startPoint")), selStop);
  }
  // … or anywhere: street and house number
  El rowAddr = el("div", "row");
  const AddressPicker picker = addressPicker(AddressPickerOptions<AddressHit>{
      .placeholder = t("addressPlaceholder"),
      .loading = t("realityLoading"),
      .none = t("addressNone"),
      .load = [this] { return searchOf(loadAddresses); },
      .pick =
          [st, atAddress, selSpawn, remember](const AddressHit& hit) {
            st->address = hit;
            atAddress.textContent(hit.label);
            if (!atAddress.parentElement()) selSpawn.append(atAddress);
            selSpawn.value("address");
            remember();
          },
      // (every town has its Marktplatz: the one near the start point chosen comes first)
      .near = [spawns, st]() -> std::optional<AddressIndex::Near> {
        if (st->spawn < 0 || static_cast<size_t>(st->spawn) >= spawns->size()) return std::nullopt;
        const SpawnJson& s = (*spawns)[static_cast<size_t>(st->spawn)];
        return AddressIndex::Near{s.x, s.z};
      },
  });
  rowAddr.append(el("label", "", t("startAddress")), picker.node);
  El rowTr = el("div", "row");
  El selTr = el("select");
  for (const auto& [v, k] : std::vector<std::pair<std::string, std::string>>{{"assist", "trAssist"}, {"manual", "trManual"}, {"automatic", "trAutomatic"}}) {
    El op = el("option");
    op.value(v);
    op.textContent(t(k));
    selTr.append(op);
  }
  selTr.value(settings.transmission);
  selTr.onchange([this, selTr] {
    settings.transmission = selTr.value();
    saveSettings(settings);
  });
  rowTr.append(el("label", "", t("transmission")), selTr);
  // the vehicle of a licence class – the truck with its trailer (class CE) with lessons of its own
  const bool truck = def.model != "car" && def.model != "motorcycle";
  El rowVeh = el("div", "row");
  El selVeh = el("select");
  for (const VehicleKind& v : VEHICLE_KINDS) {
    // (a vehicle that is not in this version is not offered)
    const VehicleDef* d = VEHICLES.find(v);
    if (!d) continue;
    El op = el("option");
    op.value(v);
    op.textContent(t(d->name));
    selVeh.append(op);
  }
  selVeh.value(settings.vehicle);
  selVeh.onchange([this, selVeh, again] {
    settings.vehicle = selVeh.value();
    saveSettings(settings);
    again();
  });
  rowVeh.append(el("label", "", t("vehicle")), selVeh);
  // (trucks, buses and tractors have automated gearboxes, as nearly all of them today)
  if (craneMode) opts.append(rowVeh);
  else if (tramMode || planeMode) opts.append(rowStop, rowVeh);
  else opts.append(rowSpawn, rowAddr, rowVeh);
  if (tramMode) {
    // the tram: one unit, two coupled, or one with a trailer car
    El rowSet = el("div", "row");
    El selSet = el("select");
    for (const auto& [v, k] : std::vector<std::pair<std::string, std::string>>{{"single", "tramSetSingle"}, {"double", "tramSetDouble"}, {"trailer", "tramSetTrailer"}}) {
      El op = el("option");
      op.value(v);
      op.textContent(t(k));
      selSet.append(op);
    }
    selSet.value(settings.tramSet);
    selSet.onchange([this, selSet] {
      settings.tramSet = selSet.value();
      saveSettings(settings);
    });
    rowSet.append(el("label", "", t("tramSet")), selSet);
    opts.append(rowSet);
  }
  // --- 2.6 lane cars: the car of class B as one of the real cars of the late 1990s (sim/vehicle/carmodels.h) ---
  if (def.kind == "car") {
    El rowCm = el("div", "row");
    El selCm = el("select");
    El none = el("option");
    none.value("");
    none.textContent(t("carModelSchool"));
    selCm.append(none);
    for (const CarModel& cm : carModels()) {
      El op = el("option");
      op.value(cm.id);
      op.textContent(cm.name + " (" + cm.years + ")");
      selCm.append(op);
    }
    selCm.value(settings.carModel);
    selCm.onchange([this, selCm] {
      settings.carModel = selCm.value();
      saveSettings(settings);
    });
    rowCm.append(el("label", "", t("carModel")), selCm);
    opts.append(rowCm);
  }
  // --- lane cars: end ---
  // its engine: the powers a vehicle of its class may have, each kind of vehicle with its own
  if (def.powers.size() > 1) {
    El rowPw = el("div", "row");
    El selPw = el("select");
    for (const double ps : def.powers) {
      El op = el("option");
      op.value(jsStr(ps));
      op.textContent(jsStr(ps) + " PS (" + jsStr(jsRound(ps * 0.7355)) + " kW)");
      selPw.append(op);
    }
    selPw.value(jsStr(powerOf(def, settings.powers)));
    selPw.onchange([this, selPw, kind = def.kind] {
      settings.powers[kind] = jsNumber(selPw.value());
      saveSettings(settings);
    });
    rowPw.append(el("label", "", t("enginePower")), selPw);
    opts.append(rowPw);
  }
  if (!truck) opts.append(rowTr);
  p.append(opts);

  p.append(el("h2", "", craneMode ? t("craneSite") : t("start")));
  El cards = el("div", "cards");
  auto card = [this, cards, st, planeMode, tramMode](const std::string& title, const std::string& desc, const std::string& mode) {
    El c = el("button", "card");
    El b = el("b");
    b.textContent(title);
    El d = el("small");
    d.textContent(desc);
    c.append(b, d);
    c.onclick([this, st, planeMode, tramMode, mode] {
      StartRequest req{.mode = mode, .spawn = st->spawn};
      if (planeMode) req.runway = st->runway;
      else if (tramMode) req.stop = st->stop;
      else req.address = st->address;
      run(onStart, req);
    });
    cards.append(c);
  };
  if (craneMode) {
    card(t("craneWork"), t("craneWorkDesc"), "free");
    if (world.json.yard) card(t("showTitle"), t("showDesc"), "show");
  } else {
    card(t(def.kind == "plane" ? "freeFly" : "free"), t(def.kind == "tram" ? "freeTramDesc" : def.kind == "pedestrian" ? "freeWalkDesc" : def.kind == "plane" ? "freeFlyDesc" : "freeDesc"), "free");
    // the forklift: its work on the forklift yard (game/forkliftplay.ts) – its free drive begins at the place chosen above
    if (def.kind == "forklift") card(t("forkWork"), t("forkWorkDesc"), "forklift");
    // (the drives the car does by itself, and the tours, are on the roads – and by car)
    if (def.kind == "tram") card(t("demo"), t("demoTramDesc"), "demo");
    if (def.kind == "plane") card(t("demoFly"), t("demoFlyDesc"), "demo");
    if (def.kind != "tram" && def.kind != "pedestrian" && def.kind != "plane" && def.kind != "forklift") {
      card(t("demo"), t("demoDesc"), "demo");
      card(t("tourTitle"), t("tourDesc"), "tour");
    }
    // the theory lessons: difficult situations shown on the practice yard (game/theorymode.ts)
    if (def.kind != "plane" && world.json.yard) card(t("theory.title"), t("theory.desc"), "theory");
  }
  // (the test place is not in this version: no card for it)
  // the lessons of the chosen vehicle: the practice yard first, the test last
  auto rank = [](const std::string& kind) { return kind == "yard" ? 0 : kind == "exam" ? 2 : 1; };
  const VehicleKind& kind = def.kind;
  const bool hasYard = world.json.yard.has_value();
  auto has = [&kind](const std::vector<VehicleKind>& list) { return std::find(list.begin(), list.end(), kind) != list.end(); };
  std::vector<const LessonDef*> lessons;
  if (!craneMode) {
    for (const LessonDef& l : lessonList()) {  // (2.5, G1: with those of the patches)
      const bool forKind = l.vehicles  ? has(*l.vehicles)
                           : l.vehicle ? *l.vehicle == kind
                                       : kind != "tram" && kind != "pedestrian" && kind != "plane" && kind != "forklift" && !(l.notFor && has(*l.notFor));
      if (forKind && (l.kind != "yard" || hasYard || testPlaceById(l.yard))) lessons.push_back(&l);
    }
  }
  std::stable_sort(lessons.begin(), lessons.end(), [&rank](const LessonDef* a, const LessonDef* b) { return rank(a->kind) < rank(b->kind); });
  // (the lessons on the road were written for the car: what is different with this vehicle is said first)
  const std::string note = def.caps         ? t("lesson.capNote", {{"vehicle", t(def.name)}, {"rural", def.caps->rural}, {"motorway", def.caps->motorway}}) + " "
                           : def.noMotorway ? t("lesson.slowNote", {{"vehicle", t(def.name)}, {"max", def.governed}}) + " "
                                            : "";
  for (const LessonDef* l : lessons) card(lessonTitle(l->id, lang()), l->id == "exam" ? t("examDesc") : (l->kind == "route" ? note : "") + lessonIntro(l->id, lang()), l->id);
  p.append(cards);
  // the learning modes (ui/learn.ts): the theory exam, the sign trainer, spotting dangers, the lesson log
  {
    El learnHead = el("h2");
    learnHead.textContent(t("learn.title"));
    p.append(learnHead);
    El learn = el("div", "cards");
    for (const LearnMode& m : learnModes(again)) {
      El c = el("button", "card");
      El b = el("b");
      b.textContent(m.title);
      El d = el("small");
      d.textContent(m.desc);
      c.append(b, d);
      c.onclick(m.run);
      learn.append(c);
    }
    p.append(learn);
  }
  // 2.5 (lane nm – G2): the maps made in the editor – a new one, those kept, one from a file (ui/newmap.h)
  if (settings.editor) p.append(newMapSection(NewMapMenu{.t = tFn(), .show = [this](const El& page) { setOverlay(page); }, .back = again, .reload = nullptr, .game = VERSION}));

  El b = el("div", "buttons");
  El bs = el("button", "btn ghost", t("settings"));
  bs.onclick([this, again] { showSettings(again); });
  El bc = el("button", "btn ghost", t("controls"));
  bc.onclick([this, again] { showControls(again); });
  El ba = el("button", "btn ghost", t("about"));
  ba.onclick([this, again] { showAbout(again); });
  El bn = el("button", "btn ghost", t("news"));
  bn.onclick([this, again] { showNews(again); });
  El bb = el("button", "btn ghost", t("blog"));
  bb.onclick([this, again] { showBlog(again); });
  El bl = el("button", "btn ghost", t("logTitle"));
  bl.onclick([this, again] { showLog(again); });
  b.append(bs, bc, bl, bn, bb, ba);
  if (onHealth) {
    El bh = el("button", "btn ghost", t("health.title"));
    const std::function<void()> go = onHealth;
    bh.onclick(go);
    b.append(bh);
  }
  p.append(b);
  p.append(el("p", "version", t("newsVersion", {{"v", VERSION}})));
  o.append(p);
  setOverlay(o);
  menuRedraw = again;
}

void Hud::showLearn(const std::string& screen, std::function<void()> back) {
  openLearn(LearnContext{.t = tFn(), .lang = lang(), .screen = screen, .show = [this](const El& page) { setOverlay(page); }, .back = std::move(back), .signBase = plat::locationBase() + "signs/"}).detach();
}

std::vector<Hud::LearnMode> Hud::learnModes(std::function<void()> back) {
  auto mode = [this, back](const std::string& id, const std::string& icon) {
    return LearnMode{"learn-" + id, t("learn." + id), t("learn." + id + "Desc"), icon, [this, id, back] { showLearn(id, back); }};
  };
  return {
      mode("exam", "<rect x=\"5\" y=\"4.5\" width=\"14\" height=\"17\" rx=\"2\"/><path d=\"M9 4.5V2.8h6v1.7M8.5 10h7M8.5 14h7M8.5 18h4\"/>"),
      mode("signs", "<path d=\"M12 2.5l9.5 16.5h-19z\"/><path d=\"M12 9v4.5M12 16.5h.01\"/>"),
      mode("danger", "<circle cx=\"11\" cy=\"11\" r=\"6.5\"/><path d=\"M16 16l5 5M11 8v3.5M11 14h.01\"/>"),
      mode("log", "<rect x=\"4.5\" y=\"3\" width=\"15\" height=\"18\" rx=\"2\"/><path d=\"M8 8l1.3 1.3L12 6.7M8 13l1.3 1.3L12 11.7M14 8h2.5M14 13h2.5M8 17.5h8.5\"/>"),
  };
}

void Hud::redrawMenu() {
  // (a copy: drawing the menu puts another `menuRedraw` in its place)
  const std::function<void()> redraw = menuRedraw;
  if (redraw) redraw();
}

void Hud::menuStartAt(const SpawnJson& spot) {
  const VehicleDef* chosen = VEHICLES.find(settings.vehicle);
  const VehicleKind kind = chosen ? chosen->kind : VEHICLES.at("car").kind;
  if (startFromSpot(kind, settings.lastStart, spot, tramStops ? &*tramStops : nullptr, runways ? &*runways : nullptr, t("mapPlace"))) saveSettings(settings);
}

/**
 * The list of languages, each under its own name.  Choosing one fetches its
 * texts and draws the current page again.
 */
El Hud::languagePicker(std::function<void()> redraw, bool inRow) {
  El sel = el("select", inRow ? "" : "lang");
  sel.setAttribute("aria-label", "Language · Sprache");
  for (const LangInfo& l : LANGS) {
    El op = el("option");
    op.value(l.code);
    op.textContent(l.name);
    op.lang(l.code);
    sel.append(op);
  }
  sel.value(settings.lang);
  sel.onchange([this, sel, redraw = std::move(redraw)] { pickLanguage(sel.value(), redraw).detach(); });
  return sel;
}

Task<void> Hud::pickLanguage(std::string code, std::function<void()> redraw) {
  const bool ok = co_await loadLang(code);
  if (ok) {
    settings.lang = code;
    saveSettings(settings);
    run(onSettingsChanged);
  }
  redraw();
}

std::vector<El> Hud::keycaps(const std::vector<std::string>& codes) {
  std::vector<El> out;
  for (const std::string& c : codes) {
    El k = el("kbd");
    k.textContent(keyName(c, lang()));
    out.push_back(k);
  }
  return out;
}

void Hud::showBlog(std::function<void()> back) {
  BlogContext c;
  c.t = tFn();
  c.lang = lang();
  c.show = [this](const El& page) { setOverlay(page); };
  c.back = std::move(back);
  openBlog(std::move(c)).detach();
}

void Hud::showNews(std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel news");
  p.append(closeX(t("back"), back), el("h1", "", t("news")));
  const std::string locale = localeOf(lang());
  const plat::DateTimeFormat date{.day = "numeric", .month = "long", .year = "numeric"};
  // (the moment of the release, where it is known: in the reader's time zone)
  const plat::DateTimeFormat dateTime{.day = "numeric", .month = "long", .year = "numeric", .hour = "numeric", .minute = "2-digit"};
  El devPart;
  for (const Release& r : RELEASES) {
    // the development versions (before 1.0.0): a part of their own below the releases, set apart by a line
    if (r.dev && !devPart) {
      devPart = el("div", "news-dev");
      devPart.append(el("h2", "news-dev-title", t("news.dev")), el("p", "note", t("news.devIntro")));
      p.append(devPart);
    }
    const El card = devPart ? devPart : p;
    El head = el("h2", "", t("newsVersion", {{"v", r.version}}) + " · " + (!r.at.empty() ? plat::formatDate(dateOf(r.at), locale, dateTime) : plat::formatDate(dateOf(r.date + "T12:00:00"), locale, date)));
    // how big the game was then (tools/release-stats.ts)
    if (r.size) {
      const std::vector<std::pair<std::string, std::string>> w = sizeWords(*r.size, locale);
      bool maps = false;
      for (const auto& [name, value] : w)
        if (name == "maps" && !value.empty()) maps = true;
      head.append(el("span", "news-size", t("news.size", w) + (maps ? " " + t("news.sizeMaps", w) : "")));
    }
    card.append(head);
    // every version can be played again (ui/versionpicker.ts) – the button shows where the site has it
    if (playVersionButton) {
      const El play = playVersionButton(r.version, tFn());
      if (play) card.append(play);
    }
    if (r.intro) card.append(el("p", "", t(*r.intro)));
    El list = el("ul");
    for (const std::string& key : r.items) list.append(el("li", "", t(key)));
    card.append(list);
  }
  El b = el("div", "buttons");
  El ok = el("button", "btn", t("back"));
  ok.onclick(back);
  b.append(ok);
  p.append(b);
  o.append(p);
  setOverlay(o);
}

// 2.5: "My maps" as a page of its own – for the menus that have no room for the section (stage, carousel)
void Hud::showMyMaps(std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel");
  p.append(closeX(t("back"), back));
  p.append(newMapSection(NewMapMenu{.t = tFn(), .show = [this](const El& page) { setOverlay(page); }, .back = back, .reload = nullptr, .game = VERSION}));
  o.append(p);
  setOverlay(o);
}

void Hud::showAbout(std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel");
  auto text = [this, p](const std::string& key) {
    El e = el("p");
    e.textContent(t(key));
    p.append(e);
  };
  p.append(closeX(t("back"), back), el("h1", "", t("about")));
  // 3.3.1: Version badge + expanded Progressive Engine & DriveSim capabilities overview
  {
    El ver = el("p", "about-ver-badge");
    ver.textContent(t("about.versionLine", {{"game", VERSION}, {"engine", std::string(PE_VERSION_STRING)}}));
    p.append(ver);
  }
  // (about.text of the original under the game's name of today: name.about)
  {
    El e = el("p");
    e.textContent(t("name.about", {{"name", gameName(lang())}}));
    p.append(e);
  }
  p.append(el("h2", "", t("about.engineTitle")));
  {
    El eng = el("p");
    eng.textContent(t("about.engineText", {{"engine", std::string(PE_VERSION_STRING)}}));
    p.append(eng);
  }
  text("about.featuresText");
  p.append(el("h2", "", t("credits")));
  text("about.dataOsm");
  text("about.dataHessen");
  text("about.timetables");
  text("about.signs");
  text("about.photos");
  // (G4: the changes of players the map has taken – filled when the server answers)
  if (aboutCredits) {
    El edits = el("div", "about-edits");
    p.append(edits);
    aboutCredits(edits);
  }
  // --- 2.6 lane t --- (the textures of the Poly Haven look and their authors)
  if (aboutLook) {
    El look = el("div", "about-look");
    p.append(look);
    aboutLook(look);
  }
  // --- lane t: end ---
  p.append(el("h2", "", t("source")));
  p.append(html("p", "", "<a href=\"https://drivesim.org\" target=\"_blank\" rel=\"noopener\">drivesim.org</a> · <a href=\"https://github.com/drivesim-org/driving-simulator.cpp\" target=\"_blank\" rel=\"noopener\">github.com/drivesim-org/driving-simulator.cpp</a> · <a href=\"https://github.com/progressiveengine-org/progressive-engine\" target=\"_blank\" rel=\"noopener\">github.com/progressiveengine-org/progressive-engine</a>"));
  El b = el("div", "buttons");
  El bb = el("button", "btn", t("back"));
  bb.onclick(back);
  b.append(bb);
  p.append(b);
  o.append(p);
  setOverlay(o);
}

void Hud::showIntro(const std::string& title, const std::string& text, std::function<void()> go) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(el("h1", "", title), el("p", "", text));
  El b = el("div", "buttons");
  El bb = el("button", "btn", t("start"));
  bb.onclick(std::move(go));
  b.append(bb);
  p.append(b);
  o.append(p);
  setOverlay(o);
  bb.focus();
}

void Hud::showPause() {
  // Three layers: going on (big), what can be done in the world (a grid of tiles with icons), and the
  // menu's own things (a bar at the bottom: the settings first, the main menu last).
  El o = el("div", "overlay");
  El p = el("div", "panel pause");
  El head = el("div", "pause-head");
  head.append(el("h1", "", t("paused")));
  if (last) {
    // (v223/b, issue #6 item 2: the score says on hover – on a phone after a first tap – how long the drive has taken, and plays its replay)
    El sc = el("button", "pause-score");
    sc.type("button");
    const std::string more = scoreTip(last->driveSecs, onReplay != nullptr);
    sc.append(el("span", "score-now", t("faults") + ": " + std::to_string(last->faults) + " · " + t("points") + ": " + std::to_string(last->points)), el("span", "score-more", more));
    sc.title(more);
    sc.toggleClass("can-replay", onReplay != nullptr);
    sc.onclick([this](dom::Event& e) { scoreTapped(e.currentTarget(), onReplay); });
    head.append(sc);
  }
  El r = el("button", "btn pause-resume", "▶  " + t("resume"));
  r.onclick([this] { run(onResume); });
  El grid = el("div", "pause-grid");
  auto tile = [grid](const std::string& icon, const std::string& label, std::function<void()> act, const std::string& cls = "") {
    El tl = el("button", "pause-tile" + (!cls.empty() ? " " + cls : ""));
    tl.type("button");
    tl.append(el("span", "pause-icon", icon), el("span", "pause-label", label));
    tl.onclick(std::move(act));
    grid.append(tl);
  };
  tile("🗺️", t("mapTitle"), [this] { run(onMap); });
  if (dom::root().flag("requestFullscreen")) {
    const bool full = static_cast<bool>(dom::fullscreenElement());
    tile(full ? "🗗" : "⛶", t(full ? "view.fullscreenOff" : "view.fullscreen"), [this] {
      if (view) run(view->toggleFullscreen);
    });
  }
  // the reality view: real photographs of where the car is (2.4 – ui/reality.h, wired by the game)
  if (onReality) tile("📷", t("realityButton"), [this] { run(onReality); });
  // another vehicle, here and now (the world stays as it is) – 2.1.2: in every drive, also in the tram, the crane, the
  // forklift, on foot, flying and in a lesson (1.7.7 only where the teleport is offered: not there)
  tile("🔁", t("changeVehicle"), [this] { showVehiclePicker(); });
  if (canTeleport) {
    tile("📍", t("teleport"), [this] { showTeleport(); });
    // … or have the car drive somewhere by itself and watch how it is done
    // (in the aeroplane the same button switches its autopilot)
    tile("🧭", t(root.closest(".flying") ? "tbAutopilot" : "demo"), [this] { run(onDemo); });
    // on foot: the walker follows the player's real position (the browser asks first)
    if (liveOffer) tile("📡", t(liveOn ? "liveLocationOff" : "liveLocation"), [this] { run(onLiveLocation); }, liveOn ? "on" : "");
  }
  // 2.7.2: arcade mode (time of day, weather, clock rate) also available in crane, tram & forklift free sessions
  if (arcade && arcadePanel && canFinish) tile("🕹️", t("arcadeTitle"), [this] { showArcade(); });
  // 3.0.0: Crash-Test mode, Tuning Garage, Off-Road, Racing/Drift & Instant Repair
  if (onCrashTest) {
    const std::function<void()> go = onCrashTest;
    tile("💥", t("crashTestTitle"), go);
  }
  if (onTuning) {
    const std::function<void()> go = onTuning;
    tile("🔧", t("tuningTitle"), go);
  }
  if (onOffroad) {
    const std::function<void()> go = onOffroad;
    tile("🏔️", t("offroadTitle"), go);
  }
  if (onRacing) {
    const std::function<void()> go = onRacing;
    tile("🏎️", t("racingTitle"), go);
  }
  if (onHealth) {
    const std::function<void()> go = onHealth;
    tile("\xF0\x9F\xA9\xBA", t("health.title"), go);
  }
  if (onRepair) {
    const std::function<void()> go = onRepair;
    tile("🛠️", t("repairVehicle"), go);
  }
  if (onReplay) {
    const std::function<void()> go = onReplay;
    tile("⏪", t("replay"), go);
  }
  if (onGetOut && !(last && (last->onFoot || last->autopilotDriving))) {
    const std::function<void()> go = onGetOut;
    tile("🚪", t("getOut"), go);
  }
  // playing together on a server (ui/netpanels.ts)
  if (onTogether) {
    const std::function<void()> go = onTogether;
    tile("👥", t("net.together"), go);
  }
  // 2.1.2: a place where the map is wrong – marked in the picture, kept, sent to the server where there is one
  if (onMapReport) {
    const std::function<void()> go = onMapReport;
    tile("🚩", t("mapReport.tile"), go);
  }
  // the parts of the display moved where they suit (ui/hudlayout.ts): over the picture, back in the drive
  if (hud.style("display") != "none")
    tile("✥", t("hudLayout.arrange"), [this] {
      run(onResume);
      layout.arrange();
    });
  El bar = el("div", "pause-bar");
  auto small = [bar](const std::string& icon, const std::string& label, std::function<void()> act, const std::string& cls = "") {
    El b = el("button", "btn ghost pause-small" + (!cls.empty() ? " " + cls : ""), icon + " " + label);
    b.onclick(std::move(act));
    bar.append(b);
    return b;
  };
  small("⚙️", t("settings"), [this] { showSettings([this] { showPause(); }); });
  small("⌨️", t("controls"), [this] { showControls([this] { showPause(); }); });
  small("📝", t("logTitle"), [this] { showLog([this] { showPause(); }); });
  small("📰", t("blog"), [this] { showBlog([this] { showPause(); }); });
  // a free drive ends when the driver says so: the result, then the main menu
  if (canFinish) small("🏁", t("endDrive"), [this] { run(onFinish); });
  small("🏠", t("menu"), [this] { run(onQuit); }, "pause-quit");
  p.append(head, r, grid, bar);
  o.append(p);
  setOverlay(o);
  r.focus();
}

namespace {

/** The obstacles of the crash test, in the order they are offered, and the key of each one's name. */
const std::vector<std::pair<std::string, std::string>>& crashObstacleNames() {
  static const auto* v = new std::vector<std::pair<std::string, std::string>>{
      {"concreteWall", "ctObsWall"},
      {"offsetBarrier", "ctObsOffset"},
      {"rigidPole", "ctObsPole"},
      {"sideTBone", "ctObsSideL"},
      {"sideTBoneRight", "ctObsSideR"},
      {"rearEnd", "ctObsRear"},
      {"oncomingCar", "ctObsCar"},
      {"oncomingTruck", "ctObsTruck"},
      {"rampWall", "ctObsRamp"},
      {"fluidBarrels", "ctObsBarrels"},
  };
  return *v;
}

}  // namespace

void Hud::showCrashTestConfirm(const CrashTestBrief& brief, std::function<void()> go, std::function<void()> reposition,
                               std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  std::string name = brief.obstacle;
  for (const auto& [k, key] : crashObstacleNames())
    if (k == brief.obstacle) name = t(key);
  p.append(closeX(t("back"), back), el("h1", "", t("ctConfirmTitle")), el("h2", "", name));
  const double speed = jsRound(brief.speedKmh);
  const double space = jsRound(brief.space);
  if (brief.vehicleMoves) {
    p.append(el("p", "", t("ctConfirmDrive", {{"speed", speed}, {"dist", jsRound(brief.obstacleDist)}})));
    p.append(el("p", "", t("ctConfirmSpaceAhead", {{"dist", space}})));
  } else {
    p.append(el("p", "", t("ctConfirmStruck", {{"speed", speed}})));
    p.append(el("p", "", t("ctConfirmSpaceSide", {{"dist", space}})));
  }
  if (brief.blockedAt >= 0) {
    p.append(el("p", "note warn", t("ctConfirmBlocked", {{"dist", std::max(1.0, jsRound(brief.blockedAt))}})));
  } else {
    p.append(el("p", "note", t("ctConfirmClear")));
  }
  p.append(el("p", "note", t("ctConfirmKeys")));
  El btns = el("div", "row");
  El goBtn = el("button", brief.blockedAt >= 0 ? "btn ghost" : "btn primary", "💥 " + t("ctConfirmGo"));
  goBtn.onclick([go = std::move(go)] {
    if (go) go();
  });
  El moveBtn = el("button", brief.blockedAt >= 0 ? "btn primary" : "btn ghost", t("ctConfirmMove"));
  moveBtn.onclick([reposition = std::move(reposition)] {
    if (reposition) reposition();
  });
  btns.append(goBtn, moveBtn);
  p.append(btns);
  o.append(p);
  setOverlay(o);
  (brief.blockedAt >= 0 ? moveBtn : goBtn).focus();
}

void Hud::showCrashTest(std::string obstacle, double vehSpeedKmh, double obsSpeedKmh, bool running,
                        std::function<void(std::string, double, double)> launch, std::function<void()> stop, std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(closeX(t("back"), back), el("h1", "", t("crashTestTitle")));
  p.append(el("p", "note", t("crashTestDesc")));

  auto curObs = std::make_shared<std::string>(std::move(obstacle));
  auto curVeh = std::make_shared<double>(std::clamp(vehSpeedKmh, 10.0, 300.0));
  auto curObsSpd = std::make_shared<double>(std::clamp(obsSpeedKmh, 0.0, 160.0));

  // Obstacle picker
  {
    El row = el("div", "row");
    El sel = el("select");
    for (const auto& [k, key] : crashObstacleNames()) {
      El op = el("option");
      op.value(k);
      op.textContent(t(key));
      sel.append(op);
    }
    sel.value(*curObs);
    sel.onchange([sel, curObs] { *curObs = sel.value(); });
    row.append(el("label", "", t("ctObstacle")), sel);
    p.append(row);
  }
  // Vehicle launch speed (10..300 km/h) + quick Euro NCAP / hyper-velocity presets
  {
    El row = el("div", "row");
    El val = el("span", "", jsStr(jsRound(*curVeh)) + " km/h");
    El r = el("input");
    r.type("range");
    r.set("min", "10");
    r.set("max", "300");
    r.set("step", "5");
    r.value(jsStr(jsRound(*curVeh)));
    r.oninput([r, val, curVeh] {
      *curVeh = jsNumber(r.value());
      val.textContent(jsStr(jsRound(*curVeh)) + " km/h");
    });
    row.append(el("label", "", t("ctVehSpeed")), r, val);
    p.append(row);

    El presets = el("div", "row");
    presets.style("flexWrap", "wrap");
    presets.style("gap", "6px");
    for (const int spd : {50, 65, 100, 150, 200, 250, 300}) {
      El b = el("button", "btn ghost", std::to_string(spd));
      b.style("padding", "4px 8px");
      b.style("fontSize", "12px");
      b.onclick([spd, r, val, curVeh] {
        *curVeh = static_cast<double>(spd);
        r.value(jsStr(spd));
        val.textContent(jsStr(spd) + " km/h");
      });
      presets.append(b);
    }
    p.append(presets);
  }
  // Oncoming obstacle speed (0..160 km/h)
  {
    El row = el("div", "row");
    El val = el("span", "", jsStr(jsRound(*curObsSpd)) + " km/h");
    El r = el("input");
    r.type("range");
    r.set("min", "0");
    r.set("max", "160");
    r.set("step", "5");
    r.value(jsStr(jsRound(*curObsSpd)));
    r.oninput([r, val, curObsSpd] {
      *curObsSpd = jsNumber(r.value());
      val.textContent(jsStr(jsRound(*curObsSpd)) + " km/h");
    });
    row.append(el("label", "", t("ctObsSpeed")), r, val);
    p.append(row);
  }
  El btns = el("div", "row");
  El goBtn = el("button", "btn primary", "💥 " + t("ctLaunch"));
  goBtn.onclick([curObs, curVeh, curObsSpd, launch = std::move(launch)] {
    if (launch) launch(*curObs, *curVeh, *curObsSpd);
  });
  btns.append(goBtn);
  if (running) {
    El stopBtn = el("button", "btn ghost", t("ctStop"));
    stopBtn.onclick([stop = std::move(stop)] {
      if (stop) stop();
    });
    btns.append(stopBtn);
  }
  p.append(btns);
  o.append(p);
  setOverlay(o);
}

void Hud::showTuning(TuningSpec cur, double basePowerPs, std::function<void(const TuningSpec&)> apply, std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(closeX(t("back"), back), el("h1", "", t("tuningTitle")));
  p.append(el("p", "note", t("tuningDesc")));
  auto spec = std::make_shared<TuningSpec>(std::move(cur));

  auto addSelect = [&](const std::string& label, const std::string& val, const std::vector<std::pair<std::string, std::string>>& opts, std::function<void(const std::string&)> set) {
    El row = el("div", "row");
    El sel = el("select");
    for (const auto& [k, lbl] : opts) {
      El op = el("option");
      op.value(k);
      op.textContent(lbl);
      sel.append(op);
    }
    sel.value(val);
    sel.onchange([sel, set = std::move(set)] { set(sel.value()); });
    row.append(el("label", "", label), sel);
    p.append(row);
  };
  auto addCheck = [&](const std::string& label, bool val, std::function<void(bool)> set) {
    El row = el("div", "row");
    El cb = el("input");
    cb.type("checkbox");
    cb.checked(val);
    cb.onchange([cb, set = std::move(set)] { set(cb.checked()); });
    El lbl = el("label", "", label);
    lbl.style("minWidth", "0");
    lbl.style("flex", "1");
    row.append(cb, lbl);
    p.append(row);
  };

  addSelect(t("tunEngine"), spec->engine,
            {{"stock", t("tunEngStock") + " (" + jsStr(jsRound(basePowerPs)) + " PS)"},
             {"w8_40", t("tunEngW8")},
             {"stage1", t("tunEngStage1")},
             {"stage2", t("tunEngStage2")},
             {"stage3", t("tunEngStage3")},
             {"w8_biturbo", t("tunEngW8BiTurbo")}},
            [spec](const std::string& v) { spec->engine = v; });

  addSelect(t("tunSpoiler"), spec->spoiler,
            {{"none", t("tunNone")}, {"lip", t("tunSpoilerLip")}, {"gt_wing", t("tunSpoilerGt")}},
            [spec](const std::string& v) { spec->spoiler = v; });

  addSelect(t("tunExhaust"), spec->exhaust,
            {{"stock", t("tunStock")}, {"big_single", t("tunExhBig")}, {"dual_sport", t("tunExhDual")}, {"quad_w8", t("tunExhQuadW8")}},
            [spec](const std::string& v) { spec->exhaust = v; });

  addCheck(t("tunWidebody"), spec->widebody, [spec](bool v) { spec->widebody = v; });
  addCheck(t("tunLowProfile"), spec->lowProfile, [spec](bool v) { spec->lowProfile = v; });
  addCheck(t("tunDiffuser"), spec->diffuser, [spec](bool v) { spec->diffuser = v; });
  addCheck(t("tunSportBrakes"), spec->sportBrakes, [spec](bool v) { spec->sportBrakes = v; });

  // Coilover ride height slider (-50 mm .. +30 mm)
  {
    El row = el("div", "row");
    El val = el("span", "", jsStr(jsRound(spec->rideHeightMm)) + " mm");
    El r = el("input");
    r.type("range");
    r.set("min", "-50");
    r.set("max", "30");
    r.set("step", "5");
    r.value(jsStr(jsRound(spec->rideHeightMm)));
    r.oninput([r, val, spec] {
      spec->rideHeightMm = jsNumber(r.value());
      val.textContent(jsStr(jsRound(spec->rideHeightMm)) + " mm");
    });
    row.append(el("label", "", t("tunRideHeight")), r, val);
    p.append(row);
  }

  // Paint selector
  {
    const std::string paintKey = spec->paint < 0 ? "stock" : [&] {
      char buf[16];
      std::snprintf(buf, sizeof buf, "%06x", spec->paint & 0xffffff);
      return std::string(buf);
    }();
    addSelect(t("tunPaint"), paintKey,
              {{"stock", t("tunStock")},
               {"f4f4f0", "Candy White"},
               {"1b3252", "W8 Midnight Blue"},
               {"a82020", "Tornado Red"},
               {"7a828c", "Nardo Grey"},
               {"1f4e32", "Racing Green"},
               {"1e2024", "Matte Black"},
               {"d8a218", "Imola Yellow"}},
              [spec](const std::string& v) {
                if (v == "stock") spec->paint = -1;
                else spec->paint = static_cast<int>(std::strtol(v.c_str(), nullptr, 16) & 0xffffff);
              });
  }

  // 3.0.x: the steering wheel – the car's own or one modelled for another of the game's cars
  {
    std::vector<std::pair<std::string, std::string>> opts;
    for (const SteeringWheelOption& w : tuningSteeringWheels())
      opts.emplace_back(w.id, std::string(w.id) == "stock" ? t("tunStock") : std::string(w.car));
    addSelect(t("tunSteering"), spec->steeringWheel, opts, [spec](const std::string& v) { spec->steeringWheel = v; });
  }

  // 3.0.x: 3D instrument cluster – stock OEM Highline default or tuning/digital/motorsport cluster
  {
    const auto clusterLabel = [&](const std::string& id) -> std::string {
      if (id == "stock") return t("tunStock");
      if (id == "sport_r36") return t("tunClusterSportR36");
      if (id == "digital_cockpit") return t("tunClusterDigital");
      if (id == "motorsport_race") return t("tunClusterMotorsport");
      return id;
    };
    std::vector<std::pair<std::string, std::string>> opts;
    for (const std::string& c : tuningClusters()) opts.emplace_back(c, clusterLabel(c));
    addSelect(t("tunCluster"), spec->cluster, opts, [spec](const std::string& v) { spec->cluster = v; });
  }

  // 3.0.x: bumpers – OEM stock (with flush PDC) & custom tuning front/rear bumpers
  {
    const auto bumperLabel = [&](const std::string& id) -> std::string {
      if (id == "stock") return t("tunStock");
      if (id == "sport_rline") return t("tunBumperSportRLine");
      if (id == "gt_aero") return t("tunBumperGtAero");
      if (id == "drift_bash") return t("tunBumperDriftBash");
      return id;
    };
    std::vector<std::pair<std::string, std::string>> opts;
    for (const std::string& b : tuningBumpers()) opts.emplace_back(b, bumperLabel(b));
    const size_t before = p.children().size();
    addSelect(t("tunBumperFront"), spec->bumperFront, opts, [spec](const std::string& v) { spec->bumperFront = v; });
    addSelect(t("tunBumperRear"), spec->bumperRear, opts, [spec](const std::string& v) { spec->bumperRear = v; });
    if (tuningBumpers().size() < 2) {
      for (size_t i = before; i < p.children().size(); i++)
        if (El sel = p.children()[i].querySelector("select")) sel.disabled(true);
      p.append(el("p", "note", t("tunBumperNone")));
    }
  }

  // 3.0.0: Custom Vehicle Emblem / Badge Tuning (Presets + ANY 2D Image + ANY 3D GLB/glTF Model)
  {
    El embSec = el("div", "tun-emblem-sec");
    embSec.append(el("h3", "", t("tunEmblemTitle")));

    // Preset dropdown
    El presetRow = el("div", "row");
    El presetSel = el("select");
    const std::vector<std::pair<std::string, std::string>> presetOpts = {
        {"stock", t("tunEmbStock")},
        {"matte_black", t("tunEmbMatteBlack")},
        {"oversized", t("tunEmbOversized")},
        {"drivesim", "DriveSim.org"},
        {"brand_audi", "Audi"},
        {"brand_bmw", "BMW"},
        {"brand_mercedes", "Mercedes"},
        {"brand_opel", "Opel"},
        {"brand_porsche", "Porsche"},
        {"brand_skoda", "Skoda"},
        {"custom_2d", t("tunEmbCustom2d")},
        {"custom_3d", t("tunEmbCustom3d")},
    };
    for (const auto& [k, lbl] : presetOpts) {
      El op = el("option");
      op.value(k);
      op.textContent(lbl);
      presetSel.append(op);
    }
    presetSel.value(spec->emblem.preset);
    presetRow.append(el("label", "", t("tunEmbPreset")), presetSel);
    embSec.append(presetRow);

    // Finish dropdown
    El finishRow = el("div", "row");
    El finishSel = el("select");
    const std::vector<std::pair<std::string, std::string>> finishOpts = {
        {"chrome", t("tunEmbFinChrome")},
        {"matte_black", t("tunEmbFinMatteBlack")},
        {"gloss_black", t("tunEmbFinGlossBlack")},
        {"gold", t("tunEmbFinGold")},
        {"body_color", t("tunEmbFinBodyColor")},
    };
    for (const auto& [k, lbl] : finishOpts) {
      El op = el("option");
      op.value(k);
      op.textContent(lbl);
      finishSel.append(op);
    }
    finishSel.value(spec->emblem.finish);
    finishSel.onchange([finishSel, spec] { spec->emblem.finish = finishSel.value(); });
    finishRow.append(el("label", "", t("tunEmbFinish")), finishSel);
    embSec.append(finishRow);

    // Scale slider (0.50x .. 2.50x)
    El scaleRow = el("div", "row");
    El scaleVal = el("span", "", toFixed(spec->emblem.scale, 2) + "×");
    El scaleSlider = el("input");
    scaleSlider.type("range");
    scaleSlider.set("min", "0.5");
    scaleSlider.set("max", "2.5");
    scaleSlider.set("step", "0.05");
    scaleSlider.value(toFixed(spec->emblem.scale, 2));
    scaleSlider.oninput([scaleSlider, scaleVal, spec] {
      spec->emblem.scale = static_cast<float>(std::clamp(jsNumber(scaleSlider.value()), 0.5, 2.5));
      scaleVal.textContent(toFixed(spec->emblem.scale, 2) + "×");
    });
    scaleRow.append(el("label", "", t("tunEmbScale")), scaleSlider, scaleVal);
    embSec.append(scaleRow);

    // Depth slider (0.50x .. 2.50x)
    El depthRow = el("div", "row");
    El depthVal = el("span", "", toFixed(spec->emblem.depth, 2) + "×");
    El depthSlider = el("input");
    depthSlider.type("range");
    depthSlider.set("min", "0.5");
    depthSlider.set("max", "2.5");
    depthSlider.set("step", "0.05");
    depthSlider.value(toFixed(spec->emblem.depth, 2));
    depthSlider.oninput([depthSlider, depthVal, spec] {
      spec->emblem.depth = static_cast<float>(std::clamp(jsNumber(depthSlider.value()), 0.5, 2.5));
      depthVal.textContent(toFixed(spec->emblem.depth, 2) + "×");
    });
    depthRow.append(el("label", "", t("tunEmbDepth")), depthSlider, depthVal);
    embSec.append(depthRow);

    // Rotation slider (-180 .. +180 deg)
    El yawRow = el("div", "row");
    El yawVal = el("span", "", jsStr(jsRound(spec->emblem.yawDeg)) + "°");
    El yawSlider = el("input");
    yawSlider.type("range");
    yawSlider.set("min", "-180");
    yawSlider.set("max", "180");
    yawSlider.set("step", "5");
    yawSlider.value(jsStr(jsRound(spec->emblem.yawDeg)));
    yawSlider.oninput([yawSlider, yawVal, spec] {
      spec->emblem.yawDeg = static_cast<float>(std::clamp(jsNumber(yawSlider.value()), -180.0, 180.0));
      yawVal.textContent(jsStr(jsRound(spec->emblem.yawDeg)) + "°");
    });
    yawRow.append(el("label", "", t("tunEmbRotation")), yawSlider, yawVal);
    embSec.append(yawRow);

    // Vertical offset slider (-12 .. +12 cm)
    El offRow = el("div", "row");
    El offVal = el("span", "", jsStr(jsRound(spec->emblem.offsetY * 100.0)) + " cm");
    El offSlider = el("input");
    offSlider.type("range");
    offSlider.set("min", "-12");
    offSlider.set("max", "12");
    offSlider.set("step", "1");
    offSlider.value(jsStr(jsRound(spec->emblem.offsetY * 100.0)));
    offSlider.oninput([offSlider, offVal, spec] {
      const double cm = std::clamp(jsNumber(offSlider.value()), -12.0, 12.0);
      spec->emblem.offsetY = static_cast<float>(cm * 0.01);
      offVal.textContent(jsStr(jsRound(cm)) + " cm");
    });
    offRow.append(el("label", "", t("tunEmbOffsetY")), offSlider, offVal);
    embSec.append(offRow);

    // Front / Rear toggles
    El frontCb = el("input");
    frontCb.type("checkbox");
    frontCb.checked(spec->emblem.applyFront);
    frontCb.onchange([frontCb, spec] { spec->emblem.applyFront = frontCb.checked(); });
    {
      El r = el("div", "row");
      El lbl = el("label", "", t("tunEmbFront"));
      lbl.style("minWidth", "0");
      lbl.style("flex", "1");
      r.append(frontCb, lbl);
      embSec.append(r);
    }
    El rearCb = el("input");
    rearCb.type("checkbox");
    rearCb.checked(spec->emblem.applyRear);
    rearCb.onchange([rearCb, spec] { spec->emblem.applyRear = rearCb.checked(); });
    {
      El r = el("div", "row");
      El lbl = el("label", "", t("tunEmbRear"));
      lbl.style("minWidth", "0");
      lbl.style("flex", "1");
      r.append(rearCb, lbl);
      embSec.append(r);
    }

    // Sync controls when preset changes (auto 1.45x for oversized, matte_black finish for matte_black)
    presetSel.onchange([presetSel, finishSel, scaleSlider, scaleVal, spec] {
      spec->emblem.selectPreset(presetSel.value());
      finishSel.value(spec->emblem.finish);
      scaleSlider.value(toFixed(spec->emblem.scale, 2));
      scaleVal.textContent(toFixed(spec->emblem.scale, 2) + "×");
    });

    // Upload 2D Image / Upload 3D GLB + Reset Emblem buttons + status feedback
    El statusNote = el("p", "tun-emblem-status");
    const auto refreshUploadNote = [statusNote, spec, this] {
      std::string msg;
      if (spec->emblem.preset == "custom_2d" && !spec->emblem.custom2dName.empty()) {
        msg = t("tunEmbLoaded", {{"name", spec->emblem.custom2dName}});
      } else if (spec->emblem.preset == "custom_3d" && !spec->emblem.custom3dName.empty()) {
        msg = t("tunEmbLoaded", {{"name", spec->emblem.custom3dName}});
      }
      statusNote.removeClass("err");
      statusNote.textContent(msg);
      statusNote.hidden(msg.empty());
    };
    refreshUploadNote();

    El uploadRow = el("div", "tun-emblem-uploads");
    El up2dBtn = el("button", "btn ghost", t("tunEmbUpload2d"));
    up2dBtn.type("button");
    up2dBtn.onclick([this, spec, presetSel, statusNote] {
      auto run2d = [this, spec, presetSel, statusNote]() -> Task<void> {
        std::optional<plat::PickedFile> f = co_await plat::pickFile(".png,.jpg,.jpeg,.webp,.svg,image/*");
        if (!f || f->bytes.empty()) co_return;
        std::string err;
        if (onUploadEmblem2d) {
          err = co_await onUploadEmblem2d(f->bytes, f->name, "");
        } else {
          const bool ok = co_await plat::blobs().put(EMBLEM_BLOB_2D, f->bytes);
          if (!ok) err = "storage full";
        }
        if (!err.empty()) {
          statusNote.addClass("err");
          statusNote.textContent(t("tunEmbErr", {{"detail", err}}));
          statusNote.hidden(false);
          co_return;
        }
        spec->emblem.preset = "custom_2d";
        spec->emblem.custom2dName = f->name;
        presetSel.value("custom_2d");
        statusNote.removeClass("err");
        statusNote.textContent(t("tunEmbLoaded", {{"name", f->name}}));
        statusNote.hidden(false);
      };
      run2d().detach();
    });

    El up3dBtn = el("button", "btn ghost", t("tunEmbUpload3d"));
    up3dBtn.type("button");
    up3dBtn.onclick([this, spec, presetSel, statusNote] {
      auto run3d = [this, spec, presetSel, statusNote]() -> Task<void> {
        std::optional<plat::PickedFile> f = co_await plat::pickFile(".glb,.gltf");
        if (!f || f->bytes.empty()) co_return;
        std::string err;
        if (onUploadEmblem3d) {
          err = co_await onUploadEmblem3d(f->bytes, f->name, "");
        } else {
          const bool ok = co_await plat::blobs().put(EMBLEM_BLOB_3D, f->bytes);
          if (!ok) err = "storage full";
        }
        if (!err.empty()) {
          statusNote.addClass("err");
          statusNote.textContent(t("tunEmbErr", {{"detail", err}}));
          statusNote.hidden(false);
          co_return;
        }
        spec->emblem.preset = "custom_3d";
        spec->emblem.custom3dName = f->name;
        presetSel.value("custom_3d");
        statusNote.removeClass("err");
        statusNote.textContent(t("tunEmbLoaded", {{"name", f->name}}));
        statusNote.hidden(false);
      };
      run3d().detach();
    });

    El resetEmbBtn = el("button", "btn ghost", t("tunEmbReset"));
    resetEmbBtn.type("button");
    resetEmbBtn.onclick([spec, presetSel, finishSel, scaleSlider, scaleVal, depthSlider, depthVal, yawSlider, yawVal, offSlider, offVal, frontCb, rearCb, statusNote] {
      spec->emblem = EmblemTuning{};
      presetSel.value("stock");
      finishSel.value("chrome");
      scaleSlider.value("1.00");
      scaleVal.textContent("1.00×");
      depthSlider.value("1.00");
      depthVal.textContent("1.00×");
      yawSlider.value("0");
      yawVal.textContent("0°");
      offSlider.value("0");
      offVal.textContent("0 cm");
      frontCb.checked(true);
      rearCb.checked(true);
      statusNote.textContent("");
      statusNote.hidden(true);
    });

    uploadRow.append(up2dBtn, up3dBtn, resetEmbBtn);
    embSec.append(uploadRow, statusNote);
    p.append(embSec);
  }

  El btns = el("div", "row");
  El applyBtn = el("button", "btn primary", "🔧 " + t("tunApply"));
  applyBtn.onclick([spec, apply] {
    if (apply) apply(*spec);
  });
  El resetBtn = el("button", "btn ghost", t("tunReset"));
  resetBtn.onclick([apply] {
    if (apply) apply(TuningSpec{});
  });
  btns.append(applyBtn, resetBtn);
  p.append(btns);
  o.append(p);
  setOverlay(o);
}

void Hud::showOffroad(std::string curMap, std::string curRig, bool running,
                      std::function<void(std::string, std::string)> launch, std::function<void()> stop, std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(closeX(t("back"), back), el("h1", "", t("offroadTitle")));
  p.append(el("p", "note", t("offroadDesc")));
  auto map = std::make_shared<std::string>(std::move(curMap));
  auto rig = std::make_shared<std::string>(std::move(curRig));

  auto addSelect = [&](const std::string& label, const std::string& val, const std::vector<std::pair<std::string, std::string>>& opts, std::function<void(const std::string&)> set) {
    El row = el("div", "row");
    El sel = el("select");
    for (const auto& [k, lbl] : opts) {
      El op = el("option");
      op.value(k);
      op.textContent(lbl);
      sel.append(op);
    }
    sel.value(val);
    sel.onchange([sel, set = std::move(set)] { set(sel.value()); });
    row.append(el("label", "", label), sel);
    p.append(row);
  };
  addSelect(t("offroadMap"), *map,
            {{"mud_taiga", t("offMapTaiga")}, {"swamp_crossing", t("offMapSwamp")}, {"frozen_river", t("offMapIce")}},
            [map](const std::string& v) { *map = v; });
  addSelect(t("offroadRig"), *rig,
            {{"offroad_4x4", t("offRig4x4")}, {"offroad_6x6", t("offRig6x6")}, {"offroad_8x8", t("offRig8x8")}},
            [rig](const std::string& v) { *rig = v; });

  El btns = el("div", "row");
  El goBtn = el("button", "btn primary", "🏔️ " + t("offroadStart"));
  goBtn.onclick([map, rig, launch = std::move(launch)] {
    if (launch) launch(*map, *rig);
  });
  btns.append(goBtn);
  if (running) {
    El stopBtn = el("button", "btn ghost", t("offroadStop"));
    stopBtn.onclick([stop = std::move(stop)] {
      if (stop) stop();
    });
    btns.append(stopBtn);
  }
  p.append(btns);
  o.append(p);
  setOverlay(o);
}

void Hud::showRacing(bool isDrift, int laps, int bots, bool running,
                     std::function<void(bool, int, int)> launch, std::function<void()> stop, std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(closeX(t("back"), back), el("h1", "", t("racingTitle")));
  p.append(el("p", "note", t("racingDesc")));
  auto drift = std::make_shared<bool>(isDrift);
  auto lapCnt = std::make_shared<int>(std::clamp(laps, 1, 10));
  auto botCnt = std::make_shared<int>(std::clamp(bots, 0, 5));

  {
    El row = el("div", "row");
    El sel = el("select");
    El op0 = el("option"); op0.value("circuit"); op0.textContent(t("raceCircuit"));
    El op1 = el("option"); op1.value("drift"); op1.textContent(t("raceDrift"));
    sel.append(op0, op1);
    sel.value(*drift ? "drift" : "circuit");
    sel.onchange([sel, drift] { *drift = (sel.value() == "drift"); });
    row.append(el("label", "", t("raceMode")), sel);
    p.append(row);
  }
  {
    El row = el("div", "row");
    El val = el("span", "", jsStr(*lapCnt));
    El r = el("input");
    r.type("range"); r.set("min", "1"); r.set("max", "10"); r.set("step", "1"); r.value(jsStr(*lapCnt));
    r.oninput([r, val, lapCnt] { *lapCnt = static_cast<int>(jsNumber(r.value())); val.textContent(jsStr(*lapCnt)); });
    row.append(el("label", "", t("raceLaps")), r, val);
    p.append(row);
  }
  {
    El row = el("div", "row");
    El val = el("span", "", jsStr(*botCnt));
    El r = el("input");
    r.type("range"); r.set("min", "0"); r.set("max", "5"); r.set("step", "1"); r.value(jsStr(*botCnt));
    r.oninput([r, val, botCnt] { *botCnt = static_cast<int>(jsNumber(r.value())); val.textContent(jsStr(*botCnt)); });
    row.append(el("label", "", t("raceBots")), r, val);
    p.append(row);
  }

  El btns = el("div", "row");
  El goBtn = el("button", "btn primary", "🏎️ " + t("raceStart"));
  goBtn.onclick([drift, lapCnt, botCnt, launch = std::move(launch)] {
    if (launch) launch(*drift, *lapCnt, *botCnt);
  });
  btns.append(goBtn);
  if (running) {
    El stopBtn = el("button", "btn ghost", t("raceStop"));
    stopBtn.onclick([stop = std::move(stop)] {
      if (stop) stop();
    });
    btns.append(stopBtn);
  }
  p.append(btns);
  o.append(p);
  setOverlay(o);
}

void Hud::showTeleport() {
  El o = el("div", "overlay");
  El p = el("div", "panel narrow");
  p.append(el("h1", "", t("teleport")), el("p", "", t("teleportText")));
  const AddressPicker picker = addressPicker(AddressPickerOptions<AddressHit>{
      .placeholder = t("addressPlaceholder"),
      .loading = t("realityLoading"),
      .none = t("addressNone"),
      .load = [this] { return searchOf(loadAddresses); },
      .pick = [this](const AddressHit& hit) { run(onTeleport, hit); },
      .near = [this] { return where(); },
  });
  p.append(picker.node);
  El b = el("div", "buttons");
  El back = el("button", "btn ghost", t("back"));
  back.onclick([this] { showPause(); });
  b.append(back);
  p.append(b);
  o.append(p);
  setOverlay(o);
  picker.input.focus();
}

void Hud::showResult(const ResultSummary& r) {
  El o = el("div", "overlay");
  El p = el("div", "panel");
  p.append(el("h1", "", t("result") + ": " + r.title));
  if (r.exam) p.append(el("div", std::string("verdict ") + (r.passed ? "ok" : "bad"), t(r.passed ? "passed" : "failed")));
  const std::string km = formatUnit(r.distanceKm, Unit::Kilometer, lang(), 1);
  const std::string min = formatUnit(jsRound(r.minutes), Unit::Minute, lang());
  p.append(el("p", "", t("distance") + ": " + km + " · " + t("duration") + ": " + min + " · " + t("points") + ": " + std::to_string(r.points)));
  if (r.extra) p.append(r.extra);
  if (r.log.empty()) p.append(el("p", "", t("noFaults")));
  // group identical faults
  struct Group {
    const Violation* v = nullptr;
    int n = 0;
  };
  std::vector<Group> groups;
  for (const Violation& v : r.log) {
    Group* g = nullptr;
    for (Group& have : groups)
      if (have.v->id == v.id) g = &have;
    if (g) g->n++;
    else groups.push_back(Group{&v, 1});
  }
  auto order = [](const std::string& severity) { return severity == "fail" ? 0 : severity == "major" ? 1 : severity == "minor" ? 2 : 3; };
  std::stable_sort(groups.begin(), groups.end(), [&order](const Group& a, const Group& b) { return order(a.v->severity) < order(b.v->severity); });
  for (const Group& g : groups) {
    El f = el("div", "fault " + g.v->severity);
    El em = el("em", "", t(g.v->severity) + " · ");
    em.append(ruleNode(g.v->id));
    f.append(el("b", "", violationTitle(g.v->id, lang(), hudParts::params(g.v->data)) + (g.n > 1 ? " (" + std::to_string(g.n) + "×)" : "")), el("small", "", violationWhy(g.v->id, lang())), em);
    p.append(f);
  }
  El b = el("div", "buttons");
  // 2.1.3 (issue #2 item 5): "End the drive" pressed by mistake – the drive goes on where it was
  if (r.canContinue) {
    El go = el("button", "btn result-continue", "▶  " + t("resultContinue"));
    go.type("button");
    go.onclick([this] { run(onContinue); });
    b.append(go);
  }
  El q = el("button", std::string("btn") + (r.canContinue ? " ghost" : ""), t("menu"));
  q.onclick([this] { run(onQuit); });
  El log = el("button", "btn ghost", t("logTitle"));
  {
    // (the result to come back to: kept beside the page – what it shows more, `extra`, is of the page)
    ResultSummary kept = r;
    kept.extra = El();
    const auto summary = std::make_shared<const ResultSummary>(std::move(kept));
    log.onclick([this, summary, extra = r.extra] {
      showLog([this, summary, extra] {
        ResultSummary again = *summary;
        again.extra = extra;
        showResult(again);
      });
    });
  }
  b.append(q, log);
  if (onReplay) {
    El rp = el("button", "btn ghost", t("replay"));
    const std::function<void()> go = onReplay;
    rp.onclick(go);
    b.append(rp);
  }
  p.append(b);
  o.append(p);
  setOverlay(o);
}

/**
 * The rule a fault refers to.  A citation of the StVO is written as it is
 * in German law (left to right in every language), and each paragraph
 * opens its official text in a new tab.
 */
El Hud::ruleNode(const std::string& id) {
  const std::string* found = VIOLATION_REFS.find(id);
  const std::string ref = found ? *found : "";
  El node = el("span", "rule");
  if (startsWith(ref, "@") || ref.empty()) {
    node.textContent(violationRef(id, lang()));
    return node;
  }
  node.dir("ltr");
  for (const CitationPart& part : citationParts(ref)) {
    if (!part.url) {
      node.append(part.text);
      continue;
    }
    El a = el("a");
    a.href(*part.url);
    a.set("target", "_blank");
    a.set("rel", "noopener noreferrer");
    a.textContent(part.text);
    a.title(t("logRule"));
    node.append(a);
  }
  return node;
}

void Hud::showLog(std::function<void()> back) {
  El o = el("div", "overlay");
  El p = el("div", "panel");
  p.append(el("h1", "", t("logTitle")));
  static const std::vector<FaultEntry> none;
  const std::vector<FaultEntry>& entries = faultLog ? faultLog->entries : none;
  if (entries.empty()) p.append(el("p", "", t("logEmpty")));
  else p.append(el("p", "", t("logText")));
  const std::string locale = localeOf(lang());
  const plat::DateTimeFormat when{.dateStyle = "medium", .timeStyle = "short", .numberingSystem = "latn", .calendar = "gregory"};
  El list = el("div", "log");
  for (size_t i = entries.size(); i-- > 0;) {
    const FaultEntry& e = entries[i];
    El f = el("div", "fault " + e.severity);
    std::vector<std::string> parts;
    for (const std::string& part : {plat::formatDate(e.t, locale, when), e.street, e.mode == "free" ? t("free") : e.mode == "exam" ? t("exam") : lessonTitle(e.mode, lang())})
      if (!part.empty()) parts.push_back(part);
    const std::string where = join(parts, " · ");
    El em = el("em", "", t(e.severity) + " · ");
    em.append(ruleNode(e.id));
    f.append(el("small", "when", where), el("b", "", violationTitle(e.id, lang(), hudParts::params(e.data))), el("small", "", violationWhy(e.id, lang())), em);
    list.append(f);
  }
  p.append(list);
  El b = el("div", "buttons");
  El bb = el("button", "btn", t("back"));
  bb.onclick(back);
  b.append(bb);
  if (!entries.empty()) {
    El clear = el("button", "btn ghost", t("logClear"));
    clear.onclick([this, back] {
      if (faultLog) faultLog->clear();
      showLog(back);
    });
    b.append(clear);
  }
  p.append(b);
  o.append(p);
  setOverlay(o);
  bb.focus();
}

void Hud::showVehiclePicker() {
  const auto groups = std::make_shared<const std::vector<StageGroup>>(stageGroups());
  const VehicleDef* curDef = VEHICLES.find(settings.vehicle);
  if (!curDef) curDef = &VEHICLES.at("car");
  std::string curGroup = groupOf(curDef->kind, curDef->model);
  if (std::none_of(groups->begin(), groups->end(), [&curGroup](const StageGroup& g) { return g.id == curGroup; }) && !groups->empty()) curGroup = groups->front().id;

  El o = el("div", "overlay");
  El p = el("div", "panel veh-panel");
  const std::function<void()> backToPause = [this] { showPause(); };
  p.append(closeX(t("back"), backToPause), el("h1", "", t("changeVehicle")));

  El cats = el("div", "veh-cats");
  cats.setAttribute("role", "tablist");
  cats.setAttribute("aria-label", t("vehicle"));
  El subHead = el("div", "veh-subhead");
  El mGrid = el("div", "veh-mgrid");
  El mWrap = el("div", "veh-models");
  mWrap.append(subHead, mGrid);

  // Apply one chosen vehicle / model / tram consist and return to the drive.
  const std::function<void(const VehPickerOption&)> applyOption = [this](const VehPickerOption& opt) {
    if (opt.active) {
      showPause();
      return;
    }
    settings.vehicle = opt.kind;
    if (opt.kind == "car") settings.carModel = opt.carModel;
    else if (opt.kind == "tram") settings.tramSet = opt.tramSet;
    saveSettings(settings);
    run(onChangeVehicle, opt.kind);
  };

  // Draw the model cards of one category into `mGrid` and highlight its tab.
  const auto renderGroup = std::make_shared<std::function<void(const std::string&)>>();
  *renderGroup = [this, groups, cats, subHead, mGrid, applyOption](const std::string& gid) {
    const StageGroup* grp = nullptr;
    for (const StageGroup& g : *groups)
      if (g.id == gid) {
        grp = &g;
        break;
      }
    if (!grp) return;
    for (const El& tab : cats.querySelectorAll(".veh-cat")) {
      const bool on = tab.dataset("k") == "veh-cat-" + gid;
      tab.toggleClass("on", on);
      tab.setAttribute("aria-pressed", on ? "true" : "false");
    }
    const std::vector<VehPickerOption> opts = groupPickOptions(*grp, settings);
    subHead.replaceChildren(el("b", "", pickGroupLabel(*grp, lang())), el("span", "veh-subcount", std::to_string(opts.size())));
    mGrid.replaceChildren();
    for (const VehPickerOption& opt : opts) {
      El b = el("button", std::string("veh-mcard") + (opt.active ? " on" : ""));
      b.type("button");
      b.dataset("k", opt.key);
      b.setAttribute("aria-pressed", opt.active ? "true" : "false");
      std::string tip = opt.title;
      if (!opt.licence.empty()) tip += " · " + opt.licence;
      if (!opt.drivetrain.empty()) tip += " · " + opt.drivetrain;
      if (!opt.powerText.empty()) tip += " · " + opt.powerText;
      b.title(tip);
      b.setAttribute("aria-label", tip);
      El head = el("span", "veh-mhead");
      head.append(el("b", "veh-mname", opt.title));
      if (!opt.licence.empty()) head.append(el("span", "veh-lic", opt.licence));
      b.append(head);
      if (!opt.subtitle.empty() || !opt.drivetrain.empty() || !opt.powerText.empty()) {
        El meta = el("span", "veh-mmeta");
        if (!opt.subtitle.empty()) meta.append(el("span", "", opt.subtitle));
        if (!opt.drivetrain.empty()) meta.append(el("span", "veh-tag", opt.drivetrain));
        if (!opt.powerText.empty()) meta.append(el("span", "veh-tag", opt.powerText));
        b.append(meta);
      }
      b.onclick([applyOption, opt] { applyOption(opt); });
      mGrid.append(b);
    }
  };

  for (const StageGroup& g : *groups) {
    const std::string gid = g.id;
    const std::string label = pickGroupLabel(g, lang());
    El b = el("button", "veh-cat");
    b.type("button");
    b.dataset("k", "veh-cat-" + gid);
    b.title(label);
    b.setAttribute("aria-label", label);
    El ic = el("span", "veh-ico");
    ic.innerHTML(vehGroupIcon(gid));
    b.append(ic, el("span", "veh-cat-name", label));
    b.onclick([this, groups, renderGroup, applyOption, gid] {
      const StageGroup* grp = nullptr;
      for (const StageGroup& x : *groups)
        if (x.id == gid) {
          grp = &x;
          break;
        }
      if (!grp) return;
      const std::vector<VehPickerOption> opts = groupPickOptions(*grp, settings);
      if (opts.empty()) return;
      if (opts.size() == 1) {
        applyOption(opts[0]);
        return;
      }
      (*renderGroup)(gid);
    });
    cats.append(b);
  }

  (*renderGroup)(curGroup);

  El b = el("div", "buttons");
  El back = el("button", "btn", t("resume"));
  back.type("button");
  back.onclick([this] { showPause(); });
  b.append(back);
  p.append(cats, mWrap, b);
  o.append(p);
  setOverlay(o);
}

void Hud::showArcade() {
  if (!arcade || !arcadePanel) return;
  El o = el("div", "overlay");
  o.append(arcadePanel(*arcade));
  setOverlay(o);
}

}  // namespace fs
