// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.1.3 (issue #2 item 10; not in 1.7.7): what a road sign means, on a tap.
 *
 * A tap (or a click) on a sign – one of the HUD's (the sign of the right of way at the next
 * junction, the speed limit, the zone) or a sign standing in the 3D picture (game_signinfo.cpp
 * finds the post the tap's ray passes) – shows a card in the right-hand part of the screen: the
 * sign's picture, its number and name as the sign trainer has them (the catalogue of
 * i18n/exam: `learn.signIs`, "Sign 205: Give way"), and what the driver must do there – one text
 * for each kind of sign (signInfoKind: danger signs, give way, prohibitions, speed limits, the end
 * of a rule …, `signInfo.<kind>` in all 28 languages).
 *
 * The card keeps clear of the rest of the HUD: it stands at the right edge, at the first height
 * where none of the parts shown there (the signs of the HUD, the clock, the corner map, the
 * buttons, each of the touch controls …) is in its way – where the edge has no room (a phone held
 * across), just left of the parts in the way, the middle kept free (freeSpot); looked for again while it
 * is shown, as parts come and go.  It goes
 * by its ×, by a tap on the same sign, or after SIGN_INFO_MS.
 */
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "i18n/index.h"
#include "platform/dom.h"

namespace fs {

/** how long the card stays (ms) */
inline constexpr double SIGN_INFO_MS = 15000;

/** The kinds of sign that have a text of what to do (`signInfo.<kind>`). */
inline const std::vector<std::string> SIGN_INFO_KINDS = {"danger",       "rail",         "giveWay",          "stop",    "oncoming", "roundabout", "mandatory", "prohibition",
                                                         "noStopping",   "noParking",    "speed",            "zone30",  "end",      "priorityNext", "priorityRoad",
                                                         "priorityOncoming", "parking",  "calm",             "motorway", "town",    "info",       "panel"};

/** The sign's number in the catalogue without the text a town sign carries ("310:Baunatal" → "310"). */
std::string signCodeOf(const std::string& code);

/** The kind of a sign (one of SIGN_INFO_KINDS) by its catalogue number: what the driver must do there. */
std::string signInfoKind(const std::string& code);

/**
 * The sign a part of the HUD shows: `prio` the key of the right of way at the next junction
 * (Hud::update: "stop", "yield", "rbl", "priority", "roundabout", "out:…" – "" none, lights and
 * a minor road have no sign); none where there is no sign.
 */
std::optional<std::string> prioSignCode(const std::string& prio);

/** … the speed limit's roundel (`limit` km/h, 0: none any more; `zone` 7: a traffic-calmed area) */
std::optional<std::string> limitSignCode(double limit, int zone);

/** … the zone plate (`zone` 30 or 20) */
std::optional<std::string> zoneSignCode(int zone);

/** What the card shows of a sign. */
struct SignInfoText {
  std::string code;
  /** "Sign 205: Give way" */
  std::string title;
  /** what the driver must do */
  std::string text;
};

/**
 * The card's texts of a sign: `meaning` the sign's name in the catalogue ('' where it has none –
 * a town sign's own text then, else only its number), `t` the texts of the game's language.
 */
SignInfoText signInfoText(const std::string& code, const std::string& meaning, const std::function<std::string(const std::string& key, const TrParams& vars)>& t);

/** The card in the HUD. */
class SignInfoCard {
 public:
  /** `parent`: the HUD (the card is placed among its parts); `picture`: the sign's picture */
  SignInfoCard(const dom::El& parent, std::function<dom::El(const std::string& code)> picture);

  /** the card (in the HUD) */
  const dom::El node;

  /**
   * Show a sign's card (`now`: ms); the same sign once more closes it.  (v223/b, issue #6 item 8) `onMap`: the
   * sign's place is known – a button (`mapLabel`) under the text opens the big map there (null: no button).
   */
  void show(const SignInfoText& info, const std::string& closeLabel, double now, std::function<void()> onMap = nullptr, const std::string& mapLabel = "");
  void hide();
  bool shown() const { return !code_.empty(); }
  const std::string& code() const { return code_; }

  /** Each HUD update: gone after its time; placed anew where the HUD's parts leave room. */
  void tick(double now);

  /** Where the card goes: the first height at the right edge where none of `parts` is in the way (the card's own rect: `card`). */
  static double freeTop(const dom::Rect& card, const std::vector<dom::Rect>& parts, double viewW, double viewH, double margin = 14);

  /** A place for the card: `right` its distance from the screen's right edge, `top` its top. */
  struct Spot {
    double right = 0;
    double top = 0;
  };
  /**
   * Where the card goes when the right edge has no room for it (a phone held across: the touch
   * controls fill that column): at the edge if it is free there, else in the first column just left of
   * a part in the way (the rightmost first) where it is clear of all of them – never with its left edge
   * further left than `minLeft` of the width (the middle stays free); nowhere free: at the edge, the
   * least in the way (freeTop).
   */
  static Spot freeSpot(const dom::Rect& card, const std::vector<dom::Rect>& parts, double viewW, double viewH, double margin = 14, double minLeft = 0.45);

 private:
  void place();

  dom::El parent_;
  std::function<dom::El(const std::string& code)> picture_;
  std::string code_;
  double until_ = 0;
  double placedAt_ = -1;
};

}  // namespace fs
