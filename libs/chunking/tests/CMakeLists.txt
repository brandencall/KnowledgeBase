include(GoogleTest)

add_executable(kb_chunking_tests
  code_chunker_test.cpp
  text_chunker_test.cpp
)

target_link_libraries(kb_chunking_tests
  PRIVATE
    kb::chunking
    GTest::gtest_main
)

target_compile_definitions(kb_chunking_tests
  PRIVATE
    KB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME kb_chunking_tests COMMAND kb_chunking_tests)
