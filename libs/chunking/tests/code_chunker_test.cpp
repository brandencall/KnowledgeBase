#include <gtest/gtest.h>

#include "kb/chunking/code_chunker.hpp"

namespace {

TEST(CodeChunkerTest, CanParseReturnsTrueForCppSource) {
    kb::chunking::CodeChunker chunker;
    EXPECT_TRUE(chunker.canParse("int main() { return 0; }", "main.cpp"));
}

TEST(CodeChunkerTest, SkeletonReturnsEmpty) {
    kb::chunking::CodeChunker chunker;
    const auto chunks = chunker.chunk("int main() { return 0; }", "main.cpp");

    // TODO: replace with real assertions when tree-sitter C++ chunking is implemented.
    EXPECT_TRUE(chunks.empty());
}

} // namespace
