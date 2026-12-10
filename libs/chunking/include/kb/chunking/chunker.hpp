#pragma once

#include <string_view>
#include <vector>

#include "kb/chunking/chunk.hpp"

namespace kb::chunking {

class Chunker {
public:
    virtual ~Chunker() = default;

    // Validate that the given source can be parsed by this chunker.
    virtual bool canParse(std::string_view source,
                          std::string_view source_path) const = 0;

    // Chunk the given source content. Implementations return an empty vector
    // until the concrete strategy is implemented.
    virtual std::vector<Chunk> chunk(std::string_view source,
                                     std::string_view source_path) const = 0;
};

} // namespace kb::chunking
