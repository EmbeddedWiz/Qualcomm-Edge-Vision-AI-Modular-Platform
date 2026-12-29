# ------------------------------------------------------------------ #
# evision_demo : the Edge Vision desktop application.
# Demonstrates the framework with real capture sources (CSI-2/UVC,
# video/picture files, network streams); with no source the video
# windows render NO SIGNAL.
# ------------------------------------------------------------------ #

# Application version comes from gui/VERSION (a single MAJOR.MINOR line).
set(EVISION_VERSION "0.0")
set(_ver_file "${CMAKE_SOURCE_DIR}/VERSION")
if(EXISTS "${_ver_file}")
    file(STRINGS "${_ver_file}" _ver LIMIT_COUNT 1)
    if(_ver)
        list(GET _ver 0 EVISION_VERSION)
    endif()
endif()

configure_file(src/evision_build_version.cpp.in
               "${CMAKE_CURRENT_BINARY_DIR}/generated/evision_build_version.cpp"
               @ONLY)

add_executable(evision_demo
    src/main.cpp
    src/Version.h
    "${CMAKE_CURRENT_BINARY_DIR}/generated/evision_build_version.cpp"
)

target_include_directories(evision_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(evision_demo PRIVATE evision_gui)
