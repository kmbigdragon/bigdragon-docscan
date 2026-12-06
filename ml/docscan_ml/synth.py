"""Synthetic training samples: a document rendered into a photo, with its page mask.

The mask is *amodal*: cables, fingers or pens lying on the page do not cut holes in it, because the
C++ side fits one quad to the mask and wants the whole page. Parts outside the frame are clipped.

Everything is drawn on a canvas whose long side is CANVAS px with a random camera aspect ratio, then
squeezed to OUT x OUT with area interpolation: exactly what docscan-ml does to a photo at inference.

Hard cases the generator deliberately produces (they are where classical CV fails on SmartDoc):
low contrast (white page on a light table), clutter and objects across the page edges, pages
partly outside the frame, printed frames near the page border, shadows and glare, blur and noise.
"""

from __future__ import annotations

import math
from dataclasses import dataclass
from pathlib import Path

import cv2
import numpy as np

OUT = 256
CANVAS = 384
TEXTURE = 480  # long side of a rendered document before warping
IMAGE_SUFFIXES = {".jpg", ".jpeg", ".png", ".bmp", ".webp", ".tif", ".tiff"}

# (long side / short side, probability)
DOC_KINDS = {
    "page": (297 / 210, 0.42),
    "letter": (11 / 8.5, 0.08),
    "magazine": (1.35, 0.10),
    "card": (85.6 / 53.98, 0.20),
    "receipt": (3.0, 0.07),
    "note": (1.1, 0.06),
    "photo-page": (1.45, 0.07),  # a page image from --pages (if given), else a "page"
}


def list_images(folder: str | Path | None) -> list[Path]:
    if not folder:
        return []
    return sorted(p for p in Path(folder).rglob("*") if p.suffix.lower() in IMAGE_SUFFIXES)


@dataclass
class Sample:
    image: np.ndarray  # OUT x OUT x 3, uint8, RGB
    mask: np.ndarray  # OUT x OUT, float32 in [0, 1]


class Synthesizer:
    def __init__(self, backgrounds: list[Path], pages: list[Path] | None = None, negative_rate: float = 0.05):
        if not backgrounds:
            raise ValueError("no background images: run `python -m docscan_ml.prepare backgrounds` "
                             "or pass --backgrounds <folder>")
        self.backgrounds = backgrounds
        self.pages = pages or []
        self.negative_rate = negative_rate

    # ---- public ----------------------------------------------------------------------------------

    def sample(self, rng: np.random.Generator) -> Sample:
        w, h = canvas_size(rng)
        canvas = self.background(rng, w, h)
        add_clutter(canvas, rng, count=int(rng.integers(0, 4)))
        alpha = np.zeros((h, w), np.float32)

        if rng.random() >= self.negative_rate:
            kind = pick(rng, {k: v[1] for k, v in DOC_KINDS.items()})
            texture, doc_alpha = self.document(rng, kind)
            quad = random_quad(rng, w, h, texture.shape[1] / texture.shape[0])
            if rng.random() < 0.4:
                drop_shadow(canvas, quad, rng)
            alpha = paste(canvas, texture, doc_alpha, quad)
            occlude(canvas, quad, rng)

        photometric(canvas, rng)
        image = cv2.resize(canvas, (OUT, OUT), interpolation=cv2.INTER_AREA)
        mask = cv2.resize(alpha, (OUT, OUT), interpolation=cv2.INTER_AREA)
        image = camera(image, rng)
        return Sample(cv2.cvtColor(image, cv2.COLOR_BGR2RGB), np.clip(mask, 0.0, 1.0))

    # ---- parts -------------------------------------------------------------------------------------

    def background(self, rng: np.random.Generator, w: int, h: int) -> np.ndarray:
        if rng.random() < 0.75:
            photo = cv2.imread(str(self.backgrounds[rng.integers(len(self.backgrounds))]), cv2.IMREAD_COLOR)
            if photo is not None:
                return random_crop(photo, rng, w, h)
        return procedural_surface(rng, w, h)

    def document(self, rng: np.random.Generator, kind: str) -> tuple[np.ndarray, np.ndarray]:
        if kind == "photo-page" and self.pages:
            page = cv2.imread(str(self.pages[rng.integers(len(self.pages))]), cv2.IMREAD_COLOR)
            if page is not None:
                page = fit_long_side(page, TEXTURE)
                return page, np.full(page.shape[:2], 255, np.uint8)
        if kind == "photo-page":
            kind = "page"
        aspect = DOC_KINDS[kind][0] * rng.uniform(0.97, 1.03)
        long_side = TEXTURE
        short_side = int(round(long_side / aspect))
        portrait = kind not in ("card",) and rng.random() < 0.8
        tw, th = (short_side, long_side) if portrait else (long_side, short_side)
        if kind == "card" and rng.random() < 0.15:
            tw, th = th, tw  # vertical badge
        texture = render_document(rng, kind, tw, th, self.photo_crop)
        doc_alpha = np.full((th, tw), 255, np.uint8)
        if kind == "card":
            radius = int(min(tw, th) * rng.uniform(0.03, 0.08))
            doc_alpha = rounded_rect_mask(tw, th, radius)
        if kind in ("page", "letter", "receipt", "note") and rng.random() < 0.15:
            texture, doc_alpha = curl(texture, doc_alpha, rng)
        return texture, doc_alpha

    def photo_crop(self, rng: np.random.Generator, w: int, h: int) -> np.ndarray:
        photo = cv2.imread(str(self.backgrounds[rng.integers(len(self.backgrounds))]), cv2.IMREAD_COLOR)
        if photo is None:
            return procedural_surface(rng, w, h)
        return random_crop(photo, rng, w, h)


# ---- geometry ----------------------------------------------------------------------------------------


def canvas_size(rng: np.random.Generator) -> tuple[int, int]:
    aspect = pick(rng, {4 / 3: 0.45, 16 / 9: 0.25, 3 / 2: 0.1, 1.0: 0.1, 2.0: 0.1})
    long_side, short_side = CANVAS, int(round(CANVAS / aspect))
    return (short_side, long_side) if rng.random() < 0.55 else (long_side, short_side)  # phones: portrait


def random_quad(rng: np.random.Generator, w: int, h: int, aspect_wh: float) -> np.ndarray:
    """A plausible photo of a flat rectangle: size, rotation, perspective, position."""
    for attempt in range(50):
        area = math.exp(rng.uniform(math.log(0.04), math.log(0.9))) * w * h
        pw = math.sqrt(area * aspect_wh)
        ph = pw / aspect_wh
        rect = np.array([[-pw / 2, -ph / 2], [pw / 2, -ph / 2], [pw / 2, ph / 2], [-pw / 2, ph / 2]], np.float32)

        # Perspective: shrink one side (camera tilt), then jitter every corner.
        if rng.random() < 0.8:
            side = int(rng.integers(4))
            shrink = rng.uniform(0.0, 0.35)
            a, b = side, (side + 1) % 4
            mid = (rect[a] + rect[b]) / 2
            rect[a] = mid + (rect[a] - mid) * (1 - shrink)
            rect[b] = mid + (rect[b] - mid) * (1 - shrink)
        rect += rng.normal(0, 0.035, rect.shape).astype(np.float32) * np.float32(max(pw, ph))

        angle = rng.uniform(-math.pi, math.pi) if rng.random() < 0.3 else rng.normal(0, 0.25)
        if rng.random() < 0.15:
            angle += math.pi / 2
        rot = np.array([[math.cos(angle), -math.sin(angle)], [math.sin(angle), math.cos(angle)]], np.float32)
        quad = rect @ rot.T

        allow_out = rng.random() < 0.15
        lo = quad.min(axis=0)
        hi = quad.max(axis=0)
        span = hi - lo
        if not allow_out and (span[0] > w - 6 or span[1] > h - 6):
            continue
        if allow_out:
            cx = rng.uniform(w * 0.2, w * 0.8)
            cy = rng.uniform(h * 0.2, h * 0.8)
        else:
            cx = rng.uniform(-lo[0] + 2, w - hi[0] - 2)
            cy = rng.uniform(-lo[1] + 2, h - hi[1] - 2)
        quad = quad + np.array([cx, cy], np.float32)
        if not is_convex(quad):
            continue
        if allow_out and visible_fraction(quad, w, h) < 0.65:
            continue
        return quad.astype(np.float32)
    # Fallback: centred, upright, half the frame.
    return np.array([[w * 0.25, h * 0.25], [w * 0.75, h * 0.25], [w * 0.75, h * 0.75], [w * 0.25, h * 0.75]], np.float32)


def is_convex(quad: np.ndarray) -> bool:
    signs = []
    for i in range(4):
        a, b, c = quad[i], quad[(i + 1) % 4], quad[(i + 2) % 4]
        u, v = b - a, c - b
        signs.append(float(u[0] * v[1] - u[1] * v[0]) > 0)
    return all(signs) or not any(signs)


def visible_fraction(quad: np.ndarray, w: int, h: int) -> float:
    full = abs(cv2.contourArea(quad))
    inside, _ = cv2.intersectConvexConvex(quad, np.array([[0, 0], [w, 0], [w, h], [0, h]], np.float32))
    return inside / full if full > 0 else 0.0


def paste(canvas: np.ndarray, texture: np.ndarray, doc_alpha: np.ndarray, quad: np.ndarray) -> np.ndarray:
    """Warps the document into the canvas; returns its coverage (float alpha, the mask target)."""
    h, w = canvas.shape[:2]
    coverage = np.zeros((h, w), np.float32)
    x0, y0 = np.maximum(np.floor(quad.min(axis=0)).astype(int), 0)
    x1, y1 = np.minimum(np.ceil(quad.max(axis=0)).astype(int) + 1, (w, h))
    if x1 <= x0 or y1 <= y0:
        return coverage

    # Shrink the texture to about its size on the canvas first (area filter): warping a much larger
    # texture with bilinear sampling would alias the text into moire that no camera produces.
    th, tw = texture.shape[:2]
    side = max(np.linalg.norm(quad[1] - quad[0]), np.linalg.norm(quad[2] - quad[1]),
               np.linalg.norm(quad[3] - quad[2]), np.linalg.norm(quad[0] - quad[3]))
    scale = min(1.0, 1.5 * side / max(tw, th))
    if scale < 0.9:
        size = (max(2, round(tw * scale)), max(2, round(th * scale)))
        texture = cv2.resize(texture, size, interpolation=cv2.INTER_AREA)
        doc_alpha = cv2.resize(doc_alpha, size, interpolation=cv2.INTER_AREA)
        th, tw = texture.shape[:2]

    source = np.array([[0, 0], [tw, 0], [tw, th], [0, th]], np.float32)
    homography = cv2.getPerspectiveTransform(source, (quad - np.array([x0, y0], np.float32)).astype(np.float32))
    size = (int(x1 - x0), int(y1 - y0))
    warped = cv2.warpPerspective(texture, homography, size, flags=cv2.INTER_LINEAR, borderMode=cv2.BORDER_CONSTANT)
    alpha = cv2.warpPerspective(doc_alpha, homography, size, flags=cv2.INTER_LINEAR,
                                borderMode=cv2.BORDER_CONSTANT).astype(np.float32) * (1 / 255)
    roi = canvas[y0:y1, x0:x1]
    a = alpha[..., None]
    roi[:] = (roi * (1 - a) + warped * a).astype(np.uint8)
    coverage[y0:y1, x0:x1] = alpha
    return coverage


def rounded_rect_mask(w: int, h: int, radius: int) -> np.ndarray:
    mask = np.zeros((h, w), np.uint8)
    r = max(1, radius)
    cv2.rectangle(mask, (r, 0), (w - 1 - r, h - 1), 255, cv2.FILLED)
    cv2.rectangle(mask, (0, r), (w - 1, h - 1 - r), 255, cv2.FILLED)
    for cx, cy in ((r, r), (w - 1 - r, r), (w - 1 - r, h - 1 - r), (r, h - 1 - r)):
        cv2.circle(mask, (cx, cy), r, 255, cv2.FILLED, cv2.LINE_AA)
    return mask


def curl(texture: np.ndarray, alpha: np.ndarray, rng: np.random.Generator) -> tuple[np.ndarray, np.ndarray]:
    """Mild page curl: a smooth vertical displacement that varies along x (both image and mask)."""
    h, w = alpha.shape
    amplitude = rng.uniform(0.005, 0.025) * h
    phase = rng.uniform(0, math.pi)
    xs = np.arange(w, dtype=np.float32)
    shift = (amplitude * np.sin(phase + xs / w * math.pi * rng.uniform(0.5, 1.5))).astype(np.float32)
    pad = int(math.ceil(amplitude)) + 1
    map_x = np.tile(xs, (h + 2 * pad, 1))
    map_y = (np.arange(h + 2 * pad, dtype=np.float32)[:, None] - pad) + shift[None, :]
    texture = cv2.remap(texture, map_x, map_y, cv2.INTER_LINEAR, borderMode=cv2.BORDER_CONSTANT)
    alpha = cv2.remap(alpha, map_x, map_y, cv2.INTER_LINEAR, borderMode=cv2.BORDER_CONSTANT)
    return texture, alpha


# ---- appearance ----------------------------------------------------------------------------------------


def pick(rng: np.random.Generator, weights: dict):
    keys = list(weights)
    p = np.array([weights[k] for k in keys], np.float64)
    return keys[int(rng.choice(len(keys), p=p / p.sum()))]


def random_crop(photo: np.ndarray, rng: np.random.Generator, w: int, h: int) -> np.ndarray:
    ph, pw = photo.shape[:2]
    target = w / h
    scale = rng.uniform(0.35, 1.0)
    cw = min(pw, int(round(math.sqrt(scale * pw * ph * target))))
    ch = min(ph, int(round(cw / target)))
    cw = min(pw, int(round(ch * target)))
    x = int(rng.integers(0, pw - cw + 1))
    y = int(rng.integers(0, ph - ch + 1))
    crop = photo[y:y + ch, x:x + cw]
    if rng.random() < 0.5:
        crop = crop[:, ::-1]
    interpolation = cv2.INTER_AREA if cw > w else cv2.INTER_LINEAR
    return np.ascontiguousarray(cv2.resize(crop, (w, h), interpolation=interpolation))


def fit_long_side(image: np.ndarray, size: int) -> np.ndarray:
    h, w = image.shape[:2]
    s = size / max(h, w)
    return cv2.resize(image, (max(1, round(w * s)), max(1, round(h * s))),
                      interpolation=cv2.INTER_AREA if s < 1 else cv2.INTER_LINEAR)


def smooth_noise(rng: np.random.Generator, w: int, h: int, cell: int) -> np.ndarray:
    """Low-frequency noise in [0, 1]."""
    small = rng.random((max(2, h // cell), max(2, w // cell))).astype(np.float32)
    return cv2.resize(small, (w, h), interpolation=cv2.INTER_CUBIC).clip(0, 1)


def surface_color(rng: np.random.Generator) -> np.ndarray:
    """BGR colour of a plausible table / floor / wall: mostly muted, sometimes near white."""
    r = rng.random()
    if r < 0.3:  # light: white desks, paper-like tables (the hardest case)
        value, saturation = rng.uniform(0.75, 0.97), rng.uniform(0.0, 0.12)
    elif r < 0.6:  # wood, cork, leather
        value, saturation = rng.uniform(0.25, 0.8), rng.uniform(0.25, 0.7)
        hue = rng.uniform(5, 30)
        return hsv_to_bgr(hue, saturation, value)
    elif r < 0.85:  # grey / black / dark
        value, saturation = rng.uniform(0.05, 0.7), rng.uniform(0.0, 0.2)
    else:  # coloured surfaces
        value, saturation = rng.uniform(0.3, 0.9), rng.uniform(0.2, 0.8)
    return hsv_to_bgr(rng.uniform(0, 180), saturation, value)


def hsv_to_bgr(hue: float, saturation: float, value: float) -> np.ndarray:
    pixel = np.array([[[hue, saturation * 255, value * 255]]], np.float32).clip(0, 255).astype(np.uint8)
    return cv2.cvtColor(pixel, cv2.COLOR_HSV2BGR)[0, 0].astype(np.float32)


def procedural_surface(rng: np.random.Generator, w: int, h: int) -> np.ndarray:
    """Tables and floors: wood grain, plain colours (including near-white), fabric-like noise.

    Computed at half resolution: these surfaces are smooth, and it halves the cost.
    """
    hw, hh = max(2, w // 2), max(2, h // 2)
    style = pick(rng, {"plain": 0.4, "wood": 0.25, "fabric": 0.2, "gradient": 0.15})
    surface = np.empty((hh, hw, 3), np.float32)
    surface[:] = surface_color(rng)
    if style == "wood":
        angle = rng.uniform(0, math.pi)
        yy, xx = np.mgrid[0:hh, 0:hw].astype(np.float32)
        u = xx * math.cos(angle) + yy * math.sin(angle)
        warp = smooth_noise(rng, hw, hh, 32) * rng.uniform(5, 20)
        grain = np.sin((u + warp) * rng.uniform(0.1, 0.6))
        surface *= (1 + rng.uniform(0.04, 0.15) * grain[..., None])
    elif style == "fabric":
        surface += rng.normal(0, rng.uniform(2, 10), (hh, hw, 1)).astype(np.float32)
    elif style == "gradient":
        t = np.linspace(0, 1, hw, dtype=np.float32)[None, :, None]
        surface = surface * (1 - t) + surface_color(rng) * t
    surface *= (0.88 + 0.24 * smooth_noise(rng, hw, hh, 48))[..., None]
    return cv2.resize(surface.clip(0, 255).astype(np.uint8), (w, h), interpolation=cv2.INTER_LINEAR)


def paper_color(rng: np.random.Generator, kind: str) -> np.ndarray:
    if kind == "card":
        return rng.uniform(40, 250, 3)
    r = rng.random()
    if r < 0.8:
        white = rng.uniform(215, 255)
        return np.clip(white + rng.normal(0, 4, 3), 0, 255)  # white, slightly tinted
    if r < 0.95:
        return rng.uniform(170, 250, 3)  # pastel / recycled
    return rng.uniform(20, 120, 3)  # dark cover


def render_document(rng: np.random.Generator, kind: str, w: int, h: int, photo_crop) -> np.ndarray:
    paper = paper_color(rng, kind)
    if kind == "card":  # two-colour gradient
        ends = np.array([[paper, rng.uniform(40, 250, 3)]], np.float32).clip(0, 255).astype(np.uint8)
        page = cv2.resize(ends, (w, h), interpolation=cv2.INTER_LINEAR)
    else:
        page = np.empty((h, w, 3), np.uint8)
        page[:] = paper.clip(0, 255).astype(np.uint8)
    ink = (0, 0, 0) if paper.mean() > 110 else (235, 235, 235)
    ink = tuple(int(c + rng.uniform(0, 60) * (1 if c == 0 else -1)) for c in ink)

    if kind == "card":
        draw_card(page, rng, ink, photo_crop)
    elif kind == "receipt":
        draw_text_block(page, rng, ink, (0.08, 0.04, 0.92, 0.96), line_h=rng.uniform(0.012, 0.02) * h,
                        centred=True)
    elif kind == "magazine":
        draw_magazine(page, rng, ink, photo_crop)
    elif kind == "note":
        draw_text_block(page, rng, ink, (0.1, 0.1, 0.9, rng.uniform(0.3, 0.9)), line_h=rng.uniform(0.03, 0.06) * h)
    else:
        draw_page(page, rng, ink, photo_crop)
    return page


def draw_text_block(img: np.ndarray, rng: np.random.Generator, ink, box, line_h: float, centred: bool = False) -> None:
    h, w = img.shape[:2]
    x0, y0, x1, y1 = box[0] * w, box[1] * h, box[2] * w, box[3] * h
    line_h = max(3.0, line_h)
    y = y0
    gray = tuple(int(c) for c in ink)
    while y + line_h < y1:
        if rng.random() < 0.12:  # paragraph break
            y += line_h * 1.5
            continue
        length = (x1 - x0) * (rng.uniform(0.3, 1.0) if rng.random() < 0.25 else rng.uniform(0.85, 1.0))
        start = x0 + ((x1 - x0) - length) / 2 if centred else x0
        x = start
        while x < start + length:  # words
            word = rng.uniform(1.5, 6.0) * line_h * 0.6
            end = min(x + word, start + length)
            cv2.rectangle(img, (int(x), int(y + line_h * 0.2)), (int(end), int(y + line_h * 0.75)), gray, cv2.FILLED)
            x = end + line_h * 0.4
        y += line_h * rng.uniform(1.3, 1.8)


def draw_page(img: np.ndarray, rng: np.random.Generator, ink, photo_crop) -> None:
    h, w = img.shape[:2]
    margin = rng.uniform(0.04, 0.12)
    top = margin
    if rng.random() < 0.6:  # heading
        cv2.rectangle(img, (int(margin * w), int(top * h)), (int(rng.uniform(0.4, 0.9) * w), int((top + 0.03) * h)),
                      ink, cv2.FILLED)
        top += 0.06
    if rng.random() < 0.2:  # printed frame close to the page edge: a classic false edge
        inset = int(rng.uniform(0.015, 0.05) * min(w, h))
        cv2.rectangle(img, (inset, inset), (w - inset, h - inset), ink, max(1, int(rng.uniform(1, 4))))
    bottom = rng.uniform(0.3, 0.7) if rng.random() < 0.3 else 1 - margin  # sparse pages too
    columns = 2 if rng.random() < 0.3 else 1
    line_h = rng.uniform(0.008, 0.022) * h
    col_w = (1 - 2 * margin) / columns
    for c in range(columns):
        x0 = margin + c * col_w + (0.02 if c else 0)
        block_top = top
        if rng.random() < 0.25:  # figure
            fh = rng.uniform(0.1, 0.3)
            fx0, fy0 = int(x0 * w), int(block_top * h)
            fx1, fy1 = int((x0 + col_w - 0.02) * w), int((block_top + fh) * h)
            if fx1 - fx0 > 4 and fy1 - fy0 > 4:
                img[fy0:fy1, fx0:fx1] = photo_crop(rng, fx1 - fx0, fy1 - fy0)
            block_top += fh + 0.02
        if rng.random() < 0.2:  # table
            ty1 = min(bottom, block_top + rng.uniform(0.1, 0.25))
            rows = int(rng.integers(3, 9))
            for r in range(rows + 1):
                y = int((block_top + (ty1 - block_top) * r / rows) * h)
                cv2.line(img, (int(x0 * w), y), (int((x0 + col_w - 0.02) * w), y), ink, 1)
            block_top = ty1 + 0.02
        draw_text_block(img, rng, ink, (x0, block_top, x0 + col_w - 0.02, bottom), line_h)


def draw_magazine(img: np.ndarray, rng: np.random.Generator, ink, photo_crop) -> None:
    h, w = img.shape[:2]
    fh = rng.uniform(0.3, 0.7)
    full_bleed = rng.random() < 0.4
    x0 = 0 if full_bleed else int(0.06 * w)
    y0 = 0 if full_bleed else int(0.06 * h)
    x1 = w if full_bleed else int(0.94 * w)
    y1 = int(fh * h)
    img[y0:y1, x0:x1] = photo_crop(rng, x1 - x0, y1 - y0)
    draw_text_block(img, rng, ink, (0.06, fh + 0.04, 0.48, 0.95), rng.uniform(0.01, 0.02) * h)
    draw_text_block(img, rng, ink, (0.52, fh + 0.04, 0.94, 0.95), rng.uniform(0.01, 0.02) * h)


def draw_card(img: np.ndarray, rng: np.random.Generator, ink, photo_crop) -> None:
    h, w = img.shape[:2]
    if rng.random() < 0.7:  # portrait photo
        pw, ph = int(0.25 * w), int(0.5 * h)
        px, py = int(0.06 * w), int(0.3 * h)
        img[py:py + ph, px:px + pw] = photo_crop(rng, pw, ph)
        text_x = 0.36
    else:
        text_x = 0.08
    if rng.random() < 0.4:  # chip
        cv2.rectangle(img, (int(0.1 * w), int(0.35 * h)), (int(0.22 * w), int(0.52 * h)), (60, 170, 210), cv2.FILLED)
    if rng.random() < 0.6:  # header band
        color = tuple(int(c) for c in rng.uniform(0, 255, 3))
        cv2.rectangle(img, (0, 0), (w, int(rng.uniform(0.12, 0.25) * h)), color, cv2.FILLED)
    draw_text_block(img, rng, ink, (text_x, 0.32, 0.94, 0.9), rng.uniform(0.04, 0.07) * h)
    if rng.random() < 0.5:  # logo
        cv2.circle(img, (int(0.85 * w), int(0.15 * h)), int(0.08 * h), tuple(int(c) for c in rng.uniform(0, 255, 3)),
                   cv2.FILLED, cv2.LINE_AA)


# ---- scene ------------------------------------------------------------------------------------------------


def drop_shadow(canvas: np.ndarray, quad: np.ndarray, rng: np.random.Generator) -> None:
    h, w = canvas.shape[:2]
    shadow = np.zeros((h // 2, w // 2), np.float32)
    offset = rng.normal(0, 4, 2).astype(np.float32)
    cv2.fillConvexPoly(shadow, ((quad + offset) / 2).astype(np.int32), 1.0, cv2.LINE_AA)
    shadow = cv2.resize(cv2.GaussianBlur(shadow, (0, 0), rng.uniform(1, 4)), (w, h), interpolation=cv2.INTER_LINEAR)
    canvas[:] = (canvas * (1 - rng.uniform(0.15, 0.45) * shadow[..., None])).astype(np.uint8)


def random_color(rng: np.random.Generator) -> tuple[int, int, int]:
    return tuple(int(c) for c in rng.uniform(0, 255, 3))


def bezier(rng: np.random.Generator, p0, p3, bend: float) -> np.ndarray:
    p0, p3 = np.asarray(p0, np.float32), np.asarray(p3, np.float32)
    p1 = p0 + (p3 - p0) * 0.33 + rng.normal(0, bend, 2)
    p2 = p0 + (p3 - p0) * 0.66 + rng.normal(0, bend, 2)
    t = np.linspace(0, 1, 40, dtype=np.float32)[:, None]
    curve = (1 - t) ** 3 * p0 + 3 * (1 - t) ** 2 * t * p1 + 3 * (1 - t) * t ** 2 * p2 + t ** 3 * p3
    return curve.astype(np.int32)


def add_clutter(canvas: np.ndarray, rng: np.random.Generator, count: int) -> None:
    """Background objects that are clearly not documents: pens, phones, mugs, cables."""
    h, w = canvas.shape[:2]
    for _ in range(count):
        color = random_color(rng)
        shape = pick(rng, {"pen": 0.3, "phone": 0.2, "blob": 0.3, "cable": 0.2})
        cx, cy = rng.uniform(0, w), rng.uniform(0, h)
        if shape == "pen":
            length, width, angle = rng.uniform(60, 200), rng.uniform(5, 14), rng.uniform(0, 180)
            box = cv2.boxPoints(((cx, cy), (length, width), angle)).astype(np.int32)
            cv2.fillConvexPoly(canvas, box, color, cv2.LINE_AA)
        elif shape == "phone":
            size = rng.uniform(50, 140)
            box = cv2.boxPoints(((cx, cy), (size, size * 2), rng.uniform(0, 180))).astype(np.int32)
            cv2.fillConvexPoly(canvas, box, tuple(int(c * 0.3) for c in color), cv2.LINE_AA)
        elif shape == "blob":
            axes = (int(rng.uniform(15, 80)), int(rng.uniform(15, 80)))
            cv2.ellipse(canvas, (int(cx), int(cy)), axes, rng.uniform(0, 180), 0, 360, color, cv2.FILLED, cv2.LINE_AA)
        else:
            curve = bezier(rng, (rng.uniform(0, w), 0), (rng.uniform(0, w), h), bend=w * 0.3)
            cv2.polylines(canvas, [curve], False, color, int(rng.uniform(2, 8)), cv2.LINE_AA)


def occlude(canvas: np.ndarray, quad: np.ndarray, rng: np.random.Generator) -> None:
    """Things lying on the page: the mask stays amodal (unchanged)."""
    h, w = canvas.shape[:2]
    center = quad.mean(axis=0)
    if rng.random() < 0.25:  # cables across the page
        for _ in range(int(rng.integers(1, 4))):
            a = quad[int(rng.integers(4))] + rng.normal(0, 40, 2)
            b = quad[int(rng.integers(4))] + rng.normal(0, 40, 2)
            direction = (b - a) / (np.linalg.norm(b - a) + 1e-6)
            curve = bezier(rng, a - direction * w, b + direction * w, bend=60)
            tone = int(rng.uniform(10, 90)) if rng.random() < 0.7 else int(rng.uniform(180, 250))
            cv2.polylines(canvas, [curve], False, (tone, tone, tone), int(rng.uniform(2, 9)), cv2.LINE_AA)
    if rng.random() < 0.12:  # fingers holding the document at an edge
        edge = int(rng.integers(4))
        p = quad[edge] + (quad[(edge + 1) % 4] - quad[edge]) * rng.uniform(0.2, 0.8)
        skin = (int(rng.uniform(60, 160)), int(rng.uniform(100, 190)), int(rng.uniform(150, 240)))
        outward = p - center
        angle = math.degrees(math.atan2(outward[1], outward[0]))
        for k in range(int(rng.integers(1, 4))):
            q = p + rng.normal(0, 8, 2)
            axes = (int(rng.uniform(25, 60)), int(rng.uniform(8, 16)))
            cv2.ellipse(canvas, (int(q[0]), int(q[1])), axes, angle + rng.normal(0, 10), 0, 360, skin,
                        cv2.FILLED, cv2.LINE_AA)
    if rng.random() < 0.2:  # pen or small object on the page
        q = center + rng.normal(0, 30, 2)
        box = cv2.boxPoints(((float(q[0]), float(q[1])), (rng.uniform(60, 200), rng.uniform(5, 14)),
                             rng.uniform(0, 180))).astype(np.int32)
        cv2.fillConvexPoly(canvas, box, random_color(rng), cv2.LINE_AA)


def photometric(canvas: np.ndarray, rng: np.random.Generator) -> None:
    """Lighting: cast shadows, illumination gradients, glare, white balance, contrast, gamma.

    Smooth effects are built at quarter resolution as one gain map (and one additive glare map),
    then applied in a single pass; tone changes go through a lookup table.
    """
    h, w = canvas.shape[:2]
    qw, qh = max(2, w // 4), max(2, h // 4)
    gain = np.ones((qh, qw), np.float32)
    if rng.random() < 0.35:  # cast shadow (hand, phone, head)
        poly = np.stack([rng.uniform(-0.2, 1.2, 5) * qw, rng.uniform(-0.2, 1.2, 5) * qh], axis=1).astype(np.int32)
        shadow = np.zeros((qh, qw), np.float32)
        cv2.fillPoly(shadow, [cv2.convexHull(poly)], 1.0)
        shadow = cv2.GaussianBlur(shadow, (0, 0), rng.uniform(1, 8))
        gain *= 1 - rng.uniform(0.15, 0.55) * shadow
    if rng.random() < 0.4:  # illumination gradient
        angle = rng.uniform(0, 2 * math.pi)
        yy, xx = np.mgrid[0:qh, 0:qw].astype(np.float32)
        ramp = (xx / qw - 0.5) * math.cos(angle) + (yy / qh - 0.5) * math.sin(angle)
        gain *= 1 + rng.uniform(0.1, 0.5) * ramp
    image = canvas.astype(np.float32)
    image *= cv2.resize(gain, (w, h), interpolation=cv2.INTER_LINEAR)[..., None]
    image *= rng.uniform(0.85, 1.15, 3).astype(np.float32)  # white balance
    if rng.random() < 0.1:  # glare
        glare = np.zeros((qh, qw), np.float32)
        cv2.ellipse(glare, (int(rng.uniform(0, qw)), int(rng.uniform(0, qh))),
                    (int(rng.uniform(5, 30)), int(rng.uniform(3, 15))), rng.uniform(0, 180), 0, 360, 1.0, cv2.FILLED)
        glare = cv2.GaussianBlur(glare, (0, 0), rng.uniform(1, 5))
        image += rng.uniform(60, 160) * cv2.resize(glare, (w, h), interpolation=cv2.INTER_LINEAR)[..., None]

    contrast, brightness = rng.uniform(0.7, 1.25), rng.uniform(-30, 30)
    gamma = rng.uniform(0.7, 1.4) if rng.random() < 0.3 else 1.0
    levels = ((np.arange(256, dtype=np.float32) - 128) * contrast + 128 + brightness).clip(0, 255)
    lut = (255 * (levels / 255) ** gamma).clip(0, 255).astype(np.uint8)
    canvas[:] = cv2.LUT(image.clip(0, 255).astype(np.uint8), lut)


def camera(image: np.ndarray, rng: np.random.Generator) -> np.ndarray:
    """Sensor and lens effects at the network resolution."""
    if rng.random() < 0.25:
        image = cv2.GaussianBlur(image, (0, 0), rng.uniform(0.3, 1.2))
    elif rng.random() < 0.08:
        k = int(rng.integers(3, 7))
        kernel = np.zeros((k, k), np.float32)
        kernel[k // 2] = 1.0 / k
        rotation = cv2.getRotationMatrix2D((k / 2 - 0.5, k / 2 - 0.5), rng.uniform(0, 180), 1.0)
        kernel = cv2.warpAffine(kernel, rotation, (k, k))
        image = cv2.filter2D(image, -1, kernel / max(kernel.sum(), 1e-6))
    if rng.random() < 0.5:
        noise = rng.normal(0, rng.uniform(1, 7), image.shape).astype(np.float32)
        image = (image.astype(np.float32) + noise).clip(0, 255).astype(np.uint8)
    if rng.random() < 0.5:
        ok, buf = cv2.imencode(".jpg", image, [cv2.IMWRITE_JPEG_QUALITY, int(rng.uniform(30, 95))])
        if ok:
            image = cv2.imdecode(buf, cv2.IMREAD_COLOR)
    return image
