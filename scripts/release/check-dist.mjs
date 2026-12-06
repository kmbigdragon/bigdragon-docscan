#!/usr/bin/env node
// Runs before `npm pack` / `npm publish` (the `prepack` script of each package): refuses to
// package a missing or stale build. Prints nothing on success so `npm pack --silent` still prints
// only the file name.
//   node scripts/release/check-dist.mjs [docscan|docscan-ml]   (default: docscan)

import { existsSync, readFileSync } from 'node:fs';
import { join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { repoRoot } from '../lib/toolchain.mjs';
import { PACKAGES, readManifest, rootVersion } from './packages.mjs';

const name = process.argv[2] ?? 'docscan';
const fail = (message) => {
  console.error(`prepack (${name}): ${message}`);
  process.exit(1);
};
const pkg = PACKAGES[name];
if (!pkg) fail(`unknown package; expected one of ${Object.keys(PACKAGES).join(', ')}`);

for (const file of pkg.files) {
  if (!existsSync(join(pkg.dir, file))) fail(`${file} is missing - run \`${pkg.build}\` first.`);
}

// npm ships the LICENSE file of the package directory: each package carries the repository's.
const licensePath = join(pkg.dir, 'LICENSE');
if (!existsSync(licensePath) || readFileSync(licensePath, 'utf8') !== readFileSync(join(repoRoot, 'LICENSE'), 'utf8')) {
  fail(`${licensePath} is missing or differs from the repository LICENSE - copy it from the root.`);
}

// All packages carry the root version, and it is compiled into each wasm module from the root
// package.json: a mismatch means an unsynced manifest or a stale build.
const version = rootVersion();
const manifest = readManifest(pkg.dir);
if (manifest.version !== version) {
  fail(`package.json says ${manifest.version} but the repository is at ${version} - run \`node scripts/release/sync-versions.mjs\`.`);
}
const built = await pkg.builtVersion(pathToFileURL(join(pkg.dir, 'dist', 'index.js')).href);
if (built !== version) fail(`dist/ was built for ${built} but package.json says ${version} - run \`${pkg.build}\`.`);
