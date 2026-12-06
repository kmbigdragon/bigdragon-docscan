#!/usr/bin/env node
// Builds a minimal static ncnn (the neural-network runtime of docscan-ml). Run once per target:
//
//   node scripts/build-ncnn.mjs --target wasm     # for packages/docscan-ml (npm run build:ml)
//   node scripts/build-ncnn.mjs --target native   # for docscan-bench / docscan-cli --model
//   options: [--version 20261020] [--clean]
//
// Result: third_party/ncnn/<target> (CMake package, lib/cmake/ncnn).
//
// Only the layers in LAYERS are compiled in: this is what keeps docscan-ml.wasm small. If you
// change the network architecture and loading fails with "layer X not exists or registered",
// add X here and rebuild with --clean.

import { existsSync, readFileSync, rmSync } from 'node:fs';
import { join } from 'node:path';
import { parseArgs } from 'node:util';
import { findEmscriptenToolchain, repoRoot, run } from './lib/toolchain.mjs';

// Layers of the exported PageSegNet (models/pageseg/pageseg.ncnn.param) plus the ones ncnn
// creates internally (fused activations, layout packing, padding, fp16 casts, InnerProduct's
// flatten).
const LAYERS = [
  'Input', 'MemoryData', 'Split', 'Concat', 'BinaryOp',
  'Convolution', 'ConvolutionDepthWise', 'InnerProduct', 'Pooling', 'Interp',
  'ReLU', 'Clip', 'Sigmoid', 'HardSigmoid', 'HardSwish',
  'Flatten', 'Packing', 'Padding', 'Crop', 'Cast',
];

const { values: options } = parseArgs({
  options: {
    target: { type: 'string' },
    version: { type: 'string', default: process.env.NCNN_VERSION ?? '20261020' },
    clean: { type: 'boolean', default: false },
  },
});
if (options.target !== 'wasm' && options.target !== 'native') {
  console.error('Usage: node scripts/build-ncnn.mjs --target wasm|native [--version 20261020] [--clean]');
  process.exit(1);
}
const wasm = options.target === 'wasm';

const base = join(repoRoot, 'third_party', 'ncnn');
const sourceDir = join(base, `src-${options.version}`);
const buildDir = join(base, `build-${options.target}-${options.version}`);
const installDir = join(base, options.target);

if (options.clean) {
  rmSync(buildDir, { recursive: true, force: true });
  rmSync(installDir, { recursive: true, force: true });
}
if (!existsSync(sourceDir)) {
  run('git', ['clone', '--depth', '1', '--branch', options.version, 'https://github.com/Tencent/ncnn.git', sourceDir]);
}

// Every layer ncnn knows, from its own source list; all but LAYERS are switched off.
const known = [...readFileSync(join(sourceDir, 'src', 'CMakeLists.txt'), 'utf8').matchAll(/ncnn_add_layer\((\w+)/g)].map(
  (match) => match[1],
);
const missing = LAYERS.filter((layer) => !known.includes(layer));
if (missing.length > 0) throw new Error(`ncnn ${options.version} has no layer(s): ${missing.join(', ')}`);
const layerFlags = known.map((layer) => `-DWITH_LAYER_${layer.toLowerCase()}=${LAYERS.includes(layer) ? 'ON' : 'OFF'}`);

const common = [
  '-S', sourceDir,
  '-B', buildDir,
  '-G', 'Ninja',
  '-DCMAKE_BUILD_TYPE=Release',
  `-DCMAKE_INSTALL_PREFIX=${installDir}`,
  '-DNCNN_SHARED_LIB=OFF',
  '-DNCNN_VULKAN=OFF',
  '-DNCNN_OPENMP=OFF', // docscan runs one inference per call; the bench parallelises across images
  '-DNCNN_SIMPLEOCV=OFF',
  '-DNCNN_PIXEL=OFF', // docscan-ml does its own (area) resize from RGBA
  '-DNCNN_PIXEL_ROTATE=OFF',
  '-DNCNN_PIXEL_AFFINE=OFF',
  '-DNCNN_PIXEL_DRAWING=OFF',
  '-DNCNN_C_API=OFF',
  '-DNCNN_PLATFORM_API=OFF',
  '-DNCNN_INT8=OFF',
  '-DNCNN_BF16=OFF',
  '-DNCNN_BUILD_TOOLS=OFF',
  '-DNCNN_BUILD_EXAMPLES=OFF',
  '-DNCNN_BUILD_BENCHMARK=OFF',
  '-DNCNN_BUILD_TESTS=OFF',
  ...layerFlags,
];

const target = wasm
  ? [
      `-DCMAKE_TOOLCHAIN_FILE=${findEmscriptenToolchain()}`,
      // Single-threaded, WebAssembly SIMD128 (ncnn maps its SSE2 kernels onto it). Keep SIMD in
      // sync with DOCSCAN_WASM_SIMD.
      '-DNCNN_THREADS=OFF',
      '-DNCNN_SIMPLEOMP=OFF',
      '-DNCNN_RUNTIME_CPU=OFF',
      '-DNCNN_SSE2=ON',
      '-DNCNN_AVX=OFF',
      '-DNCNN_AVX2=OFF',
      '-DNCNN_AVX512=OFF',
      '-DNCNN_STDIO=OFF', // models are loaded from memory
      '-DNCNN_DISABLE_RTTI=ON',
      '-DNCNN_DISABLE_EXCEPTION=ON',
    ]
  : ['-DNCNN_THREADS=ON', '-DNCNN_RUNTIME_CPU=ON'];

run('cmake', [...common, ...target]);
run('cmake', ['--build', buildDir, '--parallel']);
run('cmake', ['--install', buildDir]);

console.log(`\nncnn ${options.version} (${options.target}, ${LAYERS.length} layers) installed to ${installDir}`);
