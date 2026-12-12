#include "cpp_language_strategy.hpp"
#include "python_language_strategy.hpp"

#include "ts_utils.hpp"

#include <tree_sitter/api.h>

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

extern "C" const TSLanguage *tree_sitter_cpp();

namespace kb::chunking {
namespace {

using ts::childByField;
using ts::namedChildren;
using ts::nodeType;
using ts::trimCopy;

// C++-aware span (kept local to C++ strategy): extends type specifiers to
// include a trailing ';' and normalizes an end point reported on the next
// line's column 0.
ts::Span cppNodeSpan(std::string_view source, TSNode node) {
  ts::Span s = ts::nodeSpan(node);

  const std::string t = nodeType(node);
  if (t == "class_specifier" || t == "struct_specifier" ||
      t == "union_specifier" || t == "enum_specifier") {
    std::size_t end = s.end_byte;
    while (end < source.size() && (source[end] == ' ' || source[end] == '\t'))
      ++end;
    if (end < source.size() && source[end] == ';') {
      s.end_byte = end + 1;
    }
  }

  // If end point is column 0 on a following line, treat end_line as previous
  // line. Mirrors the original behavior (only when the span actually ended with
  // a line break).
  if (s.end_line > s.start_line && ts_node_end_point(node).column == 0) {
    const char last = (s.end_byte > 0 && s.end_byte <= source.size())
                          ? source[s.end_byte - 1]
                          : '\0';
    if (last == '\n' || last == '\r') {
      s.end_line -= 1;
    }
  }
  return s;
}

std::string textOfCpp(std::string_view source, TSNode node) {
  const auto sp = cppNodeSpan(source, node);
  return trimCopy(ts::sliceText(source, sp.start_byte, sp.end_byte));
}

bool isPreprocNodeType(const std::string &t) {
  return t == "preproc_include" || t == "preproc_def" ||
         t == "preproc_function_def" || t == "preproc_call" ||
         t == "preproc_if" || t == "preproc_ifdef" || t == "preproc_else" ||
         t == "preproc_elif";
}

std::string extractCppName(std::string_view source, TSNode node) {
  const std::string type = nodeType(node);

  if (type == "function_definition") {
    TSNode decl = childByField(node, "declarator");
    if (ts_node_is_null(decl))
      return {};
    // walk to find identifier/qualified_identifier
    std::vector<TSNode> stack{decl};
    std::string best;
    while (!stack.empty()) {
      TSNode n = stack.back();
      stack.pop_back();
      const std::string nt = nodeType(n);
      if (nt == "qualified_identifier")
        return textOfCpp(source, n);
      if (nt == "identifier" || nt == "field_identifier" ||
          nt == "destructor_name" || nt == "operator_name") {
        if (best.empty())
          best = textOfCpp(source, n);
      }
      if (nt == "function_declarator") {
        TSNode inner = childByField(n, "declarator");
        if (!ts_node_is_null(inner)) {
          stack.clear();
          stack.push_back(inner);
          continue;
        }
      }
      auto kids = namedChildren(n);
      for (auto it = kids.rbegin(); it != kids.rend(); ++it)
        stack.push_back(*it);
    }
    return best;
  }

  if (type == "class_specifier" || type == "struct_specifier" ||
      type == "union_specifier" || type == "enum_specifier") {
    TSNode nameNode = childByField(node, "name");
    if (!ts_node_is_null(nameNode))
      return textOfCpp(source, nameNode);
    auto kids = namedChildren(node);
    for (const auto &k : kids) {
      const std::string kt = nodeType(k);
      if (kt == "type_identifier" || kt == "identifier")
        return textOfCpp(source, k);
    }
    return {};
  }

  if (type == "declaration") {
    TSNode decl = childByField(node, "declarator");
    if (ts_node_is_null(decl))
      return {};
    // find function_declarator first
    std::vector<TSNode> stack{decl};
    TSNode funcDecl;
    while (!stack.empty()) {
      TSNode n = stack.back();
      stack.pop_back();
      if (nodeType(n) == "function_declarator") {
        funcDecl = n;
        break;
      }
      auto kids = namedChildren(n);
      for (auto it = kids.rbegin(); it != kids.rend(); ++it)
        stack.push_back(*it);
    }
    TSNode target = ts_node_is_null(funcDecl) ? decl : funcDecl;
    TSNode inner = childByField(target, "declarator");
    if (ts_node_is_null(inner)) {
      // maybe direct
      inner = target;
    }
    std::vector<TSNode> st{inner};
    while (!st.empty()) {
      TSNode n = st.back();
      st.pop_back();
      const std::string nt = nodeType(n);
      if (nt == "qualified_identifier" || nt == "identifier" ||
          nt == "field_identifier" || nt == "destructor_name" ||
          nt == "operator_name") {
        return textOfCpp(source, n);
      }
      auto kids = namedChildren(n);
      for (auto it = kids.rbegin(); it != kids.rend(); ++it)
        st.push_back(*it);
    }
    return {};
  }

  if (type == "preproc_def" || type == "preproc_function_def") {
    TSNode nameNode = childByField(node, "name");
    if (!ts_node_is_null(nameNode))
      return textOfCpp(source, nameNode);
  }

  return {};
}

} // namespace

std::string_view CppLanguageStrategy::languageName() const { return "cpp"; }

const TSLanguage *CppLanguageStrategy::tsLanguage() const {
  return tree_sitter_cpp();
}

ts::Span CppLanguageStrategy::nodeSpan(std::string_view source,
                                       TSNode node) const {
  return cppNodeSpan(source, node);
}

std::string CppLanguageStrategy::elementType(std::string_view /*source*/,
                                             TSNode node) const {
  const std::string type = nodeType(node);
  if (type == "preproc_call")
    return "preproc_directive";
  return type;
}

// Keep comments/access specifiers as chunkable units (do not ignore).
bool CppLanguageStrategy::isIgnored(TSNode /*node*/) const { return false; }

bool CppLanguageStrategy::isPreproc(TSNode node) const {
  const std::string t = nodeType(node);
  // Keep preprocessor directives as leaders (attach to following definition).
  // Comments are NOT treated as leaders: they are emitted as normal units so
  // they remain chunked but don't steal/alter definition metadata.
  return isPreprocNodeType(t);
}

bool CppLanguageStrategy::isNamespace(TSNode node) const {
  return nodeType(node) == "namespace_definition";
}

bool CppLanguageStrategy::isContainer(TSNode node) const {
  const std::string t = nodeType(node);
  return t == "class_specifier" || t == "struct_specifier" ||
         t == "union_specifier" || t == "enum_specifier";
}

bool CppLanguageStrategy::isFunctionDef(TSNode node) const {
  return nodeType(node) == "function_definition";
}

std::string CppLanguageStrategy::scopeName(std::string_view source,
                                           TSNode node) const {
  TSNode nameNode = childByField(node, "name");
  if (ts_node_is_null(nameNode)) {
    auto kids = namedChildren(node);
    for (const auto &k : kids) {
      const std::string kt = nodeType(k);
      if (kt == "namespace_identifier" || kt == "identifier" ||
          kt == "nested_namespace_specifier") {
        return textOfCpp(source, k);
      }
    }
    return "(anonymous namespace)";
  }
  return textOfCpp(source, nameNode);
}

std::string CppLanguageStrategy::nodeName(std::string_view source,
                                          TSNode node) const {
  return extractCppName(source, node);
}

TSNode CppLanguageStrategy::bodyNode(TSNode node) const {
  TSNode body = childByField(node, "body");
  if (!ts_node_is_null(body))
    return body;
  for (const auto &c : namedChildren(node)) {
    const std::string ct = nodeType(c);
    if (ct == "declaration_list" || ct == "field_declaration_list" ||
        ct == "enumerator_list") {
      return c;
    }
  }
  return body; // null
}

bool CppLanguageStrategy::shouldSplitContainer(TSNode /*container*/,
                                               TSNode body, std::size_t nws,
                                               std::size_t maxChunkSize) const {
  if (ts_node_is_null(body))
    return false;
  if (nws <= maxChunkSize)
    return false;
  for (const auto &c : namedChildren(body)) {
    if (nodeType(c) == "function_definition")
      return true;
  }
  return false;
}

bool CppLanguageStrategy::skipInContainer(TSNode node) const {
  const std::string kt = nodeType(node);
  // Skip non-definition member declarations; access_specifier is a structural
  // marker, not chunk content.
  return kt == "field_declaration" || kt == "alias_declaration" ||
         kt == "static_assert_declaration" || kt == "using_declaration" ||
         kt == "type_definition" || kt == "access_specifier";
}

TSNode CppLanguageStrategy::functionSplitBody(TSNode node) const {
  TSNode body = childByField(node, "body");
  if (!ts_node_is_null(body) && nodeType(body) == "compound_statement")
    return body;
  return TSNode{};
}

std::string
CppLanguageStrategy::qualifyName(std::string_view name,
                                 const std::vector<std::string> &scope,
                                 bool inContainerContext) const {
  if (!inContainerContext || scope.empty() || name.empty())
    return std::string(name);
  if (name.find("::") != std::string_view::npos)
    return std::string(name);
  return scope.back() + "::" + std::string(name);
}

std::unique_ptr<CodeLanguageStrategy>
makeCodeLanguageStrategy(std::string_view language) {
  if (language == "cpp" || language == "c++" || language == "cxx") {
    return std::make_unique<CppLanguageStrategy>();
  }
  if (language == "python" || language == "py") {
    return std::make_unique<PythonLanguageStrategy>();
  }
  return nullptr;
}

} // namespace kb::chunking
