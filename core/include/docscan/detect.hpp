#pragma once

#include "docscan/types.hpp"

#include <memory>

namespace docscan
{

/// Classical results with a confidence below this are worth a second pass with a page mask from
/// the segmentation model (docscan-ml). Chosen on the SmartDoc dev split: 99 % of the frames above
/// it have a Jaccard index >= 0.95, against 10 % below it; with it the model runs on about a
/// quarter of the frames for ~90 % of the gain of running it on all of them (docs/ML.md).
/// Results with a mask use the same scale, so it also tells when to ask the user to check.
inline constexpr double kPageMaskThreshold = 0.7;

struct DetectOptions
{
    /// Detection runs on a copy whose longest side is at most this many pixels.
    /// Smaller is faster, larger gives more precise corners.
    int workingSize = 640;
    /// Minimum document area relative to the image area, in [0, 1). Pages in SmartDoc 2015 cover
    /// only 10-16 % of the frame; 0.05 was chosen on its dev split (see docs/EVALUATION.md).
    double minAreaRatio = 0.05;
    /// Optional page-probability map from a segmentation model (docscan-ml): 8-bit, 1 channel,
    /// any size, stretched over the whole image; 255 = page. When set, the edge-based candidates
    /// are ranked by their overlap with the mask, and a quad fitted to the mask (with its sides
    /// snapped to nearby image edges) competes with them. This handles clutter, occluded page
    /// edges and low-contrast backgrounds, where edges alone pick the wrong outline.
    cv::Mat pageMask;
};

struct DetectResult
{
    bool found = false;
    /// Corners in input-image pixels. When nothing is found this is the full image frame, so a
    /// UI can still show handles for manual adjustment.
    Quad corners{};
    /// Heuristic score in [0, 1]: edge support, rectangularity and size of the outline (with a
    /// page mask: its overlap with the mask instead of the size, shifted onto the same scale).
    /// Above kPageMaskThreshold the outline is usually right.
    double confidence = 0.0;
    /// True when DetectOptions::pageMask took part in the decision.
    bool usedPageMask = false;
};

/// Finds the most likely document or card outline in a photo.
DetectResult detectDocument(const cv::Mat& image, const DetectOptions& options = {});

/// detectDocument() in two steps, for the segmentation cascade. The constructor does the costly
/// part once (resize, edge maps, edge-based candidates); result() ranks those candidates, and
/// resultWithPageMask() adds a page mask's candidates and ranks again without redoing the edge
/// analysis. Both give exactly what detectDocument() gives for the same options and mask.
/// Throws docscan::Error like detectDocument(). A moved-from detector must not be used.
class DocumentDetector
{
public:
    explicit DocumentDetector(const cv::Mat& image, const DetectOptions& options = {});
    ~DocumentDetector();
    DocumentDetector(DocumentDetector&&) noexcept;
    DocumentDetector& operator=(DocumentDetector&&) noexcept;

    /// The result for the constructor's options (with DetectOptions::pageMask when it was set).
    DetectResult result() const;
    /// The result with `pageMask` (see DetectOptions::pageMask); an empty mask gives result().
    DetectResult resultWithPageMask(const cv::Mat& pageMask) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

/// Whether a result without a page mask is uncertain enough to run the segmentation model and
/// detect again with its mask (the cascade used by docscan-ml).
inline bool needsPageMask(const DetectResult& result, double threshold = kPageMaskThreshold)
{
    return !result.usedPageMask && (!result.found || result.confidence < threshold);
}

} // namespace docscan
