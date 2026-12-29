add_library(evision_input STATIC
    src/InputManager.cpp
    backends/mock/MockSource.cpp
    backends/image/ImageDecoder.cpp
    backends/image/ImageSource.cpp
)

target_include_directories(evision_input
    PUBLIC include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb
)

target_link_libraries(evision_input PUBLIC evision_core)

find_package(Threads REQUIRED)
target_link_libraries(evision_input PUBLIC Threads::Threads)

target_compile_features(evision_input PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(evision_input PRIVATE /W4 /permissive-)
else()
    target_compile_options(evision_input PRIVATE -Wall -Wextra -Wpedantic)
endif()
