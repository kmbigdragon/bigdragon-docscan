// docscan-ml page segmenter (ncnn) and the detect/segment cascade. Built when ncnn is available
// (npm run ncnn:native). Tests that need the shipped model skip when models/pageseg is missing.

#include "synthetic.hpp"

#include <docscan/cascade.hpp>
#include <docscan/geometry.hpp>

#include <gtest/gtest.h>

#include <opencv2/imgproc.hpp>

#include <filesystem>

namespace docscan
{
namespace
{

bool loadShippedModel(PageSegmenter& segmenter)
{
    return std::filesystem::exists(DOCSCAN_MODEL_DIR "/pageseg.ncnn.bin") && segmenter.loadFiles(DOCSCAN_MODEL_DIR);
}

double maskIoU(const cv::Mat& predicted, const cv::Mat& truth)
{
    const cv::Mat a = predicted > 127;
    const cv::Mat b = truth > 127;
    const double intersection = cv::countNonZero(a & b);
    const double union_ = cv::countNonZero(a | b);
    return union_ > 0 ? intersection / union_ : 1.0;
}

const Quad kPage = {cv::Point2f(260, 180), cv::Point2f(1000, 210), cv::Point2f(1060, 820), cv::Point2f(200, 780)};

TEST(Segmenter, ReportsLoadErrors)
{
    PageSegmenter segmenter;
    EXPECT_FALSE(segmenter.loaded());

    const char param[] = "not an ncnn model";
    const std::uint8_t bin[16] = {};
    EXPECT_FALSE(segmenter.load(param, sizeof(param) - 1, bin, sizeof(bin)));
    EXPECT_NE(segmenter.error().find(".param"), std::string::npos) << segmenter.error();

    EXPECT_FALSE(segmenter.loadFiles("no/such/model"));
    EXPECT_NE(segmenter.error().find("cannot read"), std::string::npos) << segmenter.error();

    PageMask mask;
    const std::uint8_t pixel[3] = {};
    EXPECT_FALSE(segmenter.segment(pixel, 1, 1, 0, PixelFormat::Rgb, mask));
    EXPECT_NE(segmenter.error().find("no model"), std::string::npos);
}

TEST(Segmenter, SegmentsASyntheticPage)
{
    PageSegmenter segmenter;
    if (!loadShippedModel(segmenter))
    {
        GTEST_SKIP() << "no model in " DOCSCAN_MODEL_DIR;
    }
    const cv::Mat image = test::renderDocument({1280, 960}, kPage);

    const cv::Mat mask = segmentPage(segmenter, image);

    ASSERT_EQ(mask.type(), CV_8UC1);
    ASSERT_EQ(mask.size(), cv::Size(segmenter.inputSize(), segmenter.inputSize()));
    EXPECT_GT(maskIoU(mask, test::renderPageMask(image.size(), kPage, segmenter.inputSize())), 0.85);
}

TEST(Segmenter, AllPixelFormatsGiveTheSameMask)
{
    PageSegmenter segmenter;
    if (!loadShippedModel(segmenter))
    {
        GTEST_SKIP() << "no model in " DOCSCAN_MODEL_DIR;
    }
    const cv::Mat bgr = test::renderDocument({640, 480}, {cv::Point2f(130, 90), cv::Point2f(500, 105),
                                                          cv::Point2f(530, 410), cv::Point2f(100, 390)});
    cv::Mat rgba;
    cv::Mat bgra;
    cv::cvtColor(bgr, rgba, cv::COLOR_BGR2RGBA);
    cv::cvtColor(bgr, bgra, cv::COLOR_BGR2BGRA);

    PageMask fromBgr;
    PageMask fromRgba;
    ASSERT_TRUE(segmenter.segment(bgr.data, bgr.cols, bgr.rows, bgr.step[0], PixelFormat::Bgr, fromBgr));
    ASSERT_TRUE(segmenter.segment(rgba.data, rgba.cols, rgba.rows, 0, PixelFormat::Rgba, fromRgba));
    EXPECT_EQ(fromBgr.data, fromRgba.data);
    EXPECT_EQ(segmentPage(segmenter, bgra).total(), fromBgr.data.size());

    // A region of interest: rows are not contiguous, the stride says how far apart they are.
    const cv::Mat padded = cv::Mat::zeros(bgr.rows, bgr.cols + 16, CV_8UC3);
    bgr.copyTo(padded(cv::Rect(0, 0, bgr.cols, bgr.rows)));
    PageMask fromRoi;
    const cv::Mat roi = padded(cv::Rect(0, 0, bgr.cols, bgr.rows));
    ASSERT_TRUE(segmenter.segment(roi.data, roi.cols, roi.rows, roi.step[0], PixelFormat::Bgr, fromRoi));
    EXPECT_EQ(fromRoi.data, fromBgr.data);
}

TEST(Cascade, RunsTheModelOnlyWhenUnsure)
{
    PageSegmenter segmenter;
    if (!loadShippedModel(segmenter))
    {
        GTEST_SKIP() << "no model in " DOCSCAN_MODEL_DIR;
    }
    const cv::Mat image = test::renderDocument({1280, 960}, kPage);

    CascadeInfo confident;
    const DetectResult easy = detectDocumentCascade(image, {}, segmenter, kPageMaskThreshold, &confident);
    EXPECT_TRUE(easy.found);
    EXPECT_FALSE(confident.segmented) << "a clean page needs no model";
    EXPECT_FALSE(easy.usedPageMask);

    CascadeInfo always;
    const DetectResult forced = detectDocumentCascade(image, {}, segmenter, 2.0, &always);
    EXPECT_TRUE(always.segmented);
    EXPECT_TRUE(forced.usedPageMask);
    ASSERT_TRUE(forced.found);
    for (size_t i = 0; i < 4; ++i)
    {
        EXPECT_LT(cv::norm(forced.corners[i] - kPage[i]), 8.0) << "corner " << i;
    }
}

} // namespace
} // namespace docscan
