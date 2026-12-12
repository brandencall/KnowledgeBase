#pragma once

#include "code_language_strategy.hpp"

namespace kb::chunking {

class PythonLanguageStrategy final : public CodeLanguageStrategy {
public:
    std::string_view languageName() const override;
    const TSLanguage* tsLanguage() const override;

    ts::Span nodeSpan(std::string_view source, TSNode node) const override;
    std::string elementType(std::string_view source, TSNode node) const override;

    bool isIgnored(TSNode node) const override;
    bool isPreproc(TSNode node) const override;
    bool isNamespace(TSNode node) const override;
    bool isContainer(TSNode node) const override;
    bool isFunctionDef(TSNode node) const override;

    std::string scopeName(std::string_view source, TSNode node) const override;
    std::string nodeName(std::string_view source, TSNode node) const override;

    TSNode bodyNode(TSNode node) const override;
    bool shouldSplitContainer(TSNode container, TSNode body,
                              std::size_t nws, std::size_t maxChunkSize) const override;
    bool skipInContainer(TSNode node) const override;
    TSNode functionSplitBody(TSNode node) const override;
    std::string qualifyName(std::string_view name,
                            const std::vector<std::string>& scope,
                            bool inContainerContext) const override;

    bool attachLeadersToDefinition() const override { return true; }
};

} // namespace kb::chunking
