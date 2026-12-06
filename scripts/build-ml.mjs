#!/usr/bin/env node
// Builds packages/docscan-ml: the WebAssembly module (ncnn + the model in models/pageseg) and its
// TypeScript wrapper.
//   node scripts/build-ml.mjs        (npm run build:ml)

import { existsSync } from 'node:fs';
import { join } from 'node:path';
import { findEmscriptenToolchain, repoRoot, run } from './lib/toolchain.mjs';

if (!existsSync(join(repoRoot, 'third_party', 'ncnn', 'wasm', 'lib', 'cmake', 'ncnn'))) {
  console.error('ncnn for WebAssembly is missing: run `npm run ncnn:wasm` first (one-time, a few minutes).');
  process.exit(1);
}
if (!existsSync(join(repoRoot, 'models', 'pageseg', 'pageseg.ncnn.bin'))) {
  console.error('models/pageseg is missing: export a model with ml/docscan_ml/export.py (see docs/ML.md).');
  process.exit(1);
}

run('cmake', ['--preset', 'wasm-ml', `-DCMAKE_TOOLCHAIN_FILE=${findEmscriptenToolchain()}`]);
run('cmake', ['--build', '--preset', 'wasm-ml']);
// tsc from the root devDependencies.
run(process.execPath, [join(repoRoot, 'node_modules', 'typescript', 'bin', 'tsc'), '-p', join('packages', 'docscan-ml', 'tsconfig.json')]);
