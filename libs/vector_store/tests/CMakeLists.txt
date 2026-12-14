include(GoogleTest)

add_executable(kb_vector_store_tests
  openai_embedding_provider_test.cpp
  qdrant_store_test.cpp
)

target_link_libraries(kb_vector_store_tests
  PRIVATE
    kb::vector_store
    nlohmann_json::nlohmann_json
    httplib::httplib
    GTest::gtest_main
)

target_compile_definitions(kb_vector_store_tests
  PRIVATE
    KB_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
)

add_test(NAME kb_vector_store_tests COMMAND kb_vector_store_tests)
