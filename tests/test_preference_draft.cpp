#include "PreferenceDraft.h"
#include "PreferencePreview.h"
#include "SettingsCatalog.h"
#include <cassert>
#include <cstdio>
#ifdef _MSC_VER
#include <crtdbg.h>
#endif
#include <string>

struct Preferences { int volume = 80; bool realtime = true; std::string device = "system"; int windowWidth = 900; };

int main() {
#ifdef _MSC_VER
    _set_error_mode(_OUT_TO_STDERR);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
#endif
    using namespace harken::settings;
    {
        Preferences committed;
        auto baseline=committed,draft=baseline;
        draft.volume=24;
        draft.realtime=false;
        PreferencePreview<Preferences> preview{Field(&Preferences::volume),Field(&Preferences::device)};
        committed.device="scheduled-runtime";
        preview.Begin(committed,baseline,draft);
        assert(committed.volume==24 && committed.device=="scheduled-runtime" && committed.realtime);
        committed.windowWidth=1100;
        auto persisted=preview.ForPersistence(committed);
        assert(persisted.volume==80 && persisted.device=="scheduled-runtime" && persisted.windowWidth==1100);
        preview.Restore(committed);
        assert(committed.volume==80 && committed.windowWidth==1100 && !preview.Active());
        preview.Begin(committed,baseline,draft);
        preview.Begin(committed,baseline,baseline);
        assert(committed.volume==80 && !preview.Active());
        draft.device="preview";
        preview.Begin(committed,baseline,draft);
        assert(committed.device=="preview");
        preview.Restore(committed);
        assert(committed.device=="scheduled-runtime");
    }
    g_currentLanguage = AppLanguage::Japanese;
    const auto volume = Search("  VOLUME  ", false);
    assert(std::any_of(volume.begin(), volume.end(), [](auto entry) { return entry->id == "volume"; }));
    assert(g_currentLanguage == AppLanguage::Japanese);
    assert(std::string(GetLocalizedString(LStr::Menu_File, AppLanguage::English)) == "File");
    assert(std::string(GetLocalizedString(static_cast<LStr>(-1), AppLanguage::Chinese)) == "???");
    assert(!Search(u8"静音 阈值", false).empty());
    assert(Search("this-does-not-exist", true).empty());
    const auto releaseDiagnostics = Search(u8"诊断", false);
    if (releaseDiagnostics.size() != 1 || releaseDiagnostics.front()->id != "diagnosticExport" ||
        Search(u8"导出诊断信息", false) != releaseDiagnostics) {
        std::fputs("FAIL release diagnostic search must return only the export entry\n", stderr);
        return 1;
    }
    const auto developerDiagnostics = Search(u8"诊断", true);
    for (const auto* developerId : {"logging", "overlay", "diagnosticTools"}) {
        const auto entry = std::find_if(developerDiagnostics.begin(), developerDiagnostics.end(),
                                        [developerId](const auto* hit) { return hit->id == developerId; });
        if (entry == developerDiagnostics.end() || Available(**entry, false, true, true)) {
            std::fprintf(stderr, "FAIL %s must be searchable only in diagnostic builds\n", developerId);
            return 1;
        }
    }
    const auto available = Search("theme", true, false, false);
    assert(!available.empty());
    const auto& entries = Catalog();
#ifdef _WIN32
    constexpr bool supportsShell = true;
#else
    constexpr bool supportsShell = false;
#endif
    assert(std::any_of(entries.begin(), entries.end(), [](const auto& e) { return e.id == "shell"; }) == supportsShell);
    for (auto language : {AppLanguage::Chinese, AppLanguage::English, AppLanguage::Japanese}) {
        const auto hits = Search(GetLocalizedString(LStr::Set_ShellIntegration, language), false);
        assert(std::any_of(hits.begin(), hits.end(), [](const auto* e) { return e->id == "shell"; }) == supportsShell);
    }
    const auto theme = std::find_if(entries.begin(), entries.end(), [](const auto& e) { return e.id == "theme"; });
    const auto automatic = std::find_if(entries.begin(), entries.end(), [](const auto& e) { return e.id == "automatic"; });
    assert(theme != entries.end() && automatic != entries.end());
    const auto overlay = std::find_if(entries.begin(), entries.end(), [](const auto& entry) { return entry.id == "overlay"; });
    if (overlay == entries.end() || Available(*overlay, false, true, true) ||
        !Available(*overlay, true, true, true) ||
        std::any_of(entries.begin(), entries.end(), [](const auto& entry) { return entry.id == "performanceMonitor"; })) {
        std::fputs("FAIL the original diagnostic overlay is the only monitor entry\n", stderr);
        return 1;
    }
    assert(Available(*theme, true, false, true));
    assert(!Available(*theme, true, true, true));
    assert(Available(*automatic, true, false, true) && Available(*automatic, true, true, true));
    const auto scheduledSearch = Search("theme", true, true);
    assert(std::none_of(scheduledSearch.begin(), scheduledSearch.end(), [](auto e) { return e->id == "theme"; }));
    assert(std::none_of(available.begin(), available.end(), [](auto e) { return e->id == "day" || e->id == "night"; }));
    const auto visibleLufs = Search("LUFS", true, false, false);
    assert(std::none_of(visibleLufs.begin(), visibleLufs.end(), [](auto e) { return e->id == "showLufs"; }));
    for (const auto& entry : Catalog()) {
        assert(!entry.id.empty() && !entry.zh.empty() && !entry.en.empty() && !entry.ja.empty());
        auto hits = Search(entry.zh, true);
        assert((std::find(hits.begin(), hits.end(), &entry) != hits.end()) == Available(entry, true, true, true));
    }
    Preferences live;
    PreferenceDraft<Preferences> edit({Field(&Preferences::volume), Field(&Preferences::realtime), Field(&Preferences::device)});
    edit.Begin(live);
    edit.Value().volume = 42;
    assert(live.volume == 80 && edit.ChangedCount() == 1);
    edit.Value().volume = 80;
    assert(edit.ChangedCount() == 0);
    edit.Value().volume = 42;
    live.windowWidth = 1200;
    live.device = "external";
    auto candidate = edit.MergeInto(live);
    assert(candidate.volume == 42 && candidate.device == "external" && candidate.windowWidth == 1200);
    int writes = 0;
    assert(!edit.Commit(live, [&] { ++writes; assert(live.volume == 42); return false; }));
    assert(live.volume == 80 && live.device == "external" && edit.Value().volume == 42 && edit.ChangedCount() == 1);
    assert(edit.Commit(live, [&] { ++writes; return true; }));
    assert(live.volume == 42 && edit.ChangedCount() == 0 && writes == 2);
    edit.Value().device = "other";
    edit.Discard(live);
    assert(edit.Value().device == "external" && edit.ChangedCount() == 0);
    assert(edit.Commit(live, [&] { ++writes; return true; }));
    assert(writes == 2);
    edit.Value().device = "pending-device";
    live.realtime = false;
    edit.AdoptCommittedField(&Preferences::realtime, live.realtime);
    assert(!edit.Baseline().realtime && !edit.Value().realtime);
    assert(edit.ChangedCount() == 1 && edit.Value().device == "pending-device");
    assert(edit.MergeInto(live).device == "pending-device");
    edit.Value().realtime = false;
    live.realtime = true;
    edit.Begin(live);
    assert(edit.Value().realtime);
    live.volume = 42;
    edit.Begin(live);
    edit.Value() = Preferences{};
    edit.Value().volume = 42;
    // Reset, then return one value to its opening value: keep the displayed edit.
    if (edit.MergeInto(Preferences{}, true).volume != 42) {
        std::fprintf(stderr, "reset discarded a subsequent edit\n"); return 1;
    }
}
