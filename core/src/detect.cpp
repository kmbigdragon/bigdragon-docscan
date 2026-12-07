#include "docscan/detect.hpp"

#include "docscan/geometry.hpp"
#include "image_utils.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

// Baseline pipeline (classic CV, no learning):
//   1. downscale, grayscale, morphological closing to erase text inside the page
//   2. build several binary maps (strong / weak Canny edges, Otsu mask)
//   3. for the largest contours of each map: convex hull -> 4-vertex polygon -> line-fit refinement
//   4. keep quads that are big, roughly rectangular and lie on real edges; return the best one,
//      its sides snapped onto the thin (1-pixel) edges: the contours of the thickened maps lie
//      about a pixel outside the true outline
//
// With a page mask from the segmentation model (DetectOptions::pageMask, docscan-ml):
//   5. fit a quad to the mask's largest region and snap each side to nearby image edges
//      (the model says *where* the page is, the edges say *exactly* where its sides are)
//   6. rank every candidate by its overlap with the mask instead of its size
//
// DocumentDetector keeps steps 1-3, so the cascade adds a mask (5-6) without redoing them.
//
// Extension points (see README "Roadmap"): sub-pixel refinement at full resolution, Hough-line
// based detection for partly hidden corners.

namespace docscan
{
namespace
{

constexpr size_t kMaxContoursPerMap = 5; // only the largest contours can be the document
constexpr double kMaxCornerCosine = 0.6; // reject quads with angles outside ~53..127 degrees
constexpr double kMinEdgeSupport = 0.5;  // share of the outline that must lie on edge pixels
constexpr double kSnapRadius = 0.02;     // how far (x longest side) mask sides look for image edges
constexpr double kEdgeSnapRadius = 3.0;  // how far (working-size pixels) edge-based sides look for thin edges
// Scores with a page mask run higher than without one: a quad that is only partly right still
// overlaps the mask well. Subtracting this puts them on the classical scale, so a confidence above
// kPageMaskThreshold means "probably right" with or without the mask. Fitted on the SmartDoc dev
// split (AUROC of the cascade's confidence 0.80 -> 0.99); on the test split 0.74 -> 0.97.
constexpr double kMaskScoreOffset = 0.15;

using Contour = std::vector<cv::Point>;

struct EdgeMaps
{
    std::vector<cv::Mat> sources; // binary maps whose contours are document candidates
    cv::Mat evidence;             // edge pixels used to verify the sides of a candidate
    cv::Mat thin;                 // 1-pixel weak edges, for snapping mask quads onto edges
};

struct Candidate
{
    Quad quad;
    double support = 0.0; // share of the outline on edge pixels
    double cosine = 0.0;  // maxCornerCosine: 0 for a rectangle
    double area = 0.0;    // in working-size pixels
    double score = 0.0;
    bool onThinEdges = false; // sides already snapped onto the 1-pixel edges (mask candidates)
};

// The page mask at the working size.
struct MaskEvidence
{
    cv::Mat binary; // 255 = page
    double area = 0.0;
};

// Closing (dilate, then erode) wipes out dark text and thin texture, so the paper becomes a flat
// region and mostly its outline produces edges.
cv::Mat smoothChannel(const cv::Mat& channel)
{
    const int kernelSize = detail::oddAtLeast(std::max(channel.cols, channel.rows) / 70, 3);
    cv::Mat smooth;
    cv::morphologyEx(channel, smooth, cv::MORPH_CLOSE,
                     cv::getStructuringElement(cv::MORPH_RECT, {kernelSize, kernelSize}));
    cv::GaussianBlur(smooth, smooth, {5, 5}, 0);
    return smooth;
}

// `image` is the GRAY or BGR(A) working copy.
EdgeMaps buildEdgeMaps(const cv::Mat& image)
{
    // Otsu on the gray image separates paper from background directly.
    const cv::Mat gray = smoothChannel(detail::toGray(image));
    cv::Mat mask;
    cv::threshold(gray, mask, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);

    // Edges are collected on the gray image and on each color channel: white paper on a white
    // but tinted table has almost no luminance contrast, yet differs in hue (SmartDoc background 4).
    std::vector<cv::Mat> channels = {gray};
    if (image.channels() >= 3)
    {
        std::vector<cv::Mat> bgr;
        cv::split(image, bgr);
        for (int c = 0; c < 3; ++c)
        {
            channels.push_back(smoothChannel(bgr[c]));
        }
    }

    cv::Mat strong = cv::Mat::zeros(image.size(), CV_8U);
    cv::Mat weak = cv::Mat::zeros(image.size(), CV_8U);
    for (const cv::Mat& channel : channels)
    {
        // Otsu's threshold gives Canny a contrast-adaptive base.
        cv::Mat ignored;
        const double otsu = cv::threshold(channel, ignored, 0, 255, cv::THRESH_BINARY | cv::THRESH_OTSU);
        cv::Mat edges;
        cv::Canny(channel, edges, std::max(20.0, 0.5 * otsu), std::max(40.0, otsu));
        strong |= edges;
        cv::Canny(channel, edges, std::max(10.0, 0.25 * otsu), std::max(20.0, 0.5 * otsu));
        weak |= edges;
    }

    EdgeMaps maps;
    maps.thin = weak.clone();

    // Thicken the edges so small gaps do not split the outline into several contours.
    const cv::Mat kernel = cv::getStructuringElement(cv::MORPH_RECT, {3, 3});
    cv::dilate(strong, strong, kernel);
    cv::dilate(weak, weak, kernel);

    cv::dilate(weak, maps.evidence, kernel);
    maps.sources = {strong, weak, mask};
    return maps;
}

// Approximates a convex hull by 4 vertices, loosening the tolerance until it fits.
std::optional<Quad> approximateQuad(const Contour& hull)
{
    const double perimeter = cv::arcLength(hull, true);
    Contour polygon;
    for (const double epsilon : {0.02, 0.03, 0.05, 0.08})
    {
        cv::approxPolyDP(hull, polygon, epsilon * perimeter, true);
        if (polygon.size() <= 4)
        {
            break;
        }
    }
    if (polygon.size() != 4 || !cv::isContourConvex(polygon))
    {
        return std::nullopt;
    }
    return orderCorners(std::vector<cv::Point2f>(polygon.begin(), polygon.end()));
}

// Intersection of two lines in cv::fitLine format (vx, vy, x0, y0).
std::optional<cv::Point2f> intersectLines(const cv::Vec4f& a, const cv::Vec4f& b)
{
    const cv::Point2f directionA(a[0], a[1]);
    const cv::Point2f directionB(b[0], b[1]);
    const float cross = directionA.cross(directionB);
    if (std::abs(cross) < 1e-3f)
    {
        return std::nullopt; // (nearly) parallel
    }
    const cv::Point2f originA(a[2], a[3]);
    const cv::Point2f originB(b[2], b[3]);
    const float t = (originB - originA).cross(directionB) / cross;
    return originA + directionA * t;
}

double perimeterOf(const Quad& quad)
{
    double perimeter = 0.0;
    for (size_t i = 0; i < 4; ++i)
    {
        perimeter += cv::norm(quad[(i + 1) % 4] - quad[i]);
    }
    return perimeter;
}

// Corners from 4 side lines (side i goes from corner i to corner i+1). Fails when two neighbouring
// sides are parallel or a corner moves more than `maxShift` from `quad`.
std::optional<Quad> cornersFromLines(const std::array<cv::Vec4f, 4>& lines, const Quad& quad, double maxShift)
{
    Quad corners;
    for (int corner = 0; corner < 4; ++corner)
    {
        // Corner i joins side i-1 (coming from corner i-1) and side i (going to corner i+1).
        const std::optional<cv::Point2f> point = intersectLines(lines[(corner + 3) % 4], lines[corner]);
        if (!point || cv::norm(*point - quad[corner]) > maxShift)
        {
            return std::nullopt;
        }
        corners[corner] = *point;
    }
    return corners;
}

// Re-estimates the corners by fitting a line to the contour points along each side and
// intersecting neighbouring sides. This recovers the sharp corners of cards with rounded corners
// and averages out pixel noise. Returns `quad` unchanged when the fit is not reliable.
Quad refineByLineFit(const Quad& quad, const Contour& contour)
{
    const double perimeter = perimeterOf(quad);
    const double maxDistance = std::max(2.0, 0.01 * perimeter);
    constexpr double kCornerMargin = 0.1; // skip the (possibly rounded) ends of each side

    std::array<std::vector<cv::Point2f>, 4> sidePoints;
    for (const cv::Point& contourPoint : contour)
    {
        const cv::Point2f point(contourPoint);
        int bestSide = -1;
        double bestDistance = maxDistance;
        for (int side = 0; side < 4; ++side)
        {
            const cv::Point2f start = quad[side];
            const cv::Point2f along = quad[(side + 1) % 4] - start;
            const double lengthSquared = along.dot(along);
            if (lengthSquared < 1.0)
            {
                continue;
            }
            const double t = (point - start).dot(along) / lengthSquared;
            if (t < kCornerMargin || t > 1.0 - kCornerMargin)
            {
                continue;
            }
            const double distance = std::abs(along.cross(point - start)) / std::sqrt(lengthSquared);
            if (distance < bestDistance)
            {
                bestDistance = distance;
                bestSide = side;
            }
        }
        if (bestSide >= 0)
        {
            sidePoints[bestSide].push_back(point);
        }
    }

    std::array<cv::Vec4f, 4> lines;
    for (int side = 0; side < 4; ++side)
    {
        if (sidePoints[side].size() < 8)
        {
            return quad;
        }
        cv::fitLine(sidePoints[side], lines[side], cv::DIST_HUBER, 0, 0.01, 0.01);
    }
    return cornersFromLines(lines, quad, 0.05 * perimeter).value_or(quad);
}

// Moves each side of `quad` onto the image edges next to it. Points sampled along a side look for
// the nearest edge pixel along the side's normal, within `radius`; a line fitted through the hits
// replaces the side. A side with too few hits (occluded, no contrast) keeps its position: there
// the mask's estimate is the best we have.
Quad snapToEdges(const Quad& quad, const cv::Mat& edges, double radius)
{
    constexpr double kCornerMargin = 0.12;
    constexpr double kMinHitShare = 0.4;
    const int reach = std::max(1, cvRound(radius));

    std::array<cv::Vec4f, 4> lines;
    bool moved = false;
    for (int side = 0; side < 4; ++side)
    {
        const cv::Point2f start = quad[side];
        const cv::Point2f along = quad[(side + 1) % 4] - start;
        const float length = static_cast<float>(cv::norm(along));
        if (length < 8.f)
        {
            return quad;
        }
        const cv::Point2f direction = along / length;
        const cv::Point2f normal(-direction.y, direction.x);

        const int samples = std::max(8, cvRound(length / 2.f));
        std::vector<cv::Point2f> hits;
        for (int k = 0; k < samples; ++k)
        {
            const float t = static_cast<float>(kCornerMargin + (1.0 - 2.0 * kCornerMargin) * k / (samples - 1));
            const cv::Point2f point = start + along * t;
            for (int offset = 0; offset <= reach; ++offset)
            {
                bool found = false;
                for (const int sign : {1, -1})
                {
                    const cv::Point2f probe = point + normal * static_cast<float>(sign * offset);
                    const int x = cvRound(probe.x);
                    const int y = cvRound(probe.y);
                    if (x >= 0 && y >= 0 && x < edges.cols && y < edges.rows && edges.at<uchar>(y, x) != 0)
                    {
                        hits.push_back(probe);
                        found = true;
                        break;
                    }
                    if (offset == 0)
                    {
                        break; // +0 and -0 are the same pixel
                    }
                }
                if (found)
                {
                    break;
                }
            }
        }

        if (hits.size() >= kMinHitShare * samples)
        {
            cv::fitLine(hits, lines[side], cv::DIST_HUBER, 0, 0.01, 0.01);
            moved = true;
        }
        else
        {
            lines[side] = cv::Vec4f(direction.x, direction.y, start.x, start.y);
        }
    }
    if (!moved)
    {
        return quad;
    }
    return cornersFromLines(lines, quad, 3.0 * radius).value_or(quad);
}

// Fraction of points sampled along the outline that fall on edge pixels.
double edgeSupport(const Quad& quad, const cv::Mat& evidence)
{
    int hits = 0;
    int samples = 0;
    for (size_t side = 0; side < 4; ++side)
    {
        const cv::Point2f start = quad[side];
        const cv::Point2f along = quad[(side + 1) % 4] - start;
        const int steps = std::max(1, cvRound(cv::norm(along) / 2.0));
        for (int step = 0; step < steps; ++step)
        {
            const cv::Point2f point = start + along * (static_cast<float>(step) / steps);
            const int x = cvRound(point.x);
            const int y = cvRound(point.y);
            ++samples;
            if (x >= 0 && y >= 0 && x < evidence.cols && y < evidence.rows &&
                evidence.at<uchar>(y, x) != 0)
            {
                ++hits;
            }
        }
    }
    return samples > 0 ? static_cast<double>(hits) / samples : 0.0;
}

bool isPlausible(const Quad& quad, double minArea)
{
    return quadArea(quad) >= minArea && maxCornerCosine(quad) <= kMaxCornerCosine &&
           cv::isContourConvex(std::vector<cv::Point2f>(quad.begin(), quad.end()));
}

Candidate describe(const Quad& quad, const cv::Mat& evidence)
{
    Candidate candidate;
    candidate.quad = quad;
    candidate.support = edgeSupport(quad, evidence);
    candidate.cosine = maxCornerCosine(quad);
    candidate.area = quadArea(quad);
    return candidate;
}

void collectCandidates(const cv::Mat& source, const cv::Mat& evidence, double minArea,
                       std::vector<Candidate>& candidates)
{
    std::vector<Contour> contours;
    cv::findContours(source, contours, cv::RETR_LIST, cv::CHAIN_APPROX_NONE);

    // Rank by hull area: an outline with small gaps still has the hull of the whole document.
    struct Ranked
    {
        double area;
        Contour hull;
        const Contour* contour;
    };
    std::vector<Ranked> ranked;
    for (const Contour& contour : contours)
    {
        Contour hull;
        cv::convexHull(contour, hull);
        const double area = cv::contourArea(hull);
        if (area >= minArea)
        {
            ranked.push_back({area, std::move(hull), &contour});
        }
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const Ranked& a, const Ranked& b) { return a.area > b.area; });
    if (ranked.size() > kMaxContoursPerMap)
    {
        ranked.erase(ranked.begin() + kMaxContoursPerMap, ranked.end());
    }

    for (const Ranked& item : ranked)
    {
        const std::optional<Quad> rough = approximateQuad(item.hull);
        if (!rough)
        {
            continue;
        }
        const Quad quad = refineByLineFit(*rough, *item.contour);
        if (!isPlausible(quad, minArea))
        {
            continue;
        }
        const Candidate candidate = describe(quad, evidence);
        if (candidate.support >= kMinEdgeSupport)
        {
            candidates.push_back(candidate);
        }
    }
}

MaskEvidence prepareMask(const cv::Mat& pageMask, cv::Size size)
{
    if (pageMask.type() != CV_8UC1)
    {
        throw Error("detectDocument: pageMask must be an 8-bit, 1-channel image");
    }
    MaskEvidence mask;
    cv::Mat resized;
    cv::resize(pageMask, resized, size, 0, 0, cv::INTER_LINEAR);
    cv::threshold(resized, mask.binary, 127, 255, cv::THRESH_BINARY);
    mask.area = cv::countNonZero(mask.binary);
    return mask;
}

// Intersection over union of the quad's area and the mask.
double maskOverlap(const Quad& quad, const MaskEvidence& mask)
{
    cv::Mat polygon = cv::Mat::zeros(mask.binary.size(), CV_8U);
    std::vector<cv::Point> points;
    for (const cv::Point2f& corner : quad)
    {
        points.emplace_back(cvRound(corner.x), cvRound(corner.y));
    }
    cv::fillConvexPoly(polygon, points, 255);
    const double area = cv::countNonZero(polygon);
    polygon &= mask.binary;
    const double intersection = cv::countNonZero(polygon);
    const double union_ = area + mask.area - intersection;
    return union_ > 0 ? intersection / union_ : 0.0;
}

// Quads that fit the mask's largest region, with their sides snapped to image edges: the region's
// own four-sided outline when it gives a plausible quad, otherwise its minimum-area rectangle. An
// occluder that cuts a corner off the region (a five- or six-sided blob) makes the outline
// degenerate; the rectangle still covers the visible part of the page.
void maskCandidates(const MaskEvidence& mask, const EdgeMaps& maps, double minArea, std::vector<Candidate>& candidates)
{
    std::vector<Contour> contours;
    cv::findContours(mask.binary, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
    const auto largest = std::max_element(contours.begin(), contours.end(), [](const Contour& a, const Contour& b) {
        return cv::contourArea(a) < cv::contourArea(b);
    });
    if (largest == contours.end() || cv::contourArea(*largest) < minArea)
    {
        return;
    }

    Contour hull;
    cv::convexHull(*largest, hull);
    // A 256 x 256 mask cell spans ~2.5 px of a 640 px working image; models err by a cell or two.
    const double radius = std::max(4.0, kSnapRadius * std::max(mask.binary.cols, mask.binary.rows));
    const auto add = [&](const Quad& start) {
        const Quad quad = snapToEdges(start, maps.thin, radius);
        if (!isPlausible(quad, minArea))
        {
            return false;
        }
        Candidate candidate = describe(quad, maps.evidence);
        candidate.onThinEdges = true;
        candidates.push_back(candidate);
        return true;
    };

    if (const std::optional<Quad> outline = approximateQuad(hull))
    {
        if (add(refineByLineFit(*outline, *largest)))
        {
            return;
        }
    }
    cv::Point2f box[4];
    cv::minAreaRect(hull).points(box);
    const Quad rectangle = orderCorners(std::vector<cv::Point2f>(box, box + 4));
    if (!add(refineByLineFit(rectangle, *largest)))
    {
        add(rectangle);
    }
}

} // namespace

// What the edge analysis of one photo leaves for ranking: steps 1-3 of the pipeline.
struct DocumentDetector::State
{
    cv::Size imageSize;
    double scale = 1.0;   // working size / input size
    cv::Size workingSize;
    double minArea = 0.0; // in working-size pixels
    EdgeMaps maps;
    std::vector<Candidate> candidates; // edge-based, unranked
    std::optional<MaskEvidence> mask;  // DetectOptions::pageMask

    DetectResult rank(const std::optional<MaskEvidence>& pageMask) const;
};

DetectResult DocumentDetector::State::rank(const std::optional<MaskEvidence>& pageMask) const
{
    std::vector<Candidate> all = candidates;
    if (pageMask)
    {
        maskCandidates(*pageMask, maps, minArea, all);
    }

    // Prefer outlines that lie on real edges and are close to rectangular. Without a mask, larger
    // outlines win (the document is usually the main subject); with a mask, the outline that
    // covers the same region as the mask wins.
    const double imageArea = static_cast<double>(workingSize.area());
    for (Candidate& candidate : all)
    {
        if (pageMask)
        {
            candidate.score = 0.3 * candidate.support + 0.2 * (1.0 - candidate.cosine) +
                              0.5 * maskOverlap(candidate.quad, *pageMask);
        }
        else
        {
            const double sizeScore = std::min(1.0, candidate.area / (0.5 * imageArea));
            candidate.score = 0.5 * candidate.support + 0.25 * (1.0 - candidate.cosine) + 0.25 * sizeScore;
        }
    }

    DetectResult result;
    result.corners = fullFrameQuad(imageSize);
    result.usedPageMask = pageMask.has_value();
    const auto best = std::max_element(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) {
        return a.score < b.score;
    });
    if (best == all.end())
    {
        return result;
    }

    // Edge-based outlines follow the outer border of the dilated edges, about a pixel too far out:
    // move each side of the winner onto the thin edge next to it. Sides without one keep their place.
    Quad corners = best->quad;
    if (!best->onThinEdges)
    {
        const Quad snapped = snapToEdges(corners, maps.thin, kEdgeSnapRadius);
        if (isPlausible(snapped, minArea))
        {
            corners = snapped;
        }
    }

    result.found = true;
    result.confidence = std::clamp(best->score - (pageMask ? kMaskScoreOffset : 0.0), 0.0, 1.0);
    const float maxX = static_cast<float>(imageSize.width - 1);
    const float maxY = static_cast<float>(imageSize.height - 1);
    const float inverseScale = static_cast<float>(1.0 / scale);
    for (size_t i = 0; i < 4; ++i)
    {
        // Undo the resize (pixel centres: x_small = (x + 0.5) * scale - 0.5).
        const cv::Point2f point = (corners[i] + cv::Point2f(0.5f, 0.5f)) * inverseScale -
                                  cv::Point2f(0.5f, 0.5f);
        result.corners[i] = {std::clamp(point.x, 0.f, maxX), std::clamp(point.y, 0.f, maxY)};
    }
    return result;
}

DocumentDetector::DocumentDetector(const cv::Mat& image, const DetectOptions& options)
    : state_(std::make_unique<State>())
{
    detail::requireImage(image, "detectDocument");
    if (options.workingSize < 64)
    {
        throw Error("detectDocument: workingSize must be at least 64");
    }
    if (!(options.minAreaRatio >= 0.0 && options.minAreaRatio < 1.0))
    {
        throw Error("detectDocument: minAreaRatio must be in [0, 1)");
    }

    State& state = *state_;
    state.imageSize = image.size();
    state.scale = detail::downscaleFactor(image.size(), options.workingSize);
    cv::Mat small = image;
    if (state.scale < 1.0)
    {
        cv::resize(image, small, cv::Size(), state.scale, state.scale, cv::INTER_AREA);
    }
    state.workingSize = small.size();
    if (!options.pageMask.empty())
    {
        state.mask = prepareMask(options.pageMask, small.size());
    }

    state.maps = buildEdgeMaps(small);
    state.minArea = options.minAreaRatio * static_cast<double>(small.total());
    for (const cv::Mat& source : state.maps.sources)
    {
        collectCandidates(source, state.maps.evidence, state.minArea, state.candidates);
    }
}

DocumentDetector::~DocumentDetector() = default;
DocumentDetector::DocumentDetector(DocumentDetector&&) noexcept = default;
DocumentDetector& DocumentDetector::operator=(DocumentDetector&&) noexcept = default;

DetectResult DocumentDetector::result() const
{
    return state_->rank(state_->mask);
}

DetectResult DocumentDetector::resultWithPageMask(const cv::Mat& pageMask) const
{
    if (pageMask.empty())
    {
        return result();
    }
    return state_->rank(prepareMask(pageMask, state_->workingSize));
}

DetectResult detectDocument(const cv::Mat& image, const DetectOptions& options)
{
    return DocumentDetector(image, options).result();
}

} // namespace docscan
