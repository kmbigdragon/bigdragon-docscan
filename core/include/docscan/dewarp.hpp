#pragma once

#include "docscan/types.hpp"
#include "docscan/warp.hpp"

#include <array>
#include <vector>

namespace docscan
{

/// The outline of a page whose sides may be curved: an open book, a page bent near the spine, a
/// rolled sheet. Side i runs from corner i to corner i + 1 (top, right, bottom, left; clockwise)
/// and holds at least its two end points, the corners themselves.
struct PageOutline
{
    Quad corners{};
    std::array<std::vector<cv::Point2f>, 4> sides;
};

/// `traceOutline` calls a page curved when PageOutline sides bend more than this (see CurveResult::bend).
/// Chosen on development data: see docs/DEWARP.md.
inline constexpr double kCurvedThreshold = 0.015;

struct CurveOptions
{
    /// Keep the given corners exactly (the user placed them); only the sides between them are traced,
    /// and a side without a visible border, like the spine next to a single page, stays straight.
    /// Otherwise the corners move to where the traced sides meet.
    bool fixedCorners = false;
    /// CurveResult::curved is `bend >= curvedThreshold`.
    double curvedThreshold = kCurvedThreshold;
};

struct CurveResult
{
    PageOutline outline;
    /// How far the most bent side bulges from its chord, relative to the chord's length (for an arc,
    /// its height).
    double bend = 0.0;
    bool curved = false;
    /// How clearly the outline follows image edges, in [0, 1]: the mean edge strength of the weakest
    /// side. When it is low, or a side wanders about, the trace is dropped: the outline is straight and
    /// `bend` is 0.
    double support = 0.0;
};

/// The straight-sided outline of a quad.
PageOutline straightOutline(const Quad& corners);

/// Follows the real, possibly curved, page border near the quad found by detectDocument(). Unless the
/// corners are fixed, the outline may grow to both pages of an open book when the quad covers one.
CurveResult traceOutline(const cv::Mat& image, const Quad& corners, const CurveOptions& options = {});

/// How dewarpDocument() fills in the page between the four sides.
enum class SurfaceModel
{
    /// Generalized cylinder seen in perspective, fitted to the sides: equal steps in the output are
    /// equal steps on the paper, so text near the spine is not squeezed.
    Cylinder,
    /// Coons patch: plain interpolation of the four sides (for comparison; no 3D model).
    Coons,
};

struct DewarpOptions : WarpOptions
{
    SurfaceModel model = SurfaceModel::Cylinder;
};

/// Where each point of the flat page lies in the photo: a regular grid over the output image.
struct DewarpMap
{
    cv::Size outputSize;
    /// CV_32FC2, rows x cols samples spread evenly over the output (corners included).
    cv::Mat grid;
};

/// The mapping dewarpDocument() uses (for evaluation and for callers that resample themselves).
DewarpMap computeDewarpMap(cv::Size imageSize, const PageOutline& outline, const DewarpOptions& options = {});

/// Flattens a curved page. With straight sides it gives (nearly) the same page as warpDocument().
cv::Mat dewarpDocument(const cv::Mat& image, const PageOutline& outline, const DewarpOptions& options = {});

} // namespace docscan
