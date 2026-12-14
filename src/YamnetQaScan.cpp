#include "platform/filesystem.h"
#include "YamnetQaScan.h"

#include "nlohmann_json.hpp"
#include "platform/audio_file.h"
#include "platform/file_hash.h"
#include "platform/harken_user_data_layout.h"

#include <onnxruntime_cxx_api.h>
#include <sqlite3.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <limits>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
namespace fs = std::filesystem;
using AudioReader = Platform::AudioFile::MonoFloatReader;
using AudioStatus = Platform::AudioFile::Status;
using Phase = YamnetQaScanGate::Phase;
using Db = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
using Statement = std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)>;
constexpr std::size_t SampleLimit = 60 * 16000;
constexpr std::size_t ClassCount = 521;
constexpr std::size_t EmbeddingSize = 1024;
constexpr char ModelSha256[] = "1510041dce24a2e9e84ec546807ac408ae496da6d1ed41bc3ccba649623f8e19";

bool IsIsolatedPath(const std::string& path) {
    using namespace Platform::HarkenUserData;
    return !path.empty() && !PreviewIsolationRootUtf8().empty() &&
           PreviewIsolationAllowsDataPathUtf8(path);
}

bool SafeIndexFiles(const std::string& path) {
    for (const char* suffix : {"", "-journal", "-wal", "-shm"}) {
        const auto file = path + suffix;
        if (!IsIsolatedPath(file)) return false;
        if (Platform::FileSystem::Exists(file) &&
            (!Platform::FileSystem::ProbeRegularFile(file).isRegularFile ||
             fs::hard_link_count(fs::u8path(file)) != 1)) return false;
    }
    return true;
}

Db OpenDb(const std::string& path, int flags) {
    sqlite3* handle = nullptr;
    const int result = sqlite3_open_v2(path.c_str(), &handle, flags | SQLITE_OPEN_NOMUTEX, nullptr);
    Db connection(handle, sqlite3_close);
    if (result != SQLITE_OK) throw std::runtime_error("sqlite_open_failed");
    sqlite3_busy_timeout(handle, 150);
    return connection;
}

Statement Prepare(sqlite3* db, const char* sql) {
    sqlite3_stmt* handle = nullptr;
    const int result = sqlite3_prepare_v2(db, sql, -1, &handle, nullptr);
    Statement statement(handle, sqlite3_finalize);
    if (result != SQLITE_OK) throw std::runtime_error("sqlite_prepare_failed");
    return statement;
}

bool Next(sqlite3_stmt* statement) {
    const int result = sqlite3_step(statement);
    if (result == SQLITE_ROW) return true;
    if (result == SQLITE_DONE) return false;
    throw std::runtime_error("sqlite_step_failed");
}

bool PinnedModel(const std::string& path) {
    if (!IsIsolatedPath(path) || !Platform::FileSystem::ProbeRegularFile(path).isRegularFile) return false;
    auto hash = Platform::Crypto::ComputeSha256File(path);
    std::transform(hash.hexDigest.begin(), hash.hexDigest.end(), hash.hexDigest.begin(),
                   [](unsigned char value) { return static_cast<char>(std::tolower(value)); });
    return hash.status == Platform::Crypto::FileHashStatus::Success && hash.hexDigest == ModelSha256;
}

struct Result {
    std::array<float, EmbeddingSize> embedding{};
    std::string labels;
};

template<std::size_t Width>
std::array<float, Width> MeanFrames(const Ort::Value& result) {
    const auto info = result.GetTensorTypeAndShapeInfo();
    const auto shape = info.GetShape();
    if (info.GetElementType() != ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT ||
        shape.size() != 2 || shape[0] <= 0 || shape[1] != static_cast<int64_t>(Width)) {
        throw std::runtime_error("model_output_shape_mismatch");
    }
    const auto* samples = result.GetTensorData<float>();
    const auto frames = static_cast<std::size_t>(shape[0]);
    std::array<float, Width> average{};
    for (std::size_t frame = 0; frame < frames; ++frame) {
        for (std::size_t feature = 0; feature < Width; ++feature) {
            average[feature] += samples[frame * Width + feature] / static_cast<float>(frames);
        }
    }
    if (std::any_of(average.begin(), average.end(), [](float value) { return !std::isfinite(value); })) {
        throw std::runtime_error("model_output_not_finite");
    }
    return average;
}

Result Analyze(Ort::Session& model, std::vector<float>& audio) {
    auto memory = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
    const auto count = static_cast<int64_t>(audio.size());
    auto input = Ort::Value::CreateTensor<float>(memory, audio.data(), audio.size(), &count, 1);
    constexpr const char* inputName = "waveform";
    constexpr const char* outputNames[] = {"output_0", "output_1"};
    auto outputs = model.Run(Ort::RunOptions{nullptr}, &inputName, &input, 1, outputNames, 2);
    const auto classes = MeanFrames<ClassCount>(outputs.at(0));
    Result result;
    result.embedding = MeanFrames<EmbeddingSize>(outputs.at(1));
    std::array<unsigned, ClassCount> order{};
    for (unsigned index = 0; index < order.size(); ++index) order[index] = index;
    std::partial_sort(order.begin(), order.begin() + 5, order.end(),
                      [&](unsigned left, unsigned right) { return classes[left] > classes[right]; });
    auto labels = nlohmann::json::array();
    for (std::size_t rank = 0; rank < 5; ++rank) {
        labels.push_back({order[rank], classes[order[rank]]});
    }
    result.labels = labels.dump();
    return result;
}
}

YamnetQaScan::~YamnetQaScan() { Shutdown(); }

void YamnetQaScan::Update(const std::string& library, bool foregroundBusy) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gate_.ObserveLibrary(library);
        gate_.SetForegroundBusy(foregroundBusy);
        snapshot_.foregroundBusy = foregroundBusy;
    }
    changed_.notify_all();
}

void YamnetQaScan::SetEnabled(bool enabled) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gate_.SetEnabled(enabled);
    }
    changed_.notify_all();
}

bool YamnetQaScan::Start(const std::string& library) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (gate_.Active() || !gate_.Enabled() || !IsIsolatedPath(library)) return false;
    if (worker_.joinable()) worker_.join();
    if (!gate_.TryStart(library)) return false;
    const bool foregroundBusy = snapshot_.foregroundBusy;
    snapshot_ = {};
    snapshot_.foregroundBusy = foregroundBusy;
    try {
        worker_ = std::thread(&YamnetQaScan::Run, this, library);
    } catch (const std::exception& error) {
        snapshot_.error = error.what();
        gate_.Finish(Phase::Failed);
        return false;
    }
    return true;
}

bool YamnetQaScan::Pause(bool paused) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool accepted = gate_.SetPaused(paused);
    changed_.notify_all();
    return accepted;
}

void YamnetQaScan::Cancel() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        gate_.Cancel();
    }
    changed_.notify_all();
}

void YamnetQaScan::Shutdown() {
    SetEnabled(false);
    if (worker_.joinable()) worker_.join();
}

YamnetQaScan::Snapshot YamnetQaScan::GetSnapshot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto snapshot = snapshot_;
    snapshot.enabled = gate_.Enabled();
    snapshot.phase = gate_.CurrentPhase();
    return snapshot;
}

bool YamnetQaScan::WaitForBackground() {
    std::unique_lock<std::mutex> lock(mutex_);
    changed_.wait(lock, [&] { return gate_.CanProcess() || gate_.Cancelled(); });
    return !gate_.Cancelled();
}

void YamnetQaScan::Run(const std::string& library) noexcept {
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
    const auto scan = [&] {
        if (!WaitForBackground()) return;
        const auto modelPath = Platform::HarkenUserData::PreviewIsolationRootUtf8() + "/qa-yamnet/yamnet.onnx";
        const auto indexPath = library + ".yamnet-qa-v1.db";
        if (!PinnedModel(modelPath)) throw std::runtime_error("missing_or_unverified_qa_model");
        if (!IsIsolatedPath(library) || !SafeIndexFiles(indexPath)) {
            throw std::runtime_error("qa_index_isolation_required");
        }
        if (!WaitForBackground()) return;
        Ort::Env environment(ORT_LOGGING_LEVEL_ERROR, "yamnet-qa");
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(2);
        options.SetInterOpNumThreads(1);
        options.SetExecutionMode(ORT_SEQUENTIAL);
        options.AddConfigEntry("session.intra_op.allow_spinning", "0");
        options.AddConfigEntry("session.inter_op.allow_spinning", "0");
        Ort::Session model(environment, fs::u8path(modelPath).c_str(), options);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            snapshot_.modelSessions = 1;
        }
        if (!WaitForBackground()) return;
        auto source = OpenDb(library, SQLITE_OPEN_READONLY);
        auto index = OpenDb(indexPath, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
        if (sqlite3_exec(index.get(),
            "CREATE TABLE IF NOT EXISTS qa_results(file_path TEXT PRIMARY KEY,bytes INTEGER NOT NULL,"
            "modified INTEGER NOT NULL,samples INTEGER NOT NULL,labels TEXT NOT NULL,embedding BLOB NOT NULL)",
            nullptr, nullptr, nullptr) != SQLITE_OK) {
            throw std::runtime_error("qa_index_schema_failed");
        }
        auto rows = Prepare(source.get(), "SELECT id,file_path FROM audio_files "
            "WHERE id>?1 AND lower(substr(file_path,-4))='.wav' ORDER BY id LIMIT 64");
        auto exists = Prepare(index.get(), "SELECT 1 FROM qa_results WHERE file_path=?1 AND bytes=?2 AND modified=?3");
        auto save = Prepare(index.get(), "INSERT INTO qa_results VALUES(?1,?2,?3,?4,?5,?6) "
            "ON CONFLICT(file_path) DO UPDATE SET bytes=excluded.bytes, modified=excluded.modified, "
            "samples=excluded.samples, labels=excluded.labels, embedding=excluded.embedding");
        sqlite3_int64 position = (std::numeric_limits<sqlite3_int64>::min)();
        std::vector<std::string> page;
        std::vector<float> audio(SampleLimit);
        for (;;) {
            if (!WaitForBackground()) return;
            sqlite3_bind_int64(rows.get(), 1, position);
            page.clear();
            while (Next(rows.get())) {
                position = sqlite3_column_int64(rows.get(), 0);
                const auto* text = sqlite3_column_text(rows.get(), 1);
                if (text) page.emplace_back(reinterpret_cast<const char*>(text));
            }
            sqlite3_reset(rows.get());
            if (page.empty()) return;
            for (const auto& file : page) {
                if (!WaitForBackground()) return;
                const auto info = Platform::FileSystem::ProbeRegularFile(file);
                if (!IsIsolatedPath(file) || !info.isRegularFile || !info.sizeAvailable) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++snapshot_.failed;
                    continue;
                }
                const auto bytes = static_cast<sqlite3_int64>(info.sizeBytes);
                const auto modified = Platform::FileSystem::LastWriteTimeUnixSeconds(file);
                if (bytes < 0 || modified <= 0) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++snapshot_.failed;
                    continue;
                }
                const auto bindIdentity = [&](sqlite3_stmt* statement) {
                    sqlite3_bind_text(statement, 1, file.c_str(), -1, SQLITE_TRANSIENT);
                    sqlite3_bind_int64(statement, 2, bytes);
                    sqlite3_bind_int64(statement, 3, modified);
                };
                bindIdentity(exists.get());
                const bool alreadyIndexed = Next(exists.get());
                sqlite3_reset(exists.get());
                if (alreadyIndexed) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++snapshot_.skipped;
                    continue;
                }
                AudioReader reader;
                const auto opened = reader.Open(file,
                    Platform::AudioFile::LegacyWindowsPathPolicy::KeyPermissiveUtf8CanonicalPrefix,
                    Platform::AudioFile::MonoSampleRate::Hz16000);
                audio.resize(SampleLimit);
                std::size_t decoded = 0;
                bool valid = opened == AudioStatus::Ok;
                while (valid && decoded < SampleLimit) {
                    if (!WaitForBackground()) return;
                    const auto count = (std::min)(SampleLimit - decoded, std::size_t{16384});
                    const auto read = reader.Read(audio.data() + decoded, count);
                    decoded += static_cast<std::size_t>(read.framesRead);
                    if (read.status == AudioStatus::EndOfFile) break;
                    valid = read.status == AudioStatus::Ok && read.framesRead != 0;
                }
                reader.Close();
                if (!valid || decoded == 0) {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++snapshot_.failed;
                    continue;
                }
                if (!WaitForBackground()) return;
                audio.resize(decoded);
                auto result = Analyze(model, audio);
                if (!WaitForBackground()) return;
                bindIdentity(save.get());
                sqlite3_bind_int64(save.get(), 4, static_cast<sqlite3_int64>(decoded));
                sqlite3_bind_text(save.get(), 5, result.labels.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_blob(save.get(), 6, result.embedding.data(),
                                  static_cast<int>(sizeof(result.embedding)), SQLITE_TRANSIENT);
                Next(save.get());
                sqlite3_reset(save.get());
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    ++snapshot_.indexed;
                }
            }
        }
    };
    std::string failure;
    try {
        scan();
    } catch (const std::exception& error) {
        failure = error.what();
    } catch (...) {
        failure = "unknown_scan_error";
    }
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    std::lock_guard<std::mutex> lock(mutex_);
    snapshot_.modelSessions = 0;
    snapshot_.error = std::move(failure);
    gate_.Finish(snapshot_.error.empty() ? Phase::Completed : Phase::Failed);
}