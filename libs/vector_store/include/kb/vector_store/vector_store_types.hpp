#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "kb/chunking/chunk.hpp"

namespace kb::vector_store {

using Embedding = std::vector<float>;

// A chunk paired with its embedding vector. Keeps vector and metadata together
// so they cannot get out of sync.
struct EmbeddedChunk {
    kb::chunking::Chunk chunk;
    Embedding vector;
};

enum class Distance {
    Cosine,
    Dot,
    Euclid,
};

struct VectorStoreConfig {
    std::string host = "localhost";
    int port = 6333;
    std::string api_key;
    bool use_tls = false;
    // Name of the collection/index to store points in.
    std::string collection;
    // Dimensionality of vectors stored in the collection.
    std::size_t vector_size = 0;
    Distance distance = Distance::Cosine;
};

struct Status {
    bool ok = true;
    std::string message;

    static Status Ok() { return {}; }
    static Status Error(std::string msg) { return Status{false, std::move(msg)}; }
};

struct UpsertResult {
    std::size_t upserted = 0;
};

struct SearchHit {
    std::string id;
    float score = 0.0f;
    kb::chunking::Chunk chunk;
};

struct SearchRequest {
    Embedding query;
    std::size_t limit = 10;
    // Optional filter: restrict results to chunks whose metadata.source matches.
    std::string source_filter;
};

struct DeleteResult {
    std::size_t deleted = 0;
};

} // namespace kb::vector_store
