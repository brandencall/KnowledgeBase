#include "kb/chunking/code_chunker.hpp"
#include "kb/chunking/text_chunker.hpp"
#include "kb/vector_store/openai_embedding_provider.hpp"
#include "kb/vector_store/qdrant_store.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <nlohmann/json.hpp>

namespace {

namespace fs = std::filesystem;
using Args = std::map<std::string, std::string>;
using json = nlohmann::json;

void printUsage() {
    std::cout << R"(kb_cli - chunking + vector-store RAG CLI

Commands:

  index --file <path> [options]
    Chunk a single file, embed chunks, and upsert to Qdrant.

  index-dir --dir <path> [options]
    Walk a directory, chunk supported files, embed in batches, and upsert to Qdrant.
    Reindex is incremental by default (manifest of file hash/size/mtime). Changed or
    deleted files have their old points removed before re-upsert.

  search --query <text> [options]
    Embed a query, search Qdrant, and print matching chunks.

Common options:
  --qdrant-host <host>       Qdrant hostname (e.g. localhost)
  --qdrant-port <port>       Qdrant REST port (default: 6333)
  --collection <name>        Qdrant collection name
  --vector-size <n>          Embedding dimension (e.g. 1024)
  --embed-url <url>          OpenAI-compatible embedding base URL (e.g. http://host:9931)
  --model <name>             Optional embedding model name
  --distance <name>          cosine, dot, or euclid (default: cosine)

Index options (index / index-dir):
  --file <path>              (index) Source file to chunk and index
  --source <id>              (index) Stable source id stored in metadata (default: --file)
  --dir <path>               (index-dir) Directory to index recursively
  --source-prefix <pfx>      (index-dir) Source id prefix (default: absolute dir path)
  --manifest <path>          (index-dir) Manifest file for incremental indexing
                             (default: <dir>/.kb_index_manifest.json)
  --force                    (index-dir) Reindex all files, ignore manifest
  --prune                    (index-dir, default: true) Delete indexed files no longer on disk
  --no-prune                 (index-dir) Do not delete missing files from the index
  --dry-run                  (index-dir) Show what would change, do not embed/upsert
  --max-file-bytes <n>       (index-dir) Skip files larger than this (default: 1048576)
  --batch-size <n>           (index-dir) Embedding/upsert batch size (default: 32)
  --chunk-window <n>         Text chunk window size (default: 1000)
  --chunk-overlap <n>        Text chunk overlap (default: 200)
  --code-max-chars <n>       Code chunk max non-whitespace chars (default: 2000)

Search options:
  --query <text>             Query text
  --limit <n>                Number of hits (default: 10)
  --source-filter <id>       Restrict hits to an exact source id
  --min-score <f>            Drop hits with score below this
  --format <fmt>             text (default), json, or context
                             context = prompt-ready blocks with citations (for RAG)
)";
}

Args parseArgs(int argc, char** argv) {
    Args args;
    for (int i = 2; i < argc; ++i) {
        std::string arg = argv[i];
        if (!arg.starts_with("--")) {
            throw std::runtime_error("unexpected positional argument: " + arg);
        }
        if (arg == "--force" || arg == "--prune" || arg == "--no-prune" || arg == "--dry-run") {
            args[arg] = "true";
            continue;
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

bool hasFlag(const Args& args, const std::string& key) {
    const auto it = args.find(key);
    return it != args.end() && it->second != "false";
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

double parseDouble(const std::string& key, const std::string& value) {
    try {
        return std::stod(value);
    } catch (const std::exception&) {
        throw std::runtime_error("invalid number for " + key + ": " + value);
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
    if (lower == "cosine") return kb::vector_store::Distance::Cosine;
    if (lower == "dot") return kb::vector_store::Distance::Dot;
    if (lower == "euclid" || lower == "euclidean") return kb::vector_store::Distance::Euclid;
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
    options.distance = parseDistance(optionalOption(args, "--distance", "cosine"));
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

std::string toLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

struct ChunkingOptions {
    std::size_t window = 1000;
    std::size_t overlap = 200;
    std::size_t code_max_chars = 2000;
};

ChunkingOptions parseChunkingOptions(const Args& args) {
    ChunkingOptions o;
    o.window = parseSize("--chunk-window", optionalOption(args, "--chunk-window", "1000"));
    o.overlap = parseSize("--chunk-overlap", optionalOption(args, "--chunk-overlap", "200"));
    o.code_max_chars = parseSize("--code-max-chars", optionalOption(args, "--code-max-chars", "2000"));
    return o;
}

// Returns language name for code chunker, or empty for plain text.
std::string languageForPath(const std::string& path) {
    const auto ext = toLower(fs::path(path).extension().string());
    if (ext == ".cpp" || ext == ".cc" || ext == ".cxx" || ext == ".hpp" || ext == ".hh" ||
        ext == ".hxx" || ext == ".h" || ext == ".ipp" || ext == ".tpp" || ext == ".inl" || ext == ".c") {
        return "cpp";
    }
    if (ext == ".py" || ext == ".pyi") {
        return "python";
    }
    return "";
}

bool isSkippableDirName(const std::string& name) {
    return name == ".git" || name == ".cache" || name == "build" || name == "cmake-build-debug" ||
           name == "cmake-build-release" || name == "node_modules" || name == ".idea" ||
           name == ".vscode" || name == "__pycache__" || name == ".hg" || name == ".svn";
}

bool isProbablyBinary(const std::string& data) {
    const std::size_t n = std::min<std::size_t>(data.size(), 8192);
    std::size_t weird = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        if (c == 0) return true; // NUL byte => binary
        if (c < 0x07 || (c > 0x0D && c < 0x20)) {
            ++weird;
        }
    }
    return n > 0 && weird > n / 10;
}

std::vector<kb::chunking::Chunk> chunkContent(const std::string& content,
                                              const std::string& source,
                                              const ChunkingOptions& opts) {
    const std::string lang = languageForPath(source);
    if (!lang.empty()) {
        kb::chunking::CodeChunker::Config cfg;
        cfg.language = lang;
        cfg.max_chunk_size = opts.code_max_chars;
        kb::chunking::CodeChunker code(cfg);
        if (code.canParse(content, source)) {
            auto chunks = code.chunk(content, source);
            if (!chunks.empty()) return chunks;
            // fall through to text chunker if code chunker yields nothing
        }
        // fall through to text chunker if parse fails
    }

    kb::chunking::TextChunker::Config tcfg;
    tcfg.window_size = opts.window;
    tcfg.overlap = opts.overlap;
    kb::chunking::TextChunker text(tcfg);
    return text.chunk(content, source);
}

// Simple stable hash for change detection (FNV-1a 64-bit over content).
std::string fnv1a64(const std::string& data) {
    std::uint64_t hash = 14695981039346656037ull;
    for (unsigned char c : data) {
        hash ^= static_cast<std::uint64_t>(c);
        hash *= 1099511628211ull;
    }
    std::ostringstream oss;
    oss << std::hex << std::setfill('0') << std::setw(16) << hash;
    return oss.str();
}

struct FileRecord {
    std::string source;     // stable source id
    std::string path;       // absolute path on disk
    std::string hash;
    std::uintmax_t size = 0;
    std::int64_t mtime_ns = 0;
};

std::int64_t mtimeNs(const fs::path& p) {
    std::error_code ec;
    const auto ft = fs::last_write_time(p, ec);
    if (ec) return 0;
    return std::chrono::duration_cast<std::chrono::nanoseconds>(ft.time_since_epoch()).count();
}

json manifestToJson(const std::map<std::string, FileRecord>& records) {
    json files = json::object();
    for (const auto& [source, r] : records) {
        files[source] = json{{"path", r.path}, {"hash", r.hash}, {"size", r.size}, {"mtime_ns", r.mtime_ns}};
    }
    return json{{"version", 1}, {"files", files}};
}

std::map<std::string, FileRecord> loadManifest(const std::string& path) {
    std::map<std::string, FileRecord> out;
    std::ifstream in(path);
    if (!in) return out;
    json j;
    try {
        in >> j;
    } catch (...) {
        return out;
    }
    if (!j.is_object() || !j.contains("files") || !j["files"].is_object()) return out;
    for (auto it = j["files"].begin(); it != j["files"].end(); ++it) {
        FileRecord r;
        r.source = it.key();
        const auto& v = it.value();
        if (v.is_object()) {
            r.path = v.value("path", "");
            r.hash = v.value("hash", "");
            r.size = v.value("size", std::uintmax_t{0});
            r.mtime_ns = v.value("mtime_ns", std::int64_t{0});
        }
        out[r.source] = r;
    }
    return out;
}

void saveManifest(const std::string& path, const std::map<std::string, FileRecord>& records) {
    const fs::path p(path);
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("failed to write manifest: " + path);
    }
    out << manifestToJson(records).dump(2) << "\n";
}

std::string makeSourceId(const fs::path& file, const fs::path& root, const std::string& prefix) {
    std::error_code ec;
    auto rel = fs::relative(file, root, ec);
    const std::string relStr = ec ? file.filename().string() : rel.generic_string();
    if (prefix.empty()) return relStr;
    if (prefix.back() == '/') return prefix + relStr;
    return prefix + "/" + relStr;
}

struct IndexStats {
    std::size_t scanned = 0;
    std::size_t indexed = 0;
    std::size_t skipped_unchanged = 0;
    std::size_t skipped_binary = 0;
    std::size_t skipped_large = 0;
    std::size_t deleted = 0;
    std::size_t chunks_upserted = 0;
    std::size_t errors = 0;
};

void upsertChunks(kb::vector_store::QdrantStore& store,
                  const kb::vector_store::EmbeddingProvider& embedder,
                  const std::vector<kb::chunking::Chunk>& chunks,
                  std::size_t batchSize,
                  IndexStats& stats) {
    for (std::size_t i = 0; i < chunks.size(); i += batchSize) {
        const std::size_t end = std::min(i + batchSize, chunks.size());
        std::vector<kb::chunking::Chunk> batch(chunks.begin() + static_cast<std::ptrdiff_t>(i),
                                               chunks.begin() + static_cast<std::ptrdiff_t>(end));
        auto embedded = embedder.embed(batch);
        kb::vector_store::UpsertResult res;
        const auto st = store.upsert(embedded, &res);
        if (!st.ok) {
            throw std::runtime_error("upsert failed: " + st.message);
        }
        stats.chunks_upserted += res.upserted;
    }
}

int runIndex(const Args& args) {
    const CommonOptions common = parseCommonOptions(args);
    const ChunkingOptions chunkOpts = parseChunkingOptions(args);
    const std::string file = requireOption(args, "--file");
    const std::string source = optionalOption(args, "--source", file);

    const std::string contents = readFile(file);
    if (isProbablyBinary(contents)) {
        throw std::runtime_error("file appears to be binary: " + file);
    }
    const std::vector<kb::chunking::Chunk> chunks = chunkContent(contents, source, chunkOpts);
    if (chunks.empty()) {
        throw std::runtime_error("chunker produced no chunks for: " + file);
    }

    const auto embedder = makeEmbedder(common);
    kb::vector_store::QdrantStore store(makeQdrantConfig(common));
    auto st = store.ensureCollection();
    if (!st.ok) throw std::runtime_error("ensureCollection failed: " + st.message);
    st = store.deleteBySource(source);
    if (!st.ok) throw std::runtime_error("deleteBySource failed: " + st.message);

    IndexStats stats;
    upsertChunks(store, embedder, chunks, chunks.size(), stats);
    std::cout << "indexed " << stats.chunks_upserted << " chunks from " << source
              << " into " << common.collection << " (" << languageForPath(source) << ")\n";
    return 0;
}

int runIndexDir(const Args& args) {
    const CommonOptions common = parseCommonOptions(args);
    const ChunkingOptions chunkOpts = parseChunkingOptions(args);
    const std::string dirArg = requireOption(args, "--dir");
    const fs::path root = fs::absolute(fs::path(dirArg)).lexically_normal();
    if (!fs::exists(root) || !fs::is_directory(root)) {
        throw std::runtime_error("not a directory: " + root.string());
    }

    const std::string sourcePrefix = optionalOption(args, "--source-prefix", root.generic_string());
    const std::string manifestPath = optionalOption(args, "--manifest", (root / ".kb_index_manifest.json").string());
    const bool force = hasFlag(args, "--force");
    const bool dryRun = hasFlag(args, "--dry-run");
    const bool prune = !hasFlag(args, "--no-prune");
    const std::size_t maxFileBytes = parseSize("--max-file-bytes", optionalOption(args, "--max-file-bytes", "1048576"));
    const std::size_t batchSize = parseSize("--batch-size", optionalOption(args, "--batch-size", "32"));
    if (batchSize == 0) throw std::runtime_error("--batch-size must be > 0");

    std::map<std::string, FileRecord> manifest = force ? std::map<std::string, FileRecord>{} : loadManifest(manifestPath);
    std::map<std::string, FileRecord> nextManifest;
    IndexStats stats;

    // Collect candidate files first for deterministic ordering.
    std::vector<fs::path> files;
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied);
         it != fs::recursive_directory_iterator(); ++it) {
        const auto& entry = *it;
        if (entry.is_directory()) {
            const std::string name = entry.path().filename().string();
            if (isSkippableDirName(name)) {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (!entry.is_regular_file()) continue;
        const std::string name = entry.path().filename().string();
        if (name == ".kb_index_manifest.json") continue;
        files.push_back(entry.path());
    }
    std::sort(files.begin(), files.end());

    std::unique_ptr<kb::vector_store::OpenAiEmbeddingProvider> embedderPtr;
    std::unique_ptr<kb::vector_store::QdrantStore> storePtr;
    auto ensureStore = [&]() -> kb::vector_store::QdrantStore& {
        if (!storePtr) {
            storePtr = std::make_unique<kb::vector_store::QdrantStore>(makeQdrantConfig(common));
            const auto st = storePtr->ensureCollection();
            if (!st.ok) throw std::runtime_error("ensureCollection failed: " + st.message);
        }
        return *storePtr;
    };
    auto ensureEmbedder = [&]() -> kb::vector_store::OpenAiEmbeddingProvider& {
        if (!embedderPtr) embedderPtr = std::make_unique<kb::vector_store::OpenAiEmbeddingProvider>(makeEmbedder(common));
        return *embedderPtr;
    };

    for (const auto& file : files) {
        ++stats.scanned;
        std::error_code ec;
        const auto abs = fs::absolute(file, ec).lexically_normal();
        const std::string absPath = ec ? file.string() : abs.string();
        const auto fileSize = fs::file_size(file, ec);
        if (ec) {
            std::cerr << "warn: stat failed for " << absPath << ": " << ec.message() << "\n";
            ++stats.errors;
            continue;
        }
        if (fileSize > static_cast<std::uintmax_t>(maxFileBytes)) {
            ++stats.skipped_large;
            continue;
        }

        const std::string source = makeSourceId(abs, root, sourcePrefix);
        const std::int64_t mt = mtimeNs(file);

        // Fast skip: unchanged size+mtime and known hash.
        auto prevIt = manifest.find(source);
        if (!force && prevIt != manifest.end() && prevIt->second.size == fileSize && prevIt->second.mtime_ns == mt && !prevIt->second.hash.empty()) {
            nextManifest[source] = prevIt->second;
            ++stats.skipped_unchanged;
            continue;
        }

        std::string content;
        try {
            content = readFile(absPath);
        } catch (const std::exception& e) {
            std::cerr << "warn: read failed for " << absPath << ": " << e.what() << "\n";
            ++stats.errors;
            continue;
        }
        if (isProbablyBinary(content)) {
            ++stats.skipped_binary;
            continue;
        }

        const std::string hash = fnv1a64(content);
        if (!force && prevIt != manifest.end() && prevIt->second.hash == hash) {
            FileRecord r = prevIt->second;
            r.size = fileSize;
            r.mtime_ns = mt;
            r.path = absPath;
            nextManifest[source] = r;
            ++stats.skipped_unchanged;
            continue;
        }

        std::vector<kb::chunking::Chunk> chunks;
        try {
            chunks = chunkContent(content, source, chunkOpts);
        } catch (const std::exception& e) {
            std::cerr << "warn: chunk failed for " << absPath << ": " << e.what() << "\n";
            ++stats.errors;
            continue;
        }
        if (chunks.empty()) {
            std::cerr << "warn: no chunks for " << absPath << "\n";
            ++stats.errors;
            continue;
        }

        std::cout << (dryRun ? "[dry-run] index " : "index ") << source
                  << " (" << chunks.size() << " chunks, " << (languageForPath(source).empty() ? "text" : languageForPath(source)) << ")\n";

        if (!dryRun) {
            auto& store = ensureStore();
            auto& embedder = ensureEmbedder();
            const auto del = store.deleteBySource(source);
            if (!del.ok) throw std::runtime_error("deleteBySource failed for " + source + ": " + del.message);
            try {
                upsertChunks(store, embedder, chunks, batchSize, stats);
            } catch (const std::exception& e) {
                std::cerr << "error: upsert failed for " << source << ": " << e.what() << "\n";
                ++stats.errors;
                continue;
            }
        }

        FileRecord r;
        r.source = source;
        r.path = absPath;
        r.hash = hash;
        r.size = fileSize;
        r.mtime_ns = mt;
        nextManifest[source] = r;
        ++stats.indexed;
    }

    // Prune deleted files.
    if (prune) {
        for (const auto& [source, old] : manifest) {
            if (nextManifest.find(source) != nextManifest.end()) continue;
            std::cout << (dryRun ? "[dry-run] delete " : "delete ") << source << " (missing)\n";
            if (!dryRun) {
                auto& store = ensureStore();
                const auto st = store.deleteBySource(source);
                if (!st.ok) {
                    std::cerr << "warn: delete failed for " << source << ": " << st.message << "\n";
                    ++stats.errors;
                    // keep it out of manifest so we retry next time
                    continue;
                }
            }
            ++stats.deleted;
        }
    } else {
        // keep old entries for files not seen (no prune) so we don't forget them
        for (const auto& [source, old] : manifest) {
            if (nextManifest.find(source) == nextManifest.end()) nextManifest[source] = old;
        }
    }

    if (!dryRun) {
        saveManifest(manifestPath, nextManifest);
    }

    std::cout << "summary: scanned=" << stats.scanned
              << " indexed=" << stats.indexed
              << " unchanged=" << stats.skipped_unchanged
              << " deleted=" << stats.deleted
              << " chunks_upserted=" << stats.chunks_upserted
              << " skipped_binary=" << stats.skipped_binary
              << " skipped_large=" << stats.skipped_large
              << " errors=" << stats.errors
              << (dryRun ? " (dry-run)" : "") << "\n";
    return stats.errors > 0 ? 1 : 0;
}

std::string jsonEscape(const std::string& s) { return json(s).dump(); }

int runSearch(const Args& args) {
    const CommonOptions common = parseCommonOptions(args);
    const std::string query = requireOption(args, "--query");
    const std::size_t limit = parseSize("--limit", optionalOption(args, "--limit", "10"));
    const std::string format = toLower(optionalOption(args, "--format", "text"));
    const std::string sourceFilter = optionalOption(args, "--source-filter");
    const std::optional<double> minScore = args.count("--min-score")
        ? std::optional<double>(parseDouble("--min-score", args.at("--min-score")))
        : std::nullopt;

    if (format != "text" && format != "json" && format != "context") {
        throw std::runtime_error("unsupported --format: " + format + " (use text, json, or context)");
    }

    const auto embedder = makeEmbedder(common);
    const auto vectors = embedder.embedTexts({query});
    if (vectors.size() != 1 || vectors.front().empty()) {
        throw std::runtime_error("embedding provider failed to embed query");
    }

    kb::vector_store::SearchRequest request;
    request.query = vectors.front();
    request.limit = limit;
    request.source_filter = sourceFilter;

    kb::vector_store::QdrantStore store(makeQdrantConfig(common));
    std::vector<kb::vector_store::SearchHit> hits;
    const kb::vector_store::Status status = store.search(request, &hits);
    if (!status.ok) {
        throw std::runtime_error("search failed: " + status.message);
    }

    std::vector<kb::vector_store::SearchHit> filtered;
    filtered.reserve(hits.size());
    for (const auto& h : hits) {
        if (minScore && static_cast<double>(h.score) < *minScore) continue;
        filtered.push_back(h);
    }

    if (format == "json") {
        json out = json::array();
        for (const auto& hit : filtered) {
            out.push_back(json{
                {"id", hit.id},
                {"score", hit.score},
                {"source", hit.chunk.metadata.source},
                {"start_line", hit.chunk.start_line},
                {"end_line", hit.chunk.end_line},
                {"document_type", hit.chunk.metadata.document_type},
                {"element_type", hit.chunk.metadata.element_type},
                {"name", hit.chunk.metadata.name},
                {"language", hit.chunk.metadata.language},
                {"hierarchy", hit.chunk.metadata.hierarchy},
                {"content", hit.chunk.content},
            });
        }
        std::cout << out.dump(2) << "\n";
        return 0;
    }

    if (filtered.empty()) {
        std::cout << "no hits\n";
        return 0;
    }

    if (format == "context") {
        std::cout << "Use the following retrieved context to answer the question. Cite sources by path and line range.\n\n";
        for (std::size_t i = 0; i < filtered.size(); ++i) {
            const auto& hit = filtered[i];
            const auto& m = hit.chunk.metadata;
            std::cout << "[Context " << (i + 1) << "] " << m.source
                      << ":" << hit.chunk.start_line << "-" << hit.chunk.end_line
                      << " (score=" << hit.score;
            if (!m.name.empty()) std::cout << ", name=" << m.name;
            if (!m.language.empty()) std::cout << ", lang=" << m.language;
            if (!m.element_type.empty()) std::cout << ", kind=" << m.element_type;
            std::cout << ")\n";
            if (!m.hierarchy.empty()) {
                std::cout << "Hierarchy: ";
                for (std::size_t k = 0; k < m.hierarchy.size(); ++k) {
                    if (k) std::cout << " > ";
                    std::cout << m.hierarchy[k];
                }
                std::cout << "\n";
            }
            std::cout << "```\n" << hit.chunk.content << "\n```\n\n";
        }
        return 0;
    }

    // text format
    for (std::size_t i = 0; i < filtered.size(); ++i) {
        const auto& hit = filtered[i];
        std::cout << "[" << (i + 1) << "] score=" << hit.score << " id=" << hit.id << "\n";
        std::cout << "    source: " << hit.chunk.metadata.source << "\n";
        std::cout << "    lines: " << hit.chunk.start_line << "-" << hit.chunk.end_line << "\n";
        std::cout << "    type: " << hit.chunk.metadata.document_type << "/"
                  << hit.chunk.metadata.element_type;
        if (!hit.chunk.metadata.name.empty()) std::cout << " name=" << hit.chunk.metadata.name;
        if (!hit.chunk.metadata.language.empty()) std::cout << " lang=" << hit.chunk.metadata.language;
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
        if (command == "index") return runIndex(args);
        if (command == "index-dir") return runIndexDir(args);
        if (command == "search") return runSearch(args);
        throw std::runtime_error("unknown command: " + command);
    } catch (const std::exception& e) {
        std::cerr << "error: " << e.what() << "\n";
        return 1;
    }
}
