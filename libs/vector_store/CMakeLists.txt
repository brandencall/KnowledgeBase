add_library(kb_vector_store
  src/openai_embedding_provider.cpp
  src/qdrant_store.cpp
)
add_library(kb::vector_store ALIAS kb_vector_store)

target_include_directories(kb_vector_store
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(kb_vector_store PUBLIC cxx_std_20)

target_link_libraries(kb_vector_store
  PUBLIC
    kb::chunking
    nlohmann_json::nlohmann_json
  PRIVATE
    httplib::httplib
)

if(KB_BUILD_TESTS)
  add_subdirectory(tests)
endif()
