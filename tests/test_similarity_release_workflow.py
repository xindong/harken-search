import hashlib
import json
from pathlib import Path

import pytest

from tools import prepare_similarity_release_assets
from tools.prepare_similarity_release_assets import PINNED
from tools.verify_release_assembly import PINNED_SIMILARITY_SHA256, configured_similarity_files


ROOT = Path(__file__).resolve().parents[1]


def test_asset_staging_and_package_gate_pin_identical_hashes():
    assert {Path(name).name: digest for name, digest in PINNED_SIMILARITY_SHA256.items()} == PINNED


def test_official_package_fetches_and_requires_pinned_similarity_bundle():
    workflow = (ROOT / ".github/workflows/package-update.yml").read_text(encoding="utf-8")
    for required in (
        "HARKEN_SIMILARITY_MODEL_BASE_URL",
        "prepare_similarity_release_assets.py",
        "-DHARKEN_ONNXRUNTIME_ROOT=",
        "-DHARKEN_SIMILARITY_MODEL_DIR=",
        "--require-similarity",
    ):
        assert required in workflow


def test_official_similarity_components_are_declared_as_distributed():
    metadata = json.loads((ROOT / "THIRD_PARTY_COMPONENTS.json").read_text(encoding="utf-8"))
    components = {component["name"]: component for component in metadata["components"]}

    assert components["ONNX Runtime"]["distributed"] is True
    assert components["LAION CLAP HTSAT unfused audio encoder"]["distributed"] is True
    assert set(configured_similarity_files(ROOT)) == set(PINNED_SIMILARITY_SHA256)


@pytest.mark.parametrize("corrupt_model", [False, True])
def test_models_only_stages_pinned_assets_without_windows_sdk(tmp_path, monkeypatch, corrupt_model):
    base_url = "https://example.invalid/models"
    assets = {
        "clap-audio.onnx": b"model",
        "clap-mel-filters.f64": b"filters",
        "clap-window.f64": b"window",
    }
    monkeypatch.setattr(prepare_similarity_release_assets, "PINNED", {
        name: hashlib.sha256(content).hexdigest() for name, content in assets.items()
    })

    def fetch_model(url, target):
        assert url == f"{base_url}/{target.name}"
        content = b"corrupted" if corrupt_model and target.name == "clap-window.f64" else assets[target.name]
        target.write_bytes(content)

    monkeypatch.setattr(prepare_similarity_release_assets, "fetch", fetch_model)
    args = ["--models-only", "--model-base-url", base_url, "--output", str(tmp_path)]
    if corrupt_model:
        with pytest.raises(ValueError, match=r"wrong SHA256: .*clap-window\.f64"):
            prepare_similarity_release_assets.main(args)
    else:
        prepare_similarity_release_assets.main(args)
        assert {path.relative_to(tmp_path).as_posix() for path in tmp_path.rglob("*") if path.is_file()} == {
            f"models/clap/{name}" for name in assets
        }


def test_models_only_rejects_windows_sdk_archive(tmp_path, capsys):
    with pytest.raises(SystemExit) as error:
        prepare_similarity_release_assets.main([
            "--models-only", "--model-source-dir", str(tmp_path), "--output", str(tmp_path),
            "--sdk-archive", "sdk.zip",
        ])
    assert error.value.code == 2
    assert "--sdk-archive cannot be combined with --models-only" in capsys.readouterr().err
