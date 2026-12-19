"""Image-similarity metrics of the document dewarping literature, without MATLAB.

Port of evalUnwarp.m / siftFlow.m / evalAlignedUnwarp.m (DocUNet, DewarpNet and UVDoc benchmarks):
  MS-SSIM  multi-scale structural similarity, both images at 598 400 px
  LD       local distortion: mean length of the SIFT flow from the scan to the dewarped image
  AD       aligned distortion: LD after removing translation and scale, weighted by gradient
SIFT flow is the authors' C++ code (Ce Liu), built as two shared libraries by build_siftflow.py.
Checked against the published numbers of the UVDoc benchmark: see docs/DEWARP.md.
"""
import ctypes
import os

import cv2
import numpy as np
import torch
import torch.nn.functional as F

AREA = 598400
_lib_dir = os.environ.get("SIFTFLOW_DIR", "data/siftflow")
_dsift = _bp = None


def _load():
    global _dsift, _bp
    if _dsift is None:
        path = os.path.abspath(_lib_dir)
        ext = ".dll" if os.name == "nt" else ".so"
        _dsift = ctypes.CDLL(os.path.join(path, "dsift" + ext)).dsift
        _bp = ctypes.CDLL(os.path.join(path, "bpflow" + ext)).bpflow


def imresize(a, size):
    """MATLAB imresize(..., 'bicubic'): antialiased, a = -0.5. Keeps the dtype (rounds uint8)."""
    squeeze = a.ndim == 2
    t = torch.from_numpy(a[..., None] if squeeze else a).permute(2, 0, 1)[None].double()
    t = F.interpolate(t, size=size, mode="bicubic", antialias=True, align_corners=False)
    r = t[0].permute(1, 2, 0).numpy()
    if a.dtype == np.uint8:
        r = np.clip(np.round(r), 0, 255).astype(np.uint8)
    return r[..., 0] if squeeze else r


def _half(n):
    return int(np.ceil(n / 2))


def _blur(a, k, s):
    out = cv2.GaussianBlur(a.astype(np.float64), (k, k), s, borderType=cv2.BORDER_REPLICATE)
    if a.dtype == np.uint8:
        out = np.round(out).astype(np.uint8)
    return out.reshape(a.shape)


def _blur_channels(a, k, s):
    g = cv2.getGaussianKernel(k, s)
    r = k // 2
    f = a.astype(np.float32)
    p = np.pad(f, ((r, r), (0, 0), (0, 0)), mode="edge")
    f = sum(float(g[i, 0]) * p[i : i + a.shape[0]] for i in range(k))
    p = np.pad(f, ((0, 0), (r, r), (0, 0)), mode="edge")
    f = sum(float(g[i, 0]) * p[:, i : i + a.shape[1]] for i in range(k))
    return np.round(f).astype(np.uint8)


def ssim(x, y):
    x, y = x.astype(np.float64), y.astype(np.float64)
    f = lambda a: cv2.GaussianBlur(a, (11, 11), 1.5, borderType=cv2.BORDER_REPLICATE)
    c1, c2 = (0.01 * 255) ** 2, (0.03 * 255) ** 2
    mx, my = f(x), f(y)
    sx, sy, sxy = f(x * x) - mx * mx, f(y * y) - my * my, f(x * y) - mx * my
    return float((((2 * mx * my + c1) * (2 * sxy + c2)) / ((mx * mx + my * my + c1) * (sx + sy + c2))).mean())


def _reduce(a):
    k = np.array([0.0625, 0.25, 0.375, 0.25, 0.0625])
    b = cv2.sepFilter2D(a.astype(np.float64), -1, k, k, borderType=cv2.BORDER_REFLECT)[::2, ::2]
    return np.round(b).astype(np.uint8)


def ms_ssim(x, y):
    total = 0.0
    for w in (0.0448, 0.2856, 0.3001, 0.2363, 0.1333):
        total += w * ssim(x, y)
        x, y = _reduce(x), _reduce(y)
    return total


def _sift(a):
    a = np.ascontiguousarray(a, dtype=np.float64)
    out = np.empty(a.shape + (128,), np.uint8)
    _dsift(a.ctypes.data_as(ctypes.c_void_p), a.shape[1], a.shape[0], 3, out.ctypes.data_as(ctypes.c_void_p))
    return out


def _rnd(a):  # MATLAB round: halves away from zero
    return np.sign(a) * np.floor(np.abs(a) + 0.5)


def sift_flow(im1, im2):
    """Flow (vx, vy) from im1 to im2 at half their size."""
    _load()
    small = [imresize(_blur(i, 7, 1.0), (_half(i.shape[0]), _half(i.shape[1]))) / 255.0 for i in (im1, im2)]
    pyramid = [tuple(_sift(i) for i in small)]
    for _ in range(3):
        size = lambda a: (_half(a.shape[0]), _half(a.shape[1]))
        pyramid.append(tuple(imresize(_blur_channels(a, 5, 0.67), size(a)) for a in pyramid[-1]))
    base = []
    for a, b in pyramid:
        (h, w), (h2, w2) = a.shape[:2], b.shape[:2]
        x, y = np.meshgrid(np.arange(1, w + 1), np.arange(1, h + 1))
        base.append((_rnd((x - 1) * (w2 - 1) / (w - 1) + 1 - x), _rnd((y - 1) * (h2 - 1) / (h - 1) + 1 - y)))
    alpha, d, gamma = 2 * 255.0, 40 * 255.0, 0.005 * 255
    vx = vy = None
    ptr = lambda a: a.ctypes.data_as(ctypes.c_void_p)
    for i in range(4, 0, -1):
        a, b = pyramid[i - 1]
        h, w = a.shape[:2]
        if i == 4:
            vx, vy = base[3]
            win, it, hier, wsize = 10, 60, 2, 10
        else:
            up = lambda v, k: _rnd(base[i - 1][k] + imresize(v - base[i][k], (h, w)) * 2)
            vx, vy = up(vx, 0), up(vy, 1)
            win, it, hier, wsize = 2 + i - 1, 30, 4 - i, 2
        ox, oy = (np.ascontiguousarray(v, dtype=np.int32) for v in (vx, vy))
        wx = np.full((h, w), win, np.int32)
        wy = wx.copy()
        out = np.empty((h, w, 2))
        a, b = np.ascontiguousarray(a), np.ascontiguousarray(b)
        _bp(ptr(a), w, h, ptr(b), b.shape[1], b.shape[0], 128, ctypes.c_double(alpha), ctypes.c_double(d),
            ctypes.c_double(gamma * 2 ** (i - 1)), it, hier, wsize, ptr(ox), ptr(oy), ptr(wx), ptr(wy), ptr(out))
        vx, vy = out[..., 0], out[..., 1]
    return vx, vy


def _aligned(y, vx, vy):
    gx = cv2.Sobel(y, cv2.CV_64F, 1, 0, borderType=cv2.BORDER_REPLICATE)
    gy = cv2.Sobel(y, cv2.CV_64F, 0, 1, borderType=cv2.BORDER_REPLICATE)
    g = np.hypot(gx, gy)
    g = imresize(g / g.max(), vx.shape)
    xx, yy = np.meshgrid(np.arange(1, vx.shape[1] + 1), np.arange(1, vx.shape[0] + 1))
    m = g > 0.5
    def fit(target, source):
        a = np.stack([source[m], np.ones(m.sum())], 1)
        return np.linalg.lstsq(a, target[m], rcond=None)[0]
    (sx, tx), (sy, ty) = fit(xx, xx + vx), fit(yy, yy + vy)
    ax, ay = sx * (xx + vx) + tx - xx, sy * (yy + vy) + ty - yy
    return float(np.hypot(g * ax, g * ay).mean())


def gray(image):
    if image.ndim == 2:
        return image
    result = np.empty(image.shape[:2], np.uint8)
    weights = np.array([0.114021, 0.587043, 0.298936])
    for top in range(0, len(image), 256):  # in strips: scans of 30 Mpx would need 1 GB
        result[top : top + 256] = np.round(image[top : top + 256] @ weights)
    return result


def evaluate(pred, scan, flow=True):
    """pred and scan are uint8 images (BGR or gray). Returns {ms, ld, ad}."""
    y = gray(scan)
    s = np.sqrt(AREA / (y.shape[0] * y.shape[1]))
    size = (int(np.ceil(y.shape[0] * s)), int(np.ceil(y.shape[1] * s)))
    y, x = imresize(y, size), imresize(gray(pred), size)
    result = {"ms": ms_ssim(x, y)}
    if flow:
        vx, vy = sift_flow(y, x)
        result["ld"] = float(np.hypot(vx, vy).mean())
        result["ad"] = _aligned(y, vx, vy)
    return result
