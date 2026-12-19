// Tracing the curved border of a page.
//
//   1. undo the perspective of the detected quad (with a margin around it), so that each side of
//      the page is roughly a horizontal line after a rotation by a multiple of 90 degrees
//   2. learn how paper and background look from the pixels inside and outside the quad
//      (colour histograms), giving every pixel a score in [-1, 1]
//   3. for each side, find the best path by dynamic programming: paper on one side of it,
//      background on the other, preferably along an image edge, without jumps
//   4. the corners are where neighbouring paths meet; repeat with the better quad

#include "docscan/dewarp.hpp"

#include "docscan/geometry.hpp"
#include "image_utils.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <utility>

namespace docscan
{
namespace
{

constexpr int kPageSide = 480;       // longest side of the rectified page while tracing (px)
constexpr double kMargin = 0.18;     // room around it, relative to the same side
constexpr int kPasses = 3;           // rectify -> trace -> better corners
constexpr float kEdgeReward = 7.f;   // an image edge is worth this many misclassified pixels
constexpr float kStepCost = 0.8f;    // times the squared movement between neighbouring columns
constexpr int kMaxStep = 3;
constexpr float kPositionPrior = 0.4f; // far inside the quad is paper, far outside is background...
constexpr double kPriorReach = 0.12;   // ...at this distance from its side, relative to kPageSide
constexpr float kOutsideScore = -0.5f; // what lies outside the photo counts as background
constexpr int kSamplesPerSide = 49;
constexpr double kStackReach = 0.11;    // pages below are looked for this deep, relative to the page
constexpr double kStackCoverage = 0.75; // part of the side along which their edge must be visible
constexpr double kStackStrength = 0.35; // and its mean strength
constexpr double kMinSupport = 0.5;  // mean edge strength below which a trace is not believed
constexpr double kClearSupport = 0.7; // see Traced::bend()
constexpr double kMaxTurning = 3.5;  // nor one with a side that changes direction more than this (rad)

using Curve = std::vector<cv::Point2f>;

struct Frame
{
    cv::Size page; // size of the rectified page
    int margin = 0;
    cv::Mat toImage; // rectified canvas -> photo, CV_64F 3x3
    cv::Mat color;   // rectified photo, BGR
    cv::Mat valid;   // 255 where the canvas shows the photo
};

Frame rectify(const cv::Mat& bgr, const Quad& quad)
{
    Frame frame;
    const double width = 0.5 * (cv::norm(quad[1] - quad[0]) + cv::norm(quad[2] - quad[3]));
    const double height = 0.5 * (cv::norm(quad[3] - quad[0]) + cv::norm(quad[2] - quad[1]));
    const double scale = kPageSide / std::max({width, height, 1.0});
    frame.page = {std::max(48, cvRound(width * scale)), std::max(48, cvRound(height * scale))};
    frame.margin = cvRound(kMargin * kPageSide);
    const auto m = static_cast<float>(frame.margin);
    const auto w = static_cast<float>(frame.page.width - 1);
    const auto h = static_cast<float>(frame.page.height - 1);
    const std::vector<cv::Point2f> canvas = {{m, m}, {m + w, m}, {m + w, m + h}, {m, m + h}};
    frame.toImage = cv::getPerspectiveTransform(canvas, std::vector<cv::Point2f>(quad.begin(), quad.end()));
    const cv::Size size(frame.page.width + 2 * frame.margin, frame.page.height + 2 * frame.margin);
    const int flags = cv::INTER_LINEAR | cv::WARP_INVERSE_MAP;
    cv::warpPerspective(bgr, frame.color, frame.toImage, size, flags, cv::BORDER_REPLICATE);
    const cv::Mat ones(bgr.size(), CV_8U, cv::Scalar(255));
    cv::warpPerspective(ones, frame.valid, frame.toImage, size, flags, cv::BORDER_CONSTANT, cv::Scalar(0));
    return frame;
}

// Log-likelihood ratio paper / background per pixel, squashed to [-1, 1].
cv::Mat paperScore(const cv::Mat& color, const cv::Mat& paper, const cv::Mat& background)
{
    constexpr int kBins = 16;
    constexpr int kShift = 4;
    const auto histogram = [&](const cv::Mat& mask) {
        cv::Mat counts(kBins * kBins, kBins, CV_32F, cv::Scalar(0));
        for (int y = 0; y < color.rows; ++y)
        {
            const auto* pixels = color.ptr<cv::Vec3b>(y);
            const auto* use = mask.ptr<uchar>(y);
            for (int x = 0; x < color.cols; ++x)
            {
                if (use[x] != 0)
                {
                    const cv::Vec3b& p = pixels[x];
                    counts.at<float>((p[0] >> kShift) * kBins + (p[1] >> kShift), p[2] >> kShift) += 1.f;
                }
            }
        }
        // Spread each count over the neighbouring bins along the three axes.
        for (const int stride : {1, kBins, kBins * kBins})
        {
            const cv::Mat source = counts.clone();
            const auto* in = source.ptr<float>();
            auto* out = counts.ptr<float>();
            for (int i = 0; i < kBins * kBins * kBins; ++i)
            {
                const int position = (i / stride) % kBins;
                const float before = position > 0 ? in[i - stride] : in[i];
                const float after = position < kBins - 1 ? in[i + stride] : in[i];
                out[i] = 0.25f * before + 0.5f * in[i] + 0.25f * after;
            }
        }
        const double total = std::max(1.0, cv::sum(counts)[0]);
        counts.convertTo(counts, CV_32F, 1.0 / total);
        return counts;
    };
    const cv::Mat inside = histogram(paper);
    const cv::Mat outside = histogram(background);
    cv::Mat table(inside.size(), CV_32F);
    for (int i = 0; i < kBins * kBins * kBins; ++i)
    {
        constexpr float kFloor = 2e-4f;
        const float ratio = std::log((inside.ptr<float>()[i] + kFloor) / (outside.ptr<float>()[i] + kFloor));
        table.ptr<float>()[i] = std::tanh(0.7f * ratio);
    }
    cv::Mat score(color.size(), CV_32F);
    for (int y = 0; y < color.rows; ++y)
    {
        const auto* pixels = color.ptr<cv::Vec3b>(y);
        auto* out = score.ptr<float>(y);
        for (int x = 0; x < color.cols; ++x)
        {
            const cv::Vec3b& p = pixels[x];
            out[x] = table.at<float>((p[0] >> kShift) * kBins + (p[1] >> kShift), p[2] >> kShift);
        }
    }
    return score;
}

// `side` is the size the page (or photo) has in the image.
cv::Mat withoutText(const cv::Mat& color, int side)
{
    const int kernel = detail::oddAtLeast(side / 60, 3);
    cv::Mat result;
    cv::morphologyEx(color, result, cv::MORPH_CLOSE, cv::getStructuringElement(cv::MORPH_RECT, {kernel, kernel}));
    return result;
}

// Strength in [0, 1] of horizontal edges, the strongest of the three colour channels.
cv::Mat horizontalEdges(const cv::Mat& color)
{
    cv::Mat smooth;
    cv::GaussianBlur(color, smooth, {5, 5}, 0);
    cv::Mat derivative;
    cv::Sobel(smooth, derivative, CV_32F, 0, 1, 3, 1.0 / 8.0);
    cv::Mat edges(color.size(), CV_32F);
    for (int y = 0; y < color.rows; ++y)
    {
        const auto* d = derivative.ptr<cv::Vec3f>(y);
        auto* out = edges.ptr<float>(y);
        for (int x = 0; x < color.cols; ++x)
        {
            const float strength = std::max({std::abs(d[x][0]), std::abs(d[x][1]), std::abs(d[x][2])});
            out[x] = strength / (strength + 6.f); // saturates: a faint edge still counts
        }
    }
    return edges;
}

// The upper border of the paper as y(x) for x in [from, to], by dynamic programming. `anchored`
// forces both ends to y = margin.
std::vector<float> upperBorder(const cv::Mat& score, const cv::Mat& edges, int margin, int pageHeight, int from,
                               int to, bool anchored)
{
    const int columns = to - from + 1;
    const int rows = margin + cvRound(0.4 * pageHeight);
    constexpr float kForbidden = 1e9f;
    std::vector<float> prior(rows);
    for (int y = 0; y < rows; ++y)
    {
        const double depth = (y - margin) / (kPriorReach * kPageSide);
        prior[y] = kPositionPrior * static_cast<float>(std::clamp(depth, -1.0, 1.0));
    }
    cv::Mat cost(rows, columns, CV_32F);
    for (int c = 0; c < columns; ++c)
    {
        const int x = from + c;
        // Unary cost of a border at y: paper above it, plus background below it.
        float below = 0.f;
        for (int y = rows - 1; y >= 0; --y)
        {
            below -= score.at<float>(y, x) + prior[y];
        }
        float above = 0.f;
        for (int y = 0; y < rows; ++y)
        {
            cost.at<float>(y, c) = above + below - kEdgeReward * edges.at<float>(y, x);
            above += score.at<float>(y, x) + prior[y];
            below += score.at<float>(y, x) + prior[y];
        }
        if (anchored && (c == 0 || c == columns - 1))
        {
            for (int y = 0; y < rows; ++y)
            {
                cost.at<float>(y, c) = y == margin ? 0.f : kForbidden;
            }
        }
    }

    cv::Mat from_(rows, columns, CV_8S, cv::Scalar(0));
    for (int c = 1; c < columns; ++c)
    {
        for (int y = 0; y < rows; ++y)
        {
            float best = std::numeric_limits<float>::max();
            int step = 0;
            for (int d = -kMaxStep; d <= kMaxStep; ++d)
            {
                const int previous = y + d;
                if (previous < 0 || previous >= rows)
                {
                    continue;
                }
                const float total = cost.at<float>(previous, c - 1) + kStepCost * static_cast<float>(d * d);
                if (total < best)
                {
                    best = total;
                    step = d;
                }
            }
            cost.at<float>(y, c) += best;
            from_.at<schar>(y, c) = static_cast<schar>(step);
        }
    }

    std::vector<float> border(columns);
    int y = 0;
    for (int candidate = 1; candidate < rows; ++candidate)
    {
        if (cost.at<float>(candidate, columns - 1) < cost.at<float>(y, columns - 1))
        {
            y = candidate;
        }
    }
    for (int c = columns - 1; c >= 0; --c)
    {
        border[c] = static_cast<float>(y);
        y += from_.at<schar>(y, c);
    }
    // Shadows at a spine look like background and pull the path into the page: no border runs that
    // steeply, so cut such spikes with a slope limit (a lower envelope of cones).
    if (!anchored)
    {
        constexpr float kSteepest = 2.5f;
        for (int c = 1; c < columns; ++c)
        {
            border[c] = std::min(border[c], border[c - 1] + kSteepest);
        }
        for (int c = columns - 2; c >= 0; --c)
        {
            border[c] = std::min(border[c], border[c + 1] + kSteepest);
        }
    }
    // Light smoothing: the path has whole-pixel steps.
    std::vector<float> smooth(border);
    for (int pass = 0; pass < 2; ++pass)
    {
        for (int c = 1; c + 1 < columns; ++c)
        {
            smooth[c] = 0.25f * border[c - 1] + 0.5f * border[c] + 0.25f * border[c + 1];
        }
        border = smooth;
    }
    return border;
}

// In a thick book the pages below stick out past the open page, as a fan of parallel edges just inside
// the border of the book. Moves the border to the innermost edge that runs along (nearly) the whole
// side; a margin, a figure or a block of text does not produce one.
std::vector<float> innermostEdge(const cv::Mat& edges, std::vector<float> border, int from, int depth)
{
    const int columns = static_cast<int>(border.size());
    const std::vector<float> outer = border;
    const int reach = cvRound(kStackReach * depth);
    for (;;)
    {
        // Offsets from the outer border, beyond the edge found last.
        std::vector<int> first(columns);
        for (int c = 0; c < columns; ++c)
        {
            first[c] = cvRound(border[c] - outer[c]) + 4;
        }
        constexpr float kForbidden = 1e9f;
        cv::Mat cost(reach, columns, CV_32F, cv::Scalar(kForbidden));
        cv::Mat steps(reach, columns, CV_8S, cv::Scalar(0));
        const auto strength = [&](int offset, int c) {
            const int row = cvRound(outer[c]) + offset;
            return row < edges.rows ? edges.at<float>(row, from + c) : 0.f;
        };
        for (int c = 0; c < columns; ++c)
        {
            for (int offset = first[c]; offset < reach; ++offset)
            {
                float best = c == 0 ? 0.f : kForbidden;
                for (int d = -1; c > 0 && d <= 1; ++d)
                {
                    const int previous = offset + d;
                    if (previous >= 0 && previous < reach)
                    {
                        const float total = cost.at<float>(previous, c - 1) + 0.15f * static_cast<float>(d * d);
                        if (total < best)
                        {
                            best = total;
                            steps.at<schar>(offset, c) = static_cast<schar>(d);
                        }
                    }
                }
                cost.at<float>(offset, c) = std::min(kForbidden, best - strength(offset, c));
            }
        }
        int offset = 0;
        for (int candidate = 1; candidate < reach; ++candidate)
        {
            if (cost.at<float>(candidate, columns - 1) < cost.at<float>(offset, columns - 1))
            {
                offset = candidate;
            }
        }
        if (cost.at<float>(offset, columns - 1) >= 0.f)
        {
            return border;
        }
        std::vector<float> next(columns);
        double sum = 0.0;
        int clear = 0;
        for (int c = columns - 1; c >= 0; --c)
        {
            next[c] = outer[c] + static_cast<float>(offset);
            const float s = strength(offset, c);
            sum += s;
            clear += s > 0.2f ? 1 : 0;
            offset += steps.at<schar>(offset, c);
        }
        if (clear < kStackCoverage * columns || sum < kStackStrength * columns)
        {
            return border;
        }
        border = next;
    }
}

// Canvas point of `point` in the canvas rotated by `turns` quarter turns (see traceSides).
cv::Point2f unrotate(cv::Point2f point, int turns, cv::Size canvas)
{
    const auto right = static_cast<float>(canvas.width - 1);
    const auto bottom = static_cast<float>(canvas.height - 1);
    switch (turns)
    {
    case 1: // the right side is on top (rotated counter-clockwise)
        return {right - point.y, point.x};
    case 2: // the bottom side is on top
        return {right - point.x, bottom - point.y};
    case 3: // the left side is on top (rotated clockwise)
        return {point.y, bottom - point.x};
    default:
        return point;
    }
}

cv::Mat turned(const cv::Mat& image, int turns)
{
    if (turns == 0)
    {
        return image;
    }
    cv::Mat result;
    constexpr int kCodes[] = {0, cv::ROTATE_90_COUNTERCLOCKWISE, cv::ROTATE_180, cv::ROTATE_90_CLOCKWISE};
    cv::rotate(image, result, kCodes[turns]);
    return result;
}

// Cuts the ends of a border (heights at consecutive columns) where it plunges: past the corner of the
// page there is no border left in this direction, and the path runs down along the neighbouring side.
// Returns the first and last column to keep.
std::pair<int, int> withoutPlunges(const std::vector<float>& border)
{
    constexpr float kSteep = 1.1f;
    constexpr int kSpan = 5;
    const int count = static_cast<int>(border.size());
    const int reach = count / 4;
    int first = 0;
    int last = count - 1;
    for (int c = 0; c < reach; ++c)
    {
        if (std::abs(border[c + kSpan] - border[c]) > kSteep * kSpan)
        {
            first = c + kSpan + 2;
        }
        if (std::abs(border[count - 1 - c - kSpan] - border[count - 1 - c]) > kSteep * kSpan)
        {
            last = count - 1 - c - kSpan - 2;
        }
    }
    return {first, last};
}

// The four sides in canvas coordinates, side i running from corner i to corner i + 1.
// `supports` gets the mean edge strength of each. `skipStack` cuts off the pages that stick
// out below the open one.
std::array<Curve, 4> traceSides(const Frame& frame, const cv::Mat& score, bool anchored, bool skipStack,
                                std::array<double, 4>& supports)
{
    std::array<Curve, 4> sides;
    supports.fill(1.0);
    for (int side = 0; side < 4; ++side)
    {
        const bool sideways = side % 2 == 1;
        const int length = sideways ? frame.page.height : frame.page.width;
        const int depth = sideways ? frame.page.width : frame.page.height;
        // The last few percent belong to the corners, where the neighbouring side interferes.
        const int inset = anchored ? 0 : std::max(2, length / 40);
        const int from = frame.margin + inset;
        const int to = frame.margin + length - 1 - inset;
        const cv::Mat edges = horizontalEdges(turned(frame.color, side));
        std::vector<float> border = upperBorder(turned(score, side), edges, frame.margin, depth, from, to, anchored);
        if (skipStack && side != 0)
        {
            border = innermostEdge(horizontalEdges(withoutText(turned(frame.color, side), 2 * kPageSide)), border,
                                   from, depth);
        }
        const auto [first, last] =
            anchored ? std::make_pair(0, static_cast<int>(border.size()) - 1) : withoutPlunges(border);
        const cv::Mat valid = turned(frame.valid, side);
        double strength = 0.0;
        int visible = 0;
        for (int c = first; c <= last; ++c)
        {
            const int row = cvRound(border[c]);
            if (row >= 3 && valid.at<uchar>(row - 3, from + c) != 0) // not where the photo ends
            {
                ++visible;
                strength += std::max({edges.at<float>(row - 1, from + c), edges.at<float>(row, from + c),
                                      edges.at<float>(row + 1, from + c)});
            }
            const cv::Point2f point(static_cast<float>(from + c), border[c]);
            sides[side].push_back(unrotate(point, side, frame.color.size()));
        }
        if (visible > 10)
        {
            supports[side] = strength / visible;
        }
    }
    return sides;
}

// Line through the end of a curve (its last or first tenth), as point + direction.
std::pair<cv::Point2f, cv::Point2f> endLine(const Curve& curve, bool atEnd)
{
    const size_t count = std::min(curve.size(), std::max<size_t>(8, curve.size() / 10));
    const Curve part(atEnd ? curve.end() - static_cast<std::ptrdiff_t>(count) : curve.begin(),
                     atEnd ? curve.end() : curve.begin() + static_cast<std::ptrdiff_t>(count));
    cv::Vec4f line;
    cv::fitLine(part, line, cv::DIST_HUBER, 0, 0.01, 0.01);
    return {{line[2], line[3]}, {line[0], line[1]}};
}

// The corner between two sides: where the end of one and the start of the next, extended, meet.
std::optional<cv::Point2f> meet(const Curve& before, const Curve& after)
{
    const auto [p, d] = endLine(before, true);
    const auto [q, e] = endLine(after, false);
    const float cross = d.cross(e);
    if (std::abs(cross) < 0.3f)
    {
        return std::nullopt;
    }
    return p + d * ((q - p).cross(e) / cross);
}

std::vector<cv::Point2f> transformed(const Curve& points, const cv::Mat& homography)
{
    std::vector<cv::Point2f> result;
    cv::perspectiveTransform(points, result, homography);
    return result;
}

// `count` points at equal distances along a polyline, ends included.
Curve resample(const Curve& curve, int count)
{
    std::vector<double> length(curve.size(), 0.0);
    for (size_t i = 1; i < curve.size(); ++i)
    {
        length[i] = length[i - 1] + cv::norm(curve[i] - curve[i - 1]);
    }
    Curve result;
    size_t segment = 1;
    for (int k = 0; k < count; ++k)
    {
        const double target = length.back() * k / (count - 1);
        while (segment + 1 < curve.size() && length[segment] < target)
        {
            ++segment;
        }
        const double span = std::max(1e-9, length[segment] - length[segment - 1]);
        const double t = std::clamp((target - length[segment - 1]) / span, 0.0, 1.0);
        result.push_back(curve[segment - 1] + (curve[segment] - curve[segment - 1]) * static_cast<float>(t));
    }
    return result;
}

// How far a side bulges from its chord, relative to the chord: 1.5 times the mean distance, which is the
// height of a parabolic arc. A local dent counts for less than with the largest distance.
double bulge(const Curve& side)
{
    const cv::Point2f chord = side.back() - side.front();
    const double length = cv::norm(chord);
    if (length <= 1.0)
    {
        return 0.0;
    }
    double sum = 0.0;
    for (const cv::Point2f& point : side)
    {
        sum += std::abs(static_cast<double>(chord.cross(point - side.front()))) / length;
    }
    return 1.5 * sum / static_cast<double>(side.size()) / length;
}

// Sum of the direction changes along a side, in radians. An arc or the two arches of an open book stay
// below 3; a trace that wanders over a patterned background does not.
double turning(const Curve& side)
{
    constexpr int kStride = 4;
    double sum = 0.0;
    for (size_t i = 2 * kStride; i < side.size(); i += kStride)
    {
        const cv::Point2f before = side[i - kStride] - side[i - 2 * kStride];
        const cv::Point2f after = side[i] - side[i - kStride];
        sum += std::abs(std::atan2(before.cross(after), before.dot(after)));
    }
    return sum;
}

struct Traced
{
    Quad corners{};
    std::array<Curve, 4> sides;
    std::array<double, 4> supports{}; // mean edge strength of each side

    double support() const
    {
        return *std::min_element(supports.begin(), supports.end());
    }

    // Bulge of the most bent side. Paper bends as a whole: when the opposite side is straight (which
    // happens, depending on the viewpoint), the bent one must be a clear edge, not a shadow.
    double bend() const
    {
        double largest = 0.0;
        for (size_t i = 0; i < 4; ++i)
        {
            const double own = bulge(sides[i]);
            if (supports[i] >= kClearSupport || bulge(sides[(i + 2) % 4]) >= 0.4 * own)
            {
                largest = std::max(largest, own);
            }
        }
        return largest;
    }

    bool believable(size_t side) const
    {
        return supports[side] >= kMinSupport && turning(sides[side]) <= kMaxTurning;
    }

    bool believable() const
    {
        return believable(0) && believable(1) && believable(2) && believable(3);
    }

    // For corners the user placed: the sides without a visible border (the spine, when only one page of
    // a book is wanted) are straight, the others keep their curve.
    void straightenDoubtfulSides()
    {
        for (size_t i = 0; i < 4; ++i)
        {
            if (!believable(i))
            {
                sides[i] = resample({corners[i], corners[(i + 1) % 4]}, kSamplesPerSide);
                supports[i] = kMinSupport;
            }
        }
    }
};

bool acceptable(const Quad& next, const Quad& start)
{
    return cv::isContourConvex(std::vector<cv::Point2f>(next.begin(), next.end())) &&
           quadArea(next) > 0.5 * quadArea(start);
}

// Traces the border of the page near `start`, in pixels of `bgr`. Nothing when there is no background
// to tell the page from, or the result is not a page.
std::optional<Traced> traceFrom(const cv::Mat& bgr, const Quad& start, bool anchored, double curvedThreshold)
{
    Traced result;
    Quad quad = start;
    for (int pass = 0; pass < (anchored ? 1 : kPasses + 1); ++pass)
    {
        const bool skipStack = pass == kPasses;
        if (skipStack && result.bend() < curvedThreshold)
        {
            break; // not a book
        }
        Frame frame = rectify(bgr, quad);
        // Closing removes the text, so that the inside of the page is one colour.
        frame.color = withoutText(frame.color, kPageSide);

        const cv::Rect page(frame.margin, frame.margin, frame.page.width, frame.page.height);
        const int inset = kPageSide / 14;
        const int outset = pass == 0 ? kPageSide / 10 : kPageSide / 16;
        cv::Mat paper(frame.color.size(), CV_8U, cv::Scalar(0));
        paper(cv::Rect(page.x + inset, page.y + inset, std::max(1, page.width - 2 * inset),
                       std::max(1, page.height - 2 * inset)))
            .setTo(255);
        cv::Mat background = frame.valid.clone();
        background(cv::Rect(page.x - outset, page.y - outset, page.width + 2 * outset, page.height + 2 * outset))
            .setTo(0);
        paper &= frame.valid;
        if (cv::countNonZero(background) < 200)
        {
            return std::nullopt; // the page fills the photo
        }
        cv::Mat score = paperScore(frame.color, paper, background);
        // A page that runs out of the photo ends where the photo ends.
        score.setTo(cv::Scalar(kOutsideScore), frame.valid == 0);

        std::array<double, 4> supports{};
        std::array<Curve, 4> sides = traceSides(frame, score, anchored, skipStack, supports);
        if (!skipStack) // the edge between two pages is naturally weaker than the one around the book
        {
            result.supports = supports;
        }
        if (!anchored)
        {
            Quad canvasCorners;
            for (int corner = 0; corner < 4; ++corner)
            {
                const std::optional<cv::Point2f> point = meet(sides[(corner + 3) % 4], sides[corner]);
                const cv::Point2f before(static_cast<float>(corner == 1 || corner == 2 ? page.br().x - 1 : page.x),
                                         static_cast<float>(corner >= 2 ? page.br().y - 1 : page.y));
                const bool believable = point && cv::norm(*point - before) < 0.25 * kPageSide;
                canvasCorners[corner] = believable ? *point : before;
            }
            const Curve moved = transformed(Curve(canvasCorners.begin(), canvasCorners.end()), frame.toImage);
            std::copy(moved.begin(), moved.end(), quad.begin());
            if (!acceptable(quad, start))
            {
                return skipStack ? std::make_optional(result) : std::nullopt;
            }
            for (int side = 0; side < 4; ++side)
            {
                // Drop what lies past the corners, then end exactly on them.
                const cv::Point2f a = canvasCorners[side];
                const cv::Point2f along = canvasCorners[(side + 1) % 4] - a;
                const double span = along.dot(along);
                Curve trimmed = {a};
                for (const cv::Point2f& point : sides[side])
                {
                    const double t = (point - a).dot(along) / span;
                    if (t > 0.01 && t < 0.99)
                    {
                        trimmed.push_back(point);
                    }
                }
                trimmed.push_back(a + along);
                sides[side] = trimmed;
            }
        }
        for (int side = 0; side < 4; ++side)
        {
            result.sides[side] = resample(transformed(sides[side], frame.toImage), kSamplesPerSide);
        }
    }
    result.corners = quad;
    return result;
}

// Largest quad whose corners are vertices of the convex hull of `contour`.
std::optional<Quad> largestQuad(const std::vector<cv::Point>& contour)
{
    std::vector<cv::Point> hull;
    cv::convexHull(contour, hull);
    std::vector<cv::Point> polygon;
    double tolerance = 0.005 * cv::arcLength(hull, true);
    do
    {
        cv::approxPolyDP(hull, polygon, tolerance, true);
        tolerance *= 1.3;
    } while (polygon.size() > 18);
    const size_t n = polygon.size();
    double largest = 0.0;
    std::vector<cv::Point2f> best;
    for (size_t a = 0; a < n; ++a)
    {
        for (size_t b = a + 1; b < n; ++b)
        {
            for (size_t c = b + 1; c < n; ++c)
            {
                for (size_t d = c + 1; d < n; ++d)
                {
                    const std::vector<cv::Point2f> quad = {polygon[a], polygon[b], polygon[c], polygon[d]};
                    const double area = cv::contourArea(quad);
                    if (area > largest)
                    {
                        largest = area;
                        best = quad;
                    }
                }
            }
        }
    }
    if (best.empty())
    {
        return std::nullopt;
    }
    return orderCorners(best);
}

// The detector looks for straight sides, so on an open book it may settle for one page (the spine
// is a straight edge) or a part of it. Looks for a clearly larger region of the same paper around
// the quad; background is what the border of the photo shows.
std::optional<Quad> widerPage(const cv::Mat& bgr, const Quad& quad)
{
    constexpr int kSide = 400;
    const double scale = detail::downscaleFactor(bgr.size(), kSide);
    cv::Mat small;
    cv::resize(bgr, small, cv::Size(), scale, scale, cv::INTER_AREA);
    small = withoutText(small, kSide);

    std::vector<cv::Point> corners;
    for (const cv::Point2f& corner : quad)
    {
        corners.emplace_back(cvRound(corner.x * scale), cvRound(corner.y * scale));
    }
    cv::Mat inside(small.size(), CV_8U, cv::Scalar(0));
    cv::fillConvexPoly(inside, corners, cv::Scalar(255));
    const int strip = kSide / 20;
    cv::Mat border(small.size(), CV_8U, cv::Scalar(255));
    border(cv::Rect(strip, strip, small.cols - 2 * strip, small.rows - 2 * strip)).setTo(0);

    // Two rounds: the second one knows the paper from the whole region the first one found.
    cv::Mat region = inside.clone();
    std::vector<cv::Point> contour;
    for (int round = 0; round < 2; ++round)
    {
        cv::Mat around;
        cv::dilate(region, around, cv::getStructuringElement(cv::MORPH_RECT, {2 * strip + 1, 2 * strip + 1}));
        cv::Mat background = round == 0 ? border.clone() : cv::Mat(small.size(), CV_8U, cv::Scalar(255));
        background.setTo(0, around);
        if (cv::countNonZero(background) < 200 || cv::countNonZero(region) < 200)
        {
            return std::nullopt;
        }
        cv::Mat mask = paperScore(small, region, background) > 0.1;
        mask.setTo(255, inside);
        // Drop specks, then bridge the shadow at the spine.
        cv::morphologyEx(mask, mask, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_RECT, {7, 7}));
        constexpr int kPad = kSide / 10;
        cv::copyMakeBorder(mask, mask, kPad, kPad, kPad, kPad, cv::BORDER_CONSTANT, cv::Scalar(0));
        cv::morphologyEx(mask, mask, cv::MORPH_CLOSE,
                         cv::getStructuringElement(cv::MORPH_ELLIPSE, {kSide / 14, kSide / 14}));
        mask = mask(cv::Rect(kPad, kPad, small.cols, small.rows)).clone();
        std::vector<std::vector<cv::Point>> contours;
        cv::findContours(mask, contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_NONE);
        const auto largest = std::max_element(contours.begin(), contours.end(), [](const auto& a, const auto& b) {
            return cv::contourArea(a) < cv::contourArea(b);
        });
        if (largest == contours.end())
        {
            return std::nullopt;
        }
        contour = *largest;
        region.setTo(0);
        cv::drawContours(region, std::vector<std::vector<cv::Point>>{contour}, 0, cv::Scalar(255), cv::FILLED);
    }
    const std::optional<Quad> wider = largestQuad(contour);
    if (!wider)
    {
        return std::nullopt;
    }
    // Believe it when the region is a filled quad that contains the first one and is clearly larger.
    cv::Mat filled(small.size(), CV_8U, cv::Scalar(0));
    cv::fillConvexPoly(filled, std::vector<cv::Point>(wider->begin(), wider->end()), cv::Scalar(255));
    const double area = cv::countNonZero(filled);
    const double common = cv::countNonZero(filled & region);
    const double regionArea = cv::countNonZero(region);
    const double insideArea = cv::countNonZero(inside);
    const double contained = cv::countNonZero(filled & inside);
    if (area < 1.15 * insideArea || contained < 0.85 * insideArea || common < 0.88 * area ||
        common < 0.85 * regionArea)
    {
        return std::nullopt;
    }
    Quad result = *wider;
    for (cv::Point2f& corner : result)
    {
        corner *= 1.0 / scale;
    }
    return result;
}

} // namespace

PageOutline straightOutline(const Quad& corners)
{
    PageOutline outline;
    outline.corners = corners;
    for (int side = 0; side < 4; ++side)
    {
        outline.sides[side] = {corners[side], corners[(side + 1) % 4]};
    }
    return outline;
}

CurveResult traceOutline(const cv::Mat& image, const Quad& corners, const CurveOptions& options)
{
    detail::requireImage(image, "traceOutline");
    for (const cv::Point2f& corner : corners)
    {
        if (!std::isfinite(corner.x) || !std::isfinite(corner.y))
        {
            throw Error("traceOutline: corners must be finite numbers");
        }
    }
    if (quadArea(corners) < 4.0)
    {
        throw Error("traceOutline: the corners do not enclose an area");
    }

    // A moderately sized copy keeps the rectification free of aliasing.
    const double scale = detail::downscaleFactor(image.size(), 1000);
    cv::Mat bgr = detail::toBgr(image);
    if (scale < 1.0)
    {
        cv::resize(bgr, bgr, cv::Size(), scale, scale, cv::INTER_AREA);
    }
    const cv::Point2f half(0.5f, 0.5f);
    Quad start;
    for (int i = 0; i < 4; ++i)
    {
        start[i] = (corners[i] + half) * static_cast<float>(scale) - half;
    }

    std::optional<Traced> traced;
    if (!options.fixedCorners)
    {
        if (const std::optional<Quad> wider = widerPage(bgr, start))
        {
            traced = traceFrom(bgr, *wider, false, options.curvedThreshold);
            if (traced && (!traced->believable() || traced->bend() < options.curvedThreshold))
            {
                traced.reset(); // not an open book: stay with what was detected
            }
        }
    }
    if (!traced)
    {
        traced = traceFrom(bgr, start, options.fixedCorners, options.curvedThreshold);
    }

    CurveResult result;
    result.outline = straightOutline(corners);
    if (!traced)
    {
        return result;
    }
    if (options.fixedCorners)
    {
        traced->straightenDoubtfulSides();
    }
    result.support = traced->support();
    if (!traced->believable())
    {
        return result;
    }
    for (int side = 0; side < 4; ++side)
    {
        Curve curve = traced->sides[side];
        for (cv::Point2f& point : curve)
        {
            point = (point + half) * static_cast<float>(1.0 / scale) - half;
        }
        result.outline.sides[side] = curve;
        result.outline.corners[side] = curve.front();
    }
    if (options.fixedCorners)
    {
        result.outline.corners = corners;
        for (int side = 0; side < 4; ++side)
        {
            result.outline.sides[side].front() = corners[side];
            result.outline.sides[side].back() = corners[(side + 1) % 4];
        }
    }
    result.bend = traced->bend();
    result.curved = result.bend >= options.curvedThreshold;
    return result;
}

} // namespace docscan
