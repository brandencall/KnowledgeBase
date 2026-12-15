#include <gtest/gtest.h>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "kb/chunking/chunk.hpp"
#include "kb/vector_store/embedding_provider.hpp"
#include "kb/vector_store/qdrant_store.hpp"

namespace kb::vector_store {
namespace {

using json = nlohmann::json;

struct CapturedRequest {
    std::string method;
    std::string path;
    std::string body;
    std::string api_key;
};

class FakeQdrantServer {
public:
    FakeQdrantServer() {
        using namespace httplib;

        server_.Put(R"(.*)", [this](const Request& req, Response& res) { handle("PUT", req, res); });
        server_.Post(R"(.*)", [this](const Request& req, Response& res) { handle("POST", req, res); });
        server_.Get(R"(.*)", [this](const Request& req, Response& res) { handle("GET", req, res); });
        server_.Delete(R"(.*)", [this](const Request& req, Response& res) { handle("DELETE", req, res); });

        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this]() { server_.listen_after_bind(); });

        // Wait until the server is ready to accept connections.
        for (int i = 0; i < 50 && !server_.is_running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    ~FakeQdrantServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    FakeQdrantServer(const FakeQdrantServer&) = delete;
    FakeQdrantServer& operator=(const FakeQdrantServer&) = delete;

    int port() const { return port_; }

    void enqueueJson(int status, const json& body) {
        ResponseSpec spec;
        spec.status = status;
        spec.body = body.dump();
        spec.content_type = "application/json";
        responses_.push_back(std::move(spec));
    }

    void enqueueRaw(int status, const std::string& body,
                    const std::string& content_type = "text/plain") {
        ResponseSpec spec;
        spec.status = status;
        spec.body = body;
        spec.content_type = content_type;
        responses_.push_back(std::move(spec));
    }

    std::size_t requestCount() const { return requests_.size(); }

    const CapturedRequest& request(std::size_t index) const { return requests_.at(index); }
    const CapturedRequest& lastRequest() const { return requests_.back(); }

    std::optional<CapturedRequest> findRequest(const std::string& method,
                                               const std::string& path) const {
        for (const auto& r : requests_) {
            if (r.method == method && r.path == path) {
                return r;
            }
        }
        return std::nullopt;
    }

private:
    struct ResponseSpec {
        int status = 200;
        std::string body = "{}";
        std::string content_type = "application/json";
    };

    void handle(const std::string& method, const httplib::Request& req, httplib::Response& res) {
        CapturedRequest captured;
        captured.method = method;
        captured.path = req.target; // full target including query string
        captured.body = req.body;
        if (req.has_header("api-key")) {
            captured.api_key = req.get_header_value("api-key");
        }
        requests_.push_back(captured);

        if (next_response_ < responses_.size()) {
            const auto& spec = responses_[next_response_++];
            res.status = spec.status;
            res.set_content(spec.body, spec.content_type);
            return;
        }

        // Default: Qdrant-style success response.
        res.status = 200;
        res.set_content(R"({"status":"ok","result":true})", "application/json");
    }

    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
    std::vector<ResponseSpec> responses_;
    std::size_t next_response_ = 0;
    std::vector<CapturedRequest> requests_;
};

class FakeEmbeddingProvider : public EmbeddingProvider {
public:
    explicit FakeEmbeddingProvider(std::size_t dims) : dims_(dims) {}

    std::vector<Embedding> embedTexts(const std::vector<std::string>& texts) const override {
        seen_texts_ = texts;
        std::vector<Embedding> out;
        out.reserve(texts.size());
        for (std::size_t i = 0; i < texts.size(); ++i) {
            Embedding v(dims_, 0.0f);
            for (std::size_t d = 0; d < dims_; ++d) {
                v[d] = static_cast<float>(i + 1) + static_cast<float>(d) / 10.0f;
            }
            out.push_back(std::move(v));
        }
        return out;
    }

    std::vector<EmbeddedChunk> embed(const std::vector<kb::chunking::Chunk>& chunks) const override {
        seen_chunks_ = chunks;
        std::vector<std::string> texts;
        texts.reserve(chunks.size());
        for (const auto& c : chunks) texts.push_back(c.content);
        const auto vectors = embedTexts(texts);
        std::vector<EmbeddedChunk> out;
        out.reserve(chunks.size());
        for (std::size_t i = 0; i < chunks.size(); ++i) {
            out.push_back(EmbeddedChunk{chunks[i], vectors[i]});
        }
        return out;
    }

    std::size_t dimensions() const override { return dims_; }

    const std::vector<kb::chunking::Chunk>& seenChunks() const { return seen_chunks_; }
    const std::vector<std::string>& seenTexts() const { return seen_texts_; }

private:
    std::size_t dims_ = 0;
    mutable std::vector<kb::chunking::Chunk> seen_chunks_;
    mutable std::vector<std::string> seen_texts_;
};

class BadCountEmbeddingProvider : public EmbeddingProvider {
public:
    explicit BadCountEmbeddingProvider(std::size_t dims) : dims_(dims) {}

    std::vector<Embedding> embedTexts(const std::vector<std::string>& /*texts*/) const override {
        return {};
    }

    std::vector<EmbeddedChunk> embed(const std::vector<kb::chunking::Chunk>& /*chunks*/) const override {
        return {}; // wrong count on purpose
    }

    std::size_t dimensions() const override { return dims_; }

private:
    std::size_t dims_ = 0;
};

kb::chunking::Chunk makeChunk(const std::string& id,
                              const std::string& content,
                              const std::string& source = "docs/a.txt",
                              std::size_t start_line = 1,
                              std::size_t end_line = 2) {
    kb::chunking::Chunk c;
    c.id = id;
    c.content = content;
    c.start_line = start_line;
    c.end_line = end_line;
    c.metadata.source = source;
    c.metadata.document_type = "text";
    c.metadata.element_type = "text_window";
    c.metadata.name = "";
    c.metadata.language = "";
    c.metadata.hierarchy = {};
    c.parent_id = "";
    return c;
}

kb::chunking::Chunk makeRichChunk() {
    kb::chunking::Chunk c;
    c.id = "11111111-1111-1111-1111-111111111111";
    c.content = "int add(int a, int b) { return a + b; }";
    c.start_line = 10;
    c.end_line = 12;
    c.metadata.source = "src/math.cpp";
    c.metadata.document_type = "code";
    c.metadata.element_type = "function_definition";
    c.metadata.name = "add";
    c.metadata.language = "cpp";
    c.metadata.hierarchy = {"math", "add"};
    c.parent_id = "parent-0000-0000-0000-000000000000";
    return c;
}

VectorStoreConfig makeConfig(int port) {
    VectorStoreConfig config;
    config.host = "127.0.0.1";
    config.port = port;
    config.use_tls = false;
    config.collection = "chunks";
    config.vector_size = 4;
    config.distance = Distance::Cosine;
    return config;
}

json okResult(const json& result = json::object()) {
    return json{{"status", "ok"}, {"result", result}, {"time", 0.01}};
}

} // namespace

TEST(QdrantStoreTest, ConstructsWithConfig) {
    VectorStoreConfig config;
    config.collection = "chunks";
    config.vector_size = 4;
    config.distance = Distance::Cosine;

    QdrantStore store(config);

    EXPECT_EQ(store.config().collection, "chunks");
    EXPECT_EQ(store.config().vector_size, 4u);
    EXPECT_EQ(store.config().distance, Distance::Cosine);
}

TEST(QdrantStoreEnsureCollectionTest, SendsCreateCollectionRequest) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(true));

    QdrantStore store(makeConfig(server.port()));
    const Status st = store.ensureCollection();

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "PUT");
    EXPECT_EQ(req.path, "/collections/chunks");

    const auto body = json::parse(req.body);
    ASSERT_TRUE(body.contains("vectors"));
    EXPECT_EQ(body["vectors"]["size"], 4);
    EXPECT_EQ(body["vectors"]["distance"], "Cosine");
}

TEST(QdrantStoreEnsureCollectionTest, SendsApiKeyHeaderWhenConfigured) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(true));

    VectorStoreConfig config = makeConfig(server.port());
    config.api_key = "secret-key";
    QdrantStore store(config);

    const Status st = store.ensureCollection();

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    EXPECT_EQ(server.lastRequest().api_key, "secret-key");
}

TEST(QdrantStoreEnsureCollectionTest, TreatsAlreadyExistsAsSuccess) {
    FakeQdrantServer server;
    // Qdrant returns a 409/conflict-style error when the collection exists; the
    // store should treat this as an idempotent success.
    server.enqueueJson(409, json{{"status", "error"},
                                 {"result", nullptr},
                                 {"status_code", 409},
                                 {"status_error", "already exists"}});

    QdrantStore store(makeConfig(server.port()));
    const Status st = store.ensureCollection();

    EXPECT_TRUE(st.ok) << st.message;
}

TEST(QdrantStoreEnsureCollectionTest, SurfacesServerError) {
    FakeQdrantServer server;
    server.enqueueJson(500, json{{"status", "error"}, {"status_error", "boom"}});

    QdrantStore store(makeConfig(server.port()));
    const Status st = store.ensureCollection();

    EXPECT_FALSE(st.ok);
    EXPECT_NE(st.message.find("boom"), std::string::npos);
}

TEST(QdrantStoreUpsertTest, UpsertsEmbeddedChunksWithPayload) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(json{{"status", "completed"}}));

    QdrantStore store(makeConfig(server.port()));
    const auto chunk = makeRichChunk();
    const std::vector<EmbeddedChunk> items = {{chunk, {0.1f, 0.2f, 0.3f, 0.4f}}};

    UpsertResult result;
    const Status st = store.upsert(items, &result);

    EXPECT_TRUE(st.ok) << st.message;
    EXPECT_EQ(result.upserted, 1u);
    ASSERT_EQ(server.requestCount(), 1u);

    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "PUT");
    EXPECT_EQ(req.path, "/collections/chunks/points?wait=true");

    const auto body = json::parse(req.body);
    ASSERT_TRUE(body.contains("points"));
    ASSERT_EQ(body["points"].size(), 1u);
    const auto& point = body["points"][0];

    EXPECT_EQ(point["id"], chunk.id);
    ASSERT_EQ(point["vector"].size(), 4u);
    EXPECT_FLOAT_EQ(point["vector"][0].get<float>(), 0.1f);
    EXPECT_FLOAT_EQ(point["vector"][3].get<float>(), 0.4f);

    ASSERT_TRUE(point.contains("payload"));
    const auto& payload = point["payload"];
    EXPECT_EQ(payload["content"], chunk.content);
    EXPECT_EQ(payload["start_line"], chunk.start_line);
    EXPECT_EQ(payload["end_line"], chunk.end_line);
    EXPECT_EQ(payload["parent_id"], chunk.parent_id);

    ASSERT_TRUE(payload.contains("metadata"));
    const auto& meta = payload["metadata"];
    EXPECT_EQ(meta["source"], chunk.metadata.source);
    EXPECT_EQ(meta["document_type"], chunk.metadata.document_type);
    EXPECT_EQ(meta["element_type"], chunk.metadata.element_type);
    EXPECT_EQ(meta["name"], chunk.metadata.name);
    EXPECT_EQ(meta["language"], chunk.metadata.language);
    ASSERT_TRUE(meta["hierarchy"].is_array());
    ASSERT_EQ(meta["hierarchy"].size(), 2u);
    EXPECT_EQ(meta["hierarchy"][0], "math");
    EXPECT_EQ(meta["hierarchy"][1], "add");
}

TEST(QdrantStoreUpsertTest, PreservesOrderForMultipleChunks) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(json{{"status", "completed"}}));

    QdrantStore store(makeConfig(server.port()));
    std::vector<EmbeddedChunk> items = {
        {makeChunk("id-1", "first", "doc.txt", 1, 1), {1.0f, 0.0f, 0.0f, 0.0f}},
        {makeChunk("id-2", "second", "doc.txt", 2, 2), {0.0f, 1.0f, 0.0f, 0.0f}},
    };

    UpsertResult result;
    const Status st = store.upsert(items, &result);

    EXPECT_TRUE(st.ok) << st.message;
    EXPECT_EQ(result.upserted, 2u);
    ASSERT_EQ(server.requestCount(), 1u);
    const auto body = json::parse(server.lastRequest().body);
    ASSERT_EQ(body["points"].size(), 2u);
    EXPECT_EQ(body["points"][0]["id"], "id-1");
    EXPECT_EQ(body["points"][0]["payload"]["content"], "first");
    EXPECT_EQ(body["points"][1]["id"], "id-2");
    EXPECT_EQ(body["points"][1]["payload"]["content"], "second");
}

TEST(QdrantStoreUpsertTest, EmptyInputIsNoopSuccess) {
    FakeQdrantServer server;
    QdrantStore store(makeConfig(server.port()));

    UpsertResult result;
    const Status st = store.upsert(std::vector<EmbeddedChunk>{}, &result);

    EXPECT_TRUE(st.ok) << st.message;
    EXPECT_EQ(result.upserted, 0u);
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(QdrantStoreUpsertTest, RejectsWrongVectorDimensionOnAnyItem) {
    FakeQdrantServer server;
    QdrantStore store(makeConfig(server.port())); // vector_size = 4

    std::vector<EmbeddedChunk> items = {
        {makeChunk("id-1", "one"), {1.0f, 0.0f, 0.0f, 0.0f}},
        {makeChunk("id-2", "two"), {1.0f, 0.0f}}, // wrong dimension
    };

    const Status st = store.upsert(items);

    EXPECT_FALSE(st.ok);
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(QdrantStoreUpsertTest, RejectsWrongVectorDimension) {
    FakeQdrantServer server;
    QdrantStore store(makeConfig(server.port())); // vector_size = 4

    std::vector<EmbeddedChunk> items = {
        {makeChunk("id-1", "one"), {1.0f, 0.0f}}, // wrong dimension
    };

    const Status st = store.upsert(items);

    EXPECT_FALSE(st.ok);
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(QdrantStoreUpsertTest, SurfacesServerError) {
    FakeQdrantServer server;
    server.enqueueJson(400, json{{"status", "error"}, {"status_error", "bad vector"}});

    QdrantStore store(makeConfig(server.port()));
    std::vector<EmbeddedChunk> items = {
        {makeChunk("id-1", "one"), {1.0f, 0.0f, 0.0f, 0.0f}},
    };

    const Status st = store.upsert(items);

    EXPECT_FALSE(st.ok);
    EXPECT_NE(st.message.find("bad vector"), std::string::npos);
}

TEST(QdrantStoreUpsertTest, EmbedsWithProviderThenUpserts) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(json{{"status", "completed"}}));

    QdrantStore store(makeConfig(server.port()));
    FakeEmbeddingProvider provider(4);
    std::vector<kb::chunking::Chunk> chunks = {
        makeChunk("id-1", "alpha"),
        makeChunk("id-2", "beta"),
    };

    UpsertResult result;
    const Status st = store.upsert(chunks, provider, &result);

    EXPECT_TRUE(st.ok) << st.message;
    EXPECT_EQ(result.upserted, 2u);
    ASSERT_EQ(provider.seenChunks().size(), 2u);
    EXPECT_EQ(provider.seenChunks()[0].content, "alpha");
    EXPECT_EQ(provider.seenChunks()[1].content, "beta");

    ASSERT_EQ(server.requestCount(), 1u);
    const auto body = json::parse(server.lastRequest().body);
    ASSERT_EQ(body["points"].size(), 2u);
    EXPECT_EQ(body["points"][0]["id"], "id-1");
    // Deterministic fake: first vector is [1, 1.1, 1.2, 1.3]
    EXPECT_FLOAT_EQ(body["points"][0]["vector"][0].get<float>(), 1.0f);
    EXPECT_FLOAT_EQ(body["points"][0]["vector"][1].get<float>(), 1.1f);
    EXPECT_EQ(body["points"][1]["id"], "id-2");
    EXPECT_FLOAT_EQ(body["points"][1]["vector"][0].get<float>(), 2.0f);
}

TEST(QdrantStoreUpsertTest, ProviderCountMismatchReturnsError) {
    FakeQdrantServer server;
    QdrantStore store(makeConfig(server.port()));
    BadCountEmbeddingProvider provider(4);
    std::vector<kb::chunking::Chunk> chunks = {makeChunk("id-1", "alpha")};

    const Status st = store.upsert(chunks, provider);

    EXPECT_FALSE(st.ok);
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(QdrantStoreSearchTest, SearchesAndMapsHitsBackToChunks) {
    FakeQdrantServer server;
    server.enqueueJson(200, json{
        {"status", "ok"},
        {"result", json::array({
            json{
                {"id", "11111111-1111-1111-1111-111111111111"},
                {"score", 0.98},
                {"payload", json{
                    {"content", "int add(int a, int b) { return a + b; }"},
                    {"start_line", 10},
                    {"end_line", 12},
                    {"parent_id", "parent-0000-0000-0000-000000000000"},
                    {"metadata", json{
                        {"source", "src/math.cpp"},
                        {"document_type", "code"},
                        {"element_type", "function_definition"},
                        {"name", "add"},
                        {"language", "cpp"},
                        {"hierarchy", json::array({"math", "add"})}
                    }}
                }}
            }
        })},
        {"time", 0.01}
    });

    QdrantStore store(makeConfig(server.port()));
    SearchRequest request;
    request.query = {0.1f, 0.2f, 0.3f, 0.4f};
    request.limit = 5;

    std::vector<SearchHit> hits;
    const Status st = store.search(request, &hits);

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/collections/chunks/points/search");

    const auto body = json::parse(req.body);
    ASSERT_EQ(body["vector"].size(), 4u);
    EXPECT_FLOAT_EQ(body["vector"][0].get<float>(), 0.1f);
    EXPECT_EQ(body["limit"], 5);
    EXPECT_TRUE(body.value("with_payload", false));

    ASSERT_EQ(hits.size(), 1u);
    EXPECT_EQ(hits[0].id, "11111111-1111-1111-1111-111111111111");
    EXPECT_FLOAT_EQ(hits[0].score, 0.98f);
    EXPECT_EQ(hits[0].chunk.id, "11111111-1111-1111-1111-111111111111");
    EXPECT_EQ(hits[0].chunk.content, "int add(int a, int b) { return a + b; }");
    EXPECT_EQ(hits[0].chunk.start_line, 10u);
    EXPECT_EQ(hits[0].chunk.end_line, 12u);
    EXPECT_EQ(hits[0].chunk.parent_id, "parent-0000-0000-0000-000000000000");
    EXPECT_EQ(hits[0].chunk.metadata.source, "src/math.cpp");
    EXPECT_EQ(hits[0].chunk.metadata.document_type, "code");
    EXPECT_EQ(hits[0].chunk.metadata.element_type, "function_definition");
    EXPECT_EQ(hits[0].chunk.metadata.name, "add");
    EXPECT_EQ(hits[0].chunk.metadata.language, "cpp");
    ASSERT_EQ(hits[0].chunk.metadata.hierarchy.size(), 2u);
    EXPECT_EQ(hits[0].chunk.metadata.hierarchy[0], "math");
    EXPECT_EQ(hits[0].chunk.metadata.hierarchy[1], "add");
}

TEST(QdrantStoreSearchTest, AppliesSourceFilterWhenSet) {
    FakeQdrantServer server;
    server.enqueueJson(200, json{{"status", "ok"}, {"result", json::array()}, {"time", 0.01}});

    QdrantStore store(makeConfig(server.port()));
    SearchRequest request;
    request.query = {0.1f, 0.2f, 0.3f, 0.4f};
    request.limit = 3;
    request.source_filter = "docs/a.txt";

    std::vector<SearchHit> hits;
    const Status st = store.search(request, &hits);

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto body = json::parse(server.lastRequest().body);
    ASSERT_TRUE(body.contains("filter"));
    ASSERT_TRUE(body["filter"].contains("must"));
    ASSERT_EQ(body["filter"]["must"].size(), 1u);
    const auto& cond = body["filter"]["must"][0];
    EXPECT_EQ(cond["key"], "metadata.source");
    EXPECT_EQ(cond["match"]["value"], "docs/a.txt");
    EXPECT_TRUE(hits.empty());
}

TEST(QdrantStoreSearchTest, OmitsFilterWhenSourceFilterEmpty) {
    FakeQdrantServer server;
    server.enqueueJson(200, json{{"status", "ok"}, {"result", json::array()}, {"time", 0.01}});

    QdrantStore store(makeConfig(server.port()));
    SearchRequest request;
    request.query = {0.1f, 0.2f, 0.3f, 0.4f};
    request.limit = 3;

    std::vector<SearchHit> hits;
    const Status st = store.search(request, &hits);

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto body = json::parse(server.lastRequest().body);
    EXPECT_FALSE(body.contains("filter"));
}

TEST(QdrantStoreSearchTest, SurfacesServerError) {
    FakeQdrantServer server;
    server.enqueueJson(500, json{{"status", "error"}, {"status_error", "search failed"}});

    QdrantStore store(makeConfig(server.port()));
    SearchRequest request;
    request.query = {0.1f, 0.2f, 0.3f, 0.4f};
    request.limit = 1;

    std::vector<SearchHit> hits;
    const Status st = store.search(request, &hits);

    EXPECT_FALSE(st.ok);
    EXPECT_NE(st.message.find("search failed"), std::string::npos);
}

TEST(QdrantStoreDeleteTest, DeleteByIdsSendsPointIds) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(json{{"status", "completed"}}));

    QdrantStore store(makeConfig(server.port()));
    DeleteResult result;
    const Status st = store.deleteByIds({"id-1", "id-2"}, &result);

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/collections/chunks/points/delete?wait=true");

    const auto body = json::parse(req.body);
    ASSERT_TRUE(body.contains("points"));
    ASSERT_EQ(body["points"].size(), 2u);
    EXPECT_EQ(body["points"][0], "id-1");
    EXPECT_EQ(body["points"][1], "id-2");
}

TEST(QdrantStoreDeleteTest, DeleteByIdsEmptyIsNoop) {
    FakeQdrantServer server;
    QdrantStore store(makeConfig(server.port()));

    DeleteResult result;
    const Status st = store.deleteByIds({}, &result);

    EXPECT_TRUE(st.ok) << st.message;
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(QdrantStoreDeleteTest, DeleteBySourceSendsSourceFilter) {
    FakeQdrantServer server;
    server.enqueueJson(200, okResult(json{{"status", "completed"}}));

    QdrantStore store(makeConfig(server.port()));
    DeleteResult result;
    const Status st = store.deleteBySource("docs/a.txt", &result);

    EXPECT_TRUE(st.ok) << st.message;
    ASSERT_EQ(server.requestCount(), 1u);
    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/collections/chunks/points/delete?wait=true");

    const auto body = json::parse(req.body);
    ASSERT_TRUE(body.contains("filter"));
    ASSERT_TRUE(body["filter"].contains("must"));
    ASSERT_EQ(body["filter"]["must"].size(), 1u);
    const auto& cond = body["filter"]["must"][0];
    EXPECT_EQ(cond["key"], "metadata.source");
    EXPECT_EQ(cond["match"]["value"], "docs/a.txt");
}

TEST(QdrantStoreDeleteTest, DeleteBySourceSurfacesError) {
    FakeQdrantServer server;
    server.enqueueJson(500, json{{"status", "error"}, {"status_error", "delete failed"}});

    QdrantStore store(makeConfig(server.port()));
    const Status st = store.deleteBySource("docs/a.txt");

    EXPECT_FALSE(st.ok);
    EXPECT_NE(st.message.find("delete failed"), std::string::npos);
}

} // namespace kb::vector_store
