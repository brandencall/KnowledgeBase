#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "kb/vector_store/embedding_provider.hpp"

namespace kb::vector_store {

struct OpenAiEmbeddingProviderConfig {
    // Base URL for an OpenAI-compatible embedding server, e.g.
    // "http://localhost:8080" or "http://host.tailnet:9931".
    std::string base_url;
    // Optional model name. Omitted from the request when empty.
    std::string model;
    // Optional bearer token.
    std::string api_key;
    // Expected embedding dimension. Used by dimensions() and validated in embed().
    std::size_t dimensions = 0;
};

// EmbeddingProvider implementation for OpenAI-compatible /v1/embeddings APIs.
// llama.cpp's embedding server exposes this API.
class OpenAiEmbeddingProvider : public EmbeddingProvider {
public:
    explicit OpenAiEmbeddingProvider(OpenAiEmbeddingProviderConfig config);

    std::vector<Embedding> embedTexts(const std::vector<std::string>& texts) const override;
    std::vector<EmbeddedChunk> embed(const std::vector<kb::chunking::Chunk>& chunks) const override;
    std::size_t dimensions() const override;

private:
    OpenAiEmbeddingProviderConfig config_;
};

} // namespace kb::vector_store
