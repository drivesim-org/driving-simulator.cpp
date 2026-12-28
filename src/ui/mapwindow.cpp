// SPDX-License-Identifier: AGPL-3.0-only
// Origin: src/ui/mapwindow.ts @ v1.7.7
#include "ui/mapwindow.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <memory>

#include "core/js.h"
#include "platform/json.h"
#include "platform/observers.h"
#include "platform/plat.h"

namespace fs {

using dom::El;

namespace {

const char* const EXPAND_SVG =
    "<svg viewBox=\"0 0 20 20\" width=\"16\" height=\"16\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
    "<path d=\"M3 8V3h5M17 8V3h-5M3 12v5h5M17 12v5h-5\"/></svg>";

const char* const RESTORE_SVG =
    "<svg viewBox=\"0 0 20 20\" width=\"16\" height=\"16\" aria-hidden=\"true\" fill=\"none\" stroke=\"currentColor\" stroke-width=\"2\" stroke-linecap=\"round\" stroke-linejoin=\"round\">"
    "<path d=\"M8 3v5H3M12 3v5h5M8 17v-5H3M12 17v-5h5\"/></svg>";

double parsePxStyle(const std::string& s, double fallback) {
  if (s.empty()) return fallback;
  char* end = nullptr;
  const double v = std::strtod(s.c_str(), &end);
  return (end != s.c_str() && std::isfinite(v)) ? v : fallback;
}

dom::Rect resolveBoundsRect(const dom::El& panel, const dom::El& bounds) {
  const El host = bounds ? bounds : (panel ? panel.closest(".bigmap") : El());
  dom::Rect br = host ? host.getBoundingClientRect() : dom::Rect{};
  if (br.width <= 10.0) br.width = plat::innerWidth();
  if (br.height <= 10.0) br.height = plat::innerHeight();
  return br;
}

void resolvePanelSize(const dom::El& panel, double& outW, double& outH) {
  const dom::Rect pr = panel.getBoundingClientRect();
  const bool folded = panel.hasClass("bm-folded");
  outW = pr.width > 10.0 ? pr.width : 280.0;
  outH = pr.height > 10.0 ? pr.height : (folded ? 48.0 : 220.0);
}

}  // namespace

void clampMovedWindow(const dom::El& panel, const dom::El& bounds) {
  if (!panel || !panel.hasClass("bm-moved") || panel.hasClass("bm-expanded")) return;
  const dom::Rect br = resolveBoundsRect(panel, bounds);
  const dom::Rect pr = panel.getBoundingClientRect();
  double pW = 0.0, pH = 0.0;
  resolvePanelSize(panel, pW, pH);
  const double curLeft = parsePxStyle(panel.style("left"), pr.left);
  const double curTop = parsePxStyle(panel.style("top"), pr.top);
  const double minL = br.left + 8.0;
  const double maxL = std::max(minL, br.left + br.width - pW - 8.0);
  const double minT = br.top + 8.0;
  const double maxT = std::max(minT, br.top + br.height - pH - 8.0);
  const double clampedL = std::clamp(curLeft, minL, maxL);
  const double clampedT = std::clamp(curTop, minT, maxT);
  panel.style("left", toFixed(clampedL, 1) + "px");
  panel.style("top", toFixed(clampedT, 1) + "px");
}

void resetMovedWindow(const dom::El& panel, const std::string& persistKey) {
  if (panel) {
    panel.removeClass("bm-moved");
    panel.removeClass("bm-dragging");
    panel.style("left", "");
    panel.style("top", "");
  }
  if (!persistKey.empty()) {
    plat::localStorage().removeItem(persistKey);
  }
}

void makeWindowDraggable(const dom::El& panel, const dom::El& handle, const dom::El& bounds,
                         const std::string& persistKey, bool showGrip) {
  if (!panel || !handle) return;
  handle.addClass("bm-drag-handle");
  if (showGrip && !handle.querySelector(".bm-win-grip")) {
    El grip = dom::el("span");
    grip.className("bm-win-grip");
    grip.textContent("⋮⋮");
    grip.setAttribute("aria-hidden", "true");
    handle.prepend(grip);
  }

  // Restore saved window position (or keep existing moved position clamped within bounds)
  if (!panel.hasClass("bm-expanded")) {
    if (panel.hasClass("bm-moved")) {
      clampMovedWindow(panel, bounds);
    } else if (!persistKey.empty()) {
      const auto raw = plat::localStorage().getItem(persistKey);
      Json j;
      if (raw && Json::parse(*raw, j) && j.isObject() &&
          j.has("x") && j.at("x").isNumber() && j.has("y") && j.at("y").isNumber()) {
        const double rx = std::clamp(j.at("x").number, 0.0, 0.98);
        const double ry = std::clamp(j.at("y").number, 0.0, 0.98);
        const dom::Rect br = resolveBoundsRect(panel, bounds);
        panel.addClass("bm-moved");
        panel.style("left", toFixed(br.left + rx * br.width, 1) + "px");
        panel.style("top", toFixed(br.top + ry * br.height, 1) + "px");
        clampMovedWindow(panel, bounds);
      }
    }
  }

  struct DragState {
    bool active = false;
    int pointerId = -1;
    double startX = 0.0;
    double startY = 0.0;
    double boxLeft = 0.0;
    double boxTop = 0.0;
    double moved = 0.0;
    double lastTapMs = 0.0;
    double lastLeft = 0.0;
    double lastTop = 0.0;
  };
  auto st = std::make_shared<DragState>();

  handle.on("pointerdown", [st, panel, handle, bounds](dom::Event& e) {
    if (panel.hasClass("bm-expanded")) return;
    if (e.button > 0) return;
    const El tgt = e.target();
    if (tgt && tgt.closest("button, input, select, textarea, a, label")) return;
    e.preventDefault();
    e.stopPropagation();
    handle.setPointerCapture(e.pointerId);
    const dom::Rect pr = panel.getBoundingClientRect();
    const dom::Rect br = resolveBoundsRect(panel, bounds);
    st->active = true;
    st->pointerId = e.pointerId;
    st->startX = e.clientX;
    st->startY = e.clientY;
    st->boxLeft = panel.hasClass("bm-moved") ? parsePxStyle(panel.style("left"), pr.left)
                                             : (pr.width > 1.0 ? pr.left : br.left + 8.0);
    st->boxTop = panel.hasClass("bm-moved") ? parsePxStyle(panel.style("top"), pr.top)
                                            : (pr.height > 1.0 ? pr.top : br.top + 8.0);
    st->lastLeft = st->boxLeft;
    st->lastTop = st->boxTop;
    st->moved = 0.0;
  });

  handle.on("pointermove", [st, panel, bounds](dom::Event& e) {
    if (!st->active || e.pointerId != st->pointerId) return;
    const double dx = e.clientX - st->startX;
    const double dy = e.clientY - st->startY;
    st->moved = std::max(st->moved, std::hypot(dx, dy));
    if (st->moved < 4.0) return;
    e.preventDefault();
    e.stopPropagation();
    panel.addClass("bm-moved");
    panel.addClass("bm-dragging");
    const dom::Rect br = resolveBoundsRect(panel, bounds);
    double pW = 0.0, pH = 0.0;
    resolvePanelSize(panel, pW, pH);
    const double minL = br.left + 8.0;
    const double maxL = std::max(minL, br.left + br.width - pW - 8.0);
    const double minT = br.top + 8.0;
    const double maxT = std::max(minT, br.top + br.height - pH - 8.0);
    const double nextL = std::clamp(st->boxLeft + dx, minL, maxL);
    const double nextT = std::clamp(st->boxTop + dy, minT, maxT);
    st->lastLeft = nextL;
    st->lastTop = nextT;
    panel.style("left", toFixed(nextL, 1) + "px");
    panel.style("top", toFixed(nextT, 1) + "px");
  });

  const dom::Handler endDrag = [st, panel, bounds, persistKey](dom::Event& e) {
    if (!st->active || e.pointerId != st->pointerId) return;
    st->active = false;
    st->pointerId = -1;
    panel.removeClass("bm-dragging");
    if (st->moved >= 4.0) {
      e.preventDefault();
      e.stopPropagation();
      st->lastTapMs = 0.0;
      if (!persistKey.empty()) {
        const dom::Rect br = resolveBoundsRect(panel, bounds);
        const double rx = br.width > 1.0 ? std::clamp((st->lastLeft - br.left) / br.width, 0.0, 0.98) : 0.02;
        const double ry = br.height > 1.0 ? std::clamp((st->lastTop - br.top) / br.height, 0.0, 0.98) : 0.10;
        Json j = Json::makeObject();
        j.set("x", rx);
        j.set("y", ry);
        plat::localStorage().setItem(persistKey, j.stringify());
      }
    } else if (panel.hasClass("bm-moved")) {
      const double now = plat::nowMs();
      if (st->lastTapMs > 0.0 && (now - st->lastTapMs) < 360.0) {
        resetMovedWindow(panel, persistKey);
        st->lastTapMs = 0.0;
      } else {
        st->lastTapMs = now;
      }
    }
  };
  handle.on("pointerup", endDrag);
  handle.on("pointercancel", endDrag);
}

dom::El foldButton(const dom::El& panel, const dom::El& head, std::function<std::string(bool folded)> label) {
  El b = dom::el("button");
  b.type("button");
  b.className("bm-x bm-fold");
  const std::function<void()> show = [b, panel, label] {
    const bool folded = panel.hasClass("bm-folded");
    b.textContent(folded ? "▸" : "▾");
    b.title(label(folded));
    b.setAttribute("aria-label", label(folded));
    b.setAttribute("aria-expanded", folded ? "false" : "true");
  };
  b.onclick([panel, head, show] {
    if (!panel.hasClass("bm-folded") && panel.hasClass("bm-expanded")) {
      panel.removeClass("bm-expanded");
      El exp = head.querySelector(".bm-expand");
      if (exp) {
        exp.innerHTML(EXPAND_SVG);
        exp.setAttribute("aria-pressed", "false");
      }
    }
    panel.toggleClass("bm-folded");
    show();
    if (panel.hasClass("bm-moved")) clampMovedWindow(panel, panel.closest(".bigmap"));
  });
  show();
  // (before the close button, if the row has one)
  El close = head.querySelector(".bm-x:not(.bm-fold):not(.bm-expand)");
  if (close) close.before(b);
  else head.append(b);
  return b;
}

dom::El expandButton(const dom::El& panel, const dom::El& head,
                     std::function<std::string(bool expanded)> label,
                     std::function<void(bool expanded)> onToggle) {
  El b = dom::el("button");
  b.type("button");
  b.className("bm-x bm-expand");
  const std::function<void()> show = [b, panel, label] {
    const bool expanded = panel.hasClass("bm-expanded");
    b.innerHTML(expanded ? RESTORE_SVG : EXPAND_SVG);
    b.title(label(expanded));
    b.setAttribute("aria-label", label(expanded));
    b.setAttribute("aria-pressed", expanded ? "true" : "false");
  };
  b.onclick([panel, head, show, onToggle] {
    const bool next = !panel.hasClass("bm-expanded");
    panel.toggleClass("bm-expanded", next);
    if (next) {
      panel.removeClass("bm-folded");
      panel.style("width", "");
      panel.style("maxHeight", "");
      El fold = head.querySelector(".bm-fold");
      if (fold) {
        fold.textContent("▾");
        fold.setAttribute("aria-expanded", "true");
      }
    } else if (panel.hasClass("bm-moved")) {
      clampMovedWindow(panel, panel.closest(".bigmap"));
    }
    show();
    if (onToggle) onToggle(next);
  });
  show();
  // Place right before the fold button (or close button if there is no fold button)
  El anchor = head.querySelector(".bm-fold");
  if (!anchor) anchor = head.querySelector(".bm-x:not(.bm-expand)");
  if (anchor) anchor.before(b);
  else head.append(b);
  return b;
}

void addWindowControls(const dom::El& panel, const dom::El& head, const dom::El& bounds, const std::string& persistKey,
                       const std::string& foldLabel, const std::string& unfoldLabel,
                       const std::string& expandLabel, const std::string& restoreLabel) {
  panel.addClass("bm-winctl");
  head.addClass("bm-win-head");
  foldButton(panel, head, [foldLabel, unfoldLabel](bool folded) { return folded ? unfoldLabel : foldLabel; });
  expandButton(panel, head, [expandLabel, restoreLabel](bool expanded) { return expanded ? restoreLabel : expandLabel; });
  makeWindowDraggable(panel, head, bounds, persistKey);
}

std::function<void()> addGrip(const dom::El& panel_, const std::string& label, GripMin min) {
  // On touch screens a corner drag grip steals taps from bottom-right action buttons.
  if (plat::matchMedia("(pointer: coarse)")) return [] {};
  const El panel = panel_;
  const El box = panel.parentElement();
  if (!box) return [] {};
  box.addClass("bm-griphost");
  El grip = dom::el("div");
  grip.className("bm-grip");
  grip.title(label);
  grip.setAttribute("role", "separator");
  grip.setAttribute("aria-label", label);
  box.append(grip);
  const std::function<bool()> rtl = [panel] { return panel.computedStyle("direction") == "rtl"; };
  const std::function<void()> place = [panel, box, grip, rtl] {
    const bool hidden = panel.hidden() || panel.offsetWidth() == 0 || panel.hasClass("bm-folded") || panel.hasClass("bm-expanded");
    grip.hidden(hidden);
    if (hidden) return;
    // (at the corner away from the side the window stands at: the lower right one, the lower left one in a language written from the right)
    const bool r = rtl();
    grip.toggleClass("rtl", r);
    if (panel.hasClass("bm-moved")) {
      const dom::Rect pr = panel.getBoundingClientRect();
      const dom::Rect br = box.getBoundingClientRect();
      grip.style("top", jsStr(pr.top - br.top + pr.height - 30) + "px");
      grip.style("left", jsStr(r ? (pr.left - br.left) : (pr.left - br.left + pr.width - 30)) + "px");
    } else {
      grip.style("top", jsStr(panel.num("offsetTop") + panel.offsetHeight() - 30) + "px");
      grip.style("left", jsStr(r ? panel.num("offsetLeft") : panel.num("offsetLeft") + panel.offsetWidth() - 30) + "px");
    }
  };
  const plat::ResizeObserver ro(place);
  ro.observe(panel);
  ro.observe(box);
  const plat::MutationObserver mo(place);
  mo.observe(panel, {"hidden", "class", "style"});
  struct Drag {
    int id = 0;
    double x = 0, y = 0, w = 0, h = 0;
  };
  struct State {
    std::optional<Drag> drag;
    double lastTap = 0;
  };
  auto st = std::make_shared<State>();
  grip.on("pointerdown", [st, panel, grip](dom::Event& e) {
    e.preventDefault();
    e.stopPropagation();
    const double now = plat::nowMs();
    if (now - st->lastTap < 350) {
      // a double tap: as large as what is in it again
      panel.style("width", "");
      panel.style("maxHeight", "");
      st->lastTap = 0;
      return;
    }
    st->lastTap = now;
    const dom::Rect r = panel.getBoundingClientRect();
    st->drag = Drag{e.pointerId, e.clientX, e.clientY, r.width, r.height};
    grip.setPointerCapture(e.pointerId);
  });
  grip.on("pointermove", [st, panel, box, rtl, place, min](dom::Event& e) {
    if (!st->drag || st->drag->id != e.pointerId) return;
    e.stopPropagation();
    const double dx = (e.clientX - st->drag->x) * (rtl() ? -1 : 1);
    const double w = std::max(min.w, std::min(box.clientWidth(), st->drag->w + dx));
    const double h = std::max(min.h, std::min(box.clientHeight(), st->drag->h + e.clientY - st->drag->y));
    panel.style("width", jsStr(jsRound(w)) + "px");
    panel.style("maxHeight", jsStr(jsRound(h)) + "px");
    place();
  });
  const dom::Handler end = [st](dom::Event& e) {
    if (st->drag && st->drag->id == e.pointerId) st->drag.reset();
  };
  grip.on("pointerup", end);
  grip.on("pointercancel", end);
  place();
  return [ro, mo, grip] {
    ro.disconnect();
    mo.disconnect();
    grip.remove();
  };
}

}  // namespace fs
