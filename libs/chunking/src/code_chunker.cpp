#include "kb/chunking/code_chunker.hpp"

#include <tree_sitter/api.h>

#include <uuid/uuid.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

extern "C" const TSLanguage *tree_sitter_cpp();

namespace kb::chunking {
namespace {

std::string makeUuid() {
    uuid_t id{};
    uuid_generate_random(id);
    char buf[37] = {};
    uuid_unparse_lower(id, buf);
    return std::string(buf);
}

std::size_t nonWhitespaceSize(std::string_view text) {
    std::size_t n = 0;
    for (unsigned char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != '\v') {
            ++n;
        }
    }
    return n;
}

struct Span {
    std::size_t start_byte = 0;
    std::size_t end_byte = 0;
    std::size_t start_line = 0; // 1-based
    std::size_t end_line = 0;   // 1-based, inclusive
};

std::string nodeType(TSNode node) {
    const char *t = ts_node_type(node);
    return t ? std::string(t) : std::string();
}

Span nodeSpan(std::string_view source, TSNode node) {
    Span s;
    s.start_byte = ts_node_start_byte(node);
    s.end_byte = ts_node_end_byte(node);
    s.start_line = static_cast<std::size_t>(ts_node_start_point(node).row) + 1;
    s.end_line = static_cast<std::size_t>(ts_node_end_point(node).row) + 1;

    // Some type specifiers may miss trailing ';' in the node span; extend to include it.
    const std::string t = nodeType(node);
    if (t == "class_specifier" || t == "struct_specifier" || t == "union_specifier" ||
        t == "enum_specifier") {
        std::size_t end = s.end_byte;
        while (end < source.size() && (source[end] == ' ' || source[end] == '\t')) ++end;
        if (end < source.size() && source[end] == ';') {
            s.end_byte = end + 1;
        }
    }

    // If end point is column 0 on a following line, treat end_line as previous line.
    if (s.end_line > s.start_line && ts_node_end_point(node).column == 0) {
        const char last = (s.end_byte > 0 && s.end_byte <= source.size()) ? source[s.end_byte - 1] : '\0';
        if (last == '\n' || last == '\r') {
            s.end_line -= 1;
        }
    }
    return s;
}

static inline std::string trimCopy(std::string_view s) {
    std::size_t b = 0;
    while (b < s.size() && (s[b] == ' ' || s[b] == '\t' || s[b] == '\n' || s[b] == '\r' || s[b] == '\f' || s[b] == '\v')) ++b;
    std::size_t e = s.size();
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\n' || s[e - 1] == '\r' || s[e - 1] == '\f' || s[e - 1] == '\v')) --e;
    return std::string(s.substr(b, e - b));
}

std::string_view nodeText(std::string_view source, TSNode node) {
    const auto sp = nodeSpan(source, node);
    if (sp.start_byte >= source.size()) return {};
    const std::size_t start = sp.start_byte;
    const std::size_t end = std::min(sp.end_byte, source.size());
    if (end <= start) return {};
    return source.substr(start, end - start);
}

std::string textOf(std::string_view source, TSNode node) {
    return trimCopy(nodeText(source, node));
}

std::vector<TSNode> namedChildren(TSNode node) {
    std::vector<TSNode> out;
    const uint32_t count = ts_node_named_child_count(node);
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        out.push_back(ts_node_named_child(node, i));
    }
    return out;
}

TSNode childByField(TSNode node, const char *name) {
    return ts_node_child_by_field_name(node, name, static_cast<uint32_t>(std::char_traits<char>::length(name)));
}

std::string sliceSource(std::string_view source, std::size_t start_byte, std::size_t end_byte) {
    if (start_byte >= source.size()) return {};
    const std::size_t start = start_byte;
    const std::size_t end = std::min(end_byte, source.size());
    if (end <= start) return {};
    // Trim a single trailing line break so chunk content represents exact source lines.
    std::size_t e = end;
    if (e > start && source[e - 1] == '\n') --e;
    if (e > start && source[e - 1] == '\r') --e;
    return std::string(source.substr(start, e - start));
}

std::string normalizedElementType(std::string_view /*source*/, TSNode node) {
    const std::string type = nodeType(node);
    if (type == "preproc_call") return "preproc_directive";
    return type;
}

bool isPreproc(TSNode node) {
    const std::string t = nodeType(node);
    return t == "preproc_include" || t == "preproc_def" || t == "preproc_function_def" ||
           t == "preproc_call" || t == "preproc_if" || t == "preproc_ifdef" ||
           t == "preproc_else" || t == "preproc_elif";
}

bool isNamespace(TSNode node) { return nodeType(node) == "namespace_definition"; }

std::string namespaceName(std::string_view source, TSNode node) {
    TSNode nameNode = childByField(node, "name");
    if (ts_node_is_null(nameNode)) {
        auto kids = namedChildren(node);
        for (const auto &k : kids) {
            const std::string kt = nodeType(k);
            if (kt == "namespace_identifier" || kt == "identifier" || kt == "nested_namespace_specifier") {
                return textOf(source, k);
            }
        }
        return "(anonymous namespace)";
    }
    return textOf(source, nameNode);
}

std::string extractName(std::string_view source, TSNode node) {
    const std::string type = nodeType(node);

    if (type == "function_definition") {
        TSNode decl = childByField(node, "declarator");
        if (ts_node_is_null(decl)) return {};
        // walk to find identifier/qualified_identifier
        std::vector<TSNode> stack{decl};
        std::string best;
        while (!stack.empty()) {
            TSNode n = stack.back();
            stack.pop_back();
            const std::string nt = nodeType(n);
            if (nt == "qualified_identifier") return textOf(source, n);
            if (nt == "identifier" || nt == "field_identifier" || nt == "destructor_name" ||
                nt == "operator_name") {
                if (best.empty()) best = textOf(source, n);
            }
            if (nt == "function_declarator") {
                TSNode inner = childByField(n, "declarator");
                if (!ts_node_is_null(inner)) { stack.clear(); stack.push_back(inner); continue; }
            }
            auto kids = namedChildren(n);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
        }
        return best;
    }

    if (type == "class_specifier" || type == "struct_specifier" || type == "union_specifier" ||
        type == "enum_specifier") {
        TSNode nameNode = childByField(node, "name");
        if (!ts_node_is_null(nameNode)) return textOf(source, nameNode);
        auto kids = namedChildren(node);
        for (const auto &k : kids) {
            const std::string kt = nodeType(k);
            if (kt == "type_identifier" || kt == "identifier") return textOf(source, k);
        }
        return {};
    }

    if (type == "declaration") {
        TSNode decl = childByField(node, "declarator");
        if (ts_node_is_null(decl)) return {};
        // find function_declarator first
        std::vector<TSNode> stack{decl};
        TSNode funcDecl;
        while (!stack.empty()) {
            TSNode n = stack.back(); stack.pop_back();
            if (nodeType(n) == "function_declarator") { funcDecl = n; break; }
            auto kids = namedChildren(n);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) stack.push_back(*it);
        }
        TSNode target = ts_node_is_null(funcDecl) ? decl : funcDecl;
        TSNode inner = childByField(target, "declarator");
        if (ts_node_is_null(inner)) {
            // maybe direct
            inner = target;
        }
        std::vector<TSNode> st{inner};
        while (!st.empty()) {
            TSNode n = st.back(); st.pop_back();
            const std::string nt = nodeType(n);
            if (nt == "qualified_identifier" || nt == "identifier" || nt == "field_identifier" ||
                nt == "destructor_name" || nt == "operator_name") {
                return textOf(source, n);
            }
            auto kids = namedChildren(n);
            for (auto it = kids.rbegin(); it != kids.rend(); ++it) st.push_back(*it);
        }
        return {};
    }

    if (type == "preproc_def" || type == "preproc_function_def") {
        TSNode nameNode = childByField(node, "name");
        if (!ts_node_is_null(nameNode)) return textOf(source, nameNode);
    }

    return {};
}

std::size_t nodeNws(std::string_view source, TSNode node) {
    return nonWhitespaceSize(nodeText(source, node));
}

struct Unit {
    // Source span covered by this unit (may include absorbed preproc)
    std::size_t start_byte = 0;
    std::size_t end_byte = 0;
    std::size_t start_line = 0;
    std::size_t end_line = 0;
    // Metadata comes from the "primary" node (definition)
    std::string element_type;
    std::string name; // leaf/display name (possibly qualified like Class::method)
    std::vector<std::string> scope_hierarchy; // scope prefix (namespaces/classes)
    std::string leaf_hierarchy; // leaf to append for this unit
    std::size_t nws = 0;
    bool is_preproc = false;
    bool is_definition = false;
};

Unit makeUnitFromNode(std::string_view source, TSNode node,
                      const std::vector<std::string> &scope,
                      bool inClassContext) {
    Unit u;
    const auto sp = nodeSpan(source, node);
    u.start_byte = sp.start_byte;
    u.end_byte = sp.end_byte;
    u.start_line = sp.start_line;
    u.end_line = sp.end_line;
    u.element_type = normalizedElementType(source, node);
    u.name = extractName(source, node);
    u.scope_hierarchy = scope;
    u.is_preproc = isPreproc(node);
    u.is_definition = !u.is_preproc;
    u.nws = nonWhitespaceSize(sliceSource(source, u.start_byte, u.end_byte));

    // Qualify method names when inside class scope.
    if (inClassContext && nodeType(node) == "function_definition" && !scope.empty() && !u.name.empty()) {
        const std::string &className = scope.back();
        if (u.name.find("::") == std::string::npos) {
            u.name = className + "::" + u.name;
        }
    }
    u.leaf_hierarchy = u.name;
    return u;
}

void collectUnits(std::string_view source, TSNode node,
                  const std::vector<std::string> &scope,
                  std::size_t maxChunkSize,
                  std::vector<Unit> &out,
                  bool inClassContext);

Unit makeMergedUnit(const Unit &a, const Unit &b, std::string_view source) {
    Unit u = a;
    u.end_byte = b.end_byte;
    u.end_line = b.end_line;
    u.nws = nonWhitespaceSize(sliceSource(source, u.start_byte, u.end_byte));
    // Merge names/hierarchy leaves
    if (!b.name.empty()) {
        if (!u.name.empty()) u.name = u.name + "|" + b.name;
        else u.name = b.name;
    }
    if (!b.leaf_hierarchy.empty()) {
        if (!u.leaf_hierarchy.empty()) u.leaf_hierarchy = u.leaf_hierarchy + "|" + b.leaf_hierarchy;
        else u.leaf_hierarchy = b.leaf_hierarchy;
    }
    // keep element_type of a (primary)
    return u;
}

Unit absorbPreprocIntoDef(const Unit &preproc, const Unit &def, std::string_view source) {
    Unit u = def;
    u.start_byte = preproc.start_byte;
    u.start_line = preproc.start_line;
    u.nws = nonWhitespaceSize(sliceSource(source, u.start_byte, u.end_byte));
    // keep def metadata (name, type, scope, leaf)
    // but if def had no name, keep preproc name
    if (u.name.empty()) u.name = preproc.name;
    if (u.leaf_hierarchy.empty()) u.leaf_hierarchy = preproc.leaf_hierarchy;
    return u;
}

std::vector<Unit> greedyMerge(std::string_view source, std::vector<Unit> units, std::size_t maxChunkSize) {
    std::vector<Unit> merged;
    std::size_t i = 0;
    while (i < units.size()) {
        Unit cur = units[i++];

        // If it's a preproc unit, try to absorb into following definition.
        if (cur.is_preproc) {
            // Bundle contiguous preproc units first.
            while (i < units.size() && units[i].is_preproc) {
                const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                if (combined > maxChunkSize && cur.end_byte > cur.start_byte) break;
                Unit next = units[i++];
                // merge preproc metadata: keep first element_type, join names
                cur.end_byte = next.end_byte;
                cur.end_line = next.end_line;
                cur.nws = combined;
                if (!next.name.empty()) {
                    if (!cur.name.empty()) cur.name += "|" + next.name;
                    else cur.name = next.name;
                    if (!cur.leaf_hierarchy.empty()) cur.leaf_hierarchy += "|" + next.leaf_hierarchy;
                    else cur.leaf_hierarchy = next.leaf_hierarchy;
                }
            }
            // Try to absorb into following definition if it fits.
            if (i < units.size() && units[i].is_definition) {
                const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                if (combined <= maxChunkSize) {
                    Unit def = units[i++];
                    cur = absorbPreprocIntoDef(cur, def, source);
                    // fall through to def-packing loop below
                } else {
                    merged.push_back(cur);
                    continue;
                }
            } else {
                // No following def to absorb into; emit preproc as-is.
                merged.push_back(cur);
                continue;
            }
        }

        // Definition unit: greedily pack with following definition units of same scope.
        while (i < units.size() && units[i].is_definition) {
            // Don't merge across different scope prefixes (shouldn't happen in same list) or different kinds? 
            // Allow merging defs together (paper: greedy packing siblings).
            // But avoid merging when scopes differ.
            if (units[i].scope_hierarchy != cur.scope_hierarchy) break;
            const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
            if (combined > maxChunkSize) break;
            Unit next = units[i++];
            cur = makeMergedUnit(cur, next, source);
        }

        merged.push_back(cur);
    }
    return merged;
}

static void collectUnitsRaw(std::string_view source, TSNode node,
                            const std::vector<std::string> &scope,
                            std::size_t maxChunkSize,
                            std::vector<Unit> &locals,
                            bool inClassContext);

void collectUnits(std::string_view source, TSNode node,
                  const std::vector<std::string> &scope,
                  std::size_t maxChunkSize,
                  std::vector<Unit> &out,
                  bool inClassContext) {
    std::vector<Unit> locals;
    collectUnitsRaw(source, node, scope, maxChunkSize, locals, inClassContext);
    auto merged = greedyMerge(source, std::move(locals), maxChunkSize);
    out.insert(out.end(), merged.begin(), merged.end());
}

static void collectUnitsRaw(std::string_view source, TSNode node,
                            const std::vector<std::string> &scope,
                            std::size_t maxChunkSize,
                            std::vector<Unit> &locals,
                            bool inClassContext) {
    auto kids = namedChildren(node);

    for (const auto &k : kids) {
        const std::string kt = nodeType(k);
        if (kt == "comment" || kt == "access_specifier") continue;

        if (kt == "namespace_definition") {
            std::vector<std::string> newScope = scope;
            newScope.push_back(namespaceName(source, k));
            TSNode body = childByField(k, "body");
            if (ts_node_is_null(body)) {
                for (const auto &c : namedChildren(k)) {
                    if (nodeType(c) == "declaration_list") { body = c; break; }
                }
            }
            if (!ts_node_is_null(body)) {
                std::vector<Unit> nsUnits;
                collectUnitsRaw(source, body, newScope, maxChunkSize, nsUnits, false);

                if (!locals.empty() && locals.back().is_preproc && !nsUnits.empty()) {
                    // Prepend trailing preproc run so it can be absorbed into the first def
                    // inside the namespace, then greedily pack.
                    std::size_t preStart = locals.size();
                    while (preStart > 0 && locals[preStart - 1].is_preproc) --preStart;
                    std::vector<Unit> combined;
                    combined.insert(combined.end(), locals.begin() + static_cast<std::ptrdiff_t>(preStart), locals.end());
                    combined.insert(combined.end(), nsUnits.begin(), nsUnits.end());
                    locals.erase(locals.begin() + static_cast<std::ptrdiff_t>(preStart), locals.end());
                    nsUnits = greedyMerge(source, std::move(combined), maxChunkSize);
                } else {
                    nsUnits = greedyMerge(source, std::move(nsUnits), maxChunkSize);
                }

                locals.insert(locals.end(), nsUnits.begin(), nsUnits.end());
            }
            continue;
        }

        if (kt == "class_specifier" || kt == "struct_specifier" || kt == "union_specifier" ||
            kt == "enum_specifier") {
            const std::size_t sz = nodeNws(source, k);
            TSNode body = childByField(k, "body");
            if (ts_node_is_null(body)) {
                for (const auto &c : namedChildren(k)) {
                    const std::string ct = nodeType(c);
                    if (ct == "field_declaration_list" || ct == "enumerator_list") { body = c; break; }
                }
            }
            bool hasMethodDefs = false;
            if (!ts_node_is_null(body)) {
                for (const auto &c : namedChildren(body)) {
                    if (nodeType(c) == "function_definition") { hasMethodDefs = true; break; }
                }
            }

            if (!ts_node_is_null(body) && hasMethodDefs && sz > maxChunkSize) {
                // Split: recurse into body, emit methods as units in class scope.
                std::vector<std::string> classScope = scope;
                const std::string nm = extractName(source, k);
                if (!nm.empty()) classScope.push_back(nm);
                std::vector<Unit> methodUnits;
                collectUnitsRaw(source, body, classScope, maxChunkSize, methodUnits, true);
                methodUnits = greedyMerge(source, std::move(methodUnits), maxChunkSize);
                locals.insert(locals.end(), methodUnits.begin(), methodUnits.end());
                continue;
            }

            // Keep whole (possibly absorbable by preproc later).
            locals.push_back(makeUnitFromNode(source, k, scope, false));
            continue;
        }

        if (kt == "function_definition") {
            const std::size_t sz = nodeNws(source, k);
            if (sz > maxChunkSize) {
                // Split oversized function by statement groups.
                TSNode body = childByField(k, "body");
                if (!ts_node_is_null(body) && nodeType(body) == "compound_statement") {
                    auto stmts = namedChildren(body);
                    std::vector<std::string> fnScope = scope;
                    std::string nm = extractName(source, k);
                    // qualify if in class
                    std::string qname = nm;
                    if (inClassContext && !scope.empty() && !nm.empty() && nm.find("::") == std::string::npos) {
                        qname = scope.back() + "::" + nm;
                    }
                    if (!qname.empty()) fnScope.push_back(qname);

                    std::size_t idx = 0;
                    while (idx < stmts.size()) {
                        std::size_t j = idx;
                        std::size_t startB = nodeSpan(source, stmts[idx]).start_byte;
                        std::size_t startL = nodeSpan(source, stmts[idx]).start_line;
                        std::size_t endB = nodeSpan(source, stmts[idx]).end_byte;
                        std::size_t endL = nodeSpan(source, stmts[idx]).end_line;
                        std::size_t acc = nodeNws(source, stmts[idx]);
                        ++j;
                        while (j < stmts.size()) {
                            const std::size_t ssz = nodeNws(source, stmts[j]);
                            if (acc + ssz > maxChunkSize) break;
                            acc += ssz;
                            endB = nodeSpan(source, stmts[j]).end_byte;
                            endL = nodeSpan(source, stmts[j]).end_line;
                            ++j;
                        }
                        Unit u;
                        u.start_byte = startB; u.end_byte = endB;
                        u.start_line = startL; u.end_line = endL;
                        u.element_type = "function_definition";
                        u.name = qname;
                        u.scope_hierarchy = scope;
                        u.leaf_hierarchy = qname;
                        u.nws = acc;
                        u.is_definition = true;
                        locals.push_back(u);
                        idx = j;
                    }
                    if (stmts.empty()) {
                        locals.push_back(makeUnitFromNode(source, k, scope, inClassContext));
                    }
                    continue;
                }
            }
            locals.push_back(makeUnitFromNode(source, k, scope, inClassContext));
            continue;
        }

        // Skip member/non-semantic declarations when splitting a class body.
        if (inClassContext && (kt == "field_declaration" || kt == "alias_declaration" ||
            kt == "static_assert_declaration" || kt == "using_declaration" || kt == "type_definition")) {
            continue;
        }

        // Preproc and other top-level nodes (function declarations, etc.)
        locals.push_back(makeUnitFromNode(source, k, scope, inClassContext));
    }
}

} // namespace

CodeChunker::CodeChunker(Config config) : config_(config) {}

bool CodeChunker::canParse(std::string_view source,
                           std::string_view /*source_path*/) const {
    TSParser *parser = ts_parser_new();
    if (!parser) return false;
    ts_parser_set_language(parser, tree_sitter_cpp());

    TSTree *tree = ts_parser_parse_string(parser, nullptr, source.data(),
                                          static_cast<uint32_t>(source.size()));
    if (!tree) {
        ts_parser_delete(parser);
        return false;
    }
    TSNode root = ts_tree_root_node(tree);
    const bool ok = !ts_node_has_error(root);
    ts_tree_delete(tree);
    ts_parser_delete(parser);
    return ok;
}

std::vector<Chunk> CodeChunker::chunk(std::string_view source,
                                      std::string_view source_path) const {
    std::vector<Chunk> result;
    if (source.empty()) return result;

    TSParser *parser = ts_parser_new();
    if (!parser) return result;
    ts_parser_set_language(parser, tree_sitter_cpp());

    TSTree *tree = ts_parser_parse_string(parser, nullptr, source.data(),
                                          static_cast<uint32_t>(source.size()));
    if (!tree) {
        ts_parser_delete(parser);
        return result;
    }

    TSNode root = ts_tree_root_node(tree);

    std::vector<Unit> units;
    collectUnits(source, root, {}, config_.max_chunk_size, units, false);

    for (const auto &u : units) {
        Chunk c;
        c.id = makeUuid();
        c.content = sliceSource(source, u.start_byte, u.end_byte);
        c.start_line = u.start_line;
        c.end_line = u.end_line;
        c.metadata.source = std::string(source_path);
        c.metadata.document_type = "code";
        c.metadata.element_type = u.element_type;
        c.metadata.name = u.name;
        c.metadata.language = "cpp";
        c.parent_id = "";

        // Build hierarchy: scope prefix + leaf (leaf may be pipe-joined for merged units)
        std::vector<std::string> hier = u.scope_hierarchy;
        if (!u.leaf_hierarchy.empty()) {
            // split leaf_hierarchy by '|' but be mindful - names themselves don't contain '|' normally
            // but we joined with '|'. Also scope prefix is already in hier.
            // For merged units, leaf_hierarchy is like "a|b" and each corresponds to a name that should
            // be appended as a separate hierarchy element? 
            // Look at fixtures: "add|multiply" => hierarchy ["add","multiply"]
            // "kb::chunking|(anonymous namespace)|countLines|normalizeNewlines" => scope gave first two, leaf gave "countLines|normalizeNewlines"
            std::size_t start = 0;
            while (start <= u.leaf_hierarchy.size()) {
                auto pos = u.leaf_hierarchy.find('|', start);
                if (pos == std::string::npos) {
                    hier.push_back(u.leaf_hierarchy.substr(start));
                    break;
                }
                hier.push_back(u.leaf_hierarchy.substr(start, pos - start));
                start = pos + 1;
            }
        }
        c.metadata.hierarchy = std::move(hier);

        result.push_back(std::move(c));
    }

    ts_tree_delete(tree);
    ts_parser_delete(parser);
    return result;
}

} // namespace kb::chunking
