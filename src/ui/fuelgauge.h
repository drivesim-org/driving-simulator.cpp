// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/fuelgauge.ts @ v1.7.7
/**
 * The fuel gauge of the HUD's dashboard strip: a pump, and beside it a bar
 * that shows how full the tank is – amber and the pump lit, as the lamp of
 * an instrument cluster, once the reserve is reached.  A vehicle without a
 * tank (the tram, on foot) shows none.  The exact amount is shown as a
 * percentage beside the bar ("9.5%", and to three decimals in the tooltip
 * and the accessible name: "Fuel — 9.536%").
 *
 * 2.1.3 (issue #2): the tooltip and the accessible name are rounded as the amount beside the bar
 * ("Fuel — 62%", "9.5%" in the reserve – three decimals said nothing a player could use) and say
 * whether the fuel simulation is on: "Fuel — 62% · fuel consumption off".
 * 2.2.0 (issue #3 item 2): no decimal below 10 % either ("10%", not "9.5%").
 * 2.2.2: on hover/tooltip the precise value with 3 decimals is shown.
 */
#pragma once

#include <optional>
#include <string>

#include "platform/dom.h"

namespace fs {

/** The tank's share (0 … 1) as a percentage to three decimals: "9.536". */
std::string fuelPercent(double share);

/** 2.1.3: the tank's share as the gauge shows it – 2.2.0 (issue #3 item 2): whole percent always ("62%", "10%", "0%"). */
std::string fuelShown(double share);

/** Tooltip with precise value (3 decimals) for the fuel gauge. */
std::string fuelTooltip(double share, bool low, bool burning,
                        const std::string& title, const std::string& lowTitle,
                        const std::string& onText, const std::string& offText);

class FuelGauge {
 public:
  const dom::El el;

  /** (2.1.3: `onText`, `offText`: what the tooltip says of the fuel simulation – "fuel consumption on" / "… off") */
  FuelGauge(const std::string& title, const std::string& lowTitle, const std::string& onText = "", const std::string& offText = "");

  /** How full the tank is (0 … 1; none: no tank), and whether the reserve is reached – 2.1.3: and whether fuel is burnt (`burning`). */
  void update(std::optional<double> share, bool low, bool burning = true);

 private:
  dom::El bar;
  dom::El amount;
  std::string shown;
  const std::string title;
  const std::string lowTitle;
  const std::string onText;
  const std::string offText;
};

}  // namespace fs
