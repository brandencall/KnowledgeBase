#pragma once

#include <cstddef>

#include "kb/chunking/chunker.hpp"

namespace kb::chunking {

// Simple sliding-window chunker for plain text documents.
class TextChunker : public Chunker {
public:
    struct Config {
        // Window size in characters.
        std::size_t window_size = 1000;
        // Overlap between consecutive windows in characters.
        std::size_t overlap = 200;
    };

    TextChunker() = default;
    explicit TextChunker(Config config);

    bool canParse(std::string_view source,
                  std::string_view source_path) const override;

    std::vector<Chunk> chunk(std::string_view source,
                             std::string_view source_path) const override;

private:
    Config config_{};
};

} // namespace kb::chunking
