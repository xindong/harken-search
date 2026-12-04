"""关于窗口：法务信息、品牌与 Cindy 标识、明文仓库/下载链接（REQ-20261029-ABOUT-LEGAL-CREDITS）。"""

from pathlib import Path
import json
import re

ROOT = Path(__file__).resolve().parents[1]
MAIN = ROOT / "src/main.cpp"
LEDGER = ROOT / "locale/harken.ui.strings.json"

GITHUB_URL = "https://github.com/xindong/harken-search"
DOWNLOAD_URL = "https://harkensearch.xd.com"
CINDY_GITHUB_URL = "https://github.com/makecindy/cindy"
CINDY_DOWNLOAD_URL = "https://cindy.app"


def _main() -> str:
    return MAIN.read_text(encoding="utf-8")


def _about_block() -> str:
    text = _main()
    start = text.index('"##AboutAuro"')
    end = text.index("ImGui::EndPopup();", start)
    return text[start:end]


def _ledger_entries() -> dict[str, dict]:
    data = json.loads(LEDGER.read_text(encoding="utf-8"))
    return {entry["id"]: entry for entry in data["entries"]}


def test_about_no_longer_points_to_update_center():
    block = _about_block()
    assert "Main_UpdateCenterMovedNote" not in block
    assert "Main_OpenUpdateCenterBtn" not in block
    assert "showUpdateCenter" not in block


def test_about_carries_legal_and_credit_copy():
    block = _about_block()
    for key in (
        "Main_AboutLicenseNote",
        "Main_AboutCopyright",
        "Main_AboutLegalTab",
        "Main_AboutCindyCredit",
        "Main_AboutCindyName",
        "Main_AboutRepoLine",
        "Main_AboutDownloadLine",
        "Main_AboutCindyRepoLine",
        "Main_AboutCindyDownloadLine",
    ):
        assert key in block, key


def test_about_shows_all_four_plain_text_urls():
    block = _about_block()
    for url in (GITHUB_URL, DOWNLOAD_URL, CINDY_GITHUB_URL, CINDY_DOWNLOAD_URL):
        assert url in block, url


def test_about_opens_each_url_through_platform_openurl():
    block = _about_block()
    assert block.count("Platform::OpenUrl") == 1  # shared click helper, four call sites
    for url in (GITHUB_URL, DOWNLOAD_URL, CINDY_GITHUB_URL, CINDY_DOWNLOAD_URL):
        assert f'urlLine(L(Main_About' in block


def test_about_tabs_fit_the_current_font_and_anchor_the_underline_to_the_item():
    tabs = _about_block().split("const auto pageTab", 1)[1].split("if (s_aboutPage == 0)", 1)[0]
    assert "ImGui::GetFrameHeight()" in tabs
    assert "ImGui::GetItemRectMax()" in tabs
    assert "min.y + 39.0f" not in tabs
    assert "ImVec2(tabW, 40.0f)" not in tabs


def test_about_links_keep_the_original_click_targets_when_wrapped_to_their_cell():
    links = _about_block().split("const auto urlLine", 1)[1].split('BeginTransientScrollbarTable("##AboutLinks"', 1)[0]
    assert "ImGui::CalcTextSize(label)" in links
    assert "ImGui::CalcTextSize(url)" in links
    assert "ImGui::GetContentRegionAvail().x" in links
    assert "ImGui::PushTextWrapPos" in links
    assert "ImGui::IsItemClicked()) Platform::OpenUrl(url)" in links


def test_about_legal_controls_fit_the_current_labels_and_available_width():
    legal = _about_block().split("const char* docLabels[]", 1)[1]
    assert "ImGui::CalcTextSize(label)" in legal
    assert "columnCount" in legal
    assert "ImGui::GetFrameHeight()" in legal
    assert "ImVec2(buttonW, 42.0f)" not in legal
    assert "ImVec2(170.0f, 40.0f)" not in legal


def test_about_reserves_the_measured_footer_before_sizing_the_legal_scroller():
    block = _about_block()
    footer_layout = block.split("const char* footerAction", 1)[1].split(
        'BeginTransientScrollbarChild("##AboutLegalText"', 1
    )[0]
    assert "ImGui::CalcTextSize(pageLabel)" in footer_layout
    assert "ImGui::GetFrameHeight()" in footer_layout
    assert "footerInline" in footer_layout
    assert "footerHeight" in footer_layout
    assert "footerY - legalY - footerGap - style.ItemSpacing.y" in footer_layout
    assert "legalH = (std::max)(140.0f," in footer_layout
    assert "if (footerInline) ImGui::SameLine();" in block


def test_about_shows_brand_and_cindy_artwork():
    block = _about_block()
    assert "aura::ui::LoadPackagedAsset" in block
    assert "assets/icons/brand/harken-bot@2x.png" in block
    assert "harken-search-menu-wordmark" in block
    assert "assets/icons/brand/cindy.png" in block


def test_about_uses_confirmed_brand_and_two_reading_pages():
    block = _about_block()
    assert "harken-search-menu-wordmark-orange.png" in block
    assert "harken-search-menu-wordmark-white.png" not in block
    assert "harken-search-menu-wordmark-black.png" not in block
    assert "Main_AboutLegalTab" in block
    assert "Main_AboutBack" in block
    assert "ImGui::SetNextWindowSize" in _main()
    assert "BeginTransientScrollbarChild" in block


def test_about_embeds_the_packaged_legal_documents():
    text = _main()
    assert "Main_AboutLegalDocsNote" not in _about_block()
    for relative in (
        "docs/legal/EULA.md",
        "docs/legal/PRIVACY_POLICY.md",
        "docs/legal/OPEN_SOURCE_RELEASE_NOTICE.md",
        "LICENSE",
    ):
        assert relative in text
        assert (ROOT / relative).is_file()
    assert "Platform::FileSystem::ReadFileText" in text


def test_contributor_and_brand_assets_exist_and_ship():
    assert (ROOT / "assets/icons/brand/cindy.png").is_file()
    assert (ROOT / "assets/icons/brand/harken.png").is_file()
    assert (ROOT / "assets/logos/brand/harken-search-wordmark-white.png").is_file()
    assert (ROOT / "assets/logos/brand/harken-search-wordmark-black.png").is_file()
    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "assets/icons/brand" in cmake


def test_ledger_entries_complete_for_about():
    entries = _ledger_entries()
    for key in (
        "Main_AboutLicenseNote",
        "Main_AboutCopyright",
        "Main_AboutLegalTab",
        "Main_AboutLegalPrompt",
        "Main_AboutEula",
        "Main_AboutPrivacy",
        "Main_AboutOpenSource",
        "Main_AboutApache",
        "Main_AboutBack",
        "Main_AboutNextLegal",
        "Main_AboutPageFmt",
        "Main_AboutLegalUnavailable",
        "Main_AboutCindyCredit",
        "Main_AboutCindyName",
        "Main_AboutRepoLine",
        "Main_AboutDownloadLine",
        "Main_AboutCindyRepoLine",
        "Main_AboutCindyDownloadLine",
    ):
        entry = entries[key]
        for lang in ("zh", "en", "ja"):
            assert entry[lang].strip(), (key, lang)
    assert "Cindy" in entries["Main_AboutCindyCredit"]["zh"]
    assert {entries["Main_AboutCindyName"][lang] for lang in ("zh", "en", "ja")} == {"Cindy"}
    assert "Apache" in entries["Main_AboutLicenseNote"]["zh"]
    for retired in ("Main_UpdateCenterMovedNote", "Main_OpenUpdateCenterBtn",
                    "Main_AboutGithubAction", "Main_AboutDownloadAction",
                    "Main_AboutLegalDocsNote"):
        assert retired not in entries


def test_retired_update_center_strings_have_no_remaining_reference():
    text = _main()
    for retired in ("Main_UpdateCenterMovedNote", "Main_OpenUpdateCenterBtn"):
        assert not re.search(r"\b" + retired + r"\b", text), retired

def test_about_shows_both_community_qrs_and_simple_invite_note():
    block = _about_block()
    keys = (
        "Main_AboutWeComQrLabel",
        "Main_AboutFeishuQrLabel",
        "Main_AboutCommunityNote",
    )
    for key in keys:
        assert f"L({key})" in block, key

    assets = (
        "assets/icons/brand/wecom-qr.png",
        "assets/icons/brand/feishu-qr.png",
    )
    for relative in assets:
        assert relative in block, relative
        source = ROOT / "assets/icons/community" / Path(relative).name
        assert source.is_file(), source

    cmake = (ROOT / "CMakeLists.txt").read_text(encoding="utf-8")
    assert "assets/icons/community" in cmake
    assert '"$<TARGET_FILE_DIR:HarkenSearch>/assets/icons/brand"' in cmake

    entries = _ledger_entries()
    assert entries["Main_AboutCommunityNote"]["zh"] == "欢迎加入社群，交流使用体验与功能建议。"
    for key in keys:
        entry = entries[key]
        for lang in ("zh", "en", "ja"):
            assert entry[lang].strip(), (key, lang)
