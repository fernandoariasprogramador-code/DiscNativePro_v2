#include "PerfMonitor.h"

#if JUCE_MAC
#include <mach/mach.h>
#include <sys/resource.h>
#elif JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#elif JUCE_LINUX
#include <cstdio>
#include <unistd.h>
#endif

#include <algorithm>
#include <thread>

namespace
{
constexpr std::array<PerfMetricDescriptor, PerfMonitor::kMetricCount> kDescriptors = {{
    { PerfMetricId::AudioCallbackTotal,     PerfCategory::AudioRT,    "Callback Audio Total",        "Audio Callback Total" },
    { PerfMetricId::Deck1Render,            PerfCategory::AudioRT,    "Render Deck 1",               "Deck 1 Render" },
    { PerfMetricId::Deck2Render,            PerfCategory::AudioRT,    "Render Deck 2",               "Deck 2 Render" },
    { PerfMetricId::DjMixerProcess,         PerfCategory::AudioRT,    "DjMixer Process",             "DjMixer Process" },
    { PerfMetricId::MasterLimiterProcess,   PerfCategory::AudioRT,    "Limiter Master",              "Master Limiter" },
    { PerfMetricId::PhaseAlignProcess,      PerfCategory::AudioRT,    "Alineación de Fase",          "Phase Align" },

    { PerfMetricId::VerticalWaveformPaint,  PerfCategory::UiGraphics, "Onda Vertical (paint)",       "Vertical Waveform (paint)" },
    { PerfMetricId::ScrollingWaveformPaint, PerfCategory::UiGraphics, "Onda Horizontal (paint)",     "Scrolling Waveform (paint)" },
    { PerfMetricId::OverviewWaveformPaint,  PerfCategory::UiGraphics, "Overview Waveform (paint)",   "Overview Waveform (paint)" },
    { PerfMetricId::JogWheelPaint,          PerfCategory::UiGraphics, "Jog Wheel (paint)",           "Jog Wheel (paint)" },
    { PerfMetricId::DeckTimerTick,          PerfCategory::UiGraphics, "Deck Timer (60 Hz)",          "Deck Timer (60 Hz)" },
    { PerfMetricId::LibraryTablePaint,      PerfCategory::UiGraphics, "Tabla Biblioteca (paint)",    "Library Table (paint)" },

    { PerfMetricId::TwoStemWorker,          PerfCategory::WorkersAi,  "Worker 2-Stem Streaming",     "2-Stem Streaming Worker" },
    { PerfMetricId::FourStemWorker,         PerfCategory::WorkersAi,  "Worker 4-Stem ONNX",          "4-Stem ONNX Worker" },
    { PerfMetricId::BeatDetectorAnalyze,    PerfCategory::WorkersAi,  "BeatDetector::analyze",       "BeatDetector::analyze" },
    { PerfMetricId::KeyDetectorAnalyze,     PerfCategory::WorkersAi,  "KeyDetector::analyze",        "KeyDetector::analyze" },
    { PerfMetricId::FolderScanner,          PerfCategory::WorkersAi,  "Escáner de Carpetas",         "Folder Scanner" },
    { PerfMetricId::YouTubeDownloader,      PerfCategory::WorkersAi,  "Descargador YouTube",         "YouTube Downloader" },
    { PerfMetricId::AiServiceRequest,       PerfCategory::WorkersAi,  "Petición IA (AIService)",     "AI Request (AIService)" },
}};

uint64_t readCurrentProcessCpuTimeUs() noexcept
{
#if JUCE_WINDOWS
    FILETIME createTime {}, exitTime {}, kernelTime {}, userTime {};
    if (GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelTime, &userTime))
    {
        ULARGE_INTEGER k {}, u {};
        k.LowPart = kernelTime.dwLowDateTime;
        k.HighPart = kernelTime.dwHighDateTime;
        u.LowPart = userTime.dwLowDateTime;
        u.HighPart = userTime.dwHighDateTime;
        // Unidades de 100 ns -> microsegundos
        return static_cast<uint64_t>((k.QuadPart + u.QuadPart) / 10ULL);
    }
#elif JUCE_MAC
    rusage ru {};
    if (getrusage(RUSAGE_SELF, &ru) == 0)
    {
        const uint64_t userUs = static_cast<uint64_t>(ru.ru_utime.tv_sec) * 1000000ULL
                              + static_cast<uint64_t>(ru.ru_utime.tv_usec);
        const uint64_t sysUs = static_cast<uint64_t>(ru.ru_stime.tv_sec) * 1000000ULL
                             + static_cast<uint64_t>(ru.ru_stime.tv_usec);
        return userUs + sysUs;
    }
#elif JUCE_LINUX
    FILE* f = std::fopen("/proc/self/stat", "r");
    if (f != nullptr)
    {
        char buf[1024] = {};
        const size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
        std::fclose(f);
        if (n > 0)
        {
            // Saltar hasta después de ") " para no romper por espacios en el nombre del ejecutable
            const char* rparen = std::strrchr(buf, ')');
            if (rparen != nullptr)
            {
                unsigned long utime = 0, stime = 0;
                int fields = 0;
                const char* p = rparen + 2;
                // Campos tras ')': 3=state ... 14=utime, 15=stime (1-based => +11/+12 después de rparen)
                for (int idx = 3; *p != '\0'; ++idx)
                {
                    if (idx == 14)
                    {
                        if (std::sscanf(p, "%lu %lu", &utime, &stime) == 2)
                            fields = 2;
                        break;
                    }
                    while (*p != '\0' && *p != ' ')
                        ++p;
                    while (*p == ' ')
                        ++p;
                }
                if (fields == 2)
                {
                    const long ticksPerSec = sysconf(_SC_CLK_TCK);
                    if (ticksPerSec > 0)
                        return static_cast<uint64_t>(((utime + stime) * 1000000ULL) / static_cast<unsigned long>(ticksPerSec));
                }
            }
        }
    }
#endif
    return 0;
}
} // namespace

PerfMonitor& PerfMonitor::getInstance()
{
    static PerfMonitor instance;
    return instance;
}

const PerfMetricDescriptor& PerfMonitor::getDescriptor(PerfMetricId id) noexcept
{
    const size_t idx = (std::min)(static_cast<size_t>(id), kMetricCount - 1);
    return kDescriptors[idx];
}

void PerfMonitor::setEnabled(bool shouldEnable) noexcept
{
    const bool wasEnabled = enabled.exchange(shouldEnable, std::memory_order_relaxed);
    if (shouldEnable && !wasEnabled)
    {
        prevSnapshotSteadyNs = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        prevProcessCpuUs = readCurrentProcessCpuTimeUs();
        cpuBaselineValid = (prevProcessCpuUs > 0);
        for (size_t i = 0; i < kMetricCount; ++i)
            prevCallCounts[i] = slots[i].callCount.load(std::memory_order_relaxed);
    }
    else if (!shouldEnable)
    {
        cpuBaselineValid = false;
    }
}

void PerfMonitor::beginScope(PerfMetricId id) noexcept
{
    const size_t idx = static_cast<size_t>(id);
    if (idx < kMetricCount)
        slots[idx].activeCount.fetch_add(1, std::memory_order_relaxed);
}

void PerfMonitor::endScope(PerfMetricId id, uint64_t elapsedUs) noexcept
{
    const size_t idx = static_cast<size_t>(id);
    if (idx >= kMetricCount)
        return;

    auto& slot = slots[idx];
    slot.activeCount.fetch_sub(1, std::memory_order_relaxed);
    slot.lastUs.store(elapsedUs, std::memory_order_relaxed);
    slot.callCount.fetch_add(1, std::memory_order_relaxed);

    // Actualizar pico con CAS lock-free
    uint64_t curPeak = slot.peakUs.load(std::memory_order_relaxed);
    while (elapsedUs > curPeak
           && !slot.peakUs.compare_exchange_weak(curPeak, elapsedUs, std::memory_order_relaxed))
    {
    }

    // Promedio móvil exponencial en punto fijo (us * 256, alpha = 1/8)
    const uint64_t scaledNew = elapsedUs << 8;
    uint64_t curEma = slot.emaScaledUs.load(std::memory_order_relaxed);
    for (;;)
    {
        const uint64_t nextEma = (curEma == 0)
            ? scaledNew
            : ((curEma * 7ULL + scaledNew + 4ULL) >> 3);
        if (slot.emaScaledUs.compare_exchange_weak(curEma, nextEma, std::memory_order_relaxed))
            break;
    }
}

void PerfMonitor::resetPeaks() noexcept
{
    for (auto& slot : slots)
    {
        slot.peakUs.store(0, std::memory_order_relaxed);
        slot.emaScaledUs.store(0, std::memory_order_relaxed);
        slot.lastUs.store(0, std::memory_order_relaxed);
    }
}

double PerfMonitor::readProcessMemoryMB() noexcept
{
#if JUCE_MAC
    mach_task_basic_info info {};
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS)
        return static_cast<double>(info.resident_size) / (1024.0 * 1024.0);
#elif JUCE_WINDOWS
    PROCESS_MEMORY_COUNTERS pmc {};
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
#elif JUCE_LINUX
    FILE* file = std::fopen("/proc/self/statm", "r");
    if (file != nullptr)
    {
        long pages = 0;
        long resident = 0;
        if (std::fscanf(file, "%ld %ld", &pages, &resident) == 2)
        {
            std::fclose(file);
            const long pageSize = sysconf(_SC_PAGESIZE);
            return static_cast<double>(resident * pageSize) / (1024.0 * 1024.0);
        }
        std::fclose(file);
    }
#endif
    return 0.0;
}

double PerfMonitor::sampleProcessCpuPercent(double wallSeconds) noexcept
{
    const uint64_t curCpuUs = readCurrentProcessCpuTimeUs();
    if (!cpuBaselineValid || wallSeconds <= 0.01 || curCpuUs < prevProcessCpuUs)
    {
        prevProcessCpuUs = curCpuUs;
        cpuBaselineValid = (curCpuUs > 0);
        return 0.0;
    }

    const uint64_t deltaCpuUs = curCpuUs - prevProcessCpuUs;
    prevProcessCpuUs = curCpuUs;

    const unsigned int cores = (std::max)(1u, std::thread::hardware_concurrency());
    const double rawPct = (static_cast<double>(deltaCpuUs) / (wallSeconds * 1000000.0 * static_cast<double>(cores))) * 100.0;
    return juce::jlimit(0.0, 100.0, rawPct);
}

PerfSystemSnapshot PerfMonitor::captureSnapshot()
{
    PerfSystemSnapshot out;

    const uint64_t nowNs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count());
    const double wallSec = (prevSnapshotSteadyNs > 0 && nowNs > prevSnapshotSteadyNs)
        ? static_cast<double>(nowNs - prevSnapshotSteadyNs) / 1e9
        : 0.0;
    prevSnapshotSteadyNs = nowNs;

    out.processCpuPercent = sampleProcessCpuPercent(wallSec);
    out.processRamMB = readProcessMemoryMB();

    for (size_t i = 0; i < kMetricCount; ++i)
    {
        const auto& desc = kDescriptors[i];
        const auto& slot = slots[i];

        const uint64_t calls = slot.callCount.load(std::memory_order_relaxed);
        const uint64_t deltaCalls = (calls >= prevCallCounts[i]) ? (calls - prevCallCounts[i]) : 0;
        prevCallCounts[i] = calls;

        auto& m = out.metrics[i];
        m.id = desc.id;
        m.category = desc.category;
        m.nameEs = desc.nameEs;
        m.nameEn = desc.nameEn;
        m.lastMs = static_cast<double>(slot.lastUs.load(std::memory_order_relaxed)) / 1000.0;
        m.emaMs = static_cast<double>(slot.emaScaledUs.load(std::memory_order_relaxed)) / (256.0 * 1000.0);
        m.peakMs = static_cast<double>(slot.peakUs.load(std::memory_order_relaxed)) / 1000.0;
        m.callsPerSec = (wallSec > 0.05) ? (static_cast<double>(deltaCalls) / wallSec) : 0.0;
        m.activeWorkers = (std::max)(0, slot.activeCount.load(std::memory_order_relaxed));
        m.totalCalls = calls;
    }

    return out;
}
