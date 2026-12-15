add_executable(kb_integration_tests
  integration_test.cpp
)

target_link_libraries(kb_integration_tests
  PRIVATE
    kb::chunking
    kb::vector_store
    nlohmann_json::nlohmann_json
    GTest::gtest_main
)

target_compile_features(kb_integration_tests PRIVATE cxx_std_20)

target_compile_definitions(kb_integration_tests PRIVATE
  KB_IT_COMPOSE_FILE="${CMAKE_CURRENT_SOURCE_DIR}/docker-compose.yml"
  KB_IT_REPORT_FILE="${CMAKE_BINARY_DIR}/tests/integration/rag_eval_report.txt"
  KB_IT_CLI_BIN="$<TARGET_FILE:kb_cli>"
)

add_test(NAME kb_integration_tests COMMAND kb_integration_tests)
set_tests_properties(kb_integration_tests PROPERTIES
  LABELS "integration"
  TIMEOUT 600
)
