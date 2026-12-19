// Tests of the published JavaScript API (dist/), run with `npm test` after `npm run build`.

import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { before, test } from 'node:test';
import { AspectRatio, createDocScanner } from '../../dist/index.js';

/** Light convex quad (the "page") on a dark background, as RGBA pixels. */
function renderDocument(width, height, corners) {
  const data = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const value = isInside(corners, x, y) ? 235 : 60;
      data.set([value, value, value, 255], (y * width + x) * 4);
    }
  }
  return { width, height, data };
}

/** Point-in-convex-polygon test for clockwise (on screen) corners. */
function isInside(corners, x, y) {
  return corners.every((a, i) => {
    const b = corners[(i + 1) % corners.length];
    return (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x) >= 0;
  });
}

function assertCornersNear(actual, expected, tolerance) {
  actual.forEach((corner, i) => {
    assert.ok(Math.abs(corner.x - expected[i].x) <= tolerance, `corner ${i}: x=${corner.x}, expected ${expected[i].x}`);
    assert.ok(Math.abs(corner.y - expected[i].y) <= tolerance, `corner ${i}: y=${corner.y}, expected ${expected[i].y}`);
  });
}

const page = [
  { x: 120, y: 90 },
  { x: 680, y: 120 },
  { x: 720, y: 560 },
  { x: 80, y: 520 },
];
const photo = renderDocument(800, 600, page);
let scanner;

before(async () => {
  scanner = await createDocScanner();
});

test('version matches package.json', () => {
  const { version } = JSON.parse(readFileSync(new URL('../../package.json', import.meta.url), 'utf8'));
  assert.equal(scanner.version, version);
});

test('detect finds the page corners', () => {
  const result = scanner.detect(photo);
  assert.equal(result.found, true);
  assert.ok(result.confidence > 0.7, `confidence ${result.confidence}`);
  assertCornersNear(result.corners, page, 4);
});

test('detect returns the full frame when there is no document', () => {
  const blank = { width: 64, height: 48, data: new Uint8Array(64 * 48 * 4).fill(128) };
  const result = scanner.detect(blank);
  assert.equal(result.found, false);
  assert.deepEqual(result.corners, [
    { x: 0, y: 0 },
    { x: 63, y: 0 },
    { x: 63, y: 47 },
    { x: 0, y: 47 },
  ]);
});

test('warp of the full frame returns the same pixels', () => {
  const data = new Uint8ClampedArray(40 * 30 * 4).map((_, i) => (i * 7) % 256);
  const image = { width: 40, height: 30, data };
  const corners = [
    { x: 0, y: 0 },
    { x: 39, y: 0 },
    { x: 39, y: 29 },
    { x: 0, y: 29 },
  ];
  const output = scanner.warp(image, corners);
  assert.equal(output.width, 40);
  assert.equal(output.height, 30);
  assert.ok(output.data instanceof Uint8ClampedArray);
  assert.deepEqual(output.data, data);
});

test('warp applies aspect ratio and size limit', () => {
  const output = scanner.warp(photo, page, { aspectRatio: AspectRatio.A4, maxOutputSize: 500 });
  assert.equal(output.width, 500); // landscape quad stays landscape
  assert.equal(output.height, Math.round(500 / AspectRatio.A4));
});

test('enhance keeps the size and returns RGBA', () => {
  for (const mode of ['none', 'gray', 'bw', 'magic']) {
    const output = scanner.enhance(photo, mode);
    assert.equal(output.width, photo.width, mode);
    assert.equal(output.height, photo.height, mode);
    assert.equal(output.data.length, photo.width * photo.height * 4, mode);
  }
});

test('scan runs detect, warp and enhance', () => {
  const { detection, image } = scanner.scan(photo, { enhance: 'bw', warp: { maxOutputSize: 400 } });
  assert.equal(detection.found, true);
  assert.equal(Math.max(image.width, image.height), 400);
  const values = new Set(image.data.filter((_, i) => i % 4 === 0));
  assert.ok([...values].every((v) => v === 0 || v === 255), 'black & white output');
});

test('invalid input throws a JS Error with a clear message', () => {
  assert.throws(() => scanner.detect({ width: 10, height: 10, data: new Uint8Array(3) }), {
    name: 'Error',
    message: /width \* height \* 4/,
  });
  assert.throws(() => scanner.warp(photo, [{ x: 0, y: 0 }]), /4 points/);
  assert.throws(() => scanner.enhance(photo, 'sepia'), /unknown enhance mode/);
  assert.throws(() => scanner.detect(photo, { workingSize: 'big' }), /workingSize/);
});

// ---- curved pages --------------------------------------------------------------------------------

/** A page whose top and bottom sides are arcs, like an open book seen from above its lower edge. */
function renderBentPage(width, height, left, right, top, bottom, sag) {
  const arc = (x) => sag * (1 - ((2 * (x - left)) / (right - left) - 1) ** 2);
  const data = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const inside = x >= left && x <= right && y >= top - arc(x) && y <= bottom - arc(x);
      const value = inside ? 235 : 60;
      data.set([value, value, value, 255], (y * width + x) * 4);
    }
  }
  const corners = [
    { x: left, y: top },
    { x: right, y: top },
    { x: right, y: bottom },
    { x: left, y: bottom },
  ];
  return { photo: { width, height, data }, corners, arc };
}

const bent = renderBentPage(800, 600, 100, 700, 140, 520, 45);

test('traceOutline follows curved sides', () => {
  const outline = scanner.traceOutline(bent.photo, bent.corners, { fixedCorners: true });
  assert.equal(outline.curved, true);
  assert.ok(outline.bend > 0.04 && outline.bend < 0.12, `bend ${outline.bend}`);
  assert.ok(outline.support > 0.5 && outline.support <= 1, `support ${outline.support}`);
  assertCornersNear(outline.corners, bent.corners, 0.01);
  assert.equal(outline.sides.length, 4);
  for (const { x, y } of outline.sides[0]) {
    const expected = 140 - bent.arc(x);
    assert.ok(Math.abs(y - expected) < 5, `top side at x=${x}: y=${y}, expected ${expected}`);
  }
});

test('traceOutline leaves a flat page straight', () => {
  assert.equal(scanner.traceOutline(photo, page).curved, false);
});

test('dewarp flattens the traced page', () => {
  const outline = scanner.traceOutline(bent.photo, bent.corners);
  const { width, height, data } = scanner.dewarp(bent.photo, outline, { maxOutputSize: 400 });
  assert.equal(Math.max(width, height), 400);
  let paper = 0;
  for (let i = 0; i < data.length; i += 4) paper += data[i] > 200 ? 1 : 0;
  assert.ok(paper > 0.97 * width * height, `${paper} of ${width * height} pixels are paper`);
});

test('scan flattens curved pages only when asked', () => {
  const detection = { found: true, corners: bent.corners, confidence: 1 };
  const flat = scanner.scan(bent.photo, { detection });
  assert.equal(flat.dewarped, false);
  assert.deepEqual(
    flat.outline.sides.map((side) => side.length),
    [2, 2, 2, 2],
  );

  const result = scanner.scan(bent.photo, { detection, dewarp: 'auto', fixedCorners: true });
  assert.equal(result.dewarped, true);
  assertCornersNear(result.outline.corners, bent.corners, 0.01);
  assert.equal(scanner.scan(photo, { dewarp: 'auto' }).dewarped, false);
  assert.equal(scanner.scan(photo, { dewarp: 'always' }).dewarped, true);
});

test('invalid outlines and dewarp modes throw', () => {
  assert.throws(() => scanner.dewarp(photo, {}), /outline must be/);
  assert.throws(() => scanner.dewarp(photo, { corners: page, sides: [[], [], [], []] }), /outline must be/);
  assert.throws(() => scanner.scan(photo, { dewarp: 'maybe' }), /dewarp mode/);
});

// ---- page masks and the segmenter cascade (docscan-ml) -------------------------------------------

/** What a segmentation model returns: a coarse map of the whole photo, 255 inside `corners`. */
function renderPageMask(imageWidth, imageHeight, corners, size = 64) {
  const scaled = corners.map(({ x, y }) => ({ x: (x * size) / imageWidth, y: (y * size) / imageHeight }));
  const data = new Uint8Array(size * size);
  for (let y = 0; y < size; y++) {
    for (let x = 0; x < size; x++) {
      if (isInside(scaled, x + 0.5, y + 0.5)) data[y * size + x] = 255;
    }
  }
  return { width: size, height: size, data };
}

/** A segmenter stand-in that records its calls. */
function fakeSegmenter(mask) {
  const segmenter = {
    calls: 0,
    segment(image) {
      segmenter.calls++;
      assert.ok(image.width > 0 && image.data.length === image.width * image.height * 4, 'gets the RGBA photo');
      return mask;
    },
  };
  return segmenter;
}

/** Light page and a larger, high-contrast dark object: edges alone pick the object. */
function clutteredPhoto() {
  const width = 640;
  const height = 480;
  const target = [
    { x: 380, y: 130 },
    { x: 580, y: 140 },
    { x: 570, y: 410 },
    { x: 370, y: 400 },
  ];
  const data = new Uint8ClampedArray(width * height * 4);
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      let value = 190;
      if (x >= 30 && x < 330 && y >= 60 && y < 420) value = 30;
      else if (isInside(target, x, y)) value = 215;
      data.set([value, value, value, 255], (y * width + x) * 4);
    }
  }
  return { photo: { width, height, data }, target };
}

test('detect reports whether a page mask was used', () => {
  assert.equal(scanner.detect(photo).usedPageMask, false);
  assert.equal(scanner.pageMaskThreshold, 0.7);
});

test('a page mask picks the page over a stronger outline', () => {
  const { photo: cluttered, target } = clutteredPhoto();
  const classical = scanner.detect(cluttered);
  assert.ok(Math.abs(classical.corners[0].x - target[0].x) > 50, 'the scene must fool edges alone');

  const result = scanner.detect(cluttered, { pageMask: renderPageMask(640, 480, target) });
  assert.equal(result.found, true);
  assert.equal(result.usedPageMask, true);
  assertCornersNear(result.corners, target, 4);
});

test('the segmenter only runs when the classical result is uncertain', () => {
  const confident = fakeSegmenter(renderPageMask(800, 600, page));
  const result = scanner.detect(photo, { segmenter: confident });
  assert.equal(confident.calls, 0, 'a clean photo needs no model');
  assert.equal(result.usedPageMask, false);

  const forced = fakeSegmenter(renderPageMask(800, 600, page));
  const always = scanner.detect(photo, { segmenter: forced, segmenterThreshold: 2 });
  assert.equal(forced.calls, 1);
  assert.equal(always.usedPageMask, true);
  assertCornersNear(always.corners, page, 4);

  const { photo: cluttered, target } = clutteredPhoto();
  const unsure = fakeSegmenter(renderPageMask(640, 480, target));
  const fixed = scanner.detect(cluttered, { segmenter: unsure, segmenterThreshold: 0.99 });
  assert.equal(unsure.calls, 1);
  assertCornersNear(fixed.corners, target, 4);
});

test('the cascade gives what a detection with the same mask gives', () => {
  // The second pass reuses the first pass's edge analysis instead of detecting again.
  const { photo: cluttered, target } = clutteredPhoto();
  const mask = renderPageMask(640, 480, target);
  const cascade = scanner.detect(cluttered, { segmenter: fakeSegmenter(mask), segmenterThreshold: 0.99 });
  const direct = scanner.detect(cluttered, { pageMask: mask });
  assert.deepEqual(cascade, direct);
});

test('a failing segmenter leaves the scanner usable', () => {
  const broken = {
    segment() {
      throw new Error('model failed');
    },
  };
  assert.throws(() => scanner.detect(photo, { segmenter: broken, segmenterThreshold: 0.99 }), /model failed/);
  const result = scanner.detect(photo);
  assert.equal(result.found, true);
  assertCornersNear(result.corners, page, 4);
});

test('scan with a segmenter detects once, then warps that detection', () => {
  const segmenter = fakeSegmenter(renderPageMask(800, 600, page));
  const { detection, image } = scanner.scan(photo, {
    detect: { segmenter, segmenterThreshold: 2 },
    warp: { maxOutputSize: 300 },
  });
  assert.equal(segmenter.calls, 1);
  assert.equal(detection.usedPageMask, true);
  assert.equal(Math.max(image.width, image.height), 300);
});

test('scan uses a given detection (corners adjusted by the user)', () => {
  const corners = [
    { x: 10, y: 10 },
    { x: 209, y: 10 },
    { x: 209, y: 109 },
    { x: 10, y: 109 },
  ];
  const { detection, image } = scanner.scan(photo, { detection: { found: true, corners } });
  assert.deepEqual(detection.corners, corners);
  assert.equal(image.width, 200);
  assert.equal(image.height, 100);
  assert.equal(scanner.scan(photo, { detection: { found: false, corners } }).image.width, photo.width);
});

test('invalid page masks throw', () => {
  assert.throws(() => scanner.detect(photo, { pageMask: { width: 8, height: 8, data: new Uint8Array(3) } }), /pageMask/);
  assert.throws(() => scanner.detect(photo, { pageMask: 'mask' }), /pageMask/);
});
