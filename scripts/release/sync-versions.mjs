#!/usr/bin/env node
// Gives every package in packages/ the root package.json version. Run by `npm version` (the
// `version` lifecycle script), after it bumped the root and before it commits, so one release
// commit and tag cover all packages.
//   node scripts/release/sync-versions.mjs [--check]   (--check: only report a mismatch)

import { readFileSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { PACKAGES, rootVersion } from './packages.mjs';

const check = process.argv.includes('--check');
const version = rootVersion();
let stale = 0;
for (const [name, { dir }] of Object.entries(PACKAGES)) {
  const file = join(dir, 'package.json');
  const text = readFileSync(file, 'utf8');
  const manifest = JSON.parse(text);
  if (manifest.version === version) continue;
  if (check) {
    console.error(`${name}: version ${manifest.version}, expected ${version} (run node scripts/release/sync-versions.mjs)`);
    stale++;
    continue;
  }
  // Replace only the version field, so the file keeps its formatting.
  writeFileSync(file, text.replace(/("version":\s*")[^"]*(")/, `$1${version}$2`));
  console.log(`${name}: ${manifest.version} -> ${version}`);
}
if (stale > 0) process.exit(1);
