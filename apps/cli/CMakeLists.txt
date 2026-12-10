add_executable(kb_cli
  main.cpp
)

target_link_libraries(kb_cli
  PRIVATE
    kb::chunking
)

target_compile_features(kb_cli PRIVATE cxx_std_20)
