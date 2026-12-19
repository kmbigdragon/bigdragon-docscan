# Quét trang cong (từ v1.1.0)

Trang của một quyển sách có gáy, hay một tờ giấy bị uốn, không phải là hình phẳng. Nắn phối cảnh
(homography) chỉ đúng với mặt phẳng, nên mép trên, mép dưới và các dòng chữ vẫn cong sau khi cắt, và chữ gần gáy bị
ép hẹp lại. Từ v1.1.0, docscan lần theo mép giấy cong rồi trải phẳng trang theo một mô hình mặt trụ.

Cách làm là hình học cổ điển: không cần huấn luyện, không cần GPU, nằm trong cùng file wasm.

## 1. Dùng

```js
// Gộp: chỉ trải phẳng khi mép giấy cong rõ, trang phẳng vẫn dùng homography như trước.
const { image, dewarped, outline } = scanner.scan(photo, { dewarp: 'auto', enhance: 'magic' });

// Từng bước: vẽ đường viền cong cho người dùng xem, rồi mới cắt.
const { corners } = scanner.detect(photo);
const traced = scanner.traceOutline(photo, corners);   // { corners, sides, bend, curved, support }
const page = traced.curved ? scanner.dewarp(photo, traced) : scanner.warp(photo, corners);

// Người dùng đã kéo góc: giữ nguyên góc, chỉ lần lại các cạnh ở giữa.
const edited = scanner.traceOutline(photo, userCorners, { fixedCorners: true });
```

- `dewarp` của `scan` là `'off'` (mặc định, giống v1.0.x), `'auto'` hoặc `'always'`.
- `traceOutline` có thể **dời góc** về chỗ các mép thật sự gặp nhau, và **mở rộng từ một trang ra cả hai trang** của
  quyển sách đang mở nếu bộ phát hiện chỉ nhận được một trang.
- Hãy giữ lại kết quả của lần lần viền đầu tiên. Lần lại với `fixedCorners` trên chính các góc đó cho kết quả kém
  hơn một chút (Book3D dev: sai số 5.5 % thay vì 5.0 % chiều cao trang), vì bước sửa góc và bước bỏ qua tập giấy bên
  dưới bị tắt. Chỉ nên dùng `fixedCorners` cho góc do người dùng đặt.
- CLI: `docscan-cli sach.jpg trang.png --dewarp auto --debug vien.jpg`.

## 2. Thuật toán

### 2.1. Lần theo mép giấy (`core/src/dewarp_trace.cpp`)

1. Dùng 4 góc đã phát hiện để nắn vùng quanh trang về khung chuẩn (trang cao 480 px, lề 18 %). Trong khung này mỗi mép
   là một đường gần nằm ngang (sau khi xoay), nên mô tả được bằng hàm "độ lệch theo cột".
2. Xoá chữ bằng phép đóng hình thái, rồi học hai histogram màu 16³ ô (giấy ở giữa, nền ở lề). Tỉ số log-likelihood cho biết
   mỗi điểm giống giấy hay giống nền; phần ngoài ảnh tính là nền.
3. Với từng mép, quy hoạch động tìm đường cắt tốt nhất: bên trong giống giấy, bên ngoài giống nền, đi qua chỗ có
   biên mạnh, bước nhảy bị phạt theo bình phương.
4. Góc mới là giao điểm của hai đoạn cuối mép kề nhau. Lặp 3 lần: nắn lại → lần lại → góc tốt hơn.
5. Nếu trang cong, thêm một lượt tìm **mép trong cùng**, vì ở quyển sách dày, mép các tờ bên dưới tạo thành nhiều biên
   song song và biên ngoài cùng không phải mép của trang đang đọc.
6. **Nghi ngờ thì không nắn cong.** Mỗi mép phải bám biên ảnh đủ rõ (≥ 0.5) và không được ngoằn ngoèo (tổng góc quay
   ≤ 3.5 rad). Nếu không đạt, viền trở lại 4 đoạn thẳng và `bend = 0`.

`bend` là độ phồng của mép cong nhất so với dây cung (chia cho độ dài dây cung). `curved` là `bend ≥ 0.015`.

### 2.2. Mô hình mặt trụ (`core/src/dewarp.cpp`)

Giấy uốn mà không bị kéo giãn. Với sách mở, nó chỉ uốn theo một phương (vuông góc với gáy), tức là một **mặt trụ tổng
quát**: mỗi điểm cách mép trái một cung dài *s* nằm ở

```
x(s) = ∫ cos φ(u) du,   z(s) = ∫ sin φ(u) du        (φ: góc tiếp tuyến, 33 nút)
```

Dùng *s* làm toạ độ nên độ dài trên giấy được giữ đúng theo định nghĩa: chia đều *s* ở ảnh ra là chia đều trên giấy,
và chữ bị ép gần gáy được giãn lại. Mặt trụ được chiếu bằng camera lỗ kim (tiêu cự giả định 0.9 × cạnh dài ảnh). Tham số gồm
tư thế camera (6), chiều cao trang và 33 góc φ, tìm bằng Levenberg–Marquardt để bốn mép chiếu ra trùng với bốn mép
đã lần được (sai số Huber, có phạt độ trơn của φ). Khởi tạo từ tư thế phẳng, thử cả hai hướng uốn và giữ
hướng khớp hơn. Cuối cùng, phần sai lệch còn lại ở mép được nội suy vào trong theo kiểu Coons, để mép ảnh ra
trùng mép giấy kể cả khi giấy không phải mặt trụ hoàn hảo.

`SurfaceModel::Coons` (chỉ có trong C++) bỏ mô hình 3D và chỉ nội suy bốn mép; nó có mặt để so sánh.

### 2.3. Lấy mẫu lại

Ánh xạ tính trên lưới 65 × 65, nội suy song tuyến tính và `remap` theo dải ngang để tốn ít bộ nhớ.

## 3. Đánh giá

### 3.1. Dữ liệu và giao thức

| Bộ | Nội dung | Vai trò |
| --- | --- | --- |
| Book3D (lấy 120 ảnh) | Sách mở tổng hợp, có ánh xạ thật từng điểm | dev: chọn tham số, đo sai số hình học |
| UVDoc (lấy 100 ảnh) | Giấy gấp, nhàu | dev: kiểm tra phạm vi áp dụng |
| SmartDoc `dev` (201 frame) | Tờ giấy phẳng | dev: báo động giả |
| **Book100** | 100 ảnh chụp thật sách mở + bản scan | 20 ảnh dev (id 1, 6, 11, …), **80 ảnh test** |
| **WarpDoc** | 1 020 ảnh chụp thật, 6 nhóm × 170 | test |
| **UVDoc benchmark** | 50 ảnh | test |
| **SmartDoc `test`** (994 frame, cách đều 20) | Tờ giấy phẳng | test: báo động giả |

Tham số được chốt trên dev, sau đó mỗi tập test chỉ chạy một lần. Không có tập nào được dùng để huấn luyện. Book3D và
Book100 chỉ cho phép dùng cho nghiên cứu phi thương mại, nên dữ liệu không nằm trong repo.

Chỉ số: **MS-SSIM** (cao hơn là tốt), **LD** và **AD** (SIFT flow, thấp hơn là tốt) theo mã đánh giá của DocUNet/DewarpNet/UVDoc,
chuyển từ MATLAB sang Python (`scripts/eval/dewarp/metrics.py`). Kiểm tra bản chuyển: chấm lại kết quả mà tác giả UVDoc công bố
được MS-SSIM 0.790 / AD 0.116 (công bố: 0.785 / 0.119). **CER** và **tỉ lệ từ đọc được** đo bằng tesseract so với
chính tesseract trên bản scan. Trong ngoặc vuông là khoảng tin cậy 95 % bootstrap theo ảnh.

### 3.2. Kết quả

**Book3D (dev), sai số hình học trung bình, % chiều cao trang** (120 ảnh, tự phát hiện; cột cuối: cho trước mép thật, 97 ảnh):

| | Ngang | Dọc | Tổng | Tổng, mép thật |
| --- | --- | --- | --- | --- |
| Homography, góc phát hiện (v1.0.3) | 7.76 | 4.00 | 9.52 | – |
| Homography, góc đã tinh chỉnh | 4.78 | 2.57 | 5.97 | – |
| Coons | 4.86 | **1.48** | 5.44 | 5.00 |
| **Mặt trụ** | **4.38** | 1.61 | **5.03** | **1.30** |

**Book100 (sách chụp thật).** `auto` là điều `scan({ dewarp: 'auto' })` làm:

| | MS-SSIM ↑ | LD ↓ | AD ↓ | CER ↓ | Từ đọc đúng ↑ |
| --- | --- | --- | --- | --- | --- |
| *80 ảnh test* (OCR: 45 trang tiếng Anh) | | | | | |
| Homography (v1.0.3) | 0.451 | 17.63 | 0.634 | 0.541 | 0.516 |
| Homography, góc đã tinh chỉnh | 0.473 | 15.24 | 0.608 | 0.554 | 0.523 |
| Coons | **0.553** | **13.46** | **0.516** | 0.511 | 0.558 |
| Mặt trụ | 0.537 | 15.05 | 0.574 | **0.478** | **0.572** |
| **auto** | 0.536 | 15.07 | 0.575 | 0.484 | 0.570 |
| *auto − homography* | +0.085 [0.063, 0.108] | −2.57 [−4.24, −1.08] | −0.059 [−0.107, −0.014] | −0.056 [−0.113, +0.002] | +0.053 [0.003, 0.107] |
| *auto − homography góc tinh chỉnh* | +0.063 [0.047, 0.078] | −0.17 [−0.98, +0.60] | −0.033 [−0.058, −0.009] | −0.070 [−0.118, −0.022] | +0.047 [0.016, 0.077] |
| *Cả 100 ảnh* (OCR: 57 trang) | | | | | |
| Homography (v1.0.3) | 0.443 | 18.05 | 0.687 | 0.560 | 0.501 |
| **auto** | 0.530 | 15.28 | 0.612 | 0.492 | 0.579 |

- Trang được xác định là cong ở 63/100 ảnh. Trong phần còn lại, 28 ảnh không lần được mép đủ tin cậy, 8 ảnh có độ cong dưới ngưỡng và
  1 ảnh không tìm thấy trang.
- Mức giảm LD chủ yếu đến từ việc sửa góc và tìm đủ hai trang. Phần do nắn cong là MS-SSIM, CER và tỉ lệ từ đọc đúng. Dòng "góc đã tinh chỉnh"
  là phép đối chứng đo thêm sau khi đã có kết quả chính.
- **Coons hay mặt trụ?** Trên ảnh thật, Coons tốt hơn ở MS-SSIM/LD/AD, mặt trụ tốt hơn ở CER; khi biết đúng mép, mặt trụ chính
  xác hơn hẳn. Mặt trụ được chọn làm mặc định trước khi chạy tập test và không đổi theo kết quả test.
- Số đã công bố trên cả 100 ảnh (MS-SSIM / LD / AD, trích từ bài BookNet): ảnh gốc 0.28 / 39.63 / 0.96; DewarpNet 0.41 / 19.98 /
  0.62; DocTr 0.47 / 18.10 / 0.59; UVDoc 0.47 / 16.20 / 0.55; PaperEdge 0.46 / 14.95 / 0.56; DocRes 0.48 / 16.97 / 0.56; BookNet
  0.48 / **12.42** / **0.53**. docscan cùng tầm với các mạng này, nhưng so sánh chỉ để tham khảo: mã đánh giá là bản chuyển sang
  Python và 20 trong 100 ảnh đã được dùng làm dev. CER không so được vì khác bộ OCR.

**WarpDoc, nhóm `curved`** (170 ảnh chụp thật giấy cong, test):

| | MS-SSIM ↑ | LD ↓ | AD ↓ |
| --- | --- | --- | --- |
| Homography (v1.0.3) | 0.343 | 26.58 | 1.019 |
| Coons | 0.365 | **25.66** | 1.019 |
| Mặt trụ | **0.367** | 25.78 | **0.983** |
| **auto** | 0.365 | 25.95 | 0.999 |
| *auto − homography* | +0.022 [0.015, 0.030] | −0.64 [−1.98, +0.71] | −0.021 [−0.081, +0.038] |

Cải thiện ở đây nhỏ: chỉ MS-SSIM tăng có ý nghĩa. 80 trong 170 ảnh không được coi là cong và vẫn dùng homography.

**Các nhóm khác của WarpDoc (mỗi nhóm 170 ảnh) và UVDoc benchmark (50 ảnh)**, test, homography → auto. In đậm: khác biệt có ý nghĩa (khoảng
tin cậy 95 % của hiệu theo cặp không chứa 0):

| Nhóm | Coi là cong | MS-SSIM ↑ | LD ↓ | AD ↓ |
| --- | --- | --- | --- | --- |
| fold (gấp nếp) | 115 | **0.341 → 0.368** | 26.92 → 25.52 | 1.063 → 1.047 |
| random (nhàu) | 99 | **0.304 → 0.331** | 28.78 → 28.09 | 1.135 → 1.149 |
| perspective | 79 | 0.393 → 0.400 | 21.35 → 21.92 | 0.680 → 0.724 |
| rotate | 59 | 0.410 → 0.412 | **19.63 → 21.11 (kém hơn)** | **0.491 → 0.542 (kém hơn)** |
| incomplete (gập góc) | 112 | **0.349 → 0.359** | **26.21 → 30.00 (kém hơn)** | **0.925 → 1.101 (kém hơn)** |
| UVDoc | 11 | 0.436 → 0.439 | 18.92 → 18.61 | 0.598 → 0.566 |

`auto` **làm kém đi** ở hai nhóm. Với góc giấy bị gập, viền đi theo nếp gập xiên và mô hình hiểu chỗ gãy đó là giấy cong, nên kéo méo phần chữ
vốn đang thẳng. Với nền cùng màu giấy, bước mở rộng vùng giấy có thể lan sang nền. Viền sai vẫn bám biên ảnh rõ nên `support` không báo.
Thuật toán không được sửa theo các lỗi này, vì đây là tập test; sửa cần một tập dev mới có trang gập góc. Trên UVDoc, kết quả
thấp hơn nhiều so với mạng UVDoc (công bố: MS-SSIM 0.785, AD 0.119).

**Trang phẳng** (SmartDoc `test`, 994 frame): 9 frame (0.9 %) bị coi nhầm là cong, 7 trong số đó ở nền 5, nơi bước phát hiện phần lớn
đã sai sẵn. Các frame khác cho ảnh giống hệt `dewarp: 'off'`. Nếu luôn ép dùng mặt trụ, sai số trung vị là 0.60 % thay vì 0.38 %.

**Thời gian** (trung vị / p95, ms; 40 ảnh đầu của Book100, một luồng, i7-11800H, ảnh ra tối đa 2000 px). Native nhận ảnh gốc và có
docscan-ml; wasm (Node 24) nhận ảnh đã thu về 2000 px, chỉ dùng bộ cổ điển:

| | detect | traceOutline | warp | dewarp |
| --- | --- | --- | --- | --- |
| Native | 26 / 39 | 139 / 270 | 10 / 13 | 35 / 43 |
| wasm | 49 / 61 | 236 / 483 | 40 / 58 | 51 / 69 |

File wasm nén gzip tăng từ 693 KB (v1.0.3) lên 740 KB.

### 3.3. Đã thử và bỏ

Nắn thêm theo **dòng chữ** (gom dòng, uốn lưới cho từng dòng thẳng) đã được cài và đo trên dev: Book100 đọc được
59.6 % từ thay vì 62.0 %, LD 17.1 thay vì 16.8. Nó không giúp gì khi mép đã lần đúng và làm hỏng hình vẽ, công thức, nên đã bị xoá.

### 3.4. Chạy lại

```bash
# SIFT flow của Ce Liu: tải và giải nén từ https://people.csail.mit.edu/celiu/SIFTflow/
python scripts/eval/dewarp/build_siftflow.py <thư mục SIFTflow>

# list.tsv: mỗi dòng "id<TAB>đường dẫn ảnh"
build/native-release/apps/bench/docscan-dewarp-bench list.tsv run --model models/pageseg --max-size 3600
OPENBLAS_NUM_THREADS=1 python scripts/eval/dewarp/evaluate.py run data/book100/scan --ocr eng
```

## 4. Hạn chế

- **Góc giấy bị gập** bị hiểu nhầm là mép cong, và trang ra méo hơn so với homography. Với trang như vậy hãy dùng `dewarp: 'off'`.
- **Chỉ uốn theo một phương.** Giấy nhàu, gấp hoặc cong hai chiều nằm ngoài mô hình mặt trụ.
- **Phụ thuộc mép giấy.** Nếu mép bị che, cùng màu nền, hoặc một trang chìm trong bóng tối, docscan không lần được viền và quay
  về homography. Người dùng có thể kéo 4 góc để lần lại.
- **Bộ phát hiện cổ điển hay bỏ lỡ trang cong mạnh** vì nó tìm tứ giác cạnh thẳng. Nên dùng kèm docscan-ml.
- **Chữ lọt vào khe gáy** không khôi phục được, vì ảnh không chụp thấy nó.
- Khi lần viền từ góc cố định, mép có thể bám vào tập giấy hoặc bìa bên dưới.

## Tài liệu tham khảo

- H. Cao, X. Ding, C. Liu, "A cylindrical surface model to rectify the bound document image", ICCV 2003, tr. 228–233.
- H. Cao, X. Ding, C. Liu, "Rectifying the bound document image captured by the camera: a model based approach", ICDAR 2003.
- K. Ma và cộng sự, "DocUNet: Document image unwarping via a stacked U-Net", CVPR 2018.
- F. Verhoeven, T. Magne, O. Sorkine-Hornung, "UVDoc: Neural grid-based document unwarping", SIGGRAPH Asia 2023, arXiv:2302.02887.
- C. Xue và cộng sự, "Fourier document restoration for robust document dewarping and recognition" (WarpDoc), CVPR 2022, arXiv:2203.09910.
- "BookNet" (Book3D, Book100), arXiv:2601.21938.
- C. Liu, J. Yuen, A. Torralba, "SIFT flow: Dense correspondence across scenes and its applications", TPAMI 2011.
