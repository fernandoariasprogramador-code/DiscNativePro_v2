#pragma once

#include <juce_core/juce_core.h>
#include "SpleeterStemEngine.h"
#include <array>
#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>

// Servicio único de separación de stems en tiempo real usando Spleeter 4-Stems ONNX
// (CPU puro, 100 % en RAM / cero caché en disco). Mantiene 1 solo job activo a la
// vez, priorizando la bandeja cuyo cursor aún no está cubierto, y libera las
// sesiones ONNX tras 30 s de inactividad.
class StemSeparationService : private juce::Thread
{
public:
    static StemSeparationService& getInstance();
    ~StemSeparationService() override;

    struct RamJobRequest
    {
        int deckIndex { 0 }; // 0 = Deck 1, 1 = Deck 2
        juce::uint64 generation { 0 };
        juce::File audioFile;
        double initialCursorSeconds { 0.0 };
        std::function<bool()> isCursorCovered;
        std::function<bool()> isDeckPlaying;
        std::function<bool()> isStillRelevant;
        SpleeterStemEngine::SplitCallback onBlockReady;
        std::function<void(bool ok, const juce::String& error)> onFinished;
    };

    void requestDeckSeparation(RamJobRequest req);
    void cancelDeckJob(int deckIndex, bool waitForCompletion = true);

    static bool isModelAvailable();
    static void resetModelAvailabilityCache();

    struct ModelFileInfo
    {
        const char* stemName;
        const char* fileName;
        const char* downloadUrl;
        juce::int64 expectedBytes;
        bool present { false };
    };
    static std::array<ModelFileInfo, 4> getModelFilesStatus();

    static void downloadMissingModelsAsync(
        std::function<void(bool ok, const juce::String& error)> onComplete,
        std::function<void(float progress)> onProgress = {});

    // Elimina carpetas heredadas obsoletas (stems/, stems2/, stems_spleeter/) en disco.
    static void cleanupLegacyDiskStemCaches();

    // Cierre ordenado desde shutdown(): detiene worker y libera sesiones ORT en contexto vivo.
    void shutdown();

    static void setAudioPlaybackActive(bool active);
    static bool isAudioPlaybackActive();

    struct TelemetrySnapshot
    {
        bool active { false };
        bool modelFound { false };
        bool sessionLoaded { false };
        int activeDeck { -1 };
        int completedSplits { 0 };
        int totalSplits { 0 };
        double xRealtime { 0.0 };
        double lastSplitMs { 0.0 };
        int threadCount { 0 };
        juce::String trackName;
        juce::String statusText { "En espera" };
        juce::String lastError;
    };
    TelemetrySnapshot getTelemetry() const;

private:
    StemSeparationService();
    void run() override;
    bool runJob(RamJobRequest req);

    std::unique_ptr<SpleeterStemEngine> engine;

    mutable std::mutex jobMutex;
    std::condition_variable jobCv;
    std::array<std::unique_ptr<RamJobRequest>, 2> pendingJobs;
    int activeDeckIndex { -1 };
    juce::uint64 activeGeneration { 0 };
    std::atomic<bool> activeCancel { false };
    bool shuttingDown { false };

    mutable std::mutex telemetryMutex;
    TelemetrySnapshot telemetry;

    static std::atomic<int> modelAvailable; // 0 desconocido, 1 sí, 2 no
    static std::atomic<bool> audioPlaybackActive;

    JUCE_DECLARE_NON_COPYABLE(StemSeparationService)
};
