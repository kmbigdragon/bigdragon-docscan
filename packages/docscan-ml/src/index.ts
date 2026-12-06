import createDocScanMlModule, { type DocScanMlModule } from './wasm/docscan-ml.mjs';
import type { CreateSegmenterOptions, ImageLike, ModelInfo, PageMask, SegmenterModel } from './types.js';

export type * from './types.js';

const MAX_SIDE = 65535;

// In every supported runtime (browsers, Node >= 11), but not in the ES2022 lib this package compiles against.
declare const TextEncoder: { new (): { encode(input: string): Uint8Array } };

function bytesOf(value: string | Uint8Array | ArrayBuffer): Uint8Array {
  if (typeof value === 'string') return new TextEncoder().encode(value);
  return value instanceof ArrayBuffer ? new Uint8Array(value) : value;
}

function checkImage(image: ImageLike): void {
  if (image == null || typeof image !== 'object') {
    throw new Error('image is required: { width, height, data }');
  }
  const { width, height, data } = image;
  if (!Number.isInteger(width) || !Number.isInteger(height) || width < 1 || height < 1 || width > MAX_SIDE || height > MAX_SIDE) {
    throw new Error(`image.width and image.height must be integers in [1, ${MAX_SIDE}]`);
  }
  if (!(data instanceof Uint8Array || data instanceof Uint8ClampedArray)) {
    throw new Error('image.data must be a Uint8Array or Uint8ClampedArray of RGBA pixels');
  }
  if (data.length !== width * height * 4) {
    throw new Error('image.data must hold width * height * 4 bytes (RGBA)');
  }
}

/**
 * The docscan-ml page segmentation model. `segment()` is synchronous and CPU-bound (a few tens of
 * milliseconds): in a browser, run it in the same Web Worker as docscan.
 *
 * Usually you hand it to docscan, which only runs it on photos its classical detector is unsure about:
 *
 *     const segmenter = await createPageSegmenter();
 *     scanner.detect(photo, { segmenter });
 */
export class PageSegmenter {
  readonly #module: DocScanMlModule;
  readonly #modelInfo: ModelInfo | null;

  private constructor(module: DocScanMlModule, modelInfo: ModelInfo | null) {
    this.#module = module;
    this.#modelInfo = modelInfo;
  }

  /** Downloads and instantiates the WebAssembly module, then loads the model. */
  static async create(options: CreateSegmenterOptions = {}): Promise<PageSegmenter> {
    const { model, ...moduleOptions } = options;
    const module = await createDocScanMlModule(moduleOptions);
    if (model) {
      PageSegmenter.#load(module, model);
      return new PageSegmenter(module, null);
    }
    if (!module._dsml_load_builtin()) {
      throw new Error(`docscan-ml: cannot load the built-in model: ${module.UTF8ToString(module._dsml_error())}`);
    }
    return new PageSegmenter(module, JSON.parse(module.UTF8ToString(module._dsml_builtin_model_info())) as ModelInfo);
  }

  static #load(module: DocScanMlModule, model: SegmenterModel): void {
    const param = bytesOf(model.param);
    const bin = bytesOf(model.bin);
    const paramPointer = module._malloc(param.length);
    const binPointer = module._malloc(bin.length);
    try {
      module.HEAPU8.set(param, paramPointer);
      module.HEAPU8.set(bin, binPointer);
      if (!module._dsml_load(paramPointer, param.length, binPointer, bin.length, model.inputSize ?? 256)) {
        throw new Error(`docscan-ml: cannot load the model: ${module.UTF8ToString(module._dsml_error())}`);
      }
    } finally {
      module._free(paramPointer);
      module._free(binPointer);
    }
  }

  /** Version of docscan-ml (same as the docscan release it was built with). */
  get version(): string {
    return this.#module.UTF8ToString(this.#module._dsml_version());
  }

  /** Side of the square mask `segment()` returns. */
  get inputSize(): number {
    return this.#module._dsml_input_size();
  }

  /** Metadata of the built-in model; `null` for a model passed to `create()`. */
  get modelInfo(): ModelInfo | null {
    return this.#modelInfo;
  }

  /** Page probability map of an RGBA photo (e.g. canvas `ImageData`). */
  segment(image: ImageLike): PageMask {
    checkImage(image);
    const module = this.#module;
    const size = this.inputSize;
    const input = module._malloc(image.data.length);
    const output = module._malloc(size * size);
    try {
      module.HEAPU8.set(image.data, input); // after both allocations: the heap may have grown
      if (!module._dsml_segment(input, image.width, image.height, output)) {
        throw new Error(`docscan-ml: ${module.UTF8ToString(module._dsml_error())}`);
      }
      return { width: size, height: size, data: module.HEAPU8.slice(output, output + size * size) };
    } finally {
      module._free(input);
      module._free(output);
    }
  }
}

/** Shorthand for `PageSegmenter.create()`. */
export function createPageSegmenter(options?: CreateSegmenterOptions): Promise<PageSegmenter> {
  return PageSegmenter.create(options);
}
