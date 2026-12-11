#include "report_formatter.h"

#include <iomanip>
#include <sstream>
#include <utility>

#define REPORT_LINE_WIDTH 40
#define REPORT_JOIN(a, b) a##b

namespace kb::report {

ReportFormatter::ReportFormatter(std::string title) : title_(std::move(title)) {}

void ReportFormatter::addItem(std::string label, double value) {
    if (items_.size() >= MAX_REPORT_ITEMS) {
        return;
    }
    ReportItem item;
    item.label = std::move(label);
    item.value = value;
    items_.push_back(std::move(item));
}

std::string ReportFormatter::render() const {
    std::ostringstream out;
    out << "# " << title_ << " (v" << REPORT_VERSION << ")\n";
    for (const auto& item : items_) {
        out << formatLine(item) << "\n";
    }
    return out.str();
}

std::size_t ReportFormatter::itemCount() const {
    return items_.size();
}

const std::string& ReportFormatter::title() const {
    return title_;
}

std::string ReportFormatter::formatLine(const ReportItem& item) const {
    std::ostringstream out;
    out << "- " << std::left << std::setw(REPORT_LINE_WIDTH) << item.label
        << std::right << std::setw(8) << item.value;
    return out.str();
}

std::string makeReportId(std::string_view prefix, std::size_t number) {
    std::ostringstream out;
    out << prefix << "-" << number;
    return out.str();
}

std::size_t clampReportItems(std::size_t count) {
    return REPORT_MIN(count, static_cast<std::size_t>(MAX_REPORT_ITEMS));
}

} // namespace kb::report
