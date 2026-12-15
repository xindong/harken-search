#include "update/HarkenSearchUpdateNoticeModel.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <fstream>
#include <iterator>
using namespace aris::update;
namespace {
int failures = 0;
void check(bool ok, const char* why) {
    if (!ok) { std::fprintf(stderr, "FAIL: %s\n", why); ++failures; }
}

const ReleaseNotesEntry* loadLegacyNotice(ReleaseNotesUiState& state, const char* document) {
    check(ParseHarkenSearchReleaseNotes(document, state.releases), "legacy notice parses");
    const auto* preview = SelectHarkenSearchLocalDisplayReleaseNotes(state, "1.0.47");
    const auto history = BuildHarkenSearchReleaseNotesHistory(state, "1.0.47");
    check(preview && !history.empty() && history.front() == preview,
          "local preview and history show the same legacy release");
    return preview;
}

bool displaysInEnglish(const ReleaseNotesItem& item, std::string_view title, std::string_view text) {
    return HarkenSearchReleaseNoteText(item.title, item.titleEn, true) == title &&
           HarkenSearchReleaseNoteText(item.text, item.textEn, true) == text;
}

void checkLegacyNotices() {
    ReleaseNotesUiState flat;
    const auto* flatRelease = loadLegacyNotice(flat, R"({"schema_version":2,"releases":[
        {"version":"1.0.47","release_date":"2026-11-25","headline":"旧平铺公告","headline_en":"Legacy flat notes","items":[
            {"category":"导入修复","text":"恢复导入队列","title_en":"Import fix","text_en":"Restored the import queue"},
            {"category":"播放改进","text":"保留试听位置","title_en":"Playback change","text_en":"Kept the audition position"}
        ]}]})");
    check(flatRelease && flatRelease->items.size() == 2 &&
          flatRelease->items[0].text == u8"恢复导入队列" && flatRelease->items[1].text == u8"保留试听位置" &&
          displaysInEnglish(flatRelease->items[0], "Import fix", "Restored the import queue") &&
          displaysInEnglish(flatRelease->items[1], "Playback change", "Kept the audition position"),
          "each flat notice keeps its matching translated title and body");

    ReleaseNotesUiState grouped;
    const auto* groupedRelease = loadLegacyNotice(grouped, R"({"schema_version":2,"releases":[
        {"version":"1.0.47","release_date":"2026-11-25","contributors":["Harken QA"],"sections":[{
            "title":"旧版搜索","title_en":"Legacy search","items":[{"name":"",
                "list":["后缀筛选保留","路径搜索恢复","中文原文保留"],
                "list_en":{"路径搜索恢复":"Path search was restored","后缀筛选保留":"Suffix filters were kept"}
            }]
        }]}]})");
    check(groupedRelease && groupedRelease->items.size() == 1 &&
          groupedRelease->items[0].text == u8"• 后缀筛选保留\n• 路径搜索恢复\n• 中文原文保留" &&
          displaysInEnglish(groupedRelease->items[0], "Legacy search",
                            u8"• Suffix filters were kept\n• Path search was restored\n• 中文原文保留"),
          "reordered grouped notices follow the Chinese source text, not translation order");

    ReleaseNotesUiState chinese;
    const auto* chineseRelease = loadLegacyNotice(chinese, R"({"schema_version":2,"releases":[
        {"version":"1.0.47","release_date":"2026-11-25","headline":"无英文的旧公告","contributors":["Harken QA"],"sections":[{
            "title":"历史分组","items":[{"name":"","list":["旧筛选可以读取"]}]
        }],"items":[{"category":"历史平铺","text":"旧播放记录可读取"}]}]})");
    check(chineseRelease && chineseRelease->items.size() == 2 &&
          HarkenSearchReleaseNoteText(chineseRelease->headline, chineseRelease->headlineEn, true) == u8"无英文的旧公告" &&
          displaysInEnglish(chineseRelease->items[0], u8"历史分组", u8"• 旧筛选可以读取") &&
          displaysInEnglish(chineseRelease->items[1], u8"历史平铺", u8"旧播放记录可读取"),
          "English mode shows untranslated Chinese headlines, grouped items and flat items");
}
void checkObjectEntryGroupHeadings() {
    const std::string document = R"({"schema_version":2,"releases":[
        {"version":"1.0.46","release_date":"2026-11-23","headline":"任务进度看得见","headline_en":"Visible task progress","contributors":["Cindy"],"sections":[
            {"title":"界面 / 字体 / 主题","title_en":"Interface, fonts and themes","contributors":["HarkenDeveloper-zhongziyu","Cindy"],"items":[
                {"name":"Cindy","list":[
                    {"title":"应用内界面缩放 80%–200%","description":"第一段原文","title_en":"Interface scaling from 80% to 200%","description_en":"First English body"},
                    {"title":"设置页底栏按钮不再裁字","description":"第二段原文","title_en":"Settings footer buttons","description_en":"Second English body"}
                ]}
            ]},
            {"title":"任务进度","title_en":"Task progress","items":[
                {"name":"Cindy","list":[
                    {"title":"任务进度浮到右下角","description":"第三段原文","title_en":"Task progress floats","description_en":"Third English body"}
                ]}
            ]}
        ]}
    ]})";
    std::vector<ReleaseNotesEntry> releases;
    check(ParseHarkenSearchReleaseNotes(document, releases), "object entries with sections parse");
    const auto* release = FindHarkenSearchReleaseNotes(releases, "1.0.46");
    check(release && release->items.size() == 5,
          "object groups emit a heading before their own entries");
    if (!release || release->items.size() != 5) return;

    const auto& firstHeading = release->items[0];
    check(firstHeading.groupHeading && firstHeading.title == u8"界面 / 字体 / 主题" &&
              firstHeading.titleEn == "Interface, fonts and themes" &&
              firstHeading.text.empty() && firstHeading.textEn.empty() &&
              firstHeading.author == u8"HarkenDeveloper-zhongziyu · Cindy",
          "the object section heading shows its submitter list on the right");

    const auto& firstEntry = release->items[1];
    check(!firstEntry.groupHeading && firstEntry.title == u8"应用内界面缩放 80%–200%" &&
              firstEntry.titleEn == "Interface scaling from 80% to 200%" &&
              firstEntry.text == u8"第一段原文" &&
              firstEntry.textEn == "First English body" && firstEntry.author.empty(),
          "a credited section does not repeat the submitter on every entry");

    const auto& secondEntry = release->items[2];
    check(!secondEntry.groupHeading && secondEntry.title == u8"设置页底栏按钮不再裁字" &&
              secondEntry.text == u8"第二段原文" && secondEntry.author.empty(),
          "object entries keep their source order inside the section");

    const auto& secondHeading = release->items[3];
    check(secondHeading.groupHeading && secondHeading.title == u8"任务进度" &&
              secondHeading.titleEn == "Task progress" && secondHeading.author.empty(),
          "a section without a submitter list keeps the old empty heading author");

    const auto& thirdEntry = release->items[4];
    check(!thirdEntry.groupHeading && thirdEntry.title == u8"任务进度浮到右下角" &&
              thirdEntry.textEn == "Third English body" && thirdEntry.author == "Cindy",
          "a section without a submitter list keeps its per-entry contributor");

    check(HarkenSearchReleaseNoteText(firstHeading.title, firstHeading.titleEn, true) ==
              "Interface, fonts and themes" &&
              HarkenSearchReleaseNoteText(firstEntry.title, firstEntry.titleEn, true) ==
                  "Interface scaling from 80% to 200%",
          "English mode selects the translated group heading and entry title");
}

void checkMixedAndEmptyObjectSections() {
    const std::string document = R"({"schema_version":2,"releases":[
        {"version":"1.0.46","release_date":"2026-11-23","contributors":["Cindy"],"sections":[
            {"title":"Mixed","title_en":"Mixed","contributors":["HarkenDeveloper-zhongziyu"],"items":[
                {"name":"Cindy","list":[{"title":"Object A","description":"Object body","title_en":"Object A","description_en":"Object body"}]},
                {"name":"","list":["String bullet"]}
            ]},
            {"title":"Empty first","title_en":"Empty first","contributors":["HarkenDeveloper-zhongziyu"],"items":[
                {"name":"Cindy","list":[
                    {"title":"Empty","description":"","title_en":"Empty","description_en":""},
                    {"title":"Kept","description":"Kept body","title_en":"Kept","description_en":"Kept body"}
                ]}
            ]}
        ]}
    ]})";
    std::vector<ReleaseNotesEntry> releases;
    check(ParseHarkenSearchReleaseNotes(document, releases), "mixed and empty object sections parse");
    const auto* release = FindHarkenSearchReleaseNotes(releases, "1.0.46");
    check(release && release->items.size() == 5,
          "mixed sections add a string container instead of appending to an object entry");
    if (!release || release->items.size() != 5) return;

    check(release->items[0].groupHeading && release->items[0].title == "Mixed" &&
              release->items[0].author == "HarkenDeveloper-zhongziyu",
          "mixed section keeps its first heading");
    check(release->items[1].title == "Object A" && release->items[1].text == "Object body" &&
              release->items[1].author.empty(),
          "object entry body is not reused as a string container");
    check(release->items[2].title == "Mixed" && !release->items[2].groupHeading &&
              release->items[2].text == u8"• String bullet",
          "string entries after an object entry open their own container");
    check(release->items[3].groupHeading && release->items[3].title == "Empty first",
          "an empty first object does not consume the section heading");
    check(release->items[4].title == "Kept" && release->items[4].text == "Kept body",
          "the next retained object still renders under the heading");
}
}
int main(int argc, char** argv) {
    checkLegacyNotices();
    checkObjectEntryGroupHeadings();
    checkMixedAndEmptyObjectSections();
    const std::string document = R"({"schema_version":2,"releases":[{"version":"1.0.37","release_date":"2026-10-22","headline":"New update","contributors":["Dev"],"sections":[{"title":"Changes","items":[{"name":"Dev","list":[{"title":"A title","description":"Complete details"}]}]}]}]})";
    ReleaseNotesUiState notes;
    check(ParseHarkenSearchReleaseNotes(document, notes.releases), "existing structured schema parses");
    auto* entry = FindHarkenSearchReleaseNotes(notes.releases, "v1.0.37");
    check(entry && entry->items.size() == 2 && entry->items[0].groupHeading &&
              entry->items[0].title == "Changes" && entry->items[0].text.empty() &&
              entry->items[1].title == "A title" && entry->items[1].text == "Complete details" &&
              entry->items[1].author == "Dev",
          "title, full text and author survive normalization under their section heading");
    {
        const std::string v2Identity = "{\"product\":\"harken-search\"," + document.substr(1);
        std::vector<ReleaseNotesEntry> releases;
        check(ParseHarkenSearchReleaseNotes(v2Identity, releases) &&
                  FindHarkenSearchReleaseNotes(releases, "1.0.37"),
              "release notes with the harken-search identity remain visible");
        const std::string foreignIdentity = "{\"product\":\"other-product\"," + document.substr(1);
        check(!ParseHarkenSearchReleaseNotes(foreignIdentity, releases),
              "release notes with an unrelated identity are rejected");
    }
    {
        const std::string groupedDocument = R"({"schema_version":2,"releases":[{"version":"1.0.47","release_date":"2026-11-25","contributors":["Dev","Cindy"],"sections":[{"title":"Appearance","items":[{"name":"","list":["Import themes","Keep the current theme on failure"]}]},{"title":"Search","items":[{"name":"","list":["Find more folders"]}]}]}]})";
        std::vector<ReleaseNotesEntry> groupedReleases;
        check(ParseHarkenSearchReleaseNotes(groupedDocument, groupedReleases), "version-credited sections parse");
        const auto* grouped = FindHarkenSearchReleaseNotes(groupedReleases, "1.0.47");
        check(grouped && grouped->contributors == std::vector<std::string>{"Dev", "Cindy"} &&
                  grouped->items.size() == 2 && grouped->items[0].title == "Appearance" &&
                  grouped->items[0].text == u8"• Import themes\n• Keep the current theme on failure" &&
                  grouped->items[0].author.empty() && grouped->items[1].title == "Search" &&
                  grouped->items[1].text == u8"• Find more folders" && grouped->items[1].author.empty(),
              "module groups preserve bullet order and display contributors once per release");
    }
    check(!FindHarkenSearchReleaseNotes(notes.releases, "1.0.38"), "missing target never selects newest record");
    {
        const std::string bilingual = R"({"schema_version":2,"releases":[{"version":"1.0.47","release_date":"2026-11-25","headline":"版本标题","headline_en":"Release title","contributors":["Dev","Cindy"],"sections":[{"title":"外观","title_en":"Appearance","items":[{"name":"","list":["新插入","第一条","第二条"],"list_en":{"新插入":false,"第一条":"First note","第二条":"Second note"}}]},{"title":"搜索","items":[{"name":"Dev","list":[{"title":"定位","description":"原始正文","title_en":"Locate","description_en":"Translated description"}]}]}],"items":[{"category":"fix","text":"修复说明","title_en":"Fix","text_en":"Fixed behaviour"}]}]})";
        std::vector<ReleaseNotesEntry> bilingualReleases;
        check(ParseHarkenSearchReleaseNotes(bilingual, bilingualReleases), "additive bilingual fields parse");
        const auto* release = FindHarkenSearchReleaseNotes(bilingualReleases, "1.0.47");
        check(release && release->headline == u8"版本标题" && release->headlineEn == "Release title",
              "retain the original headline and its optional English text");
        check(release && HarkenSearchReleaseNoteText(release->headline, release->headlineEn, false) == u8"版本标题" &&
                  HarkenSearchReleaseNoteText(release->headline, release->headlineEn, true) == "Release title" &&
                  HarkenSearchReleaseNoteText("legacy", "", true) == "legacy",
              "render the current locale and keep legacy history readable");
        check(release && release->items.size() == 4 && release->items[0].title == u8"外观" &&
                  release->items[0].titleEn == "Appearance" &&
                  release->items[0].text == u8"• 新插入\n• 第一条\n• 第二条" &&
                  release->items[0].textEn == u8"• 新插入\n• First note\n• Second note",
              "keep existing grouping and bind each translation to its source text after insertion");
        check(release && release->items.size() == 4 && release->items[1].groupHeading &&
                  release->items[1].title == u8"搜索" && release->items[2].titleEn == "Locate" &&
                  release->items[2].textEn == "Translated description" && release->items[2].author == "Dev" &&
                  release->items[3].titleEn == "Fix" && release->items[3].textEn == "Fixed behaviour",
              "inline English fields keep the existing structured and flat note formats");
    }
    {
        const std::string mixed = R"({"schema_version":3,"releases":[{"version":"1.0.47","release_date":"2026-11-30","headline":"公告标题","headline_en":"\t\u3000","entries":[{"title":"第一项","description":"第一项说明","title_en":"First title","description_en":"First details"},{"title":"第二项","description":"第二项说明","title_en":" \t\n\u000b\u000c\r","description_en":"\u00a0\u3000"},{"title":"第三项","description":"第三项说明","description_en":"Third details"}]}]})";
        std::vector<ReleaseNotesEntry> releases;
        check(ParseHarkenSearchReleaseNotes(mixed, releases), "mixed v3 translations parse");
        const auto* release = FindHarkenSearchReleaseNotes(releases, "1.0.47");
        check(release && release->items.size() == 3, "v3 mixed translations preserve all three entries");
        if (release && release->items.size() == 3) {
            check(HarkenSearchReleaseNoteText(release->headline, release->headlineEn, true) == u8"公告标题",
                  "whitespace-only v3 headline falls back in English");
            const std::array<std::string_view, 3> chineseTitles = {u8"第一项", u8"第二项", u8"第三项"};
            const std::array<std::string_view, 3> chineseDetails = {u8"第一项说明", u8"第二项说明", u8"第三项说明"};
            const std::array<std::string_view, 3> englishTitles = {"First title", u8"第二项", u8"第三项"};
            const std::array<std::string_view, 3> englishDetails = {"First details", u8"第二项说明", "Third details"};
            for (std::size_t index = 0; index < release->items.size(); ++index) {
                const auto& item = release->items[index];
                check(HarkenSearchReleaseNoteText(item.title, item.titleEn, false) == chineseTitles[index] &&
                          HarkenSearchReleaseNoteText(item.text, item.textEn, false) == chineseDetails[index],
                      "Chinese v3 rendering preserves text and order");
                check(HarkenSearchReleaseNoteText(item.title, item.titleEn, true) == englishTitles[index] &&
                          HarkenSearchReleaseNoteText(item.text, item.textEn, true) == englishDetails[index],
                      "English v3 rendering selects each translated field independently");
            }
        }
    }
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.37", document, false);
    check(SelectHarkenSearchReleaseNotes(notes, "1.0.37", true) != nullptr, "matching downloaded target can be previewed");
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.38", document, false);
    check(!SelectHarkenSearchReleaseNotes(notes, "1.0.38", true), "target switch retires previous preview");
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.37", "broken-json", false);
    check(notes.candidateNotesFailed && !SelectHarkenSearchReleaseNotes(notes, "1.0.37", true), "invalid fetched document cannot fall back to a stale local copy");
    check(SelectHarkenSearchReleaseNotes(notes, "1.0.37", false) != nullptr, "local history remains available after preview failure");
    check(SelectHarkenSearchLocalDisplayReleaseNotes(notes, "1.0.37") != nullptr &&
              SelectHarkenSearchLocalDisplayReleaseNotes(notes, "1.0.37")->version == "1.0.37",
          "local panel keeps the exact installed record when present");
    {
        ReleaseNotesUiState stale;
        const std::string staleDocument = R"({"schema_version":2,"releases":[{"version":"1.0.41","release_date":"2026-10-29","headline":"Newest","contributors":["Dev A","Dev B"],"sections":[{"title":"优化","items":[{"name":"Dev A","list":[{"title":"停靠","description":"停靠细节"}]}]}]},{"version":"1.0.40","release_date":"2026-10-28","headline":"Older","items":[{"text":"旧细节"}]}]})";
        check(ParseHarkenSearchReleaseNotes(staleDocument, stale.releases), "stale fallback document parses");
        const auto* exact = SelectHarkenSearchLocalDisplayReleaseNotes(stale, "1.0.41");
        check(exact && exact->version == "1.0.41", "stale fallback prefers the exact installed version");
        const auto* fallback = SelectHarkenSearchLocalDisplayReleaseNotes(stale, "1.0.42");
        check(fallback && fallback->version == "1.0.41" && !fallback->contributors.empty() &&
                  fallback->contributors.front() == "Dev A",
              "missing installed version falls back to the newest available record with contributors");
        ReleaseNotesUiState empty;
        check(!SelectHarkenSearchLocalDisplayReleaseNotes(empty, "1.0.42"), "no local data still shows no notes");
    }
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.37", document, false);
    check(!notes.candidateNotesFailed && notes.candidateRelease.has_value(), "successful retry recovers failed notes");
    check(!ParseHarkenSearchReleaseNotes("{\"schema_version\":99999999999999999999}", notes.releases), "invalid input is a display error, not a crash");
    check(notes.releases.empty(), "failed parse clears previous entries");
    const std::string historyDocument = R"({"schema_version":2,"releases":[{"version":"1.0.37","release_date":"2026-10-22","headline":"Future","items":[{"text":"Upcoming"}]},{"version":"1.0.10","release_date":"2026-10-21","headline":"Ten","items":[{"text":"Ten details"}]},{"version":"1.0.9","release_date":"2026-10-20","headline":"Nine","items":[{"text":"Nine details"}]}]})";
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.37", historyDocument, false);
    const auto history = BuildHarkenSearchReleaseNotesHistory(notes, "v1.0.10");
    check(history.size() == 2 && history[0]->version == "1.0.10" && history[1]->version == "1.0.9",
          "downloaded history is numeric newest-first and excludes uninstalled future versions");
    check(notes.candidateRelease && notes.candidateRelease->version == "1.0.37",
          "opening history does not replace the pending target or acknowledge an installation");
    ReleaseNotesEntry duplicate;
    duplicate.version = "1.0.10";
    duplicate.headline = "stale local title";
    notes.releases.push_back(duplicate);
    const auto merged = BuildHarkenSearchReleaseNotesHistory(notes, "1.0.37");
    check(merged.size() == 3 && merged[1]->headline == "Ten", "deduplicate by version with verified document priority");
    check(BuildHarkenSearchReleaseNotesHistory(notes, "unknown").empty(), "unknown installed version never advertises future history");
    SyncHarkenSearchCandidateReleaseNotes(notes, "1.0.38", "broken-json", false);
    const auto fallback = BuildHarkenSearchReleaseNotesHistory(notes, "1.0.10");
    check(fallback.size() == 1 && fallback[0]->headline == "stale local title",
          "bad replacement document retires old downloaded history and preserves installed notes");
    if (argc == 2) {
        std::ifstream file(argv[1], std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(file)), {});
        check(ParseHarkenSearchReleaseNotes(bytes, notes.releases), "actual published release document parses");
        check(FindHarkenSearchReleaseNotes(notes.releases, "1.0.37") != nullptr, "actual published 1.0.37 is selectable");
    }
    if (argc == 3) {
        std::ifstream file(argv[1], std::ios::binary);
        const std::string bytes((std::istreambuf_iterator<char>(file)), {});
        ReleaseNotesUiState bundled;
        check(ParseHarkenSearchReleaseNotes(bytes, bundled.releases), "bundled release notes parse offline");
        const auto* preview = SelectHarkenSearchLocalDisplayReleaseNotes(bundled, argv[2]);
        const auto history = BuildHarkenSearchReleaseNotesHistory(bundled, argv[2]);
        const bool hasBody = preview && std::any_of(
            preview->items.begin(), preview->items.end(),
            [](const auto& item) { return !item.text.empty(); });
        check(preview && preview->version == argv[2] && !preview->headline.empty() && hasBody,
              "offline preview shows the installed release title and body");
        check(preview && !history.empty() && history.front() == preview,
              "offline history and preview use the same bundled release record");
    }
    std::printf("notice-content: %d failures\n", failures);
    return failures ? 1 : 0;
}
