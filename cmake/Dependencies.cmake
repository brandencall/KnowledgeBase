include(FetchContent)

# GoogleTest
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_Declare(
  googletest
  GIT_REPOSITORY https://github.com/google/googletest.git
  GIT_TAG        v1.15.2
)
FetchContent_MakeAvailable(googletest)

# libuuid (Linux/util-linux implementation) for UUID generation.
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(UUID QUIET uuid)
endif()
if(NOT UUID_FOUND)
  find_path(UUID_INCLUDE_DIR uuid/uuid.h)
  find_library(UUID_LIBRARY uuid)
  if(UUID_INCLUDE_DIR AND UUID_LIBRARY)
    set(UUID_FOUND TRUE)
    set(UUID_INCLUDE_DIRS "${UUID_INCLUDE_DIR}")
    set(UUID_LIBRARIES "${UUID_LIBRARY}")
  endif()
endif()
if(NOT UUID_FOUND)
  message(FATAL_ERROR "libuuid not found. Install util-linux/libuuid development headers (uuid/uuid.h).")
endif()

# tree-sitter core (C library). The tagged source does not provide a CMake target
# we rely on here, so we fetch the source and build a small static library ourselves.
FetchContent_Declare(
  tree_sitter
  GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter.git
  GIT_TAG        v0.25.9
)
FetchContent_GetProperties(tree_sitter)
if(NOT tree_sitter_POPULATED)
  if(POLICY CMP0169)
    cmake_policy(PUSH)
    cmake_policy(SET CMP0169 OLD)
  endif()
  FetchContent_Populate(tree_sitter)
  if(POLICY CMP0169)
    cmake_policy(POP)
  endif()
  add_library(tree-sitter STATIC ${tree_sitter_SOURCE_DIR}/lib/src/lib.c)
  target_include_directories(tree-sitter
    PUBLIC ${tree_sitter_SOURCE_DIR}/lib/include
  )
endif()

# tree-sitter-cpp grammar (C++ only for now)
FetchContent_Declare(
  tree_sitter_cpp
  GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-cpp.git
  GIT_TAG        v0.23.4
)
FetchContent_GetProperties(tree_sitter_cpp)
if(NOT tree_sitter_cpp_POPULATED)
  if(POLICY CMP0169)
    cmake_policy(PUSH)
    cmake_policy(SET CMP0169 OLD)
  endif()
  FetchContent_Populate(tree_sitter_cpp)
  if(POLICY CMP0169)
    cmake_policy(POP)
  endif()
  add_library(tree-sitter-cpp STATIC
    ${tree_sitter_cpp_SOURCE_DIR}/src/parser.c
    ${tree_sitter_cpp_SOURCE_DIR}/src/scanner.c
  )
  target_include_directories(tree-sitter-cpp
    PUBLIC ${tree_sitter_cpp_SOURCE_DIR}/bindings/c
  )
  target_link_libraries(tree-sitter-cpp PUBLIC tree-sitter)
endif()

# tree-sitter-python grammar
FetchContent_Declare(
  tree_sitter_python
  GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-python.git
  GIT_TAG        v0.25.0
)
FetchContent_GetProperties(tree_sitter_python)
if(NOT tree_sitter_python_POPULATED)
  if(POLICY CMP0169)
    cmake_policy(PUSH)
    cmake_policy(SET CMP0169 OLD)
  endif()
  FetchContent_Populate(tree_sitter_python)
  if(POLICY CMP0169)
    cmake_policy(POP)
  endif()
  add_library(tree-sitter-python STATIC
    ${tree_sitter_python_SOURCE_DIR}/src/parser.c
    ${tree_sitter_python_SOURCE_DIR}/src/scanner.c
  )
  target_include_directories(tree-sitter-python
    PUBLIC ${tree_sitter_python_SOURCE_DIR}/bindings/c
  )
  target_link_libraries(tree-sitter-python PUBLIC tree-sitter)
endif()

# nlohmann_json (header-only JSON library)
FetchContent_Declare(
  nlohmann_json
  GIT_REPOSITORY https://github.com/nlohmann/json.git
  GIT_TAG        v3.11.3
)
FetchContent_MakeAvailable(nlohmann_json)

# cpp-httplib (header-only HTTP/HTTPS client-server library)
FetchContent_Declare(
  cpp_httplib
  GIT_REPOSITORY https://github.com/yhirose/cpp-httplib.git
  GIT_TAG        v0.18.3
)
FetchContent_MakeAvailable(cpp_httplib)
