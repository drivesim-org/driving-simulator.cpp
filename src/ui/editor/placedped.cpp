// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/placedped.h"

#include <algorithm>
#include <cmath>

#include "core/js.h"
#include "ui/editor/icons.h"

namespace fs::ed {

using dom::el;

PlacedPedUi::PlacedPedUi(PlacedPedHost h) : host(std::move(h)) {}

void PlacedPedUi::cancel() { tool.clear(); }

void PlacedPedUi::addTiles(const dom::El& grid, const std::function<void()>& close) {
  const dom::El b = iconButton("ed-tile", "person", t("ed.ped.add"), "", [this, close] {
    if (close) close();
    tool = "place";
    again();
  });
  b.dataset("kind", "ped");
  grid.append(b);
}

void PlacedPedUi::toolBar(const dom::El& into) {
  if (tool != "place") return;
  const dom::El bar = el("div", "ed-row ed-toolbar ed-ped-tool");
  bar.append(el("span", "", t("ed.ped.tap")));
  const dom::El modes = el("div", "ed-choices");
  for (const std::string& m : patch::placedPedModes()) {
    const dom::El b = iconButton(std::string("ed-choice ed-small") + (nextSpec.mode == m ? " on" : ""), "", t("ed.ped.mode." + m), "", [this, m] {
      nextSpec.mode = m;
      again();
    });
    b.dataset("act", "ped-mode");
    b.dataset("mode", m);
    modes.append(b);
  }
  const dom::El poses = el("div", "ed-choices");
  for (const char* ps : {"stand", "sit", "wave", "phone", "work", "umbrella"}) {
    const std::string p(ps);
    const dom::El b = iconButton(std::string("ed-choice ed-small") + (nextSpec.pose == p ? " on" : ""), "", t("ed.ped.pose." + p), "", [this, p] {
      nextSpec.pose = p;
      again();
    });
    b.dataset("act", "ped-pose");
    b.dataset("pose", p);
    poses.append(b);
  }
  const dom::El turn = iconButton("ed-step", "rotate", "", t("ed.ped.turn"), [this] {
    nextYaw = std::fmod(nextYaw + 0.7853981633974483, 6.283185307179586);
    again();
  });
  turn.dataset("act", "ped-turn");
  const dom::El no = iconButton("ed-step", "close", "", t("ed.cancel"), [this] {
    cancel();
    again();
  });
  no.dataset("act", "ped-cancel");
  bar.append(modes, poses, turn, no);
  into.append(bar);
}

bool PlacedPedUi::tapped(double x, double, double z) {
  if (tool != "place" || !host.editor) return false;
  patch::PlacedPedSpec s = nextSpec;
  s.seed = static_cast<uint32_t>((static_cast<uint64_t>(std::llround(x * 13)) ^ static_cast<uint64_t>(std::llround(z * 29)) ^ static_cast<uint64_t>(s.seed * 1664525u + 1013904223u)) & 0x7fffffffu);
  if (s.seed == 0) s.seed = 1;
  nextSpec.seed = s.seed + 1;
  const bool ok = placePed(*host.editor, x, z, nextYaw, s);
  if (host.say) host.say(ok ? t("ed.ped.placed") : t("ed.ped.notPlaced"));
  again();
  return true;
}

void PlacedPedUi::drawControls(const dom::El& into, const patch::PlacedPedSpec& spec, const std::function<void(const patch::PlacedPedSpec&)>& put) const {
  // Behaviour mode: Fixed pose | Periodic pose | Restricted zone
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-mode");
    row.append(el("label", "", t("ed.ped.mode")));
    const dom::El set = el("div", "ed-choices");
    for (const std::string& m : patch::placedPedModes()) {
      const dom::El b = iconButton(std::string("ed-choice") + (spec.mode == m ? " on" : ""), "", t("ed.ped.mode." + m), "", [spec, m, put] {
        patch::PlacedPedSpec n = spec;
        n.mode = m;
        put(n);
      });
      b.dataset("act", "ped-mode");
      b.dataset("val", m);
      set.append(b);
    }
    row.append(set);
    into.append(row);
  }
  // Pose selector
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-pose");
    row.append(el("label", "", t("ed.ped.pose")));
    const dom::El set = el("div", "ed-choices");
    for (const std::string& p : patch::placedPedPoses()) {
      const dom::El b = iconButton(std::string("ed-choice") + (spec.pose == p ? " on" : ""), "", t("ed.ped.pose." + p), "", [spec, p, put] {
        patch::PlacedPedSpec n = spec;
        n.pose = p;
        put(n);
      });
      b.dataset("act", "ped-pose");
      b.dataset("val", p);
      set.append(b);
    }
    row.append(set);
    into.append(row);
  }
  // Appearance look stepper (0..16 European civilians, 17 worker, 18 police)
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-look");
    row.append(el("label", "", t("ed.ped.look")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto stepLook = [spec, put](int d) {
      patch::PlacedPedSpec n = spec;
      n.look = (n.look + d + 19) % 19;
      put(n);
    };
    const std::string lookTxt = spec.look == 17 ? t("ed.ped.lookWorker") : spec.look == 18 ? t("ed.ped.lookPolice") : ("#" + std::to_string(spec.look + 1));
    const dom::El less = iconButton("ed-step", "", "−", "", [stepLook] { stepLook(-1); });
    const dom::El more = iconButton("ed-step", "", "+", "", [stepLook] { stepLook(1); });
    ctl.append(less, el("output", "", lookTxt), more);
    row.append(ctl);
    into.append(row);
  }
  // Periodic timing controls (used in periodic and zone pause)
  if (spec.mode == "periodic" || spec.mode == "zone") {
    if (spec.mode == "periodic") {
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "ped-interval");
      row.append(el("label", "", t("ed.ped.interval")));
      const dom::El ctl = el("div", "ed-ctl");
      const auto ch = [spec, put](double d) {
        patch::PlacedPedSpec n = spec;
        n.interval = std::clamp(n.interval + d, 3.0, 60.0);
        put(n);
      };
      ctl.append(iconButton("ed-step", "", "−", "", [ch] { ch(-2.0); }), el("output", "", jsNumberText(spec.interval) + " s"), iconButton("ed-step", "", "+", "", [ch] { ch(2.0); }));
      row.append(ctl);
      into.append(row);
    }
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-duration");
    row.append(el("label", "", t("ed.ped.duration")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto ch = [spec, put](double d) {
      patch::PlacedPedSpec n = spec;
      n.duration = std::clamp(n.duration + d, 1.0, 30.0);
      put(n);
    };
    ctl.append(iconButton("ed-step", "", "−", "", [ch] { ch(-1.0); }), el("output", "", jsNumberText(spec.duration) + " s"), iconButton("ed-step", "", "+", "", [ch] { ch(1.0); }));
    row.append(ctl);
    into.append(row);
  }
  // Vertical elevation offset (for placing people seated/standing inside vehicles or on trailer beds)
  {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-yoff");
    row.append(el("label", "", t("ed.ped.yOffset")));
    const dom::El ctl = el("div", "ed-ctl");
    const auto ch = [spec, put](double d) {
      patch::PlacedPedSpec n = spec;
      n.yOffset = std::clamp(std::round((n.yOffset + d) * 20.0) / 20.0, -0.5, 3.0);
      put(n);
    };
    ctl.append(iconButton("ed-step", "", "−", "", [ch] { ch(-0.05); }), el("output", "", jsNumberText(spec.yOffset) + " m"), iconButton("ed-step", "", "+", "", [ch] { ch(0.05); }));
    row.append(ctl);
    into.append(row);
  }
  // 3.0.0: Scripted animation timeline builder (mode == "timeline")
  if (spec.mode == "timeline") {
    const dom::El row = el("div", "ed-row");
    row.dataset("key", "ped-timeline");
    row.append(el("label", "", t("ed.ped.timeline") + " (" + std::to_string(spec.timeline.size()) + ")"));
    const dom::El set = el("div", "ed-choices");
    const dom::El addHere = iconButton("ed-choice ed-small", "", "+ " + t("ed.ped.tlAddStep"), "", [spec, put] {
      if (spec.timeline.size() >= 16) return;
      patch::PlacedPedSpec n = spec;
      const double stepIdx = static_cast<double>(n.timeline.size());
      n.timeline.push_back({spec.pose, 3.5, 0.0, -stepIdx * 1.1, 0.0});
      put(n);
    });
    addHere.dataset("act", "ped-tl-add");
    const dom::El preset = iconButton("ed-choice ed-small", "", t("ed.ped.tlPresetInspect"), "", [spec, put] {
      patch::PlacedPedSpec n = spec;
      n.timeline = {
          {"stand", 2.0, 0.0, 0.0, 0.0},
          {"peek_win", 3.5, 0.0, -1.5, -1.57},
          {"peek_hood", 4.0, -1.2, -3.0, 3.14},
          {"load_cargo", 3.5, 0.0, 0.8, 0.0},
      };
      n.loop = true;
      put(n);
    });
    preset.dataset("act", "ped-tl-preset");
    const dom::El loopBtn = iconButton(std::string("ed-choice ed-small") + (spec.loop ? " on" : ""), "", t("ed.ped.tlLoop"), "", [spec, put] {
      patch::PlacedPedSpec n = spec;
      n.loop = !n.loop;
      put(n);
    });
    loopBtn.dataset("act", "ped-tl-loop");
    set.append(addHere, preset, loopBtn);
    if (!spec.timeline.empty()) {
      const dom::El popBtn = iconButton("ed-choice ed-small", "", t("ed.ped.tlRemoveLast"), "", [spec, put] {
        patch::PlacedPedSpec n = spec;
        n.timeline.pop_back();
        put(n);
      });
      popBtn.dataset("act", "ped-tl-pop");
      set.append(popBtn);
    }
    row.append(set);
    into.append(row);
  }
  // Restricted zone controls
  if (spec.mode == "zone") {
    const dom::El srow = el("div", "ed-row");
    srow.dataset("key", "ped-shape");
    srow.append(el("label", "", t("ed.ped.shape")));
    const dom::El set = el("div", "ed-choices");
    for (const std::string& sh : patch::placedPedShapes()) {
      const dom::El b = iconButton(std::string("ed-choice") + (spec.shape == sh ? " on" : ""), "", t("ed.ped.shape." + sh), "", [spec, sh, put] {
        patch::PlacedPedSpec n = spec;
        n.shape = sh;
        put(n);
      });
      b.dataset("act", "ped-shape");
      b.dataset("val", sh);
      set.append(b);
    }
    srow.append(set);
    into.append(srow);

    if (spec.shape == "circle") {
      const dom::El row = el("div", "ed-row");
      row.dataset("key", "ped-radius");
      row.append(el("label", "", t("ed.ped.radius")));
      const dom::El ctl = el("div", "ed-ctl");
      const auto ch = [spec, put](double d) {
        patch::PlacedPedSpec n = spec;
        n.radius = std::clamp(n.radius + d, 1.0, 30.0);
        put(n);
      };
      ctl.append(iconButton("ed-step", "", "−", "", [ch] { ch(-0.5); }), el("output", "", jsNumberText(spec.radius) + " m"), iconButton("ed-step", "", "+", "", [ch] { ch(0.5); }));
      row.append(ctl);
      into.append(row);
    } else {
      for (const bool isW : {true, false}) {
        const dom::El row = el("div", "ed-row");
        row.dataset("key", isW ? "ped-width" : "ped-depth");
        row.append(el("label", "", t(isW ? "ed.ped.width" : "ed.ped.depth")));
        const dom::El ctl = el("div", "ed-ctl");
        const auto ch = [spec, isW, put](double d) {
          patch::PlacedPedSpec n = spec;
          if (isW) n.width = std::clamp(n.width + d, 1.0, 40.0);
          else n.depth = std::clamp(n.depth + d, 1.0, 40.0);
          put(n);
        };
        ctl.append(iconButton("ed-step", "", "−", "", [ch] { ch(-0.5); }), el("output", "", jsNumberText(isW ? spec.width : spec.depth) + " m"), iconButton("ed-step", "", "+", "", [ch] { ch(0.5); }));
        row.append(ctl);
        into.append(row);
      }
    }
  }
}

void PlacedPedUi::extra(const dom::El& into, const Thing& thing) {
  const std::optional<patch::PlacedPedSpec> spec = placedPedOf(thing);
  if (!spec || !host.editor) return;
  const dom::El box = el("div", "ed-box ed-ped");
  box.append(el("h4", "", t("ed.ped.title")));
  box.append(el("p", "ed-muted", t("ed.ped.about")));
  drawControls(box, *spec, [this, thing](const patch::PlacedPedSpec& next) {
    setPlacedPed(*host.editor, thing, next);
    again();
  });
  into.append(box);
}

std::vector<ShellOutline> PlacedPedUi::outlines() const {
  std::vector<ShellOutline> out;
  if (!host.editor || !host.editor->selected) return out;
  const Thing& thing = *host.editor->selected;
  const std::optional<patch::PlacedPedSpec> spec = placedPedOf(thing);
  if (!spec || spec->mode != "zone") return out;
  ShellOutline o;
  const double yaw = thing.record.at("yaw").isNumber() ? thing.record.at("yaw").number : 0.0;
  o.xz = patch::placedPedZoneOutline(thing.x, thing.z, yaw, *spec);
  o.closed = true;
  o.cls = "area";
  out.push_back(std::move(o));
  return out;
}

}  // namespace fs::ed
