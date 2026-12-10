#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace kb::chunking {

struct ChunkMetadata {
    // Origin of the chunk (file path or URI).
    std::string source;
    // Kind of source document, e.g. "code" or "text".
    std::string document_type;
    // Semantic element the chunk came from, e.g. "function_definition", "class", "paragraph".
    std::string element_type;
    // Symbol/name associated with the element, if any.
    std::string name;
    // Programming language for code chunks (e.g. "cpp"); empty for plain text.
    std::string language;
    // Path from the document root to the element this chunk belongs to.
    std::vector<std::string> hierarchy;
};

struct Chunk {
    // Unique identifier (UUID string).
    std::string id;
    // Chunk content.
    std::string content;
    // 1-based, inclusive line range within the source document.
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    // Metadata describing the source and semantic context of the chunk.
    ChunkMetadata metadata;
    // Parent chunk id, or empty when there is no parent.
    std::string parent_id;
};

} // namespace kb::chunking
