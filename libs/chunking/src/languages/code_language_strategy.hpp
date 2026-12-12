#pragma once

#include "ts_utils.hpp"

#include <tree_sitter/api.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace kb::chunking {

class CodeLanguageStrategy {
public:
    virtual ~CodeLanguageStrategy() = default;

    virtual std::string_view languageName() const = 0;
    virtual const TSLanguage* tsLanguage() const = 0;

    // Span for a node. Default uses the generic tree-sitter span.
    virtual ts::Span nodeSpan(std::string_view /*source*/, TSNode node) const {
        return ts::nodeSpan(node);
    }

    // Normalized element type stored in chunk metadata.
    virtual std::string elementType(std::string_view /*source*/, TSNode node) const {
        return ts::nodeType(node);
    }

    virtual bool isIgnored(TSNode node) const = 0;
    virtual bool isPreproc(TSNode node) const = 0;
    virtual bool isNamespace(TSNode node) const = 0;
    virtual bool isContainer(TSNode node) const = 0;
    virtual bool isFunctionDef(TSNode node) const = 0;

    // Name of a namespace/scope node.
    virtual std::string scopeName(std::string_view source, TSNode node) const = 0;

    // Leaf name for a node (function, class, declaration, preproc, etc.).
    virtual std::string nodeName(std::string_view source, TSNode node) const = 0;

    // Body node for a namespace/container (declaration_list / field_declaration_list / etc.).
    virtual TSNode bodyNode(TSNode node) const = 0;

    // True when an oversized container should be split into its member definitions.
    virtual bool shouldSplitContainer(TSNode container, TSNode body,
                                      std::size_t nws, std::size_t maxChunkSize) const = 0;

    // When true, contiguous leader units (isPreproc) are absorbed into the following
    // definition when they fit within max_chunk_size (C/C++ preproc behavior).
    // When false, leader units are emitted as their own (merged) chunk(s).
    virtual bool attachLeadersToDefinition() const = 0;

    // Nodes to skip when recursing inside a container body.
    virtual bool skipInContainer(TSNode node) const = 0;

    // For an oversized function definition, return the body whose named children are split
    // into statement groups. Return a null TSNode when the function should not be split.
    virtual TSNode functionSplitBody(TSNode node) const = 0;

    // Qualify a function/method name when it appears inside a container scope.
    virtual std::string qualifyName(std::string_view name,
                                    const std::vector<std::string>& scope,
                                    bool inContainerContext) const = 0;
};

// Returns nullptr for unknown languages.
std::unique_ptr<CodeLanguageStrategy> makeCodeLanguageStrategy(std::string_view language);

} // namespace kb::chunking
