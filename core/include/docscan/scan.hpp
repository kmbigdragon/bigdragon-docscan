#pragma once

#include "docscan/detect.hpp"
#include "docscan/dewarp.hpp"
#include "docscan/enhance.hpp"
#include "docscan/warp.hpp"

#include <optional>
#include <string>

namespace docscan
{

/// Whether scanDocument() follows curved page borders and flattens the page (dewarp.hpp).
enum class DewarpMode
{
    Off,    ///< always a flat page: homography only
    Auto,   ///< flatten when the traced border is curved (CurveResult::curved)
    Always, ///< flatten along the traced border, however little it bends
};

/// "off", "auto" or "always"; throws Error otherwise.
DewarpMode parseDewarpMode(const std::string& name);

struct ScanOptions
{
    DetectOptions detect;
    /// Skip detection and use this result: corners the user adjusted, or a detection made earlier
    /// (e.g. with a page mask from docscan-ml). `detect` is then ignored.
    std::optional<DetectResult> detection;
    WarpOptions warp;
    DewarpMode dewarp = DewarpMode::Off;
    /// For the curved border; set fixedCorners when `detection` holds corners the user placed.
    CurveOptions curve;
    EnhanceMode enhance = EnhanceMode::None;
};

struct ScanResult
{
    DetectResult detection;
    cv::Mat image;
    /// The page was flattened along `outline` (its corners may differ from `detection`).
    bool dewarped = false;
    PageOutline outline;
};

/// detect -> warp (or dewarp) -> enhance in one call. When no document is found the whole frame is kept
/// (only maxOutputSize applies).
ScanResult scanDocument(const cv::Mat& image, const ScanOptions& options = {});

} // namespace docscan
