#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "kb/chunking/chunk.hpp"
#include "kb/vector_store/embedding_provider.hpp"
#include "kb/vector_store/vector_store_types.hpp"

namespace kb::vector_store {

// Stores chunk vectors in a Qdrant collection via the Qdrant REST API.
//
// This header defines the public interface; the implementation lives in
// src/qdrant_store.cpp. Methods currently return placeholder results until the
// REST transport is implemented.
class QdrantStore {
public:
    explicit QdrantStore(VectorStoreConfig config);
    ~QdrantStore();

    QdrantStore(const QdrantStore&) = delete;
    QdrantStore& operator=(const QdrantStore&) = delete;
    QdrantStore(QdrantStore&&) noexcept;
    QdrantStore& operator=(QdrantStore&&) noexcept;

    // Ensure the configured collection exists (create it if missing) with the
    // configured vector size and distance.
    Status ensureCollection();

    // Embed chunk contents with the provider, then upsert the resulting points.
    // Fails if the number of embeddings does not match the number of chunks.
    Status upsert(const std::vector<kb::chunking::Chunk>& chunks,
                  const EmbeddingProvider& embedder,
                  UpsertResult* result = nullptr);

    // Upsert pre-computed chunk+vector items.
    Status upsert(const std::vector<EmbeddedChunk>& items,
                  UpsertResult* result = nullptr);

    // Search for the nearest chunks to `request.query`.
    Status search(const SearchRequest& request,
                  std::vector<SearchHit>* hits) const;

    // Delete points by their chunk/point IDs.
    Status deleteByIds(const std::vector<std::string>& ids,
                       DeleteResult* result = nullptr);

    // Delete all points whose payload source matches `source`.
    Status deleteBySource(const std::string& source,
                          DeleteResult* result = nullptr);

    const VectorStoreConfig& config() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace kb::vector_store
