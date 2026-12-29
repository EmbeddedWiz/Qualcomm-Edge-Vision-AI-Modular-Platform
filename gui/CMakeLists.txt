cmake_minimum_required(VERSION 3.21)

project(EdgeVisionGUI LANGUAGES CXX)

# ------------------------------------------------------------------ #
# Edge_Vision root holds multiple subprojects:
#   core/           -> evision_core  : Qt-free interfaces + frame bus
#   input/          -> evision_input : InputManager + source backends
#   gui/            -> this UI framework + a demo module (Qt, optional)
#
# gui/ is split into:
#   framework/  -> evision_gui   : reusable docking-console framework
#   demo/       -> evision_demo  : Q6A console prototype (real sources)
#   tests/      -> smoke tests
# ------------------------------------------------------------------ #

option(EV_BUILD_TESTS "Build smoke tests" ON)
# Online -> Social live-web (YouTube) source. OFF removes the whole module
# from the build and hides the tree row (the rollback switch).
option(EVISION_BUILD_SOCIAL "Online->Social live-web source (YouTube live)" ON)
# Whether the framework ACTUALLY compiled the Social module (GStreamer
# runtime found). Reset every configure; framework/ flips it to ON, the
# tests read it afterwards.
set(EVISION_SOCIAL_BUILT OFF CACHE INTERNAL "Online->Social compiled")
# GUI broadcast channel: desk -> NEON
# NV12 -> Venus H.265 -> RTP/UDP, started by --broadcast. OFF = the module
# is not compiled at all; nothing else in the app references it.
option(EVISION_BUILD_BROADCAST "GUI broadcast channel (Venus H.265 over RTP)" OFF)
set(EVISION_BROADCAST_BUILT OFF CACHE INTERNAL "GUI broadcast compiled")

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Qt codegen
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# MSVC: sensible defaults + unicode
if(MSVC)
    add_compile_options(/utf-8 /W3 /permissive-)
    add_compile_definitions(UNICODE _UNICODE NOMINMAX)
endif()

# Cross-platform (Windows x64 now -> Ubuntu 24/ARM64 Radxa later).
# The only platform-specific hook (DWM shadow) is compiled on WIN32 only.
find_package(Qt6 REQUIRED COMPONENTS Core Gui Widgets Network)
# Test is only needed for the test subproject. Requiring it here made a
# plain GUI build fail on a box with qt6-base-dev but without the test
# module (Qt 6.4.2 on the Radxa).
if(EV_BUILD_TESTS)
    find_package(Qt6 REQUIRED COMPONENTS Test)
endif()
qt_standard_project_setup()

# Video-file input (VideoFileFrameSource) is OPTIONAL: it decodes through
# Qt Multimedia, which the minimal qt6-base install on the board may not
# carry. Without the module the class still builds and open() reports
# "Qt Multimedia is not available" — Image input and camera paths are
# untouched. On the RADXA Qt Multimedia routes through GStreamer, so
# H.265 needs the gst plugins installed there (not a second decoder).
#
# The LINK lives in framework/CMakeLists.txt, next to the evision_gui
# target: linking Qt6::Multimedia from THIS parent directory to a target
# created in a subdirectory fails at generate time on Ubuntu 24 with
# Qt 6.4.2 ("No target Qt6::Multimedia" while evaluating the plugin
# auto-import's $<TARGET_LINKER_FILE:Qt6::Multimedia>"; reproduced with
# a minimal project).
find_package(Qt6 QUIET COMPONENTS Multimedia)
if(Qt6Multimedia_FOUND)
    message(STATUS "Qt Multimedia found: video-file input enabled")
    set(EVISION_HAS_MULTIMEDIA ON)
else()
    message(STATUS "Qt Multimedia not found: video-file input disabled")
    set(EVISION_HAS_MULTIMEDIA OFF)
endif()
# Native GStreamer RTSP backend (Linux only). The framework owns the
# pipeline (rtspsrc ! decodebin ! appsink) instead of going through
# QMediaPlayer: Qt 6.4.2's QGstreamerIntegration constructor eagerly
# starts a GstDeviceMonitor with a null filter, whose libcamera provider
# opens the CSI sensor our V4L2 stream already holds ("Device or resource
# busy" + libcamera WARN + a GStreamer-CRITICAL flood). Dev headers ship
# with gst-plugins-base-dev — nothing is installed from here.
if(UNIX AND NOT APPLE)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(GSTREAMER QUIET
            gstreamer-1.0 gstreamer-app-1.0 gstreamer-video-1.0)
    endif()
    if(GSTREAMER_FOUND)
        message(STATUS "GStreamer ${GSTREAMER_VERSION}: native RTSP backend enabled")
        set(EVISION_HAS_GSTREAMER ON)
    else()
        message(STATUS "GStreamer not found: RTSP falls back to Qt Multimedia")
        set(EVISION_HAS_GSTREAMER OFF)
    endif()
endif()

# evision_core (Qt-free frame bus) is built by the root project. A standalone
# GUI build (the VM/board verification presets run it that way) bootstraps the
# sibling core directory here so the bridge can link the queued bus.
if(NOT TARGET evision_core)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../core
                     ${CMAKE_BINARY_DIR}/evision_core)
endif()

# evision_inference is optional: its CMake self-skips when no ONNX
# Runtime is staged under third_party/onnxruntime. The framework compiles
# its YOLO consumer only when the target exists (EVISION_HAS_INFERENCE).
if(NOT TARGET evision_inference)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../inference
                     ${CMAKE_BINARY_DIR}/evision_inference)
endif()

# evision_tracking (M4): Qt-free ByteTrack port. The YOLO consumer includes
# its header unconditionally, so a standalone GUI build must provide it too.
if(NOT TARGET evision_tracking)
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../tracking
                     ${CMAKE_BINARY_DIR}/evision_tracking)
endif()

add_subdirectory(framework)
add_subdirectory(demo)

if(EV_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
