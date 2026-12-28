#!/usr/bin/env python3
"""Generate, verify, renew and disable the search-manifest.json read by Harken Hub.

Hub uses this file to confirm that a Harken Search installer was published by
the company before it starts the ordinary setup wizard. The release process runs
this script after the installer is code signed, timestamped and uploaded. The
private key never enters the repository; it is read from KEY_ENV. The commands
and the field table are in tests/fixtures/hub_install_manifest/README.md.

CANDIDATE FORMAT: the release rules that define the fields were not available.
The envelope and field names follow the release manifest Hub already verifies
(xindong/harken-studio, HarkenHub/Source/Security/ManifestVerifier.cpp) and only
"status" is new. Every format decision sits in the block marked below.
"""

from __future__ import annotations

import argparse
import base64
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey, Ed25519PublicKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat


KEY_ENV = "HARKEN_HUB_MANIFEST_SIGNING_KEY_B64"

# ---- Candidate format, pending the release rules ----------------------------
IDENTITY = {
    "product": "HarkenSearch", "channel": "stable",
    "platform": "windows", "architecture": "x64",
}
ACTIVE, DISABLED = "active", "disabled"
COMMON_FIELDS = {
    *IDENTITY, "version", "buildId", "status",
    "releaseSequence", "publishedAt", "expiresAt",
}
# A disabled manifest names no package, so a reader that does not know "status"
# still refuses it instead of installing.
PACKAGE_FIELDS = {"packageUrl", "packageSize", "sha256"}
ENVELOPE_FIELDS = {"algorithm", "payloadBase64", "signatureBase64"}
TIME_FORMAT = "%Y-%m-%dT%H:%M:%SZ"
# Only a guard against typing errors; the real validity period is not decided.
MAX_VALID_DAYS = 366
# -----------------------------------------------------------------------------

# The signing and the checking machine may disagree a little about the time.
CLOCK_TOLERANCE = timedelta(minutes=5)

_VERSION = re.compile(r"(?:0|[1-9][0-9]*)(?:\.(?:0|[1-9][0-9]*)){2}")
_BUILD_ID = re.compile(r"(?!.*\.\.)[A-Za-z0-9][A-Za-z0-9._-]{0,127}")
_SHA256 = re.compile(r"[0-9a-f]{64}")
_URL_DIRECTORY = re.compile(r"https://[A-Za-z0-9.-]+(?:/[A-Za-z0-9_-][A-Za-z0-9._-]*)*/")

# Base64 keeps the signer name intact whatever code page the console uses.
_SIGNATURE_SCRIPT = """
$ErrorActionPreference = 'Stop'
$signature = Get-AuthenticodeSignature -LiteralPath $env:HARKEN_SIGNATURE_PATH
$signer = ''
if ($signature.SignerCertificate) {
    $signer = $signature.SignerCertificate.GetNameInfo('SimpleName', $false)
}
$version = [Diagnostics.FileVersionInfo]::GetVersionInfo($env:HARKEN_SIGNATURE_PATH).ProductVersion
$report = ConvertTo-Json -Compress @{
    status = [string]$signature.Status
    signer = $signer
    timestamped = $null -ne $signature.TimeStamperCertificate
    version = "$version".Trim()
}
[Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($report))
"""


class ManifestError(ValueError):
    """A manifest, installer or key that must not be used; ``code`` is stable."""

    def __init__(self, code: str, message: str) -> None:
        super().__init__(message)
        self.code = code


@dataclass(frozen=True)
class CodeSignature:
    status: str
    signer: str
    timestamped: bool
    version: str  # The product version stored inside the signed file.


def installer_name(version: str) -> str:
    return f"HarkenSearch-{version}-win-x64-setup.exe"


def read_code_signature(package: Path) -> CodeSignature:
    """Ask Windows for the Authenticode state of one file."""
    if sys.platform != "win32":
        raise ManifestError("signature_check_unavailable", "只有 Windows 能核对安装包的代码签名，请在 Windows 上运行。")
    # The child has no use for the private key, and Windows PowerShell cannot
    # load its own modules through PowerShell 7's module path.
    environment = {name: value for name, value in os.environ.items() if name.upper() not in (KEY_ENV, "PSMODULEPATH")}
    environment["HARKEN_SIGNATURE_PATH"] = str(package.resolve())
    powershell = Path(os.environ["SystemRoot"], "System32", "WindowsPowerShell", "v1.0", "powershell.exe")
    result = subprocess.run(
        [str(powershell), "-NoProfile", "-NonInteractive", "-Command", _SIGNATURE_SCRIPT],
        capture_output=True, check=False, env=environment,
    )
    if result.returncode:
        reason = result.stderr.decode("oem", "replace").strip()
        raise ManifestError("signature_check_failed", f"Windows 没能给出安装包的代码签名状态：{reason}")
    return CodeSignature(**json.loads(base64.b64decode(result.stdout)))


def decode_key(encoded: str, label: str) -> bytes:
    try:
        raw = base64.b64decode(encoded, validate=True)
    except ValueError:
        raw = b""
    if len(raw) != 32:
        # Never echo the value: this also reads the private key.
        raise ManifestError("key_malformed", f"{label}必须是 32 字节密钥的 Base64 文本。")
    return raw


def generate(
    package: Path, *, version: str, build_id: str, package_url: str, signer: str,
    public_key: bytes, valid_days: int, previous: bytes | None,
    sequence: int | None = None, published_at: str | None = None,
) -> bytes:
    """Sign a manifest for a code-signed installer.

    ``previous`` is the manifest online now. Pass None only when there is none.
    """
    if package.name != installer_name(version):
        raise ManifestError("package_name_unexpected", f"安装包文件名应为 {installer_name(version)}，实际是 {package.name}。")
    old = None if previous is None else read_manifest(previous, public_key)
    _check_code_signature(package, signer, version)
    payload = {
        **IDENTITY, "version": version, "buildId": build_id, "status": ACTIVE,
        "packageUrl": package_url, **_measure(package),
        **_validity(old, valid_days, sequence, published_at),
    }
    return _sign(payload, old, public_key)


def renew(
    previous: bytes, package: Path, *, signer: str, public_key: bytes, valid_days: int,
    sequence: int | None = None, published_at: str | None = None,
) -> bytes:
    """Extend a manifest, expired or not, for the same unchanged installer."""
    old = read_manifest(previous, public_key)
    if old["status"] != ACTIVE:
        raise ManifestError("manifest_disabled", "清单已停用，不能续签；要恢复安装请重新生成。")
    _check_package(old, package, signer)
    payload = {**old, **_validity(old, valid_days, sequence, published_at)}
    if payload != old and payload["expiresAt"] <= old["expiresAt"]:
        raise ManifestError("renewal_not_later", f"续签后的到期时间没有晚于原来的 {old['expiresAt']}。")
    return _sign(payload, old, public_key)


def disable(
    previous: bytes, *, public_key: bytes, valid_days: int,
    sequence: int | None = None, published_at: str | None = None,
) -> bytes:
    """Replace a manifest with one that offers no installer."""
    old = read_manifest(previous, public_key)
    payload = {name: value for name, value in old.items() if name not in PACKAGE_FIELDS}
    payload.update(status=DISABLED, **_validity(old, valid_days, sequence, published_at))
    return _sign(payload, old, public_key)


def verify(
    manifest: bytes, *, public_key: bytes, package: Path | None = None, signer: str = "",
    previous: bytes | None = None, expected_status: str = ACTIVE,
) -> dict[str, object]:
    """Return the payload if the manifest can be used now.

    An active manifest is only accepted together with the installer it names.
    """
    payload = read_manifest(manifest, public_key)
    if payload["status"] != expected_status:
        if payload["status"] == DISABLED:
            raise ManifestError("manifest_disabled", "清单已停用，不能据此安装。")
        raise ManifestError("manifest_active", "清单仍在启用，没有停用。")
    _check_time(payload)
    if previous is not None:
        _check_sequence(read_manifest(previous, public_key), payload)
    if payload["status"] == ACTIVE:
        if package is None:
            raise ManifestError("package_required", "核对启用中的清单时，必须同时给出安装包。")
        _check_package(payload, package, signer)
    return payload


def read_manifest(manifest: bytes, public_key: bytes) -> dict[str, object]:
    """Return a correctly signed payload, whatever its status or age."""
    try:
        envelope = _load(manifest)
        if set(envelope) != ENVELOPE_FIELDS or envelope["algorithm"] != "ed25519":
            raise ValueError("unknown envelope")
        body = base64.b64decode(envelope["payloadBase64"], validate=True)
        signature = base64.b64decode(envelope["signatureBase64"], validate=True)
    except (ValueError, TypeError, RecursionError) as error:
        raise ManifestError("manifest_malformed", "这不是有效的安装清单文件。") from error
    try:
        Ed25519PublicKey.from_public_bytes(public_key).verify(signature, body)
    except InvalidSignature as error:
        raise ManifestError("manifest_signature_invalid", "清单签名不对：内容被改过，或不是用这把密钥签的。") from error
    try:
        payload = _load(body)
    except ValueError as error:
        raise ManifestError("manifest_malformed", "清单内容不是有效的 JSON。") from error
    _check_payload(payload)
    return payload


def _load(data: bytes) -> object:
    # json.loads(bytes) would also take UTF-16, which Hub cannot read.
    return json.loads(data.decode("utf-8"), object_pairs_hook=_unique_fields)


def _unique_fields(pairs: list[tuple[str, object]]) -> dict[str, object]:
    fields = dict(pairs)
    if len(fields) != len(pairs):
        raise ValueError("duplicate field")
    return fields


def _parse_time(text: object) -> datetime:
    parsed = datetime.strptime(str(text), TIME_FORMAT).replace(tzinfo=timezone.utc)
    if parsed.strftime(TIME_FORMAT) != text:
        raise ValueError("time is not zero-padded UTC")
    return parsed


def _now() -> datetime:
    """The only place that reads the clock, so tests and samples can fix it."""
    return datetime.now(timezone.utc)


def _check_payload(payload: object) -> None:
    """Accept only the exact fields and value shapes that this tool writes."""
    status = payload.get("status") if isinstance(payload, dict) else None
    fields = COMMON_FIELDS | PACKAGE_FIELDS if status == ACTIVE else COMMON_FIELDS
    if status not in (ACTIVE, DISABLED) or set(payload) != fields:
        raise ManifestError("manifest_malformed", "清单的状态或字段不完整。")

    def matches(name: str, pattern: re.Pattern[str]) -> bool:
        return isinstance(payload[name], str) and pattern.fullmatch(payload[name]) is not None

    valid = {name: payload[name] == value for name, value in IDENTITY.items()}
    valid["version"] = matches("version", _VERSION)
    valid["buildId"] = matches("buildId", _BUILD_ID)
    # Hub reads the sequence as a signed 64-bit number.
    valid["releaseSequence"] = type(payload["releaseSequence"]) is int and 1 <= payload["releaseSequence"] < 2 ** 63
    try:
        valid["expiresAt"] = _parse_time(payload["publishedAt"]) < _parse_time(payload["expiresAt"])
    except ValueError:
        valid["publishedAt/expiresAt"] = False
    if status == ACTIVE:
        valid["packageSize"] = type(payload["packageSize"]) is int and payload["packageSize"] > 0
        valid["sha256"] = matches("sha256", _SHA256)
        directory, separator, name = str(payload["packageUrl"]).rpartition("/")
        valid["packageUrl"] = (
            _URL_DIRECTORY.fullmatch(directory + separator) is not None
            and name == installer_name(str(payload["version"]))
        )
    wrong = [name for name, ok in valid.items() if not ok]
    if wrong:
        raise ManifestError("field_invalid", "清单字段的值不合要求：" + "、".join(wrong) + "。")


def _check_time(payload: dict[str, object]) -> None:
    """A wrong issue date would silently stretch or end the validity period."""
    now = _now()
    if _parse_time(payload["publishedAt"]) > now + CLOCK_TOLERANCE:
        raise ManifestError("manifest_not_yet_valid", f"清单的签发时间 {payload['publishedAt']} 还没有到。")
    if _parse_time(payload["expiresAt"]) <= now:
        raise ManifestError("manifest_expired", f"清单已在 {payload['expiresAt']} 到期。")


def _check_sequence(old: dict[str, object], new: dict[str, object]) -> None:
    """Sequence numbers only grow, and each one names exactly one payload."""
    if new["releaseSequence"] > old["releaseSequence"] or new == old:
        return
    if new["releaseSequence"] < old["releaseSequence"]:
        raise ManifestError(
            "sequence_regressed", f"序号 {new['releaseSequence']} 小于现有清单的 {old['releaseSequence']}。")
    if new["status"] == old["status"] == ACTIVE and any(
            new[name] != old[name] for name in ("version", "buildId", "packageSize", "sha256")):
        raise ManifestError("sequence_package_changed", f"序号 {new['releaseSequence']} 已经对应另一个安装包，换包必须用新序号。")
    raise ManifestError("sequence_reused", f"序号 {new['releaseSequence']} 已经用过，这次改动必须用新序号。")


def _validity(
    old: dict[str, object] | None, valid_days: int, sequence: int | None, published_at: str | None,
) -> dict[str, object]:
    if not 1 <= valid_days <= MAX_VALID_DAYS:
        raise ManifestError("validity_invalid", f"有效天数要在 1 到 {MAX_VALID_DAYS} 之间。")
    try:
        start = _now() if published_at is None else _parse_time(published_at)
        end = start + timedelta(days=valid_days)
    except (ValueError, OverflowError) as error:
        raise ManifestError("time_invalid", "签发时间要写成 2026-01-31T08:00:00Z 这样的 UTC 时间。") from error
    if sequence is None:
        sequence = 1 if old is None else old["releaseSequence"] + 1
    return {
        "releaseSequence": sequence,
        "publishedAt": start.strftime(TIME_FORMAT),
        "expiresAt": end.strftime(TIME_FORMAT),
    }


def _measure(package: Path) -> dict[str, object]:
    digest = hashlib.sha256()
    with package.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
        return {"packageSize": stream.tell(), "sha256": digest.hexdigest()}


def _check_package(payload: dict[str, object], package: Path, signer: str) -> None:
    if any(payload.get(name) != value for name, value in _measure(package).items()):
        raise ManifestError("package_changed", "安装包和清单对不上：文件被改过、没下载完整，或不是这一版。")
    _check_code_signature(package, signer, payload["version"])


def _check_code_signature(package: Path, signer: str, version: str) -> None:
    if not signer.strip():
        raise ManifestError("signer_required", "核对安装包时必须给出代码签名的公司名称。")
    signature = read_code_signature(package)
    if signature.status == "NotSigned":
        raise ManifestError("package_unsigned", "安装包没有代码签名。")
    if signature.status == "HashMismatch":
        raise ManifestError("package_tampered", "安装包在代码签名之后被改过。")
    if signature.status != "Valid":
        raise ManifestError("package_signature_invalid", f"安装包的代码签名无效（{signature.status}）。")
    if signature.signer != signer:
        raise ManifestError("package_signer_unexpected", f"安装包的签名者是“{signature.signer}”，不是“{signer}”。")
    if not signature.timestamped:
        raise ManifestError("package_timestamp_missing", "安装包的代码签名没有时间戳，证书到期后会失效。")
    # The file name can be changed after signing, the version inside cannot.
    if signature.version != version:
        raise ManifestError("package_version_unexpected", f"安装包里写的版本是“{signature.version}”，不是 {version}。")


def _sign(payload: dict[str, object], old: dict[str, object] | None, public_key: bytes) -> bytes:
    _check_payload(payload)
    _check_time(payload)
    if old is not None:
        _check_sequence(old, payload)
    encoded = os.environ.get(KEY_ENV)
    if not encoded:
        raise ManifestError("key_missing", f"没有设置签名私钥环境变量 {KEY_ENV}。")
    key = Ed25519PrivateKey.from_private_bytes(decode_key(encoded, "签名私钥"))
    if key.public_key().public_bytes(Encoding.Raw, PublicFormat.Raw) != public_key:
        raise ManifestError("key_mismatch", "签名私钥和给出的公钥不是一对。")
    body = json.dumps(payload, indent=2, sort_keys=True).encode("ascii")
    envelope = {
        "algorithm": "ed25519",
        "payloadBase64": base64.b64encode(body).decode("ascii"),
        "signatureBase64": base64.b64encode(key.sign(body)).decode("ascii"),
    }
    return (json.dumps(envelope, indent=2) + "\n").encode("ascii")


def _write_atomic(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    try:
        temporary.write_bytes(data)
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def _json_file(text: str) -> Path:
    # A mixed-up argument must never overwrite the installer.
    if not text.endswith(".json"):
        raise argparse.ArgumentTypeError("输出文件名要以 .json 结尾")
    return Path(text)


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="生成、核对、续签和停用给 Harken Hub 用的 search-manifest.json。"
                    f"签名私钥只从环境变量 {KEY_ENV} 读取。")
    commands = parser.add_subparsers(dest="command", required=True)
    generate_command = commands.add_parser("generate", help="为已完成代码签名的安装包生成清单")
    verify_command = commands.add_parser("verify", help="核对清单和它对应的安装包")
    renew_command = commands.add_parser("renew", help="安装包不变，延长清单有效期")
    disable_command = commands.add_parser("disable", help="停用清单，不再提供安装包")

    for command in (generate_command, verify_command, renew_command, disable_command):
        command.add_argument("--public-key", required=True, metavar="BASE64", help="清单公钥（32 字节的 Base64）")
    for command in (generate_command, verify_command, renew_command):
        # Only a disabled manifest can be verified without them.
        required = command is not verify_command
        command.add_argument("--package", type=Path, required=required, help="已完成代码签名的 setup.exe")
        command.add_argument("--signer", default="", required=required, help="安装包代码签名上的公司名称，须完全一致")
    for command in (generate_command, renew_command, disable_command):
        command.add_argument("--valid-days", type=int, required=True, help="清单有效几天")
        command.add_argument("--sequence", type=int, help="发布序号；不填就用现有清单的序号加 1")
        command.add_argument("--published-at", metavar="UTC", help="签发时间；不填就用现在")
        command.add_argument("--output", type=_json_file, required=True, help="写到哪个 .json 文件")
    for command in (renew_command, disable_command):
        command.add_argument("--previous", type=Path, required=True, help="线上现有的清单")

    generate_command.add_argument("--version", required=True)
    generate_command.add_argument("--build-id", required=True)
    generate_command.add_argument("--package-url", required=True, help="安装包的 HTTPS 下载地址")
    existing = generate_command.add_mutually_exclusive_group(required=True)
    existing.add_argument("--previous", type=Path, help="线上现有的清单")
    existing.add_argument("--first-release", action="store_true", help="线上还没有清单")
    verify_command.add_argument("--manifest", type=Path, required=True)
    verify_command.add_argument("--previous", type=Path, help="用来比较序号的清单，上传后核对时填刚生成的那份")
    verify_command.add_argument("--status", choices=(ACTIVE, DISABLED), default=ACTIVE, help="应当处于的状态")
    return parser


def _run(args: argparse.Namespace) -> dict[str, object]:
    public_key = decode_key(args.public_key, "公钥")
    previous = args.previous.read_bytes() if args.previous else None
    if args.command == "verify":
        payload = verify(
            args.manifest.read_bytes(), public_key=public_key, package=args.package, signer=args.signer,
            previous=previous, expected_status=args.status,
        )
        return {"manifest": str(args.manifest), "payload": payload}
    common = {
        "public_key": public_key, "valid_days": args.valid_days,
        "sequence": args.sequence, "published_at": args.published_at,
    }
    if args.command == "generate":
        manifest = generate(
            args.package, version=args.version, build_id=args.build_id, package_url=args.package_url,
            signer=args.signer, previous=previous, **common,
        )
    elif args.command == "renew":
        manifest = renew(previous, args.package, signer=args.signer, **common)
    else:
        manifest = disable(previous, **common)
    payload = read_manifest(manifest, public_key)
    _write_atomic(args.output, manifest)
    return {"manifest": str(args.output), "payload": payload}


def main(argv: list[str] | None = None) -> int:
    args = _parser().parse_args(argv)
    try:
        result = _run(args)
    except (ManifestError, OSError) as error:
        print(f"未通过 [{getattr(error, 'code', 'file_error')}]：{error}", file=sys.stderr)
        return 1
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8")
    sys.stderr.reconfigure(encoding="utf-8", errors="backslashreplace")
    raise SystemExit(main())
