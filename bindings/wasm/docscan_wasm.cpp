// JavaScript bindings (Embind) for the docscan core.
//
// Images cross the boundary as plain objects shaped like the browser's ImageData:
//     { width: number, height: number, data: Uint8Array | Uint8ClampedArray }   // RGBA
// Every result is a new JS object that owns its pixels, so JavaScript never frees WebAssembly
// memory by hand. Keep js/wasm/docscan.d.mts in sync with this file.

#include <docscan/docscan.hpp>

#include <emscripten/bind.h>
#include <emscripten/val.h>

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace
{

using emscripten::val;

// ---- JS -> C++ --------------------------------------------------------------------------------

bool isMissing(const val& value)
{
    return value.isUndefined() || value.isNull();
}

// Copies a JS RGBA image into WebAssembly memory as a CV_8UC4 Mat (one bulk copy).
cv::Mat rgbaFromJs(const val& image)
{
    if (isMissing(image))
    {
        throw docscan::Error("image is required: { width, height, data }");
    }
    const val width = image["width"];
    const val height = image["height"];
    const val data = image["data"];
    if (!width.isNumber() || !height.isNumber())
    {
        throw docscan::Error("image.width and image.height must be numbers");
    }
    const double cols = width.as<double>();
    const double rows = height.as<double>();
    if (!(cols >= 1 && rows >= 1 && cols <= 65535 && rows <= 65535) || std::floor(cols) != cols ||
        std::floor(rows) != rows)
    {
        throw docscan::Error("image.width and image.height must be integers in [1, 65535]");
    }
    if (isMissing(data) ||
        !(data.instanceof(val::global("Uint8Array")) || data.instanceof(val::global("Uint8ClampedArray"))))
    {
        throw docscan::Error("image.data must be a Uint8Array or Uint8ClampedArray of RGBA pixels");
    }
    const size_t bytes = static_cast<size_t>(cols) * static_cast<size_t>(rows) * 4;
    if (data["length"].as<double>() != static_cast<double>(bytes))
    {
        throw docscan::Error("image.data must hold width * height * 4 bytes (RGBA)");
    }

    cv::Mat rgba(static_cast<int>(rows), static_cast<int>(cols), CV_8UC4);
    // TypedArray.prototype.set on a view of the Mat's memory: a single memcpy.
    val(emscripten::typed_memory_view(bytes, rgba.data)).call<void>("set", data);
    return rgba;
}

cv::Mat bgrFromJs(const val& image)
{
    cv::Mat bgr;
    cv::cvtColor(rgbaFromJs(image), bgr, cv::COLOR_RGBA2BGR);
    return bgr;
}

docscan::Quad quadFromJs(const val& corners)
{
    const char* const message = "corners must be an array of 4 points { x, y }";
    if (isMissing(corners) || !corners.isArray() || corners["length"].as<int>() != 4)
    {
        throw docscan::Error(message);
    }
    docscan::Quad quad;
    for (int i = 0; i < 4; ++i)
    {
        const val point = corners[i];
        if (isMissing(point) || !point["x"].isNumber() || !point["y"].isNumber())
        {
            throw docscan::Error(message);
        }
        quad[i] = cv::Point2f(point["x"].as<float>(), point["y"].as<float>());
    }
    return quad;
}

// Reads an optional numeric field; leaves `target` untouched when it is absent.
template <typename T>
void readNumber(const val& object, const char* key, T& target)
{
    if (isMissing(object))
    {
        return;
    }
    const val value = object[key];
    if (isMissing(value))
    {
        return;
    }
    const double number = value.isNumber() ? value.as<double>() : std::nan("");
    if (!std::isfinite(number))
    {
        throw docscan::Error(std::string("option '") + key + "' must be a finite number");
    }
    target = static_cast<T>(std::clamp(number, static_cast<double>(std::numeric_limits<T>::lowest()),
                                       static_cast<double>(std::numeric_limits<T>::max())));
}

// { width, height, data: Uint8Array } with one byte per pixel (docscan-ml's PageMask).
cv::Mat pageMaskFromJs(const val& mask)
{
    const char* const message =
        "pageMask must be { width, height, data } with width * height bytes (e.g. from docscan-ml)";
    if (!mask["width"].isNumber() || !mask["height"].isNumber())
    {
        throw docscan::Error(message);
    }
    const double cols = mask["width"].as<double>();
    const double rows = mask["height"].as<double>();
    const val data = mask["data"];
    if (!(cols >= 1 && rows >= 1 && cols <= 4096 && rows <= 4096) || std::floor(cols) != cols ||
        std::floor(rows) != rows || isMissing(data) ||
        !(data.instanceof(val::global("Uint8Array")) || data.instanceof(val::global("Uint8ClampedArray"))) ||
        data["length"].as<double>() != cols * rows)
    {
        throw docscan::Error(message);
    }
    cv::Mat result(static_cast<int>(rows), static_cast<int>(cols), CV_8UC1);
    val(emscripten::typed_memory_view(result.total(), result.data)).call<void>("set", data);
    return result;
}

docscan::DetectOptions detectOptionsFromJs(const val& options)
{
    docscan::DetectOptions result;
    readNumber(options, "workingSize", result.workingSize);
    readNumber(options, "minAreaRatio", result.minAreaRatio);
    if (!isMissing(options) && !isMissing(options["pageMask"]))
    {
        result.pageMask = pageMaskFromJs(options["pageMask"]);
    }
    return result;
}

// A detection given back by JavaScript (ScanOptions.detection): { found, corners[, confidence] }.
docscan::DetectResult detectionFromJs(const val& detection)
{
    docscan::DetectResult result;
    result.found = detection["found"].isTrue();
    result.corners = quadFromJs(detection["corners"]);
    readNumber(detection, "confidence", result.confidence);
    result.usedPageMask = detection["usedPageMask"].isTrue();
    return result;
}

docscan::WarpOptions warpOptionsFromJs(const val& options)
{
    docscan::WarpOptions result;
    readNumber(options, "aspectRatio", result.aspectRatio);
    readNumber(options, "maxOutputSize", result.maxOutputSize);
    return result;
}

docscan::EnhanceMode enhanceModeFromJs(const val& mode)
{
    if (isMissing(mode))
    {
        return docscan::EnhanceMode::None;
    }
    if (!mode.isString())
    {
        throw docscan::Error("enhance mode must be one of 'none', 'gray', 'bw', 'magic'");
    }
    return docscan::parseEnhanceMode(mode.as<std::string>());
}

docscan::CurveOptions curveOptionsFromJs(const val& options)
{
    docscan::CurveOptions result;
    if (!isMissing(options))
    {
        result.fixedCorners = options["fixedCorners"].isTrue();
    }
    return result;
}

// { corners, sides: 4 arrays of points }, as returned by traceOutline().
docscan::PageOutline outlineFromJs(const val& outline)
{
    const char* const message = "outline must be { corners, sides } with 4 sides of at least 2 points { x, y }";
    if (isMissing(outline) || !outline["sides"].isArray() || outline["sides"]["length"].as<int>() != 4)
    {
        throw docscan::Error(message);
    }
    docscan::PageOutline result;
    for (int side = 0; side < 4; ++side)
    {
        const val points = outline["sides"][side];
        if (!points.isArray() || points["length"].as<int>() < 2)
        {
            throw docscan::Error(message);
        }
        const int count = points["length"].as<int>();
        for (int i = 0; i < count; ++i)
        {
            const val point = points[i];
            if (isMissing(point) || !point["x"].isNumber() || !point["y"].isNumber())
            {
                throw docscan::Error(message);
            }
            result.sides[side].emplace_back(point["x"].as<float>(), point["y"].as<float>());
        }
        result.corners[side] = result.sides[side].front();
    }
    return result;
}

docscan::DewarpMode dewarpModeFromJs(const val& mode)
{
    if (isMissing(mode))
    {
        return docscan::DewarpMode::Off;
    }
    if (!mode.isString())
    {
        throw docscan::Error("dewarp mode must be one of 'off', 'auto', 'always'");
    }
    return docscan::parseDewarpMode(mode.as<std::string>());
}

// ---- C++ -> JS --------------------------------------------------------------------------------

val quadToJs(const docscan::Quad& quad)
{
    val corners = val::array();
    for (const cv::Point2f& corner : quad)
    {
        val point = val::object();
        point.set("x", corner.x);
        point.set("y", corner.y);
        corners.call<void>("push", point);
    }
    return corners;
}

val pointsToJs(const std::vector<cv::Point2f>& points)
{
    val result = val::array();
    for (const cv::Point2f& p : points)
    {
        val point = val::object();
        point.set("x", p.x);
        point.set("y", p.y);
        result.call<void>("push", point);
    }
    return result;
}

val outlineToJs(const docscan::PageOutline& outline)
{
    val sides = val::array();
    for (const std::vector<cv::Point2f>& side : outline.sides)
    {
        sides.call<void>("push", pointsToJs(side));
    }
    val result = val::object();
    result.set("corners", quadToJs(outline.corners));
    result.set("sides", sides);
    return result;
}

val detectionToJs(const docscan::DetectResult& detection)
{
    val result = val::object();
    result.set("found", detection.found);
    result.set("confidence", detection.confidence);
    result.set("corners", quadToJs(detection.corners));
    result.set("usedPageMask", detection.usedPageMask);
    return result;
}

// `image` is GRAY or BGR (core output) or RGBA (warp output, which keeps the JS layout).
val imageToJs(const cv::Mat& image)
{
    cv::Mat rgba;
    switch (image.channels())
    {
    case 1:
        cv::cvtColor(image, rgba, cv::COLOR_GRAY2RGBA);
        break;
    case 3:
        cv::cvtColor(image, rgba, cv::COLOR_BGR2RGBA);
        break;
    default:
        rgba = image.isContinuous() ? image : image.clone();
        break;
    }

    const size_t bytes = rgba.total() * rgba.elemSize();
    val data = val::global("Uint8ClampedArray").new_(bytes);
    data.call<void>("set", val(emscripten::typed_memory_view(bytes, rgba.data)));

    val result = val::object();
    result.set("width", rgba.cols);
    result.set("height", rgba.rows);
    result.set("data", data);
    return result;
}

// Runs `body`, turning C++ exceptions (docscan::Error, cv::Exception, std::bad_alloc...) into
// JavaScript Errors carrying the same message.
template <typename Body>
val guarded(Body&& body)
{
    std::string message;
    try
    {
        return body();
    }
    catch (const std::exception& e)
    {
        message = e.what();
    }
    val::global("Error").new_(message).throw_();
    __builtin_unreachable();
}

// ---- Exported functions -----------------------------------------------------------------------

std::string version()
{
    return docscan::version();
}

double pageMaskThreshold()
{
    return docscan::kPageMaskThreshold;
}

val detect(const val& image, const val& options)
{
    return guarded([&] {
        // Color matters: detection also looks for hue edges, not only luminance edges.
        return detectionToJs(docscan::detectDocument(bgrFromJs(image), detectOptionsFromJs(options)));
    });
}

// The segmentation cascade runs in js/index.ts, because the model lives in another module
// (docscan-ml). detectFirst() keeps the edge analysis of the photo, so that detectWithPageMask()
// only adds the model's candidates instead of starting over. releaseDetection() frees it; index.ts
// calls it in a `finally`. One detection at a time per module instance (calls are synchronous).
std::optional<docscan::DocumentDetector> pendingDetection;

val detectFirst(const val& image, const val& options)
{
    return guarded([&] {
        pendingDetection.reset();
        pendingDetection.emplace(bgrFromJs(image), detectOptionsFromJs(options));
        return detectionToJs(pendingDetection->result());
    });
}

val detectWithPageMask(const val& pageMask)
{
    return guarded([&] {
        if (!pendingDetection)
        {
            throw docscan::Error("detectWithPageMask: no detection in progress (call detectFirst first)");
        }
        return detectionToJs(pendingDetection->resultWithPageMask(pageMaskFromJs(pageMask)));
    });
}

void releaseDetection()
{
    pendingDetection.reset();
}

val warp(const val& image, const val& corners, const val& options)
{
    return guarded([&] {
        // Warping does not care about channel order: stay in RGBA end to end.
        const cv::Mat page = docscan::warpDocument(rgbaFromJs(image), quadFromJs(corners),
                                                   warpOptionsFromJs(options));
        return imageToJs(page);
    });
}

val traceOutline(const val& image, const val& corners, const val& options)
{
    return guarded([&] {
        const docscan::CurveResult traced =
            docscan::traceOutline(bgrFromJs(image), quadFromJs(corners), curveOptionsFromJs(options));
        val result = outlineToJs(traced.outline);
        result.set("bend", traced.bend);
        result.set("curved", traced.curved);
        result.set("support", traced.support);
        return result;
    });
}

val dewarp(const val& image, const val& outline, const val& options)
{
    return guarded([&] {
        docscan::DewarpOptions dewarpOptions;
        static_cast<docscan::WarpOptions&>(dewarpOptions) = warpOptionsFromJs(options);
        return imageToJs(docscan::dewarpDocument(rgbaFromJs(image), outlineFromJs(outline), dewarpOptions));
    });
}

val enhance(const val& image, const val& mode)
{
    return guarded([&] {
        return imageToJs(docscan::enhanceDocument(bgrFromJs(image), enhanceModeFromJs(mode)));
    });
}

val scan(const val& image, const val& options)
{
    return guarded([&] {
        docscan::ScanOptions scanOptions;
        if (!isMissing(options))
        {
            scanOptions.detect = detectOptionsFromJs(options["detect"]);
            if (!isMissing(options["detection"]))
            {
                scanOptions.detection = detectionFromJs(options["detection"]);
            }
            scanOptions.warp = warpOptionsFromJs(options["warp"]);
            scanOptions.dewarp = dewarpModeFromJs(options["dewarp"]);
            scanOptions.curve = curveOptionsFromJs(options);
            scanOptions.enhance = enhanceModeFromJs(options["enhance"]);
        }
        const docscan::ScanResult result = docscan::scanDocument(bgrFromJs(image), scanOptions);

        val output = val::object();
        output.set("detection", detectionToJs(result.detection));
        output.set("image", imageToJs(result.image));
        output.set("dewarped", result.dewarped);
        output.set("outline", outlineToJs(result.outline));
        return output;
    });
}

} // namespace

EMSCRIPTEN_BINDINGS(docscan)
{
    emscripten::function("version", &version);
    emscripten::function("pageMaskThreshold", &pageMaskThreshold);
    emscripten::function("detect", &detect);
    emscripten::function("detectFirst", &detectFirst);
    emscripten::function("detectWithPageMask", &detectWithPageMask);
    emscripten::function("releaseDetection", &releaseDetection);
    emscripten::function("warp", &warp);
    emscripten::function("traceOutline", &traceOutline);
    emscripten::function("dewarp", &dewarp);
    emscripten::function("enhance", &enhance);
    emscripten::function("scan", &scan);
}
