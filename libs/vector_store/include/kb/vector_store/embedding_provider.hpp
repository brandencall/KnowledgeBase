#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "kb/chunking/chunk.hpp"
#include "kb/vector_store/vector_store_types.hpp"

namespace kb::vector_store {

// Produces vector embeddings for text. Implementations may call a local
// or remote embedding model; this library only depends on the interface.
class EmbeddingProvider {
public:
    virtual ~EmbeddingProvider() = default;

    // Return one embedding per input text, in the same order.
    virtual std::vector<Embedding> embedTexts(const std::vector<std::string>& texts) const = 0;

    // Return one embedded chunk per input chunk, in the same order.
    virtual std::vector<EmbeddedChunk> embed(const std::vector<kb::chunking::Chunk>& chunks) const = 0;

    // Dimensionality of the embeddings produced by this provider.
    virtual std::size_t dimensions() const = 0;
};

} // namespace kb::vector_store
