add_executable(evision_probe main.cpp)
target_link_libraries(evision_probe PRIVATE evision_input evision_core)
target_include_directories(evision_probe PRIVATE ${CMAKE_SOURCE_DIR}/input)
target_compile_features(evision_probe PRIVATE cxx_std_20)

if(MSVC)
    target_compile_options(evision_probe PRIVATE /W4 /permissive-)
else()
    target_compile_options(evision_probe PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(EV_BUILD_TESTS)
    add_test(NAME evision_probe_mock COMMAND evision_probe --mock --frames 5)
endif()
