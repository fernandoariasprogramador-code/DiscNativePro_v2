#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "audio/TrackStructureAnalyzer.h"
#include "audio/AutomixTransitionEngine.h"
#include "services/PortableCacheManager.h"
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

namespace
{
constexpr double kSampleRate = 44100.0;

bool writeSyntheticWav(const juce::File& file,
                       double durationSec,
                       const std::function<float(double tSec)>& sampleFn)
{
    file.getParentDirectory().createDirectory();
    file.deleteFile();

    juce::WavAudioFormat wav;
    auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
    if (stream == nullptr)
        return false;

    std::unique_ptr<juce::AudioFormatWriter> writer(
        wav.createWriterFor(stream.release(), kSampleRate, 2, 16, {}, 0));
    if (writer == nullptr)
        return false;

    const juce::int64 totalSamples = static_cast<juce::int64>(std::llround(durationSec * kSampleRate));
    constexpr int chunk = 4096;
    juce::AudioBuffer<float> buf(2, chunk);

    for (juce::int64 pos = 0; pos < totalSamples; pos += chunk)
    {
        const int n = static_cast<int>(std::min<juce::int64>(chunk, totalSamples - pos));
        float* l = buf.getWritePointer(0);
        float* r = buf.getWritePointer(1);
        for (int i = 0; i < n; ++i)
        {
            const double t = static_cast<double>(pos + i) / kSampleRate;
            const float s = juce::jlimit(-0.98f, 0.98f, sampleFn(t));
            l[i] = s;
            r[i] = s;
        }
        writer->writeFromAudioSampleBuffer(buf, 0, n);
    }

    return true;
}

float synthKickPulse(double t, double beatInterval = 0.5)
{
    const double beatPhase = std::fmod(t, beatInterval);
    if (beatPhase < 0.0 || beatPhase > 0.14)
        return 0.0f;
    const double env = std::exp(-beatPhase * 28.0);
    return static_cast<float>(0.65 * env * std::sin(juce::MathConstants<double>::twoPi * 68.0 * beatPhase));
}

float synthVocalMid(double t, float amp = 0.35f)
{
    const double mod = 0.5 + 0.5 * std::sin(juce::MathConstants<double>::twoPi * 3.5 * t);
    const double f1 = std::sin(juce::MathConstants<double>::twoPi * 650.0 * t);
    const double f2 = 0.6 * std::sin(juce::MathConstants<double>::twoPi * 1450.0 * t);
    return static_cast<float>(amp * mod * (0.65 * f1 + 0.35 * f2));
}

int gFailures = 0;

void check(bool cond, const char* name, const juce::String& detail = {})
{
    if (cond)
    {
        std::printf("[PASS] %s\n", name);
    }
    else
    {
        ++gFailures;
        std::printf("[FAIL] %s %s\n", name, detail.isNotEmpty() ? detail.toRawUTF8() : "");
    }
}
} // namespace

int main()
{
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();

    const juce::File tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                    .getChildFile("DiscNativePro_AutoDjTest_" + juce::String(juce::Time::currentTimeMillis()));
    tempRoot.createDirectory();

    // -------------------------------------------------------------------------
    // 1. TrackStructureAnalyzer — Intro ambiental 16 s seguida de base a 120 BPM
    // -------------------------------------------------------------------------
    {
        const juce::File wav1 = tempRoot.getChildFile("ambient_intro_16s.wav");
        writeSyntheticWav(wav1, 64.0, [](double t) -> float {
            if (t < 16.0)
                return static_cast<float>(0.16 * std::sin(juce::MathConstants<double>::twoPi * 520.0 * t));
            return synthKickPulse(t, 0.5) + synthVocalMid(t, 0.18f);
        });

        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wav1));
        const auto res = TrackStructureAnalyzer::analyze(r.get(), 120.0, 0.0);
        check(res.valid, "Analyzer: ambient intro valid");
        check(res.introType == "melodic_long",
              "Analyzer: ambient intro -> melodic_long",
              "(got " + res.introType + ")");
        check(std::abs(res.mixInSeconds - 16.0) <= 2.1,
              "Analyzer: ambient intro mixInSeconds quantized near 16s",
              "(got " + juce::String(res.mixInSeconds, 2) + "s)");
    }

    // -------------------------------------------------------------------------
    // 2. TrackStructureAnalyzer — Intro vocal sin graves -> introType == "vocal"
    // -------------------------------------------------------------------------
    {
        const juce::File wav2 = tempRoot.getChildFile("vocal_intro.wav");
        writeSyntheticWav(wav2, 48.0, [](double t) -> float {
            if (t < 8.0)
                return synthVocalMid(t, 0.45f);
            return synthKickPulse(t, 0.5) + synthVocalMid(t, 0.25f);
        });

        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wav2));
        const auto res = TrackStructureAnalyzer::analyze(r.get(), 120.0, 0.0);
        check(res.valid, "Analyzer: vocal intro valid");
        check(res.introType == "vocal",
              "Analyzer: vocal intro -> vocal",
              "(got " + res.introType + ")");
    }

    // -------------------------------------------------------------------------
    // 3. TrackStructureAnalyzer — Caida de graves 16 s en medio -> noMixZones + desplazamiento
    // -------------------------------------------------------------------------
    {
        const juce::File wav3 = tempRoot.getChildFile("mid_dropout_16s.wav");
        writeSyntheticWav(wav3, 96.0, [](double t) -> float {
            if (t >= 56.0 && t < 72.0)
                return static_cast<float>(0.12 * std::sin(juce::MathConstants<double>::twoPi * 880.0 * t));
            if (t >= 84.0)
                return static_cast<float>(0.14 * std::sin(juce::MathConstants<double>::twoPi * 440.0 * t));
            return synthKickPulse(t, 0.5) + synthVocalMid(t, 0.22f);
        });

        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wav3));
        const auto res = TrackStructureAnalyzer::analyze(r.get(), 120.0, 0.0);
        check(res.valid, "Analyzer: mid-track dropout valid");
        check(!res.noMixZones.empty(), "Analyzer: mid-track dropout detected in noMixZones");

        bool hitsMiddleZone = false;
        bool mixOutInsideZone = false;
        for (const auto& z : res.noMixZones)
        {
            if (z.start <= 60.0 && z.end >= 68.0)
                hitsMiddleZone = true;
            if (res.mixOutSeconds >= z.start && res.mixOutSeconds < z.end)
                mixOutInsideZone = true;
        }
        check(hitsMiddleZone, "Analyzer: noMixZones covers 56..72s breakdown");
        check(!mixOutInsideZone, "Analyzer: mixOutSeconds avoids noMixZones",
              "(mixOut=" + juce::String(res.mixOutSeconds, 2) + ")");

        const double pushed = TrackStructureAnalyzer::adjustMixOutForNoMixZones(
            60.0, 96.0, 0.5, 0.0, res.noMixZones);
        check(pushed >= 70.0, "Analyzer: adjustMixOutForNoMixZones pushes 60s past breakdown",
              "(pushed=" + juce::String(pushed, 2) + ")");
    }

    // -------------------------------------------------------------------------
    // 4. TrackStructureAnalyzer — Coro 60%-75% seguido de outro suave -> mixOut post-coro
    // -------------------------------------------------------------------------
    {
        const juce::File wav4 = tempRoot.getChildFile("chorus_then_outro.wav");
        writeSyntheticWav(wav4, 80.0, [](double t) -> float {
            if (t >= 48.0 && t < 60.0)
                return synthKickPulse(t, 0.5) * 1.15f + synthVocalMid(t, 0.45f);
            if (t >= 60.0)
                return static_cast<float>(0.10 * std::sin(juce::MathConstants<double>::twoPi * 440.0 * t));
            return synthKickPulse(t, 0.5) * 0.45f + synthVocalMid(t, 0.14f);
        });

        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wav4));
        const auto res = TrackStructureAnalyzer::analyze(r.get(), 120.0, 0.0);
        check(res.valid, "Analyzer: chorus+outro valid");
        check(res.analysisVersion == 2, "Analyzer: analysisVersion == 2");
        check(res.mixOutMidSeconds >= 28.0 && res.mixOutMidSeconds <= 52.0,
              "Analyzer: mixOutMidSeconds falls in ~35%-60% window",
              "(mixOutMid=" + juce::String(res.mixOutMidSeconds, 2) + ")");
        check(res.mixOutFullSeconds >= 56.0 && res.mixOutFullSeconds <= 74.0,
              "Analyzer: mixOutFullSeconds placed post-chorus (65%-85%)",
              "(mixOutFull=" + juce::String(res.mixOutFullSeconds, 2) + ")");
        check(std::abs(res.mixOutSeconds - res.mixOutMidSeconds) < 1e-6,
              "Analyzer: default mixOutSeconds == mixOutMidSeconds");
    }

    // -------------------------------------------------------------------------
    // 4b. TrackStructureAnalyzer — Primer coro en 40%-55% seguido de descenso -> mixOutMidSeconds
    // -------------------------------------------------------------------------
    {
        const juce::File wav4b = tempRoot.getChildFile("early_chorus_mid.wav");
        // 100s @ 120 BPM (bar = 2s):
        // [0..36s] groove suave, [36..48s] primer coro fuerte (36%-48%), [48..100s] verso/outro suave
        writeSyntheticWav(wav4b, 100.0, [](double t) -> float {
            if (t >= 36.0 && t < 48.0)
                return synthKickPulse(t, 0.5) * 1.15f + synthVocalMid(t, 0.48f);
            return synthKickPulse(t, 0.5) * 0.40f + synthVocalMid(t, 0.12f);
        });

        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(wav4b));
        const auto res = TrackStructureAnalyzer::analyze(r.get(), 120.0, 0.0);
        check(res.valid, "Analyzer: early chorus track valid");
        check(res.mixOutMidSeconds >= 40.0 && res.mixOutMidSeconds <= 62.0,
              "Analyzer: mixOutMidSeconds catches first chorus drop (~40%-60%)",
              "(mixOutMid=" + juce::String(res.mixOutMidSeconds, 2) + ")");
    }

    // -------------------------------------------------------------------------
    // 5. PortableCacheManager round-trip, reubicacion PC2, tolerancia ±2 s y JSON corrupto
    // -------------------------------------------------------------------------
    {
        auto& pcm = PortableCacheManager::getInstance();
        pcm.clearMemory();

        const juce::File usbPc1 = tempRoot.getChildFile("USB_PC1");
        const juce::File trackFile1 = usbPc1.getChildFile("Electronica").getChildFile("tema.wav");
        writeSyntheticWav(trackFile1, 30.0, [](double t) -> float { return synthKickPulse(t, 0.5); });

        pcm.registerPortableRoot(usbPc1);

        CachedTrackMetadata meta;
        meta.title = "Tema Prueba";
        meta.artist = "DJ Test";
        meta.duration = 30.0;
        meta.bpm = 124.0;
        meta.gridFirstBeatOffset = 0.125;
        meta.key = "8A";
        meta.rating = 5;
        meta.hotCues = { 0.125, 8.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0 };
        meta.analysisVersion = 2;
        meta.introType = "melodic_long";
        meta.mixInSeconds = 12.0;
        meta.mixOutSeconds = 14.0;
        meta.mixOutMidSeconds = 14.0;
        meta.mixOutFullSeconds = 24.0;
        meta.bestBassLoopSeconds = 6.0;
        meta.mixOutManualOverride = true;
        meta.manualMixOutSeconds = 19.5;
        meta.vocalInMixWindow = true;
        meta.noMixZones = { { 14.5, 18.0 } };
        meta.energyProfile = { 0.2f, 0.5f, 0.9f, 0.4f };

        const bool stored = pcm.storeTrack(trackFile1, meta, true, usbPc1);
        check(stored, "PortableCache: storeTrack + atomic flush succeeded");

        const juce::File jsonFile1 = PortableCacheManager::getCacheFileForRoot(usbPc1);
        const juce::String jsonRaw = jsonFile1.loadFileAsString();
        check(jsonFile1.existsAsFile(), "PortableCache: .DiscNativePro/analysis_cache.json created");
        check(jsonRaw.contains("\"Electronica/tema.wav\"") && !jsonRaw.contains("USB_PC1"),
              "PortableCache: uses relative key without volume root path");

        // Simular otro PC moviendo la carpeta de USB_PC1 -> USB_PC2 y moviendo modTime +1.5 s
        const juce::File usbPc2 = tempRoot.getChildFile("USB_PC2");
        const bool moved = usbPc1.moveFileTo(usbPc2);
        check(moved, "PortableCache: simulated USB move to another PC path");

        const juce::File trackFile2 = usbPc2.getChildFile("Electronica").getChildFile("tema.wav");
        const auto origMod = trackFile2.getLastModificationTime();
        trackFile2.setLastModificationTime(origMod + juce::RelativeTime::milliseconds(1500));

        // Inyectar entrada corrupta junto a la válida en el JSON de USB_PC2
        const juce::File jsonFile2 = PortableCacheManager::getCacheFileForRoot(usbPc2);
        auto parsed = juce::JSON::parse(jsonFile2.loadFileAsString());
        if (auto* tracksObj = parsed["tracks"].getDynamicObject())
        {
            auto* corrupt = new juce::DynamicObject();
            corrupt->setProperty("size", 1234);
            corrupt->setProperty("modTime", 1700000000);
            corrupt->setProperty("duration", 100.0);
            corrupt->setProperty("bpm", 125.0);
            corrupt->setProperty("analysisVersion", 1);
            corrupt->setProperty("introType", "invalid_type");
            corrupt->setProperty("mixInSeconds", 200.0); // fuera de rango
            corrupt->setProperty("mixOutSeconds", -5.0);
            tracksObj->setProperty("Corrupta/bad.wav", juce::var(corrupt));
            jsonFile2.replaceWithText(juce::JSON::toString(parsed, true));
        }

        pcm.clearMemory();
        pcm.registerPortableRoot(usbPc2);
        CachedTrackMetadata loadedMeta;
        const bool hit = pcm.getTrack(trackFile2, loadedMeta, usbPc2);
        check(hit, "PortableCache: cache hit after PC relocation with +1.5s modTime tolerance");
        check(loadedMeta.introType == "melodic_long"
              && std::abs(loadedMeta.mixInSeconds - 12.0) < 1e-6
              && std::abs(loadedMeta.mixOutMidSeconds - 14.0) < 1e-6
              && std::abs(loadedMeta.mixOutFullSeconds - 24.0) < 1e-6
              && std::abs(loadedMeta.bestBassLoopSeconds - 6.0) < 1e-6
              && loadedMeta.mixOutManualOverride
              && std::abs(loadedMeta.manualMixOutSeconds - 19.5) < 1e-6
              && loadedMeta.vocalInMixWindow
              && loadedMeta.noMixZones.size() == 1
              && loadedMeta.rating == 5,
              "PortableCache: restored full v2 structural metadata & ignored corrupt entry");

        // Verificar que una carpeta local no registrada en C:\ no resuelve como volumen externo
        const juce::File localFolder = tempRoot.getChildFile("LocalMusic");
        localFolder.createDirectory();
        check(pcm.resolveExternalVolumeRoot(localFolder) == juce::File(),
              "PortableCache: unregistered local folder does not create portable volume root");

        // Verificar que la entrada corrupta no se cargó
        CachedTrackMetadata badMeta;
        const juce::File corruptDummy = usbPc2.getChildFile("Corrupta").getChildFile("bad.wav");
        check(!pcm.getTrack(corruptDummy, badMeta, usbPc2),
              "PortableCache: corrupt entry rejected");
        pcm.clearMemory();
    }

    // -------------------------------------------------------------------------
    // 6. AutomixTransitionEngine::planTransition — Reglas 1-5
    // -------------------------------------------------------------------------
    {
        AutomixTrackInfo a;
        a.duration = 200.0;
        a.bpm = 124.0;
        a.key = "8A";
        a.structure.valid = true;
        a.structure.analysisVersion = 2;
        a.structure.introType = "beat";
        a.structure.mixOutMidSeconds = 88.0;
        a.structure.mixOutFullSeconds = 155.0;
        a.structure.mixOutSeconds = 88.0;
        a.structure.noMixZones = { { 150.0, 166.0 } };

        // Regla 1a + Regla 3 + MidTrack (~40%): melodic_long + key incompatible -> EqSwap16 con Cue-In Skip y mixOutMidSeconds (88s)
        AutomixTrackInfo bIncompat;
        bIncompat.duration = 210.0;
        bIncompat.bpm = 126.0;
        bIncompat.key = "3B";
        bIncompat.structure.valid = true;
        bIncompat.structure.analysisVersion = 2;
        bIncompat.structure.introType = "melodic_long";
        bIncompat.structure.mixInSeconds = 16.0;

        const auto p1 = AutomixTransitionEngine::planTransition(a, bIncompat, 10.0f, {}, AutomixMixPointMode::MidTrack);
        check(p1.type == AutomixTransitionType::EqSwap16
              && std::abs(p1.mixInSeconds - 16.0) < 1e-6
              && std::abs(p1.mixOutSeconds - 88.0) < 1e-6
              && std::abs(p1.deckAPitchPercent) < 1e-6f,
              "AutomixPlan: MidTrack (~40%) uses mixOutMidSeconds (88s) + Rule 1a + Rule 4");

        // FullTrack + Regla 3: usa mixOutFullSeconds (155s), pero al caer en noMixZone [150..166] se empuja >= 166s
        const auto p1Full = AutomixTransitionEngine::planTransition(a, bIncompat, 10.0f, {}, AutomixMixPointMode::FullTrack);
        check(p1Full.mixOutSeconds >= 166.0,
              "AutomixPlan: FullTrack uses mixOutFullSeconds pushed out of noMixZone (>= 166s)");

        // Regla 1b: melodic_long + Camelot compatible -> IntroLayer desde 0:00
        AutomixTrackInfo bCompat = bIncompat;
        bCompat.key = "9A";
        const auto p2 = AutomixTransitionEngine::planTransition(a, bCompat, 10.0f);
        check(p2.type == AutomixTransitionType::IntroLayer && std::abs(p2.mixInSeconds) < 1e-6,
              "AutomixPlan: Rule 1b (IntroLayer from 0:00 for compatible Camelot)");

        // Regla 2: vocal intro -> SlamCut + Echo tail
        AutomixTrackInfo bVocal = bCompat;
        bVocal.structure.introType = "vocal";
        bVocal.structure.mixInSeconds = 0.0;
        const auto p3 = AutomixTransitionEngine::planTransition(a, bVocal, 10.0f);
        check(p3.type == AutomixTransitionType::SlamCut && p3.useEchoTail,
              "AutomixPlan: Rule 2 (Vocal entry -> SlamCut with Echo tail)");

        // Regla 4: salto grande de BPM (> ±10%) -> forceCut = true, deckB=0%
        AutomixTrackInfo bFastJump = bCompat;
        bFastJump.structure.introType = "beat";
        bFastJump.bpm = 100.0; // 124 / 100 = +24% > 10%
        const auto p4 = AutomixTransitionEngine::planTransition(a, bFastJump, 10.0f);
        check(p4.forceCut && p4.type == AutomixTransitionType::SlamCut
              && std::abs(p4.deckBPitchPercent) < 1e-6f,
              "AutomixPlan: Rule 4 (>10% BPM jump -> forceCut SlamCut at natural BPM)");

        // Regla 4 half-time: 128 BPM vs 64 BPM -> normaliza a 128, pitchB=0%, sin forceCut
        AutomixTrackInfo a128 = a;
        a128.bpm = 128.0;
        AutomixTrackInfo b64 = bCompat;
        b64.structure.introType = "beat";
        b64.bpm = 64.0;
        const auto p5 = AutomixTransitionEngine::planTransition(a128, b64, 10.0f);
        check(!p5.forceCut && std::abs(p5.deckBPitchPercent) < 1e-4f,
              "AutomixPlan: Rule 4 half-time normalization (64 vs 128 BPM)");

        // Just-in-Time 2-stem vocal gating en Automix
        check(!p1.useVocalStemDuck,
              "AutomixPlan: instrumental mixOut keeps useVocalStemDuck=false (TwoStemEngine OFF)");

        AutomixTrackInfo aVocalMix = a;
        aVocalMix.structure.vocalInMixWindow = true;
        AutomixTrackInfo bBeat = bCompat;
        bBeat.structure.introType = "beat";
        const auto p6 = AutomixTransitionEngine::planTransition(aVocalMix, bBeat, 10.0f);
        check(p6.useVocalStemDuck && p6.type != AutomixTransitionType::SlamCut,
              "AutomixPlan: vocalInMixWindow activates JIT vocal stem duck for crossfade");

        // Hot mix window recomputation (<1 ms) + beatgrid quantize + manual override + preferredBeats
        TrackStructureResult hotSt;
        hotSt.valid = true;
        hotSt.analysisVersion = 2;
        hotSt.energyProfile.assign(50, 0.35f); // 50 bars @ 120 BPM = 100 s
        for (size_t b = 22; b <= 26; ++b)
            hotSt.energyProfile[b] = 0.95f;    // Chorus pico alrededor de ~48 s
        const double hotOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(hotSt, 100.0, 120.0, 0.0, 40, 65);
        check(hotOut >= 40.0 && hotOut <= 65.0,
              "TrackStructureAnalyzer: computeMixOutForPercentWindow falls within [40%, 65%]");

        const double qBeat = TrackStructureAnalyzer::quantizeTimeToBeatgrid(10.22, 100.0, 120.0, 0.0);
        check(std::abs(qBeat - 10.0) < 1e-6,
              "TrackStructureAnalyzer: quantizeTimeToBeatgrid snaps to nearest 0.5s beat");

        AutomixTrackInfo aManual = a;
        aManual.structure.mixOutManualOverride = true;
        aManual.structure.manualMixOutSeconds = 73.5;
        AutomixTransitionRecipe rec32 { "", false, 32 };
        const auto pManual32 = AutomixTransitionEngine::planTransition(aManual, bBeat, 10.0f, rec32);
        check(std::abs(pManual32.mixOutSeconds - 73.5) < 1e-6 && std::abs(pManual32.transitionBeats - 32.0) < 1e-6,
              "AutomixPlan: manualMixOutOverride and preferredBeats=32 honored verbatim");

        AutomixTransitionRecipe recCut { "", false, 0 };
        const auto pCut = AutomixTransitionEngine::planTransition(a, bBeat, 10.0f, recCut);
        check(pCut.type == AutomixTransitionType::SlamCut,
              "AutomixPlan: preferredBeats=0 triggers SlamCut mode");
    }

    tempRoot.deleteRecursively();

    if (gFailures > 0)
    {
        std::printf("\nFAILED: %d assertion(s)\n", gFailures);
        return 1;
    }

    std::printf("\nALL AUTODJ & PORTABLE CACHE TESTS PASSED\n");
    return 0;
}
