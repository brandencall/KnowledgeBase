#pragma once

#include <cstddef>
#include <string>

#include "kb/chunking/chunker.hpp"

namespace kb::chunking {

// AST-aware code chunker. C++ is the only supported language for now.
class CodeChunker : public Chunker {
public:
    struct Config {
        // Soft maximum chunk size, measured in non-whitespace characters
        // (cAST-style), used when merging/splitting AST nodes.
        std::size_t max_chunk_size = 2000;
        // Language/grammar to use (e.g. "cpp"). Defaults to C++.
        std::string language = "cpp";
    };

    CodeChunker() = default;
    explicit CodeChunker(Config config);

    bool canParse(std::string_view source,
                  std::string_view source_path) const override;

    std::vector<Chunk> chunk(std::string_view source,
                             std::string_view source_path) const override;

private:
    Config config_{};
};

} // namespace kb::chunking
