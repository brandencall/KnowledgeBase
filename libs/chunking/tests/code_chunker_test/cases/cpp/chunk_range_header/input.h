#pragma once

#include <cstddef>
#include <optional>
#include <string>
#include <utility>

namespace kb::chunking {

// Represents a 1-based, inclusive line range within a source document.
struct ChunkRange {
  std::size_t start_line = 0;
  std::size_t end_line = 0;

  std::size_t lineCount() const {
    if (end_line < start_line) {
      return 0;
    }
    return end_line - start_line + 1;
  }

  bool isEmpty() const {
    return start_line == 0 || end_line == 0 || end_line < start_line;
  }

  bool contains(std::size_t line) const {
    if (isEmpty()) {
      return false;
    }
    return line >= start_line && line <= end_line;
  }

  std::optional<ChunkRange> overlap(const ChunkRange &other) const {
    if (isEmpty() || other.isEmpty()) {
      return std::nullopt;
    }

    const std::size_t start = std::max(start_line, other.start_line);
    const std::size_t end = std::min(end_line, other.end_line);
    if (end < start) {
      return std::nullopt;
    }
    return ChunkRange{start, end};
  }

  std::string toString() const {
    return std::to_string(start_line) + ":" + std::to_string(end_line);
  }
};

} // namespace kb::chunking
