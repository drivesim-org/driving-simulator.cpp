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
// The checker's rules on the form of a text (tests/i18n_test.cpp runs them on the editor's texts too, with the
// rest – the hints, Latin words in other scripts, texts left in English).
const rtl = new Set(JSON.parse(readFileSync(join(ROOT, 'web', 'lang', 'index.json'), 'utf8')).langs.filter((l) => l.rtl).map((l) => l.code));
const scripts = { ru: /[\u0400-\u04ff]/, uk: /[\u0400-\u04ff]/, bg: /[\u0400-\u04ff]/, el: /[\u0370-\u03ff]/, ar: /[\u0600-\u06ff]/, fa: /[\u0600-\u06ff]/, ur: /[\u0600-\u06ff]/, bn: /[\u0980-\u09ff]/, hi: /[\u0900-\u097f]/, zh: /[\u4e00-\u9fff]/, ja: /[\u3040-\u30ff\u4e00-\u9fff]/, ko: /[\uac00-\ud7af]/ };
/** in a right-to-left language: isolates (U+2066…2068 … U+2069) in pairs, which keep "274-30 1040-30" in one piece,
 *  and the marks U+200E/200F (".glb"); never the embeddings and overrides U+202A…202E */
const isolatesOnly = (code, s) => {
  if (!rtl.has(code) || /[\u202a-\u202e]/.test(s)) return false;
  let open = 0;
  for (const c of s) if (/[\u2066-\u2068]/.test(c)) open++; else if (c === '\u2069' && --open < 0) return false;
  return open === 0;
};
const form = (code, k, v, source) => {
  if (v !== v.trim()) fail(`${code}: ${k} starts or ends with white space`);
  if (/[<>]/.test(v)) fail(`${code}: ${k} contains < or > (no HTML in texts)`);
  if (/\n/.test(v)) fail(`${code}: ${k} contains a line break`);
  if (v.includes('  ')) fail(`${code}: ${k} has two spaces in a row`);
  if (/[\u0660-\u0669\u06f0-\u06f9\u0966-\u096f\u09e6-\u09ef\uff10-\uff19]/.test(v)) fail(`${code}: ${k}: digits must be the Western ones (0–9), as the game writes numbers`);
  if (/[\u200e\u200f\u202a-\u202e\u2066-\u2069]/.test(v) && !isolatesOnly(code, v)) fail(`${code}: ${k} contains an invisible direction mark`);
  if (code !== 'en' && /[.!?…]$/.test(source) && !/[.!?…\u3002\uff01\uff1f\u0964\u061f\u06d4;]["\u201d\u00bb\u201c\u2019')\uff09\u300d\u300f]*$/.test(v)) fail(`${code}: ${k}: English ends a sentence, this text does not`);
};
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
    else form(code, k, t[k], en[k]);
  }
  // a language with a script of its own is written in it (at least 93 % of the texts with words in English)
  if (scripts[code]) {
    const worded = keys.filter((k) => /[A-Za-zÀ-ɏ]{3}/.test(en[k]));
    const own = worded.filter((k) => scripts[code].test(t[k] ?? ''));
    if (own.length < worded.length * 0.93) fail(`${code}: only ${own.length} of ${worded.length} texts are written in the script of the language`);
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
