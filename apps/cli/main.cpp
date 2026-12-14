#include "kb/chunking/text_chunker.hpp"
#include "kb/vector_store/openai_embedding_provider.hpp"
#include "kb/vector_store/qdrant_store.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

using Args = std::map<std::string, std::string>;

void printUsage() {
    std::cout << R"(kb_cli - chunking + vector-store smoke test CLI

Commands:

  index --file <path> [options]
    Read a file, chunk it, embed the chunks, and upsert them to Qdrant.

  search --query <text> [options]
    Embed a query, search Qdrant, and print matching chunks.

Common options:
  --qdrant-host <host>       Qdrant hostname, e.g. arch-wyse.tail127b5c.ts.net
  --qdrant-port <port>       Qdrant REST port (default: 6333)
  --collection <name>        Qdrant collection name
  --vector-size <n>          Embedding dimension, e.g. 1024
  --embed-url <url>          OpenAI-compatible embedding base URL, e.g. http://host:9931
  --model <name>             Optional embedding model name
  --distance <name>          cosine, dot, or euclid (default: cosine)

Index options:
  --file <path>              Source file to chunk and index
  --source <id>              Stable source id stored in metadata (default: value of --file)
  --chunk-window <n>         TextChunker window size (default: 1000)
  --chunk-overlap <n>        TextChunker overlap size (default: 200)

Search options:
  --query <text>             Query text
  --limit <n>                Number of hits (default: 10)
  --source-filter <id>       Restrict hits to a source id
)";
}

Args parseArgs(int argc, char** argv) {
    Args args;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (!arg.starts_with("--")) {
            throw std::runtime_error("unexpected positional argument: " + arg);
        }

        const auto equals = arg.find('=');
        if (equals != std::string::npos) {
            args[arg.substr(0, equals)] = arg.substr(equals + 1);
            continue;
        }

        if (i + 1 >= argc || std::string(argv[i + 1]).starts_with("--")) {
            throw std::runtime_error("missing value for option: " + arg);
        }
        args[arg] = argv[++i];
    }
    return args;
}

std::string requireOption(const Args& args, const std::string& key) {
    const auto it = args.find(key);
    if (it == args.end() || it->second.empty()) {
        throw std::runtime_error("missing required option: " + key);
    }
    return it->second;
}

std::string optionalOption(const Args& args, const std::string& key,
                           const std::string& fallback = "") {
    const auto it = args.find(key);
    if (it == args.end()) {
        return fallback;
    }
    return it->second;
}

std::size_t parseSize(const std::string& key, const std::string& value) {
    try {
        const unsigned long long parsed = std::stoull(value);
        return static_cast<std::size_t>(parsed);
    } catch (const std::exception&) {
        throw std::runtime_error("invalid integer for " + key + ": " + value);
    }
}

int parseInt(const std::string& key, const std::string& value) {
    try {
        return std::stoi(value);
    } catch (const std::exception&) {
        throw std::runtime_error("invalid integer for " + key + ": " + value);
    }
}

std::string readFile(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("failed to open file: " + path);
    }
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

kb::vector_store::Distance parseDistance(const std::string& value) {
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (lower == "cosine") {
        return kb::vector_store::Distance::Cosine;
    }
    if (lower == "dot") {
        return kb::vector_store::Distance::Dot;
    }
    if (lower == "euclid" || lower == "euclidean") {
        return kb::vector_store::Distance::Euclid;
    }
    throw std::runtime_error("unsupported distance: " + value);
}

struct CommonOptions {
    std::string qdrant_host;
    int qdrant_port = 6333;
    std::string collection;
    std::size_t vector_size = 0;
    std::string embed_url;
    std::string embed_model;
    kb::vector_store::Distance distance = kb::vector_store::Distance::Cosine;
};

CommonOptions parseCommonOptions(const Args& args) {
    CommonOptions options;
    options.qdrant_host = requireOption(args, "--qdrant-host");
    options.qdrant_port =
        parseInt("--qdrant-port", optionalOption(args, "--qdrant-port", "6333"));
    options.collection = requireOption(args, "--collection");
    options.vector_size = parseSize("--vector-size", requireOption(args, "--vector-size"));
    options.embed_url = requireOption(args, "--embed-url");
    options.embed_model = optionalOption(args, "--model");
    options.distance =
        parseDistance(optionalOption(args, "--distance", "cosine"));
    return options;
}

kb::vector_store::VectorStoreConfig makeQdrantConfig(const CommonOptions& options) {
    kb::vector_store::VectorStoreConfig config;
    config.host = options.qdrant_host;
    config.port = options.qdrant_port;
    config.collection = options.collection;
    config.vector_size = options.vector_size;
    config.distance = options.distance;
    return config;
}

kb::vector_store::OpenAiEmbeddingProvider makeEmbedder(const CommonOptions& options) {
    kb::vector_store::OpenAiEmbeddingProviderConfig config;
    config.base_url = options.embed_url;
    config.model = options.embed_model;
    config.dimensions = options.vector_size;
    return kb::vector_store::OpenAiEmbeddingProvider(std::move(config));
}

int runIndex(const Args& args) {
    const CommonOptions common = parseCommonOptions(args);
    const std::string file = requireOption(args, "--file");
    const std::string source = optionalOption(args, "--source", file);
    const std::size_t window =
        parseSize("--chunk-window", optionalOption(args, "--chunk-window", "1000"));
    const std::size_t overlap =
        parseSize("--chunk-overlap", optionalOption(args, "--chunk-overlap", "200"));

    const std::string contents = readFile(file);

    kb::chunking::TextChunker::Config chunker_config;
    chunker_config.window_size = window;
    chunker_config.overlap = overlap;
    const kb::chunking::TextChunker chunker(chunker_config);
    const std::vector<kb::chunking::Chunk> chunks = chunker.chunk(contents, source);
    if (chunks.empty()) {
        throw std::runtime_error("chunker produced no chunks");
    }

    const auto embedder = makeEmbedder(common);
    std::vector<kb::vector_store::EmbeddedChunk> embedded = embedder.embed(chunks);
    if (embedded.size() != chunks.size()) {
        throw std::runtime_error("embedding provider returned the wrong number of chunks");
    }

    kb::vector_store::QdrantStore store(makeQdrantConfig(common));
    kb::vector_store::Status status = store.ensureCollection();
    if (!status.ok) {
        throw std::runtime_error("ensureCollection failed: " + status.message);
    }

    status = store.deleteBySource(source);
    if (!status.ok) {
        throw std::runtime_error("deleteBySource failed: " + status.message);
    }

    kb::vector_store::UpsertResult upsert_result;
    status = store.upsert(embedded, &upsert_result);
    if (!status.ok) {
        throw std::runtime_error("upsert failed: " + status.message);
    }

    std::cout << "indexed " << upsert_result.upserted << " chunks from " << source
              << " into " << common.collection << "\n";
    return 0;
}

int runSearch(const Args& args) {
    const CommonOptions common = parseCommonOptions(args);
    const std::string query = requireOption(args, "--query");
    const std::size_t limit =
        parseSize("--limit", optionalOption(args, "--limit", "10"));

    kb::chunking::Chunk query_chunk;
    query_chunk.id = "query";
    query_chunk.content = query;
    query_chunk.metadata.source = "query";
    query_chunk.metadata.document_type = "text";
    query_chunk.metadata.element_type = "query";

    const auto embedder = makeEmbedder(common);
    const std::vector<kb::vector_store::EmbeddedChunk> embedded =
        embedder.embed({query_chunk});
    if (embedded.size() != 1 || embedded.front().vector.empty()) {
        throw std::runtime_error("embedding provider failed to embed query");
    }

    kb::vector_store::SearchRequest request;
    request.query = embedded.front().vector;
    request.limit = limit;
    request.source_filter = optionalOption(args, "--source-filter");

    kb::vector_store::QdrantStore store(makeQdrantConfig(common));
    std::vector<kb::vector_store::SearchHit> hits;
    const kb::vector_store::Status status = store.search(request, &hits);
    if (!status.ok) {
        throw std::runtime_error("search failed: " + status.message);
    }

    if (hits.empty()) {
        std::cout << "no hits\n";
        return 0;
    }

    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& hit = hits[i];
        std::cout << "[" << (i + 1) << "] score=" << hit.score << " id=" << hit.id << "\n";
        std::cout << "    source: " << hit.chunk.metadata.source << "\n";
        std::cout << "    lines: " << hit.chunk.start_line << "-" << hit.chunk.end_line << "\n";
        std::cout << "    type: " << hit.chunk.metadata.document_type << "/"
                  << hit.chunk.metadata.element_type;
        if (!hit.chunk.metadata.name.empty()) {
            std::cout << " name=" << hit.chunk.metadata.name;
        }
        std::cout << "\n";
        std::cout << "    content: " << hit.chunk.content << "\n\n";
    }
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        printUsage();
        return 1;
    }

    const std::string command = argv[1];
    if (command == "--help" || command == "-h" || command == "help") {
        printUsage();
        return 0;
    }

    try {
        const Args args = parseArgs(argc, argv);
        if (command == "index") {
            return runIndex(args);
        }
        if (command == "search") {
            return runSearch(args);
        }
        throw std::runtime_error("unknown command: " + command);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
