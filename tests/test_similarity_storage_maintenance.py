import hashlib
import sqlite3
import struct
import subprocess
import sys
import tempfile
import zlib
from contextlib import closing, contextmanager
from pathlib import Path


@contextmanager
def connect(path):
    with closing(sqlite3.connect(path)) as database, database:
        yield database


def run(tool, source, output, expected_status):
    result = subprocess.run(
        [tool, str(source), str(output)], capture_output=True, text=True, check=False
    )
    print(result.stdout, result.stderr, sep="", end="")
    assert result.returncode == expected_status, result
    return result


def blob():
    header = struct.pack("<4sI3f", b"HKS2", 2, 24.0, 0.0, 24.0)
    features = struct.pack("<81fII", *([0.0] * 81), 0, 256)
    frames = b"".join(
        struct.pack("<21f", *([0.0] * 18), (index % 5) / 10, 0.0, 0.0)
        for index in range(256)
    )
    return header + features + frames


def unpack(value):
    assert value[:4] == b"HKC1"
    length = int.from_bytes(value[4:8], "little")
    reordered = zlib.decompress(value[8:])
    assert len(reordered) == length
    words = length // 4
    reconstructed = bytearray(length)
    for lane in range(4):
        reconstructed[lane::4] = reordered[lane * words:(lane + 1) * words]
    return bytes(reconstructed)


def exercise(tool, root):
    source = root / "main.db"
    raw = blob()
    with connect(source) as database:
        database.create_collation(
            "AURA_NATURAL", lambda left, right: (left > right) - (left < right)
        )
        database.executescript("""
            PRAGMA page_size=65536;
            CREATE TABLE audio_files(id INTEGER PRIMARY KEY, file_name TEXT);
            CREATE INDEX names ON audio_files(file_name COLLATE AURA_NATURAL);
            CREATE VIRTUAL TABLE search USING fts5(file_name);
            CREATE TABLE harken_similarity_v2(
                file_id INTEGER PRIMARY KEY, version INTEGER, acoustic BLOB,
                summary BLOB, embedding BLOB);
            CREATE TABLE harken_similarity_segments_v2(file_id INTEGER, embedding BLOB);
            INSERT INTO audio_files VALUES(1,'door.wav');
            INSERT INTO search VALUES('door.wav');
            INSERT INTO harken_similarity_segments_v2 VALUES(1,X'012345');
        """)
        database.executemany(
            "INSERT INTO harken_similarity_v2 VALUES(?,2,?,X'1234',X'5678')",
            ((file_id, raw) for file_id in range(1, 141)),
        )
    for sidecar in ("waveforms.db", "blobs.db"):
        with connect(root / sidecar) as companion:
            companion.executescript("CREATE TABLE fixture(value); INSERT INTO fixture VALUES(42)")
    expected = hashlib.sha256(source.read_bytes()).digest()
    output = root / "\u65b0\u526f\u672c"
    result = run(tool, source, output, 0)
    assert "migrated_rows=140" in result.stdout
    assert hashlib.sha256(source.read_bytes()).digest() == expected
    assert (output / "main.db").stat().st_size < source.stat().st_size
    with connect(output / "main.db") as copy:
        rows = copy.execute("SELECT acoustic, summary, embedding FROM harken_similarity_v2").fetchall()
        assert len(rows) == 140
        assert all(
            unpack(acoustic) == raw and summary == b"\x12\x34" and embedding == b"\x56\x78"
            for acoustic, summary, embedding in rows
        )
        assert copy.execute("SELECT embedding FROM harken_similarity_segments_v2").fetchall() == [
            (b"\x01\x23\x45",)
        ]
        assert copy.execute("SELECT file_name FROM search WHERE search MATCH 'door'").fetchall() == [
            ("door.wav",)
        ]
    for sidecar in ("waveforms.db", "blobs.db"):
        with connect(output / sidecar) as companion:
            assert companion.execute("SELECT value FROM fixture").fetchone() == (42,)
    run(tool, source, output, 1)
    again = run(tool, output / "main.db", root / "round-trip", 0)
    assert "migrated_rows=0" in again.stdout
    with connect(source) as database:
        database.execute("UPDATE harken_similarity_v2 SET acoustic=X'00' WHERE file_id=100")
    failed_output = root / "must-not-publish"
    failed = run(tool, source, failed_output, 1)
    assert "file_id=100" in failed.stderr
    assert not (failed_output / "main.db").exists()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="harken-acoustic-") as directory:
        exercise(str(Path(sys.argv[1]).resolve(strict=True)), Path(directory))
