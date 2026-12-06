#pragma once

/// docscan-ml: the page segmentation model (PageSegNet, see ml/) run with ncnn.
///
/// This library depends on ncnn only (no OpenCV), so it can be compiled into its own small
/// WebAssembly module. It never throws: failures are reported through return values and error().
///
/// Model contract (written by ml/docscan_ml/export.py):
///   input  "in0":  3 x S x S float, RGB, 0..255 (normalisation is inside the network)
///   output "out0": 1 x S x S float, page probability in [0, 1]
/// The whole photo is squeezed to S x S (no letterbox), with area averaging.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace docscan
{

/// Default S of models exported by ml/docscan_ml/export.py.
inline constexpr int kSegmenterInputSize = 256;

/// Layout of the pixels given to PageSegmenter::segment (8 bits per channel).
enum class PixelFormat
{
    Gray,
    Bgr,
    Bgra,
    Rgb,
    Rgba,
};

/// Page probability map, row by row, 255 = page. It covers the whole input image: stretch it back
/// to the image size (DetectOptions::pageMask does that).
struct PageMask
{
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> data;
};

class PageSegmenter
{
public:
    PageSegmenter();
    ~PageSegmenter();
    PageSegmenter(PageSegmenter&&) noexcept;
    PageSegmenter& operator=(PageSegmenter&&) noexcept;
    PageSegmenter(const PageSegmenter&) = delete;
    PageSegmenter& operator=(const PageSegmenter&) = delete;

    /// Loads an ncnn model from memory: the .param text and the .bin weights (both are copied).
    bool load(const char* param, std::size_t paramSize, const std::uint8_t* bin, std::size_t binSize,
              int inputSize = kSegmenterInputSize);

    /// Loads <prefix>.param and <prefix>.bin, or <dir>/pageseg.ncnn.param and .bin when `path` is a
    /// directory. Native builds only.
    bool loadFiles(const std::string& path, int inputSize = kSegmenterInputSize);

    bool loaded() const;
    int inputSize() const;

    /// Segments an 8-bit image; `stride` is the byte distance between rows (0 = tightly packed).
    /// Not thread-safe: use one PageSegmenter per thread.
    bool segment(const std::uint8_t* pixels, int width, int height, std::size_t stride, PixelFormat format,
                 PageMask& mask);

    /// Why the last call failed.
    const std::string& error() const;

private:
    bool fail(std::string message);

    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace docscan
