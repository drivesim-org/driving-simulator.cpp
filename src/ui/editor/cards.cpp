// SPDX-License-Identifier: AGPL-3.0-only
#include "ui/editor/cards.h"

#include <sstream>

#include "platform/plat.h"

namespace fs::ed {

bool Cards::off = false;

Cards::Cards() {
  const std::optional<std::string> kept = plat::localStorage().getItem(CARDS_KEY);
  if (!kept) return;
  std::istringstream names(*kept);
  std::string n;
  while (std::getline(names, n, ','))
    if (!n.empty()) seen_.insert(n);
}

std::string Cards::due(const std::string& kind) const {
  if (off) return "";
  const std::string name = kind.empty() ? "bar" : kind == "sign" || kind == "object" || kind == "tree" || kind == "parked" ? "thing" : kind == "building" ? "building" : kind == "edge" ? "road" : "";
  return name.empty() || seen_.count(name) ? "" : name;
}

void Cards::seen(const std::string& name) {
  if (!seen_.insert(name).second) return;
  save();
}

void Cards::forget() {
  seen_.clear();
  plat::localStorage().removeItem(CARDS_KEY);
}

void Cards::save() const {
  std::string all;
  for (const std::string& n : seen_) all += (all.empty() ? "" : ",") + n;
  plat::localStorage().setItem(CARDS_KEY, all);
}

}  // namespace fs::ed
