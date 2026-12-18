#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>

enum class PerfCategory : int
{
    AudioRT = 0,
    UiGraphics = 1,
    WorkersAi = 2
};

enum class PerfMetricId : size_t
{
    // Hilo de Audio (Real-Time)
    AudioCallbackTotal = 0,
    Deck1Render,
    Deck2Render,
    DjMixerProcess,
    MasterLimiterProcess,
    PhaseAlignProcess,

    // UI / Gráficos (Message Thread)
    VerticalWaveformPaint,
    ScrollingWaveformPaint,
    OverviewWaveformPaint,
    JogWheelPaint,
    DeckTimerTick,
    LibraryTablePaint,

    // Workers de fondo e IA
    TwoStemWorker,
    FourStemWorker,
    BeatDetectorAnalyze,
    KeyDetectorAnalyze,
    FolderScanner,
    YouTubeDownloader,
    AiServiceRequest,

    Count
};

struct PerfMetricDescriptor
{
    PerfMetricId id;
    PerfCategory category;
    const char* nameEs;
    const char* nameEn;
};

struct PerfMetricSnapshot
{
    PerfMetricId id { PerfMetricId::AudioCallbackTotal };
    PerfCategory category { PerfCategory::AudioRT };
    const char* nameEs { "" };
    const char* nameEn { "" };
    double lastMs { 0.0 };
    double emaMs { 0.0 };
    double peakMs { 0.0 };
    double callsPerSec { 0.0 };
    int activeWorkers { 0 };
    uint64_t totalCalls { 0 };
};

struct PerfSystemSnapshot
{
    double processCpuPercent { 0.0 };
    double processRamMB { 0.0 };
    std::array<PerfMetricSnapshot, static_cast<size_t>(PerfMetricId::Count)> metrics {};
};

/**
 * Motor de telemetría interno 100 % lock-free y sin asignaciones en tiempo real.
 * Costo cercano a cero cuando enabled == false (un único load(relaxed)).
 */
class PerfMonitor
{
public:
    static constexpr size_t kMetricCount = static_cast<size_t>(PerfMetricId::Count);

    static PerfMonitor& getInstance();

    void setEnabled(bool shouldEnable) noexcept;
    bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

    void beginScope(PerfMetricId id) noexcept;
    void endScope(PerfMetricId id, uint64_t elapsedUs) noexcept;

    void resetPeaks() noexcept;

    // Lectura desde UI (~2 Hz): calcula Calls/s y CPU % desde la última lectura.
    PerfSystemSnapshot captureSnapshot();

    static const PerfMetricDescriptor& getDescriptor(PerfMetricId id) noexcept;
    static double readProcessMemoryMB() noexcept;

private:
    PerfMonitor() = default;
    ~PerfMonitor() = default;

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324)
#endif
    struct alignas(64) AtomicSlot
    {
        std::atomic<uint64_t> lastUs { 0 };
        std::atomic<uint64_t> emaScaledUs { 0 }; // valor en microsegundos * 256
        std::atomic<uint64_t> peakUs { 0 };
        std::atomic<uint64_t> callCount { 0 };
        std::atomic<int> activeCount { 0 };
    };
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

    double sampleProcessCpuPercent(double wallSeconds) noexcept;

    std::atomic<bool> enabled { false };
    std::array<AtomicSlot, kMetricCount> slots {};

    // Estado de muestreo exclusivo del hilo lector (UI 2 Hz)
    std::array<uint64_t, kMetricCount> prevCallCounts {};
    uint64_t prevSnapshotSteadyNs { 0 };
    uint64_t prevProcessCpuUs { 0 };
    bool cpuBaselineValid { false };

    JUCE_DECLARE_NON_COPYABLE(PerfMonitor)
};

class ScopedPerfTimer
{
public:
    explicit ScopedPerfTimer(PerfMetricId metricId) noexcept
        : id(metricId)
    {
        auto& mon = PerfMonitor::getInstance();
        if (!mon.isEnabled())
            return;
        active = true;
        startTime = std::chrono::steady_clock::now();
        mon.beginScope(id);
    }

    ~ScopedPerfTimer() noexcept
    {
        if (!active)
            return;
        const auto endTime = std::chrono::steady_clock::now();
        const auto us = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(endTime - startTime).count());
        PerfMonitor::getInstance().endScope(id, us);
    }

    ScopedPerfTimer(const ScopedPerfTimer&) = delete;
    ScopedPerfTimer& operator=(const ScopedPerfTimer&) = delete;

private:
    PerfMetricId id;
    std::chrono::steady_clock::time_point startTime;
    bool active { false };
};

#define PERF_CONCAT_INNER(a, b) a##b
#define PERF_CONCAT(a, b) PERF_CONCAT_INNER(a, b)
#define PERF_SCOPE(metricId) const ScopedPerfTimer PERF_CONCAT(perfScopeGuard_, __LINE__)(metricId)
