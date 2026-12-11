#pragma once

#include <tree_sitter/api.h>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kb::chunking::ts {

struct Span {
    std::size_t start_byte = 0;
    std::size_t end_byte = 0;
    std::size_t start_line = 0; // 1-based
    std::size_t end_line = 0;   // 1-based, inclusive
};

inline std::string nodeType(TSNode node) {
    const char *t = ts_node_type(node);
    return t ? std::string(t) : std::string();
}

// Basic span from tree-sitter node positions (no language-specific adjustments).
inline Span nodeSpan(TSNode node) {
    Span s;
    s.start_byte = ts_node_start_byte(node);
    s.end_byte = ts_node_end_byte(node);
    s.start_line = static_cast<std::size_t>(ts_node_start_point(node).row) + 1;
    s.end_line = static_cast<std::size_t>(ts_node_end_point(node).row) + 1;
    return s;
}

inline std::vector<TSNode> namedChildren(TSNode node) {
    std::vector<TSNode> out;
    const uint32_t count = ts_node_named_child_count(node);
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        out.push_back(ts_node_named_child(node, i));
    }
    return out;
}

inline TSNode childByField(TSNode node, const char *name) {
    return ts_node_child_by_field_name(
        node, name, static_cast<uint32_t>(std::char_traits<char>::length(name)));
}

inline std::string_view sliceText(std::string_view source, std::size_t start_byte, std::size_t end_byte) {
    if (start_byte >= source.size()) return {};
    const std::size_t end = std::min(end_byte, source.size());
    if (end <= start_byte) return {};
    return source.substr(start_byte, end - start_byte);
}

inline std::string trimCopy(std::string_view s) {
    std::size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' ||
                            s[b] == '\r' || s[b] == '\f' || s[b] == '\v')) {
        ++b;
    }
    std::size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' ||
                     s[e - 1] == '\r' || s[e - 1] == '\f' || s[e - 1] == '\v')) {
        --e;
    }
    return std::string(s.substr(b, e - b));
}

} // namespace kb::chunking::ts
