# docscan-ml: model phân đoạn trang cho ảnh khó

`docscan-ml` là gói npm **tuỳ chọn**, đi kèm `docscan`. Nó chứa một mạng neural nhỏ (0.2 triệu tham số)
khoanh vùng tờ giấy trong ảnh, chạy bằng [ncnn](https://github.com/Tencent/ncnn) biên dịch sang WebAssembly.
Bộ phát hiện cổ điển của `docscan` vẫn làm phần lớn công việc. Model chỉ chạy khi bộ cổ điển không chắc chắn:
bàn bừa bộn, viền trang bị dây cáp hay ngón tay che, giấy trắng trên nền gần trắng.

| | `docscan` | `docscan-ml` |
| --- | --- | --- |
| Nội dung | OpenCV + thuật toán cổ điển (detect, warp, enhance) | ncnn (20 layer) + model nhúng sẵn |
| Tarball npm | 683 KB | 586 KB |
| `.wasm` (brotli) | ≈ 483 KB | ≈ 506 KB (model ≈ 351 KB, runtime ≈ 155 KB) |
| Bắt buộc? | có | không: chỉ tải khi cần (`import()` động) |

## 1. Pipeline

```
ảnh ──► detect cổ điển ──► confidence ≥ τ (0.7)? ──có──► kết quả
                                  │ không (hoặc không tìm thấy)
                                  ▼
          PageSegNet: ảnh → 256×256 → xác suất "là trang" cho từng điểm
                                  │
                                  ▼
          thêm ứng viên từ mask vào phân tích cạnh của lượt đầu (không detect lại từ đầu):
            contour lớn nhất của mask → bao lồi → tứ giác → fit đường thẳng từng cạnh
            (tứ giác méo vì một góc bị che? → dùng hình chữ nhật nhỏ nhất bao vùng mask)
            → "hít" vào cạnh Canny thật gần nhất (bán kính 2 % cạnh dài ảnh làm việc)
          mọi ứng viên (cổ điển + từ mask) được chấm lại:
            0.3 × độ phủ cạnh + 0.2 × độ vuông góc + 0.5 × IoU(tứ giác, mask)
          confidence = điểm − 0.15 (đưa về cùng thang với lượt cổ điển)
                                  │
                                  ▼
                               kết quả  (usedPageMask = true)
```

Vì sao thiết kế như vậy:

- **Mask thay vì hộp bao (YOLO bbox/OBB)**: tài liệu chụp nghiêng là tứ giác bất kỳ, hộp bao không cho
  4 góc. Mask "amodal" (cả phần bị che vẫn tính là trang) cho phép dựng lại cạnh bị che.
- **Model không tự quyết góc**: mask 256×256 phóng lên ảnh 12 MP sai lệch vài chục pixel. Góc cuối cùng
  luôn được "hít" vào cạnh thật trong ảnh, nên độ chính xác vẫn của bộ cổ điển.
- **Chạy có điều kiện (cascade)**: confidence của bộ cổ điển phân biệt tốt kết quả đúng/sai
  (AUROC 0.994 trên SmartDoc `test`), nên phần lớn ảnh dễ không tốn thêm thời gian cho model.
- **Một thang confidence cho cả hai lượt**: điểm khi có mask cao hơn (tứ giác đúng một phần vẫn trùng mask
  nhiều), nên bị trừ 0.15 (chọn trên `dev`). Nhờ vậy `confidence ≥ 0.7` nghĩa là "nhiều khả năng đúng" dù
  model có chạy hay không, và app có thể dùng một ngưỡng duy nhất để quyết định khi nào nhờ người dùng chỉnh góc.
- **Không dùng Ultralytics/YOLO**: giấy phép AGPL-3.0 sẽ lan sang ứng dụng dùng thư viện. Model ở đây
  tự huấn luyện, mã và trọng số theo giấy phép của repo.

## 2. Cách dùng

### JavaScript (trình duyệt, Node.js)

```js
import { createDocScanner } from 'docscan';

const scanner = await createDocScanner();
let segmenter; // tải docscan-ml khi cần, không làm nặng lần tải đầu
async function getSegmenter() {
  if (!segmenter) {
    const { createPageSegmenter } = await import('docscan-ml');
    segmenter = await createPageSegmenter();
  }
  return segmenter;
}

const result = scanner.detect(imageData, { segmenter: await getSegmenter() });
// result.usedPageMask: model có tham gia hay không
const { image } = scanner.scan(imageData, { detect: { segmenter }, enhance: 'magic' });
```

- `segmenterThreshold` (mặc định `scanner.pageMaskThreshold` = 0.7): confidence dưới ngưỡng này thì chạy
  model. Đặt lớn hơn 1 để luôn chạy.
- `pageMask`: truyền thẳng một mask `{ width, height, data }` (8-bit, trang > 127) nếu bạn có model riêng.
- `createPageSegmenter({ model: { param, bin, inputSize } })`: nạp model của bạn (ví dụ bản fine-tune)
  thay cho model nhúng sẵn. `segmenter.modelInfo` cho biết model đang dùng (tên, số tham số, ngày xuất).
- Bundler (Vite, webpack): `docscan-ml.wasm` được tìm cạnh file `.mjs`; nếu cần, truyền `locateFile` hoặc
  `wasmBinary` như với `docscan`.
- Mỗi Web Worker tạo `PageSegmenter` riêng của nó (như `DocScanner`).

### Native (thử nghiệm, đo đạc)

```bash
npm run ncnn:native                      # một lần: build ncnn → third_party/ncnn/native
cmake --preset native-release && cmake --build --preset native-release

build/native-release/apps/cli/docscan-cli photo.jpg out.png --model models/pageseg --mask-out mask.png
build/native-release/apps/bench/docscan-bench data/smartdoc15-ch1/manifest.csv run.csv \
    --split test --model models/pageseg            # thêm --mask-threshold 2 để luôn chạy model
```

API C++: `docscan::PageSegmenter` (`segmenter/include/docscan/segmenter.hpp`, không ném exception) và
`docscan::detectDocumentCascade` (`cascade.hpp`).

## 3. Model và runtime

**PageSegNet** (`ml/docscan_ml/model.py`): 202 457 tham số.

- Backbone MobileNetV3-Small (8 khối đầu, stride 16, khởi tạo từ ImageNet).
- Decoder kiểu LR-ASPP: nhánh ngữ cảnh toàn cục nhân với đặc trưng stride 16, cộng nhánh chi tiết
  stride 8, phóng lên 256×256.
- Đầu vào: cả bức ảnh được ép về 256×256 bằng trung bình vùng (không giữ tỉ lệ, không cắt). Model học
  trên ảnh bị ép như vậy, nên không cần padding.
- Bản xuất (`DeployablePageSegNet`) chứa luôn bước chuẩn hoá và sigmoid. `in0` là RGB 0..255,
  `out0` là xác suất.

**Xuất model**: PyTorch → [pnnx](https://github.com/pnnx/pnnx) → ncnn, trọng số fp16 (≈ 400 KB).
`export.py` chạy lại model bằng ncnn trên ảnh nhiễu và ảnh trơn, từ chối xuất nếu lệch so với PyTorch quá 0.02.
`pageseg.json` ghi số bước huấn luyện, chỉ số kiểm định, SHA-256 và tham số huấn luyện (đã bỏ đường dẫn máy).

**Runtime**: ncnn build từ mã nguồn bằng `scripts/build-ncnn.mjs` với đúng 20 layer model cần. Bản wasm
dùng SIMD128, một luồng, không stdio, không RTTI và exception. Model được nhúng vào `.wasm` bằng `#embed`, nên
không phải tải file riêng. Module ML là C thuần, không dùng Embind, và tách hẳn khỏi `docscan.wasm`.

Nếu đổi kiến trúc mạng và gặp lỗi `layer X not exists or registered`, thêm `X` vào `LAYERS` trong
`scripts/build-ncnn.mjs` rồi chạy `npm run ncnn:wasm -- --clean`.

### Tốc độ

Thời gian `segment()` gần như không phụ thuộc nội dung ảnh, chủ yếu là bước thu nhỏ và mạng 256×256.
Đo trên máy dev, Node 24, wasm một luồng, 10 lần lặp:

| Ảnh vào | `segment()` |
| --- | --- |
| 640×480 | 22 ms |
| 1920×1080 | 26 ms |
| 4032×3024 (12 MP) | 60 ms |

Khởi tạo (`createPageSegmenter`, biên dịch wasm + nạp model) mất khoảng 36 ms. Trên điện thoại tầm trung
chưa đo; ước lượng chậm hơn 2–4 lần. Nên đưa xuống còn khoảng 1–2 MP trước khi gọi `detect`, như với bộ cổ điển.

## 4. Build và test

```bash
npm run ncnn:wasm        # một lần (vài phút): ncnn cho wasm → third_party/ncnn/wasm
npm run build:ml         # packages/docscan-ml/dist: docscan-ml.mjs + .wasm (nhúng models/pageseg) + TypeScript
npm run test:ml          # test API, gồm cả tích hợp với docscan (cần `npm run build` trước)

npm run ncnn:native      # tuỳ chọn: segmenter trong docscan-cli/bench và test C++ (tests/cpp/test_segmenter.cpp)
```

Phiên bản của `docscan-ml` luôn bằng phiên bản của `docscan`: `npm version` đồng bộ
`packages/docscan-ml/package.json` (`scripts/release/sync-versions.mjs`). Mỗi bản phát hành có cả hai tarball.
Xem [RELEASING.md](RELEASING.md).

## 5. Huấn luyện

Cài đặt: [ml/README.md](../ml/README.md). Các lệnh dưới đây chạy trong `ml/` với môi trường ảo đã kích hoạt.

### 5.1 Model gốc: chỉ dữ liệu tổng hợp

Không cần ảnh có nhãn. `synth.py` sinh mỗi mẫu bằng cách:

1. **Tạo tài liệu** với một trong sáu kiểu: trang A4/Letter, tạp chí, thẻ (ID-1), hoá đơn dài, giấy note.
   Mỗi kiểu có chữ, bảng, ảnh, viền và màu giấy riêng. Nếu có `--pages`, dùng ảnh scan thật.
2. **Dán lên ảnh nền**: ảnh COCO, hoặc vân bề mặt sinh thủ tục như gỗ, vải, đá, bàn trơn. Tài liệu được
   biến đổi phối cảnh ngẫu nhiên, có lúc tràn ra ngoài khung.
3. **Thêm cản trở**: đồ vật bừa bộn xung quanh (tờ giấy khác, bút, điện thoại), vật che lên mép như dây
   cáp, ngón tay, bút.
4. **Làm xấu ảnh như camera thật**: bóng đổ, vệt chói, độ sáng/màu, nhoè chuyển động/mất nét, nhiễu, nén JPEG.

Mask đích là *amodal*: phần trang bị che vẫn là trang. Nhờ vậy model học "nối" cạnh bị che.

```bash
python -m docscan_ml.prepare backgrounds   # COCO val2017 (5 000 ảnh, ~800 MB) → data/backgrounds/coco-val2017
python -m docscan_ml.train --backgrounds ../data/backgrounds/coco-val2017 \
    --val ../data/smartdoc15-ch1/manifest.csv --val-split dev --out runs/base
python -m docscan_ml.export runs/base/best.pt --out ../models/pageseg --notes "synthetic only, 20k steps"
```

Mặc định: 20 000 bước, batch 64, AdamW lr 2e-3 (cosine, warmup 500), BCE + Dice, bf16 trên GPU.
Mỗi 1 000 bước, model được chấm IoU mask trên 502 ảnh thật (SmartDoc `dev`, mỗi 10 frame lấy 1).
`best.pt` là checkpoint có IoU thật cao nhất.

**Quy tắc dữ liệu kiểm định**: SmartDoc chỉ dùng để *đánh giá*. Phần `dev` dùng để chọn checkpoint và chỉnh τ;
số liệu báo cáo lấy trên `test`. Không bao giờ huấn luyện trên SmartDoc: `dev` chứa đủ 5 nền và 6 loại tài liệu
của bộ này, nên huấn luyện trên đó sẽ làm số liệu `test` đẹp giả tạo.

### 5.2 Fine-tune với ảnh thật

Fine-tune luôn *trộn* ảnh thật với dữ liệu tổng hợp, để model không quên các tình huống khó mà ảnh thật ít có:

```bash
python -m docscan_ml.train --init runs/base/best.pt --steps 6000 --lr 5e-4 \
    --backgrounds ../data/backgrounds/coco-val2017 \
    --real ../data/midv500/manifest.csv:0.3 --real ../data/myapp/manifest-masks.csv:0.3 \
    --val ../data/smartdoc15-ch1/manifest.csv --out runs/finetune
```

- `--real MANIFEST:WEIGHT` (lặp lại được): tỉ lệ mẫu lấy từ nguồn đó. Phần còn lại là dữ liệu tổng hợp
  (`--synth-weight`, mặc định 1, tính tương đối). Chỉ các dòng có `split = train` được dùng.
- Ảnh thật được tăng cường: cắt phóng to (trang có thể tràn khung), xoay 90°, lật, rồi ánh sáng và camera
  như dữ liệu tổng hợp.
- Nếu bạn có ảnh từ chính ứng dụng của mình, hãy tách riêng một phần làm `--val` (`split = val`). Đó là
  thước đo đáng tin nhất cho người dùng của bạn.

Hai định dạng manifest (CSV, đường dẫn tương đối so với file manifest; `prepare.py` tạo sẵn):

| Loại | Cột | Dùng cho |
| --- | --- | --- |
| Góc (quad) | `image,group,category,split,ref_w,ref_h,tl_x,tl_y,tr_x,tr_y,br_x,br_y,bl_x,bl_y` | MIDV, ảnh tự gán 4 góc; cùng định dạng với `docscan-bench`, nên chấm điểm được luôn |
| Mask | `image,mask,group,split` (mask 8-bit, trang > 127) | Bộ dữ liệu có sẵn mask, trang cong/gập |

`group` là đơn vị chia train/val, ví dụ một video hay một tài liệu: các frame liền nhau gần như trùng
nhau, nên không bao giờ được nằm ở hai phía.

```bash
python -m docscan_ml.prepare midv500 --root /data/midv500            # → data/midv500/manifest.csv
python -m docscan_ml.prepare masks --images /data/x/img --masks /data/x/mask --out ../data/x/manifest-masks.csv
```

### 5.3 Gán nhãn ảnh của riêng bạn

200–500 ảnh chụp trong điều kiện thật của ứng dụng thường giúp nhiều hơn hàng chục nghìn ảnh từ bộ
dữ liệu khác. Gán 4 góc cho mỗi ảnh (CVAT, Label Studio: polygon 4 điểm), hoặc vẽ mask nếu trang
cong/gập. Ghi vào một trong hai manifest ở trên. Mẹo để nhanh hơn: chạy `docscan-bench` để lấy góc dự
đoán làm nhãn nháp, rồi chỉ sửa các ảnh sai.

## 6. Bộ dữ liệu gợi ý cho fine-tune

Đã kiểm tra nguồn tại thời điểm viết (12/2026). Giấy phép có thể thay đổi: **đọc điều khoản tại trang tải
trước khi dùng**, nhất là khi sản phẩm có mục đích thương mại. "Chưa rõ" nghĩa là trang chính thức không
ghi rõ giấy phép; hãy coi như chỉ dùng cho nghiên cứu cho tới khi hỏi được tác giả.

| Bộ dữ liệu | Nội dung | Nhãn | Giấy phép | Dùng thế nào |
| --- | --- | --- | --- | --- |
| [MIDV-500](https://arxiv.org/abs/1807.05786) + MIDV-2019 | 50 loại giấy tờ tuỳ thân, 500 + 200 video quay bằng điện thoại (MIDV-2019 thêm ảnh thiếu sáng, méo phối cảnh mạnh) | 4 góc mỗi frame (`ground_truth/<clip>/*.json`, khoá `quad`) | Ảnh gốc của giấy tờ lấy từ Wikimedia Commons (public domain hoặc giấy phép tự do, cần ghi nguồn); bản thân bộ dữ liệu không ghi giấy phép | Có converter: `prepare.py midv500`. Tốt cho thẻ, frame tràn khung, nền đa dạng. Tải qua FTP của Smart Engines (danh sách link trong gói PyPI [`midv500`](https://pypi.org/project/midv500/)) |
| [MIDV-2020](https://l3i-share.univ-lr.fr/MIDV2020/midv2020.html) | 1 000 giấy tờ giả lập: 1 000 video, 1 000 ảnh chụp, 2 000 ảnh scan (124 GB) | Đa giác tài liệu và các trường thông tin (theo một bản sao của bên thứ ba: định dạng VGG Image Annotator) | Phải điền form và chấp nhận licence của bộ dữ liệu trước khi tải; bắt buộc trích dẫn | Cần viết converter sang manifest góc. Ảnh chụp (`photo`) phù hợp hơn video vì đa dạng hơn |
| [RWMD-Extended](https://ieee-dataport.org/keywords/document-analysis) (IEEE DataPort) | 2 526 ảnh chụp bằng điện thoại, 11 loại tài liệu; có ảnh tương phản thấp, ánh sáng phức tạp, nền bừa, vật che, phối cảnh mạnh | Mask từng tài liệu + 4 góc + loại (`img/`, `mask/`, `label_points_resize.json`) | Chưa rõ (xem trang DataPort) | Sát nhất với điểm yếu hiện tại (nền 4–5 của SmartDoc). Có mask nên dùng thẳng `prepare.py masks` |
| [Document Corner Localization](https://data.mendeley.com/datasets/x3nm4cxr83) (Mendeley Data) | 1 111 ảnh tài liệu chụp bằng điện thoại, nhiều tình huống | 4 góc | Chưa rõ (xem mục *Licence* trên trang) | Nhỏ, hợp làm tập kiểm định thứ hai ngoài SmartDoc |
| [UVDoc](https://github.com/tanguymagne/UVDoc-Dataset) | Ảnh tài liệu thật bị gập, cong | Lưới UV, suy ra được mask trang | Mã nguồn MIT; dữ liệu chưa rõ; ảnh nền lấy từ DTD | Dạy model trang cong/gập; cần script nhỏ suy mask từ lưới UV |
| [Doc3D](https://www3.cs.stonybrook.edu/~cvl/projects/dewarpnet/storage/paper.pdf) (DewarpNet) | ~100 000 ảnh tổng hợp chân thực của tài liệu cong | Có mask, toạ độ 3D, lưới UV | Chưa rõ | Như UVDoc nhưng lớn hơn nhiều; nên lấy một phần nhỏ |
| [DocLayNet](https://huggingface.co/datasets/ds4sd/DocLayNet) | 80 000 trang tài liệu (báo cáo, hướng dẫn, pháp lý...) | Bố cục (không dùng tới) | CDLA-Permissive-1.0 | Không phải ảnh chụp: dùng làm *nội dung trang* cho bộ sinh (`--pages`), thay cho trang vẽ thủ tục |
| [COCO val2017](https://cocodataset.org) | 5 000 ảnh đời thường | (không dùng nhãn) | Ảnh từ Flickr theo nhiều giấy phép Creative Commons khác nhau | Ảnh nền của bộ sinh (đang dùng). Nếu cần sạch giấy phép cho thương mại, thay bằng ảnh nền tự chụp |
| [SmartDoc 2015 Ch.1](https://github.com/jchazalon/smartdoc15-ch1-dataset) | 150 video: 30 tài liệu (6 loại) trên 5 nền | 4 góc mỗi frame | Xem repo | **Chỉ để đánh giá**: `dev` chọn model và chỉnh τ, `test` để báo cáo. Không huấn luyện trên bộ này |

Không nên dùng:

- **BID** (giấy tờ tuỳ thân Brazil, 28 800 ảnh tổng hợp): tài liệu đã được cắt sẵn, không có bối cảnh
  để học định vị trang.
- **DocXPand-25k**: tài liệu thẳng và chiếm toàn bộ khung hình; giấy phép CC BY-NC-SA 4.0 (phi thương mại).
- **Model hoặc trọng số của Ultralytics/YOLO**: AGPL-3.0.

Thứ tự gợi ý:

1. Ảnh của chính ứng dụng (mục 5.3).
2. RWMD-Extended, vì sát nhất với lỗi còn lại.
3. MIDV-500/2019, nếu ứng dụng quét thẻ.
4. UVDoc hoặc Doc3D, nếu người dùng hay chụp trang sách cong.

Mỗi lần thêm dữ liệu, so sánh với model trước trên SmartDoc `test` bằng `docscan-bench --model` và
`npm run eval:report -- --baseline` (quy trình ở [EVALUATION.md](EVALUATION.md)).

## 7. Kết quả

Đo bằng `docscan-bench` trên ICDAR 2015 SmartDoc Challenge 1, theo đúng giao thức Jaccard index (JI)
của cuộc thi, native, OpenCV 4.13; thời gian đo với một luồng. Model: `models/pageseg`, 12 000 bước chỉ trên
dữ liệu tổng hợp.
Phần `dev` (mỗi 5 frame lấy 1) dùng để chọn checkpoint, τ và độ lệch confidence. Phần `test`
(19 870 frame, chưa từng dùng để chọn bất cứ thứ gì) dùng để báo cáo. Ngoặc vuông là khoảng tin cậy
95 % bootstrap theo video.

**Chọn τ trên `dev`** (v1.0.2, 1 004 frame; bộ cổ điển: JI 0.864):

| τ | Mean JI | Model chạy trên |
| --- | --- | --- |
| 0.6 | 0.918 | 14 % |
| **0.7** | **0.929** | **26 %** |
| 0.75 | 0.933 | 45 % |
| luôn chạy | 0.938 | 100 % |

**Kết quả trên `test`** (v1.0.3):

| | Cổ điển | Cascade τ = 0.7 | Luôn chạy model |
| --- | --- | --- | --- |
| Mean JI | 0.882 [0.849, 0.910] | **0.944** [0.925, 0.960] | 0.944 [0.924, 0.959] |
| Frame có JI ≥ 0.95 | 78.6 % | 88.6 % | 88.7 % |
| Nền 1 / 2 / 3 | 0.989 / 0.978 / 0.991 | 0.989 / 0.985 / 0.991 | 0.987 / 0.983 / 0.989 |
| Nền 4 (giấy trắng trên bàn sáng) | 0.767 | **0.971** | 0.974 |
| Nền 5 (bàn bừa bộn, vật che) | 0.332 | 0.590 | 0.592 |
| AUROC của confidence | 0.994 | 0.985 | 0.993 |
| Model chạy trên | 0 % | 25.6 % | 100 % |
| Thời gian detect p50 / p95 (native, một luồng) | 8.8 / 13.3 ms | 9.4 / 20.8 ms | 15.7 / 21.9 ms |

So ghép cặp với bộ cổ điển (v1.0.2): cascade ΔJI = +0.063 [0.046, 0.083], cải thiện có ý nghĩa. Thời gian đã
gồm phân đoạn. Cascade gần như không đổi p50 so với bộ cổ điển, vì 3/4 số ảnh không chạy model. Từ v1.0.3, lượt
có mask dùng lại phân tích cạnh của lượt đầu, nên ảnh khó chỉ tốn thêm model và bước chấm điểm mask: ở nền 5
(model chạy trên 99 % frame) cascade mất 19.5 ms, bằng chế độ luôn chạy model (19.2 ms); v1.0.2 mất 35.2 ms.
Thời gian đo trên 1/4 số frame của `test`, hai phiên bản chạy xen kẽ. Kết quả của v1.0.2 và nhật ký thí
nghiệm: [EVALUATION.md](EVALUATION.md).

Nhận xét:

- **Nền 4** gần như được giải quyết (0.77 → 0.97): model phân biệt được tờ giấy với mặt bàn sáng, điều mà
  cạnh Canny không làm được.
- **Nền 5** tiến bộ (0.33 → 0.59) nhưng vẫn là điểm yếu. Ở các frame còn sai, mask hoặc trống (giấy trắng
  trên bàn hồng nhạt, ảnh nhoè chuyển động), hoặc bị dây cáp và bút cắt mất một phần. Khi đó confidence
  thấp (≈ 0.2), nên app biết cần nhờ người dùng chỉnh góc. Hướng sửa: fine-tune bằng ảnh thật (mục 6).
- **Luôn chạy model** không còn chính xác hơn cascade (khác biệt không có ý nghĩa thống kê). Ở v1.0.2 nó hơn
  +0.009 JI, nhưng phần đó đến từ bước hít góc vào cạnh mảnh của lượt có mask chứ không phải từ model; từ
  v1.0.3 bộ cổ điển cũng hít cạnh. Không cần đặt `segmenterThreshold: 2` để lấy độ chính xác.
- IoU mask trên ảnh thật (SmartDoc `dev`) của checkpoint đã chọn: 0.924; ảnh tổng hợp: 0.940. Từ bước
  12 000, IoU trên ảnh tổng hợp vẫn tăng còn trên ảnh thật thì không. Đây là khoảng cách giữa ảnh tổng hợp
  và ảnh thật, phần mà fine-tune với ảnh thật nhắm vào.

## 8. Giới hạn và hướng tiếp

- Model chỉ tìm *một* trang, là vùng lớn nhất trong mask. Ảnh có nhiều tài liệu cần thêm bước tách
  thành phần liên thông.
- Đầu vào 256×256: tài liệu nhỏ hơn khoảng 5 % khung hình gần như biến mất sau khi thu nhỏ.
- Trang cong/gập: mask đúng, nhưng 4 góc vẫn là tứ giác phẳng. Muốn nắn phẳng thật cần một model khác,
  như UVDoc.
- Lượng tử hoá int8 (ncnn hỗ trợ) giảm model còn khoảng 200 KB; hiện tắt để giữ runtime nhỏ và độ chính xác.
