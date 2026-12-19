// Types of the Emscripten-generated module (dist/wasm/docscan.mjs).
// Keep in sync with bindings/wasm/docscan_wasm.cpp.

import type {
  CreateOptions,
  CurveOptions,
  DetectOptions,
  DetectResult,
  EnhanceMode,
  ImageLike,
  PageOutline,
  Quad,
  RgbaImage,
  ScanOptions,
  ScanResult,
  TracedOutline,
  WarpOptions,
} from '../types.js';

export interface DocScanModule {
  version(): string;
  pageMaskThreshold(): number;
  detect(image: ImageLike, options: DetectOptions): DetectResult;
  /** Cascade, step 1: detects and keeps the edge analysis for detectWithPageMask(). */
  detectFirst(image: ImageLike, options: DetectOptions): DetectResult;
  /** Cascade, step 2: adds a page mask to the kept analysis. */
  detectWithPageMask(pageMask: NonNullable<DetectOptions['pageMask']>): DetectResult;
  /** Frees what detectFirst() kept. */
  releaseDetection(): void;
  warp(image: ImageLike, corners: Quad, options: WarpOptions): RgbaImage;
  traceOutline(image: ImageLike, corners: Quad, options: CurveOptions): TracedOutline;
  dewarp(image: ImageLike, outline: PageOutline, options: WarpOptions): RgbaImage;
  enhance(image: ImageLike, mode: EnhanceMode): RgbaImage;
  scan(image: ImageLike, options: ScanOptions): ScanResult;
}

declare function createDocScanModule(options?: CreateOptions): Promise<DocScanModule>;
export default createDocScanModule;
