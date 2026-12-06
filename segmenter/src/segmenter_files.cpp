// PageSegmenter::loadFiles: kept out of segmenter.cpp so the WebAssembly build (which only loads
// models from memory) does not pull in file streams.

#include "docscan/segmenter.hpp"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace docscan
{
namespace
{

bool readFile(const std::filesystem::path& path, std::vector<char>& bytes)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
    {
        return false;
    }
    bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return true;
}

} // namespace

bool PageSegmenter::loadFiles(const std::string& path, int inputSize)
{
    namespace fs = std::filesystem;
    fs::path paramPath;
    fs::path binPath;
    std::error_code ignored;
    if (fs::is_directory(path, ignored))
    {
        paramPath = fs::path(path) / "pageseg.ncnn.param";
        binPath = fs::path(path) / "pageseg.ncnn.bin";
    }
    else
    {
        fs::path prefix(path);
        if (prefix.extension() == ".param" || prefix.extension() == ".bin")
        {
            prefix.replace_extension();
        }
        paramPath = prefix.string() + ".param";
        binPath = prefix.string() + ".bin";
    }

    std::vector<char> param;
    std::vector<char> bin;
    if (!readFile(paramPath, param) || !readFile(binPath, bin))
    {
        return fail("cannot read " + paramPath.string() + " and " + binPath.string());
    }
    return load(param.data(), param.size(), reinterpret_cast<const std::uint8_t*>(bin.data()), bin.size(),
                inputSize);
}

} // namespace docscan
