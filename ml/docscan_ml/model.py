"""PageSegNet: a small page/background segmentation network for docscan-ml.

The network only has to say *where the page is* (a coarse, amodal page mask); docscan's C++ core
turns the mask into a quad and snaps its sides to real image edges. That split keeps the model tiny:
about 0.23 M parameters, ~0.5 MB of fp16 weights.

Backbone: the first 9 blocks of torchvision's MobileNetV3-Small (stride 16), ImageNet weights.
Decoder: an LR-ASPP-style global-context gate at 1/16, then two light upsampling steps with skip
connections at 1/8 and 1/4, and a bilinear x4 to the input size.

Only operators that convert cleanly to ncnn are used (conv, BN, ReLU, hardswish, hardsigmoid,
global average pooling, bilinear resize with a fixed scale, concat, sigmoid).
"""

from __future__ import annotations

import torch
import torch.nn.functional as F
from torch import nn
from torchvision.models import MobileNet_V3_Small_Weights, mobilenet_v3_small

INPUT_SIZE = 256

# ImageNet statistics on the 0..255 scale (the exported model takes raw RGB bytes as floats).
MEAN_RGB = (0.485 * 255, 0.456 * 255, 0.406 * 255)
STD_RGB = (0.229 * 255, 0.224 * 255, 0.225 * 255)


def conv_bn_relu(cin: int, cout: int, kernel: int = 1, groups: int = 1) -> nn.Sequential:
    return nn.Sequential(
        nn.Conv2d(cin, cout, kernel, padding=kernel // 2, groups=groups, bias=False),
        nn.BatchNorm2d(cout),
        nn.ReLU(inplace=True),
    )


class SeparableBlock(nn.Sequential):
    """Depthwise 3x3 + pointwise 1x1, each followed by BN + ReLU."""

    def __init__(self, cin: int, cout: int):
        super().__init__(conv_bn_relu(cin, cin, 3, groups=cin), conv_bn_relu(cin, cout, 1))


class PageSegNet(nn.Module):
    """Returns page logits at the input resolution (1 channel). Input: normalized RGB."""

    def __init__(self, pretrained: bool = True):
        super().__init__()
        weights = MobileNet_V3_Small_Weights.IMAGENET1K_V1 if pretrained else None
        features = mobilenet_v3_small(weights=weights).features
        self.stage4 = features[:2]  # 1/4, 16 channels
        self.stage8 = features[2:4]  # 1/8, 24 channels
        self.stage16 = features[4:9]  # 1/16, 48 channels

        self.context = conv_bn_relu(48, 64)
        self.gate = nn.Sequential(nn.AdaptiveAvgPool2d(1), nn.Conv2d(48, 64, 1), nn.Sigmoid())
        self.up8 = SeparableBlock(64 + 24, 32)
        self.up4 = SeparableBlock(32 + 16, 24)
        self.head = nn.Conv2d(24, 1, 1)

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        c4 = self.stage4(x)
        c8 = self.stage8(c4)
        c16 = self.stage16(c8)

        # Image-level context: "is this bright region a page or a wall?" needs the whole frame.
        p = self.context(c16) * self.gate(c16)
        p = F.interpolate(p, scale_factor=2.0, mode="bilinear", align_corners=False)
        p = self.up8(torch.cat([p, c8], dim=1))
        p = F.interpolate(p, scale_factor=2.0, mode="bilinear", align_corners=False)
        p = self.up4(torch.cat([p, c4], dim=1))
        logits = self.head(p)
        return F.interpolate(logits, scale_factor=4.0, mode="bilinear", align_corners=False)


class DeployablePageSegNet(nn.Module):
    """What ships: raw RGB in [0, 255] (1x3xSxS) -> page probability in [0, 1] (1x1xSxS).

    Normalization and the sigmoid live inside the graph, so the C++/wasm runtime cannot drift from
    the training-time preprocessing.
    """

    def __init__(self, net: PageSegNet):
        super().__init__()
        self.net = net
        self.register_buffer("mean", torch.tensor(MEAN_RGB).view(1, 3, 1, 1))
        self.register_buffer("inv_std", 1.0 / torch.tensor(STD_RGB).view(1, 3, 1, 1))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return torch.sigmoid(self.net((x - self.mean) * self.inv_std))


def normalize(batch_uint8_rgb: torch.Tensor) -> torch.Tensor:
    """Bx3xHxW uint8 RGB -> normalized float, matching DeployablePageSegNet."""
    mean = torch.tensor(MEAN_RGB, device=batch_uint8_rgb.device).view(1, 3, 1, 1)
    std = torch.tensor(STD_RGB, device=batch_uint8_rgb.device).view(1, 3, 1, 1)
    return (batch_uint8_rgb.float() - mean) / std


def count_parameters(model: nn.Module) -> int:
    return sum(p.numel() for p in model.parameters())
