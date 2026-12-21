// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The audit of the editor's controls (2.6.0, lane s – editor/audit.h, docs/EDITOR.md "Controls and their effect"):
 * the user's request 1 – "search for such stubs and make sure they all get a proper implementation".  It fails for
 *
 *  - a property of the inspector's table (editor/schema.h) without a row,
 *  - a member of a placed thing's record (TileObject, read from src/world/tilefmt.cpp),
 *  - a world rule (patch/worldrules.h ruleDefs), an area's rule (the names the applier knows, read from
 *    src/patch/apply.cpp), a kind of content (… read from the same file), a verb of the format (read from
 *    src/patch/format.h) without a row,
 *  - a panel of src/ui/editor (a .cpp file there) without a row, and a row that names a panel that is not there,
 *  - a row with an empty cell, or whose effect is said to be made by a file that does not exist,
 *  - a row that is open without the lane that builds it, or without saying what is missing,
 *  - the document's table not being the rows (node tools/editor-audit.mjs writes it).
 *
 * The open rows are printed.  With FS_AUDIT_STRICT=1 (the release's last check) an open row fails too.
 * It reads the sources: run from the repository's top, as ctest and CI run it.
 */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "editor/audit.h"
#include "editor/schema.h"
#include "patch/worldrules.h"

using namespace fs;
using namespace fs::ed;

static int failures = 0;
#define CHECK(cond, ...)               \
  do {                                 \
    if (!(cond)) {                     \
      std::printf("FAIL %s: ", #cond); \
      std::printf(__VA_ARGS__);        \
      std::printf("\n");               \
      failures++;                      \
    }                                  \
  } while (0)

namespace {

std::string fileText(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream out;
  out << in.rdbuf();
  return out.str();
}

/** the words between quotes in a piece of source */
std::vector<std::string> quoted(const std::string& s, char quote) {
  std::vector<std::string> out;
  size_t at = 0;
  while ((at = s.find(quote, at)) != std::string::npos) {
    const size_t end = s.find(quote, at + 1);
    if (end == std::string::npos) break;
    out.push_back(s.substr(at + 1, end - at - 1));
    at = end + 1;
  }
  return out;
}

void need(const std::string& what, const char* why) { CHECK(!auditRowsFor(what).empty(), "no row for %s (%s) – add one to src/editor/audit_rows.inc", what.c_str(), why); }

}  // namespace

int main() {
  const std::vector<AuditRow>& rows = auditRows();
  CHECK(rows.size() > 300, "the rows: %zu", rows.size());
  if (!std::filesystem::exists("src/ui/editor/shell.cpp")) {
    std::printf("FAIL: not run from the repository's top (src/ui/editor/shell.cpp is not here)\n");
    return 1;
  }

  // --- every property of the inspector's table ---
  for (const char* kind : {"sign", "object", "tree", "parked", "edge"})
    for (const Property& p : propertiesOf(kind)) need(std::string(kind) + "." + p.key, "a property of the inspector, editor/schema.cpp");

  // --- every member of a placed thing's record (world/tilefmt.cpp: what a patch can say of an object) ---
  {
    const std::string fmt = fileText("src/world/tilefmt.cpp");
    const size_t at = fmt.find("FS_JSON_DEFINE(TileObject,");
    CHECK(at != std::string::npos, "src/world/tilefmt.cpp: the members of TileObject are not where they were");
    if (at != std::string::npos) {
      std::string list = fmt.substr(at + 26, fmt.find(')', at) - at - 26);
      for (char& c : list)
        if (c == ',') c = ' ';
      std::istringstream words(list);
      std::string member;
      int n = 0;
      while (words >> member) {
        need("object." + member, "a member of a placed thing's record, world/tilefmt.cpp");
        n++;
      }
      CHECK(n >= 8, "the members of an object: %d", n);
    }
  }

  // --- every world rule ---
  for (const patch::RuleDef& d : patch::ruleDefs()) need(std::string("rule.") + d.key, "a world rule, patch/worldrules.cpp");

  // --- every rule of an area the applier knows, every kind of content, every verb of the format: read from the sources ---
  {
    const std::string apply = fileText("src/patch/apply.cpp");
    const size_t at = apply.find("for (const char* name : {\"zone\"");
    CHECK(at != std::string::npos, "src/patch/apply.cpp: the list of the areas' rules is not where it was – tell this test where it is now");
    if (at != std::string::npos) {
      const std::vector<std::string> names = quoted(apply.substr(at, apply.find('}', at) - at), '"');
      CHECK(names.size() >= 13, "the areas' rules: %zu", names.size());
      for (const std::string& n : names) need("area." + n, "a rule of an area, patch/apply.cpp");
    }
    const size_t content = apply.find("o.op == \"content\" && (o.k == \"price\"");
    CHECK(content != std::string::npos, "src/patch/apply.cpp: the kinds of content are not where they were");
    if (content != std::string::npos) {
      const std::vector<std::string> kinds = quoted(apply.substr(content + 20, apply.find('{', content) - content - 20), '"');
      CHECK(kinds.size() >= 5, "the kinds of content: %zu", kinds.size());
      for (const std::string& k : kinds) need("content." + k, "a kind of content, patch/apply.cpp");
    }
    need("content.note", "a kind of content, patch/apply.cpp");
    const std::string format = fileText("src/patch/format.h");
    const size_t verbs = format.find("/** 'set' | 'geom'");
    CHECK(verbs != std::string::npos, "src/patch/format.h: the verbs are not where they were");
    if (verbs != std::string::npos) {
      const std::vector<std::string> v = quoted(format.substr(verbs, format.find("*/", verbs) - verbs), '\'');
      CHECK(v.size() >= 13, "the verbs: %zu", v.size());
      for (const std::string& verb : v) need("op." + verb, "a verb of the format, patch/format.h");
    }
  }

  // --- every panel has rows; every row's panel is there ---
  std::set<std::string> panels;
  for (const auto& entry : std::filesystem::directory_iterator("src/ui/editor"))
    if (entry.path().extension() == ".cpp") panels.insert(entry.path().filename().string());
  CHECK(panels.size() >= 29, "the panels of src/ui/editor: %zu", panels.size());
  std::set<std::string> withRows;
  for (const AuditRow& r : rows) {
    if (std::strcmp(r.panel, "(data)") == 0) continue;
    withRows.insert(r.panel);
    CHECK(panels.count(r.panel), "a row names the panel %s, which src/ui/editor has not (control %s)", r.panel, r.control);
  }
  for (const std::string& p : panels) CHECK(withRows.count(p), "src/ui/editor/%s has no row: every control of a new panel gets one", p.c_str());

  // --- no empty cell; the files said to make the effect are there ---
  std::set<std::string> sources;
  for (const char* dir : {"src", "tests", "external/progressive-engine/src"}) {
    if (!std::filesystem::is_directory(dir)) continue;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dir))
      if (entry.is_regular_file()) sources.insert(entry.path().filename().string());
  }
  for (const char* doc : {"BAKE.md", "EDITOR.md"}) sources.insert(doc);
  const std::regex named("([A-Za-z0-9_]+\\.(?:cpp|h|md|inc))");
  const std::set<std::string> lanes = {"s", "p", "t", "b", "c", "g", "n", "x"};
  int open = 0;
  for (const AuditRow& r : rows) {
    const bool isOpen = r.open[0] != 0;
    for (const char* cell : {r.panel, r.control, r.writes, r.live, r.start, r.bake}) {
      const std::string c = cell;
      CHECK(!c.empty() && c != "-" && c != "?", "%s / %s: an empty cell", r.panel, r.control);
    }
    // (the cells that say who makes the effect – "set tree.h" of the others names a member, not a file)
    for (const char* cell : {r.live, r.start, r.bake}) {
      const std::string c = cell;
      for (std::sregex_iterator it(c.begin(), c.end(), named), end; it != end; ++it) CHECK(sources.count((*it)[1].str()), "%s / %s: %s is no file of src or tests", r.panel, r.control, (*it)[1].str().c_str());
    }
    if (!isOpen) {
      for (const char* cell : {r.live, r.start, r.bake}) CHECK(std::strcmp(cell, "open") != 0, "%s / %s: a cell says \"open\", the row does not say which lane closes it", r.panel, r.control);
      continue;
    }
    open++;
    CHECK(lanes.count(r.open), "%s / %s: open, but for no lane of 2.6.0 ('%s')", r.panel, r.control, r.open);
    CHECK(r.note[0] != 0, "%s / %s: open, without saying what is missing", r.panel, r.control);
    std::printf("open (lane %s): %s / %s – %s\n", r.open, r.panel, r.control, r.note);
  }
  std::printf("%zu rows, %d open\n", rows.size(), open);
  if (const char* strict = std::getenv("FS_AUDIT_STRICT"); strict && strict[0] == '1') CHECK(open == 0, "%d rows are open (FS_AUDIT_STRICT)", open);

  // --- the document's table is the rows ---
  {
    const std::string doc = fileText("docs/EDITOR.md");
    const size_t from = doc.find("<!-- audit:begin -->"), to = doc.find("<!-- audit:end -->");
    CHECK(from != std::string::npos && to != std::string::npos && to > from, "docs/EDITOR.md has no table between <!-- audit:begin --> and <!-- audit:end -->");
    if (from != std::string::npos && to != std::string::npos && to > from) {
      size_t lines = 0;
      const std::string table = doc.substr(from, to - from);
      for (size_t at = table.find("\n| "); at != std::string::npos; at = table.find("\n| ", at + 1)) lines++;
      // (its heading is one of them; the line of dashes begins "| ---" too)
      CHECK(lines == rows.size() + 2, "docs/EDITOR.md's table has %zu rows, the audit %zu: run node tools/editor-audit.mjs", lines >= 2 ? lines - 2 : 0, rows.size());
    }
  }

  if (failures) {
    std::printf("editor_audit_test: %d failure(s)\n", failures);
    return 1;
  }
  std::printf("editor_audit_test: ok\n");
  return 0;
}
