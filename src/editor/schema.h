// SPDX-License-Identifier: AGPL-3.0-only
/**
 * What can be changed of each kind of thing (docs/EDITOR.md 4.6): one table drives the
 * inspector.  A property is a member of the thing's record by the name the map's files give it;
 * its label, its unit and the names of its values are texts of the editor (`ed.*`).
 */
#pragma once

#include <string>
#include <vector>

namespace fs::ed {

enum class PropType {
  /** a number with a stepper (min … max, step) */
  Number,
  /** an angle: radians in the record, degrees for the player */
  Angle,
  /** one of a few values, as big buttons */
  Choice,
  /** yes or no (0 / 1 in the record) */
  Toggle,
  /** a line of text */
  Text,
  /** a sign's plates, top to bottom: codes of the catalogue */
  Plates,
};

struct PropOption {
  double value = 0;
  /** an editor text, or – with `plain` – the words themselves ("30") */
  std::string label;
  bool plain = false;
  /** (lane B) the value is these words, not a number (an object's kind: "lamp") – '' it is `value` */
  std::string text = {};
  /** (lane B) shown as a patch of this colour (0xRRGGBB) instead of words; -1: words */
  int colour = -1;
};

struct Property {
  std::string key;
  /** the editor text of its name ("ed.prop.limitF") */
  std::string label;
  PropType type = PropType::Number;
  double min = 0;
  double max = 0;
  double step = 1;
  /** "m", "km/h", "°" ('' none) */
  std::string unit;
  std::vector<PropOption> options;
};

/**
 * The properties of a kind ('sign' | 'object' | 'tree' | 'parked' | 'edge'), in the order the inspector shows them; none for a kind that cannot be changed.
 * (2.6 lane p) 'model': an object that is an imported model – it has no kind to choose (a lamp cannot become a crate
 * by a tap) and its facing is one of the three angles of the "Position" box: the table has no rows of its own.
 */
const std::vector<Property>& propertiesOf(const std::string& kind);

/** The editor text that names a kind ("ed.kind.sign"). */
std::string kindLabel(const std::string& kind);

/** The layers: the kinds that can be shown and hidden, in the order of the panel. */
struct LayerInfo {
  /** 'signs' | 'objects' | 'trees' | 'cars' | 'roads' | 'buildings' */
  std::string id;
  std::string label;
};
const std::vector<LayerInfo>& layerList();

}  // namespace fs::ed
