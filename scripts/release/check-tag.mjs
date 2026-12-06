#!/usr/bin/env node
// Release guard: the pushed tag must be exactly "v" + package.json version, and every package in
// packages/ must carry that version too.
//   node scripts/release/check-tag.mjs v0.2.0

import { PACKAGES, readManifest, rootVersion } from './packages.mjs';

const tag = process.argv[2] ?? '';
const version = rootVersion();
if (tag !== `v${version}`) {
  console.error(`Tag "${tag}" does not match package.json version "${version}" (expected "v${version}").`);
  console.error('Bump the version with `npm version <new-version>`, which also creates the matching tag.');
  process.exit(1);
}
const stale = Object.entries(PACKAGES).filter(([, { dir }]) => readManifest(dir).version !== version);
if (stale.length > 0) {
  for (const [name, { dir }] of stale) console.error(`${name} is at ${readManifest(dir).version}, not ${version}.`);
  console.error('`npm version` syncs them (scripts/release/sync-versions.mjs); run it, commit, and tag again.');
  process.exit(1);
}
console.log(`Tag ${tag} matches package.json (${Object.keys(PACKAGES).join(', ')}).`);
