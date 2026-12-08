#!/usr/bin/env node
// SPDX-License-Identifier: AGPL-3.0-only
/**
 * 2.4 (playing together): the real server of driving-simulator.ts (its server/ folder, Node ≥ 26) on
 * this machine for a test – a fresh data folder, a free port on 127.0.0.1, an admin account – and a
 * command run against it with FS_TEST_SERVER (its address) and FS_TEST_ADMIN (the admin's token) set.
 *
 *   node tools/net-server.mjs <the server's folder> -- build/net_server_test
 *
 * Exits with the command's code; the server and its data are gone afterwards.
 * (CI: the job "Real server" of .github/workflows/build.yml checks out driving-simulator.ts for it.)
 */
import { spawn } from 'node:child_process';
import { mkdtempSync, rmSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { pathToFileURL } from 'node:url';

const args = process.argv.slice(2);
const dash = args.indexOf('--');
if (dash !== 1 || args.length < 3) {
  console.error('usage: node tools/net-server.mjs <server folder> -- <command> [arguments …]');
  process.exit(2);
}
const dir = resolve(args[0]);
const [cmd, ...cmdArgs] = args.slice(2);

const { createApp } = await import(pathToFileURL(join(dir, 'src/app.ts')).href);
const { loadConfig } = await import(pathToFileURL(join(dir, 'src/config.ts')).href);
const { createAccount } = await import(pathToFileURL(join(dir, 'src/services.ts')).href);

const dataDir = mkdtempSync(join(tmpdir(), 'fs-net-server-'));
const config = loadConfig({ FAHRSIM_LOG: 'quiet' }, { dataDir, port: 0, host: '127.0.0.1', pepper: 'test-pepper-0123456789' });
const app = createApp(config);
const port = await app.listen();
const { token } = createAccount(app.db, config.pepper, 'Admin', { admin: true });
const base = `http://127.0.0.1:${port}`;
console.log(`net-server: ${base} (data in ${dataDir})`);

const child = spawn(cmd, cmdArgs, { stdio: 'inherit', env: { ...process.env, FS_TEST_SERVER: base, FS_TEST_ADMIN: token } });
const code = await new Promise((r) => child.on('exit', (c, sig) => r(c ?? (sig ? 1 : 0))));
await app.close();
rmSync(dataDir, { recursive: true, force: true });
process.exit(code);
