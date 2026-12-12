#include "python_language_strategy.hpp"

#include "ts_utils.hpp"

#include <tree_sitter/api.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

extern "C" const TSLanguage *tree_sitter_python();

namespace kb::chunking {
namespace {

using ts::childByField;
using ts::namedChildren;
using ts::nodeType;
using ts::trimCopy;

TSNode unwrapDecorated(TSNode node) {
    if (nodeType(node) == "decorated_definition") {
        for (const auto &c : namedChildren(node)) {
            const std::string t = nodeType(c);
            if (t == "function_definition" || t == "class_definition") {
                return c;
            }
        }
    }
    return node;
}

std::string textOf(std::string_view source, TSNode node) {
    const auto sp = ts::nodeSpan(node);
    return trimCopy(ts::sliceText(source, sp.start_byte, sp.end_byte));
}

std::string nameFromField(std::string_view source, TSNode node) {
    TSNode nameNode = childByField(node, "name");
    if (ts_node_is_null(nameNode)) return {};
    return textOf(source, nameNode);
}

bool isImportNode(const std::string &t) {
    return t == "future_import_statement" || t == "import_statement" ||
           t == "import_from_statement";
}

} // namespace

std::string_view PythonLanguageStrategy::languageName() const {
    return "python";
}

const TSLanguage *PythonLanguageStrategy::tsLanguage() const {
    return tree_sitter_python();
}

ts::Span PythonLanguageStrategy::nodeSpan(std::string_view /*source*/, TSNode node) const {
    return ts::nodeSpan(node);
}

std::string PythonLanguageStrategy::elementType(std::string_view /*source*/, TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    return nodeType(inner);
}

bool PythonLanguageStrategy::isIgnored(TSNode /*node*/) const {
    return false;
}

bool PythonLanguageStrategy::isPreproc(TSNode node) const {
    // Treat imports as leader units (like C/C++ preproc): contiguous imports
    // are merged and then greedily attached/merged with definitions by the
    // shared merge logic.
    return isImportNode(nodeType(node));
}

bool PythonLanguageStrategy::isNamespace(TSNode /*node*/) const {
    return false;
}

bool PythonLanguageStrategy::isContainer(TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    return nodeType(inner) == "class_definition";
}

bool PythonLanguageStrategy::isFunctionDef(TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    return nodeType(inner) == "function_definition";
}

std::string PythonLanguageStrategy::scopeName(std::string_view /*source*/, TSNode /*node*/) const {
    return {};
}

std::string PythonLanguageStrategy::nodeName(std::string_view source, TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    const std::string t = nodeType(inner);

    if (t == "function_definition" || t == "class_definition") {
        return nameFromField(source, inner);
    }

    // For imports/other nodes, no stable semantic name.
    return {};
}

TSNode PythonLanguageStrategy::bodyNode(TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    TSNode body = childByField(inner, "body");
    return body;
}

bool PythonLanguageStrategy::shouldSplitContainer(TSNode /*container*/, TSNode body,
                                                  std::size_t nws, std::size_t maxChunkSize) const {
    if (ts_node_is_null(body)) return false;
    if (nws <= maxChunkSize) return false;
    for (const auto &c : namedChildren(body)) {
        const TSNode inner = unwrapDecorated(c);
        if (nodeType(inner) == "function_definition") return true;
    }
    return false;
}

bool PythonLanguageStrategy::skipInContainer(TSNode /*node*/) const {
    return false;
}

TSNode PythonLanguageStrategy::functionSplitBody(TSNode node) const {
    const TSNode inner = unwrapDecorated(node);
    TSNode body = childByField(inner, "body");
    if (!ts_node_is_null(body) && nodeType(body) == "block") {
        return body;
    }
    return TSNode{};
}

std::string PythonLanguageStrategy::qualifyName(std::string_view name,
                                                const std::vector<std::string> &scope,
                                                bool inContainerContext) const {
    if (!inContainerContext || scope.empty() || name.empty()) {
        return std::string(name);
    }
    if (name.find('.') != std::string_view::npos) {
        return std::string(name);
    }
    return scope.back() + "." + std::string(name);
}

} // namespace kb::chunking
