// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The editor's controls and their effect (docs/EDITOR.md "Controls and their effect (2.6.0)"; 2.6.0, lane s): one
 * row per control of every panel of src/ui/editor and per kind of thing the patch format can say – what it writes,
 * who makes the effect in the running world, at the next start, in the bake.  A row whose effect nobody makes is a
 * stub: it is `open`, with the lane that builds it (or takes the control out of the screen) – none is to stay.
 *
 * The rows are src/editor/audit_rows.inc (edited by hand; `node tools/editor-audit.mjs` writes the document's table
 * from them and checks them against the sources); tests/editor_audit_test.cpp fails for a property of the
 * inspector's table (editor/schema.h), a world rule, an area's rule, a kind of content, a verb of the format or a
 * panel without a row, and for a row with an empty cell.
 */
#pragma once

#include <string>
#include <vector>

namespace fs::ed {

struct AuditRow {
  /** the file of src/ui/editor that shows the control ("section.cpp"), or "(data)": the format can say it, no control writes it */
  const char* panel;
  /** how the control is found in the panel: its class, its data-… value, its label */
  const char* control;
  /** what a press writes: an operation of the patch ("set edge.mf"), or 'view' / 'session' / 'device' – the screen only */
  const char* writes;
  /** what of the data it is the row for, as the test asks: "edge.mf", "rule.gen.kerb", "area.zone", "content.price", "op.set" … (space-separated; '' none) */
  const char* covers;
  /** who makes its effect in the running world, when the game is started again, in the bake (file:function or lines) */
  const char* live;
  const char* start;
  const char* bake;
  /** '' its effect is made – else the lane of 2.6.0 that builds what is missing ('s', 'p', 't', 'b', 'c', 'g', 'n', 'x') */
  const char* open;
  /** an open row: what is missing */
  const char* note;
};

/** Every row, in the order of the document's table. */
const std::vector<AuditRow>& auditRows();

/** The rows that are for `what` ("edge.mf", "rule.limit", "op.raster" …). */
std::vector<const AuditRow*> auditRowsFor(const std::string& what);

/** The rows whose effect is not made yet. */
std::vector<const AuditRow*> auditOpen();

}  // namespace fs::ed
