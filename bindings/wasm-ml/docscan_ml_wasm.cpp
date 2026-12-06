// docscan-ml WebAssembly module: page segmentation only (ncnn; no OpenCV, no Embind, no
// exceptions), so it stays small. Plain C functions over the wasm heap; packages/docscan-ml/src
// wraps them in a JavaScript API. Keep packages/docscan-ml/src/wasm/docscan-ml.d.mts in sync.
//
// Each module instance holds one PageSegmenter, loaded with the model built into the module
// (models/pageseg, embedded below) or with one passed from JavaScript.

#include <docscan/segmenter.hpp>

#include <emscripten/emscripten.h>

#include <algorithm>
#include <cstdint>
#include <string>

namespace
{

// The default model, embedded at build time from DOCSCAN_ML_MODEL_DIR (an include directory).
const char kModelParam[] = {
#embed "pageseg.ncnn.param"
};
alignas(16) const std::uint8_t kModelBin[] = {
#embed "pageseg.ncnn.bin"
};
const char kModelInfo[] = {
#embed "pageseg.json"
    , '\0'};

docscan::PageSegmenter& segmenter()
{
    static docscan::PageSegmenter instance;
    return instance;
}

std::string& lastError()
{
    static std::string message;
    return message;
}

int report(bool ok)
{
    lastError() = ok ? std::string() : segmenter().error();
    return ok ? 1 : 0;
}

} // namespace

extern "C"
{

EMSCRIPTEN_KEEPALIVE const char* dsml_version()
{
    return DOCSCAN_ML_VERSION;
}

/// JSON metadata of the built-in model (models/pageseg/pageseg.json).
EMSCRIPTEN_KEEPALIVE const char* dsml_builtin_model_info()
{
    return kModelInfo;
}

EMSCRIPTEN_KEEPALIVE int dsml_load_builtin()
{
    return report(segmenter().load(kModelParam, sizeof(kModelParam), kModelBin, sizeof(kModelBin)));
}

EMSCRIPTEN_KEEPALIVE int dsml_load(const char* param, int paramSize, const std::uint8_t* bin, int binSize,
                                   int inputSize)
{
    if (paramSize < 0 || binSize < 0)
    {
        lastError() = "negative model size";
        return 0;
    }
    return report(segmenter().load(param, static_cast<std::size_t>(paramSize), bin,
                                   static_cast<std::size_t>(binSize), inputSize));
}

EMSCRIPTEN_KEEPALIVE int dsml_input_size()
{
    return segmenter().inputSize();
}

/// Segments RGBA pixels into `out` (inputSize * inputSize bytes, 255 = page). Returns 1 on success.
EMSCRIPTEN_KEEPALIVE int dsml_segment(const std::uint8_t* rgba, int width, int height, std::uint8_t* out)
{
    static docscan::PageMask mask;
    if (!segmenter().segment(rgba, width, height, 0, docscan::PixelFormat::Rgba, mask))
    {
        return report(false);
    }
    std::copy(mask.data.begin(), mask.data.end(), out);
    return report(true);
}

EMSCRIPTEN_KEEPALIVE const char* dsml_error()
{
    return lastError().c_str();
}

} // extern "C"
