#include <algorithm>
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kb::ingest {

struct DocumentSection {
    std::string heading;
    std::string body;
    std::size_t line_number = 0;
};

class DocumentParser {
public:
    explicit DocumentParser(std::string source_name) : source_name_(std::move(source_name)) {}

    std::vector<DocumentSection> parse(std::string_view text) const {
        std::vector<DocumentSection> sections;
        DocumentSection current;
        current.heading = "Introduction";
        current.line_number = 1;

        std::size_t line_number = 0;
        std::string line;
        std::istringstream stream{std::string(text)};
        while (std::getline(stream, line)) {
            ++line_number;
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }

            if (isHeading(line)) {
                if (!current.body.empty() || current.heading != "Introduction") {
                    trimTrailingNewline(current.body);
                    sections.push_back(current);
                }
                current = DocumentSection{};
                current.heading = normalizeHeading(line);
                current.line_number = line_number;
                continue;
            }

            current.body += line;
            current.body += '\n';
        }

        if (!current.body.empty() || !sections.empty()) {
            trimTrailingNewline(current.body);
            sections.push_back(current);
        }
        return sections;
    }

    std::unordered_map<std::string, std::size_t> wordCounts(std::string_view text) const {
        std::unordered_map<std::string, std::size_t> counts;
        std::string token;
        token.reserve(32);

        auto flush = [&]() {
            if (token.empty()) {
                return;
            }
            ++counts[token];
            token.clear();
        };

        for (unsigned char ch : std::string(text)) {
            if (std::isalnum(ch) != 0) {
                token.push_back(static_cast<char>(std::tolower(ch)));
            } else {
                flush();
            }
        }
        flush();
        return counts;
    }

    std::string sourceName() const {
        return source_name_;
    }

private:
    static bool isHeading(const std::string& line) {
        if (line.size() < 3) {
            return false;
        }
        std::size_t level = 0;
        while (level < line.size() && line[level] == '#') {
            ++level;
        }
        return level > 0 && level <= 6 && level < line.size() && line[level] == ' ';
    }

    static std::string normalizeHeading(const std::string& line) {
        std::size_t pos = 0;
        while (pos < line.size() && line[pos] == '#') {
            ++pos;
        }
        while (pos < line.size() && line[pos] == ' ') {
            ++pos;
        }
        return line.substr(pos);
    }

    static void trimTrailingNewline(std::string& value) {
        while (!value.empty() && (value.back() == '\n' || value.back() == '\r')) {
            value.pop_back();
        }
    }

    std::string source_name_;
};

} // namespace kb::ingest
