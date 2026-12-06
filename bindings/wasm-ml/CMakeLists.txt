# packages/docscan-ml/dist/wasm/docscan-ml.mjs + docscan-ml.wasm: the page segmenter with the
# default model built in. Configured through the `wasm-ml` preset (`npm run build:ml`).
set(DOCSCAN_ML_MODEL_DIR "${PROJECT_SOURCE_DIR}/models/pageseg" CACHE PATH
    "Folder with pageseg.ncnn.param, pageseg.ncnn.bin and pageseg.json to embed")
foreach(file pageseg.ncnn.param pageseg.ncnn.bin pageseg.json)
    if(NOT EXISTS "${DOCSCAN_ML_MODEL_DIR}/${file}")
        message(FATAL_ERROR "${DOCSCAN_ML_MODEL_DIR}/${file} is missing: export a model with ml/docscan_ml/export.py")
    endif()
endforeach()

add_executable(docscan_ml_wasm docscan_ml_wasm.cpp)
target_link_libraries(docscan_ml_wasm PRIVATE docscan::segmenter)
target_compile_definitions(docscan_ml_wasm PRIVATE DOCSCAN_ML_VERSION="${DOCSCAN_VERSION_FULL}")
# #embed looks in --embed-dir (not in include directories).
target_compile_options(docscan_ml_wasm PRIVATE "--embed-dir=${DOCSCAN_ML_MODEL_DIR}" -Wno-c23-extensions)
docscan_enable_warnings(docscan_ml_wasm)
# Rebuild when the model changes (#embed dependencies are not tracked by every generator).
set_property(SOURCE docscan_ml_wasm.cpp APPEND PROPERTY OBJECT_DEPENDS
    "${DOCSCAN_ML_MODEL_DIR}/pageseg.ncnn.param" "${DOCSCAN_ML_MODEL_DIR}/pageseg.ncnn.bin"
    "${DOCSCAN_ML_MODEL_DIR}/pageseg.json")

set_target_properties(docscan_ml_wasm PROPERTIES
    OUTPUT_NAME docscan-ml
    SUFFIX ".mjs"
    RUNTIME_OUTPUT_DIRECTORY "${DOCSCAN_ML_OUTPUT_DIR}")

set(_docscan_ml_exports
    _malloc _free _dsml_version _dsml_builtin_model_info _dsml_load_builtin _dsml_load _dsml_input_size
    _dsml_segment _dsml_error)
list(JOIN _docscan_ml_exports "," _docscan_ml_exports)
target_link_options(docscan_ml_wasm PRIVATE
    -sMODULARIZE=1
    -sEXPORT_ES6=1
    -sEXPORT_NAME=createDocScanMlModule
    -sENVIRONMENT=web,worker,node
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=1048576
    -sFILESYSTEM=0
    -sEXPORTED_FUNCTIONS=${_docscan_ml_exports}
    -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString
    $<$<CONFIG:Debug>:-sASSERTIONS=2>)
