"""Exports a PageSegNet checkpoint to the ncnn model that docscan-ml ships (models/pageseg/).

    python -m docscan_ml.export runs/base/best.pt --out ../models/pageseg

Writes pageseg.ncnn.param, pageseg.ncnn.bin (fp16 weights) and pageseg.json (metadata), after
checking that ncnn reproduces PyTorch's output. The runtime contract (segmenter/include/docscan/
segmenter.hpp): input "in0" = 3 x S x S RGB floats in 0..255, output "out0" = 1 x S x S page
probability. Normalisation and the sigmoid are part of the exported graph.

Rebuild docscan-ml afterwards (npm run build:ml): the model is embedded in docscan-ml.wasm.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import shutil
import tempfile
from datetime import date
from pathlib import Path

import numpy as np
import torch

from .model import INPUT_SIZE, DeployablePageSegNet, PageSegNet, count_parameters

MAX_ABS_DIFF = 0.02  # fp16 weights: probabilities may differ slightly, never by more


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def page_scene(rng: np.random.Generator) -> np.ndarray:
    """A light, lined page in perspective on a darker, noisy background (3xSxS float32 RGB 0..255)."""
    import cv2

    size = INPUT_SIZE
    ramp = np.linspace(0, 1, size, dtype=np.float32)
    low, high = rng.uniform(20, 110, 3), rng.uniform(60, 160, 3)
    scene = (low + (high - low) * ramp[:, None, None]) * np.ones((size, size, 3), np.float32)
    scene += rng.normal(0, 8, scene.shape)
    corners = np.array([[0.2, 0.15], [0.8, 0.2], [0.85, 0.85], [0.15, 0.8]]) * size
    corners += rng.uniform(-0.08, 0.08, corners.shape) * size
    quad = corners.astype(np.int32)
    cv2.fillConvexPoly(scene, quad, tuple(float(v) for v in rng.uniform(215, 250, 3)))
    for t in np.linspace(0.2, 0.8, 9):  # text lines across the page
        a = corners[0] + t * (corners[3] - corners[0])
        b = corners[1] + t * (corners[2] - corners[1])
        start, end = a + 0.12 * (b - a), a + 0.88 * (b - a)
        cv2.line(scene, tuple(int(v) for v in start), tuple(int(v) for v in end), (40.0, 40.0, 40.0), 1)
    return np.clip(scene, 0, 255).transpose(2, 0, 1).astype(np.float32)


def check_with_ncnn(model: torch.nn.Module, param: Path, bin_: Path, inputs: list[np.ndarray]) -> float:
    """Largest |ncnn - torch| over the inputs (Nx3xSxS float32 RGB 0..255)."""
    import ncnn

    net = ncnn.Net()
    net.opt.use_fp16_storage = False
    net.opt.use_fp16_arithmetic = False
    if net.load_param(str(param)) != 0 or net.load_model(str(bin_)) != 0:
        raise RuntimeError("ncnn cannot load the exported model")
    worst = 0.0
    for array in inputs:
        array = np.ascontiguousarray(array, dtype=np.float32)  # ncnn.Mat keeps a reference: keep it alive
        extractor = net.create_extractor()
        extractor.input("in0", ncnn.Mat(array))
        _, output = extractor.extract("out0")
        with torch.no_grad():
            reference = model(torch.from_numpy(array)[None])[0].numpy()
        worst = max(worst, float(np.abs(np.array(output).reshape(reference.shape) - reference).max()))
    return worst


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(prog="python -m docscan_ml.export", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("checkpoint")
    parser.add_argument("--out", required=True, help="output folder, e.g. ../models/pageseg")
    parser.add_argument("--name", default="pageseg", help="model name in pageseg.json")
    parser.add_argument("--notes", default="", help="free text stored in pageseg.json (training data, results)")
    args = parser.parse_args(argv)

    import pnnx

    checkpoint = torch.load(args.checkpoint, map_location="cpu", weights_only=False)
    net = PageSegNet(pretrained=False)
    net.load_state_dict(checkpoint["model"])
    model = DeployablePageSegNet(net).eval()

    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    rng = np.random.default_rng(0)
    example = torch.from_numpy(rng.uniform(0, 255, (1, 3, INPUT_SIZE, INPUT_SIZE)).astype(np.float32))

    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        # pnnx writes Python files that embed these paths: forward slashes keep them valid on Windows.
        posix = {name: (work / name).as_posix() for name in
                 ("pageseg.pt", "pageseg.pnnx.param", "pageseg.pnnx.bin", "pageseg_pnnx.py", "pageseg.pnnx.onnx",
                  "pageseg.ncnn.param", "pageseg.ncnn.bin", "pageseg_ncnn.py")}
        pnnx.export(model, posix["pageseg.pt"], (example,), pnnxparam=posix["pageseg.pnnx.param"],
                    pnnxbin=posix["pageseg.pnnx.bin"], pnnxpy=posix["pageseg_pnnx.py"],
                    pnnxonnx=posix["pageseg.pnnx.onnx"], ncnnparam=posix["pageseg.ncnn.param"],
                    ncnnbin=posix["pageseg.ncnn.bin"], ncnnpy=posix["pageseg_ncnn.py"], fp16=True)
        param, bin_ = work / "pageseg.ncnn.param", work / "pageseg.ncnn.bin"

        # Random noise, a smooth ramp, and page-like scenes: a trained model answers ~0 everywhere on
        # the first two, so only the pages exercise its whole output range.
        smooth = [np.repeat(np.linspace(0, 255, INPUT_SIZE, dtype=np.float32)[None, None, :], 3, 0)
                  .repeat(INPUT_SIZE, 1)]
        inputs = ([rng.uniform(0, 255, (3, INPUT_SIZE, INPUT_SIZE)).astype(np.float32) for _ in range(2)]
                  + smooth + [page_scene(rng) for _ in range(4)])
        diff = check_with_ncnn(model, param, bin_, inputs)
        if diff > MAX_ABS_DIFF:
            raise SystemExit(f"ncnn output differs from PyTorch by {diff:.4f} (> {MAX_ABS_DIFF}): not exported")

        shutil.copyfile(param, out / "pageseg.ncnn.param")
        shutil.copyfile(bin_, out / "pageseg.ncnn.bin")

    info = {
        "name": args.name,
        "architecture": "PageSegNet (MobileNetV3-Small stride-16 backbone + LR-ASPP-style decoder), ml/docscan_ml/model.py",
        "parameters": count_parameters(net),
        "inputSize": INPUT_SIZE,
        "input": "in0: 3 x S x S float, RGB 0..255, the whole photo squeezed with area averaging",
        "output": "out0: 1 x S x S float, page probability",
        "exported": date.today().isoformat(),
        "trainingSteps": checkpoint.get("step"),
        "validation": {"synthetic": checkpoint.get("synth"), "real": checkpoint.get("real")},
        "trainingArgs": training_args(checkpoint.get("args") or {}),
        "ncnnMaxAbsDiff": round(diff, 6),
        "sha256": {"pageseg.ncnn.param": sha256(out / "pageseg.ncnn.param"),
                   "pageseg.ncnn.bin": sha256(out / "pageseg.ncnn.bin")},
        "notes": args.notes,
    }
    (out / "pageseg.json").write_text(json.dumps(info, indent=2) + "\n", encoding="utf8")
    size = (out / "pageseg.ncnn.bin").stat().st_size
    print(f"exported {out} ({info['parameters']:,} parameters, {size / 1024:.0f} KiB weights, "
          f"ncnn max |diff| {diff:.5f})")


REPO = Path(__file__).resolve().parents[2]
PATH_ARGS = ("backgrounds", "pages", "val", "init")


def training_args(args: dict) -> dict:
    """The training arguments worth shipping in pageseg.json (it is embedded in docscan-ml.wasm):
    paths become repository-relative, and paths outside the repository keep only their last
    component, so no local folder names leak into the package."""
    kept = {k: v for k, v in args.items()
            if k in (*PATH_ARGS, "real", "synth_weight", "val_split", "steps", "batch", "lr")}
    for key in PATH_ARGS:
        if kept.get(key):
            kept[key] = portable_path(kept[key])
    real = []
    for spec in kept.get("real") or []:
        path, sep, weight = spec.rpartition(":")
        if sep and path and weight.replace(".", "", 1).isdigit():  # MANIFEST:WEIGHT (not a drive letter)
            real.append(f"{portable_path(path)}:{weight}")
        else:
            real.append(portable_path(spec))
    if "real" in kept:
        kept["real"] = real
    return kept


def portable_path(path: str) -> str:
    resolved = Path(path).resolve()  # relative paths are relative to ml/, where training runs
    try:
        return resolved.relative_to(REPO).as_posix()
    except ValueError:
        return f"<outside the repository>/{resolved.name}"


if __name__ == "__main__":
    main()
