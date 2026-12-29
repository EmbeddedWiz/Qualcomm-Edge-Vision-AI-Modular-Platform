cmake_minimum_required(VERSION 3.20)

project(EdgeVision LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(EV_BUILD_TESTS "Build unit and integration tests" ON)
option(EV_WITH_GUI "Build the Qt GUI subproject (requires Qt 6; off by default)" OFF)

if(EV_BUILD_TESTS)
    enable_testing()
endif()

add_subdirectory(core)
add_subdirectory(input)
add_subdirectory(inference)
add_subdirectory(tracking)
add_subdirectory(apps/probe)

if(EV_BUILD_TESTS)
    add_subdirectory(tests)
endif()

# The core/input layers must build and test without Qt (ADR-001); the GUI is
# an optional wrapper and stays a separate opt-in subproject.
if(EV_WITH_GUI)
    add_subdirectory(gui)
endif()
