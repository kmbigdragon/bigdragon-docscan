#include "docscan/enhance.hpp"

#include "image_utils.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace docscan
{
namespace
{

// Lighting varies slowly, so the background is estimated on a copy this small.
constexpr int kBackgroundSide = 512;

// Paper weight (magic color): a stroke-free background darker than kDarkLow x the paper color is
// content (hair, a black bar, a dark photo), brighter than kDarkHigh x is paper, possibly in a
// shadow; in between, a smooth mix. Shadows dim all channels alike, so a background whose weakest
// channel is under kChromaLow x its strongest (relative to the paper color) is colored content.
constexpr double kDarkLow = 0.25;
constexpr double kDarkHigh = 0.45;
constexpr double kChromaLow = 0.55;
constexpr double kChromaHigh = 0.8;
// The paper color is this percentile of the stroke-free background: paper is the brightest large area.
constexpr double kPaperPercentile = 0.9;
// Only pixels that are surely paper fill the content areas: weight^kFillSharpness.
constexpr double kFillSharpness = 4.0;
// A coarse pyramid cell keeps its own paper estimate once kFillTrust x its paper share reaches 1.
constexpr double kFillTrust = 4.0;

cv::Mat downscaled(const cv::Mat& image)
{
    const double scale = detail::downscaleFactor(image.size(), kBackgroundSide);
    cv::Mat small;
    cv::resize(image, small, cv::Size(), scale, scale, cv::INTER_AREA);
    return small;
}

// The local paper brightness of a (small) channel: dilation removes dark strokes (text), the median
// blur smooths what is left. Anything larger than a stroke (a photo, a black bar, hair) survives.
cv::Mat strokeFreeBackground(const cv::Mat& smallChannel)
{
    cv::Mat background;
    cv::dilate(smallChannel, background, cv::getStructuringElement(cv::MORPH_ELLIPSE, {7, 7}));
    cv::medianBlur(background, background, 21);
    return background;
}

// Divides `channel` by its background (8-bit, any size): the paper becomes uniformly white (no
// shadows, no uneven lighting) while the ink keeps its contrast.
cv::Mat divideByBackground(const cv::Mat& channel, const cv::Mat& smallBackground)
{
    cv::Mat background;
    cv::resize(cv::max(smallBackground, 1), background, channel.size(), 0, 0, cv::INTER_LINEAR);
    cv::Mat flat;
    cv::divide(channel, background, flat, 255.0);
    return flat;
}

cv::Mat flattenIllumination(const cv::Mat& channel)
{
    return divideByBackground(channel, strokeFreeBackground(downscaled(channel)));
}

// 0 below `low`, 1 above `high`, a smooth S-curve in between (CV_32F).
cv::Mat smoothstep(const cv::Mat& x, double low, double high)
{
    cv::Mat t = (x - low) / (high - low);
    t = cv::min(cv::max(t, 0.0), 1.0);
    return t.mul(t).mul(3.0 - 2.0 * t);
}

// Value below which `fraction` of the pixels of an 8-bit channel lie.
double percentile(const cv::Mat& channel, double fraction)
{
    std::array<double, 256> histogram{};
    for (int y = 0; y < channel.rows; ++y)
    {
        const uchar* row = channel.ptr<uchar>(y);
        for (int x = 0; x < channel.cols; ++x)
        {
            ++histogram[row[x]];
        }
    }
    const double target = fraction * static_cast<double>(channel.total());
    double seen = 0;
    for (int value = 0; value < 256; ++value)
    {
        seen += histogram[value];
        if (seen >= target)
        {
            return value;
        }
    }
    return 255;
}

// How sure we are (CV_32F, 0..1) that each pixel of the stroke-free backgrounds (B, G, R) shows
// paper rather than content larger than a stroke.
cv::Mat paperWeight(const std::vector<cv::Mat>& backgrounds)
{
    cv::Mat weakest;
    cv::Mat strongest;
    for (const cv::Mat& background : backgrounds)
    {
        const double paper = std::max(percentile(background, kPaperPercentile), 1.0);
        cv::Mat relative;
        background.convertTo(relative, CV_32F, 1.0 / paper);
        if (weakest.empty())
        {
            weakest = relative;
            strongest = relative.clone();
            continue;
        }
        cv::min(weakest, relative, weakest);
        cv::max(strongest, relative, strongest);
    }
    cv::Mat chroma;
    cv::divide(weakest, cv::max(strongest, 1e-3), chroma);
    cv::Mat weight = smoothstep(weakest, kDarkLow, kDarkHigh).mul(smoothstep(chroma, kChromaLow, kChromaHigh));

    // Content wins along its border, and the weight varies smoothly: no seams in the output.
    cv::erode(weight, weight, cv::getStructuringElement(cv::MORPH_ELLIPSE, {9, 9}));
    cv::GaussianBlur(weight, weight, {9, 9}, 0);
    return weight;
}

// Push-pull fill: replaces `value` (CV_32F) where `weight` is low with the weighted average of the
// nearest high-weight pixels. Each pyramid level averages the trusted values; going back up, a cell
// keeps its own average where it has enough trusted pixels and takes the coarser level's elsewhere.
cv::Mat fillFromTrusted(const cv::Mat& value, const cv::Mat& weight)
{
    std::vector<cv::Mat> sums{value.mul(weight)};
    std::vector<cv::Mat> weights{weight};
    while (std::max(sums.back().cols, sums.back().rows) > 2)
    {
        cv::Mat sum;
        cv::Mat sumWeight;
        cv::pyrDown(sums.back(), sum);
        cv::pyrDown(weights.back(), sumWeight);
        sums.push_back(sum);
        weights.push_back(sumWeight);
    }

    constexpr double kEpsilon = 1e-6;
    const double mass = cv::sum(weights.back())[0];
    const double mean = mass > kEpsilon ? cv::sum(sums.back())[0] / mass : cv::mean(value)[0];
    cv::Mat filled(sums.back().size(), CV_32F, cv::Scalar(mean));
    for (int level = static_cast<int>(sums.size()) - 1; level >= 0; --level)
    {
        cv::Mat coarse = filled;
        if (coarse.size() != sums[level].size())
        {
            cv::pyrUp(filled, coarse, sums[level].size());
        }
        const cv::Mat own = sums[level] / cv::max(weights[level], kEpsilon);
        const cv::Mat trust = cv::min(weights[level] * (level == 0 ? 1.0 : kFillTrust), 1.0);
        filled = trust.mul(own) + (1.0 - trust).mul(coarse);
    }
    return filled;
}

cv::Mat blackWhite(const cv::Mat& image)
{
    const cv::Mat flat = flattenIllumination(detail::toGray(image));
    const int blockSize = detail::oddAtLeast(std::max(flat.cols, flat.rows) / 50, 15);
    cv::Mat binary;
    cv::adaptiveThreshold(flat, binary, 255, cv::ADAPTIVE_THRESH_MEAN_C, cv::THRESH_BINARY, blockSize, 15);
    return binary;
}

// Each channel is divided by the paper color around it. Where content larger than a stroke hides
// the paper (hair, a black bar, a photo, a colored band), the paper color is filled in from the
// paper around it, instead of taken from the content itself: dividing a dark area by itself would
// turn its inside white while its border stays dark.
cv::Mat magicColor(const cv::Mat& image)
{
    const cv::Mat bgr = detail::toBgr(image);
    std::vector<cv::Mat> backgrounds;
    cv::split(downscaled(bgr), backgrounds);
    for (cv::Mat& background : backgrounds)
    {
        background = strokeFreeBackground(background);
    }
    const cv::Mat weight = paperWeight(backgrounds);
    cv::Mat fillWeight;
    cv::pow(weight, kFillSharpness, fillWeight);

    std::vector<cv::Mat> channels;
    cv::split(bgr, channels);
    for (std::size_t c = 0; c < channels.size(); ++c)
    {
        cv::Mat strokeFree;
        backgrounds[c].convertTo(strokeFree, CV_32F);
        const cv::Mat paper = weight.mul(strokeFree) + (1.0 - weight).mul(fillFromTrusted(strokeFree, fillWeight));
        cv::Mat background;
        paper.convertTo(background, CV_8U);
        channels[c] = divideByBackground(channels[c], background);
    }
    cv::Mat result;
    cv::merge(channels, result);

    // Stretch the contrast around white: paper stays at 255, ink gets darker.
    constexpr double kGain = 1.2;
    result.convertTo(result, -1, kGain, 255.0 * (1.0 - kGain));
    return result;
}

} // namespace

cv::Mat enhanceDocument(const cv::Mat& image, EnhanceMode mode)
{
    detail::requireImage(image, "enhanceDocument");
    switch (mode)
    {
    case EnhanceMode::None:
        return image.clone();
    case EnhanceMode::Gray:
        return detail::toGray(image);
    case EnhanceMode::BlackWhite:
        return blackWhite(image);
    case EnhanceMode::MagicColor:
        return magicColor(image);
    }
    throw Error("enhanceDocument: unknown mode");
}

EnhanceMode parseEnhanceMode(std::string_view name)
{
    if (name == "none")
    {
        return EnhanceMode::None;
    }
    if (name == "gray")
    {
        return EnhanceMode::Gray;
    }
    if (name == "bw")
    {
        return EnhanceMode::BlackWhite;
    }
    if (name == "magic")
    {
        return EnhanceMode::MagicColor;
    }
    throw Error("unknown enhance mode '" + std::string(name) + "' (expected none, gray, bw or magic)");
}

} // namespace docscan
