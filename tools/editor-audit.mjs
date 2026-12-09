#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The audit of the editor's controls (src/editor/audit.h; docs/EDITOR.md "Controls and their effect (2.6.0)"):
 *
 *   node tools/editor-audit.mjs            writes the document's table (between <!-- audit:begin --> and
 *                                          <!-- audit:end -->) from src/editor/audit_rows.inc
 *   node tools/editor-audit.mjs --check    writes nothing; exit 1 if the table would change, a row has an empty
 *                                          cell, an open row has no lane or no note, a panel of src/ui/editor has
 *                                          no row, or a file a row names is not in src
 *   node tools/editor-audit.mjs --open     lists the open rows by lane
 *
 * A row: ROW("panel", "control", "writes", "covers", "live", "start", "bake", "open", "note") – one per line.
 * tests/editor_audit_test.cpp checks the same and, with the program's own tables, that nothing is without a row.
 */
import { readFileSync, readdirSync, writeFileSync, statSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const check = process.argv.includes('--check');
let bad = 0;
const fail = (m) => {
  console.error(m);
  bad++;
};
const rows = [];
for (const [i, line] of readFileSync(join(ROOT, 'src/editor/audit_rows.inc'), 'utf8').split('\n').entries()) {
  if (!line.trim() || line.startsWith('//')) continue;
  const cells = [...line.matchAll(/"((?:[^"\\]|\\.)*)"/g)].map((m) => m[1].replace(/\\(.)/g, '$1'));
  if (!line.startsWith('ROW(') || cells.length !== 9) {
    fail(`audit_rows.inc:${i + 1}: not ROW(…) with nine texts`);
    continue;
  }
  const [panel, control, writes, covers, live, start, bake, open, note] = cells;
  rows.push({ panel, control, writes, covers, live, start, bake, open, note, line: i + 1 });
}
const files = new Set(['BAKE.md', 'EDITOR.md']);
const walk = (dir) => {
  for (const name of readdirSync(dir)) {
    const p = join(dir, name);
    if (statSync(p).isDirectory()) walk(p);
    else files.add(name);
  }
};
walk(join(ROOT, 'src'));
walk(join(ROOT, 'tests'));
const panels = readdirSync(join(ROOT, 'src/ui/editor')).filter((f) => f.endsWith('.cpp'));
const lanes = new Set(['s', 'p', 't', 'b', 'c', 'g', 'n', 'x']);
const seen = new Set();
for (const r of rows) {
  const at = `audit_rows.inc:${r.line} (${r.panel} / ${r.control})`;
  if (r.panel !== '(data)') {
    seen.add(r.panel);
    if (!panels.includes(r.panel)) fail(`${at}: src/ui/editor has no ${r.panel}`);
  }
  for (const c of [r.panel, r.control, r.writes, r.live, r.start, r.bake]) if (!c || c === '-' || c === '?') fail(`${at}: an empty cell`);
  for (const c of [r.live, r.start, r.bake]) for (const m of c.matchAll(/([A-Za-z0-9_]+\.(?:cpp|h|md|inc))/g)) if (!files.has(m[1])) fail(`${at}: ${m[1]} is no file of src or tests`);
  if (r.open) {
    if (!lanes.has(r.open)) fail(`${at}: open, but for no lane ('${r.open}')`);
    if (!r.note) fail(`${at}: open, without saying what is missing`);
  } else if ([r.live, r.start, r.bake].includes('open')) fail(`${at}: a cell says "open", the row names no lane`);
}
for (const p of panels) if (!seen.has(p)) fail(`src/ui/editor/${p} has no row`);

if (process.argv.includes('--open')) {
  for (const lane of [...lanes]) {
    const mine = rows.filter((r) => r.open === lane);
    if (!mine.length) continue;
    console.log(`lane ${lane}: ${mine.length}`);
    for (const r of mine) console.log(`  ${r.panel} / ${r.control} – ${r.note}`);
  }
}

const cell = (s) => s.replace(/\|/g, '\\|').replace(/</g, '&lt;').replace(/>/g, '&gt;');
const lines = ['| Panel | Control | Writes | Live | Next start | Bake | Open |', '| --- | --- | --- | --- | --- | --- | --- |'];
for (const r of rows) lines.push(`| ${[r.panel, r.control, r.writes, r.live, r.start, r.bake, r.open ? `**lane ${r.open}**: ${r.note}` : '–'].map(cell).join(' | ')} |`);
const table = lines.join('\n');
const docFile = join(ROOT, 'docs/EDITOR.md');
const doc = readFileSync(docFile, 'utf8');
const from = doc.indexOf('<!-- audit:begin -->'), to = doc.indexOf('<!-- audit:end -->');
if (from < 0 || to < from) fail('docs/EDITOR.md has no <!-- audit:begin --> … <!-- audit:end -->');
else {
  const open = rows.filter((r) => r.open).length;
  const next = `${doc.slice(0, from)}<!-- audit:begin -->\n${rows.length} rows, ${open} open.\n\n${table}\n${doc.slice(to)}`;
  if (next !== doc) {
    if (check) fail('docs/EDITOR.md: the table is not the rows – run node tools/editor-audit.mjs');
    else if (!bad) writeFileSync(docFile, next);
  }
}
if (bad) process.exit(1);
console.log(`${rows.length} rows, ${rows.filter((r) => r.open).length} open${check ? ' – as the document has them' : ''}`);
