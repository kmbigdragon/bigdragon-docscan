#include "synthetic.hpp"

#include <docscan/dewarp.hpp>
#include <docscan/geometry.hpp>
#include <docscan/scan.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>

namespace docscan
{
namespace
{

/// A page bent like one half of an open book, seen by a tilted pinhole camera: the ground truth for
/// the traced outline and for the dewarping map.
class BentPage
{
public:
    static constexpr float kWidth = 1.4f; // of the flat page; its height is 1

    /// `strength` is the steepest angle of the paper, in radians; 0 gives a flat page.
    explicit BentPage(double strength = 0.9)
    {
        // Integrate the tangent angle along the page: the arc length is exact by construction.
        cv::Point2d p(0.0, 0.0);
        profile_.push_back(p);
        for (int i = 0; i < kSteps; ++i)
        {
            const double s = (i + 0.5) / kSteps;
            const double angle = strength * std::cos(CV_PI * s) * (1.0 - 0.5 * s);
            p += cv::Point2d(std::cos(angle), std::sin(angle)) * (kWidth / kSteps);
            profile_.push_back(p);
        }
    }

    /// Photo position of the point at (u, v) in [0, 1]^2 of the flat page.
    cv::Point2f at(double u, double v) const
    {
        const cv::Point2d& p = profile_[static_cast<size_t>(std::lround(u * kSteps))];
        const double x = p.x - profile_.back().x / 2;
        const double y = v - 0.5;
        const double z = -p.y; // the bulge points to the camera
        const double tilt = 0.6;
        const double yc = y * std::cos(tilt) + z * std::sin(tilt);
        const double zc = -y * std::sin(tilt) + z * std::cos(tilt) + 2.1;
        return {static_cast<float>(640 + 1150 * x / zc), static_cast<float>(480 + 1150 * yc / zc)};
    }

    PageOutline outline() const
    {
        PageOutline result;
        constexpr int count = 60;
        for (int i = 0; i <= count; ++i)
        {
            const double t = static_cast<double>(i) / count;
            result.sides[0].push_back(at(t, 0));
            result.sides[1].push_back(at(1, t));
            result.sides[2].push_back(at(1 - t, 1));
            result.sides[3].push_back(at(0, 1 - t));
        }
        for (int i = 0; i < 4; ++i)
        {
            result.corners[i] = result.sides[i].front();
        }
        return result;
    }

    cv::Mat render() const
    {
        cv::Mat image(960, 1280, CV_8UC3, cv::Scalar(70, 80, 90));
        std::vector<cv::Point> border;
        for (const std::vector<cv::Point2f>& side : outline().sides)
        {
            for (const cv::Point2f& p : side)
            {
                border.emplace_back(cvRound(p.x), cvRound(p.y));
            }
        }
        cv::fillPoly(image, std::vector<std::vector<cv::Point>>{border}, cv::Scalar::all(235), cv::LINE_AA);
        for (double v = 0.12; v < 0.9; v += 0.06)
        {
            std::vector<cv::Point> line;
            for (double u = 0.08; u < 0.92; u += 0.01)
            {
                const cv::Point2f p = at(u, v);
                line.emplace_back(cvRound(p.x), cvRound(p.y));
            }
            cv::polylines(image, line, false, cv::Scalar::all(40), 4, cv::LINE_AA);
        }
        return image;
    }

    /// Mean distance, in photo pixels, between a map and the truth.
    double meanError(const DewarpMap& map) const
    {
        double sum = 0.0;
        for (int r = 0; r < map.grid.rows; ++r)
        {
            for (int c = 0; c < map.grid.cols; ++c)
            {
                const cv::Point2f truth =
                    at(static_cast<double>(c) / (map.grid.cols - 1), static_cast<double>(r) / (map.grid.rows - 1));
                sum += cv::norm(map.grid.at<cv::Point2f>(r, c) - truth);
            }
        }
        return sum / static_cast<double>(map.grid.total());
    }

private:
    static constexpr int kSteps = 1000;
    std::vector<cv::Point2d> profile_;
};

double distanceToOutline(const cv::Point2f& p, const PageOutline& outline)
{
    double best = 1e9;
    for (const std::vector<cv::Point2f>& side : outline.sides)
    {
        best = std::min(best, std::abs(cv::pointPolygonTest(side, p, true)));
    }
    return best;
}

const Quad kFlatPage = {cv::Point2f(180, 120), cv::Point2f(1020, 160), cv::Point2f(1100, 840),
                        cv::Point2f(120, 780)};

TEST(Trace, FollowsACurvedBorder)
{
    const BentPage page;
    const PageOutline truth = page.outline();

    const CurveResult traced = traceOutline(page.render(), truth.corners);

    EXPECT_TRUE(traced.curved);
    EXPECT_GT(traced.support, 0.5);
    for (const std::vector<cv::Point2f>& side : traced.outline.sides)
    {
        for (const cv::Point2f& p : side)
        {
            EXPECT_LT(distanceToOutline(p, truth), 8.0) << p;
        }
    }
}

TEST(Trace, SidesShareTheCorners)
{
    const BentPage page;
    const CurveResult traced = traceOutline(page.render(), page.outline().corners);

    for (int i = 0; i < 4; ++i)
    {
        const std::vector<cv::Point2f>& side = traced.outline.sides[i];
        ASSERT_GE(side.size(), 2u);
        EXPECT_LT(cv::norm(side.front() - traced.outline.corners[i]), 1e-3);
        EXPECT_LT(cv::norm(side.back() - traced.outline.corners[(i + 1) % 4]), 1e-3);
    }
}

TEST(Trace, FlatPageIsNotCurved)
{
    const CurveResult traced = traceOutline(test::renderDocument({1280, 960}, kFlatPage), kFlatPage);
    EXPECT_FALSE(traced.curved);
    EXPECT_LT(traced.bend, kCurvedThreshold);
}

TEST(Trace, NothingToFollowGivesTheStraightOutline)
{
    const cv::Mat blank(480, 640, CV_8UC3, cv::Scalar::all(128));
    const Quad quad = {cv::Point2f(100, 100), cv::Point2f(500, 100), cv::Point2f(500, 400),
                       cv::Point2f(100, 400)};

    const CurveResult traced = traceOutline(blank, quad);

    EXPECT_FALSE(traced.curved);
    EXPECT_EQ(traced.bend, 0.0);
    EXPECT_EQ(traced.outline.corners, quad);
}

TEST(Trace, KeepsFixedCorners)
{
    const BentPage page;
    Quad corners = page.outline().corners;
    corners[0] += cv::Point2f(6, 5);
    CurveOptions options;
    options.fixedCorners = true;

    const CurveResult traced = traceOutline(page.render(), corners, options);

    EXPECT_TRUE(traced.curved);
    for (int i = 0; i < 4; ++i)
    {
        EXPECT_LT(cv::norm(traced.outline.corners[i] - corners[i]), 1e-3);
    }
}

TEST(Dewarp, RecoversABentPage)
{
    const BentPage page;
    const cv::Size photo(1280, 960);

    DewarpOptions coons;
    coons.model = SurfaceModel::Coons;
    const double flat = page.meanError(computeDewarpMap(photo, straightOutline(page.outline().corners)));
    const double interpolated = page.meanError(computeDewarpMap(photo, page.outline(), coons));
    const double cylinder = page.meanError(computeDewarpMap(photo, page.outline()));

    EXPECT_LT(cylinder, 6.0); // of a page about 650 px high
    EXPECT_LT(cylinder, 0.5 * interpolated);
    EXPECT_LT(cylinder, 0.2 * flat);
}

TEST(Dewarp, FlatPageMatchesTheHomography)
{
    const BentPage page(0.0);
    const PageOutline outline = page.outline();

    const DewarpMap map = computeDewarpMap({1280, 960}, outline);

    EXPECT_LT(page.meanError(map), 2.0);
    const double aspect = static_cast<double>(map.outputSize.width) / map.outputSize.height;
    EXPECT_NEAR(aspect, BentPage::kWidth, 0.15);
}

TEST(Dewarp, KeepsChannelsAndLimitsSize)
{
    const BentPage page;
    cv::Mat rgba;
    cv::cvtColor(page.render(), rgba, cv::COLOR_BGR2RGBA);
    DewarpOptions options;
    options.maxOutputSize = 300;

    const cv::Mat output = dewarpDocument(rgba, page.outline(), options);

    EXPECT_EQ(output.type(), CV_8UC4);
    EXPECT_EQ(std::max(output.cols, output.rows), 300);
}

TEST(Dewarp, RejectsInvalidOutlines)
{
    const cv::Mat image(100, 100, CV_8UC3, cv::Scalar::all(0));
    EXPECT_THROW(dewarpDocument(cv::Mat(), straightOutline(kFlatPage)), Error);
    EXPECT_THROW(dewarpDocument(image, PageOutline{}), Error);
    PageOutline broken = straightOutline(fullFrameQuad(image.size()));
    broken.sides[2].front().x = std::nanf("");
    EXPECT_THROW(dewarpDocument(image, broken), Error);
    EXPECT_THROW(traceOutline(cv::Mat(), kFlatPage), Error);
}

TEST(Scan, FlattensCurvedPagesWhenAsked)
{
    const BentPage page(0.35); // the edge detector alone loses pages bent much more than this
    const cv::Mat image = page.render();

    ScanOptions options;
    EXPECT_FALSE(scanDocument(image, options).dewarped); // off by default

    options.dewarp = DewarpMode::Auto;
    const ScanResult bent = scanDocument(image, options);
    ASSERT_TRUE(bent.detection.found);
    EXPECT_TRUE(bent.dewarped);

    const BentPage strong; // found by a segmentation model, or by the user
    ScanOptions given = options;
    given.detection.emplace();
    given.detection->found = true;
    given.detection->corners = strong.outline().corners;
    given.curve.fixedCorners = true;
    const ScanResult placed = scanDocument(strong.render(), given);
    EXPECT_TRUE(placed.dewarped);
    EXPECT_EQ(placed.detection.corners, given.detection->corners);

    const cv::Mat flat = test::renderDocument({1280, 960}, kFlatPage);
    EXPECT_FALSE(scanDocument(flat, options).dewarped);
    options.dewarp = DewarpMode::Always;
    EXPECT_TRUE(scanDocument(flat, options).dewarped);

    EXPECT_THROW(parseDewarpMode("sometimes"), Error);
}

} // namespace
} // namespace docscan
