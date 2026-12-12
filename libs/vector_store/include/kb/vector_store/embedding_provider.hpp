#pragma once

#include <cstddef>
#include <vector>

#include "kb/chunking/chunk.hpp"
#include "kb/vector_store/vector_store_types.hpp"

namespace kb::vector_store {

// Produces vector embeddings for chunks. Implementations may call a local
// or remote embedding model; this library only depends on the interface.
class EmbeddingProvider {
public:
    virtual ~EmbeddingProvider() = default;

    // Return one embedded chunk per input chunk, in the same order.
    virtual std::vector<EmbeddedChunk> embed(const std::vector<kb::chunking::Chunk>& chunks) const = 0;

    // Dimensionality of the embeddings produced by this provider.
    virtual std::size_t dimensions() const = 0;
};

} // namespace kb::vector_store
