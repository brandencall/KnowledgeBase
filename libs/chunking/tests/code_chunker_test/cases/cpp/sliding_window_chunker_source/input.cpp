#include "kb/chunking/sliding_window_chunker.hpp"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kb::chunking {
namespace {

std::size_t countLines(std::string_view text) {
    if (text.empty()) {
        return 0;
    }
    std::size_t lines = 1;
    for (char c : text) {
        if (c == '\n') {
            ++lines;
        }
    }
    return lines;
}

std::string normalizeNewlines(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if (c == '\r') {
            if (i + 1 < text.size() && text[i + 1] == '\n') {
                continue;
            }
            out.push_back('\n');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

} // namespace

SlidingWindowChunker::SlidingWindowChunker(Config config) : config_(config) {}

std::vector<Chunk> SlidingWindowChunker::chunk(std::string_view source,
                                               std::string_view source_path) const {
    std::vector<Chunk> chunks;
    if (source.empty() || config_.window_size == 0) {
        return chunks;
    }

    const std::size_t window = config_.window_size;
    const std::size_t overlap = std::min(config_.overlap, window - 1);
    const std::size_t step = window - overlap;

    for (std::size_t start = 0; start < source.size(); start += step) {
        const std::size_t len = std::min(window, source.size() - start);
        if (len == 0) {
            break;
        }

        Chunk chunk;
        chunk.content = std::string(source.substr(start, len));
        chunk.start_line = countLines(source.substr(0, start)) + 1;
        chunk.end_line = chunk.start_line + countLines(chunk.content) - 1;
        chunk.metadata.source = std::string(source_path);
        chunk.metadata.document_type = "text";
        chunk.metadata.element_type = "text_window";
        chunks.push_back(std::move(chunk));

        if (start + len >= source.size()) {
            break;
        }
    }

    return chunks;
}

bool SlidingWindowChunker::canParse(std::string_view /*source*/,
                                    std::string_view /*source_path*/) const {
    return true;
}

} // namespace kb::chunking
