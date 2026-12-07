#pragma once

/// OpenCV glue for native tools (docscan-cli, docscan-bench): segment a cv::Mat, and the cascade
/// that docscan-ml also runs in JavaScript:
///   detect with edges -> if unsure (needsPageMask) -> segment the page -> detect with the mask.

#include "docscan/detect.hpp"
#include "docscan/segmenter.hpp"

namespace docscan
{

/// Page mask (CV_8UC1, inputSize x inputSize) of a GRAY / BGR / BGRA image. Throws docscan::Error.
cv::Mat segmentPage(PageSegmenter& segmenter, const cv::Mat& image);

struct CascadeInfo
{
    bool segmented = false;          ///< the model ran
    double segmentMilliseconds = 0;  ///< time spent in segmentPage()
    cv::Mat mask;                    ///< its output, when it ran
};

/// detectDocument(), then - only when the result is uncertain - the same detection with the
/// segmentation mask added, reusing the edge analysis of the first pass (DocumentDetector).
/// A threshold above 1 always runs the model (and skips the uncertain first answer).
DetectResult detectDocumentCascade(const cv::Mat& image, const DetectOptions& options, PageSegmenter& segmenter,
                                   double threshold = kPageMaskThreshold, CascadeInfo* info = nullptr);

} // namespace docscan
