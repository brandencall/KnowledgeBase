#include "kb/chunking/code_chunker.hpp"

namespace kb::chunking {

CodeChunker::CodeChunker(Config config) : config_(config) {}

bool CodeChunker::canParse(std::string_view /*source*/,
                           std::string_view /*source_path*/) const {
    // TODO: validate by parsing with tree-sitter-cpp and checking for fatal parse errors.
    // For now, assume C++ source is parseable (C++-only support).
    return true;
}

std::vector<Chunk> CodeChunker::chunk(std::string_view /*source*/,
                                      std::string_view /*source_path*/) const {
    // TODO: implement AST-aware C++ chunking using tree-sitter (cAST-style).
    // Planned behavior:
    // - parse C++ source with tree-sitter-cpp
    // - emit semantic units (functions/classes/methods/etc.) as chunks
    // - merge small siblings / split oversized nodes up to config_.max_chunk_size (non-whitespace chars)
    // - populate Chunk.id (UUID), content, line range, parent_id, and metadata
    // - set metadata.document_type = "code" and metadata.language = "cpp"
    return {};
}

} // namespace kb::chunking
