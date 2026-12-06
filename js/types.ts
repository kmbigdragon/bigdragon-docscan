/** RGBA pixels, 4 bytes per pixel, row by row: the layout of the browser's `ImageData`. */
export interface ImageLike {
  readonly width: number;
  readonly height: number;
  readonly data: Uint8Array | Uint8ClampedArray;
}

/** Image produced by the library. In a browser: `new ImageData(image.data, image.width, image.height)`. */
export interface RgbaImage {
  width: number;
  height: number;
  /** Always backed by its own (non-shared) ArrayBuffer, as `new ImageData()` requires. */
  data: Uint8ClampedArray<ArrayBuffer>;
}

export interface Point {
  x: number;
  y: number;
}

/** Corners in image pixels, ordered top-left, top-right, bottom-right, bottom-left. */
export type Quad = [Point, Point, Point, Point];

/**
 * Page probability map of a whole photo, from a segmentation model such as docscan-ml's
 * `PageSegmenter`: one byte per cell, 255 = page. Any size: it is stretched over the image.
 */
export interface PageMask {
  readonly width: number;
  readonly height: number;
  readonly data: Uint8Array | Uint8ClampedArray;
}

/** Anything that turns a photo into a `PageMask`, typically docscan-ml's `PageSegmenter`. */
export interface PageSegmenterLike {
  segment(image: ImageLike): PageMask;
}

export interface DetectOptions {
  /** Longest side (px) of the downscaled copy used for detection. Default 640. */
  workingSize?: number;
  /** Minimum document area relative to the image, in [0, 1). Default 0.05. */
  minAreaRatio?: number;
  /**
   * A page mask computed beforehand: the edge-based candidates are ranked by their overlap with it,
   * and a quad fitted to it competes with them. Prefer `segmenter`, which only runs when needed.
   */
  pageMask?: PageMask;
  /**
   * Segmentation model for hard photos (clutter, occluded or low-contrast page edges), e.g.
   * `await createPageSegmenter()` from docscan-ml. It runs only when the classical detection is
   * uncertain (confidence below `segmenterThreshold`), then detection runs again with its mask.
   */
  segmenter?: PageSegmenterLike;
  /**
   * Confidence below which `segmenter` runs. Default `scanner.pageMaskThreshold` (0.7, chosen on the
   * SmartDoc dev split). Above 1: always run it.
   */
  segmenterThreshold?: number;
}

export interface DetectResult {
  found: boolean;
  /** Heuristic score in [0, 1]. */
  confidence: number;
  /** Detected corners, or the full image frame when `found` is false. */
  corners: Quad;
  /** Whether a page mask (from `pageMask` or `segmenter`) took part in the result. */
  usedPageMask: boolean;
}

export interface WarpOptions {
  /** Long side / short side of the real document, see `AspectRatio`. Default: estimated from the corners. */
  aspectRatio?: number;
  /** Upper bound for the longest output side (px). Default: no limit. */
  maxOutputSize?: number;
}

/** Scan filters: unchanged, grayscale, black & white (text), "magic color" (white paper, vivid ink). */
export type EnhanceMode = 'none' | 'gray' | 'bw' | 'magic';

export interface ScanOptions {
  detect?: DetectOptions;
  /**
   * Skip detection and use this result instead: corners the user adjusted, or an earlier `detect()`.
   * With `found: false` the whole photo is kept.
   */
  detection?: Pick<DetectResult, 'found' | 'corners'> & Partial<DetectResult>;
  warp?: WarpOptions;
  /** Default 'none'. */
  enhance?: EnhanceMode;
}

export interface ScanResult {
  detection: DetectResult;
  image: RgbaImage;
}

export interface CreateOptions {
  /** Where to fetch `docscan.wasm` from (CDN, bundler asset URL...). */
  locateFile?: (path: string, scriptDirectory: string) => string;
  /** The wasm bytes, if you already have them (skips the fetch). */
  wasmBinary?: ArrayBuffer | Uint8Array;
}
