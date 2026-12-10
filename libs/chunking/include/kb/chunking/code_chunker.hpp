#pragma once

#include <cstddef>

#include "kb/chunking/chunker.hpp"

namespace kb::chunking {

// AST-aware code chunker. C++ is the only supported language for now.
class CodeChunker : public Chunker {
public:
    struct Config {
        // Soft maximum chunk size in bytes used when merging/splitting nodes.
        std::size_t max_chunk_bytes = 1500;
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
