"""Training streams: synthetic samples mixed with real, annotated photos.

Real data comes as manifests (see docscan_ml.prepare):
  * quad manifests in the docscan-bench format (SmartDoc, MIDV-500, your own annotations);
  * mask manifests (image,mask,group,split) for datasets that ship page masks.
Real photos get the same lighting / camera augmentations as synthetic ones, plus random crops,
90-degree rotations and flips. Every image is squeezed to OUT x OUT, as at inference.
"""

from __future__ import annotations

import csv
import math
from pathlib import Path

import cv2
import numpy as np
import torch
from torch.utils.data import IterableDataset, get_worker_info

from .synth import CANVAS, OUT, Sample, Synthesizer, camera, photometric

QUAD_COLUMNS = ["tl_x", "tl_y", "tr_x", "tr_y", "br_x", "br_y", "bl_x", "bl_y"]


def read_csv(path: Path) -> list[dict[str, str]]:
    with open(path, newline="", encoding="utf8") as f:
        return list(csv.DictReader(f))


def read_image(path: Path, reduce: int = 1) -> np.ndarray | None:
    """Decodes at 1/reduce size (JPEG does this natively, which is much faster for big frames)."""
    flags = {1: cv2.IMREAD_COLOR, 2: cv2.IMREAD_REDUCED_COLOR_2, 4: cv2.IMREAD_REDUCED_COLOR_4,
             8: cv2.IMREAD_REDUCED_COLOR_8}[reduce]
    return cv2.imread(str(path), flags)


class QuadManifest:
    """Photos annotated with the 4 page corners (docscan-bench manifest format)."""

    def __init__(self, path: str | Path, split: str | None = None, stride: int = 1):
        self.path = Path(path)
        rows = [r for r in read_csv(self.path) if split is None or r["split"] == split]
        self.items = [(self.path.parent / r["image"],
                       np.array([float(r[c]) for c in QUAD_COLUMNS], np.float32).reshape(4, 2))
                      for r in rows[::stride]]
        if not self.items:
            raise ValueError(f"{self.path}: no rows" + (f" with split '{split}'" if split else ""))

    def __len__(self) -> int:
        return len(self.items)

    def load(self, index: int, reduce: int = 2) -> tuple[np.ndarray, np.ndarray] | None:
        path, quad = self.items[index]
        image = read_image(path, reduce)
        if image is None:
            return None
        h, w = image.shape[:2]
        mask = np.zeros((h, w), np.uint8)
        # Corners are pixel centres at full resolution; the reduced image has 1/reduce of the pixels.
        points = ((quad + 0.5) / reduce - 0.5) * 16  # 4 fractional bits for fillConvexPoly
        cv2.fillConvexPoly(mask, np.round(points).astype(np.int32), 255, cv2.LINE_AA, shift=4)
        return image, mask

    def sample(self, rng: np.random.Generator) -> Sample | None:
        loaded = self.load(int(rng.integers(len(self.items))))
        return augment_real(*loaded, rng) if loaded else None


class MaskManifest:
    """Photos with a page mask image (8-bit, page > 127)."""

    def __init__(self, path: str | Path, split: str | None = None, stride: int = 1):
        self.path = Path(path)
        rows = [r for r in read_csv(self.path) if split is None or r["split"] == split]
        self.items = [(self.path.parent / r["image"], self.path.parent / r["mask"]) for r in rows[::stride]]
        if not self.items:
            raise ValueError(f"{self.path}: no rows" + (f" with split '{split}'" if split else ""))

    def __len__(self) -> int:
        return len(self.items)

    def load(self, index: int, reduce: int = 2) -> tuple[np.ndarray, np.ndarray] | None:
        image_path, mask_path = self.items[index]
        image = read_image(image_path, reduce)
        mask = cv2.imread(str(mask_path), cv2.IMREAD_GRAYSCALE)
        if image is None or mask is None:
            return None
        mask = cv2.resize(mask, (image.shape[1], image.shape[0]), interpolation=cv2.INTER_AREA)
        return image, mask

    def sample(self, rng: np.random.Generator) -> Sample | None:
        loaded = self.load(int(rng.integers(len(self.items))))
        return augment_real(*loaded, rng) if loaded else None


def open_manifest(spec: str, split: str | None, stride: int = 1) -> QuadManifest | MaskManifest:
    header = Path(spec).read_text(encoding="utf8").split("\n", 1)[0]
    kind = MaskManifest if "mask" in header.split(",") else QuadManifest
    return kind(spec, split, stride)


def augment_real(image: np.ndarray, mask: np.ndarray, rng: np.random.Generator) -> Sample:
    """Crop / rotate / flip consistently on image and mask, then the synthetic lighting + camera."""
    if rng.random() < 0.5:  # zoom in: the page may end up partly outside the frame, as in real use
        h, w = mask.shape
        scale = math.sqrt(rng.uniform(0.4, 1.0))
        cw, ch = int(w * scale), int(h * scale)
        x, y = int(rng.integers(0, w - cw + 1)), int(rng.integers(0, h - ch + 1))
        image, mask = image[y:y + ch, x:x + cw], mask[y:y + ch, x:x + cw]
    k = int(rng.integers(4)) if rng.random() < 0.3 else 0
    if k:
        image, mask = np.rot90(image, k), np.rot90(mask, k)
    if rng.random() < 0.5:
        image, mask = image[:, ::-1], mask[:, ::-1]
    image, mask = np.ascontiguousarray(image), np.ascontiguousarray(mask)

    h, w = mask.shape
    s = CANVAS / max(h, w)
    if s < 1:
        image = cv2.resize(image, (round(w * s), round(h * s)), interpolation=cv2.INTER_AREA)
        mask = cv2.resize(mask, (round(w * s), round(h * s)), interpolation=cv2.INTER_AREA)
    photometric(image, rng)
    out = camera(cv2.resize(image, (OUT, OUT), interpolation=cv2.INTER_AREA), rng)
    target = cv2.resize(mask, (OUT, OUT), interpolation=cv2.INTER_AREA).astype(np.float32) / 255
    return Sample(cv2.cvtColor(out, cv2.COLOR_BGR2RGB), target)


class MixedStream(IterableDataset):
    """Endless stream of (image uint8 3xSxS, mask float 1xSxS), each sample drawn from a source
    chosen with the given weights. Each DataLoader worker gets its own random generator."""

    def __init__(self, sources: list[tuple[object, float]], seed: int = 0):
        super().__init__()
        self.sources = [s for s, _ in sources]
        weights = np.array([w for _, w in sources], np.float64)
        self.weights = weights / weights.sum()
        self.seed = seed

    def __iter__(self):
        cv2.setNumThreads(0)
        info = get_worker_info()
        rng = np.random.default_rng([self.seed, info.id if info else 0])
        while True:
            source = self.sources[int(rng.choice(len(self.sources), p=self.weights))]
            sample = source.sample(rng)
            if sample is None:
                continue
            yield to_tensors(sample)


def to_tensors(sample: Sample) -> tuple[torch.Tensor, torch.Tensor]:
    image = torch.from_numpy(np.ascontiguousarray(sample.image.transpose(2, 0, 1)))
    mask = torch.from_numpy(np.ascontiguousarray(sample.mask))[None]
    return image, mask


def fixed_synthetic_set(synth: Synthesizer, count: int, seed: int = 12345) -> tuple[torch.Tensor, torch.Tensor]:
    rng = np.random.default_rng(seed)
    pairs = [to_tensors(synth.sample(rng)) for _ in range(count)]
    return torch.stack([p[0] for p in pairs]), torch.stack([p[1] for p in pairs])


def real_eval_set(spec: str, split: str | None, stride: int, limit: int | None = None
                  ) -> tuple[torch.Tensor, torch.Tensor, list[str]]:
    """Real photos for validation, without augmentation: squeezed to OUT x OUT like at inference."""
    manifest = open_manifest(spec, split, stride)
    images, masks, names = [], [], []
    for index in range(len(manifest) if limit is None else min(limit, len(manifest))):
        loaded = manifest.load(index, reduce=4)
        if loaded is None:
            continue
        image, mask = loaded
        image = cv2.resize(image, (OUT, OUT), interpolation=cv2.INTER_AREA)
        mask = cv2.resize(mask, (OUT, OUT), interpolation=cv2.INTER_AREA).astype(np.float32) / 255
        image_t, mask_t = to_tensors(Sample(cv2.cvtColor(image, cv2.COLOR_BGR2RGB), mask))
        images.append(image_t)
        masks.append(mask_t)
        names.append(str(manifest.items[index][0]))
    return torch.stack(images), torch.stack(masks), names
