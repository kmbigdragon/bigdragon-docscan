// The npm packages built from this repository, for the release scripts. All of them share the
// root package.json version (scripts/release/sync-versions.mjs keeps them in step).

import { readFileSync } from 'node:fs';
import { join } from 'node:path';
import { repoRoot } from '../lib/toolchain.mjs';

export const PACKAGES = {
  docscan: {
    dir: repoRoot,
    files: ['dist/index.js', 'dist/index.d.ts', 'dist/wasm/docscan.mjs', 'dist/wasm/docscan.wasm'],
    build: 'npm run build',
    /** Version compiled into the wasm module. */
    async builtVersion(dist) {
      const { createDocScanner } = await import(dist);
      return (await createDocScanner()).version;
    },
  },
  'docscan-ml': {
    dir: join(repoRoot, 'packages', 'docscan-ml'),
    files: ['dist/index.js', 'dist/index.d.ts', 'dist/wasm/docscan-ml.mjs', 'dist/wasm/docscan-ml.wasm'],
    build: 'npm run build:ml',
    async builtVersion(dist) {
      const { createPageSegmenter } = await import(dist);
      return (await createPageSegmenter()).version;
    },
  },
};

export function readManifest(dir) {
  return JSON.parse(readFileSync(join(dir, 'package.json'), 'utf8'));
}

export const rootVersion = () => readManifest(repoRoot).version;
