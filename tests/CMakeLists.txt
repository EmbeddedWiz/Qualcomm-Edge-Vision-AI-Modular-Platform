add_executable(evision_tests
    test_input.cpp
)

target_link_libraries(evision_tests PRIVATE evision_input evision_core)

target_include_directories(evision_tests PRIVATE
    ${CMAKE_SOURCE_DIR}/input
)

target_compile_definitions(evision_tests PRIVATE
    EV_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data"
)

add_test(NAME evision_tests COMMAND evision_tests)

# M4: ByteTrack port — model-free, video-free algorithm checks.
if(TARGET evision_tracking)
    add_executable(evision_tests_bytetrack
        test_bytetrack.cpp
    )

    target_link_libraries(evision_tests_bytetrack PRIVATE evision_tracking)

    add_test(NAME evision_tests_bytetrack COMMAND evision_tests_bytetrack)
endif()

# Inference checks need the staged ONNX Runtime only at link time; the decode
# and NMS cases are model-free.
if(TARGET evision_inference)
    add_executable(evision_tests_inference
        test_inference.cpp
    )

    target_link_libraries(evision_tests_inference PRIVATE evision_inference)

    add_test(NAME evision_tests_inference COMMAND evision_tests_inference)
endif()
