#include "kb/chunking/code_chunker.hpp"

#include "languages/code_language_strategy.hpp"
#include "ts_utils.hpp"
#include "uuid.hpp"

#include <tree_sitter/api.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kb::chunking {
namespace {

std::size_t nonWhitespaceSize(std::string_view text) {
    std::size_t n = 0;
    for (unsigned char c : text) {
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != '\f' && c != '\v') {
            ++n;
        }
    }
    return n;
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
    bool attach_to_definition = false; // when leader, may absorb into following def
};

std::size_t nodeNws(std::string_view source, TSNode node, const CodeLanguageStrategy& lang) {
    const auto sp = lang.nodeSpan(source, node);
    return nonWhitespaceSize(ts::sliceText(source, sp.start_byte, sp.end_byte));
}

Unit makeUnitFromNode(std::string_view source, TSNode node,
                      const std::vector<std::string> &scope,
                      bool inContainerContext,
                      const CodeLanguageStrategy& lang) {
    Unit u;
    const auto sp = lang.nodeSpan(source, node);
    u.start_byte = sp.start_byte;
    u.end_byte = sp.end_byte;
    u.start_line = sp.start_line;
    u.end_line = sp.end_line;
    u.element_type = lang.elementType(source, node);
    u.name = lang.nodeName(source, node);
    u.scope_hierarchy = scope;
    u.is_preproc = lang.isPreproc(node);
    u.is_definition = !u.is_preproc;
    // Preproc/import leaders follow language policy (C++ attaches, Python does not).
    u.attach_to_definition = lang.attachLeadersToDefinition() && u.is_preproc;
    u.nws = nonWhitespaceSize(sliceSource(source, u.start_byte, u.end_byte));

    // Qualify method names when inside a container scope.
    if (inContainerContext && lang.isFunctionDef(node)) {
        u.name = lang.qualifyName(u.name, scope, inContainerContext);
    }
    u.leaf_hierarchy = u.name;

    // Comments are chunked as normal units but should attach to the following
    // definition so they stay with the code they document.
    if (!u.is_preproc && lang.elementType(source, node) == "comment") {
        u.is_preproc = true;
        u.is_definition = false;
        u.attach_to_definition = true;
        // keep name/hierarchy empty
        u.name.clear();
        u.leaf_hierarchy.clear();
    }
    return u;
}

void collectUnits(std::string_view source, TSNode node,
                  const std::vector<std::string> &scope,
                  std::size_t maxChunkSize,
                  std::vector<Unit> &out,
                  bool inContainerContext,
                  const CodeLanguageStrategy& lang);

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

std::vector<Unit> greedyMerge(std::string_view source, std::vector<Unit> units,
                              std::size_t maxChunkSize, bool attachLeadersToDefinition) {
    std::vector<Unit> merged;
    std::size_t i = 0;
    while (i < units.size()) {
        Unit cur = units[i++];

        // If it's a preproc/attachable leader unit, try to absorb into following definition.
        if (cur.is_preproc) {
            auto isCommentLeader = [&](const Unit& u) {
                return u.attach_to_definition && u.element_type == "comment";
            };
            auto nextIsDef = [&](std::size_t idx) {
                return idx < units.size() && units[idx].is_definition;
            };
            auto isDocCommentLeader = [&](std::size_t idx) {
                return idx < units.size() && isCommentLeader(units[idx]) && nextIsDef(idx + 1);
            };

            // Bundle contiguous leader units first (same scope and same attachability).
            while (i < units.size() && units[i].is_preproc) {
                if (units[i].scope_hierarchy != cur.scope_hierarchy) break;
                if (units[i].attach_to_definition != cur.attach_to_definition) break;
                // Don't swallow a doc comment (comment leader followed by a def) into a
                // preceding leader block (e.g. module comment/imports). Keep it for the def.
                if (isDocCommentLeader(i)) break;
                const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                if (combined > maxChunkSize && cur.end_byte > cur.start_byte) break;
                Unit next = units[i++];
                // merge leader metadata: keep first element_type, join names
                // but prefer a non-comment leader type over a comment leader type.
                if (cur.element_type == "comment" && next.element_type != "comment") {
                    cur.element_type = next.element_type;
                }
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
            // Merge an attachable leading comment into a following non-comment leader run
            // (e.g. Python module comment + imports) to avoid orphan comment chunks.
            if (isCommentLeader(cur) && i < units.size() && units[i].is_preproc &&
                !isCommentLeader(units[i]) && units[i].scope_hierarchy == cur.scope_hierarchy) {
                const std::size_t combined0 = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                if (combined0 <= maxChunkSize || cur.end_byte == cur.start_byte) {
                    Unit next = units[i++];
                    next.start_byte = cur.start_byte;
                    next.start_line = cur.start_line;
                    next.nws = combined0;
                    cur = next;
                    // continue bundling the rest of the same-attachability leader run
                    while (i < units.size() && units[i].is_preproc &&
                           units[i].attach_to_definition == cur.attach_to_definition &&
                           units[i].scope_hierarchy == cur.scope_hierarchy) {
                        if (isDocCommentLeader(i)) break;
                        const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                        if (combined > maxChunkSize && cur.end_byte > cur.start_byte) break;
                        Unit n2 = units[i++];
                        if (cur.element_type == "comment" && n2.element_type != "comment") {
                            cur.element_type = n2.element_type;
                        }
                        cur.end_byte = n2.end_byte;
                        cur.end_line = n2.end_line;
                        cur.nws = combined;
                        if (!n2.name.empty()) {
                            if (!cur.name.empty()) cur.name += "|" + n2.name;
                            else cur.name = n2.name;
                            if (!cur.leaf_hierarchy.empty()) cur.leaf_hierarchy += "|" + n2.leaf_hierarchy;
                            else cur.leaf_hierarchy = n2.leaf_hierarchy;
                        }
                    }
                }
            }
            auto scopeCompatible = [](const std::vector<std::string>& leaderScope,
                                      const std::vector<std::string>& defScope) {
                // Allow same-scope attachment, or a top-level leader attaching to a
                // namespaced definition (e.g. file comment/include before namespace).
                return leaderScope == defScope || leaderScope.empty();
            };
            // Optionally absorb into following definition if it fits (C/C++ preproc/comment behavior).
            if (cur.attach_to_definition && i < units.size() && units[i].is_definition &&
                scopeCompatible(cur.scope_hierarchy, units[i].scope_hierarchy)) {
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
                // If an attachable leader (e.g. module comment + imports) is followed by a
                // doc comment leader which attaches to a def, try to absorb the whole group
                // (leader + doc comment + def) when it fits.
                if (cur.attach_to_definition && i + 1 < units.size() && units[i].is_preproc &&
                    units[i].attach_to_definition && units[i + 1].is_definition &&
                    scopeCompatible(cur.scope_hierarchy, units[i + 1].scope_hierarchy) &&
                    scopeCompatible(units[i].scope_hierarchy, units[i + 1].scope_hierarchy)) {
                    const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i + 1].end_byte));
                    if (combined <= maxChunkSize) {
                        Unit doc = units[i++];
                        Unit def = units[i++];
                        // absorb doc comment into def, then absorb cur leader block into that def
                        Unit defWithDoc = absorbPreprocIntoDef(doc, def, source);
                        cur = absorbPreprocIntoDef(cur, defWithDoc, source);
                        // fall through to def-packing loop below
                    } else {
                        // can't fit the whole group; emit leader block and let doc+def be handled next
                        merged.push_back(cur);
                        continue;
                    }
                } else {
                // If an attachable leader (e.g. a module comment) can't attach to a def but
                // is followed by a non-attachable leader (e.g. Python imports), merge into that
                // leader so we don't emit an orphan comment chunk.
                if (cur.attach_to_definition && i < units.size() && units[i].is_preproc &&
                    !units[i].attach_to_definition && units[i].scope_hierarchy == cur.scope_hierarchy) {
                    const std::size_t combined = nonWhitespaceSize(sliceSource(source, cur.start_byte, units[i].end_byte));
                    if (combined <= maxChunkSize || cur.end_byte == cur.start_byte) {
                        Unit next = units[i++];
                        next.start_byte = cur.start_byte;
                        next.start_line = cur.start_line;
                        next.nws = combined;
                        // keep next's (import) metadata/attachability
                        merged.push_back(next);
                        continue;
                    }
                }
                // No following def to absorb into: if this is a trailing attachable comment,
                // merge it into the previous definition when possible to avoid orphan chunks.
                if (cur.attach_to_definition && !merged.empty() && merged.back().is_definition &&
                    scopeCompatible(cur.scope_hierarchy, merged.back().scope_hierarchy)) {
                    const std::size_t combined = nonWhitespaceSize(sliceSource(source, merged.back().start_byte, cur.end_byte));
                    if (combined <= maxChunkSize) {
                        merged.back() = makeMergedUnit(merged.back(), cur, source);
                        continue;
                    }
                }
                // Emit leader/import chunk as its own (possibly merged) unit.
                merged.push_back(cur);
                continue;
                }
            }
        }

        // Definition unit: greedily pack with following definition units of same scope.
        while (i < units.size() && units[i].is_definition) {
            // Don't merge across different scope prefixes.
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
                            bool inContainerContext,
                            const CodeLanguageStrategy& lang);

void collectUnits(std::string_view source, TSNode node,
                  const std::vector<std::string> &scope,
                  std::size_t maxChunkSize,
                  std::vector<Unit> &out,
                  bool inContainerContext,
                  const CodeLanguageStrategy& lang) {
    std::vector<Unit> locals;
    collectUnitsRaw(source, node, scope, maxChunkSize, locals, inContainerContext, lang);
    auto merged = greedyMerge(source, std::move(locals), maxChunkSize, lang.attachLeadersToDefinition());
    out.insert(out.end(), merged.begin(), merged.end());
}

static void collectUnitsRaw(std::string_view source, TSNode node,
                            const std::vector<std::string> &scope,
                            std::size_t maxChunkSize,
                            std::vector<Unit> &locals,
                            bool inContainerContext,
                            const CodeLanguageStrategy& lang) {
    auto kids = ts::namedChildren(node);

    for (const auto &k : kids) {
        if (lang.isIgnored(k)) continue;

        if (lang.isNamespace(k)) {
            std::vector<std::string> newScope = scope;
            newScope.push_back(lang.scopeName(source, k));
            TSNode body = lang.bodyNode(k);
            if (!ts_node_is_null(body)) {
                std::vector<Unit> nsUnits;
                collectUnitsRaw(source, body, newScope, maxChunkSize, nsUnits, false, lang);

                // Note: do NOT pull trailing leaders from the outer scope into the namespace.
                // A comment/leader at the end of a namespace belongs to the outer scope, not the
                // next definition inside the namespace.
                nsUnits = greedyMerge(source, std::move(nsUnits), maxChunkSize, lang.attachLeadersToDefinition());

                locals.insert(locals.end(), nsUnits.begin(), nsUnits.end());
            }
            continue;
        }

        if (lang.isContainer(k)) {
            const std::size_t sz = nodeNws(source, k, lang);
            TSNode body = lang.bodyNode(k);

            if (lang.shouldSplitContainer(k, body, sz, maxChunkSize)) {
                // Split: recurse into body, emit member defs as units in container scope.
                std::vector<std::string> containerScope = scope;
                const std::string nm = lang.nodeName(source, k);
                if (!nm.empty()) containerScope.push_back(nm);
                std::vector<Unit> memberUnits;
                collectUnitsRaw(source, body, containerScope, maxChunkSize, memberUnits, true, lang);
                memberUnits = greedyMerge(source, std::move(memberUnits), maxChunkSize, lang.attachLeadersToDefinition());
                locals.insert(locals.end(), memberUnits.begin(), memberUnits.end());
                continue;
            }

            // Keep whole (possibly absorbable by preproc later).
            locals.push_back(makeUnitFromNode(source, k, scope, false, lang));
            continue;
        }

        if (lang.isFunctionDef(k)) {
            const std::size_t sz = nodeNws(source, k, lang);
            if (sz > maxChunkSize) {
                TSNode body = lang.functionSplitBody(k);
                if (!ts_node_is_null(body)) {
                    auto stmts = ts::namedChildren(body);
                    std::vector<std::string> fnScope = scope;
                    std::string nm = lang.nodeName(source, k);
                    // qualify if in container
                    std::string qname = lang.qualifyName(nm, scope, inContainerContext);
                    if (!qname.empty()) fnScope.push_back(qname);

                    std::size_t idx = 0;
                    while (idx < stmts.size()) {
                        std::size_t j = idx;
                        const auto firstSpan = lang.nodeSpan(source, stmts[idx]);
                        std::size_t startB = firstSpan.start_byte;
                        std::size_t startL = firstSpan.start_line;
                        std::size_t endB = firstSpan.end_byte;
                        std::size_t endL = firstSpan.end_line;
                        std::size_t acc = nodeNws(source, stmts[idx], lang);
                        ++j;
                        while (j < stmts.size()) {
                            const std::size_t ssz = nodeNws(source, stmts[j], lang);
                            if (acc + ssz > maxChunkSize) break;
                            acc += ssz;
                            const auto s = lang.nodeSpan(source, stmts[j]);
                            endB = s.end_byte;
                            endL = s.end_line;
                            ++j;
                        }
                        Unit u;
                        u.start_byte = startB; u.end_byte = endB;
                        u.start_line = startL; u.end_line = endL;
                        u.element_type = lang.elementType(source, k);
                        u.name = qname;
                        u.scope_hierarchy = scope;
                        u.leaf_hierarchy = qname;
                        u.nws = acc;
                        u.is_definition = true;
                        locals.push_back(u);
                        idx = j;
                    }
                    if (stmts.empty()) {
                        locals.push_back(makeUnitFromNode(source, k, scope, inContainerContext, lang));
                    }
                    continue;
                }
            }
            locals.push_back(makeUnitFromNode(source, k, scope, inContainerContext, lang));
            continue;
        }

        // Skip member/non-semantic declarations when splitting a container body.
        if (inContainerContext && lang.skipInContainer(k)) {
            continue;
        }

        // Preproc and other top-level nodes (function declarations, etc.)
        locals.push_back(makeUnitFromNode(source, k, scope, inContainerContext, lang));
    }
}

} // namespace

CodeChunker::CodeChunker(Config config) : config_(config) {}

bool CodeChunker::canParse(std::string_view source,
                           std::string_view /*source_path*/) const {
    auto lang = makeCodeLanguageStrategy(config_.language);
    if (!lang) return false;

    TSParser *parser = ts_parser_new();
    if (!parser) return false;
    ts_parser_set_language(parser, lang->tsLanguage());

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

    auto lang = makeCodeLanguageStrategy(config_.language);
    if (!lang) return result;

    TSParser *parser = ts_parser_new();
    if (!parser) return result;
    ts_parser_set_language(parser, lang->tsLanguage());

    TSTree *tree = ts_parser_parse_string(parser, nullptr, source.data(),
                                          static_cast<uint32_t>(source.size()));
    if (!tree) {
        ts_parser_delete(parser);
        return result;
    }

    TSNode root = ts_tree_root_node(tree);

    std::vector<Unit> units;
    collectUnits(source, root, {}, config_.max_chunk_size, units, false, *lang);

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
        c.metadata.language = std::string(lang->languageName());
        c.parent_id = "";

        // Build hierarchy: scope prefix + leaf (leaf may be pipe-joined for merged units)
        std::vector<std::string> hier = u.scope_hierarchy;
        if (!u.leaf_hierarchy.empty()) {
            // split leaf_hierarchy by '|'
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
