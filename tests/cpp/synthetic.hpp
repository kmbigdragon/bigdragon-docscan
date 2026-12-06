#pragma once

// Synthetic test images with known ground truth, so tests need no fixture files.

#include <docscan/types.hpp>

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <vector>

namespace docscan::test
{

/// Light "page" with dark text lines at `corners`, on a darker, slightly noisy background.
inline cv::Mat renderDocument(cv::Size size, const Quad& corners,
                              const cv::Scalar& paper = cv::Scalar(235, 235, 235),
                              const cv::Scalar& background = cv::Scalar(70, 80, 90))
{
    cv::Mat image(size, CV_8UC3, background);
    cv::Mat noise(size, CV_8UC3);
    cv::randu(noise, cv::Scalar::all(0), cv::Scalar::all(12));
    image += noise;

    std::vector<cv::Point> outline;
    for (const cv::Point2f& corner : corners)
    {
        outline.emplace_back(cvRound(corner.x), cvRound(corner.y));
    }
    cv::fillConvexPoly(image, outline, paper, cv::LINE_AA);

    // Text lines are drawn in page coordinates [0, 1]^2 and projected with the page homography.
    const std::vector<cv::Point2f> unit = {{0.f, 0.f}, {1.f, 0.f}, {1.f, 1.f}, {0.f, 1.f}};
    const cv::Mat homography =
        cv::getPerspectiveTransform(unit, std::vector<cv::Point2f>(corners.begin(), corners.end()));
    const int thickness = std::max(1, size.width / 250);
    int line = 0;
    for (float y = 0.12f; y < 0.9f; y += 0.06f, ++line)
    {
        const float end = line % 4 == 3 ? 0.55f : 0.9f;
        const std::vector<cv::Point2f> segment = {{0.1f, y}, {end, y}};
        std::vector<cv::Point2f> projected;
        cv::perspectiveTransform(segment, projected, homography);
        cv::line(image, projected[0], projected[1], cv::Scalar(40, 40, 40), thickness, cv::LINE_AA);
    }
    return image;
}

/// What a segmentation model returns for `corners`: a coarse (size x size) page-probability map of
/// the whole image, optionally grown by `grow` image pixels to simulate an imprecise boundary.
inline cv::Mat renderPageMask(cv::Size imageSize, const Quad& corners, int size = 64, float grow = 0.f)
{
    cv::Point2f center(0.f, 0.f);
    for (const cv::Point2f& corner : corners)
    {
        center += corner * 0.25f;
    }
    std::vector<cv::Point> points;
    const float sx = static_cast<float>(size) / imageSize.width;
    const float sy = static_cast<float>(size) / imageSize.height;
    for (const cv::Point2f& corner : corners)
    {
        const cv::Point2f away = corner - center;
        const cv::Point2f grown = corner + away * (grow / static_cast<float>(cv::norm(away)));
        // 4 fractional bits, see fillConvexPoly's `shift`.
        points.emplace_back(cvRound(grown.x * sx * 16.f), cvRound(grown.y * sy * 16.f));
    }
    cv::Mat mask = cv::Mat::zeros(size, size, CV_8UC1);
    cv::fillConvexPoly(mask, points, cv::Scalar(255), cv::LINE_AA, 4);
    return mask;
}

} // namespace docscan::test
