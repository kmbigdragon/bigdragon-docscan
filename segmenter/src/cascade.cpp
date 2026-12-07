#include "docscan/cascade.hpp"

#include <chrono>

namespace docscan
{

cv::Mat segmentPage(PageSegmenter& segmenter, const cv::Mat& image)
{
    if (image.empty() || image.depth() != CV_8U)
    {
        throw Error("segmentPage: expected a non-empty 8-bit image");
    }
    PixelFormat format = PixelFormat::Bgr;
    switch (image.channels())
    {
    case 1:
        format = PixelFormat::Gray;
        break;
    case 3:
        format = PixelFormat::Bgr;
        break;
    case 4:
        format = PixelFormat::Bgra;
        break;
    default:
        throw Error("segmentPage: expected 1, 3 or 4 channels");
    }
    PageMask mask;
    if (!segmenter.segment(image.data, image.cols, image.rows, image.step[0], format, mask))
    {
        throw Error("segmentPage: " + segmenter.error());
    }
    return cv::Mat(mask.height, mask.width, CV_8UC1, mask.data.data()).clone();
}

DetectResult detectDocumentCascade(const cv::Mat& image, const DetectOptions& options, PageSegmenter& segmenter,
                                   double threshold, CascadeInfo* info)
{
    // The edge analysis runs once: an uncertain first pass only adds the mask's candidates.
    const DocumentDetector detector(image, options);
    if (threshold <= 1.0)
    {
        const DetectResult first = detector.result();
        if (!needsPageMask(first, threshold))
        {
            return first;
        }
    }
    const auto start = std::chrono::steady_clock::now();
    const cv::Mat mask = segmentPage(segmenter, image);
    const auto end = std::chrono::steady_clock::now();
    if (info != nullptr)
    {
        info->segmented = true;
        info->segmentMilliseconds = std::chrono::duration<double, std::milli>(end - start).count();
        info->mask = mask;
    }
    return detector.resultWithPageMask(mask);
}

} // namespace docscan
