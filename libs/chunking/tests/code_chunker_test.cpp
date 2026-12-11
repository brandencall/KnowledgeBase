#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kb/chunking/code_chunker.hpp"

namespace fs = std::filesystem;

namespace {

struct ExpectedChunk {
    std::string content;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    std::string source;
    std::string document_type;
    std::string element_type;
    std::string name;
    std::string language;
    std::string parent_id;
    std::vector<std::string> hierarchy;
    std::string label;
};

struct InputFile {
    std::string source_path;
    std::string content;
};

struct TestCase {
    std::string name;      // e.g. "cpp/simple_function"
    fs::path dir;
    std::string language;  // e.g. "cpp" (from config; used to select chunker)
    kb::chunking::CodeChunker::Config config;
    std::vector<InputFile> inputs; // one or more source files (supports header+cpp cases)
    std::vector<ExpectedChunk> expected;
};

std::string readFile(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("failed to open file: " + path.string());
    }
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

std::map<std::string, std::string> parseKvFile(const fs::path& path) {
    std::map<std::string, std::string> kv;
    std::ifstream in(path);
    if (!in) {
        throw std::runtime_error("failed to open file: " + path.string());
    }
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const auto pos = line.find('=');
        if (pos == std::string::npos) {
            throw std::runtime_error("invalid key=value line in " + path.string() + ": " + line);
        }
        kv[line.substr(0, pos)] = line.substr(pos + 1);
    }
    return kv;
}

std::size_t parseSize(const std::map<std::string, std::string>& kv,
                      const std::string& key,
                      std::size_t fallback) {
    const auto it = kv.find(key);
    if (it == kv.end() || it->second.empty()) {
        return fallback;
    }
    return static_cast<std::size_t>(std::stoull(it->second));
}

std::string parseString(const std::map<std::string, std::string>& kv,
                        const std::string& key,
                        const std::string& fallback = "") {
    const auto it = kv.find(key);
    if (it == kv.end()) {
        return fallback;
    }
    return it->second;
}

std::vector<std::string> parseHierarchy(const std::string& value) {
    std::vector<std::string> out;
    if (value.empty()) {
        return out;
    }
    std::size_t start = 0;
    while (start <= value.size()) {
        const auto pos = value.find('|', start);
        if (pos == std::string::npos) {
            out.push_back(value.substr(start));
            break;
        }
        out.push_back(value.substr(start, pos - start));
        start = pos + 1;
    }
    return out;
}

bool looksLikeUuid(const std::string& value) {
    if (value.size() != 36) {
        return false;
    }
    for (std::size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (c != '-') {
                return false;
            }
            continue;
        }
        const bool is_hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
                            (c >= 'A' && c <= 'F');
        if (!is_hex) {
            return false;
        }
    }
    return true;
}

fs::path casesRoot() {
    return fs::path(KB_TEST_DATA_DIR) / "code_chunker_test" / "cases";
}

std::vector<fs::path> findInputFiles(const fs::path& case_dir) {
    // Prefer an inputs/ directory (supports multi-file cases like a header+cpp pair).
    std::vector<fs::path> candidates;
    const auto inputs_dir = case_dir / "inputs";
    if (fs::exists(inputs_dir) && fs::is_directory(inputs_dir)) {
        for (const auto& e : fs::directory_iterator(inputs_dir)) {
            if (e.is_regular_file()) {
                candidates.push_back(e.path());
            }
        }
    } else {
        // Fallback: files literally named "input.*" (e.g. input.cpp, input.py).
        for (const auto& e : fs::directory_iterator(case_dir)) {
            if (!e.is_regular_file()) {
                continue;
            }
            const auto stem = e.path().stem().string();
            const auto ext = e.path().extension().string();
            if (stem == "input" && ext != ".env") {
                candidates.push_back(e.path());
            }
        }
    }
    std::sort(candidates.begin(), candidates.end());
    if (candidates.empty()) {
        throw std::runtime_error("no input file(s) found in case dir: " + case_dir.string());
    }
    return candidates;
}

bool isCaseDir(const fs::path& dir) {
    return fs::exists(dir / "config.env") && fs::exists(dir / "expected") &&
           fs::is_directory(dir / "expected");
}

std::vector<fs::path> discoverCaseDirs(const fs::path& root) {
    std::vector<fs::path> dirs;
    if (!fs::exists(root)) {
        throw std::runtime_error("test cases directory does not exist: " + root.string());
    }
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        if (entry.is_directory() && isCaseDir(entry.path())) {
            dirs.push_back(entry.path());
        }
    }
    std::sort(dirs.begin(), dirs.end());
    return dirs;
}

std::string caseName(const fs::path& root, const fs::path& dir) {
    // Stable, language-aware name like "cpp/simple_function".
    std::error_code ec;
    auto rel = fs::relative(dir, root, ec);
    if (ec) {
        return dir.filename().string();
    }
    std::string name = rel.generic_string();
    for (char& c : name) {
        if (c == '/' || c == '-' || c == '.') {
            c = '_';
        }
    }
    // keep '/' as path separator in the original but gtest names can't contain '/';
    // rebuild with underscores already applied.
    // (generic_string gave '/', we replaced them above)
    // Also preserve a readable form: "cpp_simple_function".
    return name;
}

std::string caseDisplayName(const fs::path& root, const fs::path& dir) {
    std::error_code ec;
    auto rel = fs::relative(dir, root, ec);
    if (ec) {
        return dir.filename().string();
    }
    return rel.generic_string(); // e.g. "cpp/simple_function"
}

std::vector<TestCase> loadCases() {
    std::vector<TestCase> cases;
    const auto root = casesRoot();
    const auto dirs = discoverCaseDirs(root);

    for (const auto& dir : dirs) {
        TestCase tc;
        tc.name = caseDisplayName(root, dir);
        tc.dir = dir;

        const auto config_path = dir / "config.env";
        const auto kv = parseKvFile(config_path);

        tc.language = parseString(kv, "language", "cpp");
        // max_chunk_size is measured in non-whitespace characters (cAST-style).
        tc.config.max_chunk_size = parseSize(kv, "max_chunk_size", 2000);

        const auto input_files = findInputFiles(dir);
        for (const auto& input_path : input_files) {
            InputFile in;
            // For multi-file cases, default the source path to the file name (or
            // relative name under inputs/). Single-file cases can override via config.
            if (input_files.size() == 1) {
                in.source_path = parseString(kv, "source_path", input_path.filename().string());
            } else {
                const auto inputs_dir = dir / "inputs";
                std::error_code ec;
                auto rel = fs::relative(input_path, inputs_dir, ec);
                in.source_path = ec ? input_path.filename().string() : rel.generic_string();
            }
            in.content = readFile(input_path);
            tc.inputs.push_back(std::move(in));
        }

        const auto expected_dir = dir / "expected";
        std::vector<fs::path> meta_files;
        for (const auto& e : fs::directory_iterator(expected_dir)) {
            if (e.is_regular_file() && e.path().extension() == ".meta") {
                meta_files.push_back(e.path());
            }
        }
        std::sort(meta_files.begin(), meta_files.end());

        for (const auto& meta_path : meta_files) {
            const auto stem = meta_path.stem().string();
            const auto content_path = expected_dir / (stem + ".txt");
            if (!fs::exists(content_path)) {
                throw std::runtime_error("missing expected content file for " + meta_path.string());
            }

            const auto mkv = parseKvFile(meta_path);
            ExpectedChunk ec;
            ec.content = readFile(content_path);
            ec.start_line = parseSize(mkv, "start_line", 0);
            ec.end_line = parseSize(mkv, "end_line", 0);
            ec.source = parseString(mkv, "source");
            ec.document_type = parseString(mkv, "document_type");
            ec.element_type = parseString(mkv, "element_type");
            ec.name = parseString(mkv, "name");
            ec.language = parseString(mkv, "language");
            ec.parent_id = parseString(mkv, "parent_id");
            ec.hierarchy = parseHierarchy(parseString(mkv, "hierarchy"));
            ec.label = tc.name + "/" + stem;
            tc.expected.push_back(std::move(ec));
        }

        cases.push_back(std::move(tc));
    }

    std::sort(cases.begin(), cases.end(), [](const TestCase& a, const TestCase& b) {
        return a.name < b.name;
    });
    return cases;
}

std::unique_ptr<kb::chunking::Chunker> makeChunker(const TestCase& tc) {
    // Language dispatch. Add new languages here as they are supported.
    if (tc.language == "cpp" || tc.language == "c++" || tc.language == "cxx") {
        kb::chunking::CodeChunker::Config cfg;
        cfg.max_chunk_size = tc.config.max_chunk_size;
        return std::make_unique<kb::chunking::CodeChunker>(cfg);
    }

    throw std::runtime_error("unsupported code chunker language in test case '" + tc.name +
                             "': " + tc.language);
}

class CodeChunkerFileTest : public ::testing::TestWithParam<TestCase> {};

TEST_P(CodeChunkerFileTest, CanParseReturnsTrueForCaseInput) {
    const auto& tc = GetParam();
    const auto chunker = makeChunker(tc);
    ASSERT_FALSE(tc.inputs.empty()) << "case: " << tc.name;
    for (const auto& in : tc.inputs) {
        SCOPED_TRACE("case=" + tc.name + " file=" + in.source_path);
        EXPECT_TRUE(chunker->canParse(in.content, in.source_path));
    }
}

TEST_P(CodeChunkerFileTest, MatchesExpectedChunks) {
    const auto& tc = GetParam();
    const auto chunker = makeChunker(tc);
    ASSERT_FALSE(tc.inputs.empty()) << "case: " << tc.name;

    std::vector<kb::chunking::Chunk> actual;
    for (const auto& in : tc.inputs) {
        auto chunks = chunker->chunk(in.content, in.source_path);
        actual.insert(actual.end(),
                      std::make_move_iterator(chunks.begin()),
                      std::make_move_iterator(chunks.end()));
    }

    ASSERT_EQ(actual.size(), tc.expected.size()) << "case: " << tc.name;

    for (std::size_t i = 0; i < tc.expected.size(); ++i) {
        SCOPED_TRACE("case=" + tc.name + " chunk=" + std::to_string(i));
        const auto& got = actual[i];
        const auto& exp = tc.expected[i];

        EXPECT_EQ(got.content, exp.content);
        EXPECT_EQ(got.start_line, exp.start_line);
        EXPECT_EQ(got.end_line, exp.end_line);

        EXPECT_EQ(got.metadata.source, exp.source);
        EXPECT_EQ(got.metadata.document_type, exp.document_type);
        EXPECT_EQ(got.metadata.element_type, exp.element_type);
        EXPECT_EQ(got.metadata.name, exp.name);
        EXPECT_EQ(got.metadata.language, exp.language);
        EXPECT_EQ(got.metadata.hierarchy, exp.hierarchy);
        EXPECT_EQ(got.parent_id, exp.parent_id);

        EXPECT_FALSE(got.id.empty());
        EXPECT_TRUE(looksLikeUuid(got.id)) << "id was: " << got.id;
    }

    // No duplicate ids within a single chunking run.
    std::vector<std::string> ids;
    ids.reserve(actual.size());
    for (const auto& c : actual) {
        ids.push_back(c.id);
    }
    std::sort(ids.begin(), ids.end());
    const auto dup = std::adjacent_find(ids.begin(), ids.end());
    EXPECT_EQ(dup, ids.end()) << "duplicate id found in case: " << tc.name;
}

std::string sanitizeTestName(std::string name) {
    for (char& c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9');
        if (!ok) {
            c = '_';
        }
    }
    return name;
}

INSTANTIATE_TEST_SUITE_P(
    FileCases,
    CodeChunkerFileTest,
    ::testing::ValuesIn(loadCases()),
    [](const ::testing::TestParamInfo<TestCase>& info) {
        return sanitizeTestName(info.param.name);
    });

} // namespace
