#include "docscan/scan.hpp"

#include "docscan/geometry.hpp"

namespace docscan
{

DewarpMode parseDewarpMode(const std::string& name)
{
    if (name == "off")
    {
        return DewarpMode::Off;
    }
    if (name == "auto")
    {
        return DewarpMode::Auto;
    }
    if (name == "always")
    {
        return DewarpMode::Always;
    }
    throw Error("dewarp mode must be one of 'off', 'auto', 'always'");
}

ScanResult scanDocument(const cv::Mat& image, const ScanOptions& options)
{
    ScanResult result;
    result.detection = options.detection ? *options.detection : detectDocument(image, options.detect);

    // Without a detection the whole frame is kept, in the photo's own proportions (also when a
    // given detection carries other corners).
    WarpOptions warpOptions = options.warp;
    if (!result.detection.found)
    {
        warpOptions.aspectRatio = 0.0;
        result.detection.corners = fullFrameQuad(image.size());
    }
    result.outline = straightOutline(result.detection.corners);
    if (result.detection.found && options.dewarp != DewarpMode::Off)
    {
        const CurveResult traced = traceOutline(image, result.detection.corners, options.curve);
        if (traced.curved || options.dewarp == DewarpMode::Always)
        {
            result.dewarped = true;
            result.outline = traced.outline;
        }
    }
    cv::Mat page;
    if (result.dewarped)
    {
        DewarpOptions dewarpOptions;
        static_cast<WarpOptions&>(dewarpOptions) = warpOptions;
        page = dewarpDocument(image, result.outline, dewarpOptions);
    }
    else
    {
        page = warpDocument(image, result.detection.corners, warpOptions);
    }
    result.image = enhanceDocument(page, options.enhance);
    return result;
}

} // namespace docscan
