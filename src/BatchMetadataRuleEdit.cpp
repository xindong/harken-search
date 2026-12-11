#include "BatchMetadataRuleEdit.h"

#include <cctype>
#include <string_view>

namespace aura::metadata {

namespace {

bool IsBlank(const std::string& text) {
    for (const unsigned char ch : text) {
        if (ch > 0x7f) return false;              // multi-byte UTF-8 is content
        if (std::isspace(ch) == 0) return false;
    }
    return true;
}

std::string RuleSignature(const RuleEditRule& rule) {
    if (!rule.enabled) return std::string();
    std::string out = std::to_string(static_cast<int>(rule.mode));
    out += ':';
    out += rule.value;
    out += '>';
    out += rule.replacement;
    out += '|';
    out += rule.separator;
    return out;
}

std::string StoredValue(RuleEditColumn column, const RuleEditRecord& record) {
    switch (column) {
    case RuleEditColumn::FileName:    return record.fileName;
    case RuleEditColumn::Description: return record.description;
    case RuleEditColumn::Keywords:    return record.keywords;
    case RuleEditColumn::Category:    return record.category;
    case RuleEditColumn::Title:
    default:                          return record.title;
    }
}

void ReplaceAll(std::string& text, const std::string& search, const std::string& replacement) {
    size_t pos = 0;
    while ((pos = text.find(search, pos)) != std::string::npos) {
        text.replace(pos, search.length(), replacement);
        pos += replacement.length();
    }
}

size_t KeywordSeparatorSize(std::string_view text) {
    if (text.empty()) return 0;
    if (text.front() == ',' || text.front() == ';' || text.front() == '\n') return 1;
    const auto prefix = text.substr(0, 3);
    return prefix == "，" || prefix == "；" || prefix == "、" ? 3 : 0;
}

std::string ReplaceKeywordTerms(std::string_view input, const RuleEditRule& rule) {
    std::string result;
    for (size_t start = 0; start < input.size();) {
        size_t end = start;
        size_t separatorSize = 0;
        while (end < input.size() && (separatorSize = KeywordSeparatorSize(input.substr(end))) == 0) {
            ++end;
        }
        auto term = input.substr(start, end - start);
        while (!term.empty() && std::isspace(static_cast<unsigned char>(term.front()))) term.remove_prefix(1);
        while (!term.empty() && std::isspace(static_cast<unsigned char>(term.back()))) term.remove_suffix(1);
        if (term == rule.value) {
            const auto offset = static_cast<size_t>(term.data() - input.data());
            result += input.substr(start, offset - start);
            result += rule.replacement;
            result += input.substr(offset + term.size(), end + separatorSize - offset - term.size());
        } else {
            result += input.substr(start, end + separatorSize - start);
        }
        start = end + separatorSize;
    }
    return result;
}

std::string ApplyRuleToText(const std::string& input, RuleEditColumn column, const RuleEditRule& rule, bool& usable) {
    std::string result = input;
    switch (rule.mode) {
    case RuleEditMode::Replace:
    case RuleEditMode::ReplaceKeywordTerm:
    case RuleEditMode::ReplaceKeywordField:
        if (rule.value.empty()) {
            usable = false;
            return input;
        }
        if (column == RuleEditColumn::Keywords &&
            (rule.mode == RuleEditMode::ReplaceKeywordTerm
#if defined(__APPLE__)
             || rule.mode == RuleEditMode::Replace
#endif
            )) {
            return ReplaceKeywordTerms(input, rule);
        }
        if (column == RuleEditColumn::Keywords && rule.mode == RuleEditMode::ReplaceKeywordField) {
            return input == rule.value ? rule.replacement : input;
        }
        ReplaceAll(result, rule.value, rule.replacement);
        break;
    case RuleEditMode::AddPrefix:
        result = rule.value + result;
        break;
    case RuleEditMode::AddSuffix:
        result += rule.value;
        break;
    case RuleEditMode::SetFixed:
        result = rule.replacement;
        break;
    case RuleEditMode::AppendBefore:
        result = IsBlank(result) ? rule.value : rule.value + rule.separator + result;
        break;
    case RuleEditMode::AppendAfter:
        result = IsBlank(result) ? rule.value : result + rule.separator + rule.value;
        break;
    }
    return result;
}

} // namespace

const char* RuleEditColumnName(RuleEditColumn column) {
    switch (column) {
    case RuleEditColumn::FileName:    return "file_name";
    case RuleEditColumn::Description: return "description";
    case RuleEditColumn::Keywords:    return "keywords";
    case RuleEditColumn::Category:    return "category";
    case RuleEditColumn::Title:
    default:                          return "title";
    }
}

bool IsAllowedRuleEditColumn(const std::string& columnName) {
    return columnName == "title" || columnName == "description" ||
           columnName == "keywords" || columnName == "category";
}

std::string BuildRuleEditSignature(
    RuleEditColumn column,
    const std::vector<RuleEditRecord>& records,
    const std::vector<RuleEditRule>& rules) {
    std::string signature = RuleEditColumnName(column);
    signature += '|';
    for (const auto& record : records) {
        signature += std::to_string(record.id);
        signature += ':';
        signature += StoredValue(column, record);
        signature += '|';
    }
    for (const auto& rule : rules) {
        signature += RuleSignature(rule);
        signature += '|';
    }
    return signature;
}

RuleEditPreview BuildRuleEditPreview(
    RuleEditColumn column,
    const std::vector<RuleEditRecord>& records,
    const std::vector<RuleEditRule>& rules) {
    RuleEditPreview preview;
    preview.column = column;
    preview.signature = BuildRuleEditSignature(column, records, rules);
    preview.rows.reserve(records.size());

    for (const auto& record : records) {
        RuleEditRow row;
        row.id = record.id;
        row.fileName = record.fileName;
        row.oldValue = StoredValue(column, record);
        row.newValue = row.oldValue;

        bool usable = true;
        for (const auto& rule : rules) {
            if (!rule.enabled) continue;
            row.newValue = ApplyRuleToText(row.newValue, column, rule, usable);
            if (!usable) break;
        }

        if (!usable) {
            row.error = "invalid rule";
        } else {
            row.changed = row.newValue != row.oldValue;
            row.blockedEmpty = row.changed && !IsBlank(row.oldValue) && IsBlank(row.newValue);
        }

        if (!row.error.empty()) preview.errorCount++;
        else if (row.blockedEmpty) preview.blockedCount++;
        else if (row.changed) preview.changeCount++;
        else preview.unchangedCount++;

        preview.rows.push_back(std::move(row));
    }

    return preview;
}

} // namespace aura::metadata

