// docscan-cli: runs the scan pipeline on image files. Native builds only; handy for tuning the
// algorithms on real photos without going through JavaScript.

#include <docscan/docscan.hpp>
#ifdef DOCSCAN_HAVE_SEGMENTER
#include <docscan/cascade.hpp>
#endif

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace
{

constexpr const char* kUsage = R"(Usage: docscan-cli <input> <output> [options]

Options:
  --enhance <mode>   none | gray | bw | magic          (default: magic)
  --aspect <ratio>   a4 | letter | card | <number>      (default: from the corners)
  --max-size <px>    limit the longest output side      (default: no limit)
  --dewarp <mode>    off | auto | always: flatten curved pages such as open books (default: auto)
  --min-area <ratio> smallest document area / image area (default: library default)
  --debug <file>     also save the input with the detected outline drawn on it
  --model <dir>      docscan-ml page segmenter (e.g. models/pageseg): used when the classical
                     detection is uncertain
  --mask-threshold <t>  confidence below which the segmenter runs; > 1 = always
                     (default: kPageMaskThreshold, 0.7)
  --mask-out <file>  save the segmenter's page mask (when it ran), at the input size
  -h, --help         show this help
)";

struct CliOptions
{
    std::string input;
    std::string output;
    std::string debug;
    std::string model;
    std::string maskOut;
    double maskThreshold = docscan::kPageMaskThreshold;
    docscan::ScanOptions scan;
};

double parseAspect(const std::string& value)
{
    if (value == "a4")
    {
        return docscan::kAspectA4;
    }
    if (value == "letter")
    {
        return docscan::kAspectLetter;
    }
    if (value == "card")
    {
        return docscan::kAspectIdCard;
    }
    return std::stod(value);
}

CliOptions parseArgs(const std::vector<std::string>& args)
{
    CliOptions options;
    options.scan.enhance = docscan::EnhanceMode::MagicColor;
    options.scan.dewarp = docscan::DewarpMode::Auto;

    std::vector<std::string> positional;
    for (size_t i = 0; i < args.size(); ++i)
    {
        const std::string& arg = args[i];
        const auto value = [&]() -> const std::string& {
            if (i + 1 >= args.size())
            {
                throw docscan::Error("missing value for " + arg);
            }
            return args[++i];
        };

        if (arg == "--enhance")
        {
            options.scan.enhance = docscan::parseEnhanceMode(value());
        }
        else if (arg == "--aspect")
        {
            options.scan.warp.aspectRatio = parseAspect(value());
        }
        else if (arg == "--max-size")
        {
            options.scan.warp.maxOutputSize = std::stoi(value());
        }
        else if (arg == "--dewarp")
        {
            options.scan.dewarp = docscan::parseDewarpMode(value());
        }
        else if (arg == "--min-area")
        {
            options.scan.detect.minAreaRatio = std::stod(value());
        }
        else if (arg == "--debug")
        {
            options.debug = value();
        }
        else if (arg == "--model")
        {
#ifndef DOCSCAN_HAVE_SEGMENTER
            throw docscan::Error("--model: this build has no page segmenter (run `npm run ncnn:native`, then "
                                 "reconfigure CMake)");
#endif
            options.model = value();
        }
        else if (arg == "--mask-threshold")
        {
            options.maskThreshold = std::stod(value());
        }
        else if (arg == "--mask-out")
        {
            options.maskOut = value();
        }
        else if (arg.rfind("--", 0) == 0)
        {
            throw docscan::Error("unknown option " + arg);
        }
        else
        {
            positional.push_back(arg);
        }
    }

    if (positional.size() != 2)
    {
        throw docscan::Error("expected <input> and <output>");
    }
    options.input = positional[0];
    options.output = positional[1];
    return options;
}

void saveDebugImage(const std::string& path, const cv::Mat& image, const docscan::ScanResult& scan)
{
    cv::Mat canvas = image.clone();
    std::vector<cv::Point> outline;
    for (const std::vector<cv::Point2f>& side : scan.outline.sides)
    {
        for (const cv::Point2f& point : side)
        {
            outline.emplace_back(cvRound(point.x), cvRound(point.y));
        }
    }
    const cv::Scalar color = scan.detection.found ? cv::Scalar(0, 200, 0) : cv::Scalar(0, 0, 255);
    const int thickness = std::max(2, std::max(image.cols, image.rows) / 300);
    cv::polylines(canvas, outline, true, color, thickness, cv::LINE_AA);
    for (const cv::Point2f& corner : scan.outline.corners)
    {
        cv::circle(canvas, corner, thickness * 3, color, cv::FILLED, cv::LINE_AA);
    }
    if (!cv::imwrite(path, canvas))
    {
        throw docscan::Error("cannot write " + path);
    }
}

} // namespace

int main(int argc, char** argv)
{
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty() || std::find(args.begin(), args.end(), "-h") != args.end() ||
        std::find(args.begin(), args.end(), "--help") != args.end())
    {
        std::cout << kUsage;
        return args.empty() ? 1 : 0;
    }

    try
    {
        const CliOptions options = parseArgs(args);
        const cv::Mat image = cv::imread(options.input, cv::IMREAD_COLOR);
        if (image.empty())
        {
            throw docscan::Error("cannot read " + options.input);
        }

        docscan::ScanOptions scanOptions = options.scan;
        std::string maskReport = "not used";
        const auto start = std::chrono::steady_clock::now();
#ifdef DOCSCAN_HAVE_SEGMENTER
        if (!options.model.empty())
        {
            docscan::PageSegmenter segmenter;
            if (!segmenter.loadFiles(options.model))
            {
                throw docscan::Error("--model: " + segmenter.error());
            }
            docscan::CascadeInfo info;
            scanOptions.detection = docscan::detectDocumentCascade(image, options.scan.detect, segmenter,
                                                                   options.maskThreshold, &info);
            maskReport = info.segmented ? "used (" + std::to_string(info.segmentMilliseconds) + " ms)"
                                        : "not needed (confident without it)";
            if (info.segmented && !options.maskOut.empty())
            {
                cv::Mat full;
                cv::resize(info.mask, full, image.size(), 0, 0, cv::INTER_LINEAR);
                if (!cv::imwrite(options.maskOut, full))
                {
                    throw docscan::Error("cannot write " + options.maskOut);
                }
            }
        }
#endif
        const docscan::ScanResult result = docscan::scanDocument(image, scanOptions);
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;

        std::cout << "docscan " << docscan::version() << "\n"
                  << "input:      " << image.cols << "x" << image.rows << "\n"
                  << "found:      " << (result.detection.found ? "yes" : "no") << "\n"
                  << "confidence: " << result.detection.confidence << "\n"
                  << "page mask:  " << maskReport << "\n"
                  << "corners:   ";
        for (const cv::Point2f& corner : result.detection.corners)
        {
            std::cout << " (" << corner.x << ", " << corner.y << ")";
        }
        std::cout << "\n"
                  << "page:       " << (result.dewarped ? "curved, flattened" : "flat") << "\n"
                  << "output:     " << result.image.cols << "x" << result.image.rows << "\n"
                  << "time:       " << elapsed.count() << " ms\n";

        if (!cv::imwrite(options.output, result.image))
        {
            throw docscan::Error("cannot write " + options.output);
        }
        if (!options.debug.empty())
        {
            saveDebugImage(options.debug, image, result);
        }
        return 0;
    }
    catch (const std::exception& e)
    {
        std::cerr << "error: " << e.what() << "\n\n" << kUsage;
        return 1;
    }
}
