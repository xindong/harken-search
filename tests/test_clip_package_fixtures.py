"""Exercise reader, decoder and source identity using generated SRF3 archives."""
import hashlib
import io
from pathlib import Path
import random
import struct
import subprocess
import sys
import tempfile
import wave
import zlib

def archive(entries):
    body = bytearray(b"Steinberg Resource File\r\n")
    index = bytearray()
    count = 0
    def directory(name):
        nonlocal count
        index.extend(struct.pack("<IQQ", 9, 0, 0) + name.encode() + b"\0")
        count += 1
    for filename, data, compress in entries:
        folder, _, name = filename.rpartition("/")
        if folder:
            directory(folder)
        payload = zlib.compress(data) if compress else data
        index.extend(struct.pack("<IQQ", 14 if compress else 10, len(body), len(payload)))
        if compress:
            index.extend(struct.pack("<Q", len(data)))
        index.extend(name.encode() + b"\0")
        count += 1
        body.extend(payload)
        if folder:
            directory("..")
    return body + index + b"443752F15680439CAC5CB48A13A8D6DE" + struct.pack("<III4s", len(index), count, 48, b"SRF3")

def members(data):
    """Names and bytes of the files listed in a container index."""
    size, count = struct.unpack_from("<II", data, len(data) - 16)
    index, found = data[-48 - size:-48], []
    position = 0
    for _ in range(count):
        kind, offset, length = struct.unpack_from("<IQQ", index, position)
        end = index.index(b"\0", position + 20)
        if kind == 10:
            found.append((index[position + 20:end].decode(), data[offset:offset + length]))
        position = end + 1
    return found

def main(executable):
    audio = io.BytesIO()
    with wave.open(audio, "wb") as wav:
        wav.setparams((1, 2, 16000, 1600, "NONE", ""))
        wav.writeframes(struct.pack("<hh", -16384, 16384) * 800)
    xml = b"""<package><obj class="MTrackList"><list name="Tracks">
    <obj class="MAudioTrackEvent"><obj name="Node"><string name="Name" value="Layer A"/>
    <member name="Domain"><int name="Type" value="1"/></member><list name="Events"><obj class="MAudioEvent">
    <float name="Start" value="0.125"/><float name="Length" value="1600"/><obj name="AudioClip" ID="123"/></obj></list></obj></obj>
    <obj class="MAudioTrackEvent"><obj name="Node"><string name="Name" value="Empty"/>
    <member name="Domain"><int name="Type" value="1"/></member></obj></obj></list></obj>
    <obj class="PAudioClip" ID="123"><obj name="Path"><string name="Name" value="source.wav"/></obj>
    <obj name="Cluster"><list name="Substreams"><obj class="AudioFile"><float name="Rate" value="16000"/>
    <int name="FrameCount" value="1600"/></obj></list><list name="Segments"><item><float name="Offset" value="0"/>
    <float name="Start" value="0"/><float name="Length" value="1600"/></item></list></obj></obj></package>"""
    metadata = [("package.xml", xml, True), ("Audio/source.wav", audio.getvalue(), True)]
    preview = [("AudioPreview/audiopreview.ogg", (Path(__file__).parent / "fixtures/synthetic-vorbis.ogg").read_bytes(), True)]
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp) / "example.CLIPPACKAGE"
        for mode, data in [("both", archive(metadata + preview)), ("layout-only", archive(metadata)),
                           ("preview-only", archive([("package.xml", b"unsupported", False)] + preview)),
                           ("invalid", archive(metadata)[:-2])]:
            path.write_bytes(data)
            subprocess.run([executable, mode, str(path)], check=True)
            if mode == "layout-only":
                subprocess.run([executable, "unplayable", str(path)], check=True)
                cache = Path(temp) / "media"
                cache.mkdir()
                solo = cache / "solo.wav"
                subprocess.run([executable, "solo", str(path), "0", str(solo)], check=True)
                assert list(cache.iterdir()) == [solo]
                subprocess.run([executable, "drag", str(path), "0", "0", str(cache)], check=True)
                exported = cache / "source.wav"
                assert exported.name == "source.wav" and exported.read_bytes() == audio.getvalue()
                stem = solo.read_bytes()
                payload = stem.index(b"data") + 8
                # 125 ms of lead-in, followed by the original mono event on both sides.
                assert not any(stem[payload:payload + 6000 * 8])
                for frame, expected in [(6000, -.5), (6003, .5), (6006, -.5)]:
                    assert struct.unpack_from("<ff", stem, payload + frame * 8) == (expected, expected)
                assert subprocess.run([executable, "solo", str(path), "1", str(cache / "empty.wav")]).returncode == 1
                assert not (cache / "empty.wav").exists()
            assert hashlib.sha256(path.read_bytes()).digest() == hashlib.sha256(data).digest()
        for name, expected in [("Combat.wav", "Combat.wav"), ("LPTone.wav", "LPTone.wav"),
                               ("com1.wav", "_com1.wav"), ("LPT9.take.wav", "_LPT9.take.wav")]:
            path.write_bytes(archive([("package.xml", xml.replace(b"source.wav", name.encode()), True),
                                      ("Audio/" + name, audio.getvalue(), True)]))
            dest = Path(temp) / name.replace(".", "-")
            dest.mkdir()
            subprocess.run([executable, "drag", str(path), "0", "0", str(dest)], check=True)
            assert [f.name for f in dest.iterdir()] == [expected]
            assert (dest / expected).read_bytes() == audio.getvalue()
        # Arbitrary source audio without a mix preview must stay unplayable.
        noise = io.BytesIO()
        with wave.open(noise, "wb") as wav:
            wav.setparams((2, 3, 48000, 0, "NONE", ""))
            wav.writeframes(random.Random(7).randbytes(48000 * 6))
        path.write_bytes(archive([("package.xml", xml, False), ("Audio/noise.wav", noise.getvalue(), False)]))
        subprocess.run([executable, "unplayable", str(path)], check=True)
        # Packing turns each source into a full-length stereo 24-bit track at the highest source rate.
        sources = []
        for name, channels, rate in [("mono.wav", 1, 44100), ("stereo.wav", 2, 48000)]:
            with wave.open(str(Path(temp) / name), "wb") as wav:
                wav.setparams((channels, 2, rate, 0, "NONE", ""))
                wav.writeframes(random.Random(rate).randbytes(rate * channels * 2))
            sources.append(str(Path(temp) / name))
        packed = Path(temp) / "packed.clippackage"
        subprocess.run([executable, "pack", str(packed), *sources], check=True)
        listed = members(packed.read_bytes())
        assert [name for name, _ in listed][2:] == ["audiopreview.ogg", "package.xml"]
        for (name, audio_bytes), stem in zip(listed, ["mono-", "stereo-"]):
            assert name.startswith(stem) and name.endswith(".wav")
            assert struct.unpack_from("<HHIIHH", audio_bytes, 20) == (1, 2, 48000, 288000, 6, 24)
            assert struct.unpack_from("<I", audio_bytes, 40)[0] == 48000 * 6
        assert not Path(str(packed) + ".part").exists()
        # Equal layers share one member; names outside ASCII are listed behind a byte order mark.
        subprocess.run([executable, "pack-layers", str(packed), "-"], check=True)
        layered = [name for name, _ in members(packed.read_bytes())]
        assert len(layered) == 4 and layered[0].startswith("\ufeff\u4f4e\u97f3 _1_-") and layered[1].startswith("High-")
        layout = members(packed.read_bytes())[3][1].decode()
        assert layered[0][1:] in layout and "\ufeff" not in layout
        subprocess.run([executable, "pack-layers", str(packed), "-"], check=True)
        assert [name for name, _ in members(packed.read_bytes())] == layered
        arranged = Path(temp) / "arranged.clippackage"
        subprocess.run([executable, "pack-arranged", str(arranged)], check=True)

if __name__ == "__main__":
    main(sys.argv[1])
