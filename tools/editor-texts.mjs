#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * The world editor's texts (docs/EDITOR.md 5.10): web/lang/editor/<code>.json, one file per language,
 * fetched when the editor first opens.  This script checks them and builds English into the program:
 *
 *   node tools/editor-texts.mjs            checks every language against English (the same keys, in the same
 *                                          order, the same {placeholders}, no empty text) and writes
 *                                          src/ui/editor/texts_en.inc – English, for before a language has arrived
 *   node tools/editor-texts.mjs --check    writes nothing; exit 1 if anything is wrong or would change
 *
 * To add a text: add it to every web/lang/editor/<code>.json (translated), then run this.
 */
import { readFileSync, readdirSync, writeFileSync, existsSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const dir = join(ROOT, 'web', 'lang', 'editor');
const check = process.argv.includes('--check');
const langs = JSON.parse(readFileSync(join(ROOT, 'web', 'lang', 'index.json'), 'utf8')).langs.map((l) => l.code);
const en = JSON.parse(readFileSync(join(dir, 'en.json'), 'utf8'));
const keys = Object.keys(en);
const holes = (s) => (s.match(/\{[a-z]+\}/g) ?? []).sort().join(' ');
let bad = 0;
const fail = (m) => {
  console.error(m);
  bad++;
};
for (const k of keys) if (!k.startsWith('ed.')) fail(`en: ${k} does not begin with "ed."`);
for (const code of langs) {
  const file = join(dir, `${code}.json`);
  if (!existsSync(file)) {
    fail(`${code}: web/lang/editor/${code}.json is missing`);
    continue;
  }
  const t = JSON.parse(readFileSync(file, 'utf8'));
  const own = Object.keys(t);
  if (own.join('\n') !== keys.join('\n')) fail(`${code}: not the keys of en.json (missing: ${keys.filter((k) => !(k in t)).join(', ') || '–'}; too many: ${own.filter((k) => !(k in en)).join(', ') || '–'}; or another order)`);
  for (const k of keys) {
    if (typeof t[k] !== 'string' || !t[k].trim()) fail(`${code}: ${k} is empty`);
    else if (holes(t[k]) !== holes(en[k])) fail(`${code}: ${k} has other placeholders than English (${holes(t[k])} / ${holes(en[k])})`);
  }
}
for (const f of readdirSync(dir)) if (f.endsWith('.json') && !langs.includes(f.slice(0, -5))) fail(`web/lang/editor/${f}: no such language`);
const inc =
  '// Written by tools/editor-texts.mjs from web/lang/editor/en.json – do not edit.\n' +
  keys.map((k) => `{${JSON.stringify(k)}, ${JSON.stringify(en[k])}},\n`).join('');
const out = join(ROOT, 'src', 'ui', 'editor', 'texts_en.inc');
const have = existsSync(out) ? readFileSync(out, 'utf8') : '';
if (have !== inc) {
  if (check) fail('src/ui/editor/texts_en.inc is not what web/lang/editor/en.json says (run node tools/editor-texts.mjs)');
  else if (!bad) writeFileSync(out, inc);
}
console.log(`${keys.length} texts, ${langs.length} languages${bad ? `, ${bad} fault(s)` : ''}`);
process.exit(bad ? 1 : 0);
