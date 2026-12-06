#!/usr/bin/env node
// Packs an npm tarball into the repository root, without the dev-only `prepare` script (husky):
// npm >= 11 would warn everyone installing the tarball about an unapproved install script.
// package.json is restored afterwards, even on failure. Prints only the tarball file name (for CI).
//   node scripts/release/pack.mjs [docscan|docscan-ml]   (default: docscan)

import { spawnSync } from 'node:child_process';
import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { repoRoot } from '../lib/toolchain.mjs';
import { PACKAGES } from './packages.mjs';

const name = process.argv[2] ?? 'docscan';
const pkg = PACKAGES[name];
if (!pkg) {
  console.error(`Unknown package "${name}"; expected one of ${Object.keys(PACKAGES).join(', ')}`);
  process.exit(1);
}

const manifestPath = join(pkg.dir, 'package.json');
const original = readFileSync(manifestPath, 'utf8');
const manifest = JSON.parse(original);
if (manifest.scripts?.prepare) {
  delete manifest.scripts.prepare;
  writeFileSync(manifestPath, JSON.stringify(manifest, null, 2) + '\n');
}
let result;
try {
  // Fixed command line (no user input): npm is npm.cmd on Windows, which needs a shell.
  result = spawnSync(`npm pack --silent --pack-destination "${repoRoot}"`, {
    cwd: pkg.dir,
    shell: true,
    encoding: 'utf8',
    stdio: ['ignore', 'pipe', 'inherit'],
  });
} finally {
  writeFileSync(manifestPath, original);
}
if (result.status !== 0) process.exit(result.status ?? 1);
console.log(result.stdout.trim().split(/\r?\n/).at(-1));
