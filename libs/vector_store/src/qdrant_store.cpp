#include "kb/vector_store/qdrant_store.hpp"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace kb::vector_store {
namespace {

using json = nlohmann::json;

std::string distanceToString(Distance distance) {
    switch (distance) {
    case Distance::Cosine:
        return "Cosine";
    case Distance::Dot:
        return "Dot";
    case Distance::Euclid:
        return "Euclid";
    }
    return "Cosine";
}

json chunkMetadataToJson(const kb::chunking::ChunkMetadata& metadata) {
    return json{
        {"source", metadata.source},
        {"document_type", metadata.document_type},
        {"element_type", metadata.element_type},
        {"name", metadata.name},
        {"language", metadata.language},
        {"hierarchy", metadata.hierarchy},
    };
}

json chunkToPayload(const kb::chunking::Chunk& chunk) {
    return json{
        {"content", chunk.content},
        {"start_line", chunk.start_line},
        {"end_line", chunk.end_line},
        {"parent_id", chunk.parent_id},
        {"metadata", chunkMetadataToJson(chunk.metadata)},
    };
}

kb::chunking::ChunkMetadata metadataFromJson(const json& j) {
    kb::chunking::ChunkMetadata m;
    if (!j.is_object()) {
        return m;
    }
    m.source = j.value("source", "");
    m.document_type = j.value("document_type", "");
    m.element_type = j.value("element_type", "");
    m.name = j.value("name", "");
    m.language = j.value("language", "");
    if (j.contains("hierarchy") && j["hierarchy"].is_array()) {
        for (const auto& item : j["hierarchy"]) {
            if (item.is_string()) {
                m.hierarchy.push_back(item.get<std::string>());
            }
        }
    }
    return m;
}

kb::chunking::Chunk chunkFromPayload(const json& payload, const std::string& point_id) {
    kb::chunking::Chunk c;
    c.id = point_id;
    if (!payload.is_object()) {
        return c;
    }
    c.content = payload.value("content", "");
    c.start_line = payload.value("start_line", std::size_t{0});
    c.end_line = payload.value("end_line", std::size_t{0});
    c.parent_id = payload.value("parent_id", "");
    if (payload.contains("metadata")) {
        c.metadata = metadataFromJson(payload["metadata"]);
    }
    // Prefer explicit payload fields; fall back to point id.
    if (c.id.empty() && payload.contains("id") && payload["id"].is_string()) {
        c.id = payload["id"].get<std::string>();
    }
    return c;
}

std::string errorMessageFromResponse(const httplib::Result& res,
                                     const std::string& fallback) {
    if (!res) {
        return fallback + ": " + httplib::to_string(res.error());
    }
    try {
        const auto body = json::parse(res->body);
        if (body.contains("status_error") && body["status_error"].is_string()) {
            return body["status_error"].get<std::string>();
        }
        if (body.contains("error") && body["error"].is_string()) {
            return body["error"].get<std::string>();
        }
        if (body.contains("status") && body["status"].is_object()) {
            const auto& status = body["status"];
            if (status.contains("error") && status["error"].is_string()) {
                return status["error"].get<std::string>();
            }
        }
    } catch (...) {
        // Fall back to raw body/status.
    }
    if (!res->body.empty()) {
        return fallback + ": " + res->body;
    }
    return fallback + ": HTTP " + std::to_string(res->status);
}

bool isAlreadyExistsResponse(const httplib::Result& res) {
    if (!res) {
        return false;
    }
    if (res->status == 409) {
        return true;
    }
    try {
        const auto body = json::parse(res->body);
        if (body.contains("status_error") && body["status_error"].is_string()) {
            const auto msg = body["status_error"].get<std::string>();
            return msg.find("already exists") != std::string::npos;
        }
    } catch (...) {
    }
    return false;
}

json makeSourceFilter(const std::string& source) {
    return json{
        {"must", json::array({
            json{
                {"key", "metadata.source"},
                {"match", json{{"value", source}}}
            }
        })}
    };
}

} // namespace

struct QdrantStore::Impl {
    VectorStoreConfig config;

    explicit Impl(VectorStoreConfig cfg) : config(std::move(cfg)) {}

    httplib::Client makeClient() const {
        httplib::Client client(config.host, config.port);
        client.set_connection_timeout(5, 0);
        client.set_read_timeout(30, 0);
        client.set_write_timeout(30, 0);
        if (!config.api_key.empty()) {
            client.set_default_headers({{"api-key", config.api_key}});
        }
        return client;
    }

    std::string collectionPath(const std::string& suffix = "") const {
        return "/collections/" + config.collection + suffix;
    }
};

QdrantStore::QdrantStore(VectorStoreConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

QdrantStore::~QdrantStore() = default;

QdrantStore::QdrantStore(QdrantStore&&) noexcept = default;
QdrantStore& QdrantStore::operator=(QdrantStore&&) noexcept = default;

Status QdrantStore::ensureCollection() {
    if (impl_->config.collection.empty()) {
        return Status::Error("collection name is empty");
    }
    if (impl_->config.vector_size == 0) {
        return Status::Error("vector_size must be greater than 0");
    }

    const json body = {
        {"vectors", json{
            {"size", impl_->config.vector_size},
            {"distance", distanceToString(impl_->config.distance)}
        }}
    };

    auto client = impl_->makeClient();
    auto res = client.Put(impl_->collectionPath().c_str(), body.dump(), "application/json");
    if (!res) {
        return Status::Error(errorMessageFromResponse(res, "failed to create collection"));
    }
    if (res->status >= 200 && res->status < 300) {
        return Status::Ok();
    }
    if (isAlreadyExistsResponse(res)) {
        return Status::Ok();
    }
    return Status::Error(errorMessageFromResponse(res, "failed to create collection"));
}

Status QdrantStore::upsert(const std::vector<kb::chunking::Chunk>& chunks,
                           const EmbeddingProvider& embedder,
                           UpsertResult* result) {
    if (chunks.empty()) {
        if (result) {
            result->upserted = 0;
        }
        return Status::Ok();
    }

    const std::vector<EmbeddedChunk> items = embedder.embed(chunks);
    if (items.size() != chunks.size()) {
        return Status::Error("embedded chunk count does not match chunk count");
    }

    return upsert(items, result);
}

Status QdrantStore::upsert(const std::vector<EmbeddedChunk>& items,
                           UpsertResult* result) {
    if (items.empty()) {
        if (result) {
            result->upserted = 0;
        }
        return Status::Ok();
    }
    if (impl_->config.collection.empty()) {
        return Status::Error("collection name is empty");
    }

    json points = json::array();
    for (const auto& item : items) {
        if (impl_->config.vector_size > 0 && item.vector.size() != impl_->config.vector_size) {
            return Status::Error("vector dimension does not match configured vector_size");
        }

        points.push_back(json{
            {"id", item.chunk.id},
            {"vector", item.vector},
            {"payload", chunkToPayload(item.chunk)},
        });
    }

    const json body = {{"points", points}};

    auto client = impl_->makeClient();
    auto res = client.Put(impl_->collectionPath("/points?wait=true").c_str(), body.dump(),
                          "application/json");
    if (!res) {
        return Status::Error(errorMessageFromResponse(res, "failed to upsert points"));
    }
    if (res->status < 200 || res->status >= 300) {
        return Status::Error(errorMessageFromResponse(res, "failed to upsert points"));
    }

    if (result) {
        result->upserted = items.size();
    }
    return Status::Ok();
}

Status QdrantStore::search(const SearchRequest& request,
                           std::vector<SearchHit>* hits) const {
    if (!hits) {
        return Status::Error("hits output is null");
    }
    hits->clear();

    if (impl_->config.collection.empty()) {
        return Status::Error("collection name is empty");
    }

    json body = {
        {"vector", request.query},
        {"limit", request.limit},
        {"with_payload", true},
    };
    if (!request.source_filter.empty()) {
        body["filter"] = makeSourceFilter(request.source_filter);
    }

    auto client = impl_->makeClient();
    auto res = client.Post(impl_->collectionPath("/points/search").c_str(), body.dump(),
                           "application/json");
    if (!res) {
        return Status::Error(errorMessageFromResponse(res, "failed to search points"));
    }
    if (res->status < 200 || res->status >= 300) {
        return Status::Error(errorMessageFromResponse(res, "failed to search points"));
    }

    json parsed;
    try {
        parsed = json::parse(res->body);
    } catch (const std::exception& e) {
        return Status::Error(std::string("failed to parse search response: ") + e.what());
    }

    if (!parsed.contains("result") || !parsed["result"].is_array()) {
        return Status::Ok();
    }

    for (const auto& item : parsed["result"]) {
        SearchHit hit;
        if (item.contains("id")) {
            if (item["id"].is_string()) {
                hit.id = item["id"].get<std::string>();
            } else if (item["id"].is_number_unsigned()) {
                hit.id = std::to_string(item["id"].get<std::uint64_t>());
            } else if (item["id"].is_number_integer()) {
                hit.id = std::to_string(item["id"].get<std::int64_t>());
            } else {
                hit.id = item["id"].dump();
            }
        }
        hit.score = item.value("score", 0.0f);

        json payload = item.contains("payload") && item["payload"].is_object() ? item["payload"]
                                                                              : json::object();
        hit.chunk = chunkFromPayload(payload, hit.id);
        if (hit.chunk.id.empty()) {
            hit.chunk.id = hit.id;
        }
        hits->push_back(std::move(hit));
    }

    return Status::Ok();
}

Status QdrantStore::deleteByIds(const std::vector<std::string>& ids,
                                DeleteResult* result) {
    if (ids.empty()) {
        if (result) {
            result->deleted = 0;
        }
        return Status::Ok();
    }
    if (impl_->config.collection.empty()) {
        return Status::Error("collection name is empty");
    }

    const json body = {{"points", ids}};

    auto client = impl_->makeClient();
    auto res = client.Post(impl_->collectionPath("/points/delete?wait=true").c_str(),
                           body.dump(), "application/json");
    if (!res) {
        return Status::Error(errorMessageFromResponse(res, "failed to delete points"));
    }
    if (res->status < 200 || res->status >= 300) {
        return Status::Error(errorMessageFromResponse(res, "failed to delete points"));
    }

    if (result) {
        result->deleted = ids.size();
    }
    return Status::Ok();
}

Status QdrantStore::deleteBySource(const std::string& source,
                                   DeleteResult* result) {
    if (source.empty()) {
        return Status::Error("source is empty");
    }
    if (impl_->config.collection.empty()) {
        return Status::Error("collection name is empty");
    }

    const json body = {{"filter", makeSourceFilter(source)}};

    auto client = impl_->makeClient();
    auto res = client.Post(impl_->collectionPath("/points/delete?wait=true").c_str(),
                           body.dump(), "application/json");
    if (!res) {
        return Status::Error(errorMessageFromResponse(res, "failed to delete points by source"));
    }
    if (res->status < 200 || res->status >= 300) {
        return Status::Error(errorMessageFromResponse(res, "failed to delete points by source"));
    }

    if (result) {
        // Qdrant delete-by-filter response doesn't report count; leave as 0.
        result->deleted = 0;
    }
    return Status::Ok();
}

const VectorStoreConfig& QdrantStore::config() const {
    return impl_->config;
}

} // namespace kb::vector_store
