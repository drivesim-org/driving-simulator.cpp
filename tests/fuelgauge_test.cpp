// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui reality geo i18n core platform
// Origin: tests/ui/fuelgauge.test.ts @ v1.7.7
/**
 * The fuel amount as a percentage (src/ui/fuelgauge.ts): three decimals, clipped to 0 … 100 –
 * and (2.1.3) the gauge's tooltip rounded, saying whether the fuel simulation is on.
 */
#include <cassert>
#include <cmath>
#include <cstdio>
#include <optional>
#include <string>

#include "ui/fuelgauge.h"

using namespace fs;

int main() {
  // the tank's share is a percentage to three decimals
  assert(fuelPercent(0.09536) == "9.536");
  assert(fuelPercent(1) == "100.000");
  assert(fuelPercent(0.5) == "50.000");
  assert(fuelPercent(0) == "0.000");
  assert(fuelPercent(0.3333333) == "33.333");

  // a share outside 0 … 1 is clipped, never a negative or over 100 %
  assert(fuelPercent(-1) == "0.000");
  assert(fuelPercent(2) == "100.000");
  assert(fuelPercent(NAN) == "0.000");

  // 2.1.3: the gauge shows whole percent (one decimal below 10 %) – also in its tooltip, which says whether fuel is burnt
  assert(fuelShown(0.62089) == "62%");
  assert(fuelShown(0.09536) == "9.5%");
  assert(fuelShown(1) == "100%");
  assert(fuelShown(-1) == "0.0%");
  {
    FuelGauge g("Fuel", "Fuel low", "fuel consumption on", "fuel consumption off");
    assert(g.el.hidden());
    g.update(0.62089, false, false);
    assert(!g.el.hidden());
    assert(g.el.get("title") == "Fuel — 62% · fuel consumption off");
    assert(g.el.getAttribute("aria-label") == g.el.get("title"));
    assert(g.el.get("title").find("62.089") == std::string::npos);
    g.update(0.09536, true, true);
    assert(g.el.get("title") == "Fuel low — 9.5% · fuel consumption on");
    g.update(std::nullopt, false, true);
    assert(g.el.hidden());
  }

  std::puts("fuelgauge_test: ok");
  return 0;
}
