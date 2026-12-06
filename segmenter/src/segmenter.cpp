#include "docscan/segmenter.hpp"

// ncnn (its CMake target puts include/ncnn on the include path)
#include "datareader.h"
#include "net.h"

#include <algorithm>
#include <cstring>

namespace docscan
{
namespace
{

constexpr const char* kInputBlob = "in0";
constexpr const char* kOutputBlob = "out0";

bool hasName(const std::vector<const char*>& names, const char* wanted)
{
    return std::any_of(names.begin(), names.end(), [&](const char* name) { return std::strcmp(name, wanted) == 0; });
}

struct ChannelOrder
{
    int channels;
    int red;
    int green;
    int blue;
};

ChannelOrder channelOrder(PixelFormat format)
{
    switch (format)
    {
    case PixelFormat::Gray:
        return {1, 0, 0, 0};
    case PixelFormat::Bgr:
        return {3, 2, 1, 0};
    case PixelFormat::Bgra:
        return {4, 2, 1, 0};
    case PixelFormat::Rgb:
        return {3, 0, 1, 2};
    case PixelFormat::Rgba:
    default:
        return {4, 0, 1, 2};
    }
}

// Source range [begin, end) of output cell `i` when `length` pixels are squeezed into `size`
// cells. Every cell gets at least one pixel, so small images are sampled rather than averaged.
void cellRange(int i, int size, int length, int& begin, int& end)
{
    begin = static_cast<int>(static_cast<long long>(i) * length / size);
    end = static_cast<int>(static_cast<long long>(i + 1) * length / size);
    end = std::max(end, std::min(begin + 1, length));
    begin = std::min(begin, length - 1);
}

// Squeezes the image to size x size RGB planes (float, 0..255) by averaging the source pixels of
// each cell: the same area interpolation the training data uses (cv::INTER_AREA).
void areaResize(const std::uint8_t* pixels, int width, int height, std::size_t stride, ChannelOrder order, int size,
                ncnn::Mat& planes)
{
    planes.create(size, size, 3);
    std::vector<int> xBegin(size), xEnd(size);
    for (int x = 0; x < size; ++x)
    {
        cellRange(x, size, width, xBegin[x], xEnd[x]);
    }
    // Per output row: sum the cell's source rows into one accumulator row, then sum the columns.
    std::vector<std::uint32_t> rowSum(static_cast<std::size_t>(width) * 3);
    float* red = planes.channel(0);
    float* green = planes.channel(1);
    float* blue = planes.channel(2);
    for (int y = 0; y < size; ++y)
    {
        int yBegin = 0;
        int yEnd = 0;
        cellRange(y, size, height, yBegin, yEnd);
        std::fill(rowSum.begin(), rowSum.end(), 0u);
        for (int sy = yBegin; sy < yEnd; ++sy)
        {
            const std::uint8_t* row = pixels + static_cast<std::size_t>(sy) * stride;
            std::uint32_t* sum = rowSum.data();
            for (int sx = 0; sx < width; ++sx, row += order.channels, sum += 3)
            {
                sum[0] += row[order.red];
                sum[1] += row[order.green];
                sum[2] += row[order.blue];
            }
        }
        const int rows = yEnd - yBegin;
        for (int x = 0; x < size; ++x)
        {
            std::uint32_t r = 0;
            std::uint32_t g = 0;
            std::uint32_t b = 0;
            for (int sx = xBegin[x]; sx < xEnd[x]; ++sx)
            {
                r += rowSum[sx * 3];
                g += rowSum[sx * 3 + 1];
                b += rowSum[sx * 3 + 2];
            }
            const float scale = 1.f / static_cast<float>(rows * (xEnd[x] - xBegin[x]));
            const int index = y * size + x;
            red[index] = static_cast<float>(r) * scale;
            green[index] = static_cast<float>(g) * scale;
            blue[index] = static_cast<float>(b) * scale;
        }
    }
}

} // namespace

struct PageSegmenter::Impl
{
    ncnn::Net net;
    std::string param;             // ncnn parses a NUL-terminated string
    std::vector<std::uint8_t> bin; // weights may be referenced in place: keep them alive
    int inputSize = 0;
    bool loaded = false;
    std::string error;
    ncnn::Mat input;

    bool fail(std::string message)
    {
        error = std::move(message);
        return false;
    }
};

PageSegmenter::PageSegmenter() : impl_(std::make_unique<Impl>())
{
}

PageSegmenter::~PageSegmenter() = default;
PageSegmenter::PageSegmenter(PageSegmenter&&) noexcept = default;
PageSegmenter& PageSegmenter::operator=(PageSegmenter&&) noexcept = default;

bool PageSegmenter::load(const char* param, std::size_t paramSize, const std::uint8_t* bin, std::size_t binSize,
                         int inputSize)
{
    Impl& m = *impl_;
    m.net.clear();
    m.loaded = false;
    if (param == nullptr || paramSize == 0 || bin == nullptr || binSize == 0)
    {
        return m.fail("model .param and .bin must not be empty");
    }
    if (inputSize < 32 || inputSize > 2048)
    {
        return m.fail("inputSize must be in [32, 2048]");
    }

    // One thread: the browser build is single-threaded, and native callers parallelise across
    // images (one PageSegmenter per thread).
    m.net.opt.num_threads = 1;
    m.net.opt.lightmode = true;
    m.net.opt.use_packing_layout = true;

    m.param.assign(param, paramSize);
    m.bin.assign(bin, bin + binSize);
    // From memory through a DataReader: Net::load_param_mem needs ncnn's stdio support, which the
    // WebAssembly build leaves out.
    const unsigned char* cursor = reinterpret_cast<const unsigned char*>(m.param.c_str());
    if (m.net.load_param(ncnn::DataReaderFromMemory(cursor)) != 0)
    {
        return m.fail("invalid model .param (not an ncnn model, or it uses a layer this build lacks)");
    }
    if (m.net.load_model(m.bin.data()) != binSize)
    {
        m.net.clear();
        return m.fail("model .bin does not match the .param");
    }
    if (!hasName(m.net.input_names(), kInputBlob) || !hasName(m.net.output_names(), kOutputBlob))
    {
        m.net.clear();
        return m.fail("the model must have an input 'in0' and an output 'out0' (ml/docscan_ml/export.py)");
    }
    m.inputSize = inputSize;
    m.loaded = true;
    m.error.clear();
    return true;
}

bool PageSegmenter::fail(std::string message)
{
    return impl_->fail(std::move(message));
}

bool PageSegmenter::loaded() const
{
    return impl_->loaded;
}

int PageSegmenter::inputSize() const
{
    return impl_->inputSize;
}

const std::string& PageSegmenter::error() const
{
    return impl_->error;
}

bool PageSegmenter::segment(const std::uint8_t* pixels, int width, int height, std::size_t stride,
                            PixelFormat format, PageMask& mask)
{
    Impl& m = *impl_;
    if (!m.loaded)
    {
        return m.fail("no model loaded");
    }
    if (pixels == nullptr || width < 1 || height < 1)
    {
        return m.fail("image is empty");
    }
    const ChannelOrder order = channelOrder(format);
    const std::size_t rowBytes = static_cast<std::size_t>(width) * order.channels;
    if (stride == 0)
    {
        stride = rowBytes;
    }
    if (stride < rowBytes)
    {
        return m.fail("stride is smaller than a row of pixels");
    }

    areaResize(pixels, width, height, stride, order, m.inputSize, m.input);

    ncnn::Extractor extractor = m.net.create_extractor();
    ncnn::Mat output;
    if (extractor.input(kInputBlob, m.input) != 0 || extractor.extract(kOutputBlob, output) != 0)
    {
        return m.fail("inference failed");
    }
    if (output.w != m.inputSize || output.h != m.inputSize || output.c != 1)
    {
        return m.fail("unexpected output shape: the model's input size is not " + std::to_string(m.inputSize));
    }

    mask.width = output.w;
    mask.height = output.h;
    mask.data.resize(static_cast<std::size_t>(output.w) * output.h);
    const float* probability = output.channel(0);
    for (std::size_t i = 0; i < mask.data.size(); ++i)
    {
        const float value = std::clamp(probability[i], 0.f, 1.f);
        mask.data[i] = static_cast<std::uint8_t>(value * 255.f + 0.5f);
    }
    m.error.clear();
    return true;
}

} // namespace docscan
