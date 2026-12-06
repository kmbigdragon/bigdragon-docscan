#!/usr/bin/env node
// Installs packed tarballs into a fresh, empty project and uses them the way a consumer would:
// catches files missing from `files`, broken `exports`, or a wasm that is not found at runtime.
// With a docscan-ml tarball as well, also checks the page segmenter and the cascade.
//   node scripts/release/smoke-test-package.mjs docscan-0.1.0.tgz [docscan-ml-0.1.0.tgz]
//   node scripts/release/smoke-test-package.mjs https://github.com/<owner>/<repo>/releases/download/v0.1.0/docscan-0.1.0.tgz

import { spawnSync } from 'node:child_process';
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { basename, join, resolve } from 'node:path';

const tarballs = process.argv.slice(2);
if (tarballs.length === 0) {
  console.error('Usage: node scripts/release/smoke-test-package.mjs <docscan.tgz> [<docscan-ml.tgz>]');
  process.exit(1);
}
const withMl = tarballs.some((file) => basename(file).startsWith('docscan-ml-'));

const project = mkdtempSync(join(tmpdir(), 'docscan-smoke-'));
try {
  writeFileSync(join(project, 'package.json'), JSON.stringify({ name: 'smoke', private: true, type: 'module' }));
  // npm is npm.cmd on Windows, which Node only spawns through a shell: pass one quoted command line.
  const sources = tarballs.map((file) => `"${/^https?:\/\//.test(file) ? file : resolve(file)}"`);
  // --allow-remote=all: npm >= 12 refuses tarball URLs by default (checking a published release).
  const install = spawnSync(`npm install --no-audit --no-fund --allow-remote=all ${sources.join(' ')}`, {
    cwd: project,
    stdio: 'inherit',
    shell: true,
  });
  if (install.status !== 0) throw new Error('npm install of the tarball(s) failed');

  writeFileSync(
    join(project, 'smoke.mjs'),
    `import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { createDocScanner, AspectRatio } from 'docscan';

const { version } = JSON.parse(readFileSync('node_modules/docscan/package.json', 'utf8'));
const scanner = await createDocScanner();
assert.equal(scanner.version, version, 'wasm version matches package.json');

// Light page on a dark background.
const width = 320, height = 240;
const data = new Uint8ClampedArray(width * height * 4);
for (let y = 0; y < height; y++)
  for (let x = 0; x < width; x++) {
    const v = x >= 60 && x < 260 && y >= 40 && y < 200 ? 235 : 50;
    data.set([v, v, v, 255], (y * width + x) * 4);
  }
const page = { width, height, data };
const { detection, image } = scanner.scan(page, { enhance: 'bw' });
assert.equal(detection.found, true, 'page found');
assert.ok(Math.abs(image.width - 200) <= 4 && Math.abs(image.height - 160) <= 4, 'cropped size');
assert.ok(AspectRatio.A4 > 1.4);
console.log('smoke test passed: docscan ' + version);

if (${withMl}) {
  const { createPageSegmenter } = await import('docscan-ml');
  const ml = JSON.parse(readFileSync('node_modules/docscan-ml/package.json', 'utf8'));
  const segmenter = await createPageSegmenter();
  assert.equal(segmenter.version, ml.version, 'docscan-ml wasm version matches its package.json');
  assert.equal(ml.version, version, 'docscan and docscan-ml versions match');
  const mask = segmenter.segment(page);
  assert.equal(mask.width, segmenter.inputSize);
  assert.equal(mask.data.length, mask.width * mask.height);
  // Threshold above 1: the cascade always runs the model.
  const cascade = scanner.detect(page, { segmenter, segmenterThreshold: 2 });
  assert.equal(cascade.usedPageMask, true, 'cascade used the page mask');
  assert.equal(cascade.found, true, 'page found with the mask');
  console.log('smoke test passed: docscan-ml ' + ml.version + ' (' + segmenter.modelInfo.name + ')');
}
`,
  );
  const run = spawnSync(process.execPath, ['smoke.mjs'], { cwd: project, stdio: 'inherit' });
  if (run.status !== 0) throw new Error('smoke test failed');
} finally {
  rmSync(project, { recursive: true, force: true });
}
