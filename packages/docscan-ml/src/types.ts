/** RGBA pixels, 4 bytes per pixel, row by row: the layout of the browser's `ImageData`. */
export interface ImageLike {
  readonly width: number;
  readonly height: number;
  readonly data: Uint8Array | Uint8ClampedArray;
}

/**
 * Page probability map of the whole photo, row by row: 255 = page, 0 = background. It is square
 * (`inputSize` x `inputSize`) whatever the photo's shape: stretch it back over the photo. Pass it to
 * docscan as `DetectOptions.pageMask`, or let docscan call `segment()` via `DetectOptions.segmenter`.
 */
export interface PageMask {
  width: number;
  height: number;
  data: Uint8Array;
}

/** An ncnn model exported by ml/docscan_ml/export.py, to use instead of the built-in one. */
export interface SegmenterModel {
  /** pageseg.ncnn.param (text). */
  param: string | Uint8Array | ArrayBuffer;
  /** pageseg.ncnn.bin. */
  bin: Uint8Array | ArrayBuffer;
  /** Side of the square input the model was trained for. Default 256. */
  inputSize?: number;
}

/** Metadata of the built-in model (models/pageseg/pageseg.json in the repository). */
export interface ModelInfo {
  name: string;
  parameters: number;
  inputSize: number;
  exported: string;
  [key: string]: unknown;
}

export interface CreateSegmenterOptions {
  /** Where to fetch `docscan-ml.wasm` from (CDN, bundler asset URL...). */
  locateFile?: (path: string, scriptDirectory: string) => string;
  /** The wasm bytes, if you already have them (skips the fetch). */
  wasmBinary?: ArrayBuffer | Uint8Array;
  /** A model of your own (e.g. fine-tuned on your documents). Default: the built-in model. */
  model?: SegmenterModel;
}
