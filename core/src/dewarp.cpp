// Flattening a curved page from its outline.
//
//   1. surface: the page is a generalized cylinder (a flat sheet bent around parallel straight
//      lines, the "rulings"), seen by a pinhole camera. Pose, height and bending are fitted to the
//      four traced sides by Levenberg-Marquardt. Walking along the surface in equal steps of arc
//      length is what removes the squeezing near a book's spine.
//   2. the fit never matches the outline exactly: the difference on the four sides is spread over
//      the page (Coons patch), so that the page border maps exactly onto the output border
//   3. resampling
//
// The model is described, with its assumptions and measurements, in docs/DEWARP.md.

#include "docscan/dewarp.hpp"

#include "docscan/geometry.hpp"
#include "image_utils.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <utility>
#include <vector>

namespace docscan
{
namespace
{

using Curve = std::vector<cv::Point2d>;
using Sides = std::array<Curve, 4>;

constexpr int kGrid = 65; // samples of the map along each output side

// ---- Curves -----------------------------------------------------------------------------------

std::vector<double> arcLengths(const Curve& curve)
{
    std::vector<double> length(curve.size(), 0.0);
    for (size_t i = 1; i < curve.size(); ++i)
    {
        length[i] = length[i - 1] + cv::norm(curve[i] - curve[i - 1]);
    }
    return length;
}

// `count` points at equal distances along a polyline, ends included.
Curve resample(const Curve& curve, int count)
{
    const std::vector<double> length = arcLengths(curve);
    Curve result;
    size_t segment = 1;
    for (int k = 0; k < count; ++k)
    {
        const double target = length.back() * k / (count - 1);
        while (segment + 1 < curve.size() && length[segment] < target)
        {
            ++segment;
        }
        const double span = std::max(1e-12, length[segment] - length[segment - 1]);
        const double t = std::clamp((target - length[segment - 1]) / span, 0.0, 1.0);
        result.push_back(curve[segment - 1] + (curve[segment] - curve[segment - 1]) * t);
    }
    return result;
}

struct Nearest
{
    cv::Point2d point;
    cv::Point2d normal; // unit normal of the curve there
};

Nearest nearestOn(const Curve& curve, cv::Point2d p)
{
    Nearest best;
    double bestDistance = -1.0;
    for (size_t i = 1; i < curve.size(); ++i)
    {
        const cv::Point2d d = curve[i] - curve[i - 1];
        const double squared = d.dot(d);
        if (squared <= 0.0)
        {
            continue;
        }
        const double t = std::clamp((p - curve[i - 1]).dot(d) / squared, 0.0, 1.0);
        const cv::Point2d q = curve[i - 1] + d * t;
        const double distance = (p - q).dot(p - q);
        if (bestDistance < 0.0 || distance < bestDistance)
        {
            bestDistance = distance;
            const double length = std::sqrt(squared);
            best = {q, {-d.y / length, d.x / length}};
        }
    }
    return best;
}

Curve reversed(Curve curve)
{
    std::reverse(curve.begin(), curve.end());
    return curve;
}

// ---- Coons patch ------------------------------------------------------------------------------

// Interpolates four border curves (top and bottom left to right, left and right downwards, all
// meeting in the corners) over the unit square.
cv::Point2d coons(const Curve& top, const Curve& bottom, const Curve& left, const Curve& right, int column,
                  int row)
{
    const double u = static_cast<double>(column) / static_cast<double>(top.size() - 1);
    const double v = static_cast<double>(row) / static_cast<double>(left.size() - 1);
    const cv::Point2d vertical = top[column] * (1 - v) + bottom[column] * v;
    const cv::Point2d horizontal = left[row] * (1 - u) + right[row] * u;
    const cv::Point2d corners = (top.front() * (1 - u) + top.back() * u) * (1 - v) +
                                (bottom.front() * (1 - u) + bottom.back() * u) * v;
    return vertical + horizontal - corners;
}

// ---- Cylinder model ---------------------------------------------------------------------------

// The focal length is unknown for an arbitrary photo; phones are near 0.75 times the longer image
// side. The flattened page depends little on it (docs/DEWARP.md).
constexpr double kFocal = 0.9;

constexpr int kKnots = 33;              // tangent angle samples along the bent direction
constexpr int kSteps = 64;              // integration steps along it (a multiple of kKnots - 1)
constexpr int kParameters = 7 + kKnots; // rotation 3, translation 3, log height 1, angles
constexpr int kCurveSamples = 33;
constexpr int kSideSamples = 9;
constexpr double kCornerWeight = 1.0;
constexpr double kSideWeight = 0.4;
constexpr double kSmoothness = 0.0015; // on the change of angle between knots, against image distances
constexpr double kAngleRidge = 0.002;
constexpr double kOutlier = 0.03; // distance to a side, relative to the size of the outline

using Parameters = std::array<double, kParameters>;

struct Cylinder
{
    Parameters p{};
    cv::Matx33d rotation;
    std::array<cv::Point2d, kSteps + 1> section; // (x, z) of the bent cross-section by arc length

    explicit Cylinder(const Parameters& parameters) : p(parameters)
    {
        // Rodrigues' formula.
        const cv::Vec3d w(p[0], p[1], p[2]);
        const double angle = cv::norm(w);
        const double a = angle > 1e-9 ? std::sin(angle) / angle : 1.0;
        const double b = angle > 1e-9 ? (1.0 - std::cos(angle)) / (angle * angle) : 0.5;
        const cv::Matx33d k(0, -w[2], w[1], w[2], 0, -w[0], -w[1], w[0], 0);
        rotation = cv::Matx33d::eye() + a * k + b * (k * k);

        // The sheet does not stretch: the section is the integral of its unit tangent.
        constexpr int kPerKnot = kSteps / (kKnots - 1);
        section[0] = {0.0, 0.0};
        for (int i = 0; i < kSteps; ++i)
        {
            const int knot = i / kPerKnot;
            const double t = (i % kPerKnot + 0.5) / kPerKnot;
            const double phi = p[7 + knot] * (1 - t) + p[8 + knot] * t;
            section[i + 1] = section[i] + cv::Point2d(std::cos(phi), std::sin(phi)) / kSteps;
        }
    }

    double height() const
    {
        return std::exp(p[6]);
    }

    // s in [0, 1] along the bent direction, v in [0, 1] along the rulings.
    cv::Point2d project(double s, double v) const
    {
        const double position = std::clamp(s, 0.0, 1.0) * kSteps;
        const int i = std::min(static_cast<int>(position), kSteps - 1);
        const cv::Point2d flat = section[i] + (section[i + 1] - section[i]) * (position - i);
        const cv::Vec3d q = rotation * cv::Vec3d(flat.x, v * height(), flat.y) + cv::Vec3d(p[3], p[4], p[5]);
        const double depth = std::max(q[2], 0.05);
        return {q[0] / depth, q[1] / depth};
    }
};

// Observed sides in normalized camera coordinates: top and bottom (bent) from left to right, left
// and right (rulings) downwards.
struct Observation
{
    Curve top, bottom, left, right;
    double size = 1.0; // of the outline, to make residuals relative
};

using Residuals = std::vector<double>;

void addPriors(const Parameters& p, Residuals& r)
{
    double mean = 0.0;
    for (int k = 0; k < kKnots; ++k)
    {
        mean += p[7 + k] / kKnots;
        r.push_back(kAngleRidge * p[7 + k]);
    }
    for (int k = 1; k < kKnots; ++k)
    {
        r.push_back(kSmoothness * (p[7 + k] - p[6 + k]));
    }
    r.push_back(0.1 * mean); // turning the section = turning the camera around the rulings: fix it
}

struct Contact // a model point and where the observed side is (frozen during one step)
{
    double s, v, weight;
    Nearest target;
};

std::vector<Contact> contacts(const Cylinder& model, const Observation& seen)
{
    std::vector<Contact> result;
    const auto add = [&](const Curve& curve, double s, double v, double weight) {
        const cv::Point2d p = model.project(s, v);
        const Nearest target = nearestOn(curve, p);
        // Huber weight: shadows and fingers make the traced side leave the real one in places.
        const double distance = std::abs((p - target.point).dot(target.normal)) / seen.size;
        const double trust = distance > kOutlier ? std::sqrt(kOutlier / distance) : 1.0;
        result.push_back({s, v, trust * weight / seen.size, target});
    };
    const double curveWeight = std::sqrt(1.0 / kCurveSamples);
    for (int i = 0; i < kCurveSamples; ++i)
    {
        const double s = static_cast<double>(i) / (kCurveSamples - 1);
        add(seen.top, s, 0.0, curveWeight);
        add(seen.bottom, s, 1.0, curveWeight);
    }
    const double sideWeight = kSideWeight * std::sqrt(1.0 / kSideSamples);
    for (int i = 0; i < kSideSamples; ++i)
    {
        const double v = (i + 1.0) / (kSideSamples + 1);
        add(seen.left, 0.0, v, sideWeight);
        add(seen.right, 1.0, v, sideWeight);
    }
    return result;
}

Residuals residuals(const Cylinder& model, const Observation& seen, const std::vector<Contact>& frozen)
{
    Residuals r;
    r.reserve(frozen.size() + 8 + 2 * kKnots);
    for (const Contact& c : frozen)
    {
        r.push_back(c.weight * (model.project(c.s, c.v) - c.target.point).dot(c.target.normal));
    }
    const auto corner = [&](double s, double v, cv::Point2d target) {
        const cv::Point2d d = (model.project(s, v) - target) * (kCornerWeight / seen.size);
        r.push_back(d.x);
        r.push_back(d.y);
    };
    corner(0, 0, seen.top.front());
    corner(1, 0, seen.top.back());
    corner(0, 1, seen.bottom.front());
    corner(1, 1, seen.bottom.back());
    addPriors(model.p, r);
    return r;
}

double costOf(const Cylinder& model, const Observation& seen)
{
    const Residuals r = residuals(model, seen, contacts(model, seen));
    return std::inner_product(r.begin(), r.end(), r.begin(), 0.0);
}

struct Fit
{
    Parameters p{};
    double cost = 1e9;
};

Fit levenbergMarquardt(const Observation& seen, Parameters p, int iterations)
{
    double cost = costOf(Cylinder(p), seen);
    double damping = 1e-3;
    for (int iteration = 0; iteration < iterations; ++iteration)
    {
        const Cylinder model(p);
        const std::vector<Contact> frozen = contacts(model, seen);
        const Residuals r = residuals(model, seen, frozen);
        cv::Mat jacobian(static_cast<int>(r.size()), kParameters, CV_64F);
        for (int j = 0; j < kParameters; ++j)
        {
            constexpr double kDelta = 1e-6;
            Parameters moved = p;
            moved[j] += kDelta;
            const Residuals next = residuals(Cylinder(moved), seen, frozen);
            for (size_t i = 0; i < r.size(); ++i)
            {
                jacobian.at<double>(static_cast<int>(i), j) = (next[i] - r[i]) / kDelta;
            }
        }
        const cv::Mat normal = jacobian.t() * jacobian;
        const cv::Mat gradient = jacobian.t() * cv::Mat(r);

        bool improved = false;
        double gain = 0.0;
        for (int attempt = 0; attempt < 6 && !improved; ++attempt)
        {
            cv::Mat damped = normal.clone();
            for (int j = 0; j < kParameters; ++j)
            {
                damped.at<double>(j, j) += damping * normal.at<double>(j, j) + 1e-12;
            }
            cv::Mat step;
            if (cv::solve(damped, gradient, step, cv::DECOMP_CHOLESKY))
            {
                Parameters next = p;
                for (int j = 0; j < kParameters; ++j)
                {
                    next[j] -= step.at<double>(j);
                }
                const double nextCost = costOf(Cylinder(next), seen);
                if (std::isfinite(nextCost) && nextCost < cost)
                {
                    gain = (cost - nextCost) / cost;
                    p = next;
                    cost = nextCost;
                    damping = std::max(damping * 0.2, 1e-9);
                    improved = true;
                }
            }
            if (!improved)
            {
                damping *= 8.0;
            }
        }
        if (!improved || gain < 1e-4)
        {
            break;
        }
    }
    return {p, cost};
}

// Pose of the flat rectangle that projects onto the four corners (Zhang 2000, for one view and a
// known camera).
Parameters flatPose(const Observation& seen)
{
    const std::vector<cv::Point2f> square = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const std::vector<cv::Point2f> corners = {seen.top.front(), seen.top.back(), seen.bottom.back(),
                                              seen.bottom.front()};
    const cv::Mat homography = cv::getPerspectiveTransform(square, corners);
    const auto column = [&](int c) {
        return cv::Vec3d(homography.at<double>(0, c), homography.at<double>(1, c), homography.at<double>(2, c));
    };
    const double scale = 1.0 / cv::norm(column(0));
    const cv::Vec3d x = column(0) * scale;
    cv::Vec3d y = column(1) * scale;
    const double height = std::clamp(cv::norm(y), 0.2, 5.0);
    y -= x * x.dot(y);
    y *= 1.0 / cv::norm(y);
    const cv::Vec3d z = x.cross(y);
    const cv::Vec3d t = column(2) * scale;

    // Rotation matrix -> rotation vector.
    const cv::Vec3d axis(y[2] - z[1], z[0] - x[2], x[1] - y[0]);
    const double trace = x[0] + y[1] + z[2];
    const double angle = std::acos(std::clamp((trace - 1.0) / 2.0, -1.0, 1.0));
    const double sine = std::sin(angle);
    const cv::Vec3d w = std::abs(sine) > 1e-6 ? axis * (angle / (2.0 * sine)) : axis * 0.5;

    Parameters p{};
    for (int i = 0; i < 3; ++i)
    {
        p[i] = w[i];
        p[3 + i] = t[i];
    }
    p[6] = std::log(height);
    return p;
}

Fit fitCylinder(const Observation& seen)
{
    // The same outline can come from a sheet bulging towards or away from the camera, which differ in
    // pose: start from both and from the flat sheet.
    const Parameters flat = flatPose(seen);
    Fit best;
    for (const double bulge : {0.0, 0.5, -0.5})
    {
        Parameters start = flat;
        for (int k = 0; k < kKnots; ++k)
        {
            start[7 + k] = bulge * (1.0 - 2.0 * k / (kKnots - 1));
        }
        const Fit fit = levenbergMarquardt(seen, start, 12);
        if (fit.cost < best.cost)
        {
            best = fit;
        }
    }
    return levenbergMarquardt(seen, best.p, 40);
}

// ---- Surface maps -----------------------------------------------------------------------------

struct Surface
{
    cv::Mat grid;       // CV_64FC2, kGrid x kGrid: output position -> normalized photo position
    double ratio = 0.0; // width / height of the flat page, 0 = unknown
    double cost = 1e9;
};

// Running median, then mean, of the differences along a side: narrow deviations of the traced side
// that the bent sheet does not explain are shadows, not paper. The ends (corners) stay.
Curve withoutSpikes(const Curve& gaps)
{
    constexpr int kMedian = 2; // half widths, in grid steps
    constexpr int kMean = 1;
    const int count = static_cast<int>(gaps.size());
    Curve medians(gaps);
    for (int i = 1; i + 1 < count; ++i)
    {
        const int reach = std::min({kMedian, i, count - 1 - i});
        std::vector<double> x;
        std::vector<double> y;
        for (int k = i - reach; k <= i + reach; ++k)
        {
            x.push_back(gaps[k].x);
            y.push_back(gaps[k].y);
        }
        std::nth_element(x.begin(), x.begin() + reach, x.end());
        std::nth_element(y.begin(), y.begin() + reach, y.end());
        medians[i] = {x[reach], y[reach]};
    }
    Curve result(medians);
    for (int i = 1; i + 1 < count; ++i)
    {
        const int reach = std::min({kMean, i, count - 1 - i});
        cv::Point2d sum;
        for (int k = i - reach; k <= i + reach; ++k)
        {
            sum += medians[k];
        }
        result[i] = sum / (2 * reach + 1);
    }
    return result;
}

// Moves the border of `grid` onto the traced sides and drags the inside along.
void snapToSides(cv::Mat& grid, const Curve& top, const Curve& bottom, const Curve& left, const Curve& right)
{
    const int last = kGrid - 1;
    const auto gaps = [&](const Curve& side, auto at) {
        Curve result;
        for (int i = 0; i < kGrid; ++i)
        {
            const cv::Point2d p = at(i);
            const cv::Point2d target = i == 0 ? side.front() : i == last ? side.back() : nearestOn(side, p).point;
            result.push_back(target - p);
        }
        return withoutSpikes(result);
    };
    const Curve t = gaps(top, [&](int i) { return grid.at<cv::Point2d>(0, i); });
    const Curve b = gaps(bottom, [&](int i) { return grid.at<cv::Point2d>(last, i); });
    const Curve l = gaps(left, [&](int i) { return grid.at<cv::Point2d>(i, 0); });
    const Curve r = gaps(right, [&](int i) { return grid.at<cv::Point2d>(i, last); });
    for (int row = 0; row < kGrid; ++row)
    {
        for (int column = 0; column < kGrid; ++column)
        {
            grid.at<cv::Point2d>(row, column) += coons(t, b, l, r, column, row);
        }
    }
}

Surface cylinderSurface(const Sides& sides)
{
    Surface best;
    for (const bool transposed : {false, true}) // bent along the width (a book) or along the height
    {
        // Swapping x and y turns one case into the other.
        const auto oriented = [&](Curve curve) {
            if (transposed)
            {
                for (cv::Point2d& p : curve)
                {
                    std::swap(p.x, p.y);
                }
            }
            return curve;
        };
        Observation seen;
        seen.top = oriented(transposed ? reversed(sides[3]) : sides[0]);
        seen.bottom = oriented(transposed ? sides[1] : reversed(sides[2]));
        seen.left = oriented(transposed ? sides[0] : reversed(sides[3]));
        seen.right = oriented(transposed ? reversed(sides[2]) : sides[1]);
        const std::vector<cv::Point2f> corners = {seen.top.front(), seen.top.back(), seen.bottom.back(),
                                                  seen.bottom.front()};
        seen.size = std::max(1e-6, std::sqrt(cv::contourArea(corners)));

        const Fit fit = fitCylinder(seen);
        if (fit.cost >= best.cost)
        {
            continue;
        }
        const Cylinder model(fit.p);
        best.cost = fit.cost;
        best.ratio = transposed ? model.height() : 1.0 / model.height();
        best.grid.create(kGrid, kGrid, CV_64FC2);
        for (int row = 0; row < kGrid; ++row)
        {
            for (int column = 0; column < kGrid; ++column)
            {
                const double u = static_cast<double>(column) / (kGrid - 1);
                const double v = static_cast<double>(row) / (kGrid - 1);
                const cv::Point2d p = transposed ? model.project(v, u) : model.project(u, v);
                best.grid.at<cv::Point2d>(row, column) = transposed ? cv::Point2d(p.y, p.x) : p;
            }
        }
    }
    return best;
}

// Coons patch in the plane where the four corners form a square, i.e. without the perspective of
// the corners.
Surface coonsSurface(const Sides& sides)
{
    const std::vector<cv::Point2f> square = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const std::vector<cv::Point2f> corners = {sides[0].front(), sides[1].front(), sides[2].front(),
                                              sides[3].front()};
    const cv::Mat toSquare = cv::getPerspectiveTransform(corners, square);
    const cv::Mat toPhoto = toSquare.inv();
    Sides flat;
    for (size_t i = 0; i < 4; ++i)
    {
        cv::perspectiveTransform(sides[i], flat[i], toSquare);
        flat[i] = resample(flat[i], kGrid);
    }
    const Curve bottom = reversed(flat[2]);
    const Curve left = reversed(flat[3]);
    Curve points;
    for (int row = 0; row < kGrid; ++row)
    {
        for (int column = 0; column < kGrid; ++column)
        {
            points.push_back(coons(flat[0], bottom, left, flat[1], column, row));
        }
    }
    Surface surface;
    Curve photo;
    cv::perspectiveTransform(points, photo, toPhoto);
    surface.grid = cv::Mat(photo, true).reshape(2, kGrid);
    return surface;
}

// ---- Resampling -------------------------------------------------------------------------------

// Bilinear interpolation of the grid at (u, v) in [0, 1]^2.
cv::Point2f gridAt(const cv::Mat& grid, double u, double v)
{
    const double x = std::clamp(u, 0.0, 1.0) * (grid.cols - 1);
    const double y = std::clamp(v, 0.0, 1.0) * (grid.rows - 1);
    const int c = std::min(static_cast<int>(x), grid.cols - 2);
    const int r = std::min(static_cast<int>(y), grid.rows - 2);
    const auto a = static_cast<float>(x - c);
    const auto b = static_cast<float>(y - r);
    const auto* upper = grid.ptr<cv::Point2f>(r);
    const auto* lower = grid.ptr<cv::Point2f>(r + 1);
    return (upper[c] * (1 - a) + upper[c + 1] * a) * (1 - b) + (lower[c] * (1 - a) + lower[c + 1] * a) * b;
}

cv::Mat resampleImage(const cv::Mat& image, const cv::Mat& grid, cv::Size size)
{
    // Only the part under the page is needed.
    const std::vector<cv::Point2f> points(grid.begin<cv::Point2f>(), grid.end<cv::Point2f>());
    cv::Rect box = cv::boundingRect(points);
    box = cv::Rect(box.x - 2, box.y - 2, box.width + 4, box.height + 4) & cv::Rect(0, 0, image.cols, image.rows);
    if (box.empty())
    {
        throw Error("dewarpDocument: the page lies outside the image");
    }
    cv::Mat region = image(box);

    // remap() samples without averaging: shrink first when the output is much smaller.
    double across = 0.0;
    double down = 0.0;
    const int middle = kGrid / 2;
    for (int i = 1; i < kGrid; ++i)
    {
        across += cv::norm(grid.at<cv::Point2f>(middle, i) - grid.at<cv::Point2f>(middle, i - 1));
        down += cv::norm(grid.at<cv::Point2f>(i, middle) - grid.at<cv::Point2f>(i - 1, middle));
    }
    const double shrink = std::max(size.width / std::max(across, 1.0), size.height / std::max(down, 1.0));
    double scaleX = 1.0;
    double scaleY = 1.0;
    if (shrink < 0.75)
    {
        cv::Mat reduced;
        cv::resize(region, reduced, cv::Size(), shrink, shrink, cv::INTER_AREA);
        scaleX = static_cast<double>(reduced.cols) / region.cols;
        scaleY = static_cast<double>(reduced.rows) / region.rows;
        region = reduced;
    }

    cv::Mat output(size, image.type());
    // In strips: the full map would need 8 bytes per output pixel.
    constexpr int kStrip = 64;
    cv::Mat map(std::min(kStrip, size.height), size.width, CV_32FC2);
    std::array<cv::Point2f, kGrid> nodes;
    for (int top = 0; top < size.height; top += kStrip)
    {
        const int rows = std::min(kStrip, size.height - top);
        for (int y = 0; y < rows; ++y)
        {
            const double v = static_cast<double>(top + y) / (size.height - 1);
            for (int c = 0; c < kGrid; ++c)
            {
                const cv::Point2f p = gridAt(grid, static_cast<double>(c) / (kGrid - 1), v);
                nodes[c] = {static_cast<float>((p.x - box.x + 0.5) * scaleX - 0.5),
                            static_cast<float>((p.y - box.y + 0.5) * scaleY - 0.5)};
            }
            auto* out = map.ptr<cv::Point2f>(y);
            const float perPixel = static_cast<float>(kGrid - 1) / static_cast<float>(size.width - 1);
            for (int x = 0; x < size.width; ++x)
            {
                const float position = static_cast<float>(x) * perPixel;
                const int c = std::min(static_cast<int>(position), kGrid - 2);
                out[x] = nodes[c] + (nodes[c + 1] - nodes[c]) * (position - static_cast<float>(c));
            }
        }
        cv::Mat strip = output.rowRange(top, top + rows);
        cv::remap(region, strip, map.rowRange(0, rows), cv::noArray(), cv::INTER_LINEAR, cv::BORDER_REPLICATE);
    }
    return output;
}

void requireValidOutline(const PageOutline& outline)
{
    Quad corners;
    for (size_t i = 0; i < 4; ++i)
    {
        const std::vector<cv::Point2f>& side = outline.sides[i];
        if (side.size() < 2)
        {
            throw Error("dewarpDocument: every side needs at least its two corners");
        }
        for (const cv::Point2f& p : side)
        {
            if (!std::isfinite(p.x) || !std::isfinite(p.y))
            {
                throw Error("dewarpDocument: the outline must consist of finite numbers");
            }
        }
        const std::vector<cv::Point2f>& next = outline.sides[(i + 1) % 4];
        if (next.empty() || cv::norm(side.back() - next.front()) > 1.0)
        {
            throw Error("dewarpDocument: each side must end where the next one starts");
        }
        corners[i] = side.front();
    }
    if (quadArea(corners) < 4.0 || !cv::isContourConvex(std::vector<cv::Point2f>(corners.begin(), corners.end())))
    {
        throw Error("dewarpDocument: the corners must form a convex quad with an area");
    }
}

} // namespace

DewarpMap computeDewarpMap(cv::Size imageSize, const PageOutline& outline, const DewarpOptions& options)
{
    if (imageSize.width < 1 || imageSize.height < 1)
    {
        throw Error("dewarpDocument: the image is empty");
    }
    requireValidOutline(outline);

    // Normalized camera coordinates: origin in the middle of the photo, focal length 1.
    const double focal = kFocal * std::max(imageSize.width, imageSize.height);
    const cv::Point2d centre(0.5 * (imageSize.width - 1), 0.5 * (imageSize.height - 1));
    Sides sides;
    std::array<double, 4> lengths{};
    for (size_t i = 0; i < 4; ++i)
    {
        Curve curve;
        for (const cv::Point2f& p : outline.sides[i])
        {
            curve.push_back((cv::Point2d(p) - centre) / focal);
        }
        lengths[i] = arcLengths(curve).back() * focal;
        sides[i] = resample(curve, kGrid);
    }
    for (size_t i = 0; i < 4; ++i)
    {
        sides[i].back() = sides[(i + 1) % 4].front();
    }

    Surface surface;
    if (options.model == SurfaceModel::Cylinder)
    {
        surface = cylinderSurface(sides);
    }
    if (surface.grid.empty()) // Coons asked for, or no fit at all
    {
        surface = coonsSurface(sides);
    }
    else
    {
        snapToSides(surface.grid, sides[0], reversed(sides[2]), reversed(sides[3]), sides[1]);
    }

    // Output size: as for a flat page, with lengths along the curved sides. The longer side is kept;
    // the other one follows from the fitted page when its proportions are believable.
    double width = std::max(lengths[0], lengths[2]);
    double height = std::max(lengths[1], lengths[3]);
    if (surface.ratio > 0.0)
    {
        const double measured = width / height;
        const double ratio = std::clamp(surface.ratio, measured / 1.5, measured * 1.5);
        if (width >= height)
        {
            height = width / ratio;
        }
        else
        {
            width = height * ratio;
        }
    }
    const auto w = static_cast<float>(width);
    const auto h = static_cast<float>(height);

    DewarpMap map;
    map.outputSize = computeOutputSize({cv::Point2f(0.f, 0.f), {w, 0.f}, {w, h}, {0.f, h}}, options);
    map.grid.create(kGrid, kGrid, CV_32FC2);
    for (int row = 0; row < kGrid; ++row)
    {
        for (int column = 0; column < kGrid; ++column)
        {
            map.grid.at<cv::Point2f>(row, column) = surface.grid.at<cv::Point2d>(row, column) * focal + centre;
        }
    }
    return map;
}

cv::Mat dewarpDocument(const cv::Mat& image, const PageOutline& outline, const DewarpOptions& options)
{
    detail::requireImage(image, "dewarpDocument");
    const DewarpMap map = computeDewarpMap(image.size(), outline, options);
    return resampleImage(image, map.grid, map.outputSize);
}

} // namespace docscan
