#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <sys/wait.h>

#include "kb/chunking/code_chunker.hpp"
#include "kb/chunking/text_chunker.hpp"
#include "kb/vector_store/openai_embedding_provider.hpp"
#include "kb/vector_store/qdrant_store.hpp"

namespace fs = std::filesystem;
using json = nlohmann::json;
using namespace std::chrono_literals;

namespace {

std::string envOr(const char* name, const std::string& fallback) {
    const char* v = std::getenv(name);
    if (!v || std::string(v).empty()) return fallback;
    return std::string(v);
}

int envIntOr(const char* name, int fallback) {
    const char* v = std::getenv(name);
    if (!v || std::string(v).empty()) return fallback;
    try { return std::stoi(std::string(v)); } catch (...) { return fallback; }
}

std::string shellQuote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out += c;
    }
    out += "'";
    return out;
}

struct CommandResult {
    int exit_code = -1;
    std::string output;
};

CommandResult runCommand(const std::string& cmd) {
    CommandResult r;
    std::string full = cmd + " 2>&1";
    FILE* pipe = ::popen(full.c_str(), "r");
    if (!pipe) {
        r.output = "popen failed";
        r.exit_code = 127;
        return r;
    }
    std::array<char, 4096> buf{};
    while (std::fgets(buf.data(), static_cast<int>(buf.size()), pipe) != nullptr) {
        r.output += buf.data();
    }
    const int status = ::pclose(pipe);
    if (status == -1) {
        r.exit_code = -1;
    } else {
        r.exit_code = WEXITSTATUS(status);
    }
    return r;
}

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("failed to read file: " + path.string());
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void writeFile(const fs::path& path, const std::string& content) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) throw std::runtime_error("failed to write file: " + path.string());
    out << content;
}

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

struct EvalHit {
    std::size_t rank = 0;
    float score = 0.0f;
    std::string source;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    std::string name;
    std::string language;
    std::string element_type;
    std::string content;
};

struct EvalCase {
    std::string name;
    std::string query;
    std::string source_filter;
    std::size_t limit = 0;
    std::string expected;
    std::vector<EvalHit> hits;
};

class EvalReport {
public:
    explicit EvalReport(fs::path path) : path_(std::move(path)) {
        std::error_code ec;
        fs::create_directories(path_.parent_path(), ec);
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        out << "# RAG integration eval report\n\n";
        out << "This file is produced by kb_integration_tests.\n";
        out << "An AI agent can read the QUERY / EXPECTED / HITS sections below and rate relevance and ranking quality.\n\n";
    }

    void add(const EvalCase& c) {
        cases_.push_back(c);
        std::ostringstream oss;
        oss << "=== RAG_EVAL case=" << c.name << " ===\n";
        oss << "QUERY: " << c.query << "\n";
        oss << "FILTERS: source_filter=" << (c.source_filter.empty() ? "(none)" : c.source_filter)
            << " limit=" << c.limit << "\n";
        oss << "EXPECTED: " << c.expected << "\n";
        oss << "HITS (" << c.hits.size() << "):\n";
        for (const auto& h : c.hits) {
            oss << "[" << h.rank << "] score=" << h.score
                << " source=" << h.source << ":" << h.start_line << "-" << h.end_line;
            if (!h.name.empty()) oss << " name=" << h.name;
            if (!h.language.empty()) oss << " lang=" << h.language;
            if (!h.element_type.empty()) oss << " kind=" << h.element_type;
            oss << "\ncontent:\n" << h.content << "\n---\n";
        }
        oss << "=== END_RAG_EVAL ===\n\n";

        const std::string block = oss.str();
        std::cout << block << std::flush;

        std::ofstream out(path_, std::ios::binary | std::ios::app);
        out << block;
    }

    const fs::path& path() const { return path_; }

private:
    fs::path path_;
    std::vector<EvalCase> cases_;
};

class RagIntegrationTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        compose_file_ = fs::path(KB_IT_COMPOSE_FILE);
        report_ = std::make_unique<EvalReport>(fs::path(KB_IT_REPORT_FILE));
        docker_cmd_ = envOr("KB_IT_DOCKER_CMD", "docker");

        const auto docker = runCommand(docker_cmd_ + " --version");
        if (docker.exit_code != 0) {
            GTEST_SKIP() << "docker not available: " << docker.output;
        }
        const auto compose = runCommand(docker_cmd_ + " compose version");
        if (compose.exit_code != 0) {
            GTEST_SKIP() << "docker compose not available: " << compose.output;
        }
        const auto info = runCommand(docker_cmd_ + " info");
        if (info.exit_code != 0) {
            GTEST_SKIP() << "docker daemon is not accessible (add your user to the docker group "
                            "or run the test with an authorized docker command):\n" << info.output;
        }

        const std::string upCmd =
            docker_cmd_ + " compose -f " + shellQuote(compose_file_.string()) +
            " up -d --wait --remove-orphans";
        std::cout << "[integration] starting services: " << upCmd << std::endl;
        const auto up = runCommand(upCmd);
        std::cout << up.output << std::endl;
        if (up.exit_code != 0) {
            runCommand(docker_cmd_ + " compose -f " + shellQuote(compose_file_.string()) + " logs --no-color");
            FAIL() << "docker compose up failed (exit " << up.exit_code << ")\n" << up.output;
        }
        services_up_ = true;

        // Discover embedding dimension from the real model.
        embedder_ = makeEmbedder();
        const auto probe = embedder_->embedTexts({"dimension probe"});
        ASSERT_EQ(probe.size(), 1u) << "embedding probe returned wrong count";
        ASSERT_FALSE(probe.front().empty()) << "embedding probe returned empty vector";
        vector_size_ = probe.front().size();
        std::cout << "[integration] embedding dimension: " << vector_size_ << std::endl;

        // Clean up test collections from prior runs (best effort).
        cleanupCollection("kb_it_library");
        cleanupCollection("kb_it_cli");
    }

    static void TearDownTestSuite() {
        embedder_.reset();
        if (services_up_) {
            std::cout << "[integration] tearing down services" << std::endl;
            const auto down = runCommand(
                docker_cmd_ + " compose -f " + shellQuote(compose_file_.string()) + " down -v --remove-orphans");
            std::cout << down.output << std::endl;
            services_up_ = false;
        }
        if (report_) {
            std::cout << "[integration] RAG eval report: " << report_->path() << std::endl;
        }
    }

    static std::unique_ptr<kb::vector_store::OpenAiEmbeddingProvider> makeEmbedder() {
        kb::vector_store::OpenAiEmbeddingProviderConfig cfg;
        cfg.base_url = "http://127.0.0.1:" + std::to_string(embedPort());
        cfg.dimensions = 0; // accept model's native dimension
        return std::make_unique<kb::vector_store::OpenAiEmbeddingProvider>(cfg);
    }

    static kb::vector_store::VectorStoreConfig qdrantConfig(const std::string& collection) {
        kb::vector_store::VectorStoreConfig cfg;
        cfg.host = "127.0.0.1";
        cfg.port = qdrantPort();
        cfg.collection = collection;
        cfg.vector_size = vector_size_;
        cfg.distance = kb::vector_store::Distance::Cosine;
        return cfg;
    }

    static int qdrantPort() { return envIntOr("KB_IT_QDRANT_PORT", 16333); }
    static int embedPort() { return envIntOr("KB_IT_EMBED_PORT", 18080); }
    static const std::string& embedUrl() {
        static const std::string url = "http://127.0.0.1:" + std::to_string(embedPort());
        return url;
    }

    static void cleanupCollection(const std::string& name) {
        // Best-effort delete via Qdrant REST.
        runCommand("curl -s -X DELETE " + shellQuote("http://127.0.0.1:" + std::to_string(qdrantPort()) + "/collections/" + name) + " >/dev/null");
    }

    static EvalHit hitFromSearch(const kb::vector_store::SearchHit& h, std::size_t rank) {
        EvalHit e;
        e.rank = rank;
        e.score = h.score;
        e.source = h.chunk.metadata.source;
        e.start_line = h.chunk.start_line;
        e.end_line = h.chunk.end_line;
        e.name = h.chunk.metadata.name;
        e.language = h.chunk.metadata.language;
        e.element_type = h.chunk.metadata.element_type;
        e.content = h.chunk.content;
        return e;
    }

    static void recordEval(const std::string& name,
                           const std::string& query,
                           const std::string& expected,
                           const std::string& source_filter,
                           std::size_t limit,
                           const std::vector<kb::vector_store::SearchHit>& hits) {
        EvalCase c;
        c.name = name;
        c.query = query;
        c.expected = expected;
        c.source_filter = source_filter;
        c.limit = limit;
        for (std::size_t i = 0; i < hits.size(); ++i) {
            c.hits.push_back(hitFromSearch(hits[i], i + 1));
        }
        report_->add(c);
    }

    static bool containsCaseInsensitive(const std::string& haystack, const std::string& needle) {
        const std::string h = toLower(haystack);
        const std::string n = toLower(needle);
        return h.find(n) != std::string::npos;
    }

    static fs::path makeTempDir(const std::string& name) {
        const auto base = fs::path("/tmp/opencode/kb_integration");
        std::error_code ec;
        fs::create_directories(base, ec);
        const auto dir = base / name;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        return dir;
    }

    static inline fs::path compose_file_;
    static inline std::string docker_cmd_ = "docker";
    static inline std::unique_ptr<EvalReport> report_;
    static inline std::unique_ptr<kb::vector_store::OpenAiEmbeddingProvider> embedder_;
    static inline bool services_up_ = false;
    static inline std::size_t vector_size_ = 0;
};

TEST_F(RagIntegrationTest, ChunkEmbedStoreQuery_EndToEnd) {
    ASSERT_TRUE(embedder_ != nullptr);
    ASSERT_GT(vector_size_, 0u);

    const fs::path tmp = makeTempDir("library");
    const fs::path cppPath = tmp / "math.cpp";
    const fs::path txtPath = tmp / "notes.txt";

    writeFile(cppPath, R"(#include <string>

/// Adds two integers.
int add(int a, int b) {
    return a + b;
}

/// Multiplies two integers.
int multiply(int a, int b) {
    return a * b;
}
)");

    writeFile(txtPath, R"(RAG pipeline notes

The knowledge base indexes project files by chunking source code and text.
Chunks are embedded with an embedding model and stored in Qdrant.
To answer a question, we embed the query and retrieve the most similar chunks.
Retrieved chunks should include source path and line ranges for citations.
)");

    const std::string cppSource = cppPath.string();
    const std::string txtSource = txtPath.string();
    const std::string cppContent = readFile(cppPath);
    const std::string txtContent = readFile(txtPath);

    kb::chunking::CodeChunker codeChunker(kb::chunking::CodeChunker::Config{});
    ASSERT_TRUE(codeChunker.canParse(cppContent, cppSource));
    auto cppChunks = codeChunker.chunk(cppContent, cppSource);
    ASSERT_FALSE(cppChunks.empty()) << "CodeChunker produced no chunks";

    kb::chunking::TextChunker textChunker(kb::chunking::TextChunker::Config{200, 40});
    auto txtChunks = textChunker.chunk(txtContent, txtSource);
    ASSERT_FALSE(txtChunks.empty()) << "TextChunker produced no chunks";

    std::vector<kb::chunking::Chunk> all;
    all.insert(all.end(), cppChunks.begin(), cppChunks.end());
    all.insert(all.end(), txtChunks.begin(), txtChunks.end());

    // Sanity: chunks have metadata/lines/ids.
    for (const auto& c : all) {
        EXPECT_FALSE(c.id.empty());
        EXPECT_FALSE(c.content.empty());
        EXPECT_GT(c.end_line, 0u);
        EXPECT_FALSE(c.metadata.source.empty());
        EXPECT_FALSE(c.metadata.document_type.empty());
    }

    // Embed via real embedding model (OpenAI-compatible /v1/embeddings).
    const auto embedded = embedder_->embed(all);
    ASSERT_EQ(embedded.size(), all.size());
    for (const auto& e : embedded) {
        ASSERT_EQ(e.vector.size(), vector_size_) << "embedding dimension mismatch for chunk " << e.chunk.id;
        bool anyNonZero = false;
        for (float v : e.vector) { if (v != 0.0f) { anyNonZero = true; break; } }
        EXPECT_TRUE(anyNonZero) << "embedding vector is all zeros";
    }

    // Store in real Qdrant.
    const std::string collection = "kb_it_library";
    cleanupCollection(collection);
    kb::vector_store::QdrantStore store(qdrantConfig(collection));
    auto st = store.ensureCollection();
    ASSERT_TRUE(st.ok) << st.message;
    kb::vector_store::UpsertResult up;
    st = store.upsert(embedded, &up);
    ASSERT_TRUE(st.ok) << st.message;
    EXPECT_EQ(up.upserted, embedded.size());

    // Give Qdrant a moment for indexing/visibility (wait=true was used, but be safe).
    std::this_thread::sleep_for(200ms);

    // Query 1: code question.
    {
        const std::string query = "function that multiplies two integers";
        const auto qvec = embedder_->embedTexts({query});
        ASSERT_EQ(qvec.size(), 1u);
        kb::vector_store::SearchRequest req;
        req.query = qvec.front();
        req.limit = 5;
        std::vector<kb::vector_store::SearchHit> hits;
        st = store.search(req, &hits);
        ASSERT_TRUE(st.ok) << st.message;

        recordEval("library_code_multiply", query,
                   "top hits should include math.cpp multiply function chunk", "", req.limit, hits);

        ASSERT_FALSE(hits.empty());
        bool foundMultiply = false;
        for (const auto& h : hits) {
            EXPECT_FALSE(h.chunk.metadata.source.empty());
            EXPECT_FALSE(h.chunk.content.empty());
            if (h.chunk.metadata.source == cppSource &&
                containsCaseInsensitive(h.chunk.content, "multiply")) {
                foundMultiply = true;
            }
        }
        EXPECT_TRUE(foundMultiply) << "expected a hit from math.cpp containing multiply";
    }

    // Query 2: notes question, restricted by source filter.
    {
        const std::string query = "how are chunks stored for retrieval citations";
        const auto qvec = embedder_->embedTexts({query});
        ASSERT_EQ(qvec.size(), 1u);
        kb::vector_store::SearchRequest req;
        req.query = qvec.front();
        req.limit = 3;
        req.source_filter = txtSource;
        std::vector<kb::vector_store::SearchHit> hits;
        st = store.search(req, &hits);
        ASSERT_TRUE(st.ok) << st.message;

        recordEval("library_notes_filtered", query,
                   "all hits should come from notes.txt and mention indexing/retrieval/citations", txtSource, req.limit, hits);

        ASSERT_FALSE(hits.empty());
        for (const auto& h : hits) {
            EXPECT_EQ(h.chunk.metadata.source, txtSource);
            EXPECT_FALSE(h.chunk.content.empty());
        }
        bool relevant = false;
        for (const auto& h : hits) {
            if (containsCaseInsensitive(h.chunk.content, "qdrant") ||
                containsCaseInsensitive(h.chunk.content, "citations") ||
                containsCaseInsensitive(h.chunk.content, "chunks")) {
                relevant = true;
            }
        }
        EXPECT_TRUE(relevant) << "expected filtered hits to contain relevant notes content";
    }
}

TEST_F(RagIntegrationTest, CliIndexDirAndSearch_EndToEnd) {
    ASSERT_GT(vector_size_, 0u);
    const fs::path tmp = makeTempDir("cli");
    const fs::path src = tmp / "src";
    const fs::path docs = tmp / "docs";
    std::error_code ec;
    fs::create_directories(src, ec);
    fs::create_directories(docs, ec);

    const std::string cppSource = (src / "service.cpp").string();
    const std::string txtSource = (docs / "guide.txt").string();

    writeFile(src / "service.cpp", R"(#include <string>
#include <vector>

std::string greet_user(const std::string& name) {
    return "Hello, " + name;
}

int compute_checksum(const std::vector<int>& values) {
    int sum = 0;
    for (int v : values) sum += v;
    return sum;
}
)");

    writeFile(docs / "guide.txt", R"(Service guide

The greeting service returns a friendly hello message for a user name.
The checksum function sums integer values for a simple integrity check.
This guide exists to test retrieval and citations.
)");

    const std::string collection = "kb_it_cli";
    cleanupCollection(collection);

    const std::string cli = std::string(KB_IT_CLI_BIN);
    ASSERT_TRUE(fs::exists(cli)) << "kb_cli binary not found at " << cli;

    const std::string indexCmd =
        shellQuote(cli) + " index-dir"
        " --dir " + shellQuote(tmp.string()) +
        " --qdrant-host 127.0.0.1"
        " --qdrant-port " + std::to_string(qdrantPort()) +
        " --collection " + collection +
        " --vector-size " + std::to_string(vector_size_) +
        " --embed-url " + shellQuote(embedUrl()) +
        " --chunk-window 120 --chunk-overlap 20 --code-max-chars 500";

    std::cout << "[integration] running: " << indexCmd << std::endl;
    const auto indexRes = runCommand(indexCmd);
    std::cout << indexRes.output << std::endl;
    ASSERT_EQ(indexRes.exit_code, 0) << "kb_cli index-dir failed:\n" << indexRes.output;
    EXPECT_NE(indexRes.output.find("indexed="), std::string::npos);
    EXPECT_NE(indexRes.output.find("errors=0"), std::string::npos);

    // Search via CLI and capture JSON so an agent can rate it and we can assert on it.
    const std::string query = "which function computes a checksum by summing integers";
    const std::string searchCmd =
        shellQuote(cli) + " search"
        " --query " + shellQuote(query) +
        " --qdrant-host 127.0.0.1"
        " --qdrant-port " + std::to_string(qdrantPort()) +
        " --collection " + collection +
        " --vector-size " + std::to_string(vector_size_) +
        " --embed-url " + shellQuote(embedUrl()) +
        " --limit 5 --format json";

    std::cout << "[integration] running: " << searchCmd << std::endl;
    const auto searchRes = runCommand(searchCmd);
    std::cout << searchRes.output << std::endl;
    ASSERT_EQ(searchRes.exit_code, 0) << "kb_cli search failed:\n" << searchRes.output;

    // Parse JSON results for assertions + report.
    json parsed;
    ASSERT_NO_THROW(parsed = json::parse(searchRes.output)) << "search output was not valid JSON:\n" << searchRes.output;
    ASSERT_TRUE(parsed.is_array());

    std::vector<kb::vector_store::SearchHit> hits;
    for (const auto& item : parsed) {
        kb::vector_store::SearchHit h;
        h.id = item.value("id", "");
        h.score = item.value("score", 0.0f);
        h.chunk.id = h.id;
        h.chunk.content = item.value("content", "");
        h.chunk.start_line = item.value("start_line", std::size_t{0});
        h.chunk.end_line = item.value("end_line", std::size_t{0});
        h.chunk.metadata.source = item.value("source", "");
        h.chunk.metadata.document_type = item.value("document_type", "");
        h.chunk.metadata.element_type = item.value("element_type", "");
        h.chunk.metadata.name = item.value("name", "");
        h.chunk.metadata.language = item.value("language", "");
        if (item.contains("hierarchy") && item["hierarchy"].is_array()) {
            for (const auto& hv : item["hierarchy"]) if (hv.is_string()) h.chunk.metadata.hierarchy.push_back(hv.get<std::string>());
        }
        hits.push_back(std::move(h));
    }

    recordEval("cli_checksum_query", query,
               "top hits should include service.cpp compute_checksum (or checksum-related code) with file/line citation",
               "", 5, hits);

    ASSERT_FALSE(hits.empty()) << "no hits returned by kb_cli search";
    bool foundChecksum = false;
    for (const auto& h : hits) {
        EXPECT_FALSE(h.chunk.metadata.source.empty());
        EXPECT_FALSE(h.chunk.content.empty());
        if (containsCaseInsensitive(h.chunk.metadata.source, "service.cpp") &&
            (containsCaseInsensitive(h.chunk.content, "checksum") || containsCaseInsensitive(h.chunk.metadata.name, "checksum"))) {
            foundChecksum = true;
        }
    }
    EXPECT_TRUE(foundChecksum) << "expected a hit from service.cpp containing checksum";

    // Also exercise context format (prompt-ready) and print it for agent rating.
    const std::string contextCmd =
        shellQuote(cli) + " search"
        " --query " + shellQuote("how does the greeting service say hello to a user") +
        " --qdrant-host 127.0.0.1"
        " --qdrant-port " + std::to_string(qdrantPort()) +
        " --collection " + collection +
        " --vector-size " + std::to_string(vector_size_) +
        " --embed-url " + shellQuote(embedUrl()) +
        " --limit 3 --format context --source-filter " + shellQuote(cppSource);
    std::cout << "[integration] running: " << contextCmd << std::endl;
    const auto contextRes = runCommand(contextCmd);
    std::cout << "[integration] context output:\n" << contextRes.output << std::endl;
    ASSERT_EQ(contextRes.exit_code, 0) << "kb_cli context search failed:\n" << contextRes.output;
    EXPECT_NE(contextRes.output.find("service.cpp"), std::string::npos);
    EXPECT_NE(contextRes.output.find("[Context 1]"), std::string::npos);

    // Record the context case in the report too (parse is not JSON; store as a single synthetic hit).
    EvalCase ctx;
    ctx.name = "cli_greeting_context";
    ctx.query = "how does the greeting service say hello to a user";
    ctx.source_filter = cppSource;
    ctx.limit = 3;
    ctx.expected = "context output should cite service.cpp and include greet_user / hello content";
    EvalHit h;
    h.rank = 1;
    h.source = cppSource;
    h.content = contextRes.output;
    ctx.hits.push_back(h);
    report_->add(ctx);
}

} // namespace
