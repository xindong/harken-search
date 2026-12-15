#include "update/HarkenSearchUpdateNoticeModel.h"

#include "nlohmann_json.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

namespace {

int failures = 0;

void check(bool value, const char* message) {
    if (value) return;
    std::fprintf(stderr, "FAIL: %s\n", message);
    ++failures;
}

bool HasCjk(std::string_view text) {
    std::size_t index = 0;
    while (index < text.size()) {
        const unsigned char first = static_cast<unsigned char>(text[index]);
        std::uint32_t codePoint = 0;
        std::size_t continuation = 0;
        if (first < 0x80) {
            ++index;
            continue;
        }
        if ((first & 0xE0) == 0xC0) {
            codePoint = first & 0x1F;
            continuation = 1;
        } else if ((first & 0xF0) == 0xE0) {
            codePoint = first & 0x0F;
            continuation = 2;
        } else if ((first & 0xF8) == 0xF0) {
            codePoint = first & 0x07;
            continuation = 3;
        } else {
            return false;
        }
        if (index + continuation >= text.size()) return false;
        for (std::size_t offset = 1; offset <= continuation; ++offset) {
            const unsigned char next = static_cast<unsigned char>(text[index + offset]);
            if ((next & 0xC0) != 0x80) return false;
            codePoint = (codePoint << 6) | (next & 0x3F);
        }
        index += continuation + 1;
        if ((codePoint >= 0x3400 && codePoint <= 0x9FFF) ||
            (codePoint >= 0xF900 && codePoint <= 0xFAFF) ||
            (codePoint >= 0x20000 && codePoint <= 0x2FA1F)) {
            return true;
        }
    }
    return false;
}

bool IsEnglish(std::string_view text) {
    return !text.empty() && !HasCjk(text);
}

const aris::update::ReleaseNotesEntry* FindVersion(
    const std::vector<aris::update::ReleaseNotesEntry>& releases,
    std::string_view version) {
    return aris::update::FindHarkenSearchReleaseNotes(releases, version);
}

std::string JoinNames(const std::vector<std::string>& names) {
    std::string text;
    for (const auto& name : names) {
        if (name.empty()) continue;
        if (!text.empty()) text += u8" · ";
        text += name;
    }
    return text;
}

void CheckObjectSectionsAgainstSource(
    const nlohmann::json& source, const aris::update::ReleaseNotesEntry& release) {
    static const char* const kExpectedSubmitters[] = {
        "HarkenDeveloper-zhongziyu",
        "HarkenDeveloper-zhongziyu · Cindy",
        "HarkenDeveloper-zhongziyu · Cindy",
        "HarkenDeveloper-zhongziyu · Cindy",
        "HarkenDeveloper-zhongziyu",
        "HarkenDeveloper-zhongziyu",
        "HarkenDeveloper-zhongziyu · Cindy",
        "HarkenDeveloper-zhongziyu",
    };
    std::size_t modelIndex = 0;
    std::size_t sourceEntryCount = 0;
    std::size_t sectionIndex = 0;
    for (const auto& section : source.at("sections")) {
        const std::string title = section.at("title").get<std::string>();
        const std::string titleEn = section.at("title_en").get<std::string>();
        std::vector<std::string> sectionContributors;
        if (const auto found = section.find("contributors"); found != section.end()) {
            for (const auto& name : *found) sectionContributors.push_back(name.get<std::string>());
        }
        const std::string expectedHeadingAuthor = JoinNames(sectionContributors);
        check(modelIndex < release.items.size(), "object section heading exists");
        if (modelIndex >= release.items.size()) return;
        const auto& heading = release.items[modelIndex++];
        check(heading.groupHeading && heading.title == title && heading.titleEn == titleEn &&
                  heading.text.empty() && heading.author == expectedHeadingAuthor,
              "object section heading keeps its title, translation and submitter list");
        check(sectionIndex < std::size(kExpectedSubmitters) &&
                  heading.author == kExpectedSubmitters[sectionIndex],
              "1.0.46 section heading credits the commit submitters");
        ++sectionIndex;
        for (const auto& group : section.at("items")) {
            const std::string author = group.at("name").get<std::string>();
            for (const auto& item : group.at("list")) {
                ++sourceEntryCount;
                check(modelIndex < release.items.size(), "object entry exists");
                if (modelIndex >= release.items.size()) return;
                const auto& entry = release.items[modelIndex++];
                check(!entry.groupHeading &&
                          entry.title == item.at("title").get<std::string>() &&
                          entry.text == item.at("description").get<std::string>() &&
                          entry.titleEn == item.at("title_en").get<std::string>() &&
                          entry.textEn == item.at("description_en").get<std::string>() &&
                          entry.author == (sectionContributors.empty() ? author : std::string{}),
                      "object entry keeps its title, original text and expected author");
            }
        }
    }
    check(sectionIndex == std::size(kExpectedSubmitters),
          "all eight 1.0.46 sections expose their submitter list");
    check(sourceEntryCount == 63, "1.0.46 source still has 63 object entries");
    check(release.items.size() == modelIndex,
          "object history renders every source entry once without merging");
    std::size_t headingCount = 0;
    std::size_t entryCount = 0;
    for (const auto& item : release.items) {
        if (item.groupHeading) ++headingCount;
        else ++entryCount;
    }
    check(headingCount == 8 && entryCount == 63,
          "1.0.46 history shows eight group headings and all 63 entries");
}

void CheckEnglishDisplay(const nlohmann::json& source,
                         const std::vector<aris::update::ReleaseNotesEntry>& releases) {
    for (const auto& record : source.at("releases")) {
        const std::string version = record.at("version").get<std::string>();
        const int patch = std::stoi(version.substr(version.rfind('.') + 1));
        if (patch < 38 || patch > 47) continue;
        check(IsEnglish(record.at("headline_en").get<std::string>()),
              "every 1.0.38-1.0.47 record has an English version headline");
        const auto* release = FindVersion(releases, version);
        check(release != nullptr, "every 1.0.38-1.0.47 record reaches the display model");
        if (!release) continue;
        check(IsEnglish(aris::update::HarkenSearchReleaseNoteText(
                  release->headline, release->headlineEn, true)),
              "English mode never falls back to a Chinese version headline");
        for (const auto& item : release->items) {
            const std::string_view title = aris::update::HarkenSearchReleaseNoteText(
                item.title, item.titleEn, true);
            const std::string_view text = aris::update::HarkenSearchReleaseNoteText(
                item.text, item.textEn, true);
            check(IsEnglish(title),
                  "English mode renders an English section or entry title");
            if (!item.text.empty() || !item.textEn.empty()) {
                check(IsEnglish(text),
                      "English mode renders English entry text");
            }
        }
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "FAIL: bundled release history path is required\n");
        return 1;
    }
    std::ifstream file(argv[1], std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(file)), {});
    check(!bytes.empty(), "bundled release history is readable");
    const nlohmann::json source = nlohmann::json::parse(bytes, nullptr, false);
    check(!source.is_discarded(), "bundled release history is valid JSON");

    std::vector<aris::update::ReleaseNotesEntry> releases;
    check(aris::update::ParseHarkenSearchReleaseNotes(bytes, releases),
          "bundled release history parses into the display model");
    check(!releases.empty(), "bundled release history has display records");

    if (!releases.empty() && !source.is_discarded()) {
        const auto& record46 = *std::find_if(
            source.at("releases").begin(), source.at("releases").end(),
            [](const nlohmann::json& record) { return record.at("version") == "1.0.46"; });
        const auto* release46 = FindVersion(releases, "1.0.46");
        check(release46 != nullptr, "1.0.46 reaches the display model");
        if (release46) CheckObjectSectionsAgainstSource(record46, *release46);
        CheckEnglishDisplay(source, releases);

        aris::update::ReleaseNotesUiState notes;
        notes.releases = releases;
        notes.downloadedHistory = releases;
        for (auto& record : notes.downloadedHistory) record.headlineEn.clear();
        const auto visible = aris::update::BuildHarkenSearchReleaseNotesHistory(notes, "1.0.47");
        for (int patch = 38; patch <= 47; ++patch) {
            const std::string version = "1.0." + std::to_string(patch);
            const auto* bundled = FindVersion(releases, version);
            const auto* release = aris::update::FindHarkenSearchReleaseNotes(notes.downloadedHistory, version);
            check(bundled && release && std::find(visible.begin(), visible.end(), release) != visible.end(),
                  "every requested version uses the downloaded record");
            if (!bundled || !release) continue;
            check(release->headlineEn.empty(), "downloaded record takes precedence");
            check(aris::update::HarkenSearchReleaseHistoryHeadline(notes, *release, true) == bundled->headlineEn,
                  "English history recovers the bundled translation for a matching downloaded headline");
            check(aris::update::HarkenSearchReleaseHistoryHeadline(notes, *release, false) == bundled->headline,
                  "Chinese history keeps the original headline");
        }
        if (!visible.empty()) {
            auto renamed = *visible.front();
            renamed.headline = u8"不同的更新标题";
            check(aris::update::HarkenSearchReleaseHistoryHeadline(notes, renamed, true) == renamed.headline,
                  "a translation for another headline is not substituted");
            renamed.headlineEn = "Revised title";
            check(aris::update::HarkenSearchReleaseHistoryHeadline(notes, renamed, true) == renamed.headlineEn,
                  "the downloaded English headline wins when present");
        }
    }

    std::printf("notice-bundled-history: %d failures\n", failures);
    return failures ? 1 : 0;
}
