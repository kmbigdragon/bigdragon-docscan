// Types of the Emscripten-generated module (dist/wasm/docscan-ml.mjs).
// Keep in sync with bindings/wasm-ml/docscan_ml_wasm.cpp.

import type { CreateSegmenterOptions } from '../types.js';

export interface DocScanMlModule {
  /** The current view of the wasm memory (replaced when memory grows: read it after allocating). */
  HEAPU8: Uint8Array;
  UTF8ToString(pointer: number): string;
  _malloc(size: number): number;
  _free(pointer: number): void;
  _dsml_version(): number;
  _dsml_builtin_model_info(): number;
  _dsml_load_builtin(): number;
  _dsml_load(param: number, paramSize: number, bin: number, binSize: number, inputSize: number): number;
  _dsml_input_size(): number;
  _dsml_segment(rgba: number, width: number, height: number, out: number): number;
  _dsml_error(): number;
}

declare function createDocScanMlModule(options?: Omit<CreateSegmenterOptions, 'model'>): Promise<DocScanMlModule>;
export default createDocScanMlModule;
