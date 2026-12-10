#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "kb/chunking/text_chunker.hpp"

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

struct TestCase {
    std::string name;
    fs::path dir;
    kb::chunking::TextChunker::Config config;
    std::string source_path;
    std::string input;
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
    return fs::path(KB_TEST_DATA_DIR) / "text_chunker_test" / "cases";
}

std::vector<TestCase> loadCases() {
    std::vector<TestCase> cases;
    const auto root = casesRoot();
    if (!fs::exists(root)) {
        throw std::runtime_error("test cases directory does not exist: " + root.string());
    }

    for (const auto& entry : fs::directory_iterator(root)) {
        if (!entry.is_directory()) {
            continue;
        }

        TestCase tc;
        tc.name = entry.path().filename().string();
        tc.dir = entry.path();

        const auto config_path = tc.dir / "config.env";
        const auto input_path = tc.dir / "input.txt";
        const auto expected_dir = tc.dir / "expected";

        if (!fs::exists(config_path) || !fs::exists(input_path) || !fs::exists(expected_dir)) {
            throw std::runtime_error("case is missing config.env, input.txt, or expected/: " + tc.dir.string());
        }

        const auto kv = parseKvFile(config_path);
        tc.config.window_size = parseSize(kv, "window_size", 1000);
        tc.config.overlap = parseSize(kv, "overlap", 200);
        tc.source_path = parseString(kv, "source_path", tc.name + ".txt");
        tc.input = readFile(input_path);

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

class TextChunkerFileTest : public ::testing::TestWithParam<TestCase> {};

TEST_P(TextChunkerFileTest, MatchesExpectedChunks) {
    const auto& tc = GetParam();
    kb::chunking::TextChunker chunker(tc.config);
    const auto actual = chunker.chunk(tc.input, tc.source_path);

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

TEST_P(TextChunkerFileTest, CanParseReturnsTrueForCaseInput) {
    const auto& tc = GetParam();
    kb::chunking::TextChunker chunker(tc.config);
    EXPECT_TRUE(chunker.canParse(tc.input, tc.source_path));
}

INSTANTIATE_TEST_SUITE_P(
    FileCases,
    TextChunkerFileTest,
    ::testing::ValuesIn(loadCases()),
    [](const ::testing::TestParamInfo<TestCase>& info) { return info.param.name; });

TEST(TextChunkerEdgeTest, OverlapLargerThanWindowIsClampedAndDoesNotHang) {
    // Defensive edge case: overlap >= window_size would make step 0; implementation must clamp.
    kb::chunking::TextChunker::Config cfg;
    cfg.window_size = 4;
    cfg.overlap = 10; // larger than window; file cases also cover this, keep an explicit guard
    kb::chunking::TextChunker chunker(cfg);
    EXPECT_NO_THROW({
        const auto chunks = chunker.chunk("abcdef", "edge.txt");
        ASSERT_EQ(chunks.size(), 3u);
        EXPECT_EQ(chunks[0].content, "abcd");
        EXPECT_EQ(chunks[1].content, "bcde");
        EXPECT_EQ(chunks[2].content, "cdef");
    });
}

} // namespace
