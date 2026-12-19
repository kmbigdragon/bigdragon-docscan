"""Scores the pages written by docscan-dewarp-bench against flat scans of the same pages.

    python scripts/eval/dewarp/evaluate.py RUN_DIR SCAN_DIR [--variants homography,auto,...] [--ocr eng]

RUN_DIR holds <variant>/<id>.png and results.csv; SCAN_DIR holds <id>.png/.jpg. The variant "auto" is
what the app does: `cylinder` for pages traced as curved, `homography` for the others. Writes
RUN_DIR/scores.csv (one row per image and variant) and prints means with 95 % bootstrap intervals.
Run with OPENBLAS_NUM_THREADS=1. --ocr needs tesseract and its language data in data/tessdata.
"""
import argparse
import collections
import csv
import glob
import os
import re
import subprocess
import sys
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor

import cv2
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))


def find(folder, stem):
    for ext in (".png", ".jpg", ".jpeg", ".JPG"):
        path = os.path.join(folder, stem + ext)
        if os.path.exists(path):
            return path
    return None


def similarity(job):
    pred, scan, flow = job
    import torch

    import metrics

    torch.set_num_threads(1)
    cv2.setNumThreads(1)
    a, b = cv2.imread(pred), cv2.imread(scan)
    return metrics.evaluate(a, b, flow) if a is not None and b is not None else None


def ocr(image, lang):
    """Text (whitespace collapsed) and mean word confidence."""
    data = cv2.imencode(".png", image)[1].tobytes()
    command = ["tesseract", "stdin", "stdout", "--tessdata-dir", "data/tessdata", "-l", lang, "--psm", "3",
               "-c", "tessedit_create_tsv=1"]
    env = dict(os.environ, OMP_THREAD_LIMIT="1")
    out = subprocess.run(command, input=data, capture_output=True, env=env, check=True).stdout.decode("utf8")
    words, confidences = [], []
    for line in out.splitlines()[1:]:
        fields = line.split("\t")
        if len(fields) == 12 and fields[11].strip() and float(fields[10]) >= 0:
            words.append(fields[11].strip())
            confidences.append(float(fields[10]))
    return " ".join(words), float(np.mean(confidences)) if confidences else 0.0


def text_of(job):
    path, lang, side = job
    image = cv2.imread(path, cv2.IMREAD_GRAYSCALE)
    scale = side / max(image.shape)
    if abs(scale - 1) > 0.02:
        image = cv2.resize(image, None, fx=scale, fy=scale, interpolation=cv2.INTER_AREA if scale < 1 else cv2.INTER_CUBIC)
    return ocr(image, lang)


def word_recall(truth, text):
    """Share of the words (3+ letters) of `truth` that also occur in `text`, as often; ignores the order
    in which tesseract reads the columns of a spread."""
    words = [collections.Counter(re.findall(r"[^\W\d_]{3,}", t.lower())) for t in (truth, text)]
    return sum((words[0] & words[1]).values()) / max(1, sum(words[0].values()))


def interval(values, seed=0):
    values = np.asarray(values, float)
    picks = np.random.default_rng(seed).integers(0, len(values), (10000, len(values)))
    return np.percentile(values[picks].mean(1), [2.5, 97.5])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("run")
    parser.add_argument("scans")
    parser.add_argument("--variants", default="homography,coons,cylinder,auto")
    parser.add_argument("--no-flow", action="store_true", help="MS-SSIM only")
    parser.add_argument("--ocr", metavar="LANG")
    parser.add_argument("--ocr-side", type=int, default=3600, help="longest side for OCR (px)")
    parser.add_argument("--min-ocr-confidence", type=float, default=80,
                        help="skip pages whose scan tesseract itself cannot read in this language")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    args = parser.parse_args()

    variants = args.variants.split(",")
    table = os.path.join(args.run, "results.csv")
    if os.path.exists(table):
        curved = {r["id"]: r["curved"] == "1" for r in csv.DictReader(open(table))}
    else:  # pages of another method
        curved = {os.path.splitext(os.path.basename(p))[0]: True for p in glob.glob(f"{args.run}/{variants[0]}/*.*")}
    jobs = {}
    for name in sorted(curved):
        scan = find(args.scans, name)
        for variant in variants:
            source = ("cylinder" if curved[name] else "homography") if variant == "auto" else variant
            pred = find(os.path.join(args.run, source), name)
            if scan and pred:
                jobs[name, variant] = (pred, scan)
            else:
                print("missing", name, variant, file=sys.stderr)

    unique = sorted(set(jobs.values()))
    with ProcessPoolExecutor(args.jobs) as pool:
        scores = dict(zip(unique, pool.map(similarity, [(p, s, not args.no_flow) for p, s in unique])))
    if args.ocr:
        from rapidfuzz.distance import Levenshtein

        with ThreadPoolExecutor(args.jobs) as pool:
            scans = sorted({s for _, s in unique})
            reference = dict(zip(scans, pool.map(text_of, [(s, args.ocr, args.ocr_side) for s in scans])))
            readable = [u for u in unique
                        if reference[u[1]][1] >= args.min_ocr_confidence and len(reference[u[1]][0]) >= 400]
            for (pred, scan), (text, _) in zip(
                readable, pool.map(text_of, [(p, args.ocr, args.ocr_side) for p, _ in readable])
            ):
                truth = reference[scan][0]
                scores[pred, scan]["cer"] = Levenshtein.distance(truth, text) / len(truth)
                scores[pred, scan]["words"] = word_recall(truth, text)

    keys = ["ms", "ld", "ad", "cer", "words"]
    with open(os.path.join(args.run, "scores.csv"), "w", newline="") as file:
        writer = csv.writer(file)
        writer.writerow(["id", "variant", "curved", *keys])
        for (name, variant), job in jobs.items():
            row = scores[job]
            writer.writerow([name, variant, int(curved[name]), *(f"{row[k]:.5f}" if k in row else "" for k in keys)])
    for variant in variants:
        rows = [scores[job] for (_, v), job in jobs.items() if v == variant]
        parts = []
        for key in keys:
            values = [r[key] for r in rows if key in r]
            if values:
                low, high = interval(values)
                parts.append(f"{key} {np.mean(values):.3f} [{low:.3f}, {high:.3f}] n={len(values)}")
        print(f"{variant:11s} " + " | ".join(parts))


if __name__ == "__main__":
    main()
