#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace UcsMetadataCsv {

inline std::string EscapeField(std::string_view value) {
    std::string out;
    out.reserve(value.size() + 2);
    out.push_back('"');
    for (char ch : value) {
        if (ch == '"') out.push_back('"');
        out.push_back(ch);
    }
    out.push_back('"');
    return out;
}

inline bool Parse(std::string_view text,
                  std::vector<std::vector<std::string>>& rows,
                  std::string& error) {
    rows.clear();
    error.clear();
    if (text.size() >= 3 &&
        static_cast<unsigned char>(text[0]) == 0xEF &&
        static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF) {
        text.remove_prefix(3);
    }

    std::vector<std::string> row;
    std::string field;
    bool inQuotes = false;
    bool afterQuote = false;
    bool recordTouched = false;
    auto finishField = [&]() {
        row.push_back(std::move(field));
        field.clear();
        afterQuote = false;
    };
    auto finishRow = [&]() {
        finishField();
        rows.push_back(std::move(row));
        row.clear();
        recordTouched = false;
    };

    for (size_t i = 0; i < text.size(); ++i) {
        const char ch = text[i];
        if (inQuotes) {
            if (ch == '"') {
                if (i + 1 < text.size() && text[i + 1] == '"') {
                    field.push_back('"');
                    ++i;
                } else {
                    inQuotes = false;
                    afterQuote = true;
                }
            } else {
                field.push_back(ch);
            }
            recordTouched = true;
            continue;
        }

        if (afterQuote) {
            if (ch == ',') {
                finishField();
                recordTouched = true;
            } else if (ch == '\r' || ch == '\n') {
                finishRow();
                if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
            } else {
                error = "unexpected character after closing CSV quote";
                rows.clear();
                return false;
            }
            continue;
        }

        if (ch == '"') {
            if (!field.empty()) {
                error = "CSV quote inside an unquoted field";
                rows.clear();
                return false;
            }
            inQuotes = true;
            recordTouched = true;
        } else if (ch == ',') {
            finishField();
            recordTouched = true;
        } else if (ch == '\r' || ch == '\n') {
            finishRow();
            if (ch == '\r' && i + 1 < text.size() && text[i + 1] == '\n') ++i;
        } else {
            field.push_back(ch);
            recordTouched = true;
        }
    }

    if (inQuotes) {
        error = "unterminated quoted CSV field";
        rows.clear();
        return false;
    }
    if (recordTouched || !row.empty() || !field.empty() || afterQuote) finishRow();
    return true;
}

} // namespace UcsMetadataCsv
