# docscan-ml runtime: PageSegNet inference with ncnn. No OpenCV, so it also builds into the small
# standalone WebAssembly module of packages/docscan-ml (bindings/wasm-ml).
add_library(docscan_segmenter STATIC src/segmenter.cpp)
if(NOT EMSCRIPTEN)
    target_sources(docscan_segmenter PRIVATE src/segmenter_files.cpp) # models from files: native only
endif()
add_library(docscan::segmenter ALIAS docscan_segmenter)
target_include_directories(docscan_segmenter PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(docscan_segmenter PRIVATE ncnn)
target_compile_features(docscan_segmenter PUBLIC cxx_std_17)
docscan_enable_warnings(docscan_segmenter)

# OpenCV glue + the detect/segment cascade, for the native CLI, bench and tests.
if(TARGET docscan_core)
    add_library(docscan_cascade STATIC src/cascade.cpp)
    add_library(docscan::cascade ALIAS docscan_cascade)
    target_link_libraries(docscan_cascade PUBLIC docscan::core docscan::segmenter)
    docscan_enable_warnings(docscan_cascade)
endif()
