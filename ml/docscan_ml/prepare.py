"""Downloads and converts training data for docscan-ml into data/ (git-ignored).

    python -m docscan_ml.prepare backgrounds                 # COCO val2017 photos -> data/backgrounds/coco-val2017
    python -m docscan_ml.prepare midv500 --root <dir>         # MIDV-500 / MIDV-2019 -> data/midv500/manifest.csv
    python -m docscan_ml.prepare masks --images <dir> --masks <dir> --out data/<name>/manifest-masks.csv

Every converter writes a manifest that docscan_ml.data reads:
  * quad manifests use the docscan-bench format (image,group,category,split,ref_w,ref_h,tl_x,...,bl_y),
    so the same file can also be scored with docscan-bench;
  * mask manifests are image,mask,group,split (mask: 8-bit, page > 127).
Paths inside a manifest are relative to the manifest. Splits are made per *group* (video / document),
never per frame: neighbouring frames are near-duplicates.
"""

from __future__ import annotations

import argparse
import csv
import hashlib
import json
import sys
import urllib.request
import zipfile
from pathlib import Path

from PIL import Image

REPO = Path(__file__).resolve().parents[2]
DATA = REPO / "data"

COCO_VAL_URL = "http://images.cocodataset.org/zips/val2017.zip"


def download(url: str, target: Path) -> None:
    if target.exists():
        print(f"already downloaded: {target}")
        return
    target.parent.mkdir(parents=True, exist_ok=True)
    partial = target.with_suffix(target.suffix + ".part")
    print(f"downloading {url}")
    with urllib.request.urlopen(url) as response, open(partial, "wb") as out:
        total = int(response.headers.get("Content-Length", 0))
        done = 0
        while chunk := response.read(1 << 20):
            out.write(chunk)
            done += len(chunk)
            if total:
                print(f"\r  {done >> 20} / {total >> 20} MB", end="", flush=True)
    print()
    partial.rename(target)


def prepare_backgrounds(_: argparse.Namespace) -> None:
    """COCO 2017 validation images (5 000 everyday scenes) as backgrounds for synthesis.

    Licence: the images come from Flickr under various Creative Commons licences (see COCO's
    terms of use). Replace them with your own photos (any folder of JPEG/PNG) if the model must be
    trained on data you hold all rights to: docscan_ml.train --backgrounds <dir>.
    """
    archive = DATA / "backgrounds" / "val2017.zip"
    target = DATA / "backgrounds" / "coco-val2017"
    download(COCO_VAL_URL, archive)
    if target.exists() and any(target.iterdir()):
        print(f"already extracted: {target}")
        return
    print("extracting ...")
    with zipfile.ZipFile(archive) as zf:
        zf.extractall(target.parent)
    (target.parent / "val2017").rename(target)
    print(f"{sum(1 for _ in target.glob('*.jpg'))} images in {target}")


def split_of(group: str, test_fraction: float) -> str:
    """Deterministic group-level split."""
    bucket = int(hashlib.sha1(group.encode()).hexdigest()[:8], 16) / 0xFFFFFFFF
    return "val" if bucket < test_fraction else "train"


QUAD_HEADER = ["image", "group", "category", "split", "ref_w", "ref_h",
               "tl_x", "tl_y", "tr_x", "tr_y", "br_x", "br_y", "bl_x", "bl_y"]


def prepare_midv500(args: argparse.Namespace) -> None:
    """MIDV-500 (and MIDV-2019, same layout): identity documents filmed with phones.

    Download the archives yourself (see docs/ML.md: licence and links) and extract them under one
    folder; this walks <root>/**/ground_truth/**.json. Each frame JSON holds {"quad": [[x, y] x 4]}
    in image pixels; the frame is images/<clip>/<name>.tif next to ground_truth/. Frames with less
    than --min-visible of the document inside the image are skipped. The real card size (for the Jaccard index) is ID-1,
    85.6 x 54 mm, except for passports (ID-3, 125 x 88 mm).
    """
    root = Path(args.root).resolve()
    out_dir = DATA / args.name
    out_dir.mkdir(parents=True, exist_ok=True)
    manifest = out_dir / "manifest.csv"
    rows = skipped = 0
    with open(manifest, "w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(QUAD_HEADER)
        # ground_truth/<clip>/<frame>.json only: ground_truth/<doc>.json is the template's field list.
        for truth in sorted(root.glob("**/ground_truth/*/*.json")):
            clip_dir = truth.parent
            doc_dir = clip_dir.parent.parent
            image = doc_dir / "images" / clip_dir.name / (truth.stem + ".tif")
            if not image.exists():
                continue
            quad = json.loads(truth.read_text()).get("quad")
            if not quad or len(quad) != 4:
                continue
            with Image.open(image) as frame:  # reads the header only
                width, height = frame.size
            if visible_fraction(quad, width, height) < args.min_visible:
                skipped += 1
                continue
            group = f"{doc_dir.name}/{clip_dir.name}"
            passport = "passport" in doc_dir.name.lower()
            ref = (125.0, 88.0) if passport else (85.6, 54.0)
            points = [(float(x), float(y)) for x, y in quad]
            # MIDV quads start at the document's own top-left; reorder clockwise from the image's
            # top-left as docscan expects (by angle around the centroid).
            points = order_clockwise(points)
            long_side_first = dist(points[0], points[1]) >= dist(points[1], points[2])
            ref_w, ref_h = (ref if long_side_first else (ref[1], ref[0]))
            writer.writerow([
                relpath(image, out_dir), group, doc_dir.name, split_of(group, args.val_fraction), ref_w, ref_h,
                *[f"{v:.2f}" for p in points for v in p],
            ])
            rows += 1
    print(f"{rows} frames -> {manifest} ({skipped} skipped: less than {args.min_visible:.0%} of the document in view)")


def visible_fraction(quad: list, width: int, height: int) -> float:
    """Share of the quad's area inside the image (Sutherland-Hodgman clip against its rectangle)."""
    polygon = [(float(x), float(y)) for x, y in quad]
    total = polygon_area(polygon)
    if total <= 0:
        return 0.0
    edges = [(0, 0.0, 1), (0, float(width), -1), (1, 0.0, 1), (1, float(height), -1)]  # axis, limit, side
    for axis, limit, side in edges:
        inside = lambda p: (p[axis] - limit) * side >= 0  # noqa: E731
        clipped = []
        for i, current in enumerate(polygon):
            previous = polygon[i - 1]
            if inside(current) != inside(previous):
                t = (limit - previous[axis]) / (current[axis] - previous[axis])
                clipped.append((previous[0] + t * (current[0] - previous[0]), previous[1] + t * (current[1] - previous[1])))
            if inside(current):
                clipped.append(current)
        polygon = clipped
        if not polygon:
            return 0.0
    return polygon_area(polygon) / total


def polygon_area(points: list[tuple[float, float]]) -> float:
    return abs(sum(a[0] * b[1] - b[0] * a[1] for a, b in zip(points, points[1:] + points[:1]))) / 2


def dist(a: tuple[float, float], b: tuple[float, float]) -> float:
    return ((a[0] - b[0]) ** 2 + (a[1] - b[1]) ** 2) ** 0.5


def order_clockwise(points: list[tuple[float, float]]) -> list[tuple[float, float]]:
    """TL, TR, BR, BL like docscan::orderCorners: by angle, starting at the smallest x + y."""
    import math

    cx = sum(p[0] for p in points) / 4
    cy = sum(p[1] for p in points) / 4
    ordered = sorted(points, key=lambda p: math.atan2(p[1] - cy, p[0] - cx))  # clockwise on screen
    start = min(range(4), key=lambda i: ordered[i][0] + ordered[i][1])
    return ordered[start:] + ordered[:start]


def prepare_masks(args: argparse.Namespace) -> None:
    """Any dataset that ships page masks as images (e.g. BID, CDPhotoDataset, renders from Doc3D).

    Pairs <images>/<name>.<ext> with <masks>/<name>.<any ext> (or <name><suffix>.<ext> with
    --mask-suffix). The group is the image's parent folder unless --group-depth says otherwise.
    """
    images = Path(args.images).resolve()
    masks = Path(args.masks).resolve()
    out = Path(args.out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    by_stem: dict[str, Path] = {}
    for mask in masks.rglob("*"):
        if mask.suffix.lower() in {".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff"}:
            stem = mask.stem[: -len(args.mask_suffix)] if args.mask_suffix and mask.stem.endswith(args.mask_suffix) else mask.stem
            by_stem[str(mask.relative_to(masks).parent / stem)] = mask
    rows = 0
    with open(out, "w", newline="") as f:
        writer = csv.writer(f)
        writer.writerow(["image", "mask", "group", "split"])
        for image in sorted(images.rglob("*")):
            if image.suffix.lower() not in {".png", ".jpg", ".jpeg", ".bmp", ".tif", ".tiff"}:
                continue
            key = str(image.relative_to(images).parent / image.stem)
            mask = by_stem.get(key)
            if mask is None:
                continue
            rel = image.relative_to(images)
            group = "/".join(rel.parts[: args.group_depth]) if len(rel.parts) > args.group_depth else rel.stem
            writer.writerow([relpath(image, out.parent), relpath(mask, out.parent), group,
                             split_of(group, args.val_fraction)])
            rows += 1
    print(f"{rows} image/mask pairs -> {out}")


def relpath(path: Path, start: Path) -> str:
    import os

    return Path(os.path.relpath(path, start)).as_posix()


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(prog="python -m docscan_ml.prepare", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("backgrounds", help="download COCO val2017 photos as synthesis backgrounds")

    midv = sub.add_parser("midv500", help="convert an extracted MIDV-500 / MIDV-2019 tree")
    midv.add_argument("--root", required=True)
    midv.add_argument("--name", default="midv500", help="output folder under data/")
    midv.add_argument("--val-fraction", type=float, default=0.1)
    midv.add_argument("--min-visible", type=float, default=0.5,
                      help="skip frames with less than this share of the document inside the image")

    masks = sub.add_parser("masks", help="index an image/mask dataset")
    masks.add_argument("--images", required=True)
    masks.add_argument("--masks", required=True)
    masks.add_argument("--out", required=True, help="manifest path, e.g. data/bid/manifest-masks.csv")
    masks.add_argument("--mask-suffix", default="", help="e.g. _gt when masks are <name>_gt.png")
    masks.add_argument("--group-depth", type=int, default=1)
    masks.add_argument("--val-fraction", type=float, default=0.1)

    args = parser.parse_args(argv)
    {"backgrounds": prepare_backgrounds, "midv500": prepare_midv500, "masks": prepare_masks}[args.command](args)


if __name__ == "__main__":
    sys.exit(main())
