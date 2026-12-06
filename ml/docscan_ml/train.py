"""Trains PageSegNet.

Base model (synthetic data only, no annotation needed):
    python -m docscan_ml.train --backgrounds ../data/backgrounds/coco-val2017 --out runs/base

Fine-tuning on real photos (mix them with synthetic data so the model keeps its robustness):
    python -m docscan_ml.train --init runs/base/best.pt --steps 6000 --lr 5e-4 \
        --real ../data/midv500/manifest.csv:0.4 --out runs/midv

Model selection: --val <manifest> (e.g. SmartDoc's dev split) scores every checkpoint on real photos
by mask IoU; the best one is saved as best.pt. Never validate (or train) on the split you report.
"""

from __future__ import annotations

import argparse
import csv
import json
import math
import time
from pathlib import Path

import torch
import torch.nn.functional as F
from torch.utils.data import DataLoader

from .data import MixedStream, fixed_synthetic_set, open_manifest, real_eval_set
from .model import PageSegNet, count_parameters, normalize
from .synth import Synthesizer, list_images


def dice_loss(logits: torch.Tensor, target: torch.Tensor) -> torch.Tensor:
    prob = torch.sigmoid(logits)
    inter = (prob * target).sum(dim=(1, 2, 3))
    union = prob.sum(dim=(1, 2, 3)) + target.sum(dim=(1, 2, 3))
    return (1 - (2 * inter + 1) / (union + 1)).mean()


def loss_fn(logits: torch.Tensor, target: torch.Tensor) -> torch.Tensor:
    return F.binary_cross_entropy_with_logits(logits, target) + dice_loss(logits, target)


@torch.no_grad()
def evaluate(model: torch.nn.Module, images: torch.Tensor, masks: torch.Tensor, device: torch.device,
             batch: int = 64) -> dict[str, float]:
    """Mask IoU per image (prediction > 0.5 vs. target > 0.5); empty-vs-empty counts as 1."""
    model.eval()
    ious = []
    for i in range(0, len(images), batch):
        x = normalize(images[i:i + batch].to(device)).contiguous(memory_format=torch.channels_last)
        with torch.autocast(device.type, dtype=torch.bfloat16, enabled=device.type == "cuda"):
            pred = model(x).float() > 0
        truth = masks[i:i + batch].to(device) > 0.5
        inter = (pred & truth).sum(dim=(1, 2, 3)).float()
        union = (pred | truth).sum(dim=(1, 2, 3)).float()
        ious.append(torch.where(union > 0, inter / union.clamp(min=1), torch.ones_like(union)))
    iou = torch.cat(ious)
    model.train()
    return {"iou": iou.mean().item(), "iou90": (iou >= 0.9).float().mean().item(),
            "iou95": (iou >= 0.95).float().mean().item()}


def parse_weighted(spec: str) -> tuple[str, float]:
    path, _, weight = spec.rpartition(":")
    if not path or not weight.replace(".", "", 1).isdigit():  # no weight given (or a drive letter)
        return spec, 1.0
    return path, float(weight)


def main(argv: list[str] | None = None) -> None:
    parser = argparse.ArgumentParser(prog="python -m docscan_ml.train", description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--out", required=True, help="run folder (checkpoints, log.csv)")
    parser.add_argument("--backgrounds", help="folder of background photos for synthesis")
    parser.add_argument("--pages", help="optional folder of real page scans pasted by the synthesizer")
    parser.add_argument("--synth-weight", type=float, default=1.0, help="share of synthetic samples (0 = none)")
    parser.add_argument("--real", action="append", default=[], metavar="MANIFEST[:WEIGHT]",
                        help="real training data (split 'train' if the manifest has one); repeatable")
    parser.add_argument("--val", help="real validation manifest (quad or mask)")
    parser.add_argument("--val-split", default="dev")
    parser.add_argument("--val-stride", type=int, default=10)
    parser.add_argument("--init", help="checkpoint to start from (fine-tuning)")
    parser.add_argument("--no-pretrained", action="store_true", help="do not load ImageNet backbone weights")
    parser.add_argument("--steps", type=int, default=20000)
    parser.add_argument("--batch", type=int, default=64)
    parser.add_argument("--lr", type=float, default=2e-3)
    parser.add_argument("--weight-decay", type=float, default=1e-4)
    parser.add_argument("--warmup", type=int, default=500)
    parser.add_argument("--eval-every", type=int, default=1000)
    parser.add_argument("--workers", type=int, default=12)
    parser.add_argument("--seed", type=int, default=0)
    args = parser.parse_args(argv)

    out = Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    (out / "args.json").write_text(json.dumps(vars(args), indent=2))
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    torch.manual_seed(args.seed)
    torch.backends.cudnn.benchmark = True

    # ---- data
    sources = []
    synth = None
    if args.synth_weight > 0:
        synth = Synthesizer(list_images(args.backgrounds), list_images(args.pages))
        sources.append((synth, args.synth_weight))
    for spec in args.real:
        path, weight = parse_weighted(spec)
        try:
            manifest = open_manifest(path, "train")
        except ValueError:  # no 'train' split: use every row
            manifest = open_manifest(path, None)
        print(f"real data: {path} ({len(manifest)} images, weight {weight})")
        sources.append((manifest, weight))
    if not sources:
        parser.error("no training data: give --backgrounds and/or --real")

    loader = DataLoader(MixedStream(sources, seed=args.seed), batch_size=args.batch, num_workers=args.workers,
                        pin_memory=True, persistent_workers=args.workers > 0,
                        prefetch_factor=4 if args.workers > 0 else None)
    synth_val = fixed_synthetic_set(synth, 512) if synth else None
    real_val = real_eval_set(args.val, args.val_split, args.val_stride) if args.val else None
    if real_val:
        print(f"validation: {len(real_val[0])} real images from {args.val} (split {args.val_split})")

    # ---- model
    model = PageSegNet(pretrained=not args.no_pretrained and not args.init)
    if args.init:
        model.load_state_dict(torch.load(args.init, map_location="cpu")["model"])
    model = model.to(device).to(memory_format=torch.channels_last)
    print(f"PageSegNet: {count_parameters(model):,} parameters, device {device}")

    decay = [p for n, p in model.named_parameters() if p.ndim > 1]
    no_decay = [p for n, p in model.named_parameters() if p.ndim <= 1]
    optimizer = torch.optim.AdamW([{"params": decay, "weight_decay": args.weight_decay},
                                   {"params": no_decay, "weight_decay": 0.0}], lr=args.lr)

    def schedule(step: int) -> float:
        if step < args.warmup:
            return (step + 1) / args.warmup
        progress = (step - args.warmup) / max(1, args.steps - args.warmup)
        return 0.02 + 0.98 * 0.5 * (1 + math.cos(math.pi * progress))

    scheduler = torch.optim.lr_scheduler.LambdaLR(optimizer, schedule)

    # ---- loop
    log_path = out / "log.csv"
    log_file = open(log_path, "w", newline="")
    log = csv.writer(log_file)
    log.writerow(["step", "loss", "lr", "synth_iou", "real_iou", "real_iou90", "real_iou95", "seconds"])
    best = -1.0
    running = 0.0
    start = time.time()
    model.train()
    for step, (images, masks) in enumerate(loader, start=1):
        x = normalize(images.to(device, non_blocking=True)).contiguous(memory_format=torch.channels_last)
        y = masks.to(device, non_blocking=True)
        with torch.autocast(device.type, dtype=torch.bfloat16, enabled=device.type == "cuda"):
            logits = model(x)
        loss = loss_fn(logits.float(), y)
        optimizer.zero_grad(set_to_none=True)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(model.parameters(), 5.0)
        optimizer.step()
        scheduler.step()
        running += loss.item()

        if step % args.eval_every == 0 or step == args.steps:
            synth_metrics = evaluate(model, *synth_val, device) if synth_val else {"iou": float("nan")}
            real_metrics = evaluate(model, *real_val[:2], device) if real_val else {}
            elapsed = time.time() - start
            mean_loss = running / args.eval_every
            running = 0.0
            row = [step, f"{mean_loss:.4f}", f"{scheduler.get_last_lr()[0]:.2e}", f"{synth_metrics['iou']:.4f}",
                   f"{real_metrics.get('iou', float('nan')):.4f}", f"{real_metrics.get('iou90', float('nan')):.4f}",
                   f"{real_metrics.get('iou95', float('nan')):.4f}", f"{elapsed:.0f}"]
            log.writerow(row)
            log_file.flush()
            print(f"step {step:6d}  loss {mean_loss:.4f}  synth IoU {synth_metrics['iou']:.4f}"
                  + (f"  real IoU {real_metrics['iou']:.4f} (>=0.9: {real_metrics['iou90']:.3f},"
                     f" >=0.95: {real_metrics['iou95']:.3f})" if real_metrics else "")
                  + f"  {elapsed / 60:.1f} min", flush=True)

            score = real_metrics.get("iou", synth_metrics["iou"])
            checkpoint = {"model": model.state_dict(), "step": step, "synth": synth_metrics, "real": real_metrics,
                          "args": vars(args)}
            torch.save(checkpoint, out / "last.pt")
            if score > best:
                best = score
                torch.save(checkpoint, out / "best.pt")
        if step >= args.steps:
            break
    log_file.close()
    print(f"done: best {'real' if real_val else 'synthetic'} IoU {best:.4f} -> {out / 'best.pt'}")


if __name__ == "__main__":
    main()
