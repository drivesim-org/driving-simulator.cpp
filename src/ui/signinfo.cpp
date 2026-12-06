// SPDX-License-Identifier: AGPL-3.0-only
// 2.1.3 (issue #2 item 10; not in 1.7.7) – see signinfo.h
#include "ui/signinfo.h"

#include <algorithm>
#include <functional>
#include <cmath>
#include <limits>

#include "core/js.h"
#include "platform/plat.h"
#include "ui/closex.h"

namespace fs {

using dom::El;
using dom::el;

std::string signCodeOf(const std::string& code) {
  const size_t colon = code.find(':');
  return colon == std::string::npos ? code : code.substr(0, colon);
}

std::string signInfoKind(const std::string& codeIn) {
  const std::string code = signCodeOf(codeIn);
  // (the number before a dot or a dash: "274.1" → 274, "1002-12" → 1002)
  size_t n = 0;
  int num = 0;
  while (n < code.size() && code[n] >= '0' && code[n] <= '9') num = num * 10 + (code[n++] - '0');
  if (n == 0) return "info";
  const std::string rest = code.substr(n);
  const auto is = [&](int k, const char* tail = "") { return num == k && (tail[0] == 0 ? true : startsWith(rest, tail)); };
  if (num >= 1000) return "panel";
  if (num < 200) return "danger";
  if (num == 201) return "rail";
  if (num == 205) return "giveWay";
  if (num == 206) return "stop";
  if (num == 208) return "oncoming";
  if (num == 215) return "roundabout";
  // (the ends of a rule: of a zone, a limit, a ban on overtaking, all of them; the end of a priority road, a calm area, a motorway, a town)
  if (is(274, ".2") || is(270, ".2") || is(290, ".2") || is(242, ".2") || is(244, ".2") || is(325, ".2") || is(330, ".2") || is(331, ".2") || num == 278 || num == 279 ||
      num == 280 || num == 281 || num == 282 || num == 307 || num == 311)
    return "end";
  if (is(274, ".1")) return "zone30";
  if (num == 274) return "speed";
  if (num == 283) return "noStopping";
  if (num == 286 || is(290, ".1")) return "noParking";
  if (num == 224 || num == 229) return "info";
  if (num < 250) return "mandatory";
  if (num == 275) return "mandatory";
  if (num < 300) return "prohibition";
  if (num == 301) return "priorityNext";
  if (num == 306) return "priorityRoad";
  if (num == 308) return "priorityOncoming";
  if (num == 310) return "town";
  if (num == 314 || num == 315) return "parking";
  if (is(325, ".1")) return "calm";
  if (is(330, ".1") || is(331, ".1")) return "motorway";
  return "info";
}

std::optional<std::string> prioSignCode(const std::string& prioIn) {
  // (the lights out of order: the sign that counts beside the flashing amber)
  const std::string prio = startsWith(prioIn, "out:") ? prioIn.substr(4) : prioIn;
  if (prio == "stop") return "206";
  if (prio == "yield") return "205";
  if (prio == "rbl") return "102";
  if (prio == "priority") return "306";
  if (prio == "roundabout") return "215";
  return std::nullopt;
}

std::optional<std::string> limitSignCode(double limit, int zone) {
  if (limit < 0) return std::nullopt;
  if (zone == 7) return "325.1";
  if (limit == 0) return "282";
  return "274-" + jsStr(limit);
}

std::optional<std::string> zoneSignCode(int zone) {
  if (zone == 30) return "274.1";
  if (zone == 20) return "274.1-20";
  return std::nullopt;
}

SignInfoText signInfoText(const std::string& code, const std::string& meaning, const std::function<std::string(const std::string& key, const TrParams& vars)>& t) {
  SignInfoText out;
  out.code = code;
  const std::string number = signCodeOf(code);
  // (a town sign carries the town's name)
  const size_t colon = code.find(':');
  const std::string name = !meaning.empty() ? meaning : colon != std::string::npos ? code.substr(colon + 1) : "";
  out.title = !name.empty() ? t("learn.signIs", {{"code", number}, {"meaning", name}}) : number;
  out.text = t("signInfo." + signInfoKind(code), {});
  return out;
}

// ---------------------------------------------------------------- the card

SignInfoCard::SignInfoCard(const El& parent, std::function<El(const std::string& code)> picture) : node(dom::el("div", "sign-info")), parent_(parent), picture_(std::move(picture)) {
  node.hidden(true);
  node.setAttribute("role", "dialog");
  node.setAttribute("aria-live", "polite");
  parent_.append(node);
}

void SignInfoCard::show(const SignInfoText& info, const std::string& closeLabel, double now, std::function<void()> onMap, const std::string& mapLabel) {
  // (the same sign again: the card goes)
  if (code_ == info.code && !node.hidden()) {
    hide();
    return;
  }
  code_ = info.code;
  until_ = now + SIGN_INFO_MS;
  node.replaceChildren();
  node.append(closeX(closeLabel, [this] { hide(); }));
  El head = el("div", "sign-info-head");
  if (picture_) {
    El pic = picture_(signCodeOf(info.code));
    if (pic) head.append(pic);
  }
  head.append(el("b", "", info.title));
  node.append(head, el("p", "", info.text));
  // (v223/b, issue #6 item 8: where the sign stands – the big map, centred on it)
  if (onMap) {
    El go = el("button", "btn ghost sign-info-map", "🗺️ " + mapLabel);
    go.type("button");
    go.onclick([this, onMap](dom::Event& e) {
      e.stopPropagation();
      hide();
      onMap();
    });
    node.append(go);
  }
  node.setAttribute("aria-label", info.title);
  node.hidden(false);
  placedAt_ = -1;
  place();
}

void SignInfoCard::hide() {
  code_.clear();
  node.hidden(true);
}

void SignInfoCard::tick(double now) {
  if (code_.empty()) return;
  if (now > until_) {
    hide();
    return;
  }
  // (twice a second: the parts of the HUD come and go)
  if (placedAt_ < 0 || now - placedAt_ > 500) {
    placedAt_ = now;
    place();
  }
}

double SignInfoCard::freeTop(const dom::Rect& card, const std::vector<dom::Rect>& parts, double viewW, double viewH, double margin) {
  const double left = viewW - margin - card.width;
  const double right = viewW - margin;
  // (the parts in the card's column)
  std::vector<dom::Rect> inWay;
  for (const dom::Rect& r : parts)
    if (r.width > 0 && r.height > 0 && r.right() > left && r.left < right) inWay.push_back(r);
  std::vector<double> tops = {margin};
  for (const dom::Rect& r : inWay) tops.push_back(r.bottom() + 8);
  std::sort(tops.begin(), tops.end());
  const auto overlap = [&](double top) {
    double a = 0;
    for (const dom::Rect& r : inWay) a += std::max(0.0, std::min(r.bottom(), top + card.height) - std::max(r.top, top));
    return a;
  };
  double best = margin;
  double least = std::numeric_limits<double>::infinity();
  for (const double top : tops) {
    if (top + card.height > viewH - margin) continue;
    const double o = overlap(top);
    if (o <= 0) return top;
    if (o < least) {
      least = o;
      best = top;
    }
  }
  return best;
}

SignInfoCard::Spot SignInfoCard::freeSpot(const dom::Rect& card, const std::vector<dom::Rect>& parts, double viewW, double viewH, double margin, double minLeft) {
  // (how much of the parts a card at that place would cover)
  const auto covers = [&](double right, double top) {
    const double l = right - card.width, b = top + card.height;
    double a = 0;
    for (const dom::Rect& r : parts) {
      if (r.width <= 0 || r.height <= 0) continue;
      a += std::max(0.0, std::min(r.right(), right) - std::max(r.left, l)) * std::max(0.0, std::min(r.bottom(), b) - std::max(r.top, top));
    }
    return a;
  };
  // the columns: at the edge, then left of each part (the rightmost first)
  std::vector<double> rights = {viewW - margin};
  for (const dom::Rect& r : parts)
    if (r.width > 0 && r.height > 0 && r.left - 8 < viewW - margin) rights.push_back(r.left - 8);
  std::sort(rights.begin(), rights.end(), std::greater<>());
  for (const double right : rights) {
    if (right - card.width < viewW * minLeft) break;
    // (freeTop for that column: a screen whose right edge is the column's)
    const double top = freeTop(card, parts, right + margin, viewH, margin);
    if (top + card.height <= viewH - margin + 1e-9 && covers(right, top) <= 0) return {viewW - right, top};
  }
  return {margin, freeTop(card, parts, viewW, viewH, margin)};
}

void SignInfoCard::place() {
  if (node.hidden()) return;
  const double w = plat::innerWidth();
  const double h = plat::innerHeight();
  // (the card's own size: as wide as the CSS lets it be – at most a third of a wide screen, never in the middle)
  const dom::Rect card = node.getBoundingClientRect();
  std::vector<dom::Rect> parts;
  const auto add = [&parts](const El& c) {
    if (c.hidden()) return;
    const dom::Rect r = c.getBoundingClientRect();
    if (r.width > 0 && r.height > 0) parts.push_back(r);
  };
  for (const El& c : parent_.children()) {
    if (c == node || c.hidden()) continue;
    const dom::Rect r = c.getBoundingClientRect();
    // (a layer over the whole screen – the touch controls: its buttons are the parts, not the layer)
    if (r.width >= w * 0.9 && r.height >= h * 0.9) {
      for (const El& k : c.children()) add(k);
    } else if (r.width > 0 && r.height > 0) parts.push_back(r);
  }
  const Spot spot = freeSpot(card, parts, w, h);
  node.style("right", jsStr(jsRound(spot.right)) + "px");
  node.style("top", jsStr(jsRound(spot.top)) + "px");
}

}  // namespace fs
