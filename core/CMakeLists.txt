add_library(evision_core STATIC
    src/FrameBus.cpp
)

target_include_directories(evision_core PUBLIC include)

target_compile_features(evision_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(evision_core PRIVATE /W4 /permissive-)
else()
    target_compile_options(evision_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
