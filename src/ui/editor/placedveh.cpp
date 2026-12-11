// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/placedveh.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "core/js.h"
#include "ui/editor/icons.h"

namespace fs::ed {

using dom::el;

namespace {

constexpr std::array<int, 7> PAINT_SWATCHES = {
    0xf4f4f0,  // Candy White
    0x224a84,  // Deep Blue
    0xa82828,  // Tornado Red
    0x2d3238,  // Anthracite
    0x366240,  // Forest Green
    0xc7921e,  // Taxi / Amber
    0x8c96a0,  // Reflex Silver
};

constexpr std::array<const char*, 6> DOOR_LABELS = {"FL", "FR", "RL", "RR", "Hood", "Rear"};

}  // namespace

PlacedVehUi::PlacedVehUi(PlacedVehHost h) : host(std::move(h)) {}

void PlacedVehUi::cancel() { tool.clear(); }

void PlacedVehUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  const dom::El b = iconButton("ed-tile", "car", t("ed.veh.add"), "", [this, close] {
    if (close) close();
    tool = "place";
    again();
  });
  b.dataset("kind", "veh");
  grid.append(b);
}

void PlacedVehUi::toolBar(const dom::El& into) {
  if (tool != "place") return;
  const dom::El bar = el("div", "ed-row ed-toolbar ed-veh-tool");
  bar.append(el("span", "", t("ed.veh.tap")));
  const dom::El models = el("div", "ed-choices");
  for (const char* m : {"passat_b5_gp", "golf4", "kastenwagen", "t4", "trailer"}) {
    const std::string ms(m);
    const dom::El b = iconButton(std::string("ed-choice ed-small") + (nextSpec.model == ms ? " on" : ""), "", t("ed.veh.model." + ms), "", [this, ms] {
      nextSpec.model = ms;
      again();
    });
    b.dataset("act", "veh-model");
    b.dataset("model", ms);
    models.append(b);
  }
  const dom::El turn = iconButton("ed-step", "rotate", "", t("ed.veh.turn"), [this] {
    nextYaw = std::fmod(nextYaw + 0.7853981633974483, 6.283185307179586);
    again();
  });
  turn.dataset("act", "veh-turn");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    cancel();
    again();
  });
  no.dataset("act", "veh-cancel");
  bar.append(models, turn, no);
  into.append(bar);
}

bool PlacedVehUi::tapped(double x, double, double z) {
  if (tool != "place" || !host.editor) return false;
  const bool ok = placeVeh(*host.editor, x, z, nextYaw, nextSpec);
  if (host.say) host.say(ok ? t("ed.veh.placed") : t("ed.veh.notPlaced"));
  again();
  return true;
}

void PlacedVehUi::extra(const dom::El& into, const Thing& thing) {
  const std::optional<patch::PlacedVehSpec> opt = placedVehOf(thing);
  if (!opt || !host.editor) return;
  const patch::PlacedVehSpec spec = *opt;
  const auto put = [this, thing](const patch::PlacedVehSpec& next) {
    setPlacedVeh(*host.editor, thing, next);
    again();
  };

  const dom::El box = el("div", "ed-box ed-veh");
  box.append(el("h4", "", t("ed.veh.title")));

  // 1. Model selector
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-model");
    row.append(el("label", "", t("ed.veh.model")));
    const dom::El set = el("div", "ed-choices");
    for (const std::string& m : patch::placedVehModels()) {
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (spec.model == m ? " on" : ""), "", t("ed.veh.model." + m), "", [spec, m, put] {
        patch::PlacedVehSpec n = spec;
        n.model = m;
        put(n);
      });
      b.dataset("act", "veh-model");
      b.dataset("val", m);
      set.append(b);
    }
    row.append(set);
    box.append(row);
  }

  // 2. Paint colour swatches
  if (spec.model != "trailer") {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-paint");
    row.append(el("label", "", t("ed.veh.paint")));
    const dom::El set = el("div", "ed-choices");
    for (const int hex : PAINT_SWATCHES) {
      char css[16];
      std::snprintf(css, sizeof css, "#%06x", hex);
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (spec.paint == hex ? " on" : ""), "", "●", css, [spec, hex, put] {
        patch::PlacedVehSpec n = spec;
        n.paint = hex;
        put(n);
      });
      b.style("color", css);
      b.dataset("act", "veh-paint");
      set.append(b);
    }
    row.append(set);
    box.append(row);
  }

  // 3. Openable doors (FL, FR/sliding, RL, RR, Hood, Trunk/Tailgate + Open All / Close All)
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-doors");
    row.append(el("label", "", t("ed.veh.doors")));
    const dom::El set = el("div", "ed-choices");
    const int startIdx = spec.model == "trailer" ? 5 : 0;
    for (int i = startIdx; i < 6; i++) {
      const bool isOpen = ((spec.doors >> i) & 1u) != 0;
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (isOpen ? " on" : ""), "", DOOR_LABELS[static_cast<size_t>(i)], "", [spec, i, put] {
        patch::PlacedVehSpec n = spec;
        n.doors ^= (1u << i);
        put(n);
      });
      b.dataset("act", "veh-door");
      b.dataset("idx", std::to_string(i));
      set.append(b);
    }
    if (spec.model != "trailer") {
      const bool allOpen = (spec.doors & 63u) == 63u;
      const dom::El allBtn = iconButton("ed-choice ed-small", "", t(allOpen ? "ed.veh.closeAll" : "ed.veh.openAll"), "", [spec, allOpen, put] {
        patch::PlacedVehSpec n = spec;
        n.doors = allOpen ? 0u : 63u;
        put(n);
      });
      allBtn.dataset("act", "veh-doors-all");
      set.append(allBtn);
    }
    row.append(set);
    box.append(row);
  }

  // 4. Trailer tarp selector (Full / Partial / Removed)
  if (spec.model == "trailer") {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-tarp");
    row.append(el("label", "", t("ed.veh.tarp")));
    const dom::El set = el("div", "ed-choices");
    const char* labels[3] = {"ed.veh.tarp.0", "ed.veh.tarp.1", "ed.veh.tarp.2"};
    for (int m = 0; m < 3; m++) {
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (spec.tarp == m ? " on" : ""), "", t(labels[m]), "", [spec, m, put] {
        patch::PlacedVehSpec n = spec;
        n.tarp = m;
        put(n);
      });
      b.dataset("act", "veh-tarp");
      b.dataset("val", std::to_string(m));
      set.append(b);
    }
    row.append(set);
    box.append(row);
  }

  // 5. Cargo placement (trunk / cabin / hood / roof / bed + item kind)
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-cargo");
    row.append(el("label", "", t("ed.veh.cargo")));
    const dom::El slots = el("div", "ed-choices");
    for (const std::string& sl : patch::placedCargoSlots()) {
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (cargoSlot == sl ? " on" : ""), "", t("ed.veh.slot." + sl), "", [this, sl] {
        cargoSlot = sl;
        again();
      });
      b.dataset("act", "veh-cargo-slot");
      slots.append(b);
    }
    const dom::El kinds = el("div", "ed-choices");
    for (const std::string& kd : patch::placedCargoKinds()) {
      const dom::El b = iconButton(std::string("ed-choice ed-small") + (cargoKind == kd ? " on" : ""), "", t("ed.veh.cargo." + kd), "", [this, kd] {
        cargoKind = kd;
        again();
      });
      b.dataset("act", "veh-cargo-kind");
      kinds.append(b);
    }
    const dom::El acts = el("div", "ed-choices");
    const dom::El addBtn = iconButton("ed-choice ed-small", "", "+ " + t("ed.veh.cargoAdd") + " (" + std::to_string(spec.cargo.size()) + ")", "", [this, spec, put] {
      if (spec.cargo.size() >= 16) return;
      patch::PlacedVehSpec n = spec;
      n.cargo.push_back({cargoSlot, cargoKind});
      put(n);
    });
    addBtn.dataset("act", "veh-cargo-add");
    acts.append(addBtn);
    if (!spec.cargo.empty()) {
      const dom::El clr = iconButton("ed-choice ed-small", "", t("ed.veh.cargoClear"), "", [spec, put] {
        patch::PlacedVehSpec n = spec;
        n.cargo.clear();
        put(n);
      });
      clr.dataset("act", "veh-cargo-clear");
      acts.append(clr);
    }
    row.append(slots, kinds, acts);
    box.append(row);
  }

  // 6. Quick-place people inside or peeking into this vehicle
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "veh-people");
    row.append(el("label", "", t("ed.veh.placePed")));
    const dom::El set = el("div", "ed-choices");
    const auto addPedBtn = [&](const char* labelKey, const std::string& spot, const std::string& pose) {
      const dom::El b = iconButton("ed-choice ed-small", "", t(labelKey), "", [this, thing, spot, pose] {
        const bool ok = placePedAtVeh(*host.editor, thing, spot, pose);
        if (host.say) host.say(ok ? t("ed.ped.placed") : t("ed.ped.notPlaced"));
        again();
      });
      b.dataset("act", "veh-ped-" + spot);
      set.append(b);
    };
    if (spec.model != "trailer") {
      addPedBtn("ed.veh.pedSeat", "seat_fl", "sit_car");
      addPedBtn("ed.veh.pedPeekWin", "peek_win", "peek_win");
      addPedBtn("ed.veh.pedPeekHood", "peek_hood", "peek_hood");
    }
    if (spec.model == "kastenwagen" || spec.model == "t4" || spec.model == "trailer") {
      addPedBtn("ed.veh.pedStandVan", "van_bay", "stand_van");
      addPedBtn("ed.veh.pedCrouchVan", "van_bay", "crouch_van");
    }
    row.append(set);
    box.append(row);
  }

  into.append(box);
}

}  // namespace fs::ed
