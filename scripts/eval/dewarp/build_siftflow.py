"""Builds the authors' SIFT flow code as the two shared libraries metrics.py loads.

    python scripts/eval/dewarp/build_siftflow.py SIFTFLOW_DIR [--out data/siftflow] [--cxx g++]

SIFTFLOW_DIR is the extracted archive from https://people.csail.mit.edu/celiu/SIFTflow/ (Ce Liu). It is
research code without a licence that allows redistribution, so neither it nor the libraries are in this
repository. The sources are copied to a temporary folder; the archive is left as it is.
"""
import argparse
import os
import shutil
import subprocess
import tempfile

EXPORT = """
#include <cmath>
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#define EXPORT extern "C" __declspec(dllexport)
#else
#define EXPORT extern "C"
#endif
"""

# Just enough of MATLAB's mex.h for the headers to compile; nothing here is called.
MEX = """
#pragma once
struct mxArray {};
enum mxClassID
{
    mxDOUBLE_CLASS, mxSINGLE_CLASS, mxUINT8_CLASS, mxINT8_CLASS, mxINT16_CLASS, mxUINT16_CLASS, mxINT32_CLASS,
    mxUINT32_CLASS, mxINT64_CLASS, mxUINT64_CLASS, mxCHAR_CLASS, mxLOGICAL_CLASS, mxUNKNOWN_CLASS
};
enum { mxREAL };
typedef int mwSize;
inline void* mxGetData(const mxArray*) { return 0; }
inline int mxGetNumberOfDimensions(const mxArray*) { return 0; }
inline const int* mxGetDimensions(const mxArray*) { return 0; }
inline mxArray* mxCreateNumericArray(int, const int*, mxClassID, int) { return 0; }
inline void mexErrMsgTxt(const char*) {}
inline bool mxIsClass(const mxArray*, const char*) { return false; }
inline mxClassID mxGetClassID(const mxArray*) { return mxDOUBLE_CLASS; }
inline int mexPrintf(const char*, ...) { return 0; }
"""

DENSE_SIFT = EXPORT + """
#include "Image.h"
#include "ImageFeature.h"
EXPORT void dsift(const double* image, int w, int h, int cell, unsigned char* out)
{
    DImage input(w, h, 1);
    memcpy(input.data(), image, sizeof(double) * w * h);
    UCImage sift;
    ImageFeature::imSIFT(input, sift, cell, 1, true);
    memcpy(out, sift.data(), sift.nelements());
}
"""

BP_FLOW = EXPORT + """
#include "project.h"
#include "Image.h"
#include "BPFlow.h"
EXPORT void bpflow(unsigned char* a, int w, int h, unsigned char* b, int w2, int h2, int channels, double alpha,
                   double d, double gamma, int iterations, int hierarchy, int window, int* ox, int* oy, int* wx,
                   int* wy, double* out)
{
    BPFlow flow;
    flow.LoadImages(w, h, channels, a, w2, h2, b);
    flow.setPara(alpha, d);
    flow.setHomogeneousMRF(window);
    flow.LoadOffset(ox, oy);
    flow.LoadWinSize(wx, wy);
    flow.ComputeDataTerm();
    flow.ComputeRangeTerm(gamma);
    flow.MessagePassing(iterations, hierarchy, NULL);
    flow.ComputeVelocity();
    memcpy(out, flow.flow().data(), sizeof(double) * w * h * 2);
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("source")
    parser.add_argument("--out", default="data/siftflow")
    parser.add_argument("--cxx", default="g++")
    args = parser.parse_args()

    os.makedirs(args.out, exist_ok=True)
    extension = ".dll" if os.name == "nt" else ".so"
    flags = ["-O3", "-march=x86-64-v3", "-shared", "-fpermissive", "-w", "-std=gnu++14"]
    flags += ["-static"] if os.name == "nt" else ["-fPIC"]
    for folder, name, code, sources in (
        ("mexDenseSIFT", "dsift", DENSE_SIFT, []),
        ("mexDiscreteFlow", "bpflow", BP_FLOW, ["BPFlow.cpp", "Stochastic.cpp"]),
    ):
        with tempfile.TemporaryDirectory() as temporary:
            work = shutil.copytree(os.path.join(args.source, folder), os.path.join(temporary, folder))
            with open(os.path.join(work, "library.cpp"), "w") as file:
                file.write(code)
            with open(os.path.join(work, "mex.h"), "w") as file:
                file.write(MEX)
            library = os.path.abspath(os.path.join(args.out, name + extension))
            subprocess.run([args.cxx, *flags, "library.cpp", *sources, "-o", library], cwd=work, check=True)
            print(library)


if __name__ == "__main__":
    main()
