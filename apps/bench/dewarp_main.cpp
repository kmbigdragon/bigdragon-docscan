// docscan-dewarp-bench: flattens a list of photos of curved pages, once per variant, and writes the
// pages, the traced outlines and the timings for scripts/eval/dewarp/. See docs/DEWARP.md.
//
// List (tab separated, no header):  id <TAB> image path [<TAB> x y  x y  x y  x y]
// The optional corners (top-left, clockwise) replace the detection, as if the user had placed them.

#include <docscan/docscan.hpp>
#ifdef DOCSCAN_HAVE_SEGMENTER
#include <docscan/cascade.hpp>
#endif

#include <opencv2/imgcodecs.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{

constexpr const char* kUsage = R"(Usage: docscan-dewarp-bench <list.tsv> <output dir> [options]

Writes <output dir>/results.csv, outlines/<id>.txt and, per variant, <variant>/<id>.png.

Options:
  --variants <a,b,..>  homography | coons | cylinder             (default: all three)
                       homography = warpDocument, the flat-page pipeline of docscan 1.0
                       cylinder   = what dewarpDocument() does by default
  --max-size <px>      longest side of the pages                 (default: 2000)
  --model <dir>        docscan-ml page segmenter for the detection (e.g. models/pageseg)
  --maps               also write the 65 x 65 sampling map: <variant>/<id>.f32 (x, y per node)
  --no-images          timings, outlines and maps only
  --outlines <dir>     read the curved outlines from <dir>/<id>.txt (the format written to
                       outlines/) instead of detecting and tracing: measures the surface model alone
  --threads <n>        worker threads; use 1 for timings         (default: all cores)
)";

struct Item
{
    std::string id;
    std::string path;
    bool hasCorners = false;
    docscan::Quad corners;
};

struct Options
{
    std::filesystem::path list;
    std::filesystem::path output;
    std::vector<std::string> variants = {"homography", "coons", "cylinder"};
    int maxSize = 2000;
    std::string model;
    std::filesystem::path outlines;
    bool maps = false;
    bool images = true;
    unsigned threads = std::max(1u, std::thread::hardware_concurrency());
};

std::vector<std::string> split(const std::string& text, char separator)
{
    std::vector<std::string> parts;
    std::stringstream stream(text);
    std::string part;
    while (std::getline(stream, part, separator))
    {
        parts.push_back(part);
    }
    return parts;
}

std::vector<Item> loadList(const std::filesystem::path& path)
{
    std::ifstream file(path);
    if (!file)
    {
        throw docscan::Error("cannot open " + path.string());
    }
    std::vector<Item> items;
    std::string line;
    while (std::getline(file, line))
    {
        const std::vector<std::string> fields = split(line, '\t');
        if (fields.size() < 2)
        {
            continue;
        }
        Item item;
        item.id = fields[0];
        item.path = fields[1];
        if (fields.size() > 2)
        {
            std::stringstream numbers(fields[2]);
            item.hasCorners = true;
            for (cv::Point2f& corner : item.corners)
            {
                numbers >> corner.x >> corner.y;
            }
            if (!numbers)
            {
                throw docscan::Error("bad corners for " + item.id);
            }
        }
        items.push_back(item);
    }
    return items;
}

// Four lines of "x y x y ...": the sides, clockwise from the top one.
docscan::CurveResult readOutline(const std::filesystem::path& path)
{
    std::ifstream file(path);
    docscan::CurveResult result;
    result.curved = true;
    for (int side = 0; side < 4; ++side)
    {
        std::string line;
        std::getline(file, line);
        std::stringstream numbers(line);
        cv::Point2f p;
        while (numbers >> p.x >> p.y)
        {
            result.outline.sides[side].push_back(p);
        }
        if (result.outline.sides[side].size() < 2)
        {
            throw docscan::Error("bad outline " + path.string());
        }
        result.outline.corners[side] = result.outline.sides[side].front();
    }
    return result;
}

class Stopwatch
{
public:
    double lap()
    {
        const auto now = std::chrono::steady_clock::now();
        const double milliseconds = std::chrono::duration<double, std::milli>(now - m_last).count();
        m_last = std::chrono::steady_clock::now();
        return milliseconds;
    }

private:
    std::chrono::steady_clock::time_point m_last = std::chrono::steady_clock::now();
};

struct Worker
{
#ifdef DOCSCAN_HAVE_SEGMENTER
    docscan::PageSegmenter segmenter;
#endif

    explicit Worker([[maybe_unused]] const Options& options)
    {
        if (options.model.empty())
        {
            return;
        }
#ifdef DOCSCAN_HAVE_SEGMENTER
        if (!segmenter.loadFiles(options.model))
        {
            throw docscan::Error("--model: " + segmenter.error());
        }
#else
        throw docscan::Error("--model: this build has no page segmenter");
#endif
    }

    docscan::DetectResult detect(const cv::Mat& image, [[maybe_unused]] const Options& options)
    {
#ifdef DOCSCAN_HAVE_SEGMENTER
        if (!options.model.empty())
        {
            return docscan::detectDocumentCascade(image, {}, segmenter);
        }
#endif
        return docscan::detectDocument(image);
    }

    // One CSV row; empty when the image cannot be read.
    std::string run(const Item& item, const Options& options)
    {
        const cv::Mat image = cv::imread(item.path, cv::IMREAD_COLOR);
        if (image.empty())
        {
            return {};
        }
        Stopwatch watch;
        docscan::DetectResult detection;
        if (item.hasCorners)
        {
            detection.found = true;
            detection.confidence = 1.0;
            detection.corners = item.corners;
        }
        else
        {
            detection = detect(image, options);
        }
        const double detectTime = watch.lap();
        docscan::CurveOptions curve;
        curve.fixedCorners = item.hasCorners;
        const docscan::CurveResult traced = options.outlines.empty()
                                                ? docscan::traceOutline(image, detection.corners, curve)
                                                : readOutline(options.outlines / (item.id + ".txt"));
        const double traceTime = watch.lap();

        std::ofstream outline(options.output / "outlines" / (item.id + ".txt"));
        for (const auto& side : traced.outline.sides)
        {
            for (const cv::Point2f& p : side)
            {
                outline << p.x << ' ' << p.y << ' ';
            }
            outline << '\n';
        }

        std::ostringstream row;
        row << item.id << ',' << detection.found << ',' << detection.confidence << ',' << traced.bend << ','
            << traced.curved << ',' << traced.support << ',' << detectTime << ',' << traceTime;
        for (const std::string& variant : options.variants)
        {
            cv::Mat page;
            docscan::DewarpMap map;
            docscan::WarpOptions size;
            size.maxOutputSize = options.maxSize;
            watch.lap();
            if (variant == "homography")
            {
                page = docscan::warpDocument(image, detection.corners, size);
                row << ',' << watch.lap();
                if (options.maps)
                {
                    docscan::DewarpOptions flat; // a Coons patch with straight sides is the homography
                    flat.model = docscan::SurfaceModel::Coons;
                    map = docscan::computeDewarpMap(image.size(), docscan::straightOutline(detection.corners), flat);
                }
            }
            else
            {
                docscan::DewarpOptions dewarp;
                dewarp.maxOutputSize = options.maxSize;
                dewarp.model = variant == "coons" ? docscan::SurfaceModel::Coons : docscan::SurfaceModel::Cylinder;
                page = docscan::dewarpDocument(image, traced.outline, dewarp);
                row << ',' << watch.lap();
                if (options.maps)
                {
                    map = docscan::computeDewarpMap(image.size(), traced.outline, dewarp);
                }
            }
            const std::filesystem::path stem = options.output / variant / item.id;
            if (options.images && !cv::imwrite(stem.string() + ".png", page))
            {
                throw docscan::Error("cannot write " + stem.string() + ".png");
            }
            if (!map.grid.empty())
            {
                std::ofstream file(stem.string() + ".f32", std::ios::binary);
                file.write(reinterpret_cast<const char*>(map.grid.data),
                           static_cast<std::streamsize>(map.grid.total() * map.grid.elemSize()));
            }
        }
        return row.str();
    }
};

Options parseArgs(const std::vector<std::string>& args)
{
    Options options;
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
        if (arg == "--variants")
        {
            options.variants = split(value(), ',');
            for (const std::string& variant : options.variants)
            {
                if (variant != "homography" && variant != "coons" && variant != "cylinder")
                {
                    throw docscan::Error("unknown variant " + variant);
                }
            }
        }
        else if (arg == "--max-size")
        {
            options.maxSize = std::stoi(value());
        }
        else if (arg == "--model")
        {
            options.model = value();
        }
        else if (arg == "--outlines")
        {
            options.outlines = value();
        }
        else if (arg == "--maps")
        {
            options.maps = true;
        }
        else if (arg == "--no-images")
        {
            options.images = false;
        }
        else if (arg == "--threads")
        {
            options.threads = static_cast<unsigned>(std::max(1, std::stoi(value())));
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
        throw docscan::Error("expected <list.tsv> and <output dir>");
    }
    options.list = positional[0];
    options.output = positional[1];
    return options;
}

} // namespace

int main(int argc, char** argv)
{
    try
    {
        const Options options = parseArgs({argv + 1, argv + argc});
        const std::vector<Item> items = loadList(options.list);
        std::filesystem::create_directories(options.output / "outlines");
        for (const std::string& variant : options.variants)
        {
            std::filesystem::create_directories(options.output / variant);
        }
        if (options.threads > 1)
        {
            cv::setNumThreads(1);
        }

        std::vector<std::string> rows(items.size());
        std::atomic<size_t> next{0};
        std::atomic<int> failures{0};
        const auto work = [&] {
            Worker worker(options);
            for (size_t i = next++; i < items.size(); i = next++)
            {
                try
                {
                    rows[i] = worker.run(items[i], options);
                    if (rows[i].empty())
                    {
                        throw docscan::Error("cannot read " + items[i].path);
                    }
                }
                catch (const std::exception& e)
                {
                    ++failures;
                    std::cerr << (items[i].id + ": " + e.what() + "\n");
                }
            }
        };
        std::vector<std::thread> threads;
        for (unsigned t = 1; t < options.threads; ++t)
        {
            threads.emplace_back(work);
        }
        work();
        for (std::thread& thread : threads)
        {
            thread.join();
        }

        std::ofstream results(options.output / "results.csv");
        results << "id,found,confidence,bend,curved,support,detect_ms,trace_ms";
        for (const std::string& variant : options.variants)
        {
            results << ',' << variant << "_ms";
        }
        results << '\n';
        for (const std::string& row : rows)
        {
            if (!row.empty())
            {
                results << row << '\n';
            }
        }
        std::cout << items.size() << " images, " << failures << " failures -> " << options.output.string() << "\n";
        return failures == 0 ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "error: " << e.what() << "\n\n" << kUsage;
        return 1;
    }
}
