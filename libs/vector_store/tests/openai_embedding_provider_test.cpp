#include <gtest/gtest.h>

#include <httplib.h>
#include <nlohmann/json.hpp>

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "kb/chunking/chunk.hpp"
#include "kb/vector_store/openai_embedding_provider.hpp"

namespace kb::vector_store {
namespace {

using json = nlohmann::json;

struct CapturedEmbeddingRequest {
    std::string method;
    std::string path;
    std::string body;
    std::string authorization;
};

class FakeOpenAiServer {
public:
    FakeOpenAiServer() {
        server_.Post(R"(.*)", [this](const httplib::Request& req, httplib::Response& res) {
            CapturedEmbeddingRequest captured;
            captured.method = "POST";
            captured.path = req.target;
            captured.body = req.body;
            if (req.has_header("Authorization")) {
                captured.authorization = req.get_header_value("Authorization");
            }
            requests_.push_back(std::move(captured));

            if (next_response_ < responses_.size()) {
                const auto& spec = responses_[next_response_++];
                res.status = spec.status;
                res.set_content(spec.body, spec.content_type);
                return;
            }

            res.status = 200;
            res.set_content(R"({"object":"list","data":[],"model":"fake"})", "application/json");
        });

        port_ = server_.bind_to_any_port("127.0.0.1");
        thread_ = std::thread([this]() { server_.listen_after_bind(); });
        for (int i = 0; i < 50 && !server_.is_running(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }

    ~FakeOpenAiServer() {
        server_.stop();
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    FakeOpenAiServer(const FakeOpenAiServer&) = delete;
    FakeOpenAiServer& operator=(const FakeOpenAiServer&) = delete;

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

    const CapturedEmbeddingRequest& request(std::size_t index) const {
        return requests_.at(index);
    }

    const CapturedEmbeddingRequest& lastRequest() const { return requests_.back(); }

private:
    struct ResponseSpec {
        int status = 200;
        std::string body = "{}";
        std::string content_type = "application/json";
    };

    httplib::Server server_;
    int port_ = 0;
    std::thread thread_;
    std::vector<ResponseSpec> responses_;
    std::size_t next_response_ = 0;
    std::vector<CapturedEmbeddingRequest> requests_;
};

kb::chunking::Chunk makeChunk(const std::string& id, const std::string& content,
                              const std::string& source) {
    kb::chunking::Chunk chunk;
    chunk.id = id;
    chunk.content = content;
    chunk.start_line = 1;
    chunk.end_line = 2;
    chunk.metadata.source = source;
    chunk.metadata.document_type = "text";
    chunk.metadata.element_type = "text_window";
    chunk.metadata.name = "";
    chunk.metadata.language = "";
    chunk.metadata.hierarchy = {"doc", id};
    chunk.parent_id = "parent-id";
    return chunk;
}

OpenAiEmbeddingProviderConfig makeConfig(int port) {
    OpenAiEmbeddingProviderConfig config;
    config.base_url = "http://127.0.0.1:" + std::to_string(port);
    config.dimensions = 4;
    return config;
}

json okEmbeddingResponse(const json& data) {
    return json{
        {"object", "list"},
        {"model", "fake-model"},
        {"data", data},
        {"usage", json{{"prompt_tokens", 2}, {"total_tokens", 2}}},
    };
}

json embeddingItem(int index, const std::vector<float>& values) {
    return json{{"index", index}, {"object", "embedding"}, {"embedding", values}};
}

} // namespace

TEST(OpenAiEmbeddingProviderTest, DimensionsReturnsConfiguredDimension) {
    OpenAiEmbeddingProvider provider(makeConfig(1234));
    EXPECT_EQ(provider.dimensions(), 4u);
}

TEST(OpenAiEmbeddingProviderTest, SendsChunkContentsAndMapsResponsesByIndex) {
    FakeOpenAiServer server;
    // Return index 1 first on purpose: mapping must use response index, not array position.
    server.enqueueJson(200, okEmbeddingResponse(json::array({
        embeddingItem(1, {1.0f, 1.1f, 1.2f, 1.3f}),
        embeddingItem(0, {0.0f, 0.1f, 0.2f, 0.3f}),
    })));

    OpenAiEmbeddingProvider provider(makeConfig(server.port()));
    std::vector<kb::chunking::Chunk> chunks = {
        makeChunk("id-1", "alpha", "docs/a.txt"),
        makeChunk("id-2", "beta", "docs/b.txt"),
    };

    const std::vector<EmbeddedChunk> out = provider.embed(chunks);

    ASSERT_EQ(server.requestCount(), 1u);
    const auto& req = server.lastRequest();
    EXPECT_EQ(req.method, "POST");
    EXPECT_EQ(req.path, "/v1/embeddings");
    EXPECT_TRUE(req.authorization.empty());

    const auto body = json::parse(req.body);
    EXPECT_FALSE(body.contains("model"));
    ASSERT_EQ(body["input"].size(), 2u);
    EXPECT_EQ(body["input"][0], "alpha");
    EXPECT_EQ(body["input"][1], "beta");

    ASSERT_EQ(out.size(), 2u);
    EXPECT_EQ(out[0].chunk.id, "id-1");
    EXPECT_EQ(out[0].chunk.content, "alpha");
    EXPECT_EQ(out[0].chunk.metadata.source, "docs/a.txt");
    ASSERT_EQ(out[0].vector.size(), 4u);
    EXPECT_FLOAT_EQ(out[0].vector[0], 0.0f);
    EXPECT_FLOAT_EQ(out[0].vector[3], 0.3f);

    EXPECT_EQ(out[1].chunk.id, "id-2");
    EXPECT_EQ(out[1].chunk.content, "beta");
    ASSERT_EQ(out[1].vector.size(), 4u);
    EXPECT_FLOAT_EQ(out[1].vector[0], 1.0f);
    EXPECT_FLOAT_EQ(out[1].vector[3], 1.3f);
}

TEST(OpenAiEmbeddingProviderTest, IncludesModelAndApiKeyWhenConfigured) {
    FakeOpenAiServer server;
    server.enqueueJson(200, okEmbeddingResponse(json::array({
        embeddingItem(0, {0.0f, 0.1f, 0.2f, 0.3f}),
    })));

    auto config = makeConfig(server.port());
    config.model = "Qwen/Qwen3-Embedding-0.6B-GGUF:Q8_0";
    config.api_key = "secret";
    OpenAiEmbeddingProvider provider(config);

    const std::vector<EmbeddedChunk> out =
        provider.embed({makeChunk("id-1", "alpha", "docs/a.txt")});

    ASSERT_EQ(out.size(), 1u);
    ASSERT_EQ(server.requestCount(), 1u);
    const auto body = json::parse(server.lastRequest().body);
    EXPECT_EQ(body["model"], "Qwen/Qwen3-Embedding-0.6B-GGUF:Q8_0");
    EXPECT_EQ(server.lastRequest().authorization, "Bearer secret");
}

TEST(OpenAiEmbeddingProviderTest, EmptyInputDoesNotSendRequest) {
    FakeOpenAiServer server;
    OpenAiEmbeddingProvider provider(makeConfig(server.port()));

    const std::vector<EmbeddedChunk> out = provider.embed({});

    EXPECT_TRUE(out.empty());
    EXPECT_EQ(server.requestCount(), 0u);
}

TEST(OpenAiEmbeddingProviderTest, RejectsEmbeddingDimensionMismatch) {
    FakeOpenAiServer server;
    server.enqueueJson(200, okEmbeddingResponse(json::array({
        embeddingItem(0, {0.0f, 0.1f, 0.2f}), // dims=3, expected 4
    })));

    OpenAiEmbeddingProvider provider(makeConfig(server.port()));

    EXPECT_THROW(provider.embed({makeChunk("id-1", "alpha", "docs/a.txt")}),
                 std::runtime_error);
}

TEST(OpenAiEmbeddingProviderTest, RejectsMissingEmbeddingIndex) {
    FakeOpenAiServer server;
    server.enqueueJson(200, okEmbeddingResponse(json::array({
        json{{"embedding", {0.0f, 0.1f, 0.2f, 0.3f}}},
    })));

    OpenAiEmbeddingProvider provider(makeConfig(server.port()));

    EXPECT_THROW(provider.embed({makeChunk("id-1", "alpha", "docs/a.txt")}),
                 std::runtime_error);
}

TEST(OpenAiEmbeddingProviderTest, ThrowsOnHttpError) {
    FakeOpenAiServer server;
    server.enqueueJson(500, json{{"error", json{{"message", "bad embed"}}}});

    OpenAiEmbeddingProvider provider(makeConfig(server.port()));

    try {
        provider.embed({makeChunk("id-1", "alpha", "docs/a.txt")});
        FAIL() << "expected runtime_error";
    } catch (const std::runtime_error& e) {
        EXPECT_NE(std::string(e.what()).find("bad embed"), std::string::npos);
    }
}

TEST(OpenAiEmbeddingProviderTest, ThrowsOnMalformedResponse) {
    FakeOpenAiServer server;
    server.enqueueJson(200, json{{"object", "list"}});

    OpenAiEmbeddingProvider provider(makeConfig(server.port()));

    EXPECT_THROW(provider.embed({makeChunk("id-1", "alpha", "docs/a.txt")}),
                 std::runtime_error);
}

} // namespace kb::vector_store
