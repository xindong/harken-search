#include "SimilarityIndexer.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <thread>
namespace HarkenSearch {
namespace {
struct SimilarityWorkerGroup {
    std::condition_variable& ready;
    std::atomic<bool> stopping{false};
    std::vector<std::thread> threads;

    ~SimilarityWorkerGroup() {
        stopping.store(true);
        ready.notify_all();
        for (auto& thread : threads) thread.join();
    }
};

void RecordSimilarityOutcome(SimilarityAnalysisStore& store, const SimilarityFile& file, bool modelReady,
                             bool analyzed, SimilarityIndexFailure failure, SimilarityAnalysisEntry& entry,
                             SimilarityIndexResult& result) {
    if (analyzed && store.Publish(entry)) {
        ++result.progress.saved;
        if (modelReady && !entry.hasSemantic) { ++result.progress.failed; result.issues.push_back({file,SimilarityIndexFailure::ModelFailed}); }
        return;
    }
    if (analyzed) failure = SimilarityIndexFailure::SaveFailed;
    // An unreadable/changed source must not continue to look indexed.
    if (failure != SimilarityIndexFailure::SaveFailed) store.Invalidate(file.id);
    ++result.progress.failed; result.issues.push_back({file,failure});
}
} // namespace
bool AnalyzeSimilarityEntry(const SimilarityFile& file, AudioEmbeddingService* model, SimilarityAnalysisEntry& out,
                            SimilarityIndexFailure& failure, const FeatureExtractionCancelCheck& cancel) {
    SimilarityAnalysisEntry entry; entry.file = file; failure = SimilarityIndexFailure::Unreadable;
    if (!ReadSimilarityFileIdentity(file.path,entry.identity,cancel)) return false;
    const auto analysis = AnalyzeSimilarityFile(file.path,cancel);
    if (!analysis.ok) {
        if (analysis.error == FeatureExtractionError::NoSamples) failure = SimilarityIndexFailure::Silent;
        return false;
    }
    entry.acoustic = analysis.analysis;
    if (model && model->IsReady()) {
        auto encoded = model->EncodeFile(file.path,entry.acoustic.activeStart,entry.acoustic.activeSeconds,cancel);
        if (encoded.ok) {
            entry.hasSemantic = true; entry.embedding = encoded.pooled; entry.segments = std::move(encoded.segments);
        } else failure = SimilarityIndexFailure::ModelFailed;
    }
    SimilarityFileIdentity after;
    if (!ReadSimilarityFileIdentity(file.path,after,cancel) || !(after == entry.identity)) {
        failure = SimilarityIndexFailure::AudioChanged; return false;
    }
    out = std::move(entry); return true;
}
SimilarityIndexResult BuildSimilarityIndex(const std::string& path, const std::string& modelDirectory,
    const FeatureExtractionCancelCheck& cancel, const std::function<void(const SimilarityIndexProgress&)>& progress,
    SimilarityIndexScope scope, int concurrency) {
    SimilarityIndexResult result;
    auto cancelled = [&] { return cancel && cancel(); };
    if (cancelled()) { result.cancelled = true; return result; }
    SimilarityAnalysisStore store;
    if (!store.Open(path,cancel)) { result.error = store.Error(); result.cancelled = cancelled(); return result; }
    const int workers = std::clamp(concurrency, 1, kMaxSimilarityConcurrency);
    // Every worker session, including the first, shares one intra-op thread budget.
    const int threadsPerSession = workers > 1 ? std::max(1, 4 / workers) : 4;
    AudioEmbeddingService model; model.Load(modelDirectory,result.modelError,threadsPerSession);
    std::vector<SimilarityFile> files;
    const bool selected = scope == SimilarityIndexScope::ValidateAll
        ? store.Files(files) : store.PendingFiles(files,model.IsReady());
    if (!selected) { result.error = "library_read_failed"; result.cancelled = cancelled(); return result; }
    const bool parallel = workers > 1 && files.size() > 1;
    result.progress.total = int(files.size());
    if (parallel) result.progress.checking = 0;
    if (progress) progress(result.progress);
    if (parallel) {
        std::vector<SimilarityFile> tasks; tasks.reserve(files.size());
        using Clock = std::chrono::steady_clock;
        auto nextProgress = Clock::now();
        for (const auto& file : files) {
            if (cancelled()) {
                result.cancelled = true;
                result.progress.checking.reset();
                return result;
            }
            SimilarityAnalysisEntry previous; SimilarityFileIdentity identity;
            if (store.Load(file.id,previous,false) && (!model.IsReady() || previous.hasSemantic) &&
                ReadSimilarityFileIdentity(file.path,identity,cancel) && identity == previous.identity) {
                ++result.progress.skipped; ++result.progress.completed;
            } else tasks.push_back(file);
            ++*result.progress.checking;
            if (progress) {
                const auto now = Clock::now();
                if (now >= nextProgress) {
                    progress(result.progress);
                    nextProgress = now + std::chrono::milliseconds(200);
                }
            }
        }
        result.progress.checking.reset();
        if (cancelled()) { result.cancelled = true; return result; }
        if (progress) progress(result.progress);
        if (!tasks.empty()) {
            // Each worker owns its ONNX session: no shared model state, and the
            // per-session thread budget stays bounded across the pool.
            std::vector<std::unique_ptr<AudioEmbeddingService>> extraModels;
            const size_t requestedWorkers = std::min(static_cast<size_t>(workers), tasks.size());
            std::vector<AudioEmbeddingService*> pool;
            if (!model.IsReady()) {
                pool.resize(requestedWorkers, nullptr);
            } else {
                pool.push_back(&model);
                while (pool.size() < requestedWorkers) {
                    if (cancelled()) { result.cancelled = true; return result; }
                    auto service = std::make_unique<AudioEmbeddingService>();
                    std::string error;
                    if (!service->Load(modelDirectory,error,threadsPerSession)) break;
                    extraModels.push_back(std::move(service));
                    pool.push_back(extraModels.back().get());
                }
            }
            struct Slot {
                bool analyzed = false;
                SimilarityIndexFailure failure = SimilarityIndexFailure::Unreadable;
                SimilarityAnalysisEntry entry;
            };
            std::vector<std::unique_ptr<Slot>> slots(pool.size());
            std::mutex slotMutex; std::condition_variable slotReady;
            size_t nextTask = 0, consumed = 0, activeAnalyses = 0;
            std::exception_ptr workerFailure;
            SimilarityWorkerGroup group{slotReady};
            const FeatureExtractionCancelCheck workerCancelled = [&] {
                return group.stopping.load() || cancelled();
            };
            for (AudioEmbeddingService* workerModel : pool) {
                group.threads.emplace_back([&, workerModel, workerCancelled] {
                    try {
                        for (;;) {
                            size_t index;
                            {
                                std::unique_lock<std::mutex> lock(slotMutex);
                                while (!group.stopping.load() && nextTask < tasks.size() &&
                                       !(nextTask - consumed < slots.size())) {
                                    slotReady.wait_for(lock,std::chrono::milliseconds(100));
                                }
                                if (group.stopping.load() || nextTask >= tasks.size()) break;
                                index = nextTask++;
                                result.peakOutstandingAnalyses = std::max(result.peakOutstandingAnalyses, nextTask - consumed);
                            }
                            if (workerCancelled()) break;
                            auto slot = std::make_unique<Slot>();
                            {
                                std::lock_guard<std::mutex> lock(slotMutex);
                                result.peakConcurrentAnalyses = std::max(result.peakConcurrentAnalyses, ++activeAnalyses);
                            }
                            slot->analyzed = AnalyzeSimilarityEntry(tasks[index],workerModel,slot->entry,slot->failure,workerCancelled);
                            {
                                std::lock_guard<std::mutex> lock(slotMutex);
                                --activeAnalyses;
                                slots[index % slots.size()] = std::move(slot);
                            }
                            slotReady.notify_all();
                        }
                    } catch (...) {
                        std::lock_guard<std::mutex> lock(slotMutex);
                        if (!workerFailure) workerFailure = std::current_exception();
                        group.stopping.store(true);
                    }
                    slotReady.notify_all();
                });
            }
            for (size_t index = 0; index < tasks.size(); ++index) {
                std::unique_ptr<Slot> slot;
                {
                    std::unique_lock<std::mutex> lock(slotMutex);
                    // The semantic path needs hundreds of milliseconds per file, so a
                    // single short poll must not be read as failure. Wait for the slot
                    // (or a real cancellation) and keep re-checking cancellation.
                    while (!slots[index % slots.size()] && !workerFailure && !cancelled()) {
                        slotReady.wait_for(lock,std::chrono::milliseconds(100));
                    }
                    if (workerFailure) std::rethrow_exception(workerFailure);
                    slot = std::move(slots[index % slots.size()]);
                }
                if (!slot || cancelled()) { result.cancelled = true; break; }
                RecordSimilarityOutcome(store,tasks[index],model.IsReady(),slot->analyzed,slot->failure,slot->entry,result);
                slot.reset();
                {
                    std::lock_guard<std::mutex> lock(slotMutex);
                    ++consumed;
                }
                slotReady.notify_all();
                if (cancelled()) { result.cancelled = true; break; }
                ++result.progress.completed; if (progress) progress(result.progress);
            }
        }
        result.ok = !result.cancelled; return result;
    }
    for (const auto& file : files) {
        if (cancelled()) { result.cancelled = true; return result; }
        SimilarityAnalysisEntry previous;
        SimilarityFileIdentity identity;
        if (store.Load(file.id,previous,false) && (!model.IsReady() || previous.hasSemantic) &&
            ReadSimilarityFileIdentity(file.path,identity,cancel) && identity == previous.identity) {
            ++result.progress.skipped;
        } else {
            SimilarityIndexFailure failure = SimilarityIndexFailure::Unreadable;
            SimilarityAnalysisEntry entry;
            const bool analyzed = AnalyzeSimilarityEntry(file,&model,entry,failure,cancel);
            if (cancelled()) { result.cancelled = true; return result; }
            RecordSimilarityOutcome(store,file,model.IsReady(),analyzed,failure,entry,result);
        }
        ++result.progress.completed; if (progress) progress(result.progress);
    }
    result.ok = true; return result;
}
} // namespace HarkenSearch
