// Tests of docscan-ml's JavaScript API (packages/docscan-ml/dist), alone and with docscan (dist/).
// Run with `npm run test:ml` after `npm run build` and `npm run build:ml`.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { before, test } from 'node:test';
import { createDocScanner } from '../../../dist/index.js';
import { createPageSegmenter } from '../dist/index.js';

const repo = new URL('../../../', import.meta.url);

/** Point-in-convex-polygon test for clockwise (on screen) corners. */
function isInside(corners, x, y) {
  return corners.every((a, i) => {
    const b = corners[(i + 1) % corners.length];
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x) >= 0;
  });
}

/** Light page with dark "text" lines on a darker table, as RGBA. */
function renderDocument(width, height, corners) {
  const data = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      let value = 70 + ((x * 7 + y * 13) % 11);
      if (isInside(corners, x, y)) value = y % 24 < 4 && (x % 50) < 40 ? 50 : 232;
      data.set([value, value - 4, value - 8, 255], (y * width + x) * 4);
    }
  }
  return { width, height, data };
}

function maskIoU(mask, width, height, corners) {
  let intersection = 0;
  let union = 0;
  for (let y = 0; y < mask.height; y++) {
    for (let x = 0; x < mask.width; x++) {
      const predicted = mask.data[y * mask.width + x] > 127;
      const truth = isInside(corners, ((x + 0.5) * width) / mask.width, ((y + 0.5) * height) / mask.height);
      intersection += predicted && truth ? 1 : 0;
      union += predicted || truth ? 1 : 0;
    }
  }
  return union ? intersection / union : 1;
}

const page = [
  { x: 150, y: 100 },
  { x: 640, y: 130 },
  { x: 680, y: 520 },
  { x: 110, y: 490 },
];
const photo = renderDocument(800, 600, page);
let segmenter;

before(async () => {
  segmenter = await createPageSegmenter();
});

test('version matches both package.json files', () => {
  const root = JSON.parse(readFileSync(new URL('package.json', repo), 'utf8'));
  const own = JSON.parse(readFileSync(new URL('../package.json', import.meta.url), 'utf8'));
  assert.equal(segmenter.version, root.version);
  assert.equal(own.version, root.version);
});

test('the built-in model describes itself', () => {
  assert.equal(segmenter.inputSize, 256);
  assert.equal(segmenter.modelInfo.inputSize, 256);
  assert.equal(typeof segmenter.modelInfo.name, 'string');
  assert.ok(segmenter.modelInfo.parameters > 1000);
});

test('segment returns a square page mask that covers the page', () => {
  const mask = segmenter.segment(photo);
  assert.equal(mask.width, 256);
  assert.equal(mask.height, 256);
  assert.ok(mask.data instanceof Uint8Array);
  assert.equal(mask.data.length, 256 * 256);
  const iou = maskIoU(mask, photo.width, photo.height, page);
  assert.ok(iou > 0.85, `mask IoU ${iou.toFixed(3)}`);
});

test('a model can be passed in (same files as the built-in one)', async () => {
  const custom = await createPageSegmenter({
    model: {
      param: readFileSync(new URL('models/pageseg/pageseg.ncnn.param', repo), 'utf8'),
      bin: readFileSync(new URL('models/pageseg/pageseg.ncnn.bin', repo)),
    },
  });
  assert.equal(custom.modelInfo, null);
  assert.deepEqual(custom.segment(photo).data, segmenter.segment(photo).data);
});

test('invalid models and images throw clear errors', async () => {
  await assert.rejects(
    createPageSegmenter({ model: { param: 'not a model', bin: new Uint8Array(8) } }),
    /cannot load the model: invalid model \.param/,
  );
  assert.throws(() => segmenter.segment({ width: 10, height: 10, data: new Uint8Array(3) }), /width \* height \* 4/);
  assert.throws(() => segmenter.segment({ width: 0, height: 10, data: new Uint8Array(0) }), /integers/);
  assert.throws(() => segmenter.segment(null), /image is required/);
});

test('docscan uses it as a segmenter', async () => {
  const scanner = await createDocScanner();
  const result = scanner.detect(photo, { segmenter, segmenterThreshold: 2 });
  assert.equal(result.found, true);
  assert.equal(result.usedPageMask, true);
  result.corners.forEach((corner, i) => {
    assert.ok(Math.hypot(corner.x - page[i].x, corner.y - page[i].y) < 8, `corner ${i}: ${JSON.stringify(corner)}`);
  });
  const { image } = scanner.scan(photo, { detect: { segmenter, segmenterThreshold: 2 }, warp: { maxOutputSize: 400 } });
  assert.equal(Math.max(image.width, image.height), 400);
});
