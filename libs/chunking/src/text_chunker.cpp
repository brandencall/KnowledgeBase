#include "kb/chunking/text_chunker.hpp"

#include <uuid/uuid.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kb::chunking {
namespace {

std::string makeUuid() {
    uuid_t id{};
    uuid_generate_random(id);

    char buf[37] = {};
    uuid_unparse_lower(id, buf);
    return std::string(buf);
}

std::size_t lineNumberAt(std::string_view source, std::size_t pos) {
    // 1-based line number of the character at `pos`.
    const std::size_t limit = std::min(pos, source.size());
    std::size_t line = 1;
    for (std::size_t i = 0; i < limit; ++i) {
        if (source[i] == '\n') {
            ++line;
        }
    }
    return line;
}

} // namespace

TextChunker::TextChunker(Config config) : config_(config) {}

bool TextChunker::canParse(std::string_view /*source*/,
                           std::string_view /*source_path*/) const {
    // Plain text is accepted. Real validation (encoding/size) can be added later.
    return true;
}

std::vector<Chunk> TextChunker::chunk(std::string_view source,
                                      std::string_view source_path) const {
    std::vector<Chunk> chunks;
    if (source.empty() || config_.window_size == 0) {
        return chunks;
    }

    const std::size_t window = config_.window_size;
    std::size_t overlap = std::min(config_.overlap, window - 1);
    const std::size_t step = window - overlap;
    if (step == 0) {
        return chunks;
    }

    for (std::size_t start = 0; start < source.size(); start += step) {
        const std::size_t remaining = source.size() - start;
        const std::size_t len = std::min(window, remaining);
        if (len == 0) {
            break;
        }

        Chunk c;
        c.id = makeUuid();
        c.content = std::string(source.substr(start, len));
        c.start_line = lineNumberAt(source, start);
        c.end_line = lineNumberAt(source, start + len - 1);
        c.metadata.source = std::string(source_path);
        c.metadata.document_type = "text";
        c.metadata.element_type = "text_window";
        c.metadata.name = "";
        c.metadata.language = "";
        c.metadata.hierarchy = {};
        c.parent_id = "";

        chunks.push_back(std::move(c));

        if (start + len >= source.size()) {
            break;
        }
    }

    return chunks;
}

} // namespace kb::chunking
