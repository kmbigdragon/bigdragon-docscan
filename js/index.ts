import createDocScanModule, { type DocScanModule } from './wasm/docscan.mjs';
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
} from './types.js';

export type * from './types.js';

/** Real-world proportions (long side / short side) for `WarpOptions.aspectRatio`. */
export const AspectRatio = Object.freeze({
  /** ISO 216 A-series paper (A3, A4, A5...). */
  A4: 297 / 210,
  /** US Letter. */
  LETTER: 11 / 8.5,
  /** ISO/IEC 7810 ID-1: ID cards, bank cards, driving licences. */
  ID_CARD: 85.6 / 53.98,
});

/**
 * A loaded scanner. All methods are synchronous and CPU-bound: in a browser, call them from a
 * Web Worker to keep the page responsive. Invalid input throws an `Error`.
 */
export class DocScanner {
  readonly #module: DocScanModule;

  private constructor(module: DocScanModule) {
    this.#module = module;
  }

  /** Downloads and instantiates the WebAssembly module. */
  static async create(options: CreateOptions = {}): Promise<DocScanner> {
    return new DocScanner(await createDocScanModule(options));
  }

  /** Version of the native core. */
  get version(): string {
    return this.#module.version();
  }

  /** Default `DetectOptions.segmenterThreshold`: below this confidence the segmenter runs. */
  get pageMaskThreshold(): number {
    return this.#module.pageMaskThreshold();
  }

  /**
   * Finds the document/card outline. Show `corners` to the user so they can adjust them.
   * With `options.segmenter`, uncertain photos get a second pass guided by the segmentation model.
   */
  detect(image: ImageLike, options: DetectOptions = {}): DetectResult {
    const { segmenter, segmenterThreshold, ...detectOptions } = options;
    if (!segmenter || detectOptions.pageMask) {
      return this.#module.detect(image, detectOptions);
    }
    const threshold = segmenterThreshold ?? this.pageMaskThreshold;
    if (threshold > 1) {
      return this.#module.detect(image, { ...detectOptions, pageMask: segmenter.segment(image) });
    }
    // The edge analysis runs once: an uncertain first answer only gets the mask's candidates added.
    const first = this.#module.detectFirst(image, detectOptions);
    try {
      if (first.found && first.confidence >= threshold) {
        return first;
      }
      return this.#module.detectWithPageMask(segmenter.segment(image));
    } finally {
      this.#module.releaseDetection();
    }
  }

  /** Cuts out the quad and removes the perspective. */
  warp(image: ImageLike, corners: Quad, options: WarpOptions = {}): RgbaImage {
    return this.#module.warp(image, corners, options);
  }

  /**
   * Follows the real border of the page near `corners`, which is curved for an open book or a bent
   * sheet. When the result is `curved`, pass it to `dewarp` instead of calling `warp`.
   */
  traceOutline(image: ImageLike, corners: Quad, options: CurveOptions = {}): TracedOutline {
    return this.#module.traceOutline(image, corners, options);
  }

  /** Cuts out a page with curved sides and flattens it, the squeezed text near a spine included. */
  dewarp(image: ImageLike, outline: PageOutline, options: WarpOptions = {}): RgbaImage {
    return this.#module.dewarp(image, outline, options);
  }

  /** Applies a scan filter, typically to the output of `warp`. */
  enhance(image: ImageLike, mode: EnhanceMode = 'magic'): RgbaImage {
    return this.#module.enhance(image, mode);
  }

  /** detect → warp (or `dewarp`) → enhance in one call. Keeps the whole frame when nothing is detected. */
  scan(image: ImageLike, options: ScanOptions = {}): ScanResult {
    if (!options.detection && options.detect?.segmenter) {
      // The cascade runs in JavaScript (the segmenter is another module): detect first, then let
      // the core warp and enhance with that detection.
      return this.#module.scan(image, { ...options, detection: this.detect(image, options.detect) });
    }
    return this.#module.scan(image, options);
  }
}

/** Shorthand for `DocScanner.create()`. */
export function createDocScanner(options?: CreateOptions): Promise<DocScanner> {
  return DocScanner.create(options);
}
