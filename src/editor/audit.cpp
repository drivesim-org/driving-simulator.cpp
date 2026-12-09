// SPDX-License-Identifier: AGPL-3.0-only
#include "editor/audit.h"

#include <sstream>

namespace fs::ed {

const std::vector<AuditRow>& auditRows() {
  // (never destroyed: asked for while the program ends, too)
  static const auto* rows = new std::vector<AuditRow>{
#define ROW(panel, control, writes, covers, live, start, bake, open, note) AuditRow{panel, control, writes, covers, live, start, bake, open, note},
#include "editor/audit_rows.inc"
#undef ROW
  };
  return *rows;
}

std::vector<const AuditRow*> auditRowsFor(const std::string& what) {
  std::vector<const AuditRow*> out;
  for (const AuditRow& r : auditRows()) {
    std::istringstream words(r.covers);
    std::string w;
    while (words >> w)
      if (w == what) {
        out.push_back(&r);
        break;
      }
  }
  return out;
}

std::vector<const AuditRow*> auditOpen() {
  std::vector<const AuditRow*> out;
  for (const AuditRow& r : auditRows())
    if (r.open[0]) out.push_back(&r);
  return out;
}

}  // namespace fs::ed
