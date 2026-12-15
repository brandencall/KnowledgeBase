#include "kb/vector_store/openai_embedding_provider.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace kb::vector_store {
namespace {

using json = nlohmann::json;

struct BaseUrlParts {
    std::string host;
    int port = 80;
};

BaseUrlParts parseBaseUrl(const std::string& base_url) {
    std::string value = base_url;
    while (!value.empty() && value.back() == '/') {
        value.pop_back();
    }

    if (value.starts_with("https://")) {
        throw std::runtime_error("OpenAI embedding provider does not support HTTPS yet");
    }
    if (value.starts_with("http://")) {
        value.erase(0, std::string("http://").size());
    }

    const auto slash = value.find('/');
    if (slash != std::string::npos) {
        throw std::runtime_error("OpenAI embedding provider base_url must not include a path: " +
                                 base_url);
    }

    BaseUrlParts parts;
    const auto colon = value.rfind(':');
    if (colon == std::string::npos) {
        parts.host = value;
    } else {
        parts.host = value.substr(0, colon);
        const std::string port_text = value.substr(colon + 1);
        if (port_text.empty()) {
            throw std::runtime_error("invalid embedding base_url: " + base_url);
        }
        try {
            parts.port = std::stoi(port_text);
        } catch (const std::exception&) {
            throw std::runtime_error("invalid embedding port in base_url: " + base_url);
        }
    }
    if (parts.host.empty()) {
        throw std::runtime_error("invalid embedding host in base_url: " + base_url);
    }
    return parts;
}

std::string responseErrorMessage(const httplib::Result& res,
                                 const std::string& fallback) {
    if (!res) {
        return fallback + ": " + httplib::to_string(res.error());
    }

    try {
        const auto body = json::parse(res->body);
        if (body.contains("error")) {
            const auto& error = body["error"];
            if (error.is_string()) {
                return error.get<std::string>();
            }
            if (error.is_object() && error.contains("message") && error["message"].is_string()) {
                return error["message"].get<std::string>();
            }
        }
        if (body.contains("message") && body["message"].is_string()) {
            return body["message"].get<std::string>();
        }
    } catch (...) {
        // Fall through to raw body/status.
    }

    if (!res->body.empty()) {
        return fallback + ": " + res->body;
    }
    return fallback + ": HTTP " + std::to_string(res->status);
}

Embedding embeddingFromJson(const json& value, std::size_t expected_dimensions) {
    if (!value.is_array()) {
        throw std::runtime_error("embedding response entry is not an array");
    }
    if (expected_dimensions > 0 && value.size() != expected_dimensions) {
        throw std::runtime_error("embedding dimension mismatch: expected " +
                                 std::to_string(expected_dimensions) + ", got " +
                                 std::to_string(value.size()));
    }

    Embedding out;
    out.reserve(value.size());
    for (const auto& component : value) {
        if (!component.is_number()) {
            throw std::runtime_error("embedding component is not a number");
        }
        out.push_back(component.get<float>());
    }
    return out;
}

std::size_t indexFromJson(const json& value) {
    if (value.is_number_unsigned()) {
        return static_cast<std::size_t>(value.get<std::uint64_t>());
    }
    if (value.is_number_integer()) {
        const auto signed_index = value.get<std::int64_t>();
        if (signed_index < 0) {
            throw std::runtime_error("negative embedding index in response");
        }
        return static_cast<std::size_t>(signed_index);
    }
    throw std::runtime_error("embedding index is not an integer");
}

} // namespace

OpenAiEmbeddingProvider::OpenAiEmbeddingProvider(OpenAiEmbeddingProviderConfig config)
    : config_(std::move(config)) {}

std::size_t OpenAiEmbeddingProvider::dimensions() const {
    return config_.dimensions;
}

std::vector<Embedding> OpenAiEmbeddingProvider::embedTexts(
    const std::vector<std::string>& texts) const {
    if (texts.empty()) {
        return {};
    }

    json body = json::object();
    if (!config_.model.empty()) {
        body["model"] = config_.model;
    }
    body["input"] = texts;

    const auto url_parts = parseBaseUrl(config_.base_url);
    httplib::Client client(url_parts.host, url_parts.port);
    client.set_connection_timeout(5, 0);
    client.set_read_timeout(120, 0);
    client.set_write_timeout(30, 0);
    if (!config_.api_key.empty()) {
        client.set_default_headers({{"Authorization", "Bearer " + config_.api_key}});
    }

    const auto res = client.Post("/v1/embeddings", body.dump(), "application/json");
    if (!res) {
        throw std::runtime_error(responseErrorMessage(res, "embedding request failed"));
    }
    if (res->status < 200 || res->status >= 300) {
        throw std::runtime_error(responseErrorMessage(res, "embedding request failed"));
    }

    json parsed;
    try {
        parsed = json::parse(res->body);
    } catch (const std::exception& e) {
        throw std::runtime_error(std::string("failed to parse embedding response: ") + e.what());
    }
    if (!parsed.is_object() || !parsed.contains("data") || !parsed["data"].is_array()) {
        throw std::runtime_error("embedding response is missing data array");
    }

    std::vector<Embedding> vectors(texts.size());
    std::vector<bool> seen(texts.size(), false);

    for (const auto& item : parsed["data"]) {
        if (!item.is_object()) {
            throw std::runtime_error("embedding response data entry is not an object");
        }
        if (!item.contains("index")) {
            throw std::runtime_error("embedding response data entry is missing index");
        }
        if (!item.contains("embedding")) {
            throw std::runtime_error("embedding response data entry is missing embedding");
        }

        const std::size_t index = indexFromJson(item["index"]);
        if (index >= texts.size()) {
            throw std::runtime_error("embedding response index out of range: " +
                                     std::to_string(index));
        }
        if (seen[index]) {
            throw std::runtime_error("duplicate embedding response index: " +
                                     std::to_string(index));
        }

        vectors[index] = embeddingFromJson(item["embedding"], config_.dimensions);
        seen[index] = true;
    }

    for (std::size_t i = 0; i < texts.size(); ++i) {
        if (!seen[i]) {
            throw std::runtime_error("missing embedding for index: " + std::to_string(i));
        }
    }
    return vectors;
}

std::vector<EmbeddedChunk> OpenAiEmbeddingProvider::embed(
    const std::vector<kb::chunking::Chunk>& chunks) const {
    if (chunks.empty()) {
        return {};
    }

    std::vector<std::string> texts;
    texts.reserve(chunks.size());
    for (const auto& chunk : chunks) {
        texts.push_back(chunk.content);
    }

    const std::vector<Embedding> vectors = embedTexts(texts);
    if (vectors.size() != chunks.size()) {
        throw std::runtime_error("embedded chunk count does not match chunk count");
    }

    std::vector<EmbeddedChunk> out;
    out.reserve(chunks.size());
    for (std::size_t i = 0; i < chunks.size(); ++i) {
        out.push_back(EmbeddedChunk{chunks[i], vectors[i]});
    }
    return out;
}

} // namespace kb::vector_store
