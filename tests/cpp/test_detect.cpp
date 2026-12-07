#include "synthetic.hpp"

#include <docscan/detect.hpp>
#include <docscan/geometry.hpp>

#include <gtest/gtest.h>

#include <opencv2/imgproc.hpp>

namespace docscan
{
namespace
{

constexpr float kTolerance = 6.f; // pixels, on 1280x960 inputs

void expectCornersNear(const Quad& actual, const Quad& expected, float tolerance = kTolerance)
{
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_NEAR(actual[i].x, expected[i].x, tolerance) << "corner " << i;
        EXPECT_NEAR(actual[i].y, expected[i].y, tolerance) << "corner " << i;
    }
}

// Dark card with rounded corners on a light table, rotated by `angle` degrees.
// `truth` receives the virtual sharp corners of the card.
cv::Mat renderRoundedCard(cv::Size size, const cv::Rect& card, int radius, double angle, Quad& truth)
{
    cv::Mat flat(size, CV_8UC3, cv::Scalar(225, 225, 220));
    const cv::Scalar color(120, 60, 30);
    cv::rectangle(flat, cv::Rect(card.x + radius, card.y, card.width - 2 * radius, card.height), color,
                  cv::FILLED);
    cv::rectangle(flat, cv::Rect(card.x, card.y + radius, card.width, card.height - 2 * radius), color,
                  cv::FILLED);
    const int right = card.x + card.width - 1 - radius;
    const int bottom = card.y + card.height - 1 - radius;
    for (const cv::Point& center : {cv::Point(card.x + radius, card.y + radius), cv::Point(right, card.y + radius),
                                    cv::Point(right, bottom), cv::Point(card.x + radius, bottom)})
    {
        cv::circle(flat, center, radius, color, cv::FILLED, cv::LINE_AA);
    }

    const cv::Mat rotation =
        cv::getRotationMatrix2D(cv::Point2f(size.width / 2.f, size.height / 2.f), angle, 1.0);
    cv::Mat image;
    cv::warpAffine(flat, image, rotation, size, cv::INTER_LINEAR, cv::BORDER_REPLICATE);

    const float x0 = static_cast<float>(card.x);
    const float y0 = static_cast<float>(card.y);
    const float x1 = static_cast<float>(card.x + card.width - 1);
    const float y1 = static_cast<float>(card.y + card.height - 1);
    std::vector<cv::Point2f> corners = {{x0, y0}, {x1, y0}, {x1, y1}, {x0, y1}};
    cv::transform(corners, corners, rotation);
    truth = orderCorners(corners);
    return image;
}

TEST(Detect, FindsDocumentInPerspective)
{
    const Quad truth = {cv::Point2f(180, 120), cv::Point2f(1020, 160), cv::Point2f(1100, 840),
                        cv::Point2f(120, 780)};
    const cv::Mat image = test::renderDocument({1280, 960}, truth);

    const DetectResult result = detectDocument(image);

    ASSERT_TRUE(result.found);
    EXPECT_GT(result.confidence, 0.7);
    expectCornersNear(result.corners, truth);
}

TEST(Detect, EdgeCornersSitOnTheOutline)
{
    // The contours of the thickened edge maps lie about a working pixel (here 2 input pixels)
    // outside the page; snapping the winner onto the thin edges removes that bias.
    const Quad truth = {cv::Point2f(180, 120), cv::Point2f(1020, 160), cv::Point2f(1100, 840),
                        cv::Point2f(120, 780)};
    const cv::Mat image = test::renderDocument({1280, 960}, truth);

    const DetectResult result = detectDocument(image);

    ASSERT_TRUE(result.found);
    double meanError = 0.0;
    for (size_t i = 0; i < 4; ++i)
    {
        meanError += cv::norm(result.corners[i] - truth[i]) / 4.0;
    }
    EXPECT_LT(meanError, 1.5);
    EXPECT_LT(quadArea(result.corners), 1.01 * quadArea(truth)) << "outline larger than the page";
}

TEST(Detect, DocumentDetectorGivesTheSameResultsAsDetectDocument)
{
    const Quad page = {cv::Point2f(760, 260), cv::Point2f(1160, 280), cv::Point2f(1140, 820),
                       cv::Point2f(740, 800)};
    cv::Mat image = test::renderDocument({1280, 960}, page, cv::Scalar(215, 215, 215), cv::Scalar(190, 192, 195));
    cv::rectangle(image, cv::Rect(60, 120, 600, 720), cv::Scalar(30, 30, 35), cv::FILLED);
    DetectOptions withMask;
    withMask.pageMask = test::renderPageMask(image.size(), page, 256, 4.f);

    const DocumentDetector detector(image);
    const DetectResult first = detector.result();
    const DetectResult second = detector.resultWithPageMask(withMask.pageMask);
    const DetectResult expectedFirst = detectDocument(image);
    const DetectResult expectedSecond = detectDocument(image, withMask);

    EXPECT_EQ(first.found, expectedFirst.found);
    EXPECT_EQ(first.corners, expectedFirst.corners);
    EXPECT_EQ(first.confidence, expectedFirst.confidence);
    EXPECT_FALSE(first.usedPageMask);
    EXPECT_EQ(second.found, expectedSecond.found);
    EXPECT_EQ(second.corners, expectedSecond.corners);
    EXPECT_EQ(second.confidence, expectedSecond.confidence);
    EXPECT_TRUE(second.usedPageMask);
    expectCornersNear(second.corners, page);
    EXPECT_EQ(detector.result().corners, first.corners) << "adding a mask must not change the edge pass";
}

TEST(Detect, FindsRotatedCardWithRoundedCorners)
{
    Quad truth;
    const cv::Mat image = renderRoundedCard({1280, 960}, cv::Rect(340, 280, 600, 378), 30, 12.0, truth);

    const DetectResult result = detectDocument(image);

    ASSERT_TRUE(result.found);
    expectCornersNear(result.corners, truth);
}

TEST(Detect, AcceptsGrayAndBgraInput)
{
    const Quad truth = {cv::Point2f(200, 150), cv::Point2f(1000, 150), cv::Point2f(1000, 800),
                        cv::Point2f(200, 800)};
    const cv::Mat bgr = test::renderDocument({1280, 960}, truth);
    cv::Mat gray;
    cv::Mat bgra;
    cv::cvtColor(bgr, gray, cv::COLOR_BGR2GRAY);
    cv::cvtColor(bgr, bgra, cv::COLOR_BGR2BGRA);

    for (const cv::Mat& image : {gray, bgra})
    {
        const DetectResult result = detectDocument(image);
        ASSERT_TRUE(result.found) << "channels: " << image.channels();
        expectCornersNear(result.corners, truth);
    }
}

TEST(Detect, ReturnsFullFrameWhenNothingIsFound)
{
    const cv::Mat image(480, 640, CV_8UC3, cv::Scalar(128, 128, 128));

    const DetectResult result = detectDocument(image);

    EXPECT_FALSE(result.found);
    EXPECT_EQ(result.confidence, 0.0);
    EXPECT_EQ(result.corners, fullFrameQuad(image.size()));
}

// ---- with a page mask (docscan-ml) ----------------------------------------------------------------

TEST(Detect, PageMaskPicksThePageOverAStrongerOutline)
{
    // A low-contrast page next to a larger, high-contrast dark object (a laptop, a book cover):
    // edges alone prefer the object, the mask says where the page is.
    const Quad page = {cv::Point2f(760, 260), cv::Point2f(1160, 280), cv::Point2f(1140, 820),
                       cv::Point2f(740, 800)};
    cv::Mat image = test::renderDocument({1280, 960}, page, cv::Scalar(215, 215, 215), cv::Scalar(190, 192, 195));
    cv::rectangle(image, cv::Rect(60, 120, 600, 720), cv::Scalar(30, 30, 35), cv::FILLED);

    const DetectResult classical = detectDocument(image);
    ASSERT_TRUE(classical.found);
    EXPECT_GT(cv::norm(classical.corners[0] - page[0]), 100.0) << "the scene no longer fools edges alone";

    DetectOptions options;
    options.pageMask = test::renderPageMask(image.size(), page);
    const DetectResult result = detectDocument(image, options);

    ASSERT_TRUE(result.found);
    EXPECT_TRUE(result.usedPageMask);
    expectCornersNear(result.corners, page);
}

TEST(Detect, SnapsACoarsePageMaskToTheEdges)
{
    const Quad truth = {cv::Point2f(180, 120), cv::Point2f(1020, 160), cv::Point2f(1100, 840),
                        cv::Point2f(120, 780)};
    const cv::Mat image = test::renderDocument({1280, 960}, truth);

    // 64 x 64 mask, 8 px too large all around: the sides must come from the image edges.
    DetectOptions options;
    options.pageMask = test::renderPageMask(image.size(), truth, 64, 8.f);
    const DetectResult result = detectDocument(image, options);

    ASSERT_TRUE(result.found);
    EXPECT_TRUE(result.usedPageMask);
    expectCornersNear(result.corners, truth);
}

TEST(Detect, PageMaskBridgesOccludedSides)
{
    // Thick cables across every side break the page outline into pieces.
    const Quad truth = {cv::Point2f(300, 200), cv::Point2f(980, 230), cv::Point2f(950, 760),
                        cv::Point2f(330, 740)};
    cv::Mat image = test::renderDocument({1280, 960}, truth);
    cv::line(image, {0, 470}, {1280, 520}, cv::Scalar(20, 20, 20), 28, cv::LINE_AA);
    cv::line(image, {620, 0}, {700, 960}, cv::Scalar(20, 20, 20), 28, cv::LINE_AA);

    // The mask is 12 px too large: only snapping the visible parts of each side onto the image
    // edges brings the corners back.
    DetectOptions options;
    options.pageMask = test::renderPageMask(image.size(), truth, 256, 12.f);
    const DetectResult result = detectDocument(image, options);

    ASSERT_TRUE(result.found);
    expectCornersNear(result.corners, truth);
}

TEST(Detect, PageMaskWithACornerCutOffStillLeadsToThePage)
{
    // A dark object over one corner hides it from the image edges and from the model: both the
    // visible page and the mask are five-sided, and no four-point outline of either is a plausible
    // quad. The mask's bounding rectangle must still put the result on the page, not on the
    // stronger outline next to it (SmartDoc background 5: pens and cables over the page).
    const Quad page = {cv::Point2f(760, 260), cv::Point2f(1160, 280), cv::Point2f(1140, 820),
                       cv::Point2f(740, 800)};
    cv::Mat image = test::renderDocument({1280, 960}, page, cv::Scalar(215, 215, 215), cv::Scalar(190, 192, 195));
    cv::rectangle(image, cv::Rect(60, 120, 600, 720), cv::Scalar(30, 30, 35), cv::FILLED);

    // The corner cut off along the line from 85 % of the top side to 70 % of the left side.
    const cv::Point2f center = (page[0] + page[1] + page[2] + page[3]) * 0.25f;
    const std::vector<cv::Point2f> corner = {page[0] + (page[0] - center) * 0.3f, page[0] + (page[1] - page[0]) * 0.85f,
                                             page[0] + (page[3] - page[0]) * 0.7f};
    const auto scaled = [&](float sx, float sy) {
        std::vector<cv::Point> points;
        for (const cv::Point2f& p : corner)
        {
            points.emplace_back(cvRound(p.x * sx), cvRound(p.y * sy));
        }
        return points;
    };
    cv::fillConvexPoly(image, scaled(1.f, 1.f), cv::Scalar(40, 45, 50));
    const int size = 256;
    cv::Mat mask = test::renderPageMask(image.size(), page, size);
    cv::fillConvexPoly(mask, scaled(static_cast<float>(size) / image.cols, static_cast<float>(size) / image.rows),
                       cv::Scalar(0));

    DetectOptions options;
    options.pageMask = mask;
    const DetectResult result = detectDocument(image, options);

    ASSERT_TRUE(result.found);
    EXPECT_TRUE(result.usedPageMask);
    const cv::Point2f found = (result.corners[0] + result.corners[1] + result.corners[2] + result.corners[3]) * 0.25f;
    EXPECT_GE(cv::pointPolygonTest(std::vector<cv::Point2f>(page.begin(), page.end()), found, false), 0.0)
        << "result centred at " << found << ", outside the page";
}

TEST(Detect, EmptyPageMaskStillReportsEdgeCandidates)
{
    const Quad truth = {cv::Point2f(200, 150), cv::Point2f(1000, 150), cv::Point2f(1000, 800),
                        cv::Point2f(200, 800)};
    const cv::Mat image = test::renderDocument({1280, 960}, truth);

    DetectOptions options;
    options.pageMask = cv::Mat::zeros(64, 64, CV_8UC1);
    const DetectResult withEmptyMask = detectDocument(image, options);
    const DetectResult classical = detectDocument(image);

    ASSERT_TRUE(withEmptyMask.found);
    EXPECT_TRUE(withEmptyMask.usedPageMask);
    EXPECT_LT(withEmptyMask.confidence, classical.confidence) << "the model disagrees: lower confidence";
}

TEST(Detect, NeedsPageMaskOnlyForUncertainResults)
{
    DetectResult result;
    EXPECT_TRUE(needsPageMask(result)); // not found
    result.found = true;
    result.confidence = 0.9;
    EXPECT_FALSE(needsPageMask(result));
    result.confidence = 0.5;
    EXPECT_TRUE(needsPageMask(result));
    EXPECT_FALSE(needsPageMask(result, 0.4));
    result.usedPageMask = true;
    EXPECT_FALSE(needsPageMask(result)); // already had its mask
}

TEST(Detect, RejectsInvalidInput)
{
    EXPECT_THROW(detectDocument(cv::Mat()), Error);
    EXPECT_THROW(detectDocument(cv::Mat(100, 100, CV_32FC1, cv::Scalar(0))), Error);

    DetectOptions options;
    options.workingSize = 10;
    EXPECT_THROW(detectDocument(cv::Mat(100, 100, CV_8UC1, cv::Scalar(0)), options), Error);

    DetectOptions colorMask;
    colorMask.pageMask = cv::Mat(64, 64, CV_8UC3, cv::Scalar::all(255));
    EXPECT_THROW(detectDocument(cv::Mat(100, 100, CV_8UC1, cv::Scalar(0)), colorMask), Error);
}

} // namespace
} // namespace docscan
