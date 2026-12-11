import json
from pathlib import Path
import sys
import unicodedata
import zipfile

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import pack_engine
from tools.release_update import build_deterministic_zip


def history(version="1.2.3", **changes):
    entry = {
        "version": version,
        "release_date": "2026-10-19",
        "headline": "修复自动更新",
        "headline_en": "Automatic update fixes",
        "contributors": ["Harken Search Team"],
        "items": [{
            "category": "fix",
            "text": "更新成功后正确显示状态",
            "title_en": "Update status",
            "text_en": "Shows the correct status after an update.",
        }],
    }
    entry.update(changes)
    return {"schema_version": 2, "releases": [entry]}


@pytest.mark.parametrize("document", [
    {"schema_version": 2, "releases": []},
    history(headline="", items=[]),
    history(contributors=[]),
    history(contributors=["  "]),
    history(release_date=""),
    history(items=[]),
])
def test_package_gate_rejects_missing_current_version_details(tmp_path, document):
    source = tmp_path / "history.json"
    source.write_text(json.dumps(document), encoding="utf-8")
    with pytest.raises(ValueError):
        pack_engine.prepare_release_notes("1.2.3", tmp_path / "release", source)
    assert not (tmp_path / "release" / "aris_release_notes.json").exists()


def test_package_gate_writes_current_version_notes_to_release_directory(tmp_path):
    source = tmp_path / "history.json"
    source.write_text(json.dumps(history()), encoding="utf-8")
    target = pack_engine.prepare_release_notes("1.2.3", tmp_path / "release", source)
    assert target.name == "aris_release_notes.json"
    assert json.loads(target.read_text(encoding="utf-8"))["releases"][0]["contributors"] == ["Harken Search Team"]


@pytest.mark.parametrize(("missing", "patch"), [
    ("headline_en", {"headline_en": "  "}),
    ("title_en", {"items": [{"category": "fix", "text": "修复", "text_en": "Fixed"}]}),
    ("text_en", {"items": [{"category": "fix", "text": "修复", "title_en": "Fix"}]}),
])
def test_package_gate_rejects_missing_flat_english(tmp_path, missing, patch):
    source = tmp_path / "history.json"
    source.write_text(json.dumps(history(**patch)), encoding="utf-8")
    output = tmp_path / "release"
    with pytest.raises(ValueError, match=missing):
        pack_engine.prepare_release_notes("1.2.3", output, source)
    assert not (output / pack_engine.RELEASE_NOTES_FILENAME).exists()


@pytest.mark.parametrize(("missing", "section_fields", "group"), [
    ("title_en", {}, {"list": ["修复"], "list_en": {"修复": "Fixed"}}),
    ("list_en", {"title_en": "Fixes"}, {
        "list": ["新增", "修复"], "list_en": {"新增": "Added", "旧原文": "Old translation"}
    }),
    ("title_en", {"title_en": "Fixes"}, {
        "list": [{"title": "更新", "description": "修复", "description_en": "Fixed"}]
    }),
    ("description_en", {"title_en": "Fixes"}, {
        "list": [{"title": "更新", "description": "修复", "title_en": "Update"}]
    }),
])
def test_package_gate_rejects_missing_grouped_english(tmp_path, missing, section_fields, group):
    source = tmp_path / "history.json"
    sections = [{"title": "问题修复", "items": [{"name": "Team", **group}], **section_fields}]
    source.write_text(json.dumps(history(items=[], sections=sections)), encoding="utf-8")
    output = tmp_path / "release"
    with pytest.raises(ValueError, match=missing):
        pack_engine.prepare_release_notes("1.2.3", output, source)
    assert not (output / pack_engine.RELEASE_NOTES_FILENAME).exists()


def test_desktop_history_has_complete_english_in_supported_formats():
    document = json.loads((ROOT / "installer/harken_release_history.json").read_text(encoding="utf-8"))
    releases = {record["version"]: record for record in document["releases"]}
    expected_counts = (3, 7, 2, 7, 5, 16, 11, 3, 63, 33)
    for patch_number, expected_count in enumerate(expected_counts, start=38):
        version = f"1.0.{patch_number}"
        record = releases[version]
        translations = [record.get("headline_en")]
        item_count = 0
        for section in record["sections"]:
            translations.append(section.get("title_en"))
            for group in section["items"]:
                for entry in group["list"]:
                    item_count += 1
                    if isinstance(entry, str):
                        translations.append(group.get("list_en", {}).get(entry))
                    else:
                        if entry["title"]:
                            translations.append(entry.get("title_en"))
                        translations.append(entry.get("description_en"))
        assert item_count == expected_count, version
        for translation in translations:
            assert isinstance(translation, str) and translation.strip(), version
            assert not any(
                unicodedata.name(character, "").startswith("CJK UNIFIED IDEOGRAPH")
                or unicodedata.name(character, "").startswith("CJK COMPATIBILITY IDEOGRAPH")
                for character in translation
            ), (version, translation)


def test_package_gate_rejects_duplicate_version_before_writing(tmp_path):
    source = tmp_path / "history.json"
    document = history()
    document["releases"].append(document["releases"][0].copy())
    source.write_text(json.dumps(document), encoding="utf-8")
    with pytest.raises(ValueError, match="duplicate versions"):
        pack_engine.prepare_release_notes("1.2.3", tmp_path / "release", source)


def test_package_workflow_checks_notes_before_creating_handoff():
    workflow = (ROOT / ".github/workflows/package-update.yml").read_text(encoding="utf-8")
    assert 'python -B tools/pack_engine.py --prepare-release-notes --version "$version" --release-dir "$release"' in workflow
    assert workflow.index("--prepare-release-notes") < workflow.index("New-Item -ItemType Directory -Force handoff/payload")
    assert workflow.index("--prepare-release-notes") < workflow.index("compile_installer(")
    assert 'if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }' in workflow
    assert "($_.Extension -in @('.exe', '.dll', '.sig', '.png', '.ttf', '.otf', '.json'" in workflow


def test_package_gate_rejects_unsupported_entries_not_shown_by_update_ui(tmp_path):
    source = tmp_path / "history.json"
    document = history(items=[])
    document["releases"][0]["entries"] = [{"title": "修复", "description": "仅新格式可见"}]
    source.write_text(json.dumps(document), encoding="utf-8")
    with pytest.raises(ValueError, match="detailed update notes"):
        pack_engine.prepare_release_notes("1.2.3", tmp_path / "release", source)


def test_installer_requires_notes_in_package():
    installer = (ROOT / "installer/HarkenSearch_Setup.iss").read_text(encoding="utf-8")
    assert 'Source: "{#SourceDir}\\aris_release_notes.json"; DestDir: "{app}"; Flags: ignoreversion' in installer
    assert 'aris_release_notes.json"; DestDir: "{app}"; Flags: ignoreversion skipifsourcedoesntexist' not in installer


def test_portable_pack_requires_notes_before_zip_creation(tmp_path):
    release = tmp_path / "release"
    release.mkdir()
    for filename in pack_engine.ALWAYS_INCLUDE:
        (release / filename).write_bytes(b"fixture")
    output = tmp_path / "output"
    with pytest.raises((ValueError, FileNotFoundError)):
        pack_engine.pack(release, output, "base", [], "1.2.3", secret=b"0" * 32, manifest={"version": 1, "groups": [], "features": []})
    assert not list(output.glob("*.zip"))


def test_direct_installer_compile_rejects_missing_notes_before_compiler(tmp_path, monkeypatch):
    source = tmp_path / "release"
    source.mkdir()
    monkeypatch.setattr(pack_engine, "find_inno_setup_compiler", lambda: pytest.fail("compiler reached"))
    with pytest.raises(FileNotFoundError, match="aris_release_notes.json"):
        pack_engine.compile_installer("1.2.3", source)


def test_installer_compiler_finds_user_local_install(tmp_path, monkeypatch):
    compiler = tmp_path / "Programs" / "Inno Setup 6" / "ISCC.exe"
    compiler.parent.mkdir(parents=True)
    compiler.write_bytes(b"isolated compiler fixture")
    monkeypatch.setenv("LOCALAPPDATA", str(tmp_path))
    assert pack_engine.find_inno_setup_compiler() == compiler


def test_prepared_notes_enter_the_actual_update_zip(tmp_path):
    source = tmp_path / "history.json"
    source.write_text(json.dumps(history()), encoding="utf-8")
    payload = tmp_path / "payload"
    pack_engine.prepare_release_notes("1.2.3", payload, source)
    bootstrap = tmp_path / "HarkenSearchBootstrap.exe"
    bootstrap.write_bytes(b"bootstrap-test-fixture")
    archive = build_deterministic_zip(payload, bootstrap, tmp_path / "update.zip")
    with zipfile.ZipFile(archive) as package:
        assert "aris_release_notes.json" in package.namelist()
        included = json.loads(package.read("aris_release_notes.json"))
    assert included["releases"][0]["version"] == "1.2.3"
    assert included["releases"][0]["contributors"] == ["Harken Search Team"]


@pytest.mark.parametrize("release_date", ["2026-02-30", "2026-1-2", "not-a-date"])
def test_package_gate_rejects_invalid_dates(tmp_path, release_date):
    source = tmp_path / "history.json"
    source.write_text(json.dumps(history(release_date=release_date)), encoding="utf-8")
    with pytest.raises(ValueError, match="release_date"):
        pack_engine.prepare_release_notes("1.2.3", tmp_path / "release", source)


def test_update_payload_replaces_old_notes_and_preserves_readable_history(tmp_path):
    old = history(version="1.2.2")["releases"][0]
    del old["headline_en"]
    del old["items"][0]["title_en"]
    del old["items"][0]["text_en"]
    document = history(
        items=[],
        contributors=["HarkenDeveloper-zhongziyu"],
        sections=[{"title": "本次更新", "title_en": "This update", "items": [{
            "name": "HarkenDeveloper-zhongziyu",
            "list": [{
                "title": "更新说明",
                "description": "更新后可阅读本次改动。",
                "title_en": "Release notes",
                "description_en": "Read the changes after updating.",
            }],
        }]}],
    )
    document["releases"].append(old)
    source = tmp_path / "history.json"
    source.write_text(json.dumps(document, ensure_ascii=False), encoding="utf-8")
    payload = tmp_path / "payload"
    notes = pack_engine.prepare_release_notes("1.2.3", payload, source)
    bootstrap = tmp_path / "HarkenSearchBootstrap.exe"
    bootstrap.write_bytes(b"bootstrap-test-fixture")
    archive = build_deterministic_zip(payload, bootstrap, tmp_path / "update.zip")
    installed = tmp_path / "installed"
    pack_engine.write_release_notes_file(installed, {"schema_version": 2, "releases": [old]})
    with zipfile.ZipFile(archive) as package:
        package.extractall(installed)
    delivered = installed / pack_engine.RELEASE_NOTES_FILENAME
    assert delivered.read_bytes() == notes.read_bytes()
    assert json.loads(delivered.read_text(encoding="utf-8")) == document


def test_qa_exe_package_bundles_current_release_notes():
    script = (ROOT / "scripts/package_qa_exe.ps1").read_text(encoding="utf-8")
    assert '"aris_release_notes.json",' in script
    assert "--prepare-release-notes" in script
    assert 'QA release notes preparation failed' in script
    allowlist_start = script.index("$runtimeFileAllowlist = @(")
    allowlist_end = script.index(")", allowlist_start)
    assert script.index('"aris_release_notes.json",') < allowlist_end
    assert script.index("--prepare-release-notes") < allowlist_start or \
        script.index("--prepare-release-notes") > allowlist_end
