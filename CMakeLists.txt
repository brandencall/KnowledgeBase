cmake_minimum_required(VERSION 3.24)
project(knowledgebase VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(KB_BUILD_TESTS "Build tests" ON)
if(KB_BUILD_TESTS)
  enable_testing()
endif()

include(cmake/Dependencies.cmake)

add_subdirectory(libs/chunking)
add_subdirectory(libs/vector_store)
add_subdirectory(apps/cli)
