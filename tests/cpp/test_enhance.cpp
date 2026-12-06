#include <docscan/enhance.hpp>

#include <gtest/gtest.h>

#include <opencv2/imgproc.hpp>

namespace docscan
{
namespace
{

// Paper lit from the left (bright -> dim, like a shadow) with dark text lines.
cv::Mat shadowedPage()
{
    cv::Mat page(400, 300, CV_8UC3);
    for (int x = 0; x < page.cols; ++x)
    {
        const uchar value = cv::saturate_cast<uchar>(250 - 110 * x / page.cols);
        page.col(x).setTo(cv::Scalar::all(value));
    }
    for (int y = 40; y < page.rows - 40; y += 30)
    {
        cv::line(page, {30, y}, {270, y}, cv::Scalar::all(30), 3);
    }
    return page;
}

TEST(Enhance, OutputFormats)
{
    const cv::Mat page = shadowedPage();

    const cv::Mat none = enhanceDocument(page, EnhanceMode::None);
    const cv::Mat gray = enhanceDocument(page, EnhanceMode::Gray);
    const cv::Mat bw = enhanceDocument(page, EnhanceMode::BlackWhite);
    const cv::Mat magic = enhanceDocument(page, EnhanceMode::MagicColor);

    for (const cv::Mat& output : {none, gray, bw, magic})
    {
        EXPECT_EQ(output.size(), page.size());
        EXPECT_EQ(output.depth(), CV_8U);
    }
    EXPECT_EQ(none.channels(), 3);
    EXPECT_EQ(gray.channels(), 1);
    EXPECT_EQ(bw.channels(), 1);
    EXPECT_EQ(magic.channels(), 3);

    // Black & white output only contains 0 and 255.
    EXPECT_EQ(cv::countNonZero(bw == 0) + cv::countNonZero(bw == 255), static_cast<int>(bw.total()));
}

TEST(Enhance, MagicColorRemovesShadow)
{
    const cv::Mat magic = enhanceDocument(shadowedPage(), EnhanceMode::MagicColor);
    cv::Mat gray;
    cv::cvtColor(magic, gray, cv::COLOR_BGR2GRAY);

    // A text-free band: the dim right side must become as white as the bright left side.
    const cv::Mat band = gray(cv::Rect(0, 0, gray.cols, 25));
    double minValue = 0;
    cv::minMaxLoc(band, &minValue);
    EXPECT_GT(minValue, 235.0);

    // Text stays dark.
    EXPECT_LT(gray.at<uchar>(40, 150), 80);
}

// The shadowed page with content larger than a stroke: a black bar, a dark "hair" disc and a navy
// band, the kind of areas magic color used to hollow out (white inside, dark border).
cv::Mat pageWithLargeContent()
{
    cv::Mat page = shadowedPage();
    cv::rectangle(page, {20, 300, 260, 60}, cv::Scalar::all(25), cv::FILLED);
    cv::circle(page, {80, 120}, 45, cv::Scalar(30, 32, 40), cv::FILLED);
    cv::rectangle(page, {150, 90, 130, 70}, cv::Scalar(120, 50, 25), cv::FILLED);
    return page;
}

TEST(Enhance, MagicColorKeepsLargeDarkAreasDark)
{
    const cv::Mat magic = enhanceDocument(pageWithLargeContent(), EnhanceMode::MagicColor);
    cv::Mat gray;
    cv::cvtColor(magic, gray, cv::COLOR_BGR2GRAY);

    // Dark all the way through: no white streak inside the bar or the disc.
    double maxValue = 0;
    cv::minMaxLoc(gray(cv::Rect(30, 310, 240, 40)), nullptr, &maxValue);
    EXPECT_LT(maxValue, 80.0);
    cv::minMaxLoc(gray(cv::Rect(55, 95, 50, 50)), nullptr, &maxValue);
    EXPECT_LT(maxValue, 80.0);

    // The navy band stays blue instead of fading to white.
    const cv::Scalar navy = cv::mean(magic(cv::Rect(170, 105, 90, 40)));
    EXPECT_GT(navy[0], navy[2] + 60.0);
    EXPECT_LT(navy[2], 80.0);

    // The paper around them is still flattened to white.
    double minValue = 0;
    cv::minMaxLoc(gray(cv::Rect(0, 0, gray.cols, 25)), &minValue);
    EXPECT_GT(minValue, 235.0);
}

TEST(Enhance, TinyImages)
{
    for (const cv::Size size : {cv::Size(1, 1), cv::Size(3, 2), cv::Size(600, 1), cv::Size(1, 600)})
    {
        const cv::Mat image(size, CV_8UC3, cv::Scalar(200, 180, 160));
        for (const EnhanceMode mode : {EnhanceMode::None, EnhanceMode::Gray, EnhanceMode::BlackWhite, EnhanceMode::MagicColor})
        {
            EXPECT_EQ(enhanceDocument(image, mode).size(), size);
        }
    }
}

TEST(Enhance, ParseMode)
{
    EXPECT_EQ(parseEnhanceMode("none"), EnhanceMode::None);
    EXPECT_EQ(parseEnhanceMode("gray"), EnhanceMode::Gray);
    EXPECT_EQ(parseEnhanceMode("bw"), EnhanceMode::BlackWhite);
    EXPECT_EQ(parseEnhanceMode("magic"), EnhanceMode::MagicColor);
    EXPECT_THROW(parseEnhanceMode("sepia"), Error);
}

} // namespace
} // namespace docscan
