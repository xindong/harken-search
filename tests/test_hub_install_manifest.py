"""The signed install manifest that lets Harken Hub trust a Harken Search installer."""

from __future__ import annotations

import base64
from datetime import datetime, timedelta, timezone
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import re
import shlex
import shutil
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
NAME = hub.installer_name(VERSION)
URL = f"https://downloads.example/releases/v{VERSION}/{NAME}"
PUBLISHED, RENEWED = "2026-12-28T00:00:00Z", "2027-01-08T00:00:00Z"
# The first manifest, its renewal and every shared sample are valid at this moment.
NOW = datetime(2027, 1, 10, 12, tzinfo=timezone.utc)
REAL_CLOCK = hub._now
windows_only = pytest.mark.skipif(sys.platform != "win32", reason="Authenticode is a Windows facility")


def _code_signed(body: bytes) -> bytes:
    """Stand in for code signing: the digest in front covers the body."""
    return b"signed:" + hashlib.sha256(body).hexdigest().encode("ascii") + b"\n" + body


def _fake_code_signature(package: Path) -> hub.CodeSignature:
    seal, _, body = package.read_bytes().partition(b"\n")
    if not seal.startswith(b"signed:"):
        return hub.CodeSignature("NotSigned", "", False, "")
    intact = _code_signed(body).startswith(seal)
    return hub.CodeSignature("Valid" if intact else "HashMismatch", SIGNER, True, VERSION)


class Release:
    """One release environment with its own key and two code-signed installers."""

    def __init__(self, directory: Path) -> None:
        key = Ed25519PrivateKey.generate()
        self.private = base64.b64encode(key.private_bytes(Encoding.Raw, PrivateFormat.Raw, NoEncryption())).decode()
        self.public = key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
        self.package = self.installer(directory / "first", _code_signed(b"installer bytes"))
        self.other_package = self.installer(directory / "second", _code_signed(b"other installer"))

    @staticmethod
    def installer(directory: Path, content: bytes) -> Path:
        directory.mkdir()
        path = directory / NAME
        path.write_bytes(content)
        return path

    def generate(self, package: Path | None = None, **changes: object) -> bytes:
        options = {
            "version": VERSION, "build_id": "a" * 40, "package_url": URL, "signer": SIGNER,
            "public_key": self.public, "valid_days": 14, "previous": None, "published_at": PUBLISHED,
        }
        return hub.generate(package or self.package, **{**options, **changes})

    def renew(self, previous: bytes, **changes: object) -> bytes:
        options = {"signer": SIGNER, "public_key": self.public, "valid_days": 14, "published_at": RENEWED}
        return hub.renew(previous, self.package, **{**options, **changes})

    def disable(self, previous: bytes, **changes: object) -> bytes:
        options = {"public_key": self.public, "valid_days": 14, "published_at": RENEWED}
        return hub.disable(previous, **{**options, **changes})

    def verify(self, manifest: bytes, **changes: object) -> dict[str, object]:
        options = {"public_key": self.public, "package": self.package, "signer": SIGNER}
        return hub.verify(manifest, **{**options, **changes})


@pytest.fixture
def release(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> Release:
    result = Release(tmp_path)
    monkeypatch.setenv(hub.KEY_ENV, result.private)
    monkeypatch.setattr(hub, "read_code_signature", _fake_code_signature)
    monkeypatch.setattr(hub, "_now", lambda: NOW)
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
    assert release.verify(manifest) == {
        "product": "HarkenSearch", "version": VERSION, "buildId": "a" * 40, "channel": "stable",
        "platform": "windows", "architecture": "x64", "status": "active", "packageUrl": URL,
        "packageSize": len(content), "sha256": hashlib.sha256(content).hexdigest(),
        "releaseSequence": 1, "publishedAt": PUBLISHED, "expiresAt": "2027-01-11T00:00:00Z",
    }
    assert _hub_refusal(manifest, release.public, NOW) is None


def test_next_release_takes_the_next_sequence(release: Release) -> None:
    first = release.generate(sequence=7)
    second = release.generate(release.other_package, previous=first)
    assert _payload(second)["releaseSequence"] == 8
    release.verify(second, previous=first, package=release.other_package)


# --- A changed installer ------------------------------------------------------

@pytest.mark.parametrize("change", [
    pytest.param(lambda data: data[:-1] + bytes([data[-1] ^ 1]), id="one-bit"),
    pytest.param(lambda data: data[:-1], id="truncated"),
    pytest.param(lambda data: data + b"\0", id="appended"),
])
def test_changed_installer_is_refused_everywhere(release: Release, change: object) -> None:
    manifest = release.generate()
    release.package.write_bytes(change(release.package.read_bytes()))
    _refused("package_changed", release.verify, manifest)
    _refused("package_changed", release.renew, manifest)
    _refused("package_tampered", release.generate)


# --- An unsigned or wrongly signed installer ----------------------------------

def test_unsigned_installer_is_refused(release: Release) -> None:
    content = b"never code signed"
    release.package.write_bytes(content)
    _refused("package_unsigned", release.generate)

    # Even a correctly signed manifest does not make an unsigned installer acceptable.
    payload = _payload(release.generate(release.other_package))
    payload.update(packageSize=len(content), sha256=hashlib.sha256(content).hexdigest())
    manifest = _resign(release.private, json.dumps(payload).encode("ascii"))
    _refused("package_unsigned", release.verify, manifest)
    _refused("package_unsigned", release.renew, manifest)


@pytest.mark.parametrize(("signature", "code"), [
    (hub.CodeSignature("Valid", "Somebody Else", True, VERSION), "package_signer_unexpected"),
    (hub.CodeSignature("Valid", SIGNER + " (Test)", True, VERSION), "package_signer_unexpected"),
    (hub.CodeSignature("Valid", SIGNER, False, VERSION), "package_timestamp_missing"),
    (hub.CodeSignature("Valid", SIGNER, True, "1.2.2"), "package_version_unexpected"),
    (hub.CodeSignature("Valid", SIGNER, True, ""), "package_version_unexpected"),
    (hub.CodeSignature("NotTrusted", SIGNER, True, VERSION), "package_signature_invalid"),
    (hub.CodeSignature("UnknownError", "", False, VERSION), "package_signature_invalid"),
])
def test_only_a_trusted_company_signature_on_this_version_is_accepted(
    release: Release, monkeypatch: pytest.MonkeyPatch, signature: hub.CodeSignature, code: str,
) -> None:
    manifest = release.generate()
    monkeypatch.setattr(hub, "read_code_signature", lambda package: signature)
    _refused(code, release.generate)
    _refused(code, release.renew, manifest)
    _refused(code, release.verify, manifest)


def test_active_manifest_is_never_accepted_without_checking_the_installer(release: Release) -> None:
    manifest = release.generate()
    _refused("package_required", release.verify, manifest, package=None)
    _refused("signer_required", release.verify, manifest, signer="")
    _refused("signer_required", release.generate, signer=" ")


@windows_only
def test_windows_reports_a_real_code_signature(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setenv(hub.KEY_ENV, "stays in this process")
    environments, run = [], subprocess.run

    def recording_run(*args: object, **options: object) -> object:
        environments.append(options["env"])
        return run(*args, **options)

    monkeypatch.setattr(subprocess, "run", recording_run)
    package = tmp_path / "it's a [test] setup.exe"
    shutil.copyfile(Path(os.environ["SystemRoot"], "System32", "ntdll.dll"), package)
    signature = hub.read_code_signature(package)
    assert (signature.status, signature.signer, signature.timestamped) == ("Valid", "Microsoft Windows", True)
    assert re.fullmatch(r"10\.0\.\d+\.\d+", signature.version)

    content = bytearray(package.read_bytes())
    content[0x2000] ^= 1
    package.write_bytes(content)
    assert hub.read_code_signature(package).status == "HashMismatch"
    assert len(environments) == 2 and not any(hub.KEY_ENV in environment for environment in environments)


@windows_only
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
    package = tmp_path / "setup.exe"
    package.write_bytes(image)
    assert hub.read_code_signature(package) == hub.CodeSignature("NotSigned", "", False, "")


@windows_only
def test_installer_windows_cannot_judge_is_refused(tmp_path: Path) -> None:
    _refused("signature_check_failed", hub.read_code_signature, tmp_path / "missing.exe")


def test_other_systems_cannot_check_an_installer(tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(sys, "platform", "darwin")
    _refused("signature_check_unavailable", hub.read_code_signature, tmp_path / "setup.exe")


# --- The same sequence for another installer ----------------------------------

def test_one_sequence_cannot_change_its_installer(release: Release) -> None:
    first = release.generate()
    _refused("sequence_package_changed", release.generate, release.other_package, previous=first, sequence=1)
    # The same check protects a reader that is handed two signed manifests.
    swapped = release.generate(release.other_package)
    _refused("sequence_package_changed", release.verify, swapped, previous=first, package=release.other_package)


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


# --- Renewal and validity -----------------------------------------------------

def test_renewal_only_extends_the_same_installer(release: Release, monkeypatch: pytest.MonkeyPatch) -> None:
    first = release.generate()
    renewed = release.renew(first)
    before, after = _payload(first), _payload(renewed)
    changed = {name for name in after if after[name] != before[name]}
    assert changed == {"releaseSequence", "publishedAt", "expiresAt"}
    assert (after["releaseSequence"], after["expiresAt"]) == (2, "2027-01-22T00:00:00Z")

    after_first_expiry = datetime(2027, 1, 12, tzinfo=timezone.utc)
    monkeypatch.setattr(hub, "_now", lambda: after_first_expiry)
    _refused("manifest_expired", release.verify, first)
    release.verify(renewed, previous=first)
    assert _hub_refusal(first, release.public, after_first_expiry) == "expired"
    assert _hub_refusal(renewed, release.public, after_first_expiry) is None


def test_expired_manifest_can_still_be_renewed(release: Release, monkeypatch: pytest.MonkeyPatch) -> None:
    first = release.generate()
    monkeypatch.setattr(hub, "_now", lambda: datetime(2027, 6, 1, tzinfo=timezone.utc))
    assert _payload(release.renew(first, published_at=None))["expiresAt"] == "2027-06-15T00:00:00Z"


def test_renewal_must_move_the_expiry_forward(release: Release) -> None:
    _refused("renewal_not_later", release.renew, release.generate(), valid_days=3)


def test_manifest_starts_now_unless_told_otherwise(release: Release) -> None:
    assert _payload(release.generate(published_at=None))["publishedAt"] == "2027-01-10T12:00:00Z"
    assert abs(REAL_CLOCK() - datetime.now(timezone.utc)) < timedelta(minutes=1)


def test_wrong_issue_time_is_refused(release: Release, monkeypatch: pytest.MonkeyPatch) -> None:
    _refused("manifest_not_yet_valid", release.generate, published_at="2027-01-10T12:05:01Z")
    release.generate(published_at="2027-01-10T12:05:00Z")
    # Fourteen days later is this very second, so it would be signed already expired.
    _refused("manifest_expired", release.generate, published_at="2026-12-27T12:00:00Z")
    _refused("manifest_expired", release.disable, release.generate(), published_at="2026-12-27T12:00:00Z")

    monkeypatch.setattr(hub, "_now", lambda: datetime(2072, 1, 1, tzinfo=timezone.utc))
    far_ahead = release.generate(published_at=None)
    monkeypatch.setattr(hub, "_now", lambda: NOW)
    _refused("manifest_not_yet_valid", release.verify, far_ahead)


# --- Disabling ----------------------------------------------------------------

def test_disabled_manifest_offers_no_installer(release: Release) -> None:
    first = release.generate()
    disabled = release.disable(first)
    payload = release.verify(disabled, expected_status="disabled", previous=first, package=None)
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
    b"", b"[]", b"null", b"\xff\xfe", pytest.param(b"[" * 100_000, id="nested-too-deep"), b'{"algorithm": "ed25519"}',
    b'{"algorithm": "none", "payloadBase64": "e30=", "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "payloadBase64": "*", "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "payloadBase64": 1, "signatureBase64": "e30="}',
    b'{"algorithm": "ed25519", "algorithm": "ed25519", "payloadBase64": "e30=", "signatureBase64": "e30="}',
])
def test_file_that_is_not_a_manifest_is_refused(release: Release, manifest: bytes) -> None:
    _refused("manifest_malformed", release.verify, manifest)


@pytest.mark.parametrize("encoding", ["utf-16", "utf-8-sig"])
def test_manifest_resaved_in_another_encoding_is_refused(release: Release, encoding: str) -> None:
    _refused("manifest_malformed", release.verify, release.generate().decode("ascii").encode(encoding))


@pytest.mark.parametrize(("change", "code"), [
    ({"unexpected": 1}, "manifest_malformed"),
    ({"status": "paused"}, "manifest_malformed"),
    ({"status": "disabled"}, "manifest_malformed"),
    ({"product": "HarkenStudio"}, "field_invalid"),
    ({"platform": "mac"}, "field_invalid"),
    ({"releaseSequence": True}, "field_invalid"),
    ({"releaseSequence": 0}, "field_invalid"),
    ({"releaseSequence": 2 ** 63}, "field_invalid"),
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
    ({"package_url": f"http://downloads.example/{NAME}"}, "field_invalid"),
    ({"package_url": f"https://user@downloads.example/{NAME}"}, "field_invalid"),
    ({"package_url": f"https://downloads.example/../{NAME}"}, "field_invalid"),
    ({"package_url": f"{URL}?token=1"}, "field_invalid"),
    ({"package_url": URL.replace("setup", "portable")}, "field_invalid"),
    ({"build_id": "a..b"}, "field_invalid"),
    ({"build_id": ""}, "field_invalid"),
    ({"version": "1.2.4"}, "package_name_unexpected"),
    ({"sequence": 0}, "field_invalid"),
    ({"sequence": 2 ** 63}, "field_invalid"),
    ({"valid_days": 0}, "validity_invalid"),
    ({"valid_days": hub.MAX_VALID_DAYS + 1}, "validity_invalid"),
    ({"published_at": "2026-12-28 00:00"}, "time_invalid"),
    ({"published_at": "9999-12-31T00:00:00Z"}, "time_invalid"),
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


# --- Command line, as the release process calls it ----------------------------

FIRST, SECOND, CHANGED, UNSIGNED = (
    f"--package {folder}/{NAME} --signer '{SIGNER}'" for folder in ("first", "second", "changed", "unsigned"))
SOMEBODY = f"--package first/{NAME} --signer Somebody"
DETAILS = f"--version {VERSION} --build-id {'a' * 40} --package-url {URL}"
NEW = "--valid-days 14 --output new.json"


@pytest.fixture
def command(
    release: Release, tmp_path: Path, monkeypatch: pytest.MonkeyPatch, capsys: pytest.CaptureFixture[str],
) -> object:
    """Run one command line in the release folder; return its exit code, output and error."""
    monkeypatch.chdir(tmp_path)
    key = ["--public-key", base64.b64encode(release.public).decode("ascii")]

    def run(line: str) -> tuple[int, str, str]:
        code = hub.main([*shlex.split(line), *key])
        return code, *capsys.readouterr()

    return run


def test_command_line_covers_the_whole_life_of_a_manifest(command: object, tmp_path: Path) -> None:
    def run(line: str) -> dict[str, object]:
        code, output, error = command(line)
        assert (code, error) == (0, "")
        return json.loads(output)["payload"]

    online = tmp_path / "out" / "online.json"
    created = run(f"generate {FIRST} {DETAILS} --first-release --valid-days 14 --output out/online.json")
    assert created == _payload(online.read_bytes()) == run(f"verify --manifest out/online.json {FIRST}")
    in_place = "--previous out/online.json --valid-days 30 --output out/online.json"
    assert run(f"renew {FIRST} {in_place}")["releaseSequence"] == 2
    assert run(f"disable {in_place}")["releaseSequence"] == 3
    assert run("verify --manifest out/online.json --status disabled")["status"] == "disabled"
    assert run(f"generate {SECOND} {DETAILS} {in_place}")["releaseSequence"] == 4
    assert [path.name for path in online.parent.iterdir()] == [online.name]


def test_command_line_passes_every_value_on(command: object, release: Release, tmp_path: Path) -> None:
    first = release.generate()
    (tmp_path / "first.json").write_bytes(first)
    stated = {"valid_days": 20, "sequence": 5, "published_at": "2027-01-09T00:00:00Z"}
    options = "--valid-days 20 --sequence 5 --published-at 2027-01-09T00:00:00Z --output new.json"
    for line, expected in (
        (f"generate {SECOND} {DETAILS} --first-release", release.generate(release.other_package, **stated)),
        (f"renew {FIRST} --previous first.json", release.renew(first, **stated)),
        ("disable --previous first.json", release.disable(first, **stated)),
    ):
        assert command(f"{line} {options}")[0] == 0
        assert (tmp_path / "new.json").read_bytes() == expected


@pytest.mark.parametrize(("line", "code"), [
    (f"verify --manifest first.json {CHANGED}", "package_changed"),
    (f"renew --previous first.json {CHANGED} {NEW}", "package_changed"),
    (f"generate --first-release {CHANGED} {DETAILS} {NEW}", "package_tampered"),
    (f"generate --first-release {UNSIGNED} {DETAILS} {NEW}", "package_unsigned"),
    (f"verify --manifest first.json {SOMEBODY}", "package_signer_unexpected"),
    (f"renew --previous first.json {SOMEBODY} {NEW}", "package_signer_unexpected"),
    (f"generate --first-release {SOMEBODY} {DETAILS} {NEW}", "package_signer_unexpected"),
    (f"verify --manifest swapped.json --previous first.json {SECOND}", "sequence_package_changed"),
    (f"generate --previous first.json --sequence 1 {SECOND} {DETAILS} {NEW}", "sequence_package_changed"),
    (f"disable --previous first.json --sequence 1 {NEW}", "sequence_reused"),
    (f"verify --manifest first.json --status disabled {FIRST}", "manifest_active"),
    ("verify --manifest first.json", "package_required"),
    (f"verify --manifest missing.json {FIRST}", "file_error"),
])
def test_command_line_refuses_and_writes_nothing(
    command: object, release: Release, tmp_path: Path, line: str, code: str,
) -> None:
    (tmp_path / "first.json").write_bytes(release.generate())
    (tmp_path / "swapped.json").write_bytes(release.generate(release.other_package))
    release.installer(tmp_path / "changed", release.package.read_bytes() + b"\0")
    release.installer(tmp_path / "unsigned", b"never code signed")
    exit_code, output, error = command(line)
    assert (exit_code, output) == (1, "")
    assert error.startswith(f"未通过 [{code}]：")
    assert not (tmp_path / "new.json").exists()


def test_failed_write_keeps_the_online_file_and_leaves_no_copy(
    command: object, release: Release, tmp_path: Path, monkeypatch: pytest.MonkeyPatch,
) -> None:
    online = tmp_path / "online.json"
    online.write_bytes(release.generate())
    before = online.read_bytes()

    def file_in_use(source: object, target: object) -> None:
        raise PermissionError("in use")

    monkeypatch.setattr(os, "replace", file_in_use)
    code, output, error = command("disable --previous online.json --valid-days 14 --output online.json")
    assert (code, output) == (1, "") and error.startswith("未通过 [file_error]：")
    assert online.read_bytes() == before
    assert {path.name for path in tmp_path.iterdir()} == {"first", "second", "online.json"}


@pytest.mark.parametrize("line", [
    pytest.param(f"generate {FIRST} {DETAILS} {NEW}", id="first-release-not-stated"),
    pytest.param(
        f"generate {FIRST} {DETAILS} --first-release --valid-days 14 --output first/{NAME}", id="would-replace-installer"),
])
def test_wrong_usage_is_refused(command: object, release: Release, line: str) -> None:
    before = release.package.read_bytes()
    with pytest.raises(SystemExit) as usage:
        command(line)
    assert usage.value.code == 2 and release.package.read_bytes() == before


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


def test_samples_cover_each_case_hub_has_to_handle(monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(hub, "_now", lambda: NOW)
    monkeypatch.setattr(hub, "read_code_signature", lambda package: hub.CodeSignature("Valid", SIGNER, True, "9.9.9"))
    key = json.loads(_sample("public-key.json"))
    public = base64.b64decode(key["publicKeyBase64"])
    assert public.hex() == key["publicKeyHex"] and key["usage"] == "TEST ONLY"
    options = {"public_key": public, "package": SAMPLES / "sample-package.bin", "signer": SIGNER}
    active, renewed, disabled, swapped = (
        _sample(f"search-manifest{suffix}.json") for suffix in ("", ".renewed", ".disabled", ".same-sequence"))

    hub.verify(active, **options)
    hub.verify(renewed, previous=active, **options)
    hub.verify(disabled, previous=renewed, expected_status="disabled", public_key=public)
    _refused("sequence_regressed", hub.verify, active, previous=renewed, **options)
    _refused("sequence_package_changed", hub.verify, swapped, previous=active, **options)
    refusals = [_hub_refusal(manifest, public, NOW) for manifest in (active, renewed, disabled, swapped)]
    assert refusals == [None, None, "required fields", None]


def test_script_reports_a_refusal_in_readable_utf8() -> None:
    key = json.loads(_sample("public-key.json"))["publicKeyBase64"]
    result = subprocess.run(
        [sys.executable, str(ROOT / "tools" / "hub_install_manifest.py"), "verify",
         "--manifest", str(SAMPLES / "search-manifest.disabled.json"), "--public-key", key],
        capture_output=True, check=False,
    )
    assert result.returncode == 1 and result.stdout == b""
    assert result.stderr.decode("utf-8").strip() == "未通过 [manifest_disabled]：清单已停用，不能据此安装。"
