import pathlib
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[1]


class ScanEmptyFileIngestContract(unittest.TestCase):
    """A file with no audio is reported, never stored as a library row.

    Storing it produced the contradiction the user reported: the same file sat in
    the list with an empty duration and in the failure list as "no playable audio".
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.source = (ROOT / "src" / "Database.cpp").read_text(encoding="utf-8")
        cls.consume = cls.source.split("const std::string cbFileName = wr.record.fileName;", 1)[1].split(
            "int c = ++completed;", 1
        )[0]

    def test_terminal_failures_are_not_written_as_rows(self) -> None:
        consume = self.consume
        self.assertIn("if (!wr.ok || wr.scanTerminalFailure) {", consume)
        self.assertNotIn("if (wr.ok || wr.scanTerminalFailure) {", consume)
        # The failure bookkeeping must survive; only the row write is dropped.
        self.assertIn("stats.addError(msg);", consume)
        self.assertIn("++stats.failedFiles;", consume)
        # Exactly one place still queues a row, and it is the success path.
        self.assertEqual(1, consume.count("writeBuffer.push_back(std::move(wr));"))

    def test_a_file_that_fails_decode_is_reported_not_stored(self) -> None:
        source = self.source
        # The probe runs inside the guarded read; its verdict is what gates the row.
        self.assertIn("out.infoOk = readAudioFileInfo(", source)
        self.assertIn("const bool audioInfoOk = reads->infoOk;", source)
        self.assertIn("if (!audioInfoOk) {", source)
        self.assertIn("if (probeStatus == Platform::DatabaseAudioProbe::Status::Failure) {", source)
        # The decode failure must turn into a terminal failure before the row is built.
        block = source.split("if (probeStatus == Platform::DatabaseAudioProbe::Status::Failure) {", 1)[1].split("}", 1)[0]
        self.assertIn("wr.ok = false;", block)
        self.assertIn("wr.scanTerminalFailure = true;", block)

    def test_unsupported_probe_is_not_treated_as_decode_failure(self) -> None:
        source = self.source
        block = source.split("if (!audioInfoOk) {", 1)[1].split("// Metadata (ID3", 1)[0]
        self.assertIn("wr.errorMessage = \"Audio format not supported: \"", block)
        # Unsupported must NOT set wr.scanTerminalFailure or wr.ok = false
        self.assertNotIn("wr.scanTerminalFailure = true;", block.split("return wr;", 1)[1])

    def test_unknown_file_size_is_not_treated_as_an_empty_file(self) -> None:
        source = self.source
        self.assertIn("const bool sizeKnown = fileInfo.sizeAvailable;", source)
        self.assertIn("wi.fileSize = sizeKnown ? fileInfo.sizeBytes : 0;", source)
        # The too-small skip must require a real measurement.
        self.assertIn("if (sizeKnown && wi.fileSize < kMinAudioFileSize) {", source)
        self.assertNotIn("if (wi.fileSize < kMinAudioFileSize) {", source)


if __name__ == "__main__":
    unittest.main()
