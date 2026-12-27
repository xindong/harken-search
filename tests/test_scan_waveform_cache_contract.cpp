#include "AsyncWorker.h"
#include "AppState.h"
#include "BackfillQueue.h"
#include "BackfillWorkerPool.h"
#include "Database.h"
#include "DiagnosticsLogger.h"
#include "PathUtils.h"
#include "ScanInterruption.h"
#include "WaveformCachePolicy.h"
#include "WaveformExtractor.h"
#include "sqlite3.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

extern std::atomic<int> g_scanCommitIntervalOverrideMs;
extern std::function<void(const std::atomic<int>&, int, int)> g_scanBeforeFlushHook;

static fs::path makeTempRoot(const std::string& name) {
    fs::path root = fs::temp_directory_path() / ("aura_waveform_scan_contract_" + name);
    std::error_code ec;
    fs::remove_all(root, ec);
    fs::create_directories(root, ec);
    return root;
}

static void removeDbArtifacts(const fs::path& dbPath) {
    std::error_code ec;
    fs::remove(dbPath, ec);
    fs::remove(dbPath.string() + "-wal", ec);
    fs::remove(dbPath.string() + "-shm", ec);

    const std::string stem = dbPath.stem().u8string();
    const fs::path parent = dbPath.parent_path();
    fs::remove(parent / fs::u8path(stem + "_blobs.db"), ec);
    fs::remove(parent / fs::u8path(stem + "_blobs.db-wal"), ec);
    fs::remove(parent / fs::u8path(stem + "_blobs.db-shm"), ec);
    fs::remove(parent / fs::u8path(stem + "_waveforms.db"), ec);
    fs::remove(parent / fs::u8path(stem + "_waveforms.db-wal"), ec);
    fs::remove(parent / fs::u8path(stem + "_waveforms.db-shm"), ec);
}

static uint64_t fileSizeIfExists(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec) || ec) return 0;
    ec.clear();
    const auto bytes = fs::file_size(path, ec);
    return ec ? 0 : static_cast<uint64_t>(bytes);
}

static void waitDiagDrain() {
    std::this_thread::sleep_for(std::chrono::milliseconds(650));
}

static bool writeLegacyMainWaveformBlobForTest(const fs::path& dbPath) {
    sqlite3* raw = nullptr;
    if (sqlite3_open(dbPath.u8string().c_str(), &raw) != SQLITE_OK || !raw) {
        if (raw) sqlite3_close(raw);
        return false;
    }
    char* err = nullptr;
    const int rc = sqlite3_exec(raw,
                                "UPDATE audio_files SET waveform_data = zeroblob(512);",
                                nullptr,
                                nullptr,
                                &err);
    if (err) sqlite3_free(err);
    sqlite3_close(raw);
    return rc == SQLITE_OK;
}

static void setScanWriteLockRetryBudgetForTest(const char* value) {
#ifdef _WIN32
    _putenv_s("AURA_SCAN_WRITE_LOCK_RETRY_MS", value ? value : "");
#else
    if (value && *value) {
        setenv("AURA_SCAN_WRITE_LOCK_RETRY_MS", value, 1);
    } else {
        unsetenv("AURA_SCAN_WRITE_LOCK_RETRY_MS");
    }
#endif
}

static void setWpk2DetailWriterForTest(const char* value) {
#ifdef _WIN32
    _putenv_s("AURA_WPK2_DETAIL_WRITER", value ? value : "");
#else
    if (value && *value) {
        setenv("AURA_WPK2_DETAIL_WRITER", value, 1);
    } else {
        unsetenv("AURA_WPK2_DETAIL_WRITER");
    }
#endif
}

static void writeSilentMonoWav(const fs::path& path, int sampleRate = 8000, int frameCount = 128) {
    const int channels = 1;
    const int bitsPerSample = 16;
    const int blockAlign = channels * (bitsPerSample / 8);
    const int byteRate = sampleRate * blockAlign;
    const std::uint32_t dataSize = static_cast<std::uint32_t>(frameCount * blockAlign);
    const std::uint32_t riffSize = 36u + dataSize;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), sizeof(riffSize));
    out.write("WAVE", 4);
    out.write("fmt ", 4);

    const std::uint32_t fmtChunkSize = 16;
    const std::uint16_t audioFormat = 1;
    const std::uint16_t numChannels = static_cast<std::uint16_t>(channels);
    const std::uint16_t bits = static_cast<std::uint16_t>(bitsPerSample);
    const std::uint16_t align = static_cast<std::uint16_t>(blockAlign);
    out.write(reinterpret_cast<const char*>(&fmtChunkSize), sizeof(fmtChunkSize));
    out.write(reinterpret_cast<const char*>(&audioFormat), sizeof(audioFormat));
    out.write(reinterpret_cast<const char*>(&numChannels), sizeof(numChannels));
    out.write(reinterpret_cast<const char*>(&sampleRate), sizeof(sampleRate));
    out.write(reinterpret_cast<const char*>(&byteRate), sizeof(byteRate));
    out.write(reinterpret_cast<const char*>(&align), sizeof(align));
    out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));

    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataSize), sizeof(dataSize));
    std::vector<std::int16_t> pcm(static_cast<size_t>(frameCount * channels), 0);
    out.write(reinterpret_cast<const char*>(pcm.data()),
               static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
}

static void writeMonoImpulseWav(const fs::path& path,
                                int sampleRate,
                                int frameCount,
                                int impulseFrame,
                                std::int16_t amplitude = 28000) {
    const int channels = 1;
    const int bitsPerSample = 16;
    const int blockAlign = channels * (bitsPerSample / 8);
    const int byteRate = sampleRate * blockAlign;
    const std::uint32_t dataSize = static_cast<std::uint32_t>(frameCount * blockAlign);
    const std::uint32_t riffSize = 36u + dataSize;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), sizeof(riffSize));
    out.write("WAVE", 4);
    out.write("fmt ", 4);

    const std::uint32_t fmtChunkSize = 16;
    const std::uint16_t audioFormat = 1;
    const std::uint16_t numChannels = static_cast<std::uint16_t>(channels);
    const std::uint16_t bits = static_cast<std::uint16_t>(bitsPerSample);
    const std::uint16_t align = static_cast<std::uint16_t>(blockAlign);
    out.write(reinterpret_cast<const char*>(&fmtChunkSize), sizeof(fmtChunkSize));
    out.write(reinterpret_cast<const char*>(&audioFormat), sizeof(audioFormat));
    out.write(reinterpret_cast<const char*>(&numChannels), sizeof(numChannels));
    out.write(reinterpret_cast<const char*>(&sampleRate), sizeof(sampleRate));
    out.write(reinterpret_cast<const char*>(&byteRate), sizeof(byteRate));
    out.write(reinterpret_cast<const char*>(&align), sizeof(align));
    out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));

    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataSize), sizeof(dataSize));
    std::vector<std::int16_t> pcm(static_cast<size_t>(frameCount * channels), 0);
    if (impulseFrame >= 0 && impulseFrame < frameCount) {
        pcm[(size_t)impulseFrame] = amplitude;
    }
    out.write(reinterpret_cast<const char*>(pcm.data()),
              static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
}

static void writeSilentStereoWav(const fs::path& path, int sampleRate = 8000, int frameCount = 128) {
    const int channels = 2;
    const int bitsPerSample = 16;
    const int blockAlign = channels * (bitsPerSample / 8);
    const int byteRate = sampleRate * blockAlign;
    const std::uint32_t dataSize = static_cast<std::uint32_t>(frameCount * blockAlign);
    const std::uint32_t riffSize = 36u + dataSize;

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), sizeof(riffSize));
    out.write("WAVE", 4);
    out.write("fmt ", 4);

    const std::uint32_t fmtChunkSize = 16;
    const std::uint16_t audioFormat = 1;
    const std::uint16_t numChannels = static_cast<std::uint16_t>(channels);
    const std::uint16_t bits = static_cast<std::uint16_t>(bitsPerSample);
    const std::uint16_t align = static_cast<std::uint16_t>(blockAlign);
    out.write(reinterpret_cast<const char*>(&fmtChunkSize), sizeof(fmtChunkSize));
    out.write(reinterpret_cast<const char*>(&audioFormat), sizeof(audioFormat));
    out.write(reinterpret_cast<const char*>(&numChannels), sizeof(numChannels));
    out.write(reinterpret_cast<const char*>(&sampleRate), sizeof(sampleRate));
    out.write(reinterpret_cast<const char*>(&byteRate), sizeof(byteRate));
    out.write(reinterpret_cast<const char*>(&align), sizeof(align));
    out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));

    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataSize), sizeof(dataSize));
    std::vector<std::int16_t> pcm(static_cast<size_t>(frameCount * channels), 0);
    out.write(reinterpret_cast<const char*>(pcm.data()),
              static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
}

static void writeBextTaggedWav(const fs::path& path,
                               const std::string& description,
                               int sampleRate = 8000,
                               int frameCount = 128) {
    const int channels = 1;
    const int bitsPerSample = 16;
    const int blockAlign = channels * (bitsPerSample / 8);
    const int byteRate = sampleRate * blockAlign;
    const std::uint32_t dataSize = static_cast<std::uint32_t>(frameCount * blockAlign);
    const std::uint32_t bextSize = 602;
    const std::uint32_t riffSize = 4u + (8u + 16u) + (8u + dataSize) + (8u + bextSize);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write("RIFF", 4);
    out.write(reinterpret_cast<const char*>(&riffSize), sizeof(riffSize));
    out.write("WAVE", 4);
    out.write("fmt ", 4);

    const std::uint32_t fmtChunkSize = 16;
    const std::uint16_t audioFormat = 1;
    const std::uint16_t numChannels = static_cast<std::uint16_t>(channels);
    const std::uint16_t bits = static_cast<std::uint16_t>(bitsPerSample);
    const std::uint16_t align = static_cast<std::uint16_t>(blockAlign);
    out.write(reinterpret_cast<const char*>(&fmtChunkSize), sizeof(fmtChunkSize));
    out.write(reinterpret_cast<const char*>(&audioFormat), sizeof(audioFormat));
    out.write(reinterpret_cast<const char*>(&numChannels), sizeof(numChannels));
    out.write(reinterpret_cast<const char*>(&sampleRate), sizeof(sampleRate));
    out.write(reinterpret_cast<const char*>(&byteRate), sizeof(byteRate));
    out.write(reinterpret_cast<const char*>(&align), sizeof(align));
    out.write(reinterpret_cast<const char*>(&bits), sizeof(bits));

    std::vector<char> bext(bextSize, 0);
    std::copy_n(description.data(), std::min<size_t>(description.size(), 255), bext.data());
    out.write("bext", 4);
    out.write(reinterpret_cast<const char*>(&bextSize), sizeof(bextSize));
    out.write(bext.data(), static_cast<std::streamsize>(bext.size()));

    out.write("data", 4);
    out.write(reinterpret_cast<const char*>(&dataSize), sizeof(dataSize));
    std::vector<std::int16_t> pcm(static_cast<size_t>(frameCount * channels), 0);
    out.write(reinterpret_cast<const char*>(pcm.data()),
              static_cast<std::streamsize>(pcm.size() * sizeof(std::int16_t)));
}

static void writeTinyCoverImage(const fs::path& path) {
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    const char bytes[] = "not-a-real-jpeg-but-large-enough-for-thumb-cache";
    out.write(bytes, sizeof(bytes));
}

static bool check(bool condition, const char* label, int& failures) {
    std::cout << (condition ? "PASS" : "FAIL") << ": " << label << "\n";
    if (!condition) {
        ++failures;
    }
    return condition;
}

static bool approxEqual(float a, float b, float tolerance = 0.0001f) {
    return std::fabs(a - b) <= tolerance;
}

static int testWpk2PeakEnvelopeCodecRoundTripsStereo() {
    int failures = 0;
    const std::vector<float> peaks = {0.25f, 0.50f, 0.75f, 1.0f};
    const std::vector<float> mins = {-0.10f, -0.20f, -0.30f, -0.40f};
    std::vector<std::uint8_t> blob;

    check(WaveformExtractor::EncodePeakEnvelopeInt16(peaks, mins, 2, 2, blob),
          "WPK2 stereo encode succeeds", failures);
    check(!blob.empty(), "WPK2 stereo encode writes a blob", failures);
    check(blob.size() == 24, "WPK2 stereo 2-bucket payload is 16 bytes plus 8-byte header", failures);
    check(WaveformExtractor::IsPeakEnvelopeInt16Blob(blob),
          "WPK2 stereo blob is detected by header", failures);

    std::vector<float> decodedPeaks;
    std::vector<float> decodedMins;
    int decodedChannels = 0;
    int decodedBuckets = 0;
    check(WaveformExtractor::DecodePeakEnvelopeInt16(blob, decodedPeaks, decodedMins, decodedChannels, decodedBuckets),
          "WPK2 stereo decode succeeds", failures);
    check(decodedChannels == 2, "WPK2 stereo decode preserves channel count", failures);
    check(decodedBuckets == 2, "WPK2 stereo decode preserves bucket count", failures);
    check(decodedPeaks.size() == peaks.size(), "WPK2 stereo decode restores max shape", failures);
    check(decodedMins.size() == mins.size(), "WPK2 stereo decode restores min shape", failures);
    for (size_t i = 0; i < peaks.size() && i < decodedPeaks.size(); ++i) {
        check(approxEqual(decodedPeaks[i], peaks[i]), "WPK2 stereo max roundtrip stays close", failures);
        check(approxEqual(decodedMins[i], mins[i]), "WPK2 stereo min roundtrip stays close", failures);
    }
    return failures;
}

static int testWpk2PeakEnvelopeCodecRejectsMalformedAndLegacyCollision() {
    int failures = 0;

    std::vector<std::uint8_t> malformed = {0x00, 'W', 'P', 'K', '2'};
    check(!WaveformExtractor::IsPeakEnvelopeInt16Blob(malformed),
          "short WPK2-like blob is not detected as valid WPK2", failures);

    std::vector<float> decodedPeaks;
    std::vector<float> decodedMins;
    int decodedChannels = 0;
    int decodedBuckets = 0;
    check(!WaveformExtractor::DecodePeakEnvelopeInt16(malformed, decodedPeaks, decodedMins, decodedChannels, decodedBuckets),
          "malformed WPK2 blob is rejected", failures);

    std::vector<std::uint8_t> legacyFloatCollision(16, 0);
    legacyFloatCollision[0] = 'W';
    legacyFloatCollision[1] = 'P';
    legacyFloatCollision[2] = 'K';
    legacyFloatCollision[3] = '2';
    check(!WaveformExtractor::IsPeakEnvelopeInt16Blob(legacyFloatCollision),
          "legacy float blob with old 4-byte magic pattern is not detected as WPK2", failures);
    return failures;
}

static int testWpk2PeakEnvelopeCodecPreservesQuietTail() {
    int failures = 0;
    const std::vector<float> peaks = {0.0f, 0.00001f, 0.001f};
    const std::vector<float> mins = {0.0f, -0.00001f, -0.001f};
    std::vector<std::uint8_t> blob;

    check(WaveformExtractor::EncodePeakEnvelopeInt16(peaks, mins, 1, 3, blob),
          "WPK2 quiet encode succeeds", failures);

    std::vector<float> decodedPeaks;
    std::vector<float> decodedMins;
    int decodedChannels = 0;
    int decodedBuckets = 0;
    check(WaveformExtractor::DecodePeakEnvelopeInt16(blob, decodedPeaks, decodedMins, decodedChannels, decodedBuckets),
          "WPK2 quiet decode succeeds", failures);
    check(decodedPeaks.size() == peaks.size(), "WPK2 quiet decode restores max shape", failures);
    check(decodedMins.size() == mins.size(), "WPK2 quiet decode restores min shape", failures);
    if (decodedPeaks.size() >= 3 && decodedMins.size() >= 3) {
        check(decodedPeaks[0] == 0.0f, "WPK2 quiet exact zero stays zero", failures);
        check(decodedMins[0] == 0.0f, "WPK2 quiet exact negative zero stays zero", failures);
        check(decodedPeaks[1] > 0.0f, "WPK2 quiet positive non-zero survives quantization", failures);
        check(decodedMins[1] < 0.0f, "WPK2 quiet negative non-zero survives quantization", failures);
        check(approxEqual(decodedPeaks[2], peaks[2]), "WPK2 quiet audible positive value stays close", failures);
        check(approxEqual(decodedMins[2], mins[2]), "WPK2 quiet audible negative value stays close", failures);
    }
    return failures;
}

static bool waitForPrecompute(Database& db, int minProcessed) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        if (db.precomputeQueueDepth() == 0 && db.precomputeProcessedCount() >= minProcessed) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return db.precomputeQueueDepth() == 0 && db.precomputeProcessedCount() >= minProcessed;
}

static int querySingleInt(const std::string& dbPath, const char* sql, int fallback = -1) {
    sqlite3* raw = nullptr;
    if (sqlite3_open_v2(dbPath.c_str(), &raw, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (raw) sqlite3_close(raw);
        return fallback;
    }
    sqlite3_stmt* stmt = nullptr;
    int value = fallback;
    if (sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            value = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(raw);
    return value;
}

static int querySingleInt(sqlite3* raw, const char* sql, int fallback = -1) {
    if (!raw) return fallback;
    sqlite3_stmt* stmt = nullptr;
    int value = fallback;
    if (sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) == SQLITE_OK) {
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            value = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    return value;
}

static int countExternalWaveformRowsByPath(sqlite3* raw, const std::string& filePath) {
    if (!raw) return -1;
    sqlite3_stmt* stmt = nullptr;
    int value = -1;
    const char* sql = "SELECT COUNT(*) FROM waveforms_db.external_waveforms WHERE file_path = ?";
    if (sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_text(stmt, 1, filePath.c_str(), -1, SQLITE_TRANSIENT);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            value = sqlite3_column_int(stmt, 0);
        }
        sqlite3_finalize(stmt);
    }
    return value;
}

static int64_t fileTimeToUnixSecondsForTest(const fs::file_time_type& ftime) {
    using namespace std::chrono;
    auto sctp = time_point_cast<seconds>(ftime - fs::file_time_type::clock::now() + system_clock::now());
    return static_cast<int64_t>(sctp.time_since_epoch().count());
}

static bool insertExternalWaveformDetailRow(sqlite3* raw,
                                            const fs::path& filePath,
                                            const std::vector<float>& detail,
                                            const std::vector<float>& minDetail,
                                            int channels) {
    if (!raw || detail.empty()) return false;
    std::error_code ec;
    const int64_t fileSize = static_cast<int64_t>(fs::file_size(filePath, ec));
    if (ec) return false;
    const int64_t fileMtime = fileTimeToUnixSecondsForTest(fs::last_write_time(filePath, ec));
    if (ec) return false;

    sqlite3_stmt* stmt = nullptr;
    const char* sql = R"(
        INSERT OR REPLACE INTO waveforms_db.external_waveforms
            (file_path, file_size, file_mtime, waveform_detail, waveform_min_detail,
             detail_num_channels, updated_at, cache_key)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?)
    )";
    if (sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    const std::string pathUtf8 = filePath.u8string();
    const std::string cacheKey = std::to_string(fileSize) + ":" + std::to_string(fileMtime);
    sqlite3_bind_text(stmt, 1, pathUtf8.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 2, fileSize);
    sqlite3_bind_int64(stmt, 3, fileMtime);
    sqlite3_bind_blob(stmt, 4, detail.data(), (int)(detail.size() * sizeof(float)), SQLITE_TRANSIENT);
    if (minDetail.empty()) {
        sqlite3_bind_null(stmt, 5);
    } else {
        sqlite3_bind_blob(stmt, 5, minDetail.data(), (int)(minDetail.size() * sizeof(float)), SQLITE_TRANSIENT);
    }
    sqlite3_bind_int(stmt, 6, channels);
    sqlite3_bind_int64(stmt, 7, 1);
    sqlite3_bind_text(stmt, 8, cacheKey.c_str(), -1, SQLITE_TRANSIENT);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

static bool insertWpk2WaveformDetailRow(sqlite3* raw,
                                        int64_t fileId,
                                        const std::vector<std::uint8_t>& blob,
                                        int channels) {
    if (!raw || fileId <= 0 || blob.empty() || channels <= 0) return false;
    sqlite3_stmt* stmt = nullptr;
    const char* sql = R"(
        INSERT INTO waveforms_db.waveforms
            (file_id, waveform_detail, waveform_min_detail, detail_num_channels,
             status, error_code, retry_count, updated_at)
        VALUES (?, ?, NULL, ?, 'done', '', 0, 1)
        ON CONFLICT(file_id) DO UPDATE SET
            waveform_detail = excluded.waveform_detail,
            waveform_min_detail = NULL,
            detail_num_channels = excluded.detail_num_channels,
            status = 'done',
            error_code = '',
            retry_count = 0,
            updated_at = excluded.updated_at
    )";
    if (sqlite3_prepare_v2(raw, sql, -1, &stmt, nullptr) != SQLITE_OK) return false;
    sqlite3_bind_int64(stmt, 1, fileId);
    sqlite3_bind_blob(stmt, 2, blob.data(), (int)blob.size(), SQLITE_TRANSIENT);
    sqlite3_bind_int(stmt, 3, channels);
    const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
    sqlite3_finalize(stmt);
    return ok;
}

static bool execSqlite(const std::string& dbPath, const char* sql) {
    sqlite3* raw = nullptr;
    if (sqlite3_open_v2(dbPath.c_str(), &raw, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (raw) sqlite3_close(raw);
        return false;
    }
    char* err = nullptr;
    const bool ok = sqlite3_exec(raw, sql, nullptr, nullptr, &err) == SQLITE_OK;
    sqlite3_free(err);
    sqlite3_close(raw);
    return ok;
}

static bool execSqlite(sqlite3* raw, const char* sql) {
    if (!raw) return false;
    char* err = nullptr;
    const bool ok = sqlite3_exec(raw, sql, nullptr, nullptr, &err) == SQLITE_OK;
    if (!ok && err) {
        std::cerr << "sqlite exec failed: " << err << "\n";
    }
    sqlite3_free(err);
    return ok;
}

static int waveformSidecarRmsBytes(Database& db, const fs::path& mainDbPath) {
    const std::string waveformsPath = db.getWaveformsDbPathPublic(mainDbPath.u8string());
    return querySingleInt(
        waveformsPath,
        "SELECT COALESCE(length(rms_data), 0) FROM waveforms LIMIT 1",
        -1);
}

static int testScanPrecomputeWritesCompleteWaveformCache() {
    int failures = 0;
    const fs::path root = makeTempRoot("pending_only");
    const fs::path audioPath = root / "pending_only.wav";
    const fs::path dbPath = root / "pending_only.db";
    writeSilentMonoWav(audioPath, 48000, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS * 2);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const int processedBefore = db.precomputeProcessedCount();
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, true);
    check(stats.added == 1, "scan inserts one audio file", failures);
    check(waitForPrecompute(db, processedBefore + 1), "precompute worker drains scan job", failures);

    WaveformCacheState cacheState;
    const bool hasCacheState = db.getWaveformCacheStateByPath(audioPath.u8string(), cacheState);
    check(hasCacheState, "scan writes waveform cache state row", failures);
    check(hasCacheState && cacheState.status == "done", "complete import marks waveform row done", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(), "complete import writes mini waveform blob", failures);
    Database::MiniWaveformBundle miniBundle;
    check(db.getMiniWaveformBundleByPath(audioPath.u8string(), miniBundle, /*targetFrames=*/1024),
          "complete import scan mini bundle is readable", failures);
    check(!miniBundle.peaks.empty(),
          "complete import scan writes decoded mini max peaks", failures);
    check(miniBundle.minPeaks.size() == miniBundle.peaks.size(),
          "complete import scan writes decoded parallel minPeaks", failures);
    const auto detailPeaks = db.getWaveformDetailByPath(audioPath.u8string());
    check(!detailPeaks.empty(), "complete import writes main detail blob", failures);
    check(detailPeaks.size() == (size_t)WaveformCachePolicy::kShortMainDetailPeaks,
          "complete import writes policy-sized main detail blob", failures);
    check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(), "complete import writes main min detail blob", failures);
    check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == 1, "complete import writes main detail channels", failures);
    const std::string waveformsPath = db.getWaveformsDbPathPublic(dbPath.u8string());
    check(querySingleInt(waveformsPath, "SELECT length(waveform_detail) FROM waveforms LIMIT 1", 0) ==
              (WaveformCachePolicy::kShortMainDetailPeaks * 4 + 8),
          "complete import stores persistent main detail as WPK2", failures);
    check(querySingleInt(waveformsPath, "SELECT waveform_min_detail IS NULL FROM waveforms LIMIT 1", 0) == 1,
          "complete import stores min envelope inside WPK2 detail blob", failures);
    check(waveformSidecarRmsBytes(db, dbPath) == 0,
          "complete import leaves rms_data NULL for default waveform cache", failures);
    check(db.countFilesNeedingDetailCache() == 0, "complete import leaves no missing detail waveform task", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testMissingScanRootReportsPathFailure() {
    int failures = 0;
    const fs::path root = makeTempRoot("missing_scan_root");
    const fs::path dbPath = root / "missing_scan_root.db";
    const fs::path missing = root / "does-not-exist";
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        return 1;
    }
    int callbackCurrent = -1, callbackTotal = -1;
    const ScanStats stats = db.scanDirectoryEx(
        missing.u8string(), true, false, false,
        [&](int current, int total, const std::string&, bool) {
            callbackCurrent = current;
            callbackTotal = total;
        }, nullptr, 1, false);
    check(stats.errors == 1 && stats.total == 0,
          "missing scan root reports one failure without discovered audio", failures);
    check(stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Path)] == 1,
          "missing scan root is classified as a path failure", failures);
    check(!stats.errorMessages.empty() &&
              stats.errorMessages.front().find(missing.u8string()) != std::string::npos,
          "missing scan root retains its path for result details", failures);
    check(callbackCurrent == 0 && callbackTotal == 1,
          "missing scan root publishes a bounded terminal callback", failures);
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteImportSkipsPersistentDetailForOverFiveMinutes() {
    int failures = 0;
    const fs::path root = makeTempRoot("long_file_mini_only");
    const fs::path audioPath = root / "long_file_mini_only.wav";
    const fs::path dbPath = root / "long_file_mini_only.db";
    writeSilentMonoWav(audioPath, 8000, 8000 * 301);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const int processedBefore = db.precomputeProcessedCount();
    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/true);
    check(stats.added == 1, "long-file import inserts one audio file", failures);
    check(stats.waveformLongDetailSkipped >= 1,
          "long-file import reports skipped persistent main detail", failures);
    check(waitForPrecompute(db, processedBefore + 1),
          "long-file precompute worker drains mini-only job", failures);

    WaveformCacheState cacheState;
    const bool hasCacheState = db.getWaveformCacheStateByPath(audioPath.u8string(), cacheState);
    check(hasCacheState, "long-file import writes waveform cache state row", failures);
    check(hasCacheState && cacheState.status == "done",
          "long-file import marks mini-only waveform row done", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(),
          "long-file import still writes persistent mini waveform", failures);
    Database::MiniWaveformBundle longMiniBundle;
    check(db.getMiniWaveformBundleByPath(audioPath.u8string(), longMiniBundle, /*targetFrames=*/1024),
          "long-file import scan mini bundle is readable", failures);
    check(!longMiniBundle.peaks.empty(),
          "long-file import scan writes decoded mini max peaks", failures);
    check(longMiniBundle.minPeaks.size() == longMiniBundle.peaks.size(),
          "long-file import scan writes decoded parallel minPeaks", failures);
    const int longMiniChannels = std::max(1, longMiniBundle.miniNumChannels);
    const int longMiniPeakCount = static_cast<int>(longMiniBundle.peaks.size()) / longMiniChannels;
    check(longMiniPeakCount > 128,
          "long-file import scan adaptive sentinel exceeds old fixed 128 peaks", failures);
    check(longMiniPeakCount >= 512,
          "long-file import scan raised cap produces at least 512 decoded peaks", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "long-file import does not persist main detail", failures);
    check(db.getWaveformMinDetailByPath(audioPath.u8string()).empty(),
          "long-file import does not persist min detail", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "long-file import is not counted as missing persistent detail", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "long-file import is not returned by incremental detail rebuild", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 0,
          "long-file import does not keep any waveform cache debt after mini exists", failures);

    const std::string waveformsPath = db.getWaveformsDbPathPublic(dbPath.u8string());
    check(querySingleInt(waveformsPath,
                         "SELECT COALESCE(length(waveform_detail), 0) FROM waveforms LIMIT 1",
                         -1) == 0,
          "long-file sidecar detail blob remains NULL", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanStatsReportIngestSummary() {
    int failures = 0;
    const fs::path root = makeTempRoot("ingest_summary");
    const fs::path audioPath = root / "ingest_summary.wav";
    const fs::path dbPath = root / "ingest_summary.db";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    auto& diag = DiagnosticsLogger::instance();
    diag.setEnabled(true);
    diag.setMaxEntries(512);
    diag.clear();

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "scan inserts one file for ingest summary", failures);
    check(stats.ingested == 1, "scan stats reports this-run ingested count", failures);
    check(stats.failedFiles == 0, "successful scan reports no failed files", failures);
    check(stats.ingestDurationMs >= 0, "scan stats reports ingest duration", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanCollectsUppercaseExtensions() {
    int failures = 0;
    const fs::path root = makeTempRoot("uppercase_ext");
    const fs::path dbPath = root / "uppercase_ext.db";
    writeSilentMonoWav(root / "UPPER.WAV");
    writeSilentMonoWav(root / "Mixed.WaV");
    writeSilentMonoWav(root / "lower.wav");
    {
        std::ofstream note(root / "readme.TXT", std::ios::binary | std::ios::trunc);
        note << "not audio";
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 3, "scan collects every case spelling of an audio extension", failures);

    const auto records = db.getAllFiles();
    check(records.size() == 3, "scan stores all three case-spelled audio files", failures);
    bool sawUpper = false;
    bool sawMixed = false;
    for (const auto& record : records) {
        if (record.fileName == "UPPER.WAV") {
            sawUpper = true;
            check(record.extension == ".wav", "uppercase extension is stored lowercased", failures);
        } else if (record.fileName == "Mixed.WaV") {
            sawMixed = true;
            check(record.extension == ".wav", "mixed-case extension is stored lowercased", failures);
        }
    }
    check(sawUpper, "UPPER.WAV record is present", failures);
    check(sawMixed, "Mixed.WaV record is present", failures);

    SearchFilter knownAudioOnly;
    knownAudioOnly.includeOnlyKnownExts = true;
    const auto filtered = db.searchFiles(knownAudioOnly, 100, 0);
    check(filtered.size() == 3, "file-type filter keeps case-spelled WAV rows", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteWaveformExtractionReturnsAllScanArtifacts() {
    int failures = 0;
    const fs::path root = makeTempRoot("complete_extract");
    const fs::path audioPath = root / "complete_extract.wav";
    writeSilentMonoWav(audioPath, 16000, 4096);

    WaveformExtractResult mini;
    WaveformExtractResult detail;
    const bool miniExtracted = WaveformExtractor::ExtractMini(audioPath.u8string(), 100, mini);
    const bool detailExtracted = WaveformExtractor::ExtractDetail(
        audioPath.u8string(),
        AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS,
        true,
        detail);

    check(miniExtracted, "mini extraction succeeds", failures);
    check(detailExtracted, "detail extraction succeeds", failures);
    check(!mini.peaks.empty(), "mini extraction returns peaks", failures);
    check(!detail.peaks.empty(), "detail extraction returns peaks", failures);
    check(!detail.rms.empty(), "detail extraction returns RMS", failures);
    check(detail.sampleRate == 16000, "detail extraction returns sample rate", failures);
    check(detail.channels == 1, "detail extraction returns channel count", failures);
    check(detail.decodedFrames == 4096, "detail extraction records decoded frame count", failures);
    check(detail.peaks.size() <= (size_t)AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS,
          "detail extraction respects the requested detail peak budget", failures);
    check(detail.rms.size() == detail.peaks.size(),
          "detail extraction returns RMS aligned with detail peaks", failures);
    check(detail.hasTrueRms, "detail extraction returns true RMS", failures);

    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformExtractionUnicodePathRejectsEmbeddedNul() {
    int failures = 0;
    const fs::path root = makeTempRoot("unicode_path_boundary");
    const fs::path audioPath = root / fs::u8path(u8"波形 😀.wav");
    writeSilentMonoWav(audioPath, 16000, 4096);

    const std::string validPath = audioPath.u8string();
    WaveformExtractResult mini;
    WaveformExtractResult detail;
    check(WaveformExtractor::ExtractMini(validPath, 100, mini),
          "Unicode path mini extraction succeeds", failures);
    check(WaveformExtractor::ExtractDetail(
              validPath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS, true, detail),
          "Unicode path detail extraction succeeds", failures);

    std::string embeddedNulPath = validPath;
    embeddedNulPath.append("\0.wav", 5);
    WaveformExtractResult nulMini;
    nulMini.peaks = {1.0f};
    nulMini.minPeaks = {-1.0f};
    nulMini.rms = {0.5f};
    nulMini.channels = 2;
    nulMini.samplesPerPeak = 64;
    nulMini.decodedFrames = 128;
    nulMini.sampleRate = 48000;
    nulMini.ok = true;
    nulMini.errorCode = "stale";
    nulMini.trueRmsDbfs = -12.0f;
    nulMini.hasTrueRms = true;
    HarkenSearch::MediaFoundationAudio::DecodedAudioBuffer nulDecoded;
    nulDecoded.sampleRate = 48000;
    nulDecoded.channels = 2;
    nulDecoded.totalFrames = 128;
    nulDecoded.durationSeconds = 1.0f;
    nulDecoded.interleaved = {0.5f, -0.5f};
    WaveformExtractResult nulDetail = nulMini;

    check(!WaveformExtractor::ExtractMiniReturningDecoded(
              embeddedNulPath, 100, nulMini, false, nullptr, nulDecoded),
          "embedded NUL mini path does not open valid prefix", failures);
    check(nulMini.peaks.empty() && nulMini.minPeaks.empty() && nulMini.rms.empty(),
          "embedded NUL mini clears stale waveform vectors", failures);
    check(!nulMini.ok && nulMini.channels == 0 && nulMini.samplesPerPeak == 0 &&
              nulMini.decodedFrames == 0 && nulMini.sampleRate == 0 &&
              !nulMini.hasTrueRms && nulMini.trueRmsDbfs == -100.0f,
          "embedded NUL mini clears stale waveform metadata", failures);
    check(nulMini.errorCode == "decoder_init_failed",
          "embedded NUL mini reports decoder_init_failed", failures);
    check(nulDecoded.interleaved.empty() && nulDecoded.sampleRate == 0 &&
              nulDecoded.channels == 0 && nulDecoded.totalFrames == 0 &&
              nulDecoded.durationSeconds == 0.0f,
          "embedded NUL mini clears stale decoded audio", failures);
    check(!WaveformExtractor::ExtractDetail(
              embeddedNulPath, AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS, true, nulDetail),
          "embedded NUL detail path does not open valid prefix", failures);
    check(nulDetail.peaks.empty() && nulDetail.minPeaks.empty() && nulDetail.rms.empty(),
          "embedded NUL detail clears stale waveform vectors", failures);
    check(!nulDetail.ok && nulDetail.channels == 0 && nulDetail.samplesPerPeak == 0 &&
              nulDetail.decodedFrames == 0 && nulDetail.sampleRate == 0 &&
              !nulDetail.hasTrueRms && nulDetail.trueRmsDbfs == -100.0f,
          "embedded NUL detail clears stale waveform metadata", failures);
    check(nulDetail.errorCode == "decoder_init_failed",
          "embedded NUL detail reports decoder_init_failed", failures);

    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFullImportRescanKeepsMissingDetailEligible() {
    int failures = 0;
    const fs::path root = makeTempRoot("rescan_missing_detail");
    const fs::path audioPath = root / "rescan_missing_detail.wav";
    const fs::path dbPath = root / "rescan_missing_detail.db";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(initialStats.added == 1, "initial lightweight scan inserts one audio file", failures);
    check(db.countFilesNeedingDetailCache() == 1, "lightweight scan leaves one missing detail waveform task", failures);

    const int processedBefore = db.precomputeProcessedCount();
    const ScanStats fullImportRescan = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, true);
    check(fullImportRescan.total == 1, "complete import rescan still discovers the existing audio file", failures);
    check(fullImportRescan.added == 0 && fullImportRescan.updated == 0,
          "complete import rescan can finish with only skipped existing rows", failures);
    check(waitForPrecompute(db, processedBefore + 1), "complete import rescan queues missing waveform work", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "complete import rescan fills missing detail waveform cache", failures);
    check(db.getWaveformDetailRebuildTasks(8, 0, true).empty(),
          "complete import rescan does not leave post-scan rebuild tasks", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(), "complete import rescan writes mini waveform", failures);
    check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(), "complete import rescan writes detail waveform", failures);
    check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(), "complete import rescan writes min detail waveform", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFullImportRescanRepairsDoneRowWithMissingMiniBlob() {
    int failures = 0;
    const fs::path root = makeTempRoot("rescan_missing_mini_done");
    const fs::path audioPath = root / "rescan_missing_mini_done.wav";
    const fs::path dbPath = root / "rescan_missing_mini_done.db";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(initialStats.added == 1, "initial lightweight scan inserts fixture file", failures);

    SearchFilter filter;
    const auto rows = db.searchFiles(filter, 4, 0);
    check(rows.size() == 1, "fixture row can be queried for cache key", failures);
    if (rows.empty()) {
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.saveWaveformDetailByPath(audioPath.u8string(),
                                      {0.1f, 0.2f, 0.3f, 0.4f},
                                      {-0.1f, -0.2f, -0.3f, -0.4f}),
          "fixture detail blob saved", failures);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "done", "", 0, cacheKey),
          "fixture malformed done state saved", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "fixture starts with missing mini waveform blob", failures);
    check(db.hasWaveformDetailByPath(audioPath.u8string()),
          "fixture starts with existing detail waveform blob", failures);

    const int processedBefore = db.precomputeProcessedCount();
    const ScanStats fullImportRescan = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, true);
    check(fullImportRescan.total == 1, "complete import rescan discovers existing fixture", failures);
    check(waitForPrecompute(db, processedBefore + 1),
          "complete import rescan queues malformed done row for mini repair", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(),
          "complete import rescan repairs missing mini waveform blob", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteImportUsesBackgroundFolderCoverDiscovery() {
    int failures = 0;
    const fs::path root = makeTempRoot("cover_indexing");
    const fs::path nested = root / "Pack" / "Sub";
    const fs::path audioPath = nested / "whoosh.wav";
    const fs::path dbPath = root / "cover_indexing.db";
    std::error_code ec;
    fs::create_directories(nested, ec);
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root, ec);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, true);
    check(stats.added == 1, "complete import cover indexing scan inserts one nested audio file", failures);

    const AudioRecord rec = db.getFileByPath(audioPath.u8string());
    check(!rec.folderCoverKey.empty(), "complete import writes folder cover key using background discovery", failures);
    check(!rec.folderCoverSrcPath.empty(), "complete import writes folder cover source path", failures);

    const auto wall = db.getGlobalCoverWallEntries();
    check(!wall.empty(), "complete import finalized folder cover appears in global cover wall entries", failures);

    db.close();
    removeDbArtifacts(dbPath);
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteImportWritesFolderCoverThumb() {
    int failures = 0;
    const fs::path root = makeTempRoot("cover_indexing_complete");
    const fs::path nested = root / "Pack" / "Sub";
    const fs::path audioPath = nested / "whoosh.wav";
    const fs::path coverPath = root / "Pack" / "cover.jpg";
    const fs::path dbPath = root / "cover_indexing_complete.db";
    std::error_code ec;
    fs::create_directories(nested, ec);
    writeSilentMonoWav(audioPath);
    writeTinyCoverImage(coverPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root, ec);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, true);
    check(stats.added == 1, "complete import inserts one audio file with folder cover", failures);

    const AudioRecord rec = db.getFileByPath(audioPath.u8string());
    check(!rec.folderCoverKey.empty(), "complete import writes folder cover key", failures);

    std::vector<uint8_t> thumbData;
    std::string thumbMime;
    check(db.getCoverThumb(rec.folderCoverKey, thumbData, thumbMime) && !thumbData.empty(),
          "complete import writes folder cover thumbnail blob", failures);

    db.close();
    removeDbArtifacts(dbPath);
    fs::remove_all(root, ec);
    return failures;
}

static int testFastImportDefersCoverAndWaveformCaches() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_import_deferred_cache");
    const fs::path nested = root / "Pack" / "Sub";
    const fs::path audioPath = nested / "whoosh.wav";
    const fs::path coverPath = root / "Pack" / "cover.jpg";
    const fs::path dbPath = root / "fast_import_deferred_cache.db";
    std::error_code ec;
    fs::create_directories(nested, ec);
    writeSilentMonoWav(audioPath);
    writeTinyCoverImage(coverPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root, ec);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "fast import inserts one audio file", failures);

    const AudioRecord rec = db.getFileByPath(audioPath.u8string());
    check(rec.folderCoverKey.empty(), "fast import leaves folder cover key for later rebuild", failures);
    check(rec.folderCoverSrcPath.empty(), "fast import leaves folder cover source for later rebuild", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "fast import does not write main detail waveform cache", failures);
    check(db.countFilesNeedingDetailCache() == 1,
          "fast import leaves file eligible for later waveform rebuild", failures);

    db.close();
    removeDbArtifacts(dbPath);
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformPurgeApis() {
    int failures = 0;
    const fs::path root = makeTempRoot("purge");
    const fs::path audioPath = root / "purge.wav";
    const fs::path uncachedPath = root / "purge_uncached.wav";
    const fs::path dbPath = root / "purge.db";
    writeSilentMonoWav(audioPath);
    writeSilentMonoWav(uncachedPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 2, "two-file fixture scanned before purge checks", failures);
    check(db.saveWaveformByPath(audioPath.u8string(), {0.1f, 0.3f, 0.2f, 0.4f}, -18.0f, 1),
          "save mini waveform succeeds", failures);
    check(db.saveWaveformDetailByPath(audioPath.u8string(),
                                      {0.6f, 0.2f, 0.7f, 0.1f, 0.5f, 0.4f},
                                      {-0.6f, -0.2f, -0.7f, -0.1f, -0.5f, -0.4f}),
          "save detail waveform succeeds", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(), "mini waveform exists before purge", failures);
    check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(), "detail waveform exists before purge", failures);
    check(db.saveRmsDataByPath(audioPath.u8string(), {0.2f, 0.3f, 0.4f}),
          "save main RMS proof before mini-only purge", failures);
    const int miniMissingBefore = db.countFilesNeedingWaveformCache();
    const int detailMissingBefore = db.countFilesNeedingDetailCache();
    check(miniMissingBefore == 1, "partial fixture starts with one missing mini cache", failures);
    check(detailMissingBefore == 1, "uncached fixture keeps detail debt explicit", failures);

    const int coldMiniPurged = db.purgeAllMiniWaveform();
    check(coldMiniPurged == 1, "mini-only purge reports only the cached row", failures);
    check(miniMissingBefore + coldMiniPurged == stats.added,
          "partial-cache accounting conserves every fixture row", failures);
    check(db.countFilesNeedingWaveformCache() == stats.added,
          "mini-only purge makes every fixture row cold", failures);
    check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "mini-only purge preserves main detail", failures);
    check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(),
          "mini-only purge preserves main min detail", failures);
    check(!db.getRmsDataByPath(audioPath.u8string()).empty(),
          "mini-only purge preserves main RMS", failures);
    check(db.countFilesNeedingDetailCache() == detailMissingBefore,
          "mini-only purge preserves detail eligibility", failures);
    check(db.saveWaveformByPath(audioPath.u8string(), {0.1f, 0.3f, 0.2f, 0.4f}, -18.0f, 1),
          "restore mini waveform for legacy purge checks", failures);

    check(db.clearWaveformCacheByPath(audioPath.u8string()),
          "single-file waveform cache clear succeeds", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "single-file waveform cache clear removes mini waveform", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "single-file waveform cache clear removes detail waveform", failures);
    WaveformCacheState clearedState;
    check(db.getWaveformCacheStateByPath(audioPath.u8string(), clearedState) &&
              clearedState.status == "pending",
          "single-file waveform cache clear marks row pending", failures);

    check(db.saveWaveformByPath(audioPath.u8string(), {0.1f, 0.3f, 0.2f, 0.4f}, -18.0f, 1),
          "save mini waveform succeeds after single-file clear", failures);
    check(db.saveWaveformDetailByPath(audioPath.u8string(),
                                      {0.6f, 0.2f, 0.7f, 0.1f, 0.5f, 0.4f},
                                      {-0.6f, -0.2f, -0.7f, -0.1f, -0.5f, -0.4f}),
          "save detail waveform succeeds after single-file clear", failures);

    const int detailPurged = db.purgeAllWaveformDetail();
    check(detailPurged >= 1, "purgeAllWaveformDetail reports affected rows", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(), "detail waveform removed by purgeAllWaveformDetail", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(), "detail purge keeps mini waveform", failures);

    const int miniPurged = db.purgeAllMiniWaveform();
    check(miniPurged >= 1, "purgeAllMiniWaveform reports affected rows", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(), "mini waveform removed by purgeAllMiniWaveform", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteDetailCacheDoesNotRequireRms() {
    int failures = 0;
    const fs::path root = makeTempRoot("detail_no_rms_mono");
    const fs::path audioPath = root / "detail_no_rms_mono.wav";
    const fs::path dbPath = root / "detail_no_rms_mono.db";
    writeSilentMonoWav(audioPath, 8000, 128);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "mono no-RMS fixture scanned", failures);

    std::vector<float> peaks(128, 0.25f);
    std::vector<float> mins(peaks.size(), -0.25f);
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, 1),
          "mono complete detail cache saved without RMS", failures);
    check(waveformSidecarRmsBytes(db, dbPath) == 0,
          "mono complete detail cache leaves rms_data NULL", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "mono complete detail cache without RMS is not counted as missing", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "complete max/min/channel detail cache does not require rms_data", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testStereoDetailCacheDoesNotRequireRms() {
    int failures = 0;
    const fs::path root = makeTempRoot("detail_no_rms_stereo");
    const fs::path audioPath = root / "detail_no_rms_stereo.wav";
    const fs::path dbPath = root / "detail_no_rms_stereo.db";
    writeSilentStereoWav(audioPath, 8000, 128);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "stereo no-RMS fixture scanned", failures);

    std::vector<float> peaks(128 * 2, 0.35f);
    std::vector<float> mins(peaks.size(), -0.35f);
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, 2),
          "stereo complete detail cache saved without RMS", failures);
    check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == 2,
          "stereo complete detail cache stores channel count", failures);
    check(waveformSidecarRmsBytes(db, dbPath) == 0,
          "stereo complete detail cache leaves rms_data NULL", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "stereo complete detail cache without RMS is not counted as missing", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "stereo detail cache without RMS is valid when channels=2", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWpk2DetailCacheReadsAndDoesNotRebuild() {
    int failures = 0;
    const fs::path root = makeTempRoot("wpk2_detail_complete");
    const fs::path audioPath = root / "wpk2_detail_complete.wav";
    const fs::path dbPath = root / "wpk2_detail_complete.db";
    writeSilentStereoWav(audioPath, 48000, 48000);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "WPK2 fixture scanned", failures);
    const AudioRecord rec = db.getFileByPath(audioPath.u8string());
    check(rec.id > 0, "WPK2 fixture row has file id", failures);

    const int channels = 2;
    const int buckets = 2000;
    std::vector<float> peaks((size_t)channels * (size_t)buckets, 0.0f);
    std::vector<float> mins(peaks.size(), 0.0f);
    for (int frame = 0; frame < buckets; ++frame) {
        peaks[(size_t)frame * 2] = 0.25f;
        peaks[(size_t)frame * 2 + 1] = 0.50f;
        mins[(size_t)frame * 2] = -0.20f;
        mins[(size_t)frame * 2 + 1] = -0.45f;
    }
    std::vector<std::uint8_t> blob;
    check(WaveformExtractor::EncodePeakEnvelopeInt16(peaks, mins, channels, buckets, blob),
          "WPK2 fixture detail blob encodes", failures);
    check(blob.size() == 16008, "WPK2 stereo 2000-bucket blob is about 16KB plus header", failures);
    check(insertWpk2WaveformDetailRow(db.db(), rec.id, blob, channels),
          "WPK2-only sidecar detail row inserted", failures);

    const auto storedPeaks = db.getWaveformDetailByPath(audioPath.u8string());
    const auto storedMins = db.getWaveformMinDetailByPath(audioPath.u8string());
    check(storedPeaks.size() == peaks.size(), "WPK2 DB detail read restores max vector shape", failures);
    check(storedMins.size() == mins.size(), "WPK2 DB detail read restores min vector shape from waveform_detail", failures);
    if (storedPeaks.size() == peaks.size() && storedMins.size() == mins.size()) {
        check(approxEqual(storedPeaks[0], peaks[0]), "WPK2 DB max left channel stays close", failures);
        check(approxEqual(storedPeaks[1], peaks[1]), "WPK2 DB max right channel stays close", failures);
        check(approxEqual(storedMins[0], mins[0]), "WPK2 DB min left channel stays close", failures);
        check(approxEqual(storedMins[1], mins[1]), "WPK2 DB min right channel stays close", failures);
    }
    check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == channels,
          "WPK2 DB detail channel count remains readable", failures);
    check(db.hasWaveformDetailByPath(audioPath.u8string()),
          "WPK2-only detail row reports present", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "WPK2-only detail row is not counted as missing detail", failures);
    check(db.getFilesNeedingDetailCache(10).empty(),
          "WPK2-only detail row is not returned by fill-missing query", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "WPK2-only detail row is not returned by rebuild cursor", failures);

    const int purged = db.purgeLowResWaveformDetail(10000);
    check(purged == 0, "WPK2-only detail row is exempt from legacy low-res purge", failures);
    check(db.hasWaveformDetailByPath(audioPath.u8string()),
          "WPK2-only detail row remains present after low-res purge", failures);

    db.close();

    Database reopened;
    check(reopened.open(dbPath.u8string()), "WPK2-only detail row survives DB reopen", failures);
    if (reopened.isOpen()) {
        check(reopened.hasWaveformDetailByPath(audioPath.u8string()),
              "WPK2-only detail row reports present after DB reopen", failures);
        check(reopened.countFilesNeedingDetailCache() == 0,
              "WPK2-only detail row is not counted as missing after DB reopen", failures);
        check(reopened.getWaveformDetailRebuildTasks(10, 0, true).empty(),
              "WPK2-only detail row is not returned by rebuild cursor after DB reopen", failures);
        reopened.close();
    }

    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testMalformedWpk2ChannelMetadataReentersRebuild() {
    int failures = 0;
    const fs::path root = makeTempRoot("wpk2_channel_mismatch");
    const fs::path audioPath = root / "wpk2_channel_mismatch.wav";
    const fs::path dbPath = root / "wpk2_channel_mismatch.db";
    writeSilentStereoWav(audioPath, 48000, 48000);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "WPK2 channel-mismatch fixture scanned", failures);
    const AudioRecord rec = db.getFileByPath(audioPath.u8string());
    check(rec.id > 0, "WPK2 channel-mismatch fixture row has file id", failures);

    const int blobChannels = 2;
    const int buckets = 2000;
    std::vector<float> peaks((size_t)blobChannels * (size_t)buckets, 0.25f);
    std::vector<float> mins(peaks.size(), -0.25f);
    std::vector<std::uint8_t> blob;
    check(WaveformExtractor::EncodePeakEnvelopeInt16(peaks, mins, blobChannels, buckets, blob),
          "WPK2 channel-mismatch fixture detail blob encodes", failures);
    check(insertWpk2WaveformDetailRow(db.db(), rec.id, blob, 1),
          "WPK2 channel-mismatch row inserted with mismatched DB metadata", failures);

    check(db.countFilesNeedingDetailCache() == 1,
          "malformed WPK2 channel metadata is counted as missing detail", failures);
    check(!db.getFilesNeedingDetailCache(10).empty(),
          "malformed WPK2 channel metadata returns to fill-missing query", failures);
    check(!db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "malformed WPK2 channel metadata returns to rebuild cursor", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWpk2DetailWriterDefaultsOnAndCanBeDisabled() {
    int failures = 0;
    setWpk2DetailWriterForTest(nullptr);

    const fs::path root = makeTempRoot("wpk2_detail_writer");
    const fs::path audioPath = root / "wpk2_detail_writer.wav";
    const fs::path dbPath = root / "wpk2_detail_writer.db";
    writeSilentStereoWav(audioPath, 48000, 48000);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        setWpk2DetailWriterForTest(nullptr);
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "WPK2 writer fixture scanned", failures);

    const int channels = 2;
    const int buckets = 2000;
    std::vector<float> peaks((size_t)channels * (size_t)buckets, 0.0f);
    std::vector<float> mins(peaks.size(), 0.0f);
    for (int frame = 0; frame < buckets; ++frame) {
        peaks[(size_t)frame * 2] = 0.25f;
        peaks[(size_t)frame * 2 + 1] = 0.50f;
        mins[(size_t)frame * 2] = -0.20f;
        mins[(size_t)frame * 2 + 1] = -0.45f;
    }

    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, channels),
          "WPK2 writer default-on detail save succeeds", failures);
    check(querySingleInt(db.db(), "SELECT length(waveform_detail) FROM waveforms_db.waveforms LIMIT 1", 0) == 16008,
          "SEMANTIC: WPK2 writer defaults to compact detail blob for new cache rows", failures);
    check(querySingleInt(db.db(), "SELECT waveform_min_detail IS NULL FROM waveforms_db.waveforms LIMIT 1", 0) == 1,
          "WPK2 writer default-on stores min envelope inside waveform_detail", failures);

    const auto storedPeaks = db.getWaveformDetailByPath(audioPath.u8string());
    const auto storedMins = db.getWaveformMinDetailByPath(audioPath.u8string());
    check(storedPeaks.size() == peaks.size(), "WPK2 writer default-on remains readable as max detail", failures);
    check(storedMins.size() == mins.size(), "WPK2 writer default-on remains readable as min detail", failures);
    if (storedPeaks.size() == peaks.size() && storedMins.size() == mins.size()) {
        check(approxEqual(storedPeaks[0], peaks[0]), "WPK2 writer default-on max left channel stays close", failures);
        check(approxEqual(storedPeaks[1], peaks[1]), "WPK2 writer default-on max right channel stays close", failures);
        check(approxEqual(storedMins[0], mins[0]), "WPK2 writer default-on min left channel stays close", failures);
        check(approxEqual(storedMins[1], mins[1]), "WPK2 writer default-on min right channel stays close", failures);
    }
    check(db.countFilesNeedingDetailCache() == 0,
          "WPK2 writer default-on does not re-enter fill-missing queue", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "WPK2 writer default-on does not re-enter rebuild cursor", failures);

    setWpk2DetailWriterForTest("0");
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, channels),
          "WPK2 writer opt-out legacy detail save succeeds", failures);
    setWpk2DetailWriterForTest(nullptr);
    check(querySingleInt(db.db(), "SELECT length(waveform_detail) FROM waveforms_db.waveforms LIMIT 1", 0) == (int)(peaks.size() * sizeof(float)),
          "WPK2 writer opt-out stores legacy float detail", failures);
    check(querySingleInt(db.db(), "SELECT waveform_min_detail IS NOT NULL FROM waveforms_db.waveforms LIMIT 1", 0) == 1,
          "WPK2 writer opt-out keeps legacy min detail sidecar", failures);

    db.close();
    setWpk2DetailWriterForTest(nullptr);
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testIncompleteDetailCacheStillRebuildsWithoutRms() {
    int failures = 0;
    setWpk2DetailWriterForTest("0");
    const fs::path root = makeTempRoot("detail_incomplete_no_rms");
    const fs::path audioPath = root / "detail_incomplete_no_rms.wav";
    const fs::path dbPath = root / "detail_incomplete_no_rms.db";
    writeSilentMonoWav(audioPath, 8000, 128);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        setWpk2DetailWriterForTest(nullptr);
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "incomplete no-RMS fixture scanned", failures);

    std::vector<float> peaks(128, 0.45f);
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, {}, 1),
          "fixture detail without min cache saved", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "missing waveform_min_detail does not make fill-missing rebuild run", failures);

    std::vector<float> mins(peaks.size(), -0.45f);
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, 1),
          "fixture complete detail cache saved before channel corruption", failures);
    const std::string waveformsPath = db.getWaveformsDbPathPublic(dbPath.u8string());
    check(execSqlite(waveformsPath, "UPDATE waveforms SET detail_num_channels = 0"),
          "fixture channel metadata corrupted to zero", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "missing detail_num_channels does not make fill-missing rebuild run", failures);

    db.close();
    setWpk2DetailWriterForTest(nullptr);
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testMiniWaveformDerivesFromDetailWhenMiniCacheMissing() {
    int failures = 0;
    const fs::path root = makeTempRoot("mini_from_detail");
    const fs::path audioPath = root / "mini_from_detail.wav";
    const fs::path dbPath = root / "mini_from_detail.db";
    writeSilentMonoWav(audioPath, 8000, 512);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    auto& diag = DiagnosticsLogger::instance();
    diag.setEnabled(true);
    diag.setMaxEntries(512);
    diag.clear();

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "mini-from-detail fixture scanned", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "mini-from-detail fixture starts without mini cache", failures);

    std::vector<float> peaks(AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS, 0.0f);
    std::vector<float> mins(peaks.size(), 0.0f);
    for (size_t i = 0; i < peaks.size(); ++i) {
        const float v = (i % 31 == 0) ? 0.8f : 0.2f;
        peaks[i] = v;
        mins[i] = -v;
    }
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, mins, 1),
          "mini-from-detail fixture stores complete detail cache", failures);

    Database::MiniWaveformBundle bundle;
    check(db.getMiniWaveformBundleByPath(audioPath.u8string(), bundle),
          "missing mini cache derives mini waveform from detail cache", failures);
    check(bundle.peaks.size() == (size_t)AppState::WAVEFORM_MINI_PEAKS,
          "detail-derived mini has default mini peak count", failures);
    check(bundle.rms.size() == bundle.peaks.size(),
          "detail-derived mini has display RMS fallback", failures);
    check(bundle.miniNumChannels == 1,
          "detail-derived mini preserves mono channel count", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "detail-derived mini does not persist a new mini BLOB by default", failures);

    waitDiagDrain();
    const std::string miniDiag = diag.getRecentJsonLines(32);
    check(miniDiag.find("\"category\":\"MiniWave\"") != std::string::npos,
          "detail-derived mini emits MiniWave diagnostics", failures);
    check(miniDiag.find("DetailDerived") != std::string::npos,
          "detail-derived mini diagnostics record DetailDerived path", failures);
    diag.setEnabled(false);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testMiniWaveformDerivesFromMaxDetailWhenMinMissing() {
    int failures = 0;
    const fs::path root = makeTempRoot("mini_from_max_detail_only");
    const fs::path audioPath = root / "mini_from_max_detail_only.wav";
    const fs::path dbPath = root / "mini_from_max_detail_only.db";
    writeSilentMonoWav(audioPath, 8000, 512);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "max-only detail fixture scanned", failures);

    std::vector<float> peaks(AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS, 0.1f);
    peaks[17] = 0.85f;
    check(db.saveWaveformDetailByPath(audioPath.u8string(), peaks, {}, 1),
          "max-only detail cache saved", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "max-only detail cache is enough for fill-missing waveform rebuild", failures);

    Database::MiniWaveformBundle bundle;
    check(db.getMiniWaveformBundleByPath(audioPath.u8string(), bundle),
          "missing mini cache derives display mini from max detail even when min detail is absent", failures);
    check(bundle.peaks.size() == (size_t)AppState::WAVEFORM_MINI_PEAKS,
          "max-only detail-derived mini has default mini peak count", failures);
    bool sawPeak = false;
    for (float peak : bundle.peaks) {
        if (peak > 0.8f) {
            sawPeak = true;
            break;
        }
    }
    check(sawPeak, "max-only detail-derived mini preserves positive peak", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testLongWavMiniPreservesNonCenterTransient() {
    int failures = 0;
    const fs::path root = makeTempRoot("mini_long_wav_transient");
    const fs::path audioPath = root / "mini_long_wav_transient.wav";
    const int sampleRate = 8000;
    const int frameCount = sampleRate * 32;
    const int targetPeaks = AppState::WAVEFORM_MINI_PEAKS;
    const int segmentFrames = frameCount / targetPeaks;
    const int impulseFrame = segmentFrames * 10 + 10;
    writeMonoImpulseWav(audioPath, sampleRate, frameCount, impulseFrame);

    WaveformExtractResult mini;
    check(WaveformExtractor::ExtractMini(audioPath.u8string(), targetPeaks, mini, false),
          "long wav mini extraction succeeds", failures);
    check(mini.peaks.size() == (size_t)targetPeaks,
          "long wav mini extraction returns requested peak count", failures);
    bool sawImpulse = false;
    for (float peak : mini.peaks) {
        if (peak > 0.5f) {
            sawImpulse = true;
            break;
        }
    }
    check(sawImpulse, "long wav mini preserves transient outside bucket center window", failures);

    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformRebuildTaskCursorAndBatchSave() {
    int failures = 0;
    const fs::path root = makeTempRoot("rebuild_cursor");
    const fs::path dbPath = root / "rebuild_cursor.db";
    const fs::path a = root / "a.wav";
    const fs::path b = root / "b.wav";
    const fs::path c = root / "c.wav";
    writeSilentMonoWav(a);
    writeSilentMonoWav(b);
    writeSilentMonoWav(c);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 3, "fixture files scanned before rebuild cursor checks", failures);

    const auto firstPage = db.getWaveformDetailRebuildTasks(2, 0, true);
    check(firstPage.size() == 2, "first rebuild page returns requested missing rows", failures);
    check(firstPage.size() == 2 && firstPage[0].fileId < firstPage[1].fileId,
          "first rebuild page is ordered by ascending file id", failures);

    std::vector<Database::WaveformDetailBatchEntry> batch;
    for (const auto& task : firstPage) {
        Database::WaveformDetailBatchEntry entry;
        entry.fileId = task.fileId;
        entry.waveform.assign(128, 0.1f);
        entry.minWaveform.assign(entry.waveform.size(), -0.1f);
        entry.rms.assign(entry.waveform.size(), 0.05f);
        entry.detailChannels = 1;
        batch.push_back(std::move(entry));
    }
    check(db.saveWaveformDetailBatch(batch), "batch waveform detail save succeeds", failures);

    const auto secondPage = db.getWaveformDetailRebuildTasks(
        2,
        firstPage.empty() ? 0 : firstPage.back().fileId,
        true);
    check(secondPage.size() == 1, "cursor advances to remaining missing row without repeats", failures);
    check(secondPage.size() == 1 &&
              std::all_of(firstPage.begin(), firstPage.end(), [&](const Database::WaveformRebuildTask& task) {
                  return task.fileId != secondPage.front().fileId;
              }),
          "second rebuild page does not repeat claimed rows", failures);

    std::vector<Database::WaveformDetailBatchEntry> finalBatch;
    for (const auto& task : secondPage) {
        Database::WaveformDetailBatchEntry entry;
        entry.fileId = task.fileId;
        entry.waveform.assign(128, 0.2f);
        entry.minWaveform.assign(entry.waveform.size(), -0.2f);
        entry.rms.assign(entry.waveform.size(), 0.08f);
        entry.detailChannels = 1;
        finalBatch.push_back(std::move(entry));
    }
    check(db.saveWaveformDetailBatch(finalBatch), "final waveform detail batch save succeeds", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, true).empty(),
          "incremental rebuild queue is empty after all detail blobs are written", failures);
    check(db.getWaveformDetailRebuildTasks(10, 0, false).size() == 3,
          "full rebuild task query streams all files regardless of existing detail", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testIncrementalWaveformRebuildPersistsPendingDetail() {
    int failures = 0;
    const fs::path root = makeTempRoot("incremental_rebuild");
    const fs::path audioPath = root / "incremental_rebuild.wav";
    const fs::path dbPath = root / "incremental_rebuild.db";
    writeSilentMonoWav(audioPath, 44100, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "scan inserts one file before detail rebuild batch", failures);
    check(db.countFilesNeedingDetailCache() == 1, "lightweight scan leaves one pending detail waveform task", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(), "detail waveform is absent before rebuild batch", failures);

    const auto tasks = db.getWaveformDetailRebuildTasks(8, 0, true);
    check(tasks.size() == 1, "missing detail query returns the scanned file", failures);

    std::vector<Database::WaveformDetailBatchEntry> batch;
    for (const auto& task : tasks) {
        WaveformExtractResult detail;
        const bool extracted = WaveformExtractor::ExtractDetail(
            task.filePath,
            AppState::WAVEFORM_DEFAULT_DETAIL_PEAKS,
            true,
            detail);
        check(extracted && !detail.peaks.empty(), "detail waveform extraction succeeds for rebuild task", failures);
        if (extracted && !detail.peaks.empty()) {
            Database::WaveformDetailBatchEntry entry;
            entry.fileId = task.fileId;
            entry.waveform = std::move(detail.peaks);
            entry.minWaveform = std::move(detail.minPeaks);
            entry.rms = std::move(detail.rms);
            entry.detailChannels = detail.channels;
            batch.push_back(std::move(entry));
        }
    }

    check(db.saveWaveformDetailBatch(batch), "detail waveform rebuild batch persists successfully", failures);
    check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(), "detail waveform exists after rebuild batch", failures);
    check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(), "min detail waveform exists after rebuild batch", failures);
    check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == 1, "detail waveform channels exist after rebuild batch", failures);
    check(waveformSidecarRmsBytes(db, dbPath) == 0,
          "detail rebuild batch leaves rms_data NULL for default waveform cache", failures);
    check(db.countFilesNeedingDetailCache() == 0, "no pending detail waveform tasks remain after rebuild batch", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformRebuildCountsMissingMiniAndDetailOnce() {
    int failures = 0;
    const fs::path root = makeTempRoot("rebuild_union_count");
    const fs::path audioPath = root / "rebuild_union_count.wav";
    const fs::path dbPath = root / "rebuild_union_count.db";
    writeSilentMonoWav(audioPath, 44100, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "scan inserts one file before union rebuild count", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "fixture is missing mini waveform cache", failures);
    check(db.countFilesNeedingDetailCache() == 1,
          "fixture is missing detail waveform cache", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 1,
          "incremental rebuild counts file missing mini+detail once", failures);

    const std::vector<float> detail(4096, 0.2f);
    const std::vector<float> minDetail(detail.size(), -0.2f);
    check(db.saveWaveformDetailByPath(audioPath.u8string(), detail, minDetail, 1),
          "fixture detail cache save succeeds for union count", failures);
    check(db.countFilesNeedingDetailCache() == 0,
          "fixture no longer needs detail cache after detail save", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "fixture still needs mini cache after detail-only save", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 1,
          "incremental rebuild still counts mini-only missing file once", failures);

    const std::vector<float> mini(128, 0.2f);
    check(db.saveWaveformByPath(audioPath.u8string(), mini, -200.0f, 1),
          "fixture mini cache save succeeds for union count", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 0,
          "incremental rebuild count is zero after mini and detail caches exist", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFillMissingWaveformSkipsFailedMiniDebt() {
    int failures = 0;
    const fs::path root = makeTempRoot("fill_missing_skips_failed_mini");
    const fs::path audioPath = root / "fill_missing_skips_failed_mini.wav";
    const fs::path dbPath = root / "fill_missing_skips_failed_mini.db";
    writeSilentMonoWav(audioPath, 44100, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    check(db.setWaveformCacheMode(WaveformCachePolicy::Mode::MiniOnly),
          "failed-mini fixture uses mini-only fill-missing mode", failures);
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "failed-mini fixture scanned", failures);

    const auto rows = db.searchFiles(SearchFilter{}, 4, 0);
    check(rows.size() == 1, "failed-mini fixture row can be queried", failures);
    if (rows.empty()) {
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(),
                                            "failed",
                                            "mini_extract_failed",
                                            1,
                                            cacheKey),
          "BDD: Given mini waveform extraction has already failed permanently", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "BDD: Given the failed row still has no mini waveform blob", failures);

    check(db.countFilesNeedingWaveformCache() == 0,
          "BDD: Then fill-missing mini count excludes failed debt instead of looping forever", failures);
    check(db.getFilesNeedingWaveformCache(10).empty(),
          "BDD: Then fill-missing mini queue excludes failed debt instead of requeueing it", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 0,
          "BDD: Then mini-only any-cache debt also excludes failed debt", failures);

    check(db.clearWaveformCache(),
          "BDD: When user chooses full rebuild/clear cache, failed debt can be retried deliberately", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "BDD: Then full rebuild clear returns the row to retryable missing-mini debt", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformRebuildIgnoresLegacyMainMiniWhenSidecarMissing() {
    int failures = 0;
    const fs::path root = makeTempRoot("rebuild_legacy_main_mini");
    const fs::path audioPath = root / "rebuild_legacy_main_mini.wav";
    const fs::path dbPath = root / "rebuild_legacy_main_mini.db";
    writeSilentMonoWav(audioPath, 44100, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    check(db.setWaveformCacheMode(WaveformCachePolicy::Mode::MiniOnly),
          "legacy-main-mini fixture uses Standard mini-only policy", failures);
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "legacy-main-mini fixture scanned", failures);
    check(writeLegacyMainWaveformBlobForTest(dbPath),
          "legacy-main-mini fixture writes old main-table mini blob", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "legacy-main-mini fixture sidecar mini remains missing", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "fill-missing mini counts sidecar-missing file even if legacy main mini exists", failures);
    const auto ids = db.getFilesNeedingWaveformCache(10);
    check(ids.size() == 1,
          "fill-missing mini queues sidecar-missing file even if legacy main mini exists", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 1,
          "standard policy any-waveform debt follows sidecar mini debt", failures);

    check(db.saveWaveformByPath(audioPath.u8string(), std::vector<float>(128, 0.2f), -200.0f, 1),
          "legacy-main-mini fixture sidecar mini save succeeds", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 0,
          "standard policy any-waveform debt clears after sidecar mini exists", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformRebuildExactTotalsIgnoreFolderIndexCache() {
    int failures = 0;
    const fs::path root = makeTempRoot("rebuild_exact_totals");
    const fs::path shortPath = root / "short.wav";
    const fs::path longPath = root / "long.wav";
    const fs::path dbPath = root / "rebuild_exact_totals.db";
    writeSilentMonoWav(shortPath, 44100, 4096);
    writeSilentMonoWav(longPath, 44100, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 2, "exact total fixture scans two files", failures);
    auto execRaw = [&](const char* sql) {
        return sqlite3_exec(db.db(), sql, nullptr, nullptr, nullptr) == SQLITE_OK;
    };
    check(execRaw("UPDATE audio_files SET duration = 360.0 WHERE file_name = 'long.wav'"),
          "exact total fixture marks one long file", failures);
    check(execRaw("DELETE FROM folder_index"),
          "exact total fixture clears folder index", failures);
    check(execRaw("INSERT INTO folder_index (folder_path, file_count, last_updated) VALUES ('stale', 1, 0)"),
          "exact total fixture creates stale folder index", failures);

    check(db.countAllFilesForWaveformRebuild() == 2,
          "full waveform rebuild total uses exact audio_files count", failures);
    check(db.countFilesEligibleForPersistentDetailCache() == 1,
          "full waveform rebuild detail total excludes >5 minute files", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformCacheVersionMigrationKeepsRmsData() {
    int failures = 0;
    setWpk2DetailWriterForTest("0");
    const fs::path root = makeTempRoot("migration_keeps_rms");
    const fs::path audioPath = root / "migration_keeps_rms.wav";
    const fs::path dbPath = root / "migration_keeps_rms.db";
    writeSilentMonoWav(audioPath);

    {
        Database db;
        if (!db.open(dbPath.u8string())) {
            std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
            setWpk2DetailWriterForTest(nullptr);
            fs::remove_all(root);
            return 1;
        }
        ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
        check(stats.added == 1, "migration fixture scanned", failures);
        const std::vector<float> detail(128, 0.25f);
        const std::vector<float> minDetail(128, -0.25f);
        check(db.saveWaveformDetailByPath(audioPath.u8string(), detail, minDetail, 1),
              "migration fixture detail cache saved", failures);
        check(db.saveRmsDataByPath(audioPath.u8string(), {0.1f, 0.2f, 0.3f, 0.4f}),
              "migration fixture rms cache saved", failures);
        check(waveformSidecarRmsBytes(db, dbPath) == 16, "rms exists before forced version migration", failures);
        check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(),
              "detail waveform exists before forced version migration", failures);
        check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(),
              "min detail waveform exists before forced version migration", failures);
        check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == 1,
              "detail channel metadata exists before forced version migration", failures);
        check(db.countFilesNeedingDetailCache() == 0,
              "fixture detail cache is complete before forced version migration", failures);
        db.close();
    }
    setWpk2DetailWriterForTest(nullptr);

    const std::string sidecar = Database().getWaveformsDbPathPublic(dbPath.u8string());
    check(execSqlite(sidecar,
                     "INSERT INTO meta(key, value) VALUES('cache_version', '6') "
                     "ON CONFLICT(key) DO UPDATE SET value = excluded.value;"),
          "forced waveform cache version downgrade succeeds", failures);

    {
        Database db;
        check(db.open(dbPath.u8string()), "reopen triggers waveform cache migration", failures);
        check(waveformSidecarRmsBytes(db, dbPath) == 16,
              "v6 to current detail migration preserves rms_data", failures);
        check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
              "v6 to current detail migration removes stale detail waveform", failures);
        check(db.getWaveformMinDetailByPath(audioPath.u8string()).empty(),
              "v6 to current detail migration removes stale min detail waveform", failures);
        check(db.getWaveformDetailChannelsByPath(audioPath.u8string()) == 0,
              "v6 to current detail migration clears detail channel metadata", failures);
        check(db.countFilesNeedingDetailCache() == 1,
              "v6 to current detail migration makes file eligible for automatic detail rebuild", failures);
        check(querySingleInt(sidecar,
                             "SELECT CAST(value AS INTEGER) FROM meta WHERE key = 'cache_version'",
                             0) == 8,
              "v6 to current detail migration persists waveform cache version", failures);
        db.close();
    }

    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveMissingDeletesWaveformRows() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_missing");
    const fs::path audioPath = root / "remove_missing.wav";
    const fs::path dbPath = root / "remove_missing.db";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "fixture file scanned before removeMissing checks", failures);
    check(db.saveWaveformByPath(audioPath.u8string(), {0.2f, 0.4f, 0.1f, 0.3f}, -20.0f, 1),
          "save mini waveform succeeds before removeMissing", failures);
    check(db.saveWaveformDetailByPath(audioPath.u8string(),
                                      {0.6f, 0.1f, 0.7f, 0.2f},
                                      {-0.6f, -0.1f, -0.7f, -0.2f}),
          "save detail waveform succeeds before removeMissing", failures);
    const std::string coverKey = "E|remove_missing_orphan_cover";
    const std::vector<std::uint8_t> coverThumb(64, 0x7f);
    check(db.assignEmbeddedCoverByPaths({audioPath.u8string()}, coverKey, 1),
          "assign embedded cover key before removeMissing", failures);
    db.upsertCoverRegistry(coverKey, audioPath.u8string(), true, coverKey);
    check(db.saveCoverThumb(coverKey, coverThumb, "image/jpeg"),
          "save cover thumbnail before removeMissing", failures);
    check(db.countCoverRegistryEntries() == 1,
          "cover registry row exists before removeMissing", failures);
    check(db.hasCoverThumb(coverKey),
          "cover thumbnail exists before removeMissing", failures);
    check(db.getGlobalCoverWallEntries().size() == 1,
          "cover wall sees fixture cover before removeMissing", failures);

    std::error_code ec;
    fs::remove(audioPath, ec);
    check(!fs::exists(audioPath), "fixture file deleted from disk", failures);

    stats = db.scanDirectoryEx(root.u8string(), true, false, true, nullptr, nullptr, 1, false);
    check(stats.removed == 1, "removeMissing scan reports one removed row", failures);

    SearchFilter filter;
    check(db.searchFilesCount(filter) == 0, "audio row removed from database", failures);

    WaveformCacheState cacheState;
    check(!db.getWaveformCacheStateByPath(audioPath.u8string(), cacheState),
          "waveform cache row removed together with audio row", failures);
    check(db.countCoverRegistryEntries() == 0,
          "orphan cover registry row removed together with audio row", failures);
    check(!db.hasCoverThumb(coverKey),
          "orphan cover thumbnail removed together with audio row", failures);
    check(db.getGlobalCoverWallEntries().empty(),
          "cover wall has no stale covers after removeMissing", failures);

    db.close();
    removeDbArtifacts(dbPath);
    fs::remove_all(root, ec);
    return failures;
}

static int testCancelledDriveRootScanKeepsCommittedRowsAndFolderTree() {
    int failures = 0;
    const fs::path root = makeTempRoot("cancelled_drive_root_keep_committed");
    const fs::path dbPath = root / "cancelled_drive_root_keep_committed.db";
    const fs::path scanRoot = root / "drive_root";
    const fs::path committedFolder = scanRoot / "committed_folder";
    fs::create_directories(committedFolder);

    const int inputFileCount = 12;
    for (int fileIndex = 0; fileIndex < inputFileCount; ++fileIndex) {
        writeSilentMonoWav(
            committedFolder / ("stall_cancel_keep_" + std::to_string(fileIndex) + ".wav"),
            8000,
            12000);
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 19);

    std::atomic<bool> cancelFlag{false};
    std::atomic<HarkenSearch::ScanStopDisposition> stopDisposition{
        HarkenSearch::ScanStopDisposition::CancelKeepCommitted};
    const auto progressCallback = [&cancelFlag](int,
                                                int,
                                                const std::string&,
                                                bool dataCommitted) {
        if (dataCommitted) cancelFlag.store(true, std::memory_order_release);
    };
    const ScanStats stats = db.scanDirectoryEx(scanRoot.u8string(),
                                               true,
                                               false,
                                               false,
                                               progressCallback,
                                               &cancelFlag,
                                               1,
                                               false,
                                               true,
                                               &queue,
                                               dbPath.u8string(),
                                               19,
                                               0,
                                               &stopDisposition);

    const int committedCount = querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1);
    check(cancelFlag.load(std::memory_order_acquire),
          "drive-root scan cancels immediately after a committed batch",
          failures);
    check(stats.cancelled && !stats.paused,
          "keep-committed drive-root cancellation remains cancelled rather than paused",
          failures);
    check(committedCount > 0 && committedCount < inputFileCount,
          "drive-root cancellation keeps only the committed subset",
          failures);
    check(stats.added == committedCount,
          "drive-root cancellation reports committed rows instead of rolling their counts back",
          failures);

    check(db.rebuildFolderIndex(),
          "drive-root cancellation rebuilds the folder index from committed rows",
          failures);
    const FolderInfo tree = db.getFolderHierarchyFromIndex();
    const std::string expectedFolderPath =
        HarkenSearch::CanonicalFolderPath(committedFolder.u8string());
    std::function<bool(const FolderInfo&)> containsFolder;
    containsFolder = [&](const FolderInfo& folder) {
        if (folder.path == expectedFolderPath) return true;
        return std::any_of(folder.subfolders.begin(), folder.subfolders.end(), containsFolder);
    };
    check(containsFolder(tree),
          "drive-root cancellation leaves the committed folder browseable in the indexed tree",
          failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRolledBackDriveRootScanKeepsLibraryRootInFolderTree() {
    int failures = 0;
    const fs::path root = makeTempRoot("rolled_back_drive_root_tree");
    const fs::path dbPath = root / "rolled_back_drive_root_tree.db";
    const fs::path scanRoot = root / "drive_root";
    const fs::path audioFolder = scanRoot / "audio_folder";
    fs::create_directories(audioFolder);

    const int inputFileCount = 12;
    for (int fileIndex = 0; fileIndex < inputFileCount; ++fileIndex) {
        writeSilentMonoWav(
            audioFolder / ("rollback_cancel_" + std::to_string(fileIndex) + ".wav"),
            8000,
            12000);
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 23);

    // Mirrors the shipping drop path: the dropped root is registered before
    // the rollback journal opens, then the import is cancelled with
    // CancelRollback, which discards every imported row but not the root.
    db.mergeLibraryRoots({scanRoot.u8string()});
    db.beginScanRollbackSession();

    std::atomic<bool> cancelFlag{false};
    std::atomic<HarkenSearch::ScanStopDisposition> stopDisposition{
        HarkenSearch::ScanStopDisposition::CancelRollback};
    const auto progressCallback = [&cancelFlag](int,
                                                int,
                                                const std::string&,
                                                bool dataCommitted) {
        if (dataCommitted) cancelFlag.store(true, std::memory_order_release);
    };
    const ScanStats stats = db.scanDirectoryEx(scanRoot.u8string(),
                                               true,
                                               false,
                                               false,
                                               progressCallback,
                                               &cancelFlag,
                                               1,
                                               false,
                                               true,
                                               &queue,
                                               dbPath.u8string(),
                                               23,
                                               0,
                                               &stopDisposition);

    check(stats.cancelled && !stats.paused,
          "rollback cancellation of a drive-root import reports cancelled",
          failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 0,
          "rollback cancellation discards every imported row",
          failures);
    const auto roots = db.getLibraryRoots();
    check(roots.size() == 1,
          "rollback cancellation keeps the registered library root",
          failures);

    const std::string expectedRootPath =
        HarkenSearch::CanonicalFolderPath(scanRoot.u8string());
    std::function<bool(const FolderInfo&)> containsRoot;
    containsRoot = [&](const FolderInfo& folder) {
        if (HarkenSearch::CanonicalFolderPath(folder.path) == expectedRootPath) return true;
        return std::any_of(folder.subfolders.begin(), folder.subfolders.end(), containsRoot);
    };

    const FolderInfo fullTree = db.getFolderHierarchy();
    check(containsRoot(fullTree),
          "rollback cancellation keeps the registered root in the folder tree",
          failures);

    check(db.rebuildFolderIndex(),
          "rollback cancellation rebuilds the empty folder index",
          failures);
    const FolderInfo indexedTree = db.getFolderHierarchyFromIndex();
    check(containsRoot(indexedTree),
          "rollback cancellation keeps the registered root in the indexed tree",
          failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testLibraryRootBrowsesIndexedFolders() {
    int failures = 0;
    const fs::path root = makeTempRoot("drive_root_library_root");
    const fs::path dbPath = root / "drive_root_library_root.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        std::error_code ec;
        fs::remove_all(root, ec);
        return 1;
    }

#ifdef _WIN32
    // Rows exactly as a drive-root scan stores them while the drive root is the
    // registered library root (mergeLibraryRoots keeps the trailing separator).
    check(execSqlite(db.db(),
          "INSERT INTO audio_files(file_path, file_name, folder_path) VALUES "
          "('Z:\\pack-01\\a.wav','a.wav','z:\\pack-01');"),
          "drive-root fixture row inserts", failures);
    check(execSqlite(db.db(),
          "INSERT INTO audio_files(file_path, file_name, folder_path) VALUES "
          "('Z:\\pack-01\\sub\\b.wav','b.wav','z:\\pack-01\\sub');"),
          "drive-root nested fixture row inserts", failures);
    db.mergeLibraryRoots({"Z:\\"});
    const std::string expectedFolderPath = HarkenSearch::CanonicalFolderPath("z:\\pack-01");
#else
    const auto libraryRoot = root / "Library";
    const auto folder = libraryRoot / "Pack-01";
    fs::create_directories(folder / "Sub");
    writeSilentMonoWav(folder / "a.wav");
    writeSilentMonoWav(folder / "Sub" / "b.wav");
    db.mergeLibraryRoots({libraryRoot.u8string() + "/"});
    check(db.scanDirectoryEx(libraryRoot.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 2,
          "native library root scans files in both folder levels", failures);
    const std::string expectedFolderPath = HarkenSearch::CanonicalFolderPath(folder.u8string());
#endif
    const auto roots = db.getLibraryRoots();
    check(roots.size() == 1, "fixture registers one library root", failures);

    check(db.rebuildFolderIndex(), "library root rebuilds folder index", failures);
    const FolderInfo tree = db.getFolderHierarchyFromIndex();
    std::function<bool(const FolderInfo&)> containsFolder;
    containsFolder = [&](const FolderInfo& folder) {
        if (folder.path == expectedFolderPath) return true;
        return std::any_of(folder.subfolders.begin(), folder.subfolders.end(), containsFolder);
    };
    check(containsFolder(tree),
          "library root keeps indexed folders browseable in the tree",
          failures);
    check(db.pruneEntriesOutsideLibraryRoots() == 0,
          "library prune keeps rows below the registered root",
          failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 2,
          "library prune leaves both rows in place",
          failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCoverWallIgnoresStaleOrphanRegistryRows() {
    int failures = 0;
    const fs::path root = makeTempRoot("orphan_cover_wall");
    const fs::path dbPath = root / "orphan_cover_wall.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const std::string coverKey = "E|stale_orphan_cover";
    db.upsertCoverRegistry(coverKey, "C:/missing.wav", true, coverKey);
    check(db.countCoverRegistryEntries() == 1,
          "fixture stale cover registry row exists without audio rows", failures);
    check(db.getGlobalCoverWallEntries().empty(),
          "cover wall ignores stale registry entries without live audio rows", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static std::string readRemovalFixtureBytes(const fs::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

static bool hasRegisteredRemovalRoot(const Database& db, const fs::path& path) {
    const auto key = HarkenSearch::CanonicalFolderPath(path.u8string());
    const auto roots = db.getLibraryRoots();
    return std::any_of(roots.begin(), roots.end(), [&](const auto& root) {
        return HarkenSearch::CanonicalFolderPath(root) == key;
    });
}

static bool hasRemovalTreeFolder(const FolderInfo& tree, const std::string& key) {
    return tree.path == key || std::any_of(tree.subfolders.begin(), tree.subfolders.end(), [&](const auto& child) {
        return hasRemovalTreeFolder(child, key);
    });
}

static int testRemoveRegisteredFolderSubtreePreservesOtherRoots(bool useWorker = false) {
    int failures = 0;
    const auto root = makeTempRoot("remove_registered_root");
    const auto target = root / "Outsourcer";
    const auto nearby = root / "Outsourcer Database";
    const auto nested = target / "AnotherRoot";
    fs::create_directories(target / "Child");
    fs::create_directories(nearby);
    fs::create_directories(nested);
    const auto targetFile = target / "Remove.wav";
    const auto childFile = target / "Child" / "RemoveChild.wav";
    const auto nearbyFile = nearby / "Keep.wav";
    const auto nestedFile = nested / "KeepNested.wav";
    for (const auto& path : {targetFile, childFile, nearbyFile, nestedFile}) {
        writeSilentMonoWav(path);
    }
    const auto source = readRemovalFixtureBytes(targetFile);
    const auto childSource = readRemovalFixtureBytes(childFile);
    check(!source.empty() && !childSource.empty(), "registered-root fixture has real WAV bytes", failures);

    Database db;
    Database otherDb;
    if (!db.open((root / "active.db").u8string()) || !otherDb.open((root / "other.db").u8string())) {
        std::cerr << "FAIL: fixture databases did not open\n";
        return 1;
    }
    db.mergeLibraryRoots({target.u8string(), nearby.u8string(), nested.u8string()});
    otherDb.mergeLibraryRoots({target.u8string()});
    check(db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 4,
          "registered-root fixture indexed four WAVs", failures);
    check(otherDb.scanDirectoryEx(target.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 3,
          "other library indexed the same physical files independently", failures);
    check(otherDb.saveWaveformByPath(targetFile.u8string(), {0.4f}, -20.0f, 1),
          "other library has its own waveform", failures);
    check(db.saveWaveformByPath(targetFile.u8string(), {0.2f}, -22.0f, 1) &&
          db.saveWaveformByPath(nestedFile.u8string(), {0.3f}, -24.0f, 1),
          "target and nested root have independent waveform rows", failures);
    const auto targetId = db.getFileByPath(targetFile.u8string()).id;
    const auto nestedId = db.getFileByPath(nestedFile.u8string()).id;
    const auto playlist = db.createPlaylist("Keep other roots");
    check(db.addToPlaylist(playlist, targetId) && db.addToPlaylist(playlist, nestedId),
          "playlist refers to the target and nested-root files", failures);
    const std::string targetKey = HarkenSearch::CanonicalFolderPath(target.u8string());
#ifdef _WIN32
    const std::string equivalentPath = "\\\\?\\" + targetKey + "\\";
#else
    const std::string equivalentPath = targetKey + "/";
#endif
    const auto revision = db.dataRevision();
    const auto removed = useWorker ? db.removeFolderSubtreeFromLibraryOnWorker(equivalentPath)
                                   : db.removeFolderSubtreeFromLibrary(equivalentPath);
    check(removed.status == FolderSubtreeRemovalStatus::Removed && removed.removedFiles == 2 &&
          removed.removedPaths.size() == 2 && removed.error.empty() && db.dataRevision() > revision,
          "equivalent path removes the target without touching a nested independent root", failures);
    check(!hasRegisteredRemovalRoot(db, target) && hasRegisteredRemovalRoot(db, nearby) &&
          hasRegisteredRemovalRoot(db, nested) && db.getLibraryRoots().size() == 2,
          "exact registration is removed but other roots stay registered", failures);
    check(!db.fileExists(targetFile.u8string()) && !db.fileExists(childFile.u8string()) &&
          db.fileExists(nearbyFile.u8string()) && db.fileExists(nestedFile.u8string()),
          "target rows are gone and nested and same-prefix neighbors are retained", failures);
    check(db.getWaveformByPath(targetFile.u8string()).empty() &&
          !db.getWaveformByPath(nestedFile.u8string()).empty() && db.getPlaylistFileCount(playlist) == 1,
          "target cache and playlist reference clear without removing the nested file references", failures);
    check(hasRegisteredRemovalRoot(otherDb, target) && otherDb.fileExists(targetFile.u8string()) &&
          !otherDb.getWaveformByPath(targetFile.u8string()).empty(),
          "other library retains its roots, indexed files and cache", failures);
    check(readRemovalFixtureBytes(targetFile) == source && readRemovalFixtureBytes(childFile) == childSource,
          "registered removal leaves source WAV bytes unchanged", failures);
    check(db.removeFolderSubtreeFromDb(target.u8string()) == 0 && db.getLastError().empty() &&
          db.fileExists(nestedFile.u8string()),
          "repeating removal does not remove an independent nested root", failures);

    db.close();
    otherDb.close();
    return failures;
}

static int testRemoveLastEmptyRegisteredFolderRoot() {
    int failures = 0;
    const auto root = makeTempRoot("remove_last_empty_root");
    const auto emptyRoot = root / "EmptyRoot";
    fs::create_directories(emptyRoot);
    const auto dbPath = root / "empty.db";
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        return 1;
    }
    db.mergeLibraryRoots({emptyRoot.u8string()});
    const auto key = HarkenSearch::CanonicalFolderPath(emptyRoot.u8string());
    check(db.getFileCount() == 0 && hasRemovalTreeFolder(db.getFolderHierarchyFromIndex(), key),
          "empty registered root is initially visible", failures);
    const auto removed = db.removeFolderSubtreeFromLibrary(emptyRoot.u8string());
    check(removed.status == FolderSubtreeRemovalStatus::Removed && removed.removedFiles == 0 &&
          removed.unregisteredRoot && removed.error.empty() && db.getLibraryRoots().empty(),
          "remove unregisters the last root even with zero indexed files", failures);
    check(!hasRemovalTreeFolder(db.getFolderHierarchyFromIndex(), key) &&
          !hasRemovalTreeFolder(db.getFolderHierarchy(), key), "both tree paths omit the unregistered empty root", failures);
    check(execSqlite(db.db(), "INSERT INTO waveforms_db.waveforms(file_id, status) VALUES(99999991, 'done')"),
          "repeat fixture has an unrelated orphan waveform", failures);
    const auto repeated = db.removeFolderSubtreeFromLibrary(emptyRoot.u8string());
    check(repeated.status == FolderSubtreeRemovalStatus::NoMatch && repeated.removedFiles == 0 &&
          !repeated.unregisteredRoot && repeated.error.empty() &&
          querySingleInt(db.db(), "SELECT count(*) FROM waveforms_db.waveforms WHERE file_id=99999991") == 1,
          "no match leaves even unrelated stale cache data unmodified", failures);
    db.close();
    check(db.open(dbPath.u8string()) && db.getLibraryRoots().empty() &&
          !hasRemovalTreeFolder(db.getFolderHierarchyFromIndex(), key),
          "reopen does not restore the last unregistered root", failures);
    db.close();
    return failures;
}

static int testRemoveRegisteredFolderRollbackOnRootWriteFailure() {
    int failures = 0;
    const auto root = makeTempRoot("remove_registered_root_rollback");
    const auto target = root / "Target";
    fs::create_directories(target);
    const auto file = target / "Keep.wav";
    writeSilentMonoWav(file);
    const auto original = readRemovalFixtureBytes(file);
    Database db;
    if (!db.open((root / "rollback.db").u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        return 1;
    }
    db.mergeLibraryRoots({target.u8string()});
    check(db.scanDirectoryEx(target.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 1,
          "rollback fixture indexed target WAV", failures);
    check(db.rebuildFolderIndex(), "rollback fixture stores a folder index row", failures);
    const auto fileId = db.getFileByPath(file.u8string()).id;
    const auto playlist = db.createPlaylist("Rollback fixture");
    check(db.saveWaveformByPath(file.u8string(), {0.4f}, -18.0f, 1) &&
          db.addToPlaylist(playlist, fileId) && db.addTagToFile(fileId, "rollback") &&
          db.markBackfillPending(fileId, static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)),
          "rollback fixture stores waveform, playlist, tag and backfill references", failures);
    check(execSqlite(db.db(),
                     "CREATE TRIGGER fail_root_update BEFORE UPDATE ON app_meta "
                     "WHEN old.key='library_roots_v1' "
                     "BEGIN SELECT RAISE(ABORT, 'injected root update failure'); END;"),
          "rollback fixture installs a root-registration write failure", failures);
    const auto result = db.removeFolderSubtreeFromLibrary(target.u8string());
    check(result.status == FolderSubtreeRemovalStatus::Failed && result.removedFiles == 0 &&
          !result.unregisteredRoot &&
          result.error.find("injected root update failure") != std::string::npos &&
          db.getLastError() == result.error,
          "root-registration write failure keeps the database error and reports no removal", failures);
    check(hasRegisteredRemovalRoot(db, target) && db.fileExists(file.u8string()) &&
          querySingleInt(db.db(), "SELECT count(*) FROM folder_index") == 1,
          "registration, audio file and folder index survive the failed transaction", failures);
    check(!db.getWaveformByPath(file.u8string()).empty() && db.getPlaylistFileCount(playlist) == 1 &&
          querySingleInt(db.db(), "SELECT count(*) FROM file_tags") == 1 && db.countBackfillPending() == 1,
          "failed transaction preserves waveform, playlist, tag and backfill on disk", failures);
    check(!original.empty() && readRemovalFixtureBytes(file) == original,
          "failed transaction leaves WAV bytes unchanged", failures);
    const auto workerResult = db.removeFolderSubtreeFromLibraryOnWorker(target.u8string());
    check(workerResult.status == FolderSubtreeRemovalStatus::Failed &&
          workerResult.error.find("injected root update failure") != std::string::npos &&
          hasRegisteredRemovalRoot(db, target) && db.fileExists(file.u8string()) &&
          !db.getWaveformByPath(file.u8string()).empty() && db.getPlaylistFileCount(playlist) == 1 &&
          readRemovalFixtureBytes(file) == original,
          "background connection reports transaction failure and leaves primary rows and caches intact", failures);
    check(execSqlite(db.db(),
                     "DROP TRIGGER fail_root_update; "
                     "CREATE TRIGGER fail_folder_index_clear BEFORE DELETE ON folder_index "
                     "WHEN (SELECT value FROM app_meta WHERE key='library_roots_v1')='' "
                     "BEGIN SELECT RAISE(ABORT, 'injected failure after unregister'); END;"),
          "rollback fixture installs an error after the root was already cleared", failures);
    const auto lateFailure = db.removeFolderSubtreeFromLibrary(target.u8string());
    check(lateFailure.status == FolderSubtreeRemovalStatus::Failed && lateFailure.removedFiles == 0 &&
          !lateFailure.unregisteredRoot &&
          lateFailure.error.find("injected failure after unregister") != std::string::npos,
          "failure after root write is not reported as success", failures);
    check(hasRegisteredRemovalRoot(db, target) && db.fileExists(file.u8string()) &&
          querySingleInt(db.db(), "SELECT count(*) FROM folder_index") == 1 &&
          !db.getWaveformByPath(file.u8string()).empty() && db.getPlaylistFileCount(playlist) == 1 &&
          querySingleInt(db.db(), "SELECT count(*) FROM file_tags") == 1 && db.countBackfillPending() == 1 &&
          readRemovalFixtureBytes(file) == original,
          "late failure restores the registration, index and all references without changing the WAV", failures);
    check(execSqlite(db.db(),
                     "DROP TRIGGER fail_folder_index_clear; "
                     "UPDATE audio_files SET embedded_cover_key='E|remove-root-fixture'; "
                     "CREATE TRIGGER fail_backfill_cleanup BEFORE DELETE ON backfill_pending "
                     "BEGIN SELECT RAISE(ABORT, 'injected backfill cleanup failure'); END;"),
          "rollback fixture installs an error on an existing backfill table", failures);
    db.upsertCoverRegistry("E|remove-root-fixture", file.u8string(), true, "E|remove-root-fixture");
    check(db.saveCoverThumb("E|remove-root-fixture", std::vector<uint8_t>(64, 0x42), "image/png"),
          "rollback fixture stores an attached cover thumbnail", failures);
    const auto backfillFailure = db.removeFolderSubtreeFromLibrary(target.u8string());
    check(backfillFailure.status == FolderSubtreeRemovalStatus::Failed &&
          backfillFailure.error.find("injected backfill cleanup failure") != std::string::npos &&
          hasRegisteredRemovalRoot(db, target) && db.fileExists(file.u8string()) && db.countBackfillPending() == 1,
          "existing backfill table errors roll back instead of using the missing-table compatibility path", failures);
    check(execSqlite(db.db(),
                     "DROP TRIGGER fail_backfill_cleanup; "
                     "CREATE TRIGGER blobs_db.fail_cover_prune BEFORE DELETE ON cover_thumbs "
                     "BEGIN SELECT RAISE(ABORT, 'injected cover cleanup failure'); END;"),
          "rollback fixture installs a failure in the cover sidecar", failures);
    const auto coverFailure = db.removeFolderSubtreeFromLibrary(target.u8string());
    check(coverFailure.status == FolderSubtreeRemovalStatus::Failed &&
          coverFailure.error.find("injected cover cleanup failure") != std::string::npos &&
          hasRegisteredRemovalRoot(db, target) && db.fileExists(file.u8string()) &&
          querySingleInt(db.db(), "SELECT count(*) FROM cover_cache_registry WHERE cover_key='E|remove-root-fixture'") == 1 &&
          querySingleInt(db.db(), "SELECT count(*) FROM blobs_db.cover_thumbs WHERE cover_key='E|remove-root-fixture'") == 1 &&
          db.getPlaylistFileCount(playlist) == 1 && readRemovalFixtureBytes(file) == original,
          "cover-sidecar failure restores the main library, associated cache and reference changes", failures);
    db.close();
    return failures;
}

static int testRemoveFolderRootRegistrations() {
    std::cout << "-- testRemoveRegisteredFolderSubtreePreservesOtherRoots\n";
    int failures = testRemoveRegisteredFolderSubtreePreservesOtherRoots();
    std::cout << "-- testRemoveRegisteredFolderSubtreePreservesOtherRoots (worker connection)\n";
    failures += testRemoveRegisteredFolderSubtreePreservesOtherRoots(true);
    std::cout << "-- testRemoveLastEmptyRegisteredFolderRoot\n";
    failures += testRemoveLastEmptyRegisteredFolderRoot();
    std::cout << "-- testRemoveRegisteredFolderRollbackOnRootWriteFailure\n";
    return failures + testRemoveRegisteredFolderRollbackOnRootWriteFailure();
}

static int testRemoveFolderSubtreeFromDbKeepsDiskFilesByDefault() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_db_only");
    const fs::path target = root / "Target";
    const fs::path child = target / "Child";
    const fs::path sibling = root / "TargetSibling";
    const fs::path dbPath = root / "remove_folder_db_only.db";
    fs::create_directories(child);
    fs::create_directories(sibling);
    const fs::path targetFile = target / "a.wav";
    const fs::path childFile = child / "b.wav";
    const fs::path siblingFile = sibling / "c.wav";
    writeSilentMonoWav(targetFile);
    writeSilentMonoWav(childFile);
    writeSilentMonoWav(siblingFile);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    db.mergeLibraryRoots({root.u8string()});
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 3, "folder removal fixture scanned", failures);
    check(db.getFileCount() == 3, "folder removal fixture starts with three counted rows", failures);

    const AudioRecord targetRec = db.getFileByPath(targetFile.u8string());
    const AudioRecord childRec = db.getFileByPath(childFile.u8string());
    const int64_t playlistId = db.createPlaylist("remove-folder-fixture");
    check(targetRec.id > 0 && childRec.id > 0 && playlistId > 0,
          "folder removal fixture ids are valid", failures);
    check(db.addToPlaylist(playlistId, targetRec.id), "target file added to playlist fixture", failures);
    check(db.addToPlaylist(playlistId, childRec.id), "child file added to playlist fixture", failures);
    check(db.markBackfillPending(targetRec.id, static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)),
          "target pending waveform fixture inserted", failures);
    check(db.markBackfillPending(childRec.id, static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)),
          "child pending cover fixture inserted", failures);
    check(db.saveWaveformByPath(targetFile.u8string(), {0.1f, 0.2f, 0.3f}, -18.0f, 1),
          "target waveform fixture inserted", failures);
    check(db.saveWaveformDetailByPath(childFile.u8string(), {0.1f, 0.2f}, {0.1f}, 1),
          "child detail waveform fixture inserted", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO waveforms_db.waveforms(file_id, status) "
                     "VALUES(987654321, 'done')"),
          "stale orphan waveform fixture inserted", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO waveforms_db.external_waveforms(file_path, file_size, file_mtime) "
                     "VALUES('C:/stale-folder-cache.wav', 1, 1)"),
          "stale external waveform fixture inserted", failures);
    check(db.getPlaylistFileCount(playlistId) == 2,
          "playlist fixture starts with two file refs", failures);
    check(db.countBackfillPending() == 2,
          "backfill fixture starts with two pending rows", failures);

    const std::string targetCanon = HarkenSearch::CanonicalFolderPath(target.u8string());
    check(db.getFolderFileCount(targetCanon) == 2, "target subtree starts with two db rows", failures);
    const int removed = db.removeFolderSubtreeFromDb(target.u8string(), false);
    check(removed == 2, "db-only folder subtree removal reports two rows", failures);
    check(hasRegisteredRemovalRoot(db, root), "removing an ordinary subdirectory preserves its registered ancestor", failures);
    check(db.getFileCount() == 1, "db-only folder subtree removal invalidates total file count immediately", failures);
    check(!db.fileExists(targetFile.u8string()), "target root file db row removed", failures);
    check(!db.fileExists(childFile.u8string()), "target child file db row removed", failures);
    check(db.fileExists(siblingFile.u8string()), "same-prefix sibling folder db row is preserved", failures);
    check(fs::exists(targetFile), "db-only removal keeps target disk file", failures);
    check(fs::exists(childFile), "db-only removal keeps child disk file", failures);
    check(fs::exists(siblingFile), "db-only removal keeps sibling disk file", failures);
    check(db.getPlaylistFileCount(playlistId) == 0,
          "folder subtree removal clears playlist refs for removed files", failures);
    check(db.countBackfillPending() == 0,
          "folder subtree removal clears durable backfill rows for removed files", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM waveforms_db.waveforms w "
                         "LEFT JOIN main.audio_files af ON af.id = w.file_id "
                         "WHERE af.id IS NULL",
                         -1) == 0,
          "folder subtree removal prunes orphan waveform sidecar rows", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM waveforms_db.external_waveforms ew "
                         "LEFT JOIN main.audio_files af ON af.file_path = ew.file_path "
                         "WHERE af.id IS NULL",
                         -1) == 0,
          "folder subtree removal prunes orphan external waveform rows", failures);

    check(!db.saveWaveformDetailByPath(targetFile.u8string(),
                                       {0.9f, 0.8f, 0.7f, 0.6f},
                                       {-0.9f, -0.8f, -0.7f, -0.6f},
                                       1),
          "late precompute detail cannot external-cache a library-managed path after db-only removal", failures);
    check(countExternalWaveformRowsByPath(db.db(), targetFile.u8string()) == 0,
          "late precompute detail leaves no external cache row for managed target", failures);

    const std::vector<float> staleDetail = {0.9f, 0.8f, 0.7f, 0.6f};
    const std::vector<float> staleMinDetail = {-0.9f, -0.8f, -0.7f, -0.6f};
    check(insertExternalWaveformDetailRow(db.db(), targetFile, staleDetail, staleMinDetail, 1),
          "fixture can emulate a stale external detail row left by an older build", failures);
    check(countExternalWaveformRowsByPath(db.db(), targetFile.u8string()) == 1,
          "fixture stale external detail row exists for managed target", failures);
    check(db.getWaveformDetailByPath(targetFile.u8string()).empty(),
          "library-managed path ignores stale external detail while db row is absent", failures);
    check(db.getWaveformMinDetailByPath(targetFile.u8string()).empty(),
          "library-managed path ignores stale external min-detail while db row is absent", failures);
    check(db.getWaveformDetailChannelsByPath(targetFile.u8string()) == 0,
          "library-managed path ignores stale external channel count while db row is absent", failures);
    check(!db.hasWaveformDetailByPath(targetFile.u8string()),
          "library-managed path reports no detail while only stale external cache exists", failures);

    const ScanStats rescanStats = db.scanDirectoryEx(target.u8string(), true, false, false,
                                                     nullptr, nullptr, 1, false);
    check(rescanStats.added == 2,
          "rescanning unchanged disk files re-adds target subtree rows", failures);
    check(db.fileExists(targetFile.u8string()),
          "rescanned target root file db row exists", failures);
    check(db.fileExists(childFile.u8string()),
          "rescanned target child file db row exists", failures);
    check(db.getWaveformDetailByPath(targetFile.u8string()).empty(),
          "rescanned db row ignores stale external detail waveform", failures);
    check(db.getWaveformMinDetailByPath(targetFile.u8string()).empty(),
          "rescanned db row ignores stale external min-detail waveform", failures);
    check(db.getWaveformDetailChannelsByPath(targetFile.u8string()) == 0,
          "rescanned db row ignores stale external detail channel count", failures);
    check(!db.hasWaveformDetailByPath(targetFile.u8string()),
          "rescanned db row is still missing library-owned detail cache", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

#ifdef _WIN32
static int testRemoveDriveRootSubtreeCleansHiddenIndexedRows() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_drive_root_subtree");
    const fs::path dbPath = root / "remove_drive_root_subtree.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord visible;
    visible.filePath = "H:\\Sound effect\\Visible\\visible.wav";
    visible.fileName = "visible.wav";
    visible.extension = ".wav";
    visible.format = "WAV";
    visible.fileSize = 10;
    visible.sampleRate = 48000;
    visible.channels = 1;
    visible.totalFrames = 48000;
    visible.durationSeconds = 1.0f;
    visible.embeddedCoverKey = "E|visible_cover";
    check(db.addFile(visible), "drive-root fixture inserts visible row", failures);

    AudioRecord hidden;
    hidden.filePath = "\\\\?\\H:\\Sound effect\\Hidden\\hidden.wav";
    hidden.fileName = "hidden.wav";
    hidden.extension = ".wav";
    hidden.format = "WAV";
    hidden.fileSize = 20;
    hidden.sampleRate = 48000;
    hidden.channels = 1;
    hidden.totalFrames = 96000;
    hidden.durationSeconds = 2.0f;
    hidden.folderCoverKey = "F|hidden_cover";
    check(db.addFile(hidden), "drive-root fixture inserts long-prefix hidden row", failures);

    AudioRecord sibling;
    sibling.filePath = "I:\\Sound effect\\Sibling\\sibling.wav";
    sibling.fileName = "sibling.wav";
    sibling.extension = ".wav";
    sibling.format = "WAV";
    sibling.fileSize = 30;
    sibling.sampleRate = 48000;
    sibling.channels = 1;
    sibling.totalFrames = 144000;
    sibling.durationSeconds = 3.0f;
    check(db.addFile(sibling), "drive-root fixture inserts other-drive sibling row", failures);

    const AudioRecord visibleRec = db.getFileByPath(visible.filePath);
    const AudioRecord hiddenRec = db.getFileByPath(hidden.filePath);
    check(visibleRec.id > 0 && hiddenRec.id > 0, "drive-root fixture ids are valid", failures);
    check(db.saveWaveformByPath(visible.filePath, {0.1f, 0.2f}, -18.0f, 1),
          "drive-root fixture visible waveform inserted", failures);
    check(db.saveWaveformDetailByPath(hidden.filePath, {0.3f, 0.4f}, {-0.3f, -0.4f}, 1),
          "drive-root fixture hidden detail inserted", failures);
    db.upsertCoverRegistry("E|visible_cover", visible.filePath, true, "E|visible_cover");
    db.upsertCoverRegistry("F|hidden_cover", hidden.filePath, false, "F|hidden_cover");
    check(db.saveCoverThumb("E|visible_cover", std::vector<uint8_t>(32, 0x11), "image/png"),
          "drive-root fixture visible cover thumb inserted", failures);
    check(db.saveCoverThumb("F|hidden_cover", std::vector<uint8_t>(32, 0x22), "image/png"),
          "drive-root fixture hidden cover thumb inserted", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_index(folder_path, file_count, last_updated) "
                     "VALUES('h:\\sound effect\\visible', 1, 1)"),
          "drive-root fixture can emulate a stale partial folder_index", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_cover_facet_scope_state(scope_path, scope_depth, row_count, updated_at) "
                     "VALUES('h:', 1, 2, 1)"),
          "drive-root fixture stale folder cover scope inserted", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_cover_facet_index(scope_path, scope_depth, cover_key, rep_path, is_embedded, hit_count, updated_at) "
                     "VALUES('h:', 1, 'E|visible_cover', 'H:\\Sound effect\\Visible\\visible.wav', 1, 1, 1)"),
          "drive-root fixture stale cover facet inserted", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_path_facet_index(scope_path, scope_depth, folder_path, hit_count, updated_at) "
                     "VALUES('h:', 1, 'h:\\sound effect\\hidden', 1, 1)"),
          "drive-root fixture stale path facet inserted", failures);

    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 3,
          "drive-root fixture starts with three rows", failures);
    check(querySingleInt(db.db(),
                         "SELECT COALESCE(SUM(file_count), 0) FROM folder_index",
                         -1) == 1,
          "drive-root fixture starts with intentionally stale folder_index", failures);

    const int removed = db.removeFolderSubtreeFromDb("H:", false);
    check(removed == 2, "drive-root subtree removal reports both H rows", failures);
    check(!db.fileExists(visible.filePath), "drive-root removal deletes normal H row", failures);
    check(!db.fileExists(hidden.filePath), "drive-root removal deletes long-prefix H row", failures);
    check(db.fileExists(sibling.filePath), "drive-root removal preserves other-drive row", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM audio_files WHERE folder_path = 'h:' OR (folder_path >= 'h:\\' AND folder_path < 'h:\\' || char(255))",
                         -1) == 0,
          "drive-root removal leaves no H audio rows", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM waveforms_db.waveforms w "
                         "LEFT JOIN main.audio_files af ON af.id = w.file_id "
                         "WHERE af.id IS NULL",
                         -1) == 0,
          "drive-root removal prunes waveform rows for removed files", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM cover_cache_registry",
                         -1) == 0,
          "drive-root removal prunes cover registry rows for removed files", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM blobs_db.cover_thumbs",
                         -1) == 0,
          "drive-root removal prunes cover thumb blobs for removed files", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM folder_cover_facet_index WHERE scope_path = 'h:'",
                         -1) == 0,
          "drive-root removal invalidates stale cover facet scope", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM folder_path_facet_index WHERE scope_path = 'h:'",
                         -1) == 0,
          "drive-root removal invalidates stale path facet scope", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM folder_cover_facet_scope_state WHERE scope_path = 'h:'",
                         -1) == 0,
          "drive-root removal invalidates stale cover facet scope state", failures);
    check(querySingleInt(db.db(),
                         "SELECT COALESCE(SUM(file_count), 0) FROM folder_index",
                         -1) == 1,
          "drive-root removal rebuilds folder_index to surviving sibling only", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

#endif

static int testPilotFolderHierarchyKeepsNestedRootsTogether() {
    int failures = 0;
    const fs::path root = makeTempRoot("pilot_nested_roots");
    const fs::path dbPath = root / "pilot_nested_roots.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
#ifdef _WIN32
    const auto parentFolder = fs::u8path("H:\\Collection");
    const auto independentFolder = fs::u8path("D:\\Other");
#else
    const auto parentFolder = root / "Collection";
    const auto independentFolder = root / "Other";
#endif
    const auto nestedFolder = parentFolder / "8082";
    db.mergeLibraryRoots({parentFolder.u8string(), nestedFolder.u8string(), independentFolder.u8string()});

    AudioRecord nested;
    nested.filePath = (nestedFolder / "inside.wav").u8string();
    nested.fileName = "inside.wav";
    nested.extension = ".wav";
    nested.format = "WAV";
    nested.fileSize = 10;
    nested.sampleRate = 48000;
    nested.channels = 1;
    nested.totalFrames = 48000;
    nested.durationSeconds = 1.0f;
    check(db.addFile(nested), "nested-root fixture inserts a child audio row", failures);

    AudioRecord independent = nested;
    independent.filePath = (independentFolder / "outside.wav").u8string();
    independent.fileName = "outside.wav";
    check(db.addFile(independent), "nested-root fixture inserts an independent audio row", failures);
    check(db.rebuildFolderIndex(), "nested-root fixture builds the folder index", failures);

    const auto parentKey = HarkenSearch::CanonicalFolderPath(parentFolder.u8string());
    const auto independentKey = HarkenSearch::CanonicalFolderPath(independentFolder.u8string());
    const auto nestedKey = HarkenSearch::CanonicalFolderPath(nestedFolder.u8string());
    auto checkTree = [&](const FolderInfo& tree, const char* source) {
        const auto parent = std::find_if(tree.subfolders.begin(), tree.subfolders.end(),
            [&](const FolderInfo& folder) { return folder.path == parentKey; });
        const auto other = std::find_if(tree.subfolders.begin(), tree.subfolders.end(),
            [&](const FolderInfo& folder) { return folder.path == independentKey; });
        check(tree.subfolders.size() == 2 && parent != tree.subfolders.end() &&
                  other != tree.subfolders.end(), source, failures);
        if (parent == tree.subfolders.end()) return;
        check(parent->subfolders.size() == 1 &&
                  parent->subfolders[0].path == nestedKey &&
                  parent->subfolders[0].fileCount == 1,
              "nested root is one selectable child with its original count", failures);
    };
    checkTree(db.getFolderHierarchy(aura::folder_tree::PathMode::Pilot),
              "full pilot tree has one parent and one independent top-level root");
    checkTree(db.getFolderHierarchyFromIndex(aura::folder_tree::PathMode::Pilot),
              "indexed pilot tree has one parent and one independent top-level root");

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFolderHierarchyFromIndexRepairsStaleIndex() {
    int failures = 0;
    const fs::path root = makeTempRoot("folder_index_repair");
    const fs::path dbPath = root / "folder_index_repair.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord a;
#ifdef _WIN32
    a.filePath = "H:\\Sound effect\\A\\a.wav";
#else
    a.filePath = (root / "Sound effect" / "A" / "a.wav").u8string();
#endif
    a.fileName = "a.wav";
    a.extension = ".wav";
    a.format = "WAV";
    a.fileSize = 10;
    a.sampleRate = 48000;
    a.channels = 1;
    a.totalFrames = 48000;
    a.durationSeconds = 1.0f;
    check(db.addFile(a), "folder-index repair fixture inserts first row", failures);

    AudioRecord b = a;
#ifdef _WIN32
    b.filePath = "H:\\Sound effect\\B\\b.wav";
#else
    b.filePath = (root / "Sound effect" / "B" / "b.wav").u8string();
#endif
    b.fileName = "b.wav";
    check(db.addFile(b), "folder-index repair fixture inserts second row", failures);

    check(db.rebuildFolderIndex(), "folder-index repair fixture builds baseline index", failures);
    check(execSqlite(db.db(),
                     "DELETE FROM folder_index WHERE folder_path = "
                     "(SELECT folder_path FROM audio_files WHERE file_name = 'b.wav')"),
          "folder-index repair fixture can corrupt one folder_index row", failures);
    check(querySingleInt(db.db(),
                         "SELECT COALESCE(SUM(file_count), 0) FROM folder_index",
                         -1) == 1,
          "folder-index repair fixture starts with stale index sum", failures);

    const FolderInfo tree = db.getFolderHierarchyFromIndex();
    check(!tree.subfolders.empty(), "folder-index repair returns a tree", failures);
    check(querySingleInt(db.db(),
                         "SELECT COALESCE(SUM(file_count), 0) FROM folder_index",
                         -1) == 2,
          "folder-index repair rebuilds stale index before returning tree", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testReadOnlyFolderHierarchyFromIndexFallsBackWhenStale() {
    int failures = 0;
    const fs::path root = makeTempRoot("readonly_stale_folder_index");
    const fs::path dbPath = root / "readonly_stale_folder_index.db";
    const fs::path libraryRoot = root / "Cinematic Hits";
    const fs::path indexedFolder = libraryRoot / "Heavy Hits";
    const fs::path missingFolder = libraryRoot / "Metal Hits";
    fs::create_directories(indexedFolder);
    fs::create_directories(missingFolder);
    writeSilentMonoWav(indexedFolder / "indexed.wav");
    writeSilentMonoWav(missingFolder / "missing.wav");

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    db.mergeLibraryRoots({libraryRoot.u8string()});
    check(db.scanDirectoryEx(libraryRoot.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 2,
          "read-only folder-index fixture imports two WAVs", failures);
    check(db.rebuildFolderIndex() &&
          querySingleInt(db.db(), "SELECT COUNT(*) FROM folder_index", -1) == 2,
          "read-only folder-index fixture starts with both indexed folders", failures);
    check(execSqlite(db.db(), "DELETE FROM folder_index WHERE folder_path = "
                             "(SELECT folder_path FROM audio_files WHERE file_name = 'missing.wav')") &&
          sqlite3_changes(db.db()) == 1,
          "read-only folder-index fixture deletes exactly one index row", failures);
    db.close();

    if (!db.openReadOnly(dbPath.u8string())) {
        std::cerr << "FAIL: open read-only db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(sqlite3_db_readonly(db.db(), "main") == 1,
          "stale folder index is read over a read-only connection", failures);
    const std::string rootKey = HarkenSearch::CanonicalFolderPath(libraryRoot.u8string());
    const std::string indexedKey = HarkenSearch::CanonicalFolderPath(indexedFolder.u8string());
    const std::string missingKey = HarkenSearch::CanonicalFolderPath(missingFolder.u8string());
    const FolderInfo tree = db.getFolderHierarchyFromIndex(aura::folder_tree::PathMode::Pilot);
    const auto library = std::find_if(tree.subfolders.begin(), tree.subfolders.end(),
        [&](const FolderInfo& folder) { return folder.path == rootKey; });
    if (check(library != tree.subfolders.end(), "registered library root is visible", failures)) {
        const auto children = std::count_if(library->subfolders.begin(), library->subfolders.end(),
            [&](const FolderInfo& folder) {
                return folder.fileCount == 1 && (folder.path == indexedKey || folder.path == missingKey);
            });
        if (!check(children == 2, "stale read-only tree includes both imported folders", failures)) {
            std::cerr << "  Found " << children << " of 2 imported folders under the visible library root\n";
        }
    }
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM folder_index", -1) == 1,
          "read-only fallback leaves the stale index unchanged", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testReadOnlyFolderHierarchyFromIndexFallsBackWhenUnavailable() {
    int failures = 0;
    const fs::path root = makeTempRoot("readonly_unavailable_folder_index");
    const fs::path dbPath = root / "readonly_unavailable_folder_index.db";
    const fs::path libraryRoot = root / "Cinematic Hits";
    const fs::path childFolder = libraryRoot / "Metal Hit";
    fs::create_directories(childFolder);
    writeSilentMonoWav(childFolder / "metal.wav");

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    db.mergeLibraryRoots({libraryRoot.u8string()});
    check(db.scanDirectoryEx(libraryRoot.u8string(), true, false, false, nullptr, nullptr, 1, false).added == 1,
          "missing folder-index fixture imports one WAV", failures);
    check(execSqlite(db.db(), "DROP TABLE folder_index"),
          "missing folder-index fixture drops the index table", failures);
    db.close();

    if (!db.openReadOnly(dbPath.u8string())) {
        std::cerr << "FAIL: open read-only db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(sqlite3_db_readonly(db.db(), "main") == 1,
          "missing folder index is read over a read-only connection", failures);
    const std::string rootKey = HarkenSearch::CanonicalFolderPath(libraryRoot.u8string());
    const std::string childKey = HarkenSearch::CanonicalFolderPath(childFolder.u8string());
    const FolderInfo tree = db.getFolderHierarchyFromIndex(aura::folder_tree::PathMode::Pilot);
    const auto library = std::find_if(tree.subfolders.begin(), tree.subfolders.end(),
        [&](const FolderInfo& folder) { return folder.path == rootKey; });
    if (check(library != tree.subfolders.end(), "registered library root is visible", failures)) {
        const auto child = std::find_if(library->subfolders.begin(), library->subfolders.end(),
            [&](const FolderInfo& folder) { return folder.path == childKey && folder.fileCount == 1; });
        check(child != library->subfolders.end(),
              "missing folder index falls back to the imported subfolder", failures);
    }
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM sqlite_master "
                                  "WHERE type = 'table' AND name = 'folder_index'", -1) == 0,
          "read-only fallback leaves the index table absent", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testMultiFolderScanProgressAggregatesLocalCallbacks() {
    int failures = 0;

    HarkenSearch::MultiFolderScanProgressAggregator progress(2);
    auto firstStart = progress.beginFolder(0);
    if (firstStart.current != 0 || firstStart.total != 1) {
        std::cerr << "FAIL: first folder starts at 0/1 while local total is unknown"
                  << " (got " << firstStart.current << "/" << firstStart.total << ")\n";
        ++failures;
    }

    auto firstMid = progress.updateCurrentFolder(397, 500);
    if (firstMid.current != 397 || firstMid.total != 500) {
        std::cerr << "FAIL: first folder progress should mirror local progress"
                  << " (got " << firstMid.current << "/" << firstMid.total << ")\n";
        ++failures;
    }

    progress.finishFolder(0, 500);
    auto secondStart = progress.beginFolder(1);
    if (secondStart.current != 500 || secondStart.total != 501) {
        std::cerr << "FAIL: second folder start must not reset global progress to zero\n";
        ++failures;
    }

    auto secondMid = progress.updateCurrentFolder(20, 200);
    if (secondMid.current != 520 || secondMid.total != 700) {
        std::cerr << "FAIL: second folder local progress should be offset by completed folders\n";
        ++failures;
    }

    auto complete = progress.complete(700);
    if (complete.current != 700 || complete.total != 700) {
        std::cerr << "FAIL: aggregate completion should report combined total\n";
        ++failures;
    }

    return failures;
}

#ifdef _WIN32
static int testRemoveFolderSubtreeMatchesLegacyCaseFolderPaths() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_legacy_case");
    const fs::path dbPath = root / "remove_folder_legacy_case.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    auto& diag = DiagnosticsLogger::instance();
    diag.setEnabled(true);
    diag.setMaxEntries(512);
    diag.clear();

    AudioRecord target;
    target.filePath = "H:\\Sound effect\\MixedCase\\BoomLibrary\\hit.wav";
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "legacy-case fixture inserts target row", failures);

    AudioRecord child = target;
    child.filePath = "H:\\Sound effect\\MixedCase\\BoomLibrary\\Child\\child.wav";
    child.fileName = "child.wav";
    child.fileSize = 20;
    child.totalFrames = 96000;
    check(db.addFile(child), "legacy-case fixture inserts child row", failures);

    AudioRecord sibling = target;
    sibling.filePath = "H:\\Sound effect\\MixedCase\\BoomLibrarySibling\\keep.wav";
    sibling.fileName = "keep.wav";
    sibling.fileSize = 30;
    sibling.totalFrames = 144000;
    check(db.addFile(sibling), "legacy-case fixture inserts sibling row", failures);

    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\MixedCase\\BoomLibrary' "
                     "WHERE file_name = 'hit.wav'"),
          "legacy-case fixture rewrites target folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\MixedCase\\BoomLibrary\\Child' "
                     "WHERE file_name = 'child.wav'"),
          "legacy-case fixture rewrites child folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\MixedCase\\BoomLibrarySibling' "
                     "WHERE file_name = 'keep.wav'"),
          "legacy-case fixture rewrites sibling folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_index(folder_path, file_count, last_updated) "
                     "VALUES('H:\\Sound effect\\MixedCase\\BoomLibrary', 2, 1)"),
          "legacy-case fixture inserts stale display-case folder index", failures);

    const int removed = db.removeFolderSubtreeFromDb("h:\\Sound effect\\MixedCase\\BoomLibrary", false);
    check(removed == 2, "legacy-case subtree removal reports target and child rows", failures);
    check(!db.fileExists(target.filePath), "legacy-case removal deletes target row", failures);
    check(!db.fileExists(child.filePath), "legacy-case removal deletes child row", failures);
    check(db.fileExists(sibling.filePath), "legacy-case removal preserves same-prefix sibling", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM folder_index WHERE folder_path LIKE 'H:\\Sound effect\\MixedCase\\BoomLibrary%'",
                         -1) == 1,
          "legacy-case removal rebuilds folder index with only sibling remaining", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveFolderAncestorSubtreeMatchesLegacyCaseDescendants() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_legacy_case_ancestor");
    const fs::path dbPath = root / "remove_folder_legacy_case_ancestor.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord first;
    first.filePath = "H:\\Sound effect\\MixedCase\\BoomLibrary\\hit.wav";
    first.fileName = "hit.wav";
    first.extension = ".wav";
    first.format = "WAV";
    first.fileSize = 10;
    first.sampleRate = 48000;
    first.channels = 1;
    first.totalFrames = 48000;
    first.durationSeconds = 1.0f;
    check(db.addFile(first), "legacy-ancestor fixture inserts first descendant row", failures);

    AudioRecord second = first;
    second.filePath = "H:\\Sound effect\\MixedCase\\SoundMorph音效合辑\\child.wav";
    second.fileName = "child.wav";
    second.fileSize = 20;
    second.totalFrames = 96000;
    second.durationSeconds = 2.0f;
    check(db.addFile(second), "legacy-ancestor fixture inserts second descendant row", failures);

    AudioRecord sibling = first;
    sibling.filePath = "H:\\Sound effect\\KeepCase\\keep.wav";
    sibling.fileName = "keep.wav";
    sibling.fileSize = 30;
    sibling.totalFrames = 144000;
    sibling.durationSeconds = 3.0f;
    check(db.addFile(sibling), "legacy-ancestor fixture inserts sibling row", failures);

    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\MixedCase\\BoomLibrary' "
                     "WHERE file_name = 'hit.wav'"),
          "legacy-ancestor fixture rewrites first descendant folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\MixedCase\\SoundMorph音效合辑' "
                     "WHERE file_name = 'child.wav'"),
          "legacy-ancestor fixture rewrites second descendant folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "UPDATE audio_files "
                     "SET folder_path = 'H:\\Sound effect\\KeepCase' "
                     "WHERE file_name = 'keep.wav'"),
          "legacy-ancestor fixture rewrites sibling folder_path to display case", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_index(folder_path, file_count, last_updated) "
                     "VALUES('H:\\Sound effect\\MixedCase\\BoomLibrary', 1, 1)"),
          "legacy-ancestor fixture inserts first stale folder index row", failures);
    check(execSqlite(db.db(),
                     "INSERT OR REPLACE INTO folder_index(folder_path, file_count, last_updated) "
                     "VALUES('H:\\Sound effect\\MixedCase\\SoundMorph音效合辑', 1, 1)"),
          "legacy-ancestor fixture inserts second stale folder index row", failures);

    const int removed = db.removeFolderSubtreeFromDb("h:\\sound effect\\mixedcase", false);
    check(removed == 2, "legacy-ancestor subtree removal reports both descendant rows", failures);
    check(!db.fileExists(first.filePath), "legacy-ancestor removal deletes first descendant row", failures);
    check(!db.fileExists(second.filePath), "legacy-ancestor removal deletes second descendant row", failures);
    check(db.fileExists(sibling.filePath), "legacy-ancestor removal preserves sibling branch", failures);
    check(querySingleInt(db.db(),
                         "SELECT COUNT(*) FROM audio_files "
                         "WHERE folder_path LIKE 'H:\\Sound effect\\MixedCase%'",
                         -1) == 0,
          "legacy-ancestor removal leaves no mixed-case subtree rows behind", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

#endif

static int testRemoveFolderSubtreeSkipsMissingLegacyBackfillTable() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_missing_backfill_pending");
    const fs::path dbPath = root / "remove_folder_missing_backfill_pending.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

#ifdef _WIN32
    const auto library = fs::u8path("H:\\Sound effect");
#else
    const auto library = root / "Sound effect";
#endif
    const auto targetBranch = library / fs::u8path("综合");
    AudioRecord target;
    target.filePath = (targetBranch / fs::u8path("SoundMorph音效合辑") / "hit.wav").u8string();
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "missing-backfill fixture inserts target row", failures);

    AudioRecord sibling = target;
    sibling.filePath = (library / "KeepCase" / "keep.wav").u8string();
    sibling.fileName = "keep.wav";
    sibling.fileSize = 20;
    sibling.totalFrames = 96000;
    sibling.durationSeconds = 2.0f;
    check(db.addFile(sibling), "missing-backfill fixture inserts sibling row", failures);

    check(execSqlite(db.db(), "DROP TABLE backfill_pending;"),
          "missing-backfill fixture removes optional legacy backfill_pending table", failures);

    const int removed = db.removeFolderSubtreeFromDb(HarkenSearch::CanonicalFolderPath(targetBranch.u8string()), false);
    check(removed == 1, "missing-backfill subtree removal still reports descendant row", failures);
    check(!db.fileExists(target.filePath), "missing-backfill removal deletes subtree row", failures);
    check(db.fileExists(sibling.filePath), "missing-backfill removal preserves sibling branch", failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files",
                         -1) == 1,
          "missing-backfill removal leaves only the sibling row", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveFolderSubtreeLeavesPackageCompactable() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_compact_package");
    const fs::path dbPath = root / "remove_folder_compact_package.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord target;
#ifdef _WIN32
    target.filePath = "H:\\Sound effect\\综合\\SoundMorph音效合辑\\hit.wav";
    target.folderPath = "H:\\Sound effect\\综合\\SoundMorph音效合辑";
    const std::string removalScope = "h:\\sound effect\\综合";
#else
    const auto scope = root / "Sound effect" / fs::u8path(u8"综合");
    const std::string removalScope = scope.u8string();
    const auto targetFolder = scope / fs::u8path(u8"SoundMorph音效合辑");
    target.folderPath = targetFolder.u8string();
    target.filePath = (targetFolder / "hit.wav").u8string();
#endif
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "compact-remove fixture inserts target row", failures);

    AudioRecord sibling = target;
#ifdef _WIN32
    sibling.filePath = "I:\\Sound effect\\KeepCase\\keep.wav";
    sibling.folderPath = "I:\\Sound effect\\KeepCase";
#else
    const auto siblingFolder = root / "KeepCase";
    sibling.folderPath = siblingFolder.u8string();
    sibling.filePath = (siblingFolder / "keep.wav").u8string();
#endif
    sibling.fileName = "keep.wav";
    sibling.fileSize = 20;
    sibling.totalFrames = 96000;
    sibling.durationSeconds = 2.0f;
    check(db.addFile(sibling), "compact-remove fixture inserts sibling row", failures);

    const std::vector<float> largeMini(4096, 0.10f);
    const std::vector<float> largeDetail(65536, 0.30f);
    const std::vector<float> largeMinDetail(65536, -0.30f);
    check(db.saveWaveformByPath(target.filePath, largeMini, -18.0f, 1),
          "compact-remove fixture target mini inserted", failures);
    check(db.saveWaveformDetailByPath(target.filePath, largeDetail, largeMinDetail, 1),
          "compact-remove fixture target detail inserted", failures);
    check(db.saveWaveformByPath(sibling.filePath, {0.5f, 0.6f}, -18.0f, 1),
          "compact-remove fixture sibling mini inserted", failures);

    std::string compactError;
    check(db.compactCachePackage(compactError),
          "compact-remove fixture compacts before measuring package size", failures);
    const uint64_t packageBytesBeforeRemove = Database::GetDatabasePackageSize(dbPath.u8string());
    check(packageBytesBeforeRemove > 0,
          "compact-remove fixture package has physical size before subtree removal", failures);
    const int freeBefore = querySingleInt(db.db(), "PRAGMA waveforms_db.freelist_count;");

    const int removed = db.removeFolderSubtreeFromDb(removalScope, false);
    check(removed == 1, "compact-remove subtree removal reports target row", failures);
    check(!db.fileExists(target.filePath), "compact-remove removal deletes subtree row", failures);
    check(db.fileExists(sibling.filePath), "compact-remove removal preserves sibling row", failures);
    const int pagesAfterRemoval = querySingleInt(db.db(), "PRAGMA waveforms_db.page_count;");
    const int freeAfterRemoval = querySingleInt(db.db(), "PRAGMA waveforms_db.freelist_count;");
    check(freeAfterRemoval > freeBefore, "folder removal leaves waveform pages available for reuse", failures);
    check(db.saveWaveformDetailByPath(sibling.filePath, largeDetail, largeMinDetail, 1),
          "fixture writes replacement waveform cache after folder removal", failures);
    const int freeAfterReuse = querySingleInt(db.db(), "PRAGMA waveforms_db.freelist_count;");
    check(freeAfterReuse >= 0 && freeAfterReuse < freeAfterRemoval &&
              querySingleInt(db.db(), "PRAGMA waveforms_db.page_count;") == pagesAfterRemoval,
          "new waveform data reuses freed pages without growing the waveform database", failures);
    check(execSqlite(db.db(), "UPDATE waveforms_db.waveforms "
                             "SET waveform_detail=NULL, waveform_min_detail=NULL;"),
          "fixture leaves reusable pages for the explicit maintenance pass", failures);

    std::string shrinkError;
    check(db.compactCachePackage(shrinkError),
          "compact-remove subtree removal leaves database package explicitly compactable", failures);
    const uint64_t packageBytesAfterCompact = Database::GetDatabasePackageSize(dbPath.u8string());
    check(packageBytesAfterCompact < packageBytesBeforeRemove,
          "compact-remove explicit compact shrinks database package after subtree removal", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveFolderSubtreeRecoversMalformedFtsIndexes() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_repair_malformed_fts");
    const fs::path dbPath = root / "remove_folder_repair_malformed_fts.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord target;
#ifdef _WIN32
    target.filePath = "H:\\Sound effect\\综合\\SoundMorph音效合辑\\hit.wav";
    target.folderPath = "H:\\Sound effect\\综合\\SoundMorph音效合辑";
    const std::string removalScope = "h:\\sound effect\\综合";
#else
    const auto scope = root / "Sound effect" / fs::u8path(u8"综合");
    const std::string removalScope = scope.u8string();
    const auto targetFolder = scope / fs::u8path(u8"SoundMorph音效合辑");
    target.folderPath = targetFolder.u8string();
    target.filePath = (targetFolder / "hit.wav").u8string();
#endif
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "malformed-fts fixture inserts target row", failures);

    AudioRecord sibling = target;
#ifdef _WIN32
    sibling.filePath = "I:\\Sound effect\\KeepCase\\keep.wav";
    sibling.folderPath = "I:\\Sound effect\\KeepCase";
#else
    const auto siblingFolder = root / "KeepCase";
    sibling.folderPath = siblingFolder.u8string();
    sibling.filePath = (siblingFolder / "keep.wav").u8string();
#endif
    sibling.fileName = "keep.wav";
    sibling.fileSize = 20;
    sibling.totalFrames = 96000;
    sibling.durationSeconds = 2.0f;
    check(db.addFile(sibling), "malformed-fts fixture inserts sibling row", failures);

    check(execSqlite(db.db(), "DELETE FROM audio_files_fts_data;"),
          "malformed-fts fixture corrupts FTS shadow data", failures);

    const int removed = db.removeFolderSubtreeFromDb(removalScope, false);
    check(removed == 1, "malformed-fts subtree removal retries after repairing FTS indexes", failures);
    check(!db.fileExists(target.filePath), "malformed-fts removal deletes subtree row", failures);
    check(db.fileExists(sibling.filePath), "malformed-fts removal preserves sibling row", failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 1,
          "malformed-fts removal leaves only the sibling row", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static std::string readIntegrityCheck(const std::string& dbPath) {
    sqlite3* raw = nullptr;
    if (sqlite3_open(dbPath.c_str(), &raw) != SQLITE_OK) {
        if (raw) {
            sqlite3_close(raw);
        }
        return "open-failed";
    }
    std::string result;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(raw, "PRAGMA integrity_check;", -1, &stmt, nullptr) == SQLITE_OK) {
        int step = sqlite3_step(stmt);
        while (step == SQLITE_ROW) {
            const unsigned char* text = sqlite3_column_text(stmt, 0);
            if (!result.empty()) {
                result += " | ";
            }
            result += text ? reinterpret_cast<const char*>(text) : "";
            step = sqlite3_step(stmt);
        }
        if (result.empty() && step != SQLITE_DONE) {
            result = std::string("integrity_check failed: ") + sqlite3_errmsg(raw);
        }
    }
    sqlite3_finalize(stmt);
    sqlite3_close(raw);
    return result;
}

// Makes one audio_files index page unreadable by claiming a cell count the page cannot hold,
// which breaks the b-tree structure without touching the table rows. This records how far the
// REINDEX-and-retry fallback reaches: damage it cannot rebuild must still surface as a readable
// error with every row rolled back, never as silent data loss.
static bool corruptIndexPageCellCount(const std::string& dbPath, std::string* indexName, long long* rootPage) {
    sqlite3* raw = nullptr;
    if (sqlite3_open(dbPath.c_str(), &raw) != SQLITE_OK) {
        if (raw) {
            sqlite3_close(raw);
        }
        return false;
    }
    std::string name;
    long long rootpage = 0;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(raw,
                           "SELECT name, rootpage FROM sqlite_master "
                           "WHERE type='index' AND tbl_name='audio_files' AND rootpage>0 "
                           "ORDER BY name LIMIT 1",
                           -1,
                           &stmt,
                           nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        const unsigned char* text = sqlite3_column_text(stmt, 0);
        name = text ? reinterpret_cast<const char*>(text) : "";
        rootpage = sqlite3_column_int64(stmt, 1);
    }
    sqlite3_finalize(stmt);

    int pageSize = 0;
    stmt = nullptr;
    if (sqlite3_prepare_v2(raw, "PRAGMA page_size;", -1, &stmt, nullptr) == SQLITE_OK &&
        sqlite3_step(stmt) == SQLITE_ROW) {
        pageSize = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    sqlite3_close(raw);

    if (name.empty() || rootpage <= 0 || pageSize <= 0) {
        return false;
    }

    std::fstream file(fs::u8path(dbPath), std::ios::in | std::ios::out | std::ios::binary);
    if (!file) {
        return false;
    }
    file.seekp(static_cast<std::streamoff>((rootpage - 1) * pageSize + 3));
    const unsigned char zeroCells[2] = {0xff, 0xff};
    file.write(reinterpret_cast<const char*>(zeroCells), sizeof(zeroCells));
    file.flush();
    const bool written = file.good();
    file.close();

    *indexName = name;
    *rootPage = rootpage;
    return written;
}

static int testRemoveFolderSubtreeReportsUnrecoverableIndexDamage() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_unrecoverable_index");
    const fs::path dbPath = root / "remove_folder_unrecoverable_index.db";

    AudioRecord target;
#ifdef _WIN32
    target.filePath = "H:\\Sound effect\\CorruptCase\\hit.wav";
    target.folderPath = "H:\\Sound effect\\CorruptCase";
    const std::string removalScope = "h:\\sound effect\\corruptcase";
#else
    const auto scope = root / "Sound effect" / fs::u8path(u8"CorruptCase");
    const std::string removalScope = scope.u8string();
    const auto targetFolder = scope;
    target.folderPath = targetFolder.u8string();
    target.filePath = (targetFolder / "hit.wav").u8string();
#endif
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;

    AudioRecord sibling = target;
#ifdef _WIN32
    sibling.filePath = "I:\\Sound effect\\KeepCase\\keep.wav";
    sibling.folderPath = "I:\\Sound effect\\KeepCase";
#else
    const auto siblingFolder = root / "KeepCase";
    sibling.folderPath = siblingFolder.u8string();
    sibling.filePath = (siblingFolder / "keep.wav").u8string();
#endif
    sibling.fileName = "keep.wav";
    sibling.fileSize = 20;
    sibling.totalFrames = 96000;
    sibling.durationSeconds = 2.0f;

    {
        Database seed;
        if (!seed.open(dbPath.u8string())) {
            std::cerr << "FAIL: open db: " << seed.getLastError() << "\n";
            fs::remove_all(root);
            return 1;
        }
        check(seed.addFile(target), "index-damage fixture inserts target row", failures);
        check(seed.addFile(sibling), "index-damage fixture inserts sibling row", failures);
        seed.close();
    }

    std::string indexName;
    long long rootPage = 0;
    const bool patched = corruptIndexPageCellCount(dbPath.u8string(), &indexName, &rootPage);
    check(patched, "index-damage fixture rewrites an audio_files index page header", failures);
    if (!patched) {
        removeDbArtifacts(dbPath);
        std::error_code ec;
        fs::remove_all(root, ec);
        return failures;
    }
    std::cout << "   index-damage fixture index=" << indexName << " rootpage=" << rootPage << "\n";

    const std::string damagedCheck = readIntegrityCheck(dbPath.u8string());
    std::cout << "   integrity_check on damaged library: " << damagedCheck << "\n";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: reopen damaged db: " << db.getLastError() << "\n";
        removeDbArtifacts(dbPath);
        std::error_code ec;
        fs::remove_all(root, ec);
        return failures + 1;
    }

    const int removed = db.removeFolderSubtreeFromDb(removalScope, false);
    const std::string error = db.getLastError();
    std::cout << "   removal error: " << error << "\n";
    check(removed == 0, "index-damage removal reports zero rows removed", failures);
    check(error.find("removeFolderSubtreeFromDb") != std::string::npos,
          "index-damage error names the failing operation", failures);
    check(error.find("malformed") != std::string::npos,
          "index-damage error keeps the underlying sqlite message", failures);
    check(error.find("reindex=") != std::string::npos,
          "index-damage error reports the failed REINDEX attempt", failures);
    check(db.fileExists(target.filePath), "index-damage rollback keeps the target row", failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 2,
          "index-damage rollback keeps every row", failures);
    db.close();

    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}
static int testRemoveFolderSubtreeDeleteFailureReportsReadableError() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_delete_failure");
    const fs::path dbPath = root / "remove_folder_delete_failure.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    AudioRecord target;
#ifdef _WIN32
    target.filePath = "H:\\Sound effect\\综合\\BoomLibrary\\hit.wav";
    target.folderPath = "H:\\Sound effect\\综合\\BoomLibrary";
    const std::string removalScope = "h:\\sound effect\\综合";
#else
    const auto scope = root / "Sound effect" / fs::u8path(u8"综合");
    const std::string removalScope = scope.u8string();
    const auto targetFolder = scope / fs::u8path(u8"BoomLibrary");
    target.folderPath = targetFolder.u8string();
    target.filePath = (targetFolder / "hit.wav").u8string();
#endif
    target.fileName = "hit.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "delete-failure fixture inserts target row", failures);

    AudioRecord sibling = target;
#ifdef _WIN32
    sibling.filePath = "I:\\Sound effect\\KeepCase\\keep.wav";
    sibling.folderPath = "I:\\Sound effect\\KeepCase";
#else
    const auto siblingFolder = root / "KeepCase";
    sibling.folderPath = siblingFolder.u8string();
    sibling.filePath = (siblingFolder / "keep.wav").u8string();
#endif
    sibling.fileName = "keep.wav";
    sibling.fileSize = 20;
    sibling.totalFrames = 96000;
    sibling.durationSeconds = 2.0f;
    check(db.addFile(sibling), "delete-failure fixture inserts sibling row", failures);

    check(execSqlite(db.db(),
                     "CREATE TRIGGER fail_audio_delete BEFORE DELETE ON audio_files "
                     "BEGIN SELECT RAISE(ABORT, 'injected delete failure'); END;"),
          "delete-failure fixture installs blocking delete trigger", failures);

    const int removed = db.removeFolderSubtreeFromDb(removalScope, false);
    check(removed == 0, "delete-failure removal reports zero rows removed", failures);
    const std::string error = db.getLastError();
    check(error.find("removeFolderSubtreeFromDb") != std::string::npos,
          "delete-failure error names the failing operation", failures);
    check(error.find("injected delete failure") != std::string::npos,
          "delete-failure error keeps the underlying sqlite message", failures);
    check(db.fileExists(target.filePath),
          "delete-failure rollback keeps the target row", failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 2,
          "delete-failure rollback keeps every row", failures);

    check(execSqlite(db.db(), "DROP TRIGGER fail_audio_delete;"),
          "delete-failure fixture drops the blocking trigger", failures);
    const int retried = db.removeFolderSubtreeFromDb(removalScope, false);
    check(retried == 1, "delete-failure removal succeeds after the trigger is gone", failures);
    check(!db.fileExists(target.filePath), "delete-failure retry deletes the target row", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testClearWaveformCacheByFolderUsesCanonicalFolderPath() {
    int failures = 0;
    const fs::path root = makeTempRoot("clear_waveform_folder_canon");
    const fs::path dbPath = root / "clear_waveform_folder_canon.db";

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

#ifdef _WIN32
    const std::string scope = "H:";
    const std::string targetPath = "\\\\?\\H:\\Sound effect\\Folder\\target.wav";
    const std::string siblingPath = "I:\\Sound effect\\Folder\\sibling.wav";
#else
    const std::string scope = (root / "Sound effect").u8string() + "/";
    const std::string targetPath = (root / "Sound effect" / "Folder" / "target.wav").u8string();
    const std::string siblingPath = (root / "Sound effect Archive" / "Folder" / "sibling.wav").u8string();
#endif
    AudioRecord target;
    target.filePath = targetPath;
    target.fileName = "target.wav";
    target.extension = ".wav";
    target.format = "WAV";
    target.fileSize = 10;
    target.sampleRate = 48000;
    target.channels = 1;
    target.totalFrames = 48000;
    target.durationSeconds = 1.0f;
    check(db.addFile(target), "clear-folder fixture inserts target row", failures);

    AudioRecord sibling = target;
    sibling.filePath = siblingPath;
    sibling.fileName = "sibling.wav";
    check(db.addFile(sibling), "clear-folder fixture inserts sibling row", failures);

    const std::vector<float> largeMini(4096, 0.10f);
    const std::vector<float> largeDetail(65536, 0.30f);
    const std::vector<float> largeMinDetail(65536, -0.30f);
    check(db.saveWaveformByPath(target.filePath, largeMini, -18.0f, 1),
          "clear-folder fixture target mini inserted", failures);
    check(db.saveWaveformDetailByPath(target.filePath, largeDetail, largeMinDetail, 1),
          "clear-folder fixture target detail inserted", failures);
    check(db.saveWaveformByPath(sibling.filePath, {0.5f, 0.6f}, -18.0f, 1),
          "clear-folder fixture sibling mini inserted", failures);
    check(db.upsertWaveformCacheStateByPath(target.filePath, "done", "", 0, "target-cache-key"),
          "clear-folder fixture target cache state inserted", failures);

    const fs::path waveformsDbPath = fs::u8path(db.getWaveformsDbPathPublic(dbPath.u8string()));
    std::string compactError;
    check(db.compactCachePackage(compactError), "clear-folder fixture compacts before measuring size", failures);
    const uint64_t waveformsBytesBeforeClear = fileSizeIfExists(waveformsDbPath);
    check(waveformsBytesBeforeClear > 0, "clear-folder fixture waveforms sidecar has physical size", failures);

    const int cleared = db.clearWaveformCacheByFolder(scope);
    check(cleared > 0, "clear waveform cache by canonical root affects the target row", failures);
    check(db.fileExists(target.filePath),
          "clear waveform cache by root keeps target database row", failures);
    check(db.getWaveformByPath(target.filePath).empty(),
          "clear waveform cache by root clears target mini", failures);
    check(db.getWaveformDetailByPath(target.filePath).empty(),
          "clear waveform cache by root clears target detail", failures);
    check(db.getWaveformMinDetailByPath(target.filePath).empty(),
          "clear waveform cache by root clears target min detail", failures);
    WaveformCacheState clearedState;
    const bool hasClearedState = db.getWaveformCacheStateByPath(target.filePath, clearedState);
    check(hasClearedState, "clear waveform cache by root keeps target cache state row", failures);
    check(hasClearedState && clearedState.status == "pending",
          "clear waveform cache by root marks target cache pending", failures);
    check(hasClearedState && clearedState.cacheKey.empty(),
          "clear waveform cache by root clears target cache key", failures);
    check(!db.getWaveformByPath(sibling.filePath).empty(),
          "clear waveform cache by root preserves sibling mini", failures);
    check(db.fileExists(sibling.filePath),
          "clear waveform cache by root keeps sibling database row", failures);
    const uint64_t waveformsBytesAfterClear = fileSizeIfExists(waveformsDbPath);
    check(waveformsBytesAfterClear < waveformsBytesBeforeClear,
          "clear waveform cache by root physically shrinks waveforms sidecar", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testExternalWaveformCacheStillWorksOutsideLibraryRoots() {
    int failures = 0;
    const fs::path root = makeTempRoot("external_waveform_outside_roots");
    const fs::path libraryRoot = root / "Library";
    const fs::path externalRoot = root / "External";
    const fs::path dbPath = root / "external_waveform_outside_roots.db";
    fs::create_directories(libraryRoot);
    fs::create_directories(externalRoot);
    const fs::path externalFile = externalRoot / "preview.wav";
    writeSilentMonoWav(externalFile);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const std::vector<float> detail = {0.1f, 0.2f, 0.3f, 0.4f};
    const std::vector<float> minDetail = {-0.1f, -0.2f, -0.3f, -0.4f};
    db.mergeLibraryRoots({libraryRoot.u8string()});
    check(db.saveWaveformDetailByPath(externalFile.u8string(), detail, minDetail, 1),
          "external file outside library roots can still use external waveform cache", failures);
    check(countExternalWaveformRowsByPath(db.db(), externalFile.u8string()) == 1,
          "external waveform cache row is stored for outside-library file", failures);
    const auto storedDetail = db.getWaveformDetailByPath(externalFile.u8string());
    const auto storedMinDetail = db.getWaveformMinDetailByPath(externalFile.u8string());
    check(storedDetail.size() == detail.size(),
          "outside-library external detail waveform remains readable", failures);
    check(storedMinDetail.size() == minDetail.size(),
          "outside-library external min-detail waveform remains readable", failures);
    if (storedDetail.size() == detail.size() && storedMinDetail.size() == minDetail.size()) {
        check(approxEqual(storedDetail[0], detail[0]),
              "outside-library external detail waveform preserves values", failures);
        check(approxEqual(storedMinDetail[0], minDetail[0]),
              "outside-library external min-detail waveform preserves values", failures);
    }
    check(db.getWaveformDetailChannelsByPath(externalFile.u8string()) == 1,
          "outside-library external detail channel count remains readable", failures);
    check(db.hasWaveformDetailByPath(externalFile.u8string()),
          "outside-library external detail reports present", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveFolderSubtreeFromDbCanDeleteDiskFiles() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_folder_delete_disk");
    const fs::path target = root / "Target";
    const fs::path sibling = root / "TargetSibling";
    const fs::path dbPath = root / "remove_folder_delete_disk.db";
    fs::create_directories(target);
    fs::create_directories(sibling);
    const fs::path targetFile = target / "a.wav";
    const fs::path siblingFile = sibling / "c.wav";
    writeSilentMonoWav(targetFile);
    writeSilentMonoWav(siblingFile);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 2, "delete-files fixture scanned", failures);

    const int removed = db.removeFolderSubtreeFromDb(target.u8string(), true);
    check(removed == 1, "delete-files folder subtree removal reports one row", failures);
    check(!db.fileExists(targetFile.u8string()), "delete-files target db row removed", failures);
    check(db.fileExists(siblingFile.u8string()), "delete-files sibling db row is preserved", failures);
    check(!fs::exists(targetFile), "checked delete removes target disk file", failures);
    check(fs::exists(siblingFile), "checked delete preserves sibling disk file", failures);
    check(fs::exists(target), "checked delete does not remove the folder itself", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testRemoveSingleFileInvalidatesCountAndFolderIndex() {
    int failures = 0;
    const fs::path root = makeTempRoot("remove_single_file_count");
    const fs::path target = root / "Target";
    const fs::path sibling = root / "Sibling";
    const fs::path dbPath = root / "remove_single_file_count.db";
    fs::create_directories(target);
    fs::create_directories(sibling);
    const fs::path targetFile = target / "a.wav";
    const fs::path siblingFile = sibling / "b.wav";
    writeSilentMonoWav(targetFile);
    writeSilentMonoWav(siblingFile);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 2, "single-file removal fixture scanned", failures);
    check(db.getFileCount() == 2, "single-file removal fixture starts with two counted rows", failures);
    const std::string targetCanon = HarkenSearch::CanonicalFolderPath(target.u8string());
    check(db.getFolderFileCount(targetCanon) == 1, "single-file removal target folder starts with one row", failures);

    check(db.removeFileByPath(targetFile.u8string()), "single-file db removal succeeds", failures);
    check(db.getFileCount() == 1, "single-file db removal invalidates total file count immediately", failures);
    check(db.getFolderFileCount(targetCanon) == 0, "single-file db removal invalidates folder index immediately", failures);
    check(!db.fileExists(targetFile.u8string()), "single-file target db row removed", failures);
    check(db.fileExists(siblingFile.u8string()), "single-file sibling db row preserved", failures);
    check(fs::exists(targetFile), "single-file db removal keeps disk file", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWatcherRefreshKeepsIndexedCountsInSync() {
    int failures = 0;
    const fs::path root = makeTempRoot("watcher_refresh_counts");
    const fs::path library = root / "Library";
    const fs::path source = library / "Source";
    const fs::path destination = library / "Destination";
    const fs::path dbPath = root / "watcher_refresh_counts.db";
    fs::create_directories(source);
    fs::create_directories(destination);
    const fs::path originalFile = source / "original.wav";
    const fs::path addedFile = source / "added.wav";
    const fs::path movedFile = destination / "moved.wav";
    writeSilentMonoWav(originalFile);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(library.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.added == 1, "watcher fixture scans one real WAV", failures);
    check(db.rebuildFolderIndex(), "watcher fixture builds the persistent folder index", failures);
    SearchFilter sourceFilter;
    sourceFilter.folderPath = HarkenSearch::CanonicalFolderPath(source.u8string());
    SearchFilter destinationFilter;
    destinationFilter.folderPath = HarkenSearch::CanonicalFolderPath(destination.u8string());
    const auto verifyCounts = [&](int total, int sourceCount, int destinationCount, const char* phase) {
        const auto rows = db.searchFiles({});
        const auto reportedTotal = db.searchFilesCount({});
        const auto reportedSource = db.searchFilesCount(sourceFilter);
        const auto reportedDestination = db.searchFilesCount(destinationFilter);
        if (!check(rows.size() == static_cast<size_t>(total) && reportedTotal == total &&
                   reportedSource == sourceCount && reportedDestination == destinationCount, phase, failures)) {
            std::cerr << "  expected total/source/destination " << total << "/" << sourceCount << "/"
                      << destinationCount << "; rows " << rows.size() << ", reported " << reportedTotal << "/"
                      << reportedSource << "/" << reportedDestination << "\n";
        }
    };
    verifyCounts(1, 1, 0, "initial scan returns one row and matching counts");

    writeSilentMonoWav(addedFile);
    db.handleFileSystemEvent(addedFile.u8string(), true, false, false);
    verifyCounts(2, 2, 0, "watcher add updates list and total to two");
    db.handleFileSystemEvent(addedFile.u8string(), true, false, false);
    verifyCounts(2, 2, 0, "duplicate add does not double-count the file");

    fs::rename(addedFile, movedFile);
    check(db.updateFilePath(addedFile.u8string(), movedFile.u8string(), {}),
          "watcher move updates the stored path", failures);
    db.handleFileSystemEvent(movedFile.u8string(), false, false, true);
    check(!db.fileExists(addedFile.u8string()) && db.fileExists(movedFile.u8string()),
          "watcher move leaves only the new path searchable", failures);
    verifyCounts(2, 1, 1, "cross-folder move updates both folder counts without changing the total");
    const auto movedIndex = db.getFolderIndex();
    check(movedIndex.size() == 2 && movedIndex.front().fileCount == 1 && movedIndex.back().fileCount == 1,
          "cross-folder move persists both indexed counts", failures);

    fs::remove(movedFile);
    db.handleFileSystemEvent(movedFile.u8string(), false, true, false);
    db.handleFileSystemEvent(movedFile.u8string(), false, true, false);
    verifyCounts(1, 1, 0, "watcher delete and duplicate notification leave one row and total");
    const auto indexedFolders = db.getFolderIndex();
    check(indexedFolders.size() == 1 && indexedFolders.front().fileCount == 1 &&
          indexedFolders.front().folderPath == HarkenSearch::CanonicalFolderPath(source.u8string()),
          "last-file deletion removes the empty folder's persisted count", failures);

    db.close();
    if (check(db.open(dbPath.u8string()), "reopen watcher fixture database", failures)) {
        verifyCounts(1, 1, 0, "reopened library retains the corrected total and folder counts");
        check(db.clearFolderIndex(), "fixture simulates an unbuilt folder index", failures);
        writeSilentMonoWav(movedFile);
        db.handleFileSystemEvent(movedFile.u8string(), true, false, false);
        verifyCounts(2, 1, 1, "an unbuilt index does not hide rows from untouched folders");
    }
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanWriteInfrastructureFailureCountsDiscoveredFiles() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_failure_counts");
    const fs::path dbPath = root / "write_failure_counts.db";
    for (int i = 0; i < 3; ++i) {
        writeSilentMonoWav(root / fs::u8path("forced_fail_" + std::to_string(i) + ".wav"));
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    check(execSqlite(db.db(), "DROP INDEX IF EXISTS idx_files_path;"),
          "fixture removes scan writer lookup index", failures);

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.total == 3, "forced write failure discovers all fixture files", failures);
    check(stats.added == 0, "forced write failure does not report rolled-back files as added", failures);
    check(stats.errors == stats.total,
          "forced write failure accounts every discovered file as failed", failures);
    check(stats.failedFiles == stats.total,
          "forced write failure exposes a file-level failure count", failures);
    int representedFailures = 0;
    for (int count : stats.errorMessageCounts) representedFailures += count;
    check(!stats.errorMessages.empty() &&
          stats.errorMessages.size() == stats.errorMessageCounts.size() &&
          representedFailures == stats.total,
          "forced write failure messages represent every failed file", failures);
    check(db.getFileCount() == 0, "forced write failure leaves database empty", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanStatsKeepCategoriesWhenDetailsAreCapped() {
    int failures = 0;
    ScanStats first;
    for (int i = 0; i < 32; ++i) first.addError("No audio samples: X:/empty.wav");
    ScanStats second;
    second.addError("Database write failed during scan: forced failure", 500);
    first.mergeFrom(second);
    check(first.errors == 532 && first.errorMessages.size() == 32,
          "scan stats retain the file total while detail messages stay capped", failures);
    check(first.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Empty)] == 32 &&
          first.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 500,
          "scan stats retain categories beyond the detail cap", failures);
    ScanStats diagnostic;
    diagnostic.addDiagnostic("Database write failed during scan: forced failure");
    first.mergeFrom(diagnostic);
    bool hasGroupedWriteCause = false;
    bool hasZeroCountDiagnostic = false;
    for (size_t i = 0; i < first.errorMessages.size(); ++i) {
        if (first.errorMessages[i].find("Database write failed during scan") == std::string::npos)
            continue;
        hasGroupedWriteCause |= first.errorMessageCounts[i] == 500;
        hasZeroCountDiagnostic |= first.errorMessageCounts[i] == 0;
    }
    check(hasGroupedWriteCause && hasZeroCountDiagnostic && first.errors == 532,
          "grouped write cause and later zero-count diagnostic survive the detail cap", failures);
    ScanStats direct;
    for (int i = 0; i < 32; ++i) direct.addError("No audio samples: X:/empty.wav");
    direct.addError("Database write failed during scan: forced failure", 500);
    bool directWriteCauseVisible = false;
    for (size_t i = 0; i < direct.errorMessages.size(); ++i) {
        directWriteCauseVisible |= direct.errorMessages[i].find("Database write failed during scan") != std::string::npos &&
                                   direct.errorMessageCounts[i] == 500;
    }
    check(directWriteCauseVisible && direct.errorMessages.size() == 32 && direct.errors == 532,
          "late grouped write cause survives direct insertion at the detail cap", failures);
    ScanStats network;
    for (int i = 0; i < 31; ++i) network.addError("No audio samples: X:/empty.wav");
    network.addError("Scan_NetworkLibraryUnreachable");
    network.addError("Database write failed during scan: forced failure", 500);
    bool networkVisible = false;
    bool networkWriteVisible = false;
    for (size_t i = 0; i < network.errorMessages.size(); ++i) {
        networkVisible |= network.errorMessages[i] == "Scan_NetworkLibraryUnreachable";
        networkWriteVisible |= network.errorMessages[i].find("Database write failed during scan") != std::string::npos;
    }
    check(networkVisible && networkWriteVisible && network.errorMessages.size() == 32 &&
          network.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 500,
          "late write failure keeps the network signal at the detail cap", failures);
    ScanStats allSave;
    for (int i = 0; i < 32; ++i) allSave.addError("Failed to seed scan target");
    allSave.addError("Database write failed during scan: forced failure", 500);
    allSave.addError("Scan aborted after database write failure; queued files were not imported.", 400);
    bool specificCauseVisible = false;
    for (size_t i = 0; i < allSave.errorMessages.size(); ++i)
        specificCauseVisible |= allSave.errorMessages[i].find("Database write failed during scan") != std::string::npos &&
                                allSave.errorMessageCounts[i] == 500;
    check(specificCauseVisible && allSave.errorMessages.size() == 32 && allSave.errors == 932,
          "generic save failures cannot displace a specific write cause", failures);
    ScanStats allNetwork;
    for (int i = 0; i < 32; ++i) {
        ++allNetwork.unreachable;
        allNetwork.addError("Scan_NetworkLibraryUnreachable");
    }
    allNetwork.addError("Database write failed during scan: forced failure", 500);
    bool hasNetworkSignal = false;
    bool hasNetworkWriteCause = false;
    for (const auto& detail : allNetwork.errorMessages) {
        hasNetworkSignal |= detail == "Scan_NetworkLibraryUnreachable";
        hasNetworkWriteCause |= detail.find("Database write failed during scan") != std::string::npos;
    }
    check(hasNetworkSignal && hasNetworkWriteCause && allNetwork.errorMessages.size() == 32 &&
          allNetwork.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Path)] == 32 &&
          allNetwork.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 500,
          "full network detail log retains both the network signal and a later write cause", failures);
    AppState displayed;
    displayed.addScanErrors(allNetwork.errorMessages, allNetwork.errorMessageCounts,
                            allNetwork.errorCategoryCounts, allNetwork.unreachable);
    check(displayed.getScanUnreachableCount() == 32,
          "network failure count stays complete when a detail is displaced", failures);
    return failures;
}

static int testScanImportsUnicodeNamesAndReportsUndersizedFile() {
    int failures = 0;
    const fs::path root = makeTempRoot("unicode_ingest");
    const fs::path dbPath = root / "scan.db";
    const std::vector<std::string> names = {
        u8"impact_💥.wav", u8"소리.wav", u8"风声.wav", "plain.wav",
    };
    for (const auto& name : names) {
        writeSilentMonoWav(root / fs::u8path(name));
    }
    const fs::path placeholder = root / fs::u8path(u8"占位.wav");
    std::ofstream(placeholder, std::ios::binary).write("placeholder!", 12);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false,
                                               nullptr, nullptr, 1, false);
    check(stats.total == 5 && stats.added == 4 && stats.failedFiles == 1,
          "scanner finds four playable WAV files and one failure", failures);
    check(db.getFileCount() == 4, "only playable files have library rows", failures);
    for (const auto& name : names) {
        const auto record = db.getFileByPath((root / fs::u8path(name)).u8string());
        check(record.id > 0 && record.fileName == name && record.durationSeconds > 0,
              "scanner stores the original filename and a positive duration", failures);
    }
    check(stats.errorMessages.size() == 1 &&
          stats.errorMessages.front() ==
              "Audio file too small to decode (12 bytes, minimum 128): " + placeholder.u8string(),
          "12-byte placeholder appears once in the failure details", failures);
    db.close();
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanWriteFailureDoesNotRecountTerminalFailure() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_failure_terminal");
    const fs::path dbPath = root / "write_failure_terminal.db";
    std::ofstream(root / "empty.wav", std::ios::binary);
    writeSilentMonoWav(root / "valid.wav");
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "CREATE TRIGGER qa_abort BEFORE INSERT ON audio_files "
                  "BEGIN SELECT RAISE(ABORT, 'forced write failure'); END;"),
          "write-failure fixture is active", failures);
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false,
                                               nullptr, nullptr, 1, false);
    check(stats.total == 2 && stats.failedFiles == 2 && stats.errors == 2,
          "terminal decode failure is not counted again when the batch write fails", failures);
    check(stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Empty)] == 1 &&
          stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 1,
          "one empty file and one write-failed file keep distinct reasons", failures);
    check(db.getFileCount() == 0, "failed batch leaves no inserted files", failures);
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanWriteFailureKeepsQueuedTerminalReasons() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_failure_terminal_only");
    const fs::path dbPath = root / "write_failure_terminal_only.db";
    for (int i = 0; i < 50; ++i) {
        std::ofstream(root / fs::u8path("empty_" + std::to_string(i) + ".wav"),
                      std::ios::binary);
    }
    writeSilentMonoWav(root / "valid.wav");
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "CREATE TRIGGER qa_abort BEFORE INSERT ON audio_files "
                  "BEGIN SELECT RAISE(ABORT, 'forced write failure'); END;"),
          "mixed fixture aborts database writes", failures);
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false,
                                               nullptr, nullptr, 4, false);
    check(stats.total == 51 && stats.failedFiles == 51 && stats.errors == 51,
          "fatal write failure counts every discovered file once", failures);
    check(stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Empty)] == 50 &&
          stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 1,
          "queued terminal results keep their empty-file reason", failures);
    check(db.getFileCount() == 0, "failed transaction leaves no inserted files", failures);
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanWriteFailureDrainsQueuedTerminalReasons() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_failure_queued_terminal");
    const fs::path dbPath = root / "write_failure_queued_terminal.db";
    const fs::path emptyFiles = root / "empty";
    fs::create_directory(emptyFiles);
    for (int i = 0; i < 10; ++i) {
        writeSilentMonoWav(root / fs::u8path("valid_" + std::to_string(i) + ".wav"));
        std::ofstream(emptyFiles / fs::u8path("empty_" + std::to_string(i) + ".wav"),
                      std::ios::binary);
    }
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "CREATE TRIGGER qa_abort BEFORE INSERT ON audio_files "
                  "BEGIN SELECT RAISE(ABORT, 'forced write failure'); END;"),
          "queued-terminal fixture aborts database writes", failures);
    bool queuedBarrierReached = false;
    g_scanCommitIntervalOverrideMs.store(0);
    g_scanBeforeFlushHook = [&](const std::atomic<int>& produced, int total, int consumed) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (produced.load() < total && std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        // Root audio is discovered before the child directory. One worker
        // preserves discovery order, so all 10 terminal results are still queued.
        queuedBarrierReached = total == 20 && consumed == 1 && produced.load() == total;
    };
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false,
                                               nullptr, nullptr, 1, false);
    g_scanBeforeFlushHook = {};
    g_scanCommitIntervalOverrideMs.store(-1);
    check(queuedBarrierReached, "first write attempt leaves all ten terminal results queued", failures);
    check(stats.total == 20 && stats.failedFiles == 20 && stats.errors == 20,
          "write abort accounts every queued file exactly once", failures);
    check(stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Empty)] == 10 &&
          stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 10,
          "queued empty results retain their reason after writer flush fails", failures);
    check(db.getFileCount() == 0, "queued-terminal failed transaction leaves no inserted files", failures);
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanDoesNotWriteWhenEveryFileIsTerminal() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_failure_all_terminal");
    const fs::path dbPath = root / "write_failure_all_terminal.db";
    for (int i = 0; i < 3; ++i) {
        std::ofstream(root / fs::u8path("empty_" + std::to_string(i) + ".wav"),
                      std::ios::binary);
    }
    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "CREATE TRIGGER qa_abort BEFORE INSERT ON audio_files "
                  "BEGIN SELECT RAISE(ABORT, 'forced write failure'); END;"),
          "all-terminal fixture rejects any unexpected database writes", failures);
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false,
                                               nullptr, nullptr, 1, false);
    check(stats.total == 3 && stats.failedFiles == 3 && stats.errors == 3,
          "all-terminal scan counts each file once", failures);
    check(stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Empty)] == 3 &&
          stats.errorCategoryCounts[static_cast<size_t>(HarkenSearch::ScanFailureCategory::Save)] == 0,
          "all-terminal scan reports empty files without a save failure", failures);
    check(stats.errorMessages.size() == 3 && db.getFileCount() == 0,
          "all-terminal scan logs only the three file failures and leaves the library empty", failures);
    for (const auto& message : stats.errorMessages) {
        check(HarkenSearch::ClassifyScanFailure(message) == HarkenSearch::ScanFailureCategory::Empty,
              "every failure detail describes an empty file", failures);
    }
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testWaveformFailureWriterKeepsUiConnectionIndependent() {
    using namespace std::chrono_literals;
    int failures = 0;
    const fs::path root = makeTempRoot("failure_writer_lock");
    const fs::path dbPath = root / "failure_writer_lock.db";
    Database db;
    AudioRecord record;
    record.filePath = (root / "decode_failure.wav").u8string();
    const bool opened = db.open(dbPath.u8string());
    const bool added = opened && db.addFile(record);
    if (!check(opened && added,
               "failure writer opens a fixture with an indexed audio path", failures)) {
        std::cerr << "fixture detail: open=" << opened << " add=" << added
                  << " error=" << db.getLastError() << "\n";
        return failures;
    }
    const auto paths = db.waveformFailureWritePaths();
    sqlite3* rawBlocker = nullptr;
    const int openResult = sqlite3_open_v2(paths.waveforms.c_str(), &rawBlocker,
                                           SQLITE_OPEN_READWRITE, nullptr);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> blocker(rawBlocker, sqlite3_close);
    if (!check(openResult == SQLITE_OK && execSqlite(blocker.get(), "BEGIN IMMEDIATE;"),
               "fixture holds a sidecar write lock", failures)) {
        return failures;
    }

    const auto observedAt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::atomic<bool> cancelled{false};
    auto startWrite = [&](const char* reason) {
        return std::async(std::launch::async, [&, reason] {
            Database::WaveformFailureWriter writer(cancelled);
            return writer.open(paths) &&
                   writer.writeFailure(record.filePath, reason, 3, observedAt);
        });
    };
    auto pending = startWrite("encode_error");
    check(pending.wait_for(100ms) == std::future_status::timeout,
          "failure writer waits while another connection holds the sidecar lock", failures);
    const auto readStart = std::chrono::steady_clock::now();
    const auto audio = db.getFileByPath(record.filePath);
    check(audio.id > 0 && std::chrono::steady_clock::now() - readStart < 1s,
          "UI connection can read the indexed file while the writer waits", failures);
    check(execSqlite(blocker.get(), "COMMIT;") && pending.get(),
          "failure writer succeeds once the competing lock releases", failures);
    WaveformCacheState state;
    check(db.getWaveformCacheStateByPath(record.filePath, state) &&
              state.status == "failed" && state.errorCode == "encode_error" && state.retryCount == 3,
          "failure writer preserves the reason and count", failures);

    {
        Database::WaveformFailureWriter writer(cancelled);
        check(writer.open(paths) &&
                  writer.writeFailure(record.filePath, "encode_error", 3, observedAt + 1) &&
                  db.getWaveformCacheStateByPath(record.filePath, state) && state.updatedAt == observedAt,
              "an identical failure does not update the row again", failures);
    }
    check(execSqlite(blocker.get(), "BEGIN IMMEDIATE;"),
          "fixture reacquires the sidecar write lock", failures);
    auto exiting = startWrite("decode_failed");
    check(exiting.wait_for(100ms) == std::future_status::timeout,
          "second write is waiting before cancellation", failures);
    cancelled.store(true);
    check(exiting.wait_for(1s) == std::future_status::ready,
          "cancellation interrupts the busy wait without the other writer releasing its lock", failures);
    check(execSqlite(blocker.get(), "ROLLBACK;") && !exiting.get() &&
              db.getWaveformCacheStateByPath(record.filePath, state) && state.errorCode == "encode_error",
          "a cancelled write cannot land later", failures);

    cancelled.store(false);
    {
        Database::WaveformFailureWriter writer(cancelled);
        check(db.saveWaveformByPath(record.filePath, {0.25f}) && writer.open(paths),
              "fixture records a successful mini waveform", failures);
        check(execSqlite(blocker.get(), "UPDATE waveforms SET updated_at = 101;") &&
                  writer.writeFailure(record.filePath, "encode_error", 3, 100) &&
                  db.getWaveformCacheStateByPath(record.filePath, state) &&
                  state.status == "done" && state.updatedAt == 101,
              "a failure produced at t100 cannot override a success at t101", failures);
        check(execSqlite(blocker.get(), "UPDATE waveforms SET updated_at = 100;") &&
                  writer.writeFailure(record.filePath, "encode_error", 3, 100) &&
                  db.getWaveformCacheStateByPath(record.filePath, state) &&
                  state.status == "done" && state.updatedAt == 100,
              "a usable same-second mini waveform is not replaced by a failure", failures);
    }

    blocker.reset();
    db.close();
    check(db.openReadOnly(dbPath.u8string()) && db.waveformFailureWritePaths().main.empty(),
          "a read-only library cannot hand out an asynchronous failure write target", failures);
    db.close();
    fs::remove_all(root);
    return failures;
}

static int testScanBatchRetriesWhenDatabaseIsTemporarilyLocked() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_lock_retry");
    const fs::path dbPath = root / "write_lock_retry.db";
    for (int i = 0; i < 3; ++i) {
        writeSilentMonoWav(root / fs::u8path("lock_retry_" + std::to_string(i) + ".wav"));
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "PRAGMA busy_timeout = 0;"),
          "fixture disables scan busy timeout so retry budget owns lock recovery", failures);

    sqlite3* blocker = nullptr;
    if (sqlite3_open_v2(dbPath.u8string().c_str(), &blocker, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (blocker) sqlite3_close(blocker);
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures + 1;
    }
    sqlite3_busy_timeout(blocker, 100);
    check(execSqlite(blocker, "BEGIN IMMEDIATE TRANSACTION;"),
          "fixture holds a temporary external write lock", failures);

    std::thread releaseLock([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        execSqlite(blocker, "COMMIT;");
        sqlite3_close(blocker);
        blocker = nullptr;
    });

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    releaseLock.join();

    check(stats.total == 3, "temporary-lock scan discovers all fixture files", failures);
    check(stats.added == 3, "temporary-lock scan retries and inserts all files", failures);
    check(stats.errors == 0, "temporary-lock scan does not count retried batch as errors", failures);
    check(stats.failedFiles == 0, "temporary-lock retry reports no failed files", failures);
    check(db.getFileCount() == 3, "temporary-lock scan leaves all rows queryable", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanBatchFailsFastWhenDatabaseLockPersists() {
    int failures = 0;
    const fs::path root = makeTempRoot("write_lock_fast_fail");
    const fs::path dbPath = root / "write_lock_fast_fail.db";
    for (int i = 0; i < 3; ++i) {
        writeSilentMonoWav(root / fs::u8path("lock_fast_fail_" + std::to_string(i) + ".wav"));
    }

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(execSqlite(db.db(), "PRAGMA busy_timeout = 0;"),
          "fixture disables scan busy timeout so scan retry budget is measurable", failures);

    sqlite3* blocker = nullptr;
    if (sqlite3_open_v2(dbPath.u8string().c_str(), &blocker, SQLITE_OPEN_READWRITE, nullptr) != SQLITE_OK) {
        if (blocker) sqlite3_close(blocker);
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures + 1;
    }
    sqlite3_busy_timeout(blocker, 100);
    check(execSqlite(blocker, "BEGIN IMMEDIATE TRANSACTION;"),
          "fixture holds a persistent external write lock", failures);

    setScanWriteLockRetryBudgetForTest("1000");
    const auto start = std::chrono::steady_clock::now();
    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    setScanWriteLockRetryBudgetForTest(nullptr);

    execSqlite(blocker, "COMMIT;");
    sqlite3_close(blocker);
    blocker = nullptr;

    check(elapsedMs < 1500,
          "persistent-lock scan fails within the interactive stall budget", failures);
    check(stats.total == 3, "persistent-lock scan discovers all fixture files", failures);
    check(stats.added == 0, "persistent-lock scan does not report rolled-back files as added", failures);
    check(stats.errors == stats.total,
          "persistent-lock scan accounts every discovered file as failed", failures);
    check(stats.failedFiles == stats.total,
          "persistent-lock scan exposes every unprocessed file as failed", failures);
    check(db.getFileCount() == 0, "persistent-lock scan leaves database empty", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testSlowScanWorkerDoesNotDropCompletedResultAfterStallWarning() {
    int failures = 0;
    const fs::path root = makeTempRoot("slow_worker_result");
    const fs::path dbPath = root / "slow_worker_result.db";
    const fs::path audioPath = root / "stall_slow_worker.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats stats = db.scanDirectoryEx(root.u8string(), true, false, false, nullptr, nullptr, 1, false);
    check(stats.total == 1, "slow worker fixture discovers one audio file", failures);
    check(stats.added == 1, "slow worker result is consumed after stall warning", failures);
    check(stats.errors == 0, "slow worker does not become a false scan error", failures);
    check(db.fileExists(audioPath.u8string()), "slow worker fixture row is stored in database", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanQueuesWaveformBackfillWhenRequested() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_backfill_queue");
    const fs::path dbPath = root / "fast_scan_backfill_queue.db";
    writeSilentMonoWav(root / "scan_backfill_a.wav");
    writeSilentMonoWav(root / "scan_backfill_b.wav");

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 7);

    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/false,
                                               /*enqueueExtraction=*/true,
                                               &queue,
                                               dbPath.u8string(),
                                               7);
    check(stats.added == 2, "fast scan inserts both fixture files", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 2,
          "fast scan marks waveform backfill pending in the scan transaction", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)) == 2,
          "fast scan marks cover backfill pending in the scan transaction", failures);
    const auto snapshot = queue.snapshot();
    check(snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 2,
          "fast scan enqueues two waveform backfill jobs after batch commit", failures);
    check(snapshot.scanStaleRejected == 0,
          "matching scan db snapshot is accepted by backfill queue", failures);
    aura::BackfillJob firstJob{};
    check(queue.tryDequeue(firstJob), "scan backfill queue has a first job", failures);
    check(firstJob.kind == aura::BackfillJobKind::WaveformL1Overview,
          "waveform backfill is prioritized ahead of cover backfill after scan", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanWaveformBackfillPrioritizesShortFiles() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_backfill_priority");
    const fs::path dbPath = root / "fast_scan_backfill_priority.db";
    const fs::path shortPath = root / "scan_backfill_short.wav";
    const fs::path longPath = root / "scan_backfill_long.wav";
    writeSilentMonoWav(shortPath, 48000, 48000);
    writeSilentMonoWav(longPath, 48000, 48000 * 24);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 29);

    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/false,
                                               /*enqueueExtraction=*/true,
                                               &queue,
                                               dbPath.u8string(),
                                               29);
    check(stats.added == 2, "priority fixture inserts both files", failures);
    aura::BackfillJob firstJob{};
    check(queue.tryDequeue(firstJob), "priority fixture has a first queued job", failures);
    check(firstJob.kind == aura::BackfillJobKind::WaveformL1Overview,
          "short waveform backfill outranks idle cover backfill", failures);
    const AudioRecord firstRecord = db.getFileById(firstJob.fileId);
    check(firstRecord.fileName == shortPath.filename().u8string(),
          "short waveform file is dequeued before long waveform file", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanPendingPreservesExistingWaveformBlobs() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_pending_preserves_blobs");
    const fs::path dbPath = root / "fast_scan_pending_preserves_blobs.db";
    const fs::path audioPath = root / "preserve_existing_blobs.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(),
                                                      true,
                                                      false,
                                                      false,
                                                      nullptr,
                                                      nullptr,
                                                      1,
                                                      /*completeImport=*/false);
    check(initialStats.added == 1, "preserve-blob fixture is initially scanned", failures);

    SearchFilter filter;
    const auto rows = db.searchFiles(filter, 4, 0);
    check(rows.size() == 1, "preserve-blob fixture row can be queried", failures);
    if (rows.empty()) {
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string currentCacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.saveWaveformByPath(audioPath.u8string(),
                                std::vector<float>(AppState::WAVEFORM_MINI_PEAKS, 0.2f),
                                -18.0f,
                                1),
          "preserve-blob fixture mini waveform saved", failures);
    check(db.saveWaveformDetailByPath(audioPath.u8string(),
                                      std::vector<float>(128, 0.4f),
                                      std::vector<float>(128, -0.4f),
                                      1),
          "preserve-blob fixture detail waveform saved", failures);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "done", "", 0, "stale-cache-key"),
          "preserve-blob fixture starts with stale done cache key", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(),
          "preserve-blob fixture has mini waveform before rescan", failures);
    check(db.hasWaveformDetailByPath(audioPath.u8string()),
          "preserve-blob fixture has detail waveform before rescan", failures);

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 23);

    const ScanStats rescanStats = db.scanDirectoryEx(root.u8string(),
                                                     true,
                                                     false,
                                                     false,
                                                     nullptr,
                                                     nullptr,
                                                     1,
                                                     /*completeImport=*/false,
                                                     /*enqueueExtraction=*/true,
                                                     &queue,
                                                     dbPath.u8string(),
                                                     23);
    check(rescanStats.added == 0 && rescanStats.updated == 0 && rescanStats.skipped == 1,
          "preserve-blob rescan skips unchanged fixture", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 1,
          "preserve-blob rescan marks one waveform backfill row", failures);

    WaveformCacheState state;
    check(db.getWaveformCacheStateByPath(audioPath.u8string(), state),
          "preserve-blob rescan keeps waveform state row", failures);
    check(state.status == "pending", "preserve-blob rescan marks state pending", failures);
    check(state.cacheKey == currentCacheKey, "preserve-blob rescan updates cache key", failures);
    check(!db.getWaveformByPath(audioPath.u8string()).empty(),
          "preserve-blob rescan keeps existing mini waveform blob", failures);
    check(db.hasWaveformDetailByPath(audioPath.u8string()),
          "preserve-blob rescan keeps existing detail waveform blob", failures);
    check(!db.getWaveformMinDetailByPath(audioPath.u8string()).empty(),
          "preserve-blob rescan keeps existing min-detail waveform blob", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanReusesMiniCacheWithoutMainDetailInHighSpeedMode() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_reuses_mini_without_detail");
    const fs::path dbPath = root / "fast_scan_reuses_mini_without_detail.db";
    const fs::path audioPath = root / "already_mini_cached.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(db.setWaveformCacheMode(WaveformCachePolicy::Mode::MiniAndMain),
          "BDD: Given a High-speed library policy is active", failures);

    aura::BackfillQueue firstQueue;
    firstQueue.onDbOpened(dbPath.u8string(), 41);
    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(),
                                                      true,
                                                      false,
                                                      false,
                                                      nullptr,
                                                      nullptr,
                                                      1,
                                                      /*completeImport=*/false,
                                                      /*enqueueExtraction=*/true,
                                                      &firstQueue,
                                                      dbPath.u8string(),
                                                      41);
    check(initialStats.added == 1,
          "BDD: When the first fast scan imports one audio file, it creates the row", failures);

    const auto rows = db.searchFiles(SearchFilter{}, 4, 0);
    check(rows.size() == 1, "fixture row can be queried for cache key", failures);
    if (rows.empty()) {
        firstQueue.shutdown();
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.saveWaveformByPath(audioPath.u8string(),
                                std::vector<float>(AppState::WAVEFORM_MINI_PEAKS, 0.25f),
                                -18.0f,
                                1),
          "BDD: Given the scan backfill has written a usable mini waveform", failures);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "done", "", 0, cacheKey),
          "BDD: Given the scan backfill has marked the mini cache done", failures);
    db.clearBackfillPending(rows[0].id, static_cast<int>(aura::BackfillJobKind::WaveformL1Overview));
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 0,
          "BDD: Given no waveform pending rows remain after the first mini backfill", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "BDD: Given fast scan did not persist main detail", failures);

    firstQueue.shutdown();
    aura::BackfillQueue secondQueue;
    secondQueue.onDbOpened(dbPath.u8string(), 42);
    const ScanStats rescanStats = db.scanDirectoryEx(root.u8string(),
                                                     true,
                                                     false,
                                                     false,
                                                     nullptr,
                                                     nullptr,
                                                     1,
                                                     /*completeImport=*/false,
                                                     /*enqueueExtraction=*/true,
                                                     &secondQueue,
                                                     dbPath.u8string(),
                                                     42);
    check(rescanStats.total == 1 && rescanStats.skipped == 1,
          "BDD: When the same folder is scanned again, unchanged audio is skipped", failures);
    check(rescanStats.waveformCacheReused == 1,
          "BDD: Then fast scan reuses mini cache even when High-speed main detail is absent", failures);
    check(rescanStats.waveformPendingCreated == 0,
          "BDD: Then fast scan does not recreate waveform pending work for an already cached mini", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 0,
          "BDD: Then the DB remains free of repeated waveform pending rows", failures);
    check(secondQueue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 0,
          "BDD: Then the scan queue receives no duplicate waveform job", failures);
    check(db.countFilesNeedingWaveformCache() == 0,
          "BDD: Then the fill-missing mini command has no work after fast scan mini cache is done", failures);
    check(db.countFilesNeedingDetailCache() == 1,
          "BDD: Then missing main detail remains a separate full-preheat concern", failures);
    check(db.countFilesNeedingAnyWaveformCache() == 1,
          "BDD: Then any-cache debt still reports main-detail debt for explicit full maintenance", failures);

    secondQueue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanRescanRequeuesExistingPendingMiniCacheDebt() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_requeues_pending_mini_debt");
    const fs::path dbPath = root / "fast_scan_requeues_pending_mini_debt.db";
    const fs::path audioPath = root / "already_imported_missing_mini.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue firstQueue;
    firstQueue.onDbOpened(dbPath.u8string(), 51);
    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(),
                                                      true,
                                                      false,
                                                      false,
                                                      nullptr,
                                                      nullptr,
                                                      1,
                                                      /*completeImport=*/false,
                                                      /*enqueueExtraction=*/true,
                                                      &firstQueue,
                                                      dbPath.u8string(),
                                                      51);
    check(initialStats.added == 1,
          "BDD: Given fast scan has already imported the audio row", failures);

    const auto rows = db.searchFiles(SearchFilter{}, 4, 0);
    check(rows.size() == 1, "pending-debt fixture row can be queried", failures);
    if (rows.empty()) {
        firstQueue.shutdown();
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "pending", "", 0, cacheKey),
          "BDD: Given the previous mini waveform job is still marked pending", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "BDD: Given no usable mini waveform has been written yet", failures);
    db.clearBackfillPending(rows[0].id, static_cast<int>(aura::BackfillJobKind::WaveformL1Overview));
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 0,
          "BDD: Given the durable waveform queue row was lost before restart", failures);

    firstQueue.shutdown();
    aura::BackfillQueue secondQueue;
    secondQueue.onDbOpened(dbPath.u8string(), 52);
    const ScanStats rescanStats = db.scanDirectoryEx(root.u8string(),
                                                     true,
                                                     false,
                                                     false,
                                                     nullptr,
                                                     nullptr,
                                                     1,
                                                     /*completeImport=*/false,
                                                     /*enqueueExtraction=*/true,
                                                     &secondQueue,
                                                     dbPath.u8string(),
                                                     52);
    check(rescanStats.total == 1 && rescanStats.skipped == 1,
          "BDD: When the same unchanged folder is scanned again, the file row is skipped", failures);
    check(rescanStats.waveformPendingCreated == 1,
          "BDD: Then rescan records one repaired mini waveform backfill job", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 1,
          "BDD: Then rescan restores the durable waveform backfill row", failures);
    check(secondQueue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 1,
          "BDD: Then rescan re-enqueues the missing mini waveform job", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "BDD: Then fill-missing mini still reports the file as needing mini cache until worker writes it", failures);

    secondQueue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanRescanIgnoresLegacyMainMiniWhenSidecarMissing() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_legacy_main_mini_sidecar_missing");
    const fs::path dbPath = root / "fast_scan_legacy_main_mini_sidecar_missing.db";
    const fs::path audioPath = root / "legacy_main_only_mini.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(db.setWaveformCacheMode(WaveformCachePolicy::Mode::MiniOnly),
          "BDD: Given Standard mini cache policy is active", failures);

    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(),
                                                      true,
                                                      false,
                                                      false,
                                                      nullptr,
                                                      nullptr,
                                                      1,
                                                      /*completeImport=*/false);
    check(initialStats.added == 1,
          "BDD: Given the audio row was imported by an earlier lightweight scan", failures);

    const auto rows = db.searchFiles(SearchFilter{}, 4, 0);
    check(rows.size() == 1, "legacy-main scan fixture row can be queried", failures);
    if (rows.empty()) {
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(writeLegacyMainWaveformBlobForTest(dbPath),
          "BDD: Given only a legacy main-table mini waveform blob exists", failures);
    check(db.getWaveformByPath(audioPath.u8string()).empty(),
          "BDD: Given the sidecar mini waveform is still missing", failures);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "done", "", 0, cacheKey),
          "BDD: Given the stale cache state incorrectly says done", failures);
    db.clearBackfillPending(rows[0].id, static_cast<int>(aura::BackfillJobKind::WaveformL1Overview));
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 0,
          "BDD: Given no durable waveform repair row exists before rescan", failures);

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 62);
    const ScanStats rescanStats = db.scanDirectoryEx(root.u8string(),
                                                     true,
                                                     false,
                                                     false,
                                                     nullptr,
                                                     nullptr,
                                                     1,
                                                     /*completeImport=*/false,
                                                     /*enqueueExtraction=*/true,
                                                     &queue,
                                                     dbPath.u8string(),
                                                     62);
    check(rescanStats.total == 1 && rescanStats.skipped == 1,
          "BDD: When the unchanged folder is scanned again, the file row is skipped", failures);
    check(rescanStats.waveformPendingCreated == 1,
          "BDD: Then fast rescan treats sidecar-missing mini as cache debt", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 1,
          "BDD: Then fast rescan restores durable waveform pending work", failures);
    check(queue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 1,
          "BDD: Then fast rescan enqueues waveform backfill despite legacy main mini", failures);
    check(db.countFilesNeedingWaveformCache() == 1,
          "BDD: Then fill-missing mini agrees that sidecar mini is still missing", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanMarksDurableWaveformBackfillWhenQueueSnapshotUnavailable() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_waveform_queue_snapshot_unavailable");
    const fs::path dbPath = root / "fast_scan_waveform_queue_snapshot_unavailable.db";
    const fs::path audioPath = root / "snapshot_unavailable.wav";
    writeSilentMonoWav(audioPath);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue unopenedQueue;
    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/false,
                                               /*enqueueExtraction=*/true,
                                               &unopenedQueue,
                                               /*backfillDbPathSnapshot=*/"",
                                               /*backfillDbGenerationSnapshot=*/0);
    check(stats.added == 1,
          "BDD: Given fast scan imports a row while live queue snapshot is unavailable", failures);
    check(stats.waveformPendingCreated == 1,
          "BDD: Then scan still records durable mini waveform cache debt", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 1,
          "BDD: Then durable waveform pending survives even without live queue enqueue", failures);
    check(unopenedQueue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 0,
          "BDD: Then unavailable queue does not receive an unsafe stale enqueue", failures);

    unopenedQueue.onDbOpened(dbPath.u8string(), 63);
    unopenedQueue.rebuildFromDatabase(&db, 8);
    check(unopenedQueue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 1,
          "BDD: When the queue opens later, it can recover the durable mini waveform debt", failures);

    unopenedQueue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCompleteImportStillRequiresMainDetailForHighSpeedMode() {
    int failures = 0;
    const fs::path root = makeTempRoot("complete_import_requires_detail");
    const fs::path dbPath = root / "complete_import_requires_detail.db";
    const fs::path audioPath = root / "mini_only_before_complete_import.wav";
    writeSilentMonoWav(audioPath, 16000, 4096);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }
    check(db.setWaveformCacheMode(WaveformCachePolicy::Mode::MiniAndMain),
          "BDD: Given a High-speed library is active for complete import", failures);

    const ScanStats initialStats = db.scanDirectoryEx(root.u8string(),
                                                      true,
                                                      false,
                                                      false,
                                                      nullptr,
                                                      nullptr,
                                                      1,
                                                      /*completeImport=*/false);
    check(initialStats.added == 1,
          "BDD: Given a lightweight scan has inserted one audio file", failures);
    const auto rows = db.searchFiles(SearchFilter{}, 4, 0);
    check(rows.size() == 1, "complete-import fixture row can be queried", failures);
    if (rows.empty()) {
        db.close();
        removeDbArtifacts(dbPath);
        fs::remove_all(root);
        return failures;
    }

    const std::string cacheKey = WaveformExtractor::BuildCacheKey(
        rows[0].filePath, rows[0].fileSize, rows[0].fileMtime);
    check(db.saveWaveformByPath(audioPath.u8string(),
                                std::vector<float>(AppState::WAVEFORM_MINI_PEAKS, 0.20f),
                                -18.0f,
                                1),
          "BDD: Given only mini waveform cache exists", failures);
    check(db.upsertWaveformCacheStateByPath(audioPath.u8string(), "done", "", 0, cacheKey),
          "BDD: Given the mini-only cache row is marked done", failures);
    check(db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "BDD: Given main detail is absent before complete import", failures);

    const int processedBefore = db.precomputeProcessedCount();
    const ScanStats completeStats = db.scanDirectoryEx(root.u8string(),
                                                       true,
                                                       false,
                                                       false,
                                                       nullptr,
                                                       nullptr,
                                                       1,
                                                       /*completeImport=*/true);
    check(completeStats.total == 1 && completeStats.skipped == 1,
          "BDD: When complete import rescans the unchanged file, it still inspects cache completeness", failures);
    check(waitForPrecompute(db, processedBefore + 1),
          "BDD: Then complete import queues missing main-detail work", failures);
    check(!db.getWaveformDetailByPath(audioPath.u8string()).empty(),
          "BDD: Then complete import fills main waveform detail", failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanDefersMetadataToBackfillWorker() {
    int failures = 0;
    constexpr int64_t kDbGeneration = 31;
    constexpr int64_t kForegroundSessionId = 9301;
    const fs::path root = makeTempRoot("fast_scan_defers_metadata");
    const fs::path dbPath = root / "fast_scan_defers_metadata.db";
    const fs::path audioPath = root / "tagged_bext.wav";
    const std::string description = "Deferred BWF description";
    writeBextTaggedWav(audioPath, description);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), kDbGeneration);

    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/false,
                                               /*enqueueExtraction=*/false,
                                               &queue,
                                               dbPath.u8string(),
                                               kDbGeneration,
                                               kForegroundSessionId);
    check(stats.added == 1, "foreground fast scan inserts fixture", failures);

    AudioRecord row = db.getFileByPath(audioPath.u8string());
    check(row.id > 0, "foreground fast scan fixture row exists", failures);
    check(row.description == description, "foreground fast scan applies BWF description inline", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::MetadataRefresh)) == 0,
          "foreground fast scan does not leave metadata backfill pending", failures);
    check(queue.snapshot().byKind[static_cast<int>(aura::BackfillJobKind::MetadataRefresh)] == 0,
          "foreground fast scan does not enqueue metadata backfill job", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testFastScanDoesNotQueueWaveformBackfillWhenDisabled() {
    int failures = 0;
    const fs::path root = makeTempRoot("fast_scan_backfill_disabled");
    const fs::path dbPath = root / "fast_scan_backfill_disabled.db";
    writeSilentMonoWav(root / "scan_backfill_disabled.wav");

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 11);

    const ScanStats stats = db.scanDirectoryEx(root.u8string(),
                                               true,
                                               false,
                                               false,
                                               nullptr,
                                               nullptr,
                                               1,
                                               /*completeImport=*/false,
                                               /*enqueueExtraction=*/false,
                                               &queue,
                                               dbPath.u8string(),
                                               11);
    check(stats.added == 1, "disabled backfill scan still inserts fixture file", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)) == 0,
          "disabled backfill scan does not mark durable waveform pending rows", failures);
    check(db.countBackfillPendingKind(static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)) == 1,
          "disabled waveform scan still marks durable cover pending rows", failures);
    const auto snapshot = queue.snapshot();
    check(snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 0,
          "disabled backfill scan does not enqueue waveform jobs", failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testScanForegroundCompletionLedgerCounts() {
    int failures = 0;
    const fs::path root = makeTempRoot("scan_foreground_completion_ledger");
    const fs::path dbPath = root / "scan_foreground_completion_ledger.db";

    Database db;
    check(db.open(dbPath.u8string(), true), "open foreground completion ledger DB", failures);

    AudioRecord a;
    a.filePath = (root / "a.wav").u8string();
    a.fileName = "a.wav";
    a.folderPath = root.u8string();
    a.extension = ".wav";
    a.fileSize = 44100;
    a.fileMtime = 100;
    check(db.addFile(a), "insert first scan row", failures);

    AudioRecord b = a;
    b.filePath = (root / "b.wav").u8string();
    b.fileName = "b.wav";
    b.fileMtime = 101;
    check(db.addFile(b), "insert second scan row", failures);

    const AudioRecord recA = db.getFileByPath(a.filePath);
    const AudioRecord recB = db.getFileByPath(b.filePath);
    const int64_t sessionId = 7001;
    const int64_t secondSessionId = 7002;
    check(db.resetScanForegroundCompletionSession(sessionId), "reset scan foreground session", failures);
    check(db.resetScanForegroundCompletionSession(secondSessionId), "reset second scan foreground session", failures);
    check(db.seedScanForegroundCompletionRows(sessionId, {recA.id, recB.id}, true, true, true),
          "seed two foreground completion rows", failures);
    check(db.seedScanForegroundCompletionRows(secondSessionId, {recA.id}, true, true, true),
          "seed second session with shared foreground file row", failures);

    ScanForegroundCompletionCounts counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.total == 2, "ledger total starts at 2", failures);
    check(counts.miniUnresolved == 2, "mini unresolved starts at 2", failures);
    check(counts.coverUnresolved == 2, "cover unresolved starts at 2", failures);
    check(counts.metadataUnresolved == 2, "metadata unresolved starts at 2", failures);

    check(db.markScanForegroundMiniTerminal(sessionId, recA.id, ScanForegroundTerminalState::Cached, ""),
          "mark first mini cached", failures);
    check(db.markScanForegroundCoverTerminal(sessionId, recA.id, ScanForegroundTerminalState::Resolved, ""),
          "mark first cover resolved", failures);
    counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.pendingFiles == 2 && counts.metadataUnresolved == 2,
          "foreground pending-files gate does not clear until hidden metadata is terminal",
          failures);
    check(db.markScanForegroundMetadataTerminal(sessionId, recA.id, ScanForegroundTerminalState::Resolved, ""),
          "mark first metadata resolved", failures);
    counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.pendingFiles == 1,
          "one file is ready only after mini cover and metadata are terminal",
          failures);
    ScanForegroundCompletionCounts secondCounts = db.getScanForegroundCompletionCounts(secondSessionId);
    check(secondCounts.miniUnresolved == 1 &&
              secondCounts.coverUnresolved == 1 &&
              secondCounts.metadataUnresolved == 1,
          "session-scoped mark leaves shared file unresolved in the second session",
          failures);

    check(db.markScanForegroundMiniTerminal(sessionId, recB.id, ScanForegroundTerminalState::Failed, "decode_failed"),
          "mark second mini failed terminal", failures);
    check(db.markScanForegroundCoverTerminal(sessionId, recB.id, ScanForegroundTerminalState::NoSource, "no_cover"),
          "mark second cover no-source terminal", failures);
    check(db.markScanForegroundMetadataTerminal(sessionId, recB.id, ScanForegroundTerminalState::NoSource, "metadata_no_source"),
          "mark second metadata no-source terminal", failures);

    counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.miniUnresolved == 0, "mini unresolved reaches zero", failures);
    check(counts.coverUnresolved == 0, "cover unresolved reaches zero", failures);
    check(counts.metadataUnresolved == 0, "metadata unresolved reaches zero", failures);
    check(counts.miniTerminal == 2, "mini terminal count reaches total", failures);
    check(counts.coverTerminal == 2, "cover terminal count reaches total", failures);
    check(counts.metadataTerminal == 2, "metadata terminal count reaches total", failures);
    check(counts.failureTerminal == 3, "failure/no-source terminal count is visible", failures);

    check(db.seedScanForegroundCompletionRows(sessionId, {recA.id, recB.id}, true, true, true),
          "reseeding foreground rows preserves terminal ledger states", failures);
    counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.miniUnresolved == 0 &&
              counts.coverUnresolved == 0 &&
              counts.metadataUnresolved == 0,
          "reseeding already terminal rows does not reset unresolved counts",
          failures);
    check(counts.failureTerminal == 3,
          "reseeding already terminal rows does not erase failure/no-source classifications",
          failures);

    check(db.markScanForegroundMiniTerminal(sessionId, recA.id, ScanForegroundTerminalState::Failed, "late_decode_failed"),
          "repeated mini terminal mark is accepted as idempotent", failures);
    check(db.markScanForegroundCoverTerminal(sessionId, recA.id, ScanForegroundTerminalState::Failed, "late_cover_failed"),
          "repeated cover terminal mark is accepted as idempotent", failures);
    check(db.markScanForegroundMetadataTerminal(sessionId, recA.id, ScanForegroundTerminalState::Failed, "late_metadata_failed"),
          "repeated metadata terminal mark is accepted as idempotent", failures);
    counts = db.getScanForegroundCompletionCounts(sessionId);
    check(counts.failureTerminal == 3,
          "repeated terminal marks do not overwrite existing successful terminal states",
          failures);

    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testCancelledScanRollsBackCommittedRowsAndQueueDebt() {
    int failures = 0;
    const fs::path root = makeTempRoot("cancelled_scan_rollback");
    const fs::path dbPath = root / "cancelled_scan_rollback.db";
    writeSilentMonoWav(root / "stall_one.wav", 8000, 12000);
    writeSilentMonoWav(root / "stall_two.wav", 8000, 12000);
    writeSilentMonoWav(root / "stall_three.wav", 8000, 12000);

    Database db;
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open db: " << db.getLastError() << "\n";
        fs::remove_all(root);
        return 1;
    }

    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 17);

    std::atomic<bool> cancelFlag{false};
    ScanStats stats;
    std::thread worker([&]() {
        stats = db.scanDirectoryEx(root.u8string(),
                                   true,
                                   false,
                                   false,
                                   nullptr,
                                   &cancelFlag,
                                   1,
                                   /*completeImport=*/false,
                                   /*enqueueExtraction=*/true,
                                   &queue,
                                   dbPath.u8string(),
                                   17);
    });

    bool sawPartialCommit = false;
    for (int attempt = 0; attempt < 80; ++attempt) {
        if (querySingleInt(dbPath.u8string(), "SELECT COUNT(*) FROM audio_files", -1) > 0) {
            sawPartialCommit = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    check(sawPartialCommit,
          "cancelled scan test observes a committed partial row before triggering rollback",
          failures);

    cancelFlag.store(true, std::memory_order_release);
    worker.join();

    check(stats.added == 0 && stats.updated == 0 && stats.removed == 0 && stats.ingested == 0,
          "cancelled scan reports zero committed row counts after rollback",
          failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM audio_files", -1) == 0,
          "cancelled scan rollback removes partially imported audio rows",
          failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM waveforms_db.waveforms", -1) == 0,
          "cancelled scan rollback removes partially imported waveform rows",
          failures);
    check(querySingleInt(db.db(), "SELECT COUNT(*) FROM backfill_pending", -1) == 0,
          "cancelled scan rollback removes durable backfill debt",
          failures);

    const auto snapshot = queue.snapshot();
    check(snapshot.byKind[static_cast<int>(aura::BackfillJobKind::CoverResolveAndThumb)] == 0 &&
              snapshot.byKind[static_cast<int>(aura::BackfillJobKind::WaveformL1Overview)] == 0 &&
              snapshot.byKind[static_cast<int>(aura::BackfillJobKind::MetadataRefresh)] == 0,
          "cancelled scan rollback clears queued runtime backfill jobs",
          failures);

    queue.shutdown();
    db.close();
    removeDbArtifacts(dbPath);
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

static int testUnchangedFullScanWithConcurrentCacheWrite(bool cached) {
    int failures = 0;
    const fs::path root = makeTempRoot(cached ? "rescan_cached_concurrent_write"
                                            : "rescan_missing_concurrent_write");
    const fs::path audioRoot = root / "audio";
    fs::create_directories(audioRoot);
    for (int index = 0; index < 51; ++index) {
        writeSilentMonoWav(audioRoot / ("voice-" + std::to_string(index) + ".wav"));
    }
    Database db;
    const fs::path dbPath = root / "library.db";
    if (!db.open(dbPath.u8string())) {
        std::cerr << "FAIL: open rescan fixture: " << db.getLastError() << '\n';
        return 1;
    }
    Database writer;
    if (!writer.open(dbPath.u8string())) {
        std::cerr << "FAIL: open concurrent writer: " << writer.getLastError() << '\n';
        return 1;
    }
    const auto initial = db.scanDirectoryEx(audioRoot.u8string(), true, false, false,
                                            nullptr, nullptr, 1, false, false);
    check(initial.added == 51, "seed previously scanned audio files", failures);
    const auto records = db.searchFiles(SearchFilter{}, 100, 0);
    for (const auto& record : records) {
        if (cached) {
            check(db.saveWaveformByPath(record.filePath,
                  std::vector<float>(AppState::WAVEFORM_MINI_PEAKS, 0.2f), -18.0f, 1),
                  "seed cached mini", failures);
        }
        check(db.upsertWaveformCacheStateByPath(record.filePath, cached ? "done" : "pending",
              "", 0, WaveformExtractor::BuildCacheKey(record.filePath, record.fileSize, record.fileMtime)),
              "seed existing waveform state", failures);
    }
    aura::BackfillQueue queue;
    queue.onDbOpened(dbPath.u8string(), 31);
    constexpr int64_t session = 57;
    bool wrote = false;
    const auto stats = db.scanDirectoryEx(audioRoot.u8string(), true, false, false,
        [&](int current, int, const std::string&, bool committed) {
            if (current != 50 || committed || wrote) return;
            // A real second connection commits between scan reads and the next
            // completion write, just like the visible waveform worker.
            const int rc = sqlite3_exec(writer.db(),
                "UPDATE waveforms_db.waveforms SET updated_at = updated_at + 1;"
                "INSERT OR REPLACE INTO app_meta(key, value) VALUES('concurrent_scan_test', '1');",
                nullptr, nullptr, nullptr);
            check(rc == SQLITE_OK, "concurrent cache writer commits", failures);
            wrote = rc == SQLITE_OK;
        }, nullptr, 1, false, true, &queue, dbPath.u8string(), 31, session);
    check(wrote, "rescan exercised concurrent cache update", failures);
    for (const auto& error : stats.errorMessages) std::cerr << error << '\n';
    check(stats.errors == 0, "unchanged rescan accepts completion writes after concurrent update", failures);
    const auto counts = db.getScanForegroundCompletionCounts(session);
    check(counts.total == 51, "all unchanged files enter the completion ledger", failures);
    check(cached ? counts.miniTerminal == 51 : counts.miniUnresolved == 51,
          "cache reuse or missing mini work is recorded for every file", failures);
    queue.shutdown();
    writer.close();
    db.close();
    std::error_code ec;
    fs::remove_all(root, ec);
    return failures;
}

int main(int argc, char** argv) {
    std::cout << std::unitbuf;
    std::cout << "=== Scan/Waveform Cache Contract Tests ===\n";
    if (argc == 2 && std::string(argv[1]) == "--remove-root-registrations") {
        return testRemoveFolderRootRegistrations() == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--concurrent-rescan") {
        return testUnchangedFullScanWithConcurrentCacheWrite(false) +
               testUnchangedFullScanWithConcurrentCacheWrite(true) == 0 ? 0 : 1;
    }
    if (argc == 2 && std::string(argv[1]) == "--missing-root")
        return testMissingScanRootReportsPathFailure() == 0 ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--failure-writer")
        return testWaveformFailureWriterKeepsUiConnectionIndependent() == 0 ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--read-only-folder-index")
        return testReadOnlyFolderHierarchyFromIndexFallsBackWhenStale() == 0 ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--read-only-missing-folder-index")
        return testReadOnlyFolderHierarchyFromIndexFallsBackWhenUnavailable() == 0 ? 0 : 1;
    if (argc == 2 && std::string(argv[1]) == "--watcher-refresh-counts")
        return testWatcherRefreshKeepsIndexedCountsInSync() == 0 ? 0 : 1;

    int failures = 0;
    std::cout << "-- testWpk2PeakEnvelopeCodecRoundTripsStereo\n";
    failures += testWpk2PeakEnvelopeCodecRoundTripsStereo();
    std::cout << "-- testWpk2PeakEnvelopeCodecRejectsMalformedAndLegacyCollision\n";
    failures += testWpk2PeakEnvelopeCodecRejectsMalformedAndLegacyCollision();
    std::cout << "-- testWpk2PeakEnvelopeCodecPreservesQuietTail\n";
    failures += testWpk2PeakEnvelopeCodecPreservesQuietTail();
    std::cout << "-- testScanPrecomputeWritesCompleteWaveformCache\n";
    failures += testScanPrecomputeWritesCompleteWaveformCache();
    failures += testMissingScanRootReportsPathFailure();
    std::cout << "-- testCompleteImportSkipsPersistentDetailForOverFiveMinutes\n";
    failures += testCompleteImportSkipsPersistentDetailForOverFiveMinutes();
    std::cout << "-- testScanStatsReportIngestSummary\n";
    failures += testScanStatsReportIngestSummary();
    std::cout << "-- testScanCollectsUppercaseExtensions";
    failures += testScanCollectsUppercaseExtensions();
    std::cout << "-- testMultiFolderScanProgressAggregatesLocalCallbacks\n";
    failures += testMultiFolderScanProgressAggregatesLocalCallbacks();
    std::cout << "-- testCompleteWaveformExtractionReturnsAllScanArtifacts\n";
    failures += testCompleteWaveformExtractionReturnsAllScanArtifacts();
    std::cout << "-- testWaveformExtractionUnicodePathRejectsEmbeddedNul\n";
    failures += testWaveformExtractionUnicodePathRejectsEmbeddedNul();
    std::cout << "-- testFullImportRescanKeepsMissingDetailEligible\n";
    failures += testFullImportRescanKeepsMissingDetailEligible();
    std::cout << "-- testFullImportRescanRepairsDoneRowWithMissingMiniBlob\n";
    failures += testFullImportRescanRepairsDoneRowWithMissingMiniBlob();
    std::cout << "-- testCompleteImportUsesBackgroundFolderCoverDiscovery\n";
    failures += testCompleteImportUsesBackgroundFolderCoverDiscovery();
    std::cout << "-- testCompleteImportWritesFolderCoverThumb\n";
    failures += testCompleteImportWritesFolderCoverThumb();
    std::cout << "-- testFastImportDefersCoverAndWaveformCaches\n";
    failures += testFastImportDefersCoverAndWaveformCaches();
    std::cout << "-- testWaveformPurgeApis\n";
    failures += testWaveformPurgeApis();
    std::cout << "-- testCompleteDetailCacheDoesNotRequireRms\n";
    failures += testCompleteDetailCacheDoesNotRequireRms();
    std::cout << "-- testStereoDetailCacheDoesNotRequireRms\n";
    failures += testStereoDetailCacheDoesNotRequireRms();
    std::cout << "-- testWpk2DetailCacheReadsAndDoesNotRebuild\n";
    failures += testWpk2DetailCacheReadsAndDoesNotRebuild();
    std::cout << "-- testMalformedWpk2ChannelMetadataReentersRebuild\n";
    failures += testMalformedWpk2ChannelMetadataReentersRebuild();
    std::cout << "-- testWpk2DetailWriterDefaultsOnAndCanBeDisabled\n";
    failures += testWpk2DetailWriterDefaultsOnAndCanBeDisabled();
    std::cout << "-- testIncompleteDetailCacheStillRebuildsWithoutRms\n";
    failures += testIncompleteDetailCacheStillRebuildsWithoutRms();
    std::cout << "-- testMiniWaveformDerivesFromDetailWhenMiniCacheMissing\n";
    failures += testMiniWaveformDerivesFromDetailWhenMiniCacheMissing();
    std::cout << "-- testMiniWaveformDerivesFromMaxDetailWhenMinMissing\n";
    failures += testMiniWaveformDerivesFromMaxDetailWhenMinMissing();
    std::cout << "-- testLongWavMiniPreservesNonCenterTransient\n";
    failures += testLongWavMiniPreservesNonCenterTransient();
    std::cout << "-- testWaveformRebuildTaskCursorAndBatchSave\n";
    failures += testWaveformRebuildTaskCursorAndBatchSave();
    std::cout << "-- testIncrementalWaveformRebuildPersistsPendingDetail\n";
    failures += testIncrementalWaveformRebuildPersistsPendingDetail();
    std::cout << "-- testWaveformRebuildCountsMissingMiniAndDetailOnce\n";
    failures += testWaveformRebuildCountsMissingMiniAndDetailOnce();
    std::cout << "-- testFillMissingWaveformSkipsFailedMiniDebt\n";
    failures += testFillMissingWaveformSkipsFailedMiniDebt();
    std::cout << "-- testWaveformRebuildIgnoresLegacyMainMiniWhenSidecarMissing\n";
    failures += testWaveformRebuildIgnoresLegacyMainMiniWhenSidecarMissing();
    std::cout << "-- testWaveformRebuildExactTotalsIgnoreFolderIndexCache\n";
    failures += testWaveformRebuildExactTotalsIgnoreFolderIndexCache();
    std::cout << "-- testWaveformCacheVersionMigrationKeepsRmsData\n";
    failures += testWaveformCacheVersionMigrationKeepsRmsData();
    std::cout << "-- testRemoveMissingDeletesWaveformRows\n";
    failures += testRemoveMissingDeletesWaveformRows();
    std::cout << "-- testRemoveFolderSubtreeFromDbKeepsDiskFilesByDefault\n";
    failures += testRemoveFolderSubtreeFromDbKeepsDiskFilesByDefault();
    failures += testRemoveFolderRootRegistrations();
#ifdef _WIN32
    std::cout << "-- testRemoveDriveRootSubtreeCleansHiddenIndexedRows\n";
    failures += testRemoveDriveRootSubtreeCleansHiddenIndexedRows();
    std::cout << "-- testRemoveFolderSubtreeMatchesLegacyCaseFolderPaths\n";
    failures += testRemoveFolderSubtreeMatchesLegacyCaseFolderPaths();
    std::cout << "-- testRemoveFolderAncestorSubtreeMatchesLegacyCaseDescendants\n";
    failures += testRemoveFolderAncestorSubtreeMatchesLegacyCaseDescendants();
#endif
    std::cout << "-- testRemoveFolderSubtreeSkipsMissingLegacyBackfillTable\n";
    failures += testRemoveFolderSubtreeSkipsMissingLegacyBackfillTable();
    std::cout << "-- testRemoveFolderSubtreeLeavesPackageCompactable\n";
    failures += testRemoveFolderSubtreeLeavesPackageCompactable();
    std::cout << "-- testRemoveFolderSubtreeRecoversMalformedFtsIndexes\n";
    failures += testRemoveFolderSubtreeRecoversMalformedFtsIndexes();
    std::cout << "-- testRemoveFolderSubtreeReportsUnrecoverableIndexDamage" << std::endl;
    failures += testRemoveFolderSubtreeReportsUnrecoverableIndexDamage();
    std::cout << "-- testRemoveFolderSubtreeDeleteFailureReportsReadableError";
    failures += testRemoveFolderSubtreeDeleteFailureReportsReadableError();
    std::cout << "-- testPilotFolderHierarchyKeepsNestedRootsTogether\n";
    failures += testPilotFolderHierarchyKeepsNestedRootsTogether();
    std::cout << "-- testFolderHierarchyFromIndexRepairsStaleIndex\n";
    failures += testFolderHierarchyFromIndexRepairsStaleIndex();
    std::cout << "-- testReadOnlyFolderHierarchyFromIndexFallsBackWhenStale\n";
    failures += testReadOnlyFolderHierarchyFromIndexFallsBackWhenStale();
    std::cout << "-- testReadOnlyFolderHierarchyFromIndexFallsBackWhenUnavailable\n";
    failures += testReadOnlyFolderHierarchyFromIndexFallsBackWhenUnavailable();
    std::cout << "-- testClearWaveformCacheByFolderUsesCanonicalFolderPath\n";
    failures += testClearWaveformCacheByFolderUsesCanonicalFolderPath();
    std::cout << "-- testExternalWaveformCacheStillWorksOutsideLibraryRoots\n";
    failures += testExternalWaveformCacheStillWorksOutsideLibraryRoots();
    std::cout << "-- testRemoveFolderSubtreeFromDbCanDeleteDiskFiles\n";
    failures += testRemoveFolderSubtreeFromDbCanDeleteDiskFiles();
    std::cout << "-- testRemoveSingleFileInvalidatesCountAndFolderIndex\n";
    failures += testRemoveSingleFileInvalidatesCountAndFolderIndex();
    std::cout << "-- testWatcherRefreshKeepsIndexedCountsInSync\n";
    failures += testWatcherRefreshKeepsIndexedCountsInSync();
    std::cout << "-- testScanWriteInfrastructureFailureCountsDiscoveredFiles\n";
    failures += testScanWriteInfrastructureFailureCountsDiscoveredFiles();
    failures += testScanStatsKeepCategoriesWhenDetailsAreCapped();
    failures += testScanImportsUnicodeNamesAndReportsUndersizedFile();
    failures += testScanWriteFailureDoesNotRecountTerminalFailure();
    failures += testScanWriteFailureKeepsQueuedTerminalReasons();
    failures += testScanWriteFailureDrainsQueuedTerminalReasons();
    failures += testScanDoesNotWriteWhenEveryFileIsTerminal();
    std::cout << "-- testScanBatchRetriesWhenDatabaseIsTemporarilyLocked\n";
    failures += testScanBatchRetriesWhenDatabaseIsTemporarilyLocked();
    std::cout << "-- testWaveformFailureWriterKeepsUiConnectionIndependent\n";
    failures += testWaveformFailureWriterKeepsUiConnectionIndependent();
    std::cout << "-- testScanBatchFailsFastWhenDatabaseLockPersists\n";
    failures += testScanBatchFailsFastWhenDatabaseLockPersists();
    std::cout << "-- testSlowScanWorkerDoesNotDropCompletedResultAfterStallWarning\n";
    failures += testSlowScanWorkerDoesNotDropCompletedResultAfterStallWarning();
    std::cout << "-- testFastScanQueuesWaveformBackfillWhenRequested\n";
    failures += testFastScanQueuesWaveformBackfillWhenRequested();
    std::cout << "-- testFastScanWaveformBackfillPrioritizesShortFiles\n";
    failures += testFastScanWaveformBackfillPrioritizesShortFiles();
    std::cout << "-- testFastScanPendingPreservesExistingWaveformBlobs\n";
    failures += testFastScanPendingPreservesExistingWaveformBlobs();
    std::cout << "-- testFastScanReusesMiniCacheWithoutMainDetailInHighSpeedMode\n";
    failures += testFastScanReusesMiniCacheWithoutMainDetailInHighSpeedMode();
    std::cout << "-- testFastScanRescanRequeuesExistingPendingMiniCacheDebt\n";
    failures += testFastScanRescanRequeuesExistingPendingMiniCacheDebt();
    std::cout << "-- testFastScanRescanIgnoresLegacyMainMiniWhenSidecarMissing\n";
    failures += testFastScanRescanIgnoresLegacyMainMiniWhenSidecarMissing();
    std::cout << "-- testFastScanMarksDurableWaveformBackfillWhenQueueSnapshotUnavailable\n";
    failures += testFastScanMarksDurableWaveformBackfillWhenQueueSnapshotUnavailable();
    std::cout << "-- testCompleteImportStillRequiresMainDetailForHighSpeedMode\n";
    failures += testCompleteImportStillRequiresMainDetailForHighSpeedMode();
    std::cout << "-- testFastScanDefersMetadataToBackfillWorker\n";
    failures += testFastScanDefersMetadataToBackfillWorker();
    std::cout << "-- testFastScanDoesNotQueueWaveformBackfillWhenDisabled\n";
    failures += testFastScanDoesNotQueueWaveformBackfillWhenDisabled();
    std::cout << "-- testScanForegroundCompletionLedgerCounts\n";
    failures += testScanForegroundCompletionLedgerCounts();
    std::cout << "-- testUnchangedFullScanWithConcurrentCacheWrite\n";
    failures += testUnchangedFullScanWithConcurrentCacheWrite(false);
    failures += testUnchangedFullScanWithConcurrentCacheWrite(true);
    std::cout << "-- testCancelledScanRollsBackCommittedRowsAndQueueDebt\n";
    failures += testCancelledScanRollsBackCommittedRowsAndQueueDebt();
    std::cout << "-- testCancelledDriveRootScanKeepsCommittedRowsAndFolderTree\n";
    failures += testCancelledDriveRootScanKeepsCommittedRowsAndFolderTree();
    std::cout << "-- testRolledBackDriveRootScanKeepsLibraryRootInFolderTree\n";
    failures += testRolledBackDriveRootScanKeepsLibraryRootInFolderTree();
    std::cout << "-- testLibraryRootBrowsesIndexedFolders\n";
    failures += testLibraryRootBrowsesIndexedFolders();
    std::cout << "-- testCoverWallIgnoresStaleOrphanRegistryRows\n";
    failures += testCoverWallIgnoresStaleOrphanRegistryRows();

    if (failures != 0) {
        std::cerr << "FAIL: " << failures << " assertion(s)\n";
        return 1;
    }

    std::cout << "PASS\n";
    return 0;
}
