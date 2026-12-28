"""Write the Hub install manifest samples shared by Harken Search and Harken Hub.

After changing the manifest format, run this from the Harken Search repository root:

    python tests/fixtures/hub_install_manifest/make_samples.py

The signing key is computed from the public phrase below, so anyone can sign
with it. A released Hub must never trust it.
"""

from __future__ import annotations

import base64
from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import sys
import tempfile
from unittest import mock

from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey
from cryptography.hazmat.primitives.serialization import Encoding, PublicFormat

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2]))

from tools import hub_install_manifest as hub  # noqa: E402


TEST_KEY = hashlib.sha256(b"Harken Search Hub install manifest TEST KEY, never trust it in a release").digest()
PUBLIC_KEY = Ed25519PrivateKey.from_private_bytes(TEST_KEY).public_key().public_bytes(Encoding.Raw, PublicFormat.Raw)
VERSION = "9.9.9"
# No line break, so no Git setting can change the bytes in either repository.
PACKAGE = b"Harken Search Hub install manifest sample. This is not an installer."
OTHER_PACKAGE = b"A different file offered under the same release sequence."
RELEASE = {
    "version": VERSION,
    "build_id": "0123456789abcdef0123456789abcdef01234567",
    "package_url": f"https://example.invalid/releases/download/v{VERSION}/{hub.installer_name(VERSION)}",
}
# Every sample is inside its validity period at this moment.
SAMPLE_TIME = datetime(2027, 1, 10, 12, tzinfo=timezone.utc)


def write_samples(destination: Path) -> None:
    # The sample package is not a real program, so its code signature is assumed here.
    signed = hub.CodeSignature("Valid", "Sample Signer", True, VERSION)
    common = {"signer": signed.signer, "public_key": PUBLIC_KEY, "valid_days": 14}
    with tempfile.TemporaryDirectory() as directory, \
            mock.patch.dict(os.environ, {hub.KEY_ENV: base64.b64encode(TEST_KEY).decode("ascii")}), \
            mock.patch.object(hub, "_now", return_value=SAMPLE_TIME), \
            mock.patch.object(hub, "read_code_signature", return_value=signed):
        package = Path(directory, hub.installer_name(VERSION))
        package.write_bytes(OTHER_PACKAGE)
        same_sequence = hub.generate(package, previous=None, published_at="2026-12-28T00:00:00Z", **RELEASE, **common)
        package.write_bytes(PACKAGE)
        active = hub.generate(package, previous=None, published_at="2026-12-28T00:00:00Z", **RELEASE, **common)
        renewed = hub.renew(active, package, published_at="2027-01-08T00:00:00Z", **common)
        disabled = hub.disable(renewed, public_key=PUBLIC_KEY, valid_days=14, published_at="2027-01-10T00:00:00Z")
    public_key = {
        "algorithm": "ed25519", "publicKeyBase64": base64.b64encode(PUBLIC_KEY).decode("ascii"),
        "publicKeyHex": PUBLIC_KEY.hex(), "usage": "TEST ONLY",
    }
    for name, data in {
        "public-key.json": (json.dumps(public_key, indent=2) + "\n").encode("ascii"),
        "sample-package.bin": PACKAGE,
        "search-manifest.json": active,
        "search-manifest.renewed.json": renewed,
        "search-manifest.disabled.json": disabled,
        "search-manifest.same-sequence.json": same_sequence,
    }.items():
        (destination / name).write_bytes(data)


if __name__ == "__main__":
    write_samples(HERE)
