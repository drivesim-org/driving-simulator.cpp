// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui game reality geo i18n core platform
// Origin: tests/ui/arcade.test.ts @ v1.7.7
/**
 * The arcade panel's arithmetic: a moment as the date-and-time field shows
 * it and back, the quick choices of an hour, the clock in the HUD.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <string>

#include "platform/plat.h"
#include "ui/arcade.h"

using namespace fs;

/** `new Date(y, m, d, h, mi).getTime()` – the way the panel itself reads a field */
static double local(int y, int m, int d, int h, int mi) {
  char b[32];
  std::snprintf(b, sizeof b, "%04d-%02d-%02dT%02d:%02d", y, m + 1, d, h, mi);
  return fromLocalInput(b);
}

int main() {
  // a moment and the date-and-time field: there and back
  {
    const double ms = local(2026, 10, 20, 17, 30);
    const DateFields f = plat::localFields(ms);
    assert(f.year == 2026 && f.month == 10 && f.date == 20 && f.hours == 17 && f.minutes == 30);
    assert(localInput(ms) == "2026-11-20T17:30");
    assert(fromLocalInput("2026-11-20T17:30") == ms);
    assert(std::isnan(fromLocalInput("")));
    assert(std::isnan(fromLocalInput("tomorrow")));
  }

  // the quick choices: an hour of the same day, or of a day later
  {
    const double from = local(2026, 10, 20, 9, 41);
    assert(atHour(from, 18) == local(2026, 10, 20, 18, 0));
    assert(atHour(from, 8, 1) == local(2026, 10, 21, 8, 0));
    // (over the end of a month)
    assert(atHour(local(2026, 10, 30, 22, 5), 8, 1) == local(2026, 11, 1, 8, 0));
  }

  // the clock in the HUD names the day and the hour, and how much faster the time runs
  {
    const double ms = local(2026, 10, 20, 17, 30);
    const std::string plain = clockBadge(ms, 1, "de-DE");
    assert(plain.find("17:30") != std::string::npos);
    const std::string fast = clockBadge(ms, 4, "de-DE");
    assert(fast.size() > 3 && fast.substr(fast.size() - std::string("4×").size()) == "4×");
    assert(plain.find("×") == std::string::npos);
  }

  std::puts("arcade_test: ok");
  return 0;
}
