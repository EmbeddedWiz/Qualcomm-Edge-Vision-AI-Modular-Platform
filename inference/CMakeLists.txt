# ONNX Runtime (CPU EP) powers the detector. The runtime is staged per
# target machine under third_party/onnxruntime; a bare checkout without it
# still builds everything else, so the layer is skipped rather than failing
# the configure step.
set(EV_ORT_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../third_party/onnxruntime"
    CACHE PATH "Staged ONNX Runtime (lib + include) for evision_inference")

if(NOT EXISTS "${EV_ORT_ROOT}/include/onnxruntime_cxx_api.h")
    message(STATUS "evision_inference: ONNX Runtime not staged at "
                   "${EV_ORT_ROOT} - skipping the inference layer")
    return()
endif()

add_library(evision_inference STATIC
    src/YoloDetector.cpp
    src/RuntimeDiagnostics.cpp
    src/QnnRuntime.cpp
    src/OsnetEncoder.cpp
    src/ReIdRegistry.cpp
)

target_include_directories(evision_inference
    PUBLIC include
    PRIVATE "${EV_ORT_ROOT}/include"
)

target_link_libraries(evision_inference PUBLIC evision_core)
# PUBLIC, not PRIVATE: a static library's PRIVATE link requirement is still
# propagated to consumers ("-lonnxruntime"), so they also need the directory
# to resolve it.
target_link_directories(evision_inference PUBLIC "${EV_ORT_ROOT}/lib")
target_link_libraries(evision_inference PRIVATE onnxruntime)

# The runtime .so lives next to the headers, not in a system path: every
# consumer (tests, GUI demo) needs an rpath entry or LD_LIBRARY_PATH.
target_link_options(evision_inference INTERFACE
    "-Wl,-rpath,${EV_ORT_ROOT}/lib")

target_compile_features(evision_inference PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(evision_inference PRIVATE /W4 /permissive-)
else()
    target_compile_options(evision_inference PRIVATE -Wall -Wextra -Wpedantic)
endif()
