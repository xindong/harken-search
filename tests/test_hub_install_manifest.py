"""The signed install manifest that lets Harken Hub trust a Harken Search installer."""

from __future__ import annotations

import base64
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import struct
import subprocess
import sys

import pytest
from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from cryptography.hazmat.primitives.serialization import Encoding, NoEncryption, PrivateFormat, PublicFormat

from tools import hub_install_manifest as hub


ROOT = Path(__file__).resolve().parents[1]
SAMPLES = ROOT / "tests" / "fixtures" / "hub_install_manifest"
SIGNER = "Example Signer Ltd."
VERSION = "1.2.3"
MIRROR = f"https://downloads.example/releases/v{VERSION}/"
PUBLISHED = "2026-12-28T00:00:00Z"
NOW = datetime(2026, 12, 29, tzinfo=timezone.utc)
# All shared samples are inside their validity period at this moment.
SAMPLE_NOW = datetime(2027, 1, 10, 12, tzinfo=timezone.utc)


def _code_signed(body: bytes) -> bytes:
    """Stand in for code signing: the digest in front covers the body."""
    return b"signed:" + hashlib.sha256(body).hexdigest().encode("ascii") + b"\n" + body


def _fake_code_signature(package: Path) -> hub.CodeSignature:
    seal, _, body = package.read_bytes().partition(b"\n")
    if not seal.startswith(b"signed:"):
        return hub.CodeSignature("NotSigned", "", False)
    intact = _code_signed(body).startswith(seal)
    return hub.CodeSignature("Valid" if intact else "HashMismatch", SIGNER, True)


class Release:
    """One release environment with its own key and a code-signed installer."""

    def __init__(self, directory: Path) -> None:
        key = Ed25519PrivateKey.generate()
        self.private = base64.b64encode(key.private_bytes(Encoding.Raw, PrivateFormat.Raw, NoEncryption())).decode()
        self.public = key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
        self.package = self.installer(directory / "first", b"installer bytes")
        self.other_package = self.installer(directory / "second", b"other installer")

    @staticmethod
    def installer(directory: Path, body: bytes) -> Path:
        directory.mkdir()
        path = directory / hub.installer_name(VERSION)
        path.write_bytes(_code_signed(body))
        return path

    def generate(self, package: Path | None = None, **changes: object) -> bytes:
        package = package or self.package
        options = {
            "version": VERSION, "build_id": "a" * 40, "package_url": MIRROR + package.name, "signer": SIGNER,
            "public_key": self.public, "valid_days": 14, "previous": None, "published_at": PUBLISHED,
        }
        return hub.generate(package, **{**options, **changes})

    def renew(self, previous: bytes, package: Path | None = None, **changes: object) -> bytes:
        options = {
            "signer": SIGNER, "public_key": self.public, "valid_days": 14, "published_at": "2027-01-08T00:00:00Z",
        }
        return hub.renew(previous, package or self.package, **{**options, **changes})

    def disable(self, previous: bytes, **changes: object) -> bytes:
        options = {"public_key": self.public, "valid_days": 14, "published_at": "2027-01-08T00:00:00Z"}
        return hub.disable(previous, **{**options, **changes})

    def verify(self, manifest: bytes, **changes: object) -> dict[str, object]:
        return hub.verify(manifest, **{"public_key": self.public, "now": NOW, **changes})


@pytest.fixture
def release(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Release:
    result = Release(tmp_path)
    monkeypatch.setenv(hub.KEY_ENV, result.private)
    monkeypatch.setattr(hub, "read_code_signature", _fake_code_signature)
    return result


def _refused(code: str, action: object, *args: object, **options: object) -> str:
    with pytest.raises(hub.ManifestError) as refusal:
        action(*args, **options)
    assert refusal.value.code == code, str(refusal.value)
    return str(refusal.value)


def _payload(manifest: bytes) -> dict[str, object]:
    return json.loads(base64.b64decode(json.loads(manifest)["payloadBase64"]))


def _resign(private: str, body: bytes) -> bytes:
    """Sign any payload, including ones the tool itself refuses to write."""
    key = Ed25519PrivateKey.from_private_bytes(base64.b64decode(private))
    return json.dumps({
        "algorithm": "ed25519",
        "payloadBase64": base64.b64encode(body).decode("ascii"),
        "signatureBase64": base64.b64encode(key.sign(body)).decode("ascii"),
    }).encode("ascii")


def _hub_refusal(manifest: bytes, public_key: bytes, now: datetime) -> str | None:
    """Port of the checks in Hub's current ManifestVerifier::verify on Windows x64.

    Source: xindong/harken-studio at fd9683a4. It guards the promise that today's
    Hub reads an active manifest and refuses a disabled one.
    """
    envelope = json.loads(manifest)
    body = base64.b64decode(envelope["payloadBase64"], validate=True)
    signature = base64.b64decode(envelope["signatureBase64"], validate=True)
    if envelope["algorithm"] != "ed25519" or len(signature) != 64:
        return "envelope"
    try:
        Ed25519PublicKey.from_public_bytes(public_key).verify(signature, body)
    except InvalidSignature:
        return "signature"
    payload = json.loads(body)
    if any(not isinstance(payload.get(name), str) or not payload[name]
           for name in ("product", "version", "buildId", "channel", "sha256")):
        return "required fields"
    if not re.fullmatch(r"[0-9a-fA-F]{64}", payload["sha256"]):
        return "sha256"
    if any(not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9._-]{0,127}", payload[name]) or ".." in payload[name]
           for name in ("version", "buildId", "channel")):
        return "identity"
    if payload["packageSize"] <= 0 or payload["releaseSequence"] < 0:
        return "numbers"
    datetime.fromisoformat(payload["publishedAt"].replace("Z", "+00:00"))
    if datetime.fromisoformat(payload["expiresAt"].replace("Z", "+00:00")) <= now:
        return "expired"
    if payload["platform"] != "windows" or payload["architecture"] != "x64":
        return "platform"
    return None


# --- A normal release ---------------------------------------------------------

def test_code_signed_installer_gets_a_manifest_that_hub_can_read(release: Release) -> None:
    manifest = release.generate()
    content = release.package.read_bytes()
    assert release.verify(manifest, package=release.package, signer=SIGNER) == {
        "product": "HarkenSearch", "version": VERSION, "buildId": "a" * 40, "channel": "stable",
        "platform": "windows", "architecture": "x64", "status": "active",
        "packageUrl": MIRROR + release.package.name,
        "packageSize": len(content), "sha256": hashlib.sha256(content).hexdigest(),
        "releaseSequence": 1, "publishedAt": PUBLISHED, "expiresAt": "2027-01-11T00:00:00Z",
    }
    assert _hub_refusal(manifest, release.public, NOW) is None


def test_next_release_takes_the_next_sequence(release: Release) -> None:
    first = release.generate(sequence=7)
    second = release.generate(release.other_package, previous=first)
    assert _payload(second)["releaseSequence"] == 8
    release.verify(second, previous=first)


# --- A changed installer ------------------------------------------------------

@pytest.mark.parametrize("change", [
    pytest.param(lambda data: data[:-1] + bytes([data[-1] ^ 1]), id="one-bit"),
    pytest.param(lambda data: data[:-1], id="truncated"),
    pytest.param(lambda data: data + b"\0", id="appended"),
])
def test_changed_installer_is_refused_everywhere(release: Release, change: object) -> None:
    manifest = release.generate()
    release.package.write_bytes(change(release.package.read_bytes()))
    _refused("package_changed", release.verify, manifest, package=release.package, signer=SIGNER)
    _refused("package_changed", release.renew, manifest)
    _refused("package_tampered", release.generate)


# --- An unsigned or wrongly signed installer ----------------------------------

def test_unsigned_installer_is_refused(release: Release) -> None:
    release.package.write_bytes(b"never code signed")
    _refused("package_unsigned", release.generate)

    # Even a correctly signed manifest does not make an unsigned installer acceptable.
    content = release.package.read_bytes()
    payload = _payload(release.generate(release.other_package))
    payload.update(packageSize=len(content), sha256=hashlib.sha256(content).hexdigest())
    manifest = _resign(release.private, json.dumps(payload).encode("ascii"))
    _refused("package_unsigned", release.verify, manifest, package=release.package, signer=SIGNER)
    _refused("package_unsigned", release.renew, manifest)


@pytest.mark.parametrize(("signature", "code"), [
    (hub.CodeSignature("Valid", "Somebody Else", True), "package_signer_unexpected"),
    (hub.CodeSignature("Valid", SIGNER + " (Test)", True), "package_signer_unexpected"),
    (hub.CodeSignature("Valid", SIGNER, False), "package_timestamp_missing"),
    (hub.CodeSignature("NotTrusted", SIGNER, True), "package_signature_invalid"),
    (hub.CodeSignature("UnknownError", "", False), "package_signature_invalid"),
])
def test_only_a_trusted_timestamped_company_signature_is_accepted(
    release: Release, monkeypatch: pytest.MonkeyPatch, signature: hub.CodeSignature, code: str,
) -> None:
    monkeypatch.setattr(hub, "read_code_signature", lambda package: signature)
    _refused(code, release.generate)


def test_checking_an_installer_requires_the_expected_signer(release: Release) -> None:
    _refused("signer_required", release.generate, signer=" ")
    _refused("signer_required", release.verify, release.generate(), package=release.package)


@pytest.mark.skipif(sys.platform != "win32", reason="Authenticode is a Windows facility")
def test_windows_reports_a_real_unsigned_program(tmp_path: Path) -> None:
    # The smallest 64-bit program image Windows still recognises, without a certificate table.
    image = bytearray(0x400)
    image[:2] = b"MZ"
    struct.pack_into("<I", image, 0x3C, 0x80)
    struct.pack_into("<4sHHIIIHH", image, 0x80, b"PE\0\0", 0x8664, 1, 0, 0, 0, 0xF0, 0x22)
    struct.pack_into("<HBBIIIII", image, 0x98, 0x20B, 14, 0, 0x200, 0, 0, 0x1000, 0x1000)
    struct.pack_into("<QIIHHHHHHIIIIHH", image, 0xB0, 0x140000000, 0x1000, 0x200, 6, 0, 0, 0, 6, 0, 0, 0x2000, 0x200, 0, 3, 0)
    struct.pack_into("<QQQQII", image, 0xE0, 0x100000, 0x1000, 0x100000, 0x1000, 0, 16)
    struct.pack_into("<8sIIIIIIHHI", image, 0x188, b".text", 1, 0x1000, 0x200, 0x200, 0, 0, 0, 0, 0x60000020)
    package = tmp_path / "it's a [test] setup.exe"
    package.write_bytes(image)
    assert hub.read_code_signature(package) == hub.CodeSignature("NotSigned", "", False)


# --- The same sequence for another installer ----------------------------------

def test_one_sequence_cannot_change_its_installer(release: Release) -> None:
    first = release.generate()
    _refused("sequence_package_changed", release.generate, release.other_package, previous=first, sequence=1)
    # The same check protects a reader that is handed two signed manifests.
    swapped = release.generate(release.other_package)
    _refused("sequence_package_changed", release.verify, swapped, previous=first)


def test_sequence_never_goes_back_or_gets_reused(release: Release) -> None:
    first = release.generate(sequence=5)
    _refused("sequence_regressed", release.generate, previous=first, sequence=4)
    _refused("sequence_reused", release.generate, previous=first, sequence=5, valid_days=20)
    _refused("sequence_reused", release.renew, first, sequence=5)
    _refused("sequence_reused", release.disable, first, sequence=5)


def test_repeating_a_step_gives_back_the_same_file(release: Release) -> None:
    # A retry may start from the manifest before the step or from its own result.
    first = release.generate()
    assert release.generate(sequence=1) == release.generate(previous=first, sequence=1) == first
    renewed = release.renew(first)
    assert release.renew(first, sequence=2) == release.renew(renewed, sequence=2) == renewed
    disabled = release.disable(renewed)
    assert release.disable(renewed, sequence=3) == release.disable(disabled, sequence=3) == disabled


# --- Renewal ------------------------------------------------------------------

def test_renewal_only_extends_the_same_installer(release: Release) -> None:
    first = release.generate()
    renewed = release.renew(first)
    before, after = _payload(first), _payload(renewed)
    changed = {name for name in after if after[name] != before[name]}
    assert changed == {"releaseSequence", "publishedAt", "expiresAt"}
    assert (after["releaseSequence"], after["expiresAt"]) == (2, "2027-01-22T00:00:00Z")

    after_first_expiry = datetime(2027, 1, 12, tzinfo=timezone.utc)
    _refused("manifest_expired", release.verify, first, now=after_first_expiry)
    release.verify(renewed, now=after_first_expiry, previous=first, package=release.package, signer=SIGNER)
    assert _hub_refusal(first, release.public, after_first_expiry) == "expired"
    assert _hub_refusal(renewed, release.public, after_first_expiry) is None


def test_expired_manifest_can_still_be_renewed(release: Release) -> None:
    renewed = release.renew(release.generate(), published_at="2027-06-01T00:00:00Z")
    assert _payload(renewed)["expiresAt"] == "2027-06-15T00:00:00Z"


def test_renewal_must_move_the_expiry_forward(release: Release) -> None:
    _refused("renewal_not_later", release.renew, release.generate(), valid_days=3)


# --- Disabling ----------------------------------------------------------------

def test_disabled_manifest_offers_no_installer(release: Release) -> None:
    first = release.generate()
    disabled = release.disable(first)
    payload = release.verify(disabled, expected_status="disabled", previous=first)
    assert payload["status"] == "disabled" and payload["releaseSequence"] == 2
    assert payload["version"] == VERSION
    assert not {"packageUrl", "packageSize", "sha256"} & set(payload)

    _refused("manifest_disabled", release.verify, disabled)
    _refused("manifest_disabled", release.renew, disabled)
    _refused("manifest_active", release.verify, first, expected_status="disabled")
    # A Hub that does not know the "status" field must fail closed as well.
    assert _hub_refusal(disabled, release.public, NOW) == "required fields"


def test_old_manifest_cannot_undo_disabling_but_a_new_release_can(release: Release) -> None:
    first = release.generate()
    disabled = release.disable(first)
    _refused("sequence_regressed", release.verify, first, previous=disabled)
    restored = release.generate(previous=disabled, published_at="2027-01-09T00:00:00Z")
    assert release.verify(restored, previous=disabled)["releaseSequence"] == 3


# --- Forged, damaged or malformed input ---------------------------------------

def test_manifest_signed_with_another_key_or_edited_is_refused(release: Release) -> None:
    manifest = release.generate()
    stranger = Ed25519PrivateKey.generate().public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
    _refused("manifest_signature_invalid", release.verify, manifest, public_key=stranger)

    envelope = json.loads(manifest)
    edited = base64.b64decode(envelope["payloadBase64"]).replace(b'"releaseSequence": 1', b'"releaseSequence": 9')
    envelope["payloadBase64"] = base64.b64encode(edited).decode("ascii")
    forged = json.dumps(envelope).encode("ascii")
    _refused("manifest_signature_invalid", release.verify, forged)
    # Nothing may be built on top of a forged manifest either.
    _refused("manifest_signature_invalid", release.generate, previous=forged)
    _refused("manifest_signature_invalid", release.renew, forged)
    _refused("manifest_signature_invalid", release.disable, forged)


@pytest.mark.parametrize("manifest", [
    b"", b"[]", b"null", b"\xff\xfe", b'{"algorithm": "ed25519"}',
    b'{"algorithm": "none", "payloadBase64": "e30=", "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "payloadBase64": "*", "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "payloadBase64": 1, "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "algorithm": "ed25519", "payloadBase64": "e30=", "signatureBase64": "e30="}',
])
def test_file_that_is_not_a_manifest_is_refused(release: Release, manifest: bytes) -> None:
    _refused("manifest_malformed", release.verify, manifest)


@pytest.mark.parametrize(("change", "code"), [
    ({"unexpected": 1}, "manifest_malformed"),
    ({"status": "paused"}, "manifest_malformed"),
    ({"status": "disabled"}, "manifest_malformed"),
    ({"product": "HarkenStudio"}, "field_invalid"),
    ({"platform": "mac"}, "field_invalid"),
    ({"releaseSequence": True}, "field_invalid"),
    ({"releaseSequence": 0}, "field_invalid"),
    ({"packageSize": "69"}, "field_invalid"),
    ({"sha256": "A" * 64}, "field_invalid"),
    ({"expiresAt": PUBLISHED}, "field_invalid"),
    ({"publishedAt": "2026-12-28"}, "field_invalid"),
    ({"publishedAt": None}, "field_invalid"),
])
def test_signed_payload_must_still_have_the_expected_shape(
    release: Release, change: dict[str, object], code: str,
) -> None:
    body = json.dumps({**_payload(release.generate()), **change}).encode("ascii")
    _refused(code, release.verify, _resign(release.private, body))


@pytest.mark.parametrize(("change", "code"), [
    ({"package_url": "http://downloads.example/" + hub.installer_name(VERSION)}, "field_invalid"),
    ({"package_url": "https://user@downloads.example/" + hub.installer_name(VERSION)}, "field_invalid"),
    ({"package_url": "https://downloads.example/../" + hub.installer_name(VERSION)}, "field_invalid"),
    ({"package_url": MIRROR + hub.installer_name(VERSION) + "?token=1"}, "field_invalid"),
    ({"package_url": MIRROR + hub.installer_name("1.2.4")}, "field_invalid"),
    ({"build_id": "a..b"}, "field_invalid"),
    ({"build_id": ""}, "field_invalid"),
    ({"version": "1.2.4"}, "package_name_unexpected"),
    ({"sequence": 0}, "field_invalid"),
    ({"valid_days": 0}, "validity_invalid"),
    ({"valid_days": hub.MAX_VALID_DAYS + 1}, "validity_invalid"),
    ({"published_at": "2026-12-28 00:00"}, "time_invalid"),
])
def test_release_inputs_are_checked_before_signing(
    release: Release, change: dict[str, object], code: str,
) -> None:
    _refused(code, release.generate, **change)


def test_wrong_signing_key_is_refused_without_showing_it(
    release: Release, monkeypatch: pytest.MonkeyPatch,
) -> None:
    monkeypatch.delenv(hub.KEY_ENV)
    _refused("key_missing", release.generate)
    monkeypatch.setenv(hub.KEY_ENV, "not-a-key-but-still-private")
    assert "not-a-key" not in _refused("key_malformed", release.generate)
    monkeypatch.setenv(hub.KEY_ENV, base64.b64encode(b"k" * 32).decode("ascii"))
    _refused("key_mismatch", release.generate)


# --- Command line -------------------------------------------------------------

def test_command_line_covers_the_whole_life_of_a_manifest(
    release: Release, tmp_path: Path, capsys: pytest.CaptureFixture[str],
) -> None:
    online = tmp_path / "out" / "search-manifest.json"
    key = ["--public-key", base64.b64encode(release.public).decode("ascii")]
    package = ["--package", str(release.package), "--signer", SIGNER]
    identity = ["--version", VERSION, "--build-id", "b" * 40, "--package-url", MIRROR + release.package.name]

    def run(*arguments: str) -> dict[str, object]:
        assert hub.main([*arguments, *key]) == 0
        return json.loads(capsys.readouterr().out)

    lifetime = ["--valid-days", "14", "--output", str(online)]
    created = run("generate", *package, *identity, "--first-release", *lifetime)
    assert created["payload"] == _payload(online.read_bytes())
    checked = run("verify", "--manifest", str(online), *package)
    assert checked["packageChecked"] is True and checked["payload"]["status"] == "active"
    assert run("verify", "--manifest", str(online))["packageChecked"] is False

    in_place = ["--previous", str(online), "--valid-days", "30", "--output", str(online)]
    assert run("renew", *package, *in_place)["payload"]["releaseSequence"] == 2
    assert run("disable", *in_place)["payload"]["releaseSequence"] == 3
    assert run("verify", "--manifest", str(online), "--status", "disabled")["payload"]["status"] == "disabled"
    assert [path.name for path in online.parent.iterdir()] == [online.name]

    # A refused step reports why and leaves the current file alone.
    before = online.read_bytes()
    assert hub.main(["renew", *package, *in_place, *key]) == 1
    captured = capsys.readouterr()
    assert "[manifest_disabled]" in captured.err and captured.out == ""
    assert online.read_bytes() == before


def test_first_release_must_be_stated(release: Release, tmp_path: Path) -> None:
    with pytest.raises(SystemExit) as usage:
        hub.main([
            "generate", "--package", str(release.package), "--signer", SIGNER, "--version", VERSION,
            "--build-id", "b", "--package-url", MIRROR + release.package.name, "--valid-days", "14",
            "--output", str(tmp_path / "manifest.json"), "--public-key", base64.b64encode(release.public).decode(),
        ])
    assert usage.value.code == 2


# --- Samples shared with Hub --------------------------------------------------

def _sample(name: str) -> bytes:
    return (SAMPLES / name).read_bytes()


def test_samples_are_exactly_what_the_tool_writes(tmp_path: Path) -> None:
    spec = importlib.util.spec_from_file_location("hub_manifest_samples", SAMPLES / "make_samples.py")
    samples = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(samples)
    samples.write_samples(tmp_path)
    written = {path.name: path.read_bytes() for path in tmp_path.iterdir()}
    assert len(written) == 6
    assert written == {name: _sample(name) for name in written}


def test_samples_cover_each_case_hub_has_to_handle() -> None:
    key = json.loads(_sample("public-key.json"))
    public = base64.b64decode(key["publicKeyBase64"])
    assert public.hex() == key["publicKeyHex"] and key["usage"] == "TEST ONLY"
    options = {"public_key": public, "now": SAMPLE_NOW}
    active, renewed = _sample("search-manifest.json"), _sample("search-manifest.renewed.json")
    disabled, swapped = _sample("search-manifest.disabled.json"), _sample("search-manifest.same-sequence.json")

    package = _sample("sample-package.bin")
    for manifest in (active, renewed):
        payload = hub.verify(manifest, **options)
        assert payload["packageSize"] == len(package)
        assert payload["sha256"] == hashlib.sha256(package).hexdigest()
        assert _hub_refusal(manifest, public, SAMPLE_NOW) is None
    hub.verify(renewed, previous=active, **options)
    hub.verify(disabled, previous=renewed, expected_status="disabled", **options)
    assert _hub_refusal(disabled, public, SAMPLE_NOW) == "required fields"
    assert _hub_refusal(swapped, public, SAMPLE_NOW) is None
    _refused("sequence_package_changed", hub.verify, swapped, previous=active, **options)


def test_script_reports_a_refusal_in_readable_utf8() -> None:
    key = json.loads(_sample("public-key.json"))["publicKeyBase64"]
    result = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "hub_install_manifest.py"), "verify",
         "--manifest", str(SAMPLES / "search-manifest.disabled.json"), "--public-key", key],
        capture_output=True, check=False,
    )
    assert result.returncode == 1 and result.stdout == b""
    assert result.stderr.decode("utf-8").strip() == "未通过 [manifest_disabled]：清单已停用，不能据此安装。"
