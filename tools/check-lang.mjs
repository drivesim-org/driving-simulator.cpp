#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * Repository language check (EN/DE only for code, comments, scripts, and docs):
 *
 *   node tools/check-lang.mjs
 *
 * Scans tracked files under src/, tests/, tools/, and docs/ for Cyrillic
 * characters (Unicode block U+0400..U+04FF), skipping explicit i18n/localization
 * allowlist entries. Exits 0 if clean, or 1 printing every `file:line: snippet`.
 */
import { execFileSync } from 'node:child_process';
import { readFileSync, statSync } from 'node:fs';
import { dirname, join, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const ROOT = resolve(dirname(fileURLToPath(import.meta.url)), '..');
const SCAN_DIRS = ['src', 'tests', 'tools', 'docs'];

// Legitimate localization directories excluded from the EN/DE-only source check.
const ALLOW_PREFIXES = [
  'external/progressive-engine/src/i18n/',
  'src/i18n/',
  'web/i18n/',
  'web/lang/',
  'web/wiki/',
];

// Explicit i18n/CLDR runtime tables and Cyrillic test fixtures.
const ALLOW_FILES = new Set([
  'external/progressive-engine/src/platform/native/intl_native.cpp',
  'external/progressive-engine/tests/i18n_test.cpp',
  'tests/editor_shell26_test.cpp',
  'tests/i18n_test.cpp',
  'tools/i18n-export.mjs',
]);

const CYRILLIC_RE = /[\u0400-\u04FF]/;
const MAX_SNIPPET = 160;

const isAllowlisted = (relPath) =>
  ALLOW_FILES.has(relPath) || ALLOW_PREFIXES.some((prefix) => relPath.startsWith(prefix));

const tracked = execFileSync('git', ['ls-files', '-z', '--', ...SCAN_DIRS], { cwd: ROOT })
  .toString('utf8')
  .split('\0')
  .filter(Boolean);

let scanned = 0;
let skipped = 0;
let violations = 0;
let badFiles = 0;

for (const relPath of tracked) {
  if (isAllowlisted(relPath)) {
    skipped++;
    continue;
  }

  const absPath = join(ROOT, relPath);
  let st;
  try {
    st = statSync(absPath);
  } catch {
    continue;
  }
  if (!st.isFile()) continue;

  const raw = readFileSync(absPath);
  // Skip binary files (NUL byte in the leading 8 KB).
  if (raw.subarray(0, 8000).includes(0)) continue;

  scanned++;
  const lines = raw.toString('utf8').split(/\r?\n/);
  let fileBad = false;

  for (let i = 0; i < lines.length; i++) {
    if (!CYRILLIC_RE.test(lines[i])) continue;
    if (!fileBad) {
      fileBad = true;
      badFiles++;
    }
    violations++;
    const trimmed = lines[i].trim();
    const snippet = trimmed.length > MAX_SNIPPET ? `${trimmed.slice(0, MAX_SNIPPET)}...` : trimmed;
    console.error(`${relPath}:${i + 1}: ${snippet}`);
  }
}

if (violations > 0) {
  console.error(
    `check-lang: FAILED - ${violations} Cyrillic line(s) in ${badFiles} file(s) ` +
      `(only English and German are allowed in src/, tests/, tools/, docs/)`,
  );
  process.exit(1);
}

console.log(`check-lang: OK (${scanned} files scanned, ${skipped} allowlisted, 0 violations)`);
