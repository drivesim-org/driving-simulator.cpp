// SPDX-License-Identifier: AGPL-3.0-only
// LINK: ui game reality geo i18n core platform
/**
 * 2.1.3 (issue #2 item 10; not in 1.7.7): what a road sign means – the kinds of sign and their
 * texts, the signs the HUD shows, the card's texts and where the card goes (ui/signinfo.h).
 */
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

#include "i18n/exam/index.h"
#include "i18n/index.h"
#include "ui/signinfo.h"

using namespace fs;

int main() {
  // the kinds of sign by their numbers
  assert(signInfoKind("101") == "danger");
  assert(signInfoKind("133-20") == "danger");
  assert(signInfoKind("201-50") == "rail");
  assert(signInfoKind("205") == "giveWay");
  assert(signInfoKind("206") == "stop");
  assert(signInfoKind("208") == "oncoming");
  assert(signInfoKind("215") == "roundabout");
  assert(signInfoKind("209-30") == "mandatory");
  assert(signInfoKind("237") == "mandatory");
  assert(signInfoKind("250") == "prohibition");
  assert(signInfoKind("276") == "prohibition");
  assert(signInfoKind("283-10") == "noStopping");
  assert(signInfoKind("286") == "noParking");
  assert(signInfoKind("274-50") == "speed");
  assert(signInfoKind("274.1") == "zone30");
  assert(signInfoKind("274.2") == "end");
  assert(signInfoKind("278-70") == "end");
  assert(signInfoKind("282") == "end");
  assert(signInfoKind("307") == "end");
  assert(signInfoKind("301") == "priorityNext");
  assert(signInfoKind("306") == "priorityRoad");
  assert(signInfoKind("308") == "priorityOncoming");
  assert(signInfoKind("310:Baunatal") == "town");
  assert(signInfoKind("311:Kassel") == "end");
  assert(signInfoKind("314") == "parking");
  assert(signInfoKind("325.1") == "calm");
  assert(signInfoKind("325.2") == "end");
  assert(signInfoKind("330.1") == "motorway");
  assert(signInfoKind("350") == "info");
  assert(signInfoKind("1002-12") == "panel");
  assert(signInfoKind("") == "info");
  assert(signCodeOf("310:Baunatal") == "310" && signCodeOf("205") == "205");

  // every sign of the catalogue has a kind with a text – in English and German (the other languages: i18n_test checks them all)
  for (const auto& [code, meaning] : EXAM_EN.signs) {
    const std::string kind = signInfoKind(code);
    assert(std::find(SIGN_INFO_KINDS.begin(), SIGN_INFO_KINDS.end(), kind) != SIGN_INFO_KINDS.end());
  }
  for (const std::string& kind : SIGN_INFO_KINDS)
    for (const char* lang : {"en", "de"}) {
      const std::string text = tr("signInfo." + kind, lang);
      assert(!text.empty() && text != "signInfo." + kind);
    }

  // the signs of the HUD
  assert(prioSignCode("stop") == "206");
  assert(prioSignCode("yield") == "205");
  assert(prioSignCode("priority") == "306");
  assert(prioSignCode("roundabout") == "215");
  assert(prioSignCode("out:yield") == "205");
  assert(!prioSignCode("sig2"));
  assert(!prioSignCode("minor"));
  assert(!prioSignCode(""));
  assert(limitSignCode(50, 0) == "274-50");
  assert(limitSignCode(0, 0) == "282");
  assert(limitSignCode(7, 7) == "325.1");
  assert(!limitSignCode(-1, 0));
  assert(zoneSignCode(30) == "274.1");
  assert(!zoneSignCode(0));

  // the card's texts: the trainer's name of the sign and what to do
  {
    const auto t = [](const std::string& key, const TrParams& vars) { return tr(key, "en", vars); };
    const SignInfoText a = signInfoText("205", *EXAM_EN.signs.find("205"), t);
    assert(a.title == "Sign 205: Give way");
    assert(a.text == tr("signInfo.giveWay", "en"));
    const SignInfoText town = signInfoText("310:Baunatal", "", t);
    assert(town.title == "Sign 310: Baunatal");
    assert(town.text == tr("signInfo.town", "en"));
    const SignInfoText bare = signInfoText("274.1-20", "", t);
    assert(bare.title == "274.1-20");
  }

  // where the card goes: at the top of the right-hand column – below what stands there, never over it
  {
    const dom::Rect card{0, 0, 300, 120};
    // (nothing in the way: at the top)
    assert(SignInfoCard::freeTop(card, {}, 1280, 720) == 14);
    // the HUD's signs at the top right: below them
    const dom::Rect assist{1100, 14, 166, 70};
    assert(SignInfoCard::freeTop(card, {assist}, 1280, 720) == 84 + 8);
    // … and the clock below them too: below the clock
    const dom::Rect clock{1150, 90, 116, 30};
    assert(SignInfoCard::freeTop(card, {assist, clock}, 1280, 720) == 120 + 8);
    // a part on the left (the street name) is not in the card's way
    const dom::Rect nav{14, 14, 500, 300};
    assert(SignInfoCard::freeTop(card, {nav}, 1280, 720) == 14);
    // the corner map at the bottom right leaves the space above it
    const dom::Rect map{1076, 516, 190, 190};
    assert(SignInfoCard::freeTop(card, {assist, map}, 1280, 720) == 92);
    // a phone held across: the gap between the signs and the map is too small – below the signs all the same, the least in the way
    const dom::Rect smallMap{680, 200, 150, 150};
    const double top = SignInfoCard::freeTop(dom::Rect{0, 0, 260, 200}, {dom::Rect{700, 14, 130, 62}, smallMap}, 844, 390);
    assert(top >= 14 && top + 200 <= 390 - 14 + 1e-9);
  }

  // 2.1.3 (seen in the browser): a phone held across (844 × 390) with the touch controls – the right edge has no room
  // between the corner map, the gear buttons and the pedals: the card goes left of the gear buttons, clear of them all
  {
    const dom::Rect card{0, 0, 253, 165};
    const std::vector<dom::Rect> parts = {
        {602, 6, 80, 80},    // the corner map
        {792, 8, 44, 44},    // the sign of the right of way
        {775, 125, 44, 44},  // the mirror's button
        {317, 334, 262, 37}, // the speed strip
        {756, 308, 63, 63},  // gas
        {681, 308, 63, 63},  // brake
        {775, 179, 44, 44},  // gear up
        {723, 179, 44, 44},  // gear down
        {671, 179, 44, 44},  // handbrake
        {395, 6, 54, 30},    // the touch controls' "more" button
        {25, 299, 250, 72},  // the steering strip
    };
    const SignInfoCard::Spot s = SignInfoCard::freeSpot(card, parts, 844, 390);
    const double right = 844 - s.right, left = right - card.width;
    for (const dom::Rect& r : parts) assert(!(r.left < right && r.right() > left && r.top < s.top + card.height && r.bottom() > s.top));
    assert(left >= 844 * 0.45);
    assert(right == 671 - 8 && s.top == 94);
    // a wide screen with room at the edge: at the edge, as freeTop has it
    const SignInfoCard::Spot e = SignInfoCard::freeSpot(dom::Rect{0, 0, 300, 120}, {dom::Rect{1100, 14, 166, 70}}, 1280, 720);
    assert(e.right == 14 && e.top == 92);
    // nowhere free: at the edge, the least in the way
    const SignInfoCard::Spot n = SignInfoCard::freeSpot(dom::Rect{0, 0, 300, 380}, {dom::Rect{0, 0, 844, 40}}, 844, 390);
    assert(n.right == 14);
  }

  std::puts("signinfo_test: ok");
  return 0;
}
