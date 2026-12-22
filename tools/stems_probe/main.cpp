#include <juce_core/juce_core.h>
#include <juce_audio_formats/juce_audio_formats.h>

#include "services/SpleeterStemEngine.h"
#include "audio/ProjectAudioFormats.h"

#include <cmath>
#include <iostream>
#include <vector>

int main(int argc, char* argv[])
{
    juce::String audioPath;
    juce::String variantArg = "both";
    juce::String writeWavDir;
    double cursorSec = 0.0;

    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg = juce::String::fromUTF8(argv[i]);
        if (arg == "--write-wav" && i + 1 < argc)
        {
            writeWavDir = juce::String::fromUTF8(argv[++i]);
        }
        else if (arg.startsWith("--write-wav="))
        {
            writeWavDir = arg.fromFirstOccurrenceOf("=", false, false).unquoted();
        }
        else if (arg.startsWith("--variant="))
        {
            variantArg = arg.fromFirstOccurrenceOf("=", false, false).toLowerCase().trim();
        }
        else if (arg.startsWith("--cursor="))
        {
            cursorSec = arg.fromFirstOccurrenceOf("=", false, false).getDoubleValue();
        }
        else if (!arg.startsWith("--"))
        {
            audioPath = arg.unquoted();
        }
    }

    // 1. Invariante puro STFT/Máscara/iSTFT en float32 (< -110 dB).
    {
        constexpr int kTestN = 44100 * 6;
        std::vector<float> tL(kTestN), tR(kTestN);
        for (int i = 0; i < kTestN; ++i)
        {
            const double t = (double) i / 44100.0;
            tL[(size_t) i] = (float) (0.35 * std::sin(2.0 * juce::MathConstants<double>::pi * 110.0 * t)
                                    + 0.25 * std::sin(2.0 * juce::MathConstants<double>::pi * 1200.0 * t)
                                    + 0.15 * std::sin(2.0 * juce::MathConstants<double>::pi * 9500.0 * t));
            tR[(size_t) i] = (float) (0.30 * std::sin(2.0 * juce::MathConstants<double>::pi * 180.0 * t)
                                    + 0.28 * std::sin(2.0 * juce::MathConstants<double>::pi * 2400.0 * t));
        }
        const double invDb = SpleeterStemEngine::measureRoundTripInvariantDb(tL.data(), tR.data(), kTestN);
        std::cout << "STFT/iSTFT RoundTrip Invariant (float32): " << invDb << " dB"
                  << (invDb < -110.0 ? " [PASS < -110 dB]" : " [FAIL]") << "\n";
        if (!(invDb < -110.0))
            return 1;
    }

    if (audioPath.isEmpty())
    {
        std::cout << "Usage: stems_probe <audioFile> [--variant=both|fp16|fp32] [--cursor=0] [--write-wav <dir>]\n";
        return 0;
    }

    const juce::File audioFile(audioPath);
    if (!audioFile.existsAsFile())
    {
        std::cerr << "Audio file not found: " << audioPath << "\n";
        return 2;
    }

    std::vector<SpleeterStemEngine::Variant> toRun;
    if (variantArg == "fp16")
        toRun.push_back(SpleeterStemEngine::Variant::WideFp16);
    else if (variantArg == "fp32")
        toRun.push_back(SpleeterStemEngine::Variant::WideFp32);
    else
    {
        toRun.push_back(SpleeterStemEngine::Variant::WideFp16);
        toRun.push_back(SpleeterStemEngine::Variant::WideFp32);
    }

    bool allOk = true;
    for (const auto v : toRun)
    {
        const juce::String vName = (v == SpleeterStemEngine::Variant::WideFp16) ? "wide.fp16" : "wide.fp32";
        std::cout << "\n=== SPLEETER 4-STEMS PROBE [" << vName << "] ===\n";

        if (!SpleeterStemEngine::isModelSetAvailable(v))
        {
            std::cerr << "Models missing for variant: " << vName << "\n";
            allOk = false;
            continue;
        }

        SpleeterStemEngine engine;
        juce::String err;
        const auto ti0 = juce::Time::getMillisecondCounterHiRes();
        if (!engine.init(v, &err))
        {
            std::cerr << "init failed: " << err << "\n";
            allOk = false;
            continue;
        }
        const double initMs = juce::Time::getMillisecondCounterHiRes() - ti0;

        std::array<std::array<std::vector<float>, 2>, 4> fullStems;
        const bool keepFull = true;
        auto stats = engine.separateTrackInMemory(
            audioFile, cursorSec,
            []() { return false; },
            [&](int splitIdx, int totalSplits, int sStart, int sEnd,
                const std::array<const float*, 4>&, const std::array<const float*, 4>&,
                int, double splitMs)
            {
                if (splitMs > 0.0)
                {
                    std::cout << "  split " << (splitIdx + 1) << "/" << totalSplits
                              << " [" << juce::String((double) sStart / 44100.0, 2)
                              << "s.." << juce::String((double) sEnd / 44100.0, 2)
                              << "s] time=" << juce::String(splitMs, 1) << " ms\n" << std::flush;
                }
            },
            keepFull, &fullStems);
        stats.initMs = initMs;

        if (!stats.ok)
        {
            std::cerr << "separate failed: " << stats.error << "\n";
            allOk = false;
            continue;
        }

        double avgSplitMs = 0.0;
        for (double sm : stats.splitTimesMs)
            avgSplitMs += sm;
        if (!stats.splitTimesMs.empty())
            avgSplitMs /= (double) stats.splitTimesMs.size();

        std::cout << "  variant=" << vName
                  << " threads=" << engine.getThreadCount()
                  << " bins=" << engine.getModelBins()
                  << " duration=" << juce::String(stats.durationSeconds, 2) << "s\n"
                  << "  initMs=" << juce::String(stats.initMs, 1)
                  << " decodeResampleMs=" << juce::String(stats.decodeResampleMs, 1)
                  << " inferenceMs=" << juce::String(stats.inferenceMs, 1)
                  << " totalMs=" << juce::String(stats.totalMs, 1) << "\n"
                  << "  avgSplitMs=" << juce::String(avgSplitMs, 1)
                  << " xRealtime=" << juce::String(stats.xRealtime, 2) << "x"
                  << " RAM_peak=" << juce::String(stats.peakRamMB, 1) << " MB\n"
                  << "  sumInvariant=" << juce::String(stats.sumInvariantDb, 2) << " dB\n"
                  << "  RMS: vocals=" << juce::String(stats.stemRms[0], 5)
                  << " drums=" << juce::String(stats.stemRms[1], 5)
                  << " bass=" << juce::String(stats.stemRms[2], 5)
                  << " other=" << juce::String(stats.stemRms[3], 5) << "\n";

        if (writeWavDir.isNotEmpty())
        {
            juce::File outDir = juce::File(writeWavDir).getChildFile(vName);
            outDir.createDirectory();
            juce::WavAudioFormat wavFmt;
            for (int s = 0; s < 4; ++s)
            {
                const int n = (int) fullStems[(size_t) s][0].size();
                auto f = outDir.getChildFile(juce::String(SpleeterStemEngine::stemName(s)) + ".wav");
                f.deleteFile();
                if (auto st = std::unique_ptr<juce::FileOutputStream>(f.createOutputStream()))
                {
                    if (auto w = std::unique_ptr<juce::AudioFormatWriter>(
                            wavFmt.createWriterFor(st.release(), 44100.0, 2, 16, {}, 0)))
                    {
                        const float* chans[2] = {
                            fullStems[(size_t) s][0].data(),
                            fullStems[(size_t) s][1].data()
                        };
                        w->writeFromFloatArrays(chans, 2, n);
                    }
                }
            }
            std::cout << "  [--write-wav] temporary stems written to: " << outDir.getFullPathName() << "\n";
        }
        engine.shutdown();
    }

    return allOk ? 0 : 1;
}
