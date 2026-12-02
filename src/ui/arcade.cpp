// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/arcade.ts @ v1.7.7
#include "ui/arcade.h"

#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <regex>

#include "core/date.h"
#include "core/js.h"
#include "game/clock.h"
#include "platform/intl.h"
#include "platform/plat.h"
#include "ui/closex.h"

namespace fs {

using dom::El;
using dom::el;

namespace {

/** `new Date(year, month, date, hours, minutes).getTime()`: a moment of the device's local time (the month may run over, as Date's does). */
double localMs(int year, int month, int date, int hours, int minutes) {
  const double asUtc = utcMs(year, month, date, hours, minutes);
  // (the zone's offset at that moment – asked twice, so that a moment beside a change of summer time is right)
  double ms = asUtc + plat::timezoneOffsetMin(asUtc) * 60000;
  ms = asUtc + plat::timezoneOffsetMin(ms) * 60000;
  return ms;
}

std::string pad2(int n) {
  char b[16];
  std::snprintf(b, sizeof b, "%02d", n);
  return b;
}

}  // namespace

std::string localInput(double ms) {
  const DateFields d = plat::localFields(ms);
  return std::to_string(d.year) + "-" + pad2(d.month + 1) + "-" + pad2(d.date) + "T" + pad2(d.hours) + ":" + pad2(d.minutes);
}

double fromLocalInput(const std::string& v) {
  static const std::regex re(R"(^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}))");
  std::smatch m;
  if (!std::regex_search(v, m, re)) return std::numeric_limits<double>::quiet_NaN();
  return localMs(std::stoi(m[1]), std::stoi(m[2]) - 1, std::stoi(m[3]), std::stoi(m[4]), std::stoi(m[5]));
}

double atHour(double fromMs, int hour, int dayOffset) {
  const DateFields d = plat::localFields(fromMs);
  return localMs(d.year, d.month, d.date + dayOffset, hour, 0);
}

std::string clockBadge(double ms, double rate, const std::string& locale) {
  std::string s;
  try {
    s = plat::formatDate(ms, locale, {.weekday = "short", .day = "numeric", .month = "numeric", .hour = "2-digit", .minute = "2-digit"});
  } catch (const plat::IntlError&) {
    // (d.toISOString().slice(0, 16).replace('T', ' '))
    const DateFields u = utcFields(ms);
    s = std::to_string(u.year) + "-" + pad2(u.month + 1) + "-" + pad2(u.date) + " " + pad2(u.hours) + ":" + pad2(u.minutes);
  }
  return rate > 1 ? s + " · " + jsStr(rate) + "×" : s;
}

El arcadePanel(ArcadeHost& hostRef) {
  // (the panel's handlers outlive this call: they hold the host by pointer – the game's, which lives as long as the HUD)
  ArcadeHost* host = &hostRef;
  const auto t = [host](const std::string& key) { return host->t(key, {}); };
  El p = el("div", "panel narrow arcade");
  El head = el("h1", "", t("arcadeTitle"));
  p.append(closeX(t("resume"), [host] { host->close(); }), head, el("p", "note", t("arcadeHint")));

  // --- the simulator's chores left out ---
  El easy = el("div", "arc-block");
  easy.append(el("b", "", t("arcadeEasy")));
  const auto toggle = [easy](const std::string& label, bool on, std::function<void(bool)> set) {
    El row = el("label", "row arc-toggle");
    El c = el("input");
    c.type("checkbox");
    c.checked(on);
    c.onchange([c, set] { set(c.checked()); });
    row.append(c, el("span", "", label));
    easy.append(row);
  };
  toggle(t("arcadeDrive"), host->arcadeDrive(), [host](bool v) { host->setArcadeDrive(v); });
  easy.append(el("small", "", t("arcadeDriveNote")));
  toggle(t("evenRoads"), host->evenRoads(), [host](bool v) { host->setEvenRoads(v); });
  // 2.1.3: the fuel simulation (opt-in – also in the settings)
  if (host->fuelSim && host->setFuelSim) {
    toggle(t("fuelSim"), host->fuelSim(), [host](bool v) { host->setFuelSim(v); });
    easy.append(el("small", "", t("fuelSimNote")));
  }
  p.append(easy);

  // --- the moment ---
  El when = el("div", "arc-block");
  when.append(el("b", "", t("arcadeTime")));
  El now = el("small", "arc-now", clockBadge(host->clockMs(), 1, host->locale()));
  El input = el("input");
  input.type("datetime-local");
  input.value(localInput(host->clockMs()));
  input.setAttribute("aria-label", t("arcadeTime"));
  auto rateButtons = std::make_shared<std::vector<std::pair<double, El>>>();
  El back = el("button", "btn", t("arcadeNow"));
  const std::function<void()> refresh = [host, now, input, rateButtons, back, t] {
    now.textContent(host->real() ? clockBadge(host->clockMs(), 1, host->locale()) + " · " + t("arcadeReal") : clockBadge(host->clockMs(), host->rate(), host->locale()));
    input.value(localInput(host->clockMs()));
    for (const auto& [r, b] : *rateButtons) b.toggleClass("on", r == host->rate());
    back.disabled(host->real() && host->rate() == 1);
  };
  input.onchange([host, input, refresh] {
    const double ms = fromLocalInput(input.value());
    if (std::isfinite(ms)) host->setTime(ms);
    refresh();
  });
  El chips = el("div", "arc-chips");
  const auto chip = [chips, host, refresh](const std::string& label, std::function<double()> ms) {
    El b = el("button", "btn ghost chip", label);
    b.type("button");
    b.onclick([host, refresh, ms] {
      host->setTime(ms());
      refresh();
    });
    chips.append(b);
  };
  const auto base = [host] { return host->clockMs(); };
  chip(t("arcadeMorning"), [base] { return atHour(base(), 8); });
  chip(t("arcadeNoon"), [base] { return atHour(base(), 12); });
  chip(t("arcadeEvening"), [base] { return atHour(base(), 18); });
  chip(t("arcadeNight"), [base] { return atHour(base(), 23); });
  chip(t("arcadeTomorrow"), [base] { return base() + 24 * 3600 * 1000.0; });
  back.type("button");
  back.onclick([host, refresh] {
    host->setTime(std::nullopt);
    refresh();
  });
  when.append(now, input, chips, back);
  p.append(when);

  // --- the speed of time (the autopilot driving, or the player) ---
  El speed = el("div", "arc-block");
  speed.append(el("b", "", t("arcadeSpeed")), el("small", "", t("arcadeSpeedAny")));
  El rates = el("div", "arc-chips");
  for (const double r : RATES) {
    El b = el("button", "btn ghost chip", jsStr(r) + "×");
    b.type("button");
    b.dataset("rate", jsStr(r));
    b.onclick([host, refresh, r] {
      host->setRate(r);
      refresh();
    });
    rateButtons->push_back({r, b});
    rates.append(b);
  }
  speed.append(rates);
  p.append(speed);

  // --- the season and the weather (also in the settings) ---
  const auto choice = [p](const std::string& title, const std::vector<std::pair<std::string, std::string>>& list, const std::string& chosen, std::function<void(const std::string&)> set) {
    El block = el("div", "arc-block");
    block.append(el("b", "", title));
    El row = el("div", "arc-chips");
    auto buttons = std::make_shared<std::vector<El>>();
    for (const auto& [v, name] : list) {
      El b = el("button", "btn ghost chip", name);
      b.type("button");
      b.toggleClass("on", chosen == v);
      b.onclick([set, v, b, buttons] {
        set(v);
        for (const El& o : *buttons) o.toggleClass("on", o == b);
      });
      buttons->push_back(b);
      row.append(b);
    }
    block.append(row);
    p.append(block);
  };
  choice(t("season"), host->seasons(), host->season(), [host](const std::string& v) { host->setSeason(v); });
  choice(t("weather"), host->weathers(), host->weather(), [host](const std::string& v) { host->setWeather(v); });

  El close = el("div", "buttons");
  El ok = el("button", "btn", t("resume"));
  ok.type("button");
  ok.onclick([host] { host->close(); });
  close.append(ok);
  p.append(close);
  refresh();
  return p;
}

}  // namespace fs
