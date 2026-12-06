# ml/: huấn luyện model phân đoạn trang của docscan-ml

Mã Python để sinh dữ liệu, huấn luyện, fine-tune và xuất `PageSegNet` sang ncnn (`models/pageseg/`).
Tài liệu đầy đủ (kiến trúc, cách dùng, bộ dữ liệu và giấy phép, kết quả): [docs/ML.md](../docs/ML.md).

```bash
cd ml
python -m venv .venv && .venv/Scripts/activate        # Linux/macOS: source .venv/bin/activate
pip install torch torchvision --index-url https://download.pytorch.org/whl/cu132   # chọn bản hợp GPU
pip install -r requirements.txt

python -m docscan_ml.prepare backgrounds              # ảnh nền COCO val2017 → ../data/backgrounds
npm run dataset:smartdoc15                            # (chạy ở thư mục gốc) dữ liệu kiểm định
python -m docscan_ml.train --backgrounds ../data/backgrounds/coco-val2017 \
    --val ../data/smartdoc15-ch1/manifest.csv --out runs/base
python -m docscan_ml.export runs/base/best.pt --out ../models/pageseg
```

| File | Nội dung |
| --- | --- |
| `docscan_ml/model.py` | `PageSegNet` (MobileNetV3-Small + decoder kiểu LR-ASPP), bản deploy gồm cả chuẩn hoá và sigmoid |
| `docscan_ml/synth.py` | Sinh ảnh tổng hợp: tài liệu dán lên ảnh nền với phối cảnh, vật che, bóng, chói, nhoè, nhiễu, JPEG |
| `docscan_ml/data.py` | Đọc manifest (góc hoặc mask), trộn dữ liệu tổng hợp với ảnh thật |
| `docscan_ml/train.py` | Huấn luyện / fine-tune, chọn checkpoint theo IoU trên ảnh thật |
| `docscan_ml/export.py` | PyTorch → ncnn (pnnx, fp16), so khớp đầu ra ncnn với PyTorch, ghi `pageseg.json` |
| `docscan_ml/prepare.py` | Tải ảnh nền, chuyển MIDV-500/2019 và các bộ có sẵn mask sang manifest |

Checkpoint (`runs/`), môi trường ảo (`.venv/`) và log (`*.log`) không được commit.
