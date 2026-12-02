// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The sign changer without its screen (docs/EDITOR.md 5.6, slice S1): the catalogue of the signs
 * the game can show – the 159 graphics of web/signs and the signs render/signart draws itself,
 * shields and boards with words of one's own among them –, in groups, to be searched; the
 * changes of a post's plates (one more, another one, one less, their order, a back side); and
 * the rule a sign stands for, offered for the road it stands at.
 *
 * A plate is a code as the map's tiles write it: a number of the catalogue ("274-30", "1040-30"),
 * with what it shows after a colon where it shows something of its own ("1040-30:22:00-06:00",
 * "310:Baunatal", "405:49", "430-20:Kassel|12 km").
 */
#pragma once

#include <optional>
#include <string>
#include <vector>

#include "editor/editor.h"
#include "platform/json.h"

namespace fs::ed {

/** what a plate shows besides its picture */
enum class SignValue { None, Number, Time, Text };

struct SignEntry {
  /** the code without what follows a colon */
  std::string code;
  /** its official name (German, as the catalogue of signs has it), or the words on its plate */
  std::string title;
  /** 'danger' | 'priority' | 'mandatory' | 'ban' | 'info' | 'guide' | 'plates' */
  std::string group;
  /** there is a graphic of it (web/signs/svg/<code>.svg); else render/signart draws it */
  bool picture = false;
  SignValue value = SignValue::None;
  /** values to choose from without typing (a limit's numbers, the usual times) */
  std::vector<std::string> values;
};

struct SignGroup {
  std::string id;
  /** the editor text of its name ("ed.signs.danger") */
  std::string label;
};
const std::vector<SignGroup>& signGroups();

class SignCatalogue {
 public:
  /** The catalogue: the signs render/signart draws, and those of `manifest` (web/signs/manifest.json; null: none). */
  explicit SignCatalogue(const Json& manifest = Json());

  std::vector<SignEntry> entries;
  /** The entries of a group ('' every group) whose number or name has every word of `query` ('' all), in the catalogue's order. */
  std::vector<const SignEntry*> search(const std::string& query, const std::string& group = "") const;
  /** The entry of a code ("274-30", "405:49" → its entry; null: not in the catalogue). */
  const SignEntry* find(const std::string& code) const;
  /** A few words for a plate: its name and what it shows. */
  std::string title(const std::string& code) const;
};

/** The address of a sign's graphic under the page ("signs/svg/274-30.svg"). */
std::string signPictureUrl(const std::string& code);
/** A code and what it shows as one plate ("405", "49" → "405:49"; nothing to show: the code alone). */
std::string signCode(const std::string& code, const std::string& value);

// --- the plates of the post that is selected (false: no post is selected, or nothing would change) ---

/** Its plates now, top to bottom; `back`: those of its back side. */
std::vector<std::string> signPlates(const Editor& ed, bool back = false);
/** One more plate (`at`: before which one; -1 at the bottom). */
bool signAddPlate(Editor& ed, const std::string& code, int at = -1, bool back = false);
bool signReplacePlate(Editor& ed, int at, const std::string& code, bool back = false);
/** One plate less; the last plate of the front: the post goes. */
bool signRemovePlate(Editor& ed, int at, bool back = false);
/** A plate one place up (-1) or down (+1). */
bool signMovePlate(Editor& ed, int at, int by, bool back = false);
/** Two sides: the back gets the plates of the front (to be changed then) – or none again. */
bool signTwoSided(Editor& ed, bool on);
bool signIsTwoSided(const Editor& ed);

// --- the rule a sign stands for -------------------------------------------------------------------------

/** What a road would be told by the sign that is selected. */
struct SignRule {
  /** the road, as a patch names it, and its name */
  patch::Ref road;
  std::string roadName;
  /** the members of the road's record to set, with what they are now */
  Json v;
  Json was;
  /** for the player: 'limit' | 'zone' | 'walk' | 'urban' | 'rural' | 'residents', and the number (a limit, a zone) */
  std::string kind;
  double number = 0;
};

/** What a plate says of the road it faces (the members of a road's record it stands for) – none: nothing the game keeps as a rule. `forward`: it is read by traffic along the road's course. */
std::optional<Json> signMeaning(const std::string& code, bool forward, std::string* kind = nullptr, double* number = nullptr);
/** The rule the selected post stands for where the road beside it does not say so yet (none: no post, no road within reach, or the road agrees). */
std::optional<SignRule> signRuleOffer(const Editor& ed);
/** The road is told: one step; the traffic's rules follow at once. */
bool signApplyRule(Editor& ed, const SignRule& rule);

}  // namespace fs::ed
