# ------------------------------------------------------------------ #
# evision_tracking : ByteTrack multi-object tracker, C++20, NO Qt.
# Ported from https://github.com/ifzhang/ByteTrack (MIT) so the GUI and
# the inference layer can share one CPU tracker without a Qt dependency.
# ------------------------------------------------------------------ #
add_library(evision_tracking STATIC
    src/ByteTracker.cpp
    src/KalmanFilterXYAH.cpp
    src/Assignment.cpp
)

target_include_directories(evision_tracking
    PUBLIC include
    PRIVATE src
)

target_compile_features(evision_tracking PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(evision_tracking PRIVATE /W4 /permissive-)
else()
    target_compile_options(evision_tracking PRIVATE -Wall -Wextra -Wpedantic)
endif()
