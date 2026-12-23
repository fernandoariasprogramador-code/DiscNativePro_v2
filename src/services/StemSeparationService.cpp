#include "StemSeparationService.h"
#include "PerfMonitor.h"
#include <juce_events/juce_events.h>
#include <array>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

std::atomic<int> StemSeparationService::modelAvailable { 0 };
std::atomic<bool> StemSeparationService::audioPlaybackActive { false };

namespace
{
constexpr double kIdleReleaseMs = 30000.0;

struct ExpectedSpleeterModel
{
    const char* stemName;
    const char* fileName;
    const char* url;
    juce::int64 expectedBytes;
};

constexpr std::array<ExpectedSpleeterModel, 4> kExpectedFp16Models {{
    { "Vocals", "vocals.wide.fp16.onnx", "https://huggingface.co/Best-Practice/spleeter-4stems-onnx/resolve/main/vocals.wide.fp16.onnx", 19681064 },
    { "Drums",  "drums.wide.fp16.onnx",  "https://huggingface.co/Best-Practice/spleeter-4stems-onnx/resolve/main/drums.wide.fp16.onnx",  19681063 },
    { "Bass",   "bass.wide.fp16.onnx",   "https://huggingface.co/Best-Practice/spleeter-4stems-onnx/resolve/main/bass.wide.fp16.onnx",   19681062 },
    { "Other",  "other.wide.fp16.onnx",  "https://huggingface.co/Best-Practice/spleeter-4stems-onnx/resolve/main/other.wide.fp16.onnx",  19681063 }
}};

juce::File userSpleeterModelsDir()
{
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
#if JUCE_MAC
        .getChildFile("Application Support/DiscNativePro/models/spleeter4");
#else
        .getChildFile("DiscNativePro/models/spleeter4");
#endif
}

void deleteLegacyStemDirIfPresent(const juce::File& dir)
{
    if (dir.isDirectory())
        dir.deleteRecursively();
}
} // namespace

StemSeparationService& StemSeparationService::getInstance()
{
    static StemSeparationService instance;
    return instance;
}

StemSeparationService::StemSeparationService()
    : juce::Thread("StemSeparation"), engine(std::make_unique<SpleeterStemEngine>())
{
    juce::Thread::launch([]()
    {
        cleanupLegacyDiskStemCaches();
    });
    startThread(juce::Thread::Priority::background);
}

StemSeparationService::~StemSeparationService()
{
    shutdown();
}

void StemSeparationService::cleanupLegacyDiskStemCaches()
{
    const auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
#if JUCE_MAC
    const auto base = appData.getChildFile("Application Support/DiscNativePro");
    deleteLegacyStemDirIfPresent(base.getChildFile("stems"));
    deleteLegacyStemDirIfPresent(base.getChildFile("stems2"));
    deleteLegacyStemDirIfPresent(base.getChildFile("stems_spleeter"));
#else
    const auto base = appData.getChildFile("DiscNativePro");
    const auto legacyBase = appData.getChildFile("Application Support/DiscNativePro");
    for (const auto& b : { base, legacyBase })
    {
        deleteLegacyStemDirIfPresent(b.getChildFile("stems"));
        deleteLegacyStemDirIfPresent(b.getChildFile("stems2"));
        deleteLegacyStemDirIfPresent(b.getChildFile("stems_spleeter"));
    }
#endif
}

bool StemSeparationService::isModelAvailable()
{
    int expected = 0;
    if (modelAvailable.compare_exchange_strong(expected, -1))
        modelAvailable.store(SpleeterStemEngine::isModelSetAvailable(SpleeterStemEngine::Variant::Auto) ? 1 : 2);

    while (modelAvailable.load() == -1)
        juce::Thread::sleep(5);
    return modelAvailable.load() == 1;
}

void StemSeparationService::resetModelAvailabilityCache()
{
    int expected = modelAvailable.load();
    while (expected != 0)
    {
        if (expected == -1)
        {
            juce::Thread::sleep(1);
            expected = modelAvailable.load();
        }
        else if (modelAvailable.compare_exchange_strong(expected, 0))
            return;
    }
}

std::array<StemSeparationService::ModelFileInfo, 4> StemSeparationService::getModelFilesStatus()
{
    std::array<ModelFileInfo, 4> out;
    for (size_t i = 0; i < 4; ++i)
    {
        const auto& m = kExpectedFp16Models[i];
        const auto f = SpleeterStemEngine::modelFileForStem((int) i, SpleeterStemEngine::Variant::Auto);
        out[i] = ModelFileInfo {
            m.stemName,
            m.fileName,
            m.url,
            m.expectedBytes,
            f.existsAsFile()
        };
    }
    return out;
}

void StemSeparationService::downloadMissingModelsAsync(
    std::function<void(bool ok, const juce::String& error)> onComplete,
    std::function<void(float progress)> onProgress)
{
    juce::Thread::launch([onComplete, onProgress]()
    {
        const auto destDir = userSpleeterModelsDir();
        destDir.createDirectory();

        struct PendingDl
        {
            ExpectedSpleeterModel meta;
            juce::File target;
        };
        std::vector<PendingDl> missing;
        juce::int64 totalDownloadBytes = 0;

        for (int i = 0; i < 4; ++i)
        {
            const auto& m = kExpectedFp16Models[(size_t) i];
            const auto existing = SpleeterStemEngine::modelFileForStem(i, SpleeterStemEngine::Variant::WideFp16);
            if (existing.existsAsFile())
                continue;
            const auto localTarget = destDir.getChildFile(m.fileName);
            if (localTarget.existsAsFile() && localTarget.getSize() == m.expectedBytes)
                continue;
            missing.push_back({ m, localTarget });
            totalDownloadBytes += m.expectedBytes;
        }

        if (missing.empty())
        {
            resetModelAvailabilityCache();
            if (onProgress)
                juce::MessageManager::callAsync([onProgress]() { onProgress(1.0f); });
            if (onComplete)
                juce::MessageManager::callAsync([onComplete]() { onComplete(true, {}); });
            return;
        }

        juce::int64 accumulatedBytes = 0;
        int lastPct = -1;
        juce::String errorMsg;
        bool allOk = true;

        for (const auto& item : missing)
        {
            juce::TemporaryFile tmp(item.target);
            juce::URL dlUrl(item.meta.url);
            std::unique_ptr<juce::InputStream> stream(dlUrl.createInputStream(
                juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                    .withConnectionTimeoutMs(25000)
                    .withNumRedirectsToFollow(10)
                    .withExtraHeaders("User-Agent: DiscNativePro-ModelDownloader\r\n"
                                      "Accept: application/octet-stream\r\n")));

            if (stream == nullptr)
            {
                allOk = false;
                errorMsg = juce::String("No se pudo conectar para descargar ") + item.meta.fileName;
                break;
            }

            std::unique_ptr<juce::FileOutputStream> out(tmp.getFile().createOutputStream());
            if (out == nullptr || !out->openedOk())
            {
                allOk = false;
                errorMsg = juce::String("No se pudo escribir ") + item.meta.fileName + " en disco.";
                break;
            }

            constexpr juce::int64 kBufSize = 64 * 1024;
            juce::HeapBlock<char> buf((size_t) kBufSize);
            juce::int64 fileBytes = 0;

            while (!stream->isExhausted())
            {
                const int n = stream->read(buf.get(), (int) kBufSize);
                if (n <= 0)
                    break;
                if (!out->write(buf.get(), (size_t) n))
                    break;
                fileBytes += n;
                accumulatedBytes += n;

                if (onProgress && totalDownloadBytes > 0)
                {
                    const float frac = juce::jlimit(0.0f, 1.0f, (float) ((double) accumulatedBytes / (double) totalDownloadBytes));
                    const int pct = (int) (frac * 100.0f);
                    if (pct != lastPct)
                    {
                        lastPct = pct;
                        juce::MessageManager::callAsync([onProgress, frac]() { onProgress(frac); });
                    }
                }
            }

            out->flush();
            const bool writeOk = out->getStatus().wasOk() && fileBytes == item.meta.expectedBytes;
            out.reset();

            if (!writeOk || tmp.getFile().getSize() != item.meta.expectedBytes || !tmp.overwriteTargetFileWithTemporary())
            {
                allOk = false;
                errorMsg = juce::String("Descarga incompleta de ") + item.meta.fileName
                         + " (" + juce::String(fileBytes / (1024 * 1024)) + " MB).";
                break;
            }
        }

        if (allOk)
            resetModelAvailabilityCache();

        if (onComplete)
            juce::MessageManager::callAsync([onComplete, allOk, errorMsg]() { onComplete(allOk, errorMsg); });
    });
}

void StemSeparationService::setAudioPlaybackActive(bool active)
{
    audioPlaybackActive.store(active, std::memory_order_relaxed);
}

bool StemSeparationService::isAudioPlaybackActive()
{
    return audioPlaybackActive.load(std::memory_order_relaxed);
}

StemSeparationService::TelemetrySnapshot StemSeparationService::getTelemetry() const
{
    std::lock_guard<std::mutex> lk(telemetryMutex);
    TelemetrySnapshot snap = telemetry;
    snap.modelFound = isModelAvailable();
    if (engine != nullptr)
    {
        snap.sessionLoaded = engine->isInitialised();
        snap.threadCount = engine->getThreadCount();
        if (snap.lastError.isEmpty())
            snap.lastError = engine->getLastError();
    }
    return snap;
}

void StemSeparationService::requestDeckSeparation(RamJobRequest req)
{
    if (req.deckIndex < 0 || req.deckIndex > 1 || !req.audioFile.existsAsFile() || !isModelAvailable())
        return;

    {
        std::lock_guard<std::mutex> lk(jobMutex);
        if (shuttingDown)
            return;
        if (activeDeckIndex == req.deckIndex && activeGeneration != req.generation)
            activeCancel.store(true, std::memory_order_release);
        pendingJobs[(size_t) req.deckIndex] = std::make_unique<RamJobRequest>(std::move(req));
    }
    jobCv.notify_all();
    notify();
}

void StemSeparationService::cancelDeckJob(int deckIndex, bool waitForCompletion)
{
    if (deckIndex < 0 || deckIndex > 1)
        return;

    std::unique_lock<std::mutex> lk(jobMutex);
    pendingJobs[(size_t) deckIndex].reset();
    if (activeDeckIndex == deckIndex)
    {
        activeCancel.store(true, std::memory_order_release);
        if (waitForCompletion)
            jobCv.wait(lk, [&]() { return activeDeckIndex != deckIndex; });
    }
}

void StemSeparationService::shutdown()
{
    {
        std::lock_guard<std::mutex> lk(jobMutex);
        shuttingDown = true;
        pendingJobs[0].reset();
        pendingJobs[1].reset();
        activeCancel.store(true, std::memory_order_release);
    }
    jobCv.notify_all();
    signalThreadShouldExit();
    stopThread(5000);

    if (engine != nullptr)
        engine->shutdown();
}

void StemSeparationService::run()
{
   #if JUCE_WINDOWS
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
   #endif
    double lastJobDoneMs = juce::Time::getMillisecondCounterHiRes();

    while (!threadShouldExit())
    {
        std::unique_ptr<RamJobRequest> nextJob;

        {
            std::unique_lock<std::mutex> lk(jobMutex);
            auto hasPending = [&]() { return pendingJobs[0] != nullptr || pendingJobs[1] != nullptr; };
            if (!hasPending() && !shuttingDown)
            {
                jobCv.wait_for(lk, std::chrono::milliseconds(500), [&]()
                {
                    return shuttingDown || hasPending() || threadShouldExit();
                });
            }

            if (shuttingDown || threadShouldExit())
                break;

            // Priorizar la bandeja cuyo cursor aún no está cubierto y la que está reproduciendo.
            int chosen = -1;
            if (pendingJobs[0] != nullptr && pendingJobs[1] != nullptr)
            {
                auto jobScore = [](const std::unique_ptr<RamJobRequest>& r) -> int
                {
                    const bool cov = r->isCursorCovered && r->isCursorCovered();
                    const bool play = r->isDeckPlaying && r->isDeckPlaying();
                    return (cov ? 0 : 2) + (play ? 1 : 0);
                };
                chosen = (jobScore(pendingJobs[1]) > jobScore(pendingJobs[0])) ? 1 : 0;
            }
            else if (pendingJobs[0] != nullptr)
            {
                chosen = 0;
            }
            else if (pendingJobs[1] != nullptr)
            {
                chosen = 1;
            }

            if (chosen >= 0)
            {
                nextJob = std::move(pendingJobs[(size_t) chosen]);
                activeDeckIndex = chosen;
                activeGeneration = nextJob->generation;
                activeCancel.store(false, std::memory_order_release);
            }
        }

        if (nextJob == nullptr)
        {
            const double idleElapsedMs = juce::Time::getMillisecondCounterHiRes() - lastJobDoneMs;
            if (engine != nullptr && engine->isInitialised() && idleElapsedMs >= kIdleReleaseMs)
            {
                engine->releaseSessions();
                std::lock_guard<std::mutex> tlk(telemetryMutex);
                telemetry.statusText = "En espera (sesiones liberadas)";
            }
            continue;
        }

        runJob(std::move(*nextJob));
        lastJobDoneMs = juce::Time::getMillisecondCounterHiRes();

        {
            std::lock_guard<std::mutex> lk(jobMutex);
            activeDeckIndex = -1;
            activeGeneration = 0;
            activeCancel.store(false, std::memory_order_release);
        }
        jobCv.notify_all();
    }

    if (engine != nullptr)
        engine->shutdown();
}

bool StemSeparationService::runJob(RamJobRequest req)
{
    PERF_SCOPE(PerfMetricId::SpleeterWorker);

    if (req.isStillRelevant && !req.isStillRelevant())
        return false;

    {
        std::lock_guard<std::mutex> tlk(telemetryMutex);
        telemetry.active = true;
        telemetry.activeDeck = req.deckIndex;
        telemetry.completedSplits = 0;
        telemetry.totalSplits = 0;
        telemetry.xRealtime = 0.0;
        telemetry.lastSplitMs = 0.0;
        telemetry.trackName = req.audioFile.getFileName();
        telemetry.statusText = "D" + juce::String(req.deckIndex + 1) + " · Init/Decode...";
        telemetry.lastError.clear();
    }

    auto shouldCancel = [&]() -> bool
    {
        if (threadShouldExit() || shuttingDown || activeCancel.load(std::memory_order_acquire))
            return true;
        if (req.isStillRelevant && !req.isStillRelevant())
            return true;
        return false;
    };

    const int hw = (int) std::thread::hardware_concurrency();
    const int desiredThreads = isAudioPlaybackActive()
        ? std::clamp(hw > 0 ? hw / 4 : 2, 2, 3)
        : std::clamp(hw > 0 ? hw / 2 : 4, 4, 6);
    if (!engine->isInitialised() || engine->getThreadCount() != desiredThreads)
    {
        juce::String initErr;
        if (!engine->init(SpleeterStemEngine::Variant::Auto, &initErr, desiredThreads))
        {
            std::lock_guard<std::mutex> tlk(telemetryMutex);
            telemetry.active = false;
            telemetry.activeDeck = -1;
            telemetry.lastError = initErr;
            telemetry.statusText = "Error: " + initErr;
            return false;
        }
    }

    int doneCount = 0;
    const auto stats = engine->separateTrackInMemory(
        req.audioFile,
        req.initialCursorSeconds,
        shouldCancel,
        [&](int splitIndex, int totalSplits, int startSample, int endSample,
            const std::array<const float*, 4>& stemL,
            const std::array<const float*, 4>& stemR,
            int blockLen, double splitMs)
        {
            if (req.onBlockReady)
                req.onBlockReady(splitIndex, totalSplits, startSample, endSample, stemL, stemR, blockLen, splitMs);

            if (splitMs > 0.0 || startSample == splitIndex * SpleeterStemEngine::kSplitSamples)
            {
                ++doneCount;
                const double splitAudioSec = (double) juce::jmax(1, blockLen) / (double) SpleeterStemEngine::kSampleRate;
                const double xRt = (splitMs > 0.5) ? (splitAudioSec * 1000.0 / splitMs) : 0.0;
                std::lock_guard<std::mutex> tlk(telemetryMutex);
                telemetry.completedSplits = doneCount;
                telemetry.totalSplits = totalSplits;
                telemetry.lastSplitMs = splitMs;
                telemetry.xRealtime = xRt;
                telemetry.statusText = "D" + juce::String(req.deckIndex + 1)
                                     + " · " + juce::String(doneCount) + "/" + juce::String(totalSplits)
                                     + (xRt > 0.0 ? (" (" + juce::String(xRt, 1) + "x)") : juce::String());
            }
        },
        false,
        nullptr,
        []() -> bool { return isAudioPlaybackActive(); });

    {
        std::lock_guard<std::mutex> tlk(telemetryMutex);
        telemetry.active = false;
        telemetry.activeDeck = -1;
        if (stats.ok)
        {
            telemetry.completedSplits = stats.numSplits;
            telemetry.totalSplits = stats.numSplits;
            telemetry.xRealtime = stats.xRealtime;
            telemetry.statusText = "En espera (RAM " + juce::String(stats.xRealtime, 1) + "x)";
        }
        else
        {
            telemetry.lastError = stats.error;
            telemetry.statusText = (stats.error == "cancelled") ? "En espera" : ("Error: " + stats.error);
            if (stats.error != "cancelled")
            {
                const auto logFile = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                    .getChildFile(
                       #if JUCE_MAC
                        "Application Support/DiscNativePro/stems_diag.log"
                       #else
                        "DiscNativePro/stems_diag.log"
                       #endif
                    );
                logFile.getParentDirectory().createDirectory();
                const juce::String line = "[" + juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S")
                    + "] D" + juce::String(req.deckIndex + 1)
                    + " SPLEETER_ERR file=" + req.audioFile.getFullPathName()
                    + " err=" + stats.error + "\n";
                logFile.appendText(line);
            }
        }
    }

    if (req.onFinished && !shuttingDown)
    {
        const bool ok = stats.ok;
        const juce::String err = stats.error;
        if (!ok)
        {
            // Limpieza inmediata de errores y liberación de RAM sin depender del despacho de UI.
            req.onFinished(false, err);
        }
        else
        {
            juce::MessageManager::callAsync([cb = req.onFinished, ok, err]() { cb(ok, err); });
        }
    }

    return stats.ok;
}
