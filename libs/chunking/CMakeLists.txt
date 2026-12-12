add_library(kb_chunking
  src/code_chunker.cpp
  src/languages/cpp_language_strategy.cpp
  src/languages/python_language_strategy.cpp
  src/text_chunker.cpp
)
add_library(kb::chunking ALIAS kb_chunking)

target_include_directories(kb_chunking
  PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
  PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(kb_chunking PUBLIC cxx_std_20)

target_include_directories(kb_chunking
  PUBLIC
    ${UUID_INCLUDE_DIRS}
)

target_link_libraries(kb_chunking
  PUBLIC
    tree-sitter
    tree-sitter-cpp
    tree-sitter-python
    ${UUID_LIBRARIES}
)

if(KB_BUILD_TESTS)
  add_subdirectory(tests)
endif()
