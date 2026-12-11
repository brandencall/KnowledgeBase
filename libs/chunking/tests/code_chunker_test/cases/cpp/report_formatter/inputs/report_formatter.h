#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

#define REPORT_VERSION "1.0.0"
#define MAX_REPORT_ITEMS 100
#define REPORT_MIN(a, b) ((a) < (b) ? (a) : (b))

namespace kb::report {

struct ReportItem {
    std::string label;
    double value = 0.0;
};

class ReportFormatter {
public:
    explicit ReportFormatter(std::string title);

    void addItem(std::string label, double value);
    std::string render() const;
    std::size_t itemCount() const;

    const std::string& title() const;

private:
    std::string formatLine(const ReportItem& item) const;

    std::string title_;
    std::vector<ReportItem> items_;
};

std::string makeReportId(std::string_view prefix, std::size_t number);

} // namespace kb::report
