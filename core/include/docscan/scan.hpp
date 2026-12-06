#pragma once

#include "docscan/detect.hpp"
#include "docscan/enhance.hpp"
#include "docscan/warp.hpp"

#include <optional>

namespace docscan
{

struct ScanOptions
{
    DetectOptions detect;
    /// Skip detection and use this result: corners the user adjusted, or a detection made earlier
    /// (e.g. with a page mask from docscan-ml). `detect` is then ignored.
    std::optional<DetectResult> detection;
    WarpOptions warp;
    EnhanceMode enhance = EnhanceMode::None;
};

struct ScanResult
{
    DetectResult detection;
    cv::Mat image;
};

/// detect -> warp -> enhance in one call. When no document is found the whole frame is kept
/// (only maxOutputSize applies).
ScanResult scanDocument(const cv::Mat& image, const ScanOptions& options = {});

} // namespace docscan
