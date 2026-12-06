#include "docscan/scan.hpp"

#include "docscan/geometry.hpp"

namespace docscan
{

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
    const cv::Mat page = warpDocument(image, result.detection.corners, warpOptions);
    result.image = enhanceDocument(page, options.enhance);
    return result;
}

} // namespace docscan
