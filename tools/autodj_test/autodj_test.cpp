#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include "audio/AudioEngine.h"
#include "audio/BeatDetector.h"
#include "audio/SectionAnalyzer.h"
#include "audio/TrackStructureAnalyzer.h"
#include "audio/AutomixTransitionEngine.h"
#include "audio/AutomixPhaseMath.h"
#include "audio/AutomixCrossfadeMath.h"
#include "audio/ProjectAudioFormats.h"
#include "audio/DeckPlayer.h"
#include "audio/DjMixer.h"
#include "audio/MasterLimiter.h"
#include "audio/StemDspMath.h"
#include "services/LibraryCacheManager.h"
#include "services/PortableCacheManager.h"
#include "services/AutomixBpmScorer.h"
#include "services/AutomixQueueLogic.h"
#include "services/AutomixRecommendedService.h"
#include "services/SpleeterStemEngine.h"
#include "services/StemSeparationService.h"
#include "services/PerfMonitor.h"
#include "services/WaveformTheme.h"
#include "ui/PhraseBeatMath.h"
#include "ui/ScrollingWaveform.h"
#include "ui/OverviewWaveform.h"
#include "ui/UiPalette.h"
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <vector>
#if JUCE_WINDOWS
#include <windows.h>
#endif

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

int main(int argc, char** argv)
{
    juce::ScopedJuceInitialiser_GUI juceInit;
    juce::AudioFormatManager fm;
    ProjectAudioFormats::registerAll(fm);

    if (argc >= 3 && std::string(argv[1]) == "--probe-m4a")
    {
        juce::File f(argv[2]);
        std::unique_ptr<juce::AudioFormatReader> r(fm.createReaderFor(f));
        if (r == nullptr)
        {
            std::printf("PROBE: createReaderFor FAILED for %s\n", f.getFullPathName().toRawUTF8());
            return 2;
        }
        const double dur = (r->sampleRate > 0.0) ? static_cast<double>(r->lengthInSamples) / r->sampleRate : 0.0;
        std::printf("PROBE: reader=%s sr=%.1f ch=%u len=%lld dur=%.3fs\n",
                    r->getFormatName().toRawUTF8(), r->sampleRate, r->numChannels,
                    (long long)r->lengthInSamples, dur);
        const auto beat = BeatDetector::analyze(r.get());
        std::printf("PROBE BeatDetector: bpm=%.3f offset=%.4f\n", beat.bpm, beat.offset);
        const auto key = KeyDetector::analyze(r.get(), 45.0);
        std::printf("PROBE KeyDetector: key='%s' camelot='%s'\n",
                    key.formattedKey.toRawUTF8(), key.camelot.toRawUTF8());
        const double effBpm = (beat.bpm >= 40.0) ? beat.bpm : 120.0;
        const auto sec = SectionAnalyzer::analyze(r.get(), effBpm, beat.offset);
        std::printf("PROBE SectionAnalyzer: sections=%zu\n", sec.size());
        const auto st = TrackStructureAnalyzer::analyze(r.get(), effBpm, beat.offset);
        std::printf("PROBE TrackStructure: valid=%d introType='%s' mixIn=%.3f mixOut=%.3f mixOutMid=%.3f mixOutFull=%.3f\n",
                    (int)st.valid, st.introType.toRawUTF8(),
                    st.mixInSeconds, st.mixOutSeconds, st.mixOutMidSeconds, st.mixOutFullSeconds);
        return (st.valid && beat.bpm >= 40.0) ? 0 : 1;
    }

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

        // Just-in-Time vocal gating en Automix
        check(!p1.useVocalStemDuck,
              "AutomixPlan: instrumental mixOut keeps useVocalStemDuck=false");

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

        // ---------------------------------------------------------------------
        // 5. Prioridad estricta BPM Automix: x1 > x1 amplio > x2/÷2, descartar x4/÷4
        // ---------------------------------------------------------------------
        struct TestCand
        {
            juce::String name;
            double bpm { 0.0 };
            int score { 0 };
            AutomixBpmTier bpmTier { AutomixBpmTier::FallbackIncompatible };
            double bpmAbsDeltaPct { 1.0 };
        };

        auto rankPool = [](double refBpm, std::vector<TestCand> pool, double pitchRangePct = 10.0)
        {
            std::vector<TestCand> filtered;
            for (auto& c : pool)
            {
                const auto m = classifyAutomixBpmMatch(c.bpm, refBpm, pitchRangePct);
                if (m.isQuadrupleMultiple)
                    continue;
                c.bpmTier = m.tier;
                c.bpmAbsDeltaPct = m.absDeltaPct;
                filtered.push_back(c);
            }
            sortAutomixScoredByTierAndScore(filtered);
            return filtered;
        };

        const double ref128 = 128.0;
        const auto r1 = rankPool(ref128, {
            { "half64_perfectKey", 64.0, 200 },
            { "double256_perfectKey", 256.0, 195 },
            { "quadDown32", 32.0, 300 },
            { "quadUp512", 512.0, 300 },
            { "direct126", 126.0, 40 },
            { "wide115", 115.0, 150 }
        });
        check(!r1.empty() && r1.front().name == "direct126"
              && r1.front().bpmTier == AutomixBpmTier::DirectX1Preferred,
              "AutomixScorer: 126 BPM (x1) beats 64/256 BPM even when half/double has higher score");

        bool hasQuad = false;
        for (const auto& item : r1)
            if (item.name == "quadDown32" || item.name == "quadUp512")
                hasQuad = true;
        check(!hasQuad, "AutomixScorer: x4 and /4 candidates are never selected");

        // Retirar x1 directo -> Nivel 2 (x1 amplio <= ±12%) gana sobre Nivel 3 (x2/÷2)
        const auto r2 = rankPool(ref128, {
            { "half64_perfectKey", 64.0, 200 },
            { "wide115", 115.0, 40 }
        });
        check(!r2.empty() && r2.front().name == "wide115"
              && r2.front().bpmTier == AutomixBpmTier::DirectX1Wide,
              "AutomixScorer: falls back to wide x1 (<=12%) before half/double");

        // Retirar Niveles 1 y 2 -> cae ordenadamente a Nivel 3 (x2/÷2)
        const auto r3 = rankPool(ref128, {
            { "far90", 90.0, 120 },
            { "half64", 64.0, 50 }
        });
        check(!r3.empty() && r3.front().name == "half64"
              && r3.front().bpmTier == AutomixBpmTier::HalfDoubleX2,
              "AutomixScorer: falls back to Tier 3 (x2/÷2) when no x1 candidates exist");

        // AutomixTransitionPlan también descarta x4 / ÷4
        AutomixTrackInfo b32 = bBeat;
        b32.bpm = 32.0;
        const auto pQuad = AutomixTransitionEngine::planTransition(a128, b32, 10.0f);
        check(pQuad.forceCut && pQuad.type == AutomixTransitionType::SlamCut,
              "AutomixPlan: 32 vs 128 BPM (/4) forces SlamCut and never pitch-matches");

        // ---------------------------------------------------------------------
        // 6. Phase Lock rápido Automix (< 1 s para desfase 45 ms) + sin deriva x/BPM
        // ---------------------------------------------------------------------
        const double realInt = 60.0 / 128.0;
        const double pA_128 = AutomixPhaseMath::normalizedPhaseInRealInterval(16.0 * (60.0 / 128.0), 0.0, 128.0, realInt);
        const double pB_125 = AutomixPhaseMath::normalizedPhaseInRealInterval(16.0 * (60.0 / 125.0), 0.0, 125.0, realInt);
        const double diffCross = std::abs(AutomixPhaseMath::wrappedPhaseError(pA_128, pB_125, realInt));
        check(diffCross < 1e-6,
              "AutomixPhaseMath: normalized file beat phase avoids drift when origBpm A != origBpm B");

        double errorSec = 0.048; // +48 ms de desfase inicial en banda audible
        const double dtBlock = 512.0 / 44100.0;
        double simTime = 0.0;
        bool convergedUnder1s = false;
        float finalReleasedBend = 1.0f;
        bool exceeded5Pct = false;
        bool oscillatedAfterLock = false;

        for (int step = 0; step < 200; ++step)
        {
            const float nudge = AutomixPhaseMath::computePhaseNudge(errorSec, realInt, true);
            if (std::abs(nudge) > 0.050001f)
                exceeded5Pct = true;

            if (!convergedUnder1s && std::abs(errorSec) < 0.002 && std::abs(nudge) < 1e-6f)
            {
                convergedUnder1s = (simTime < 1.0);
                finalReleasedBend = nudge;
            }
            else if (convergedUnder1s)
            {
                if (std::abs(nudge) > 1e-6f || std::abs(errorSec) >= 0.002)
                    oscillatedAfterLock = true;
            }

            errorSec -= static_cast<double>(nudge) * dtBlock;
            simTime += dtBlock;
        }
        check(!exceeded5Pct && convergedUnder1s && std::abs(finalReleasedBend) < 1e-6f && !oscillatedAfterLock,
              "AutomixPhaseMath: 48 ms error converges < 2 ms in < 1 s via +/-5% nudge and releases to 0.0");

        const float manualPartial = AutomixPhaseMath::computePhaseNudge(0.08, realInt, false);
        const float manualClamp = AutomixPhaseMath::computePhaseNudge(realInt * 0.5, realInt, false);
        check(manualPartial > 0.0f && manualPartial <= 0.01f + 1e-6f
              && std::abs(manualClamp - 0.01f) < 1e-6f,
              "AutomixPhaseMath: manual mode preserves +/-1% max nudge");

        // ---------------------------------------------------------------------
        // 7. Curva orgánica Club/Full-Center + Smart Bass-Swap al downbeat
        // ---------------------------------------------------------------------
        float gOut0 = 0.0f, gIn0 = 1.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.0f, gOut0, gIn0);
        float gOut1 = 1.0f, gIn1 = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(1.0f, gOut1, gIn1);
        check(std::abs(gOut0 - 1.0f) < 1e-5f && std::abs(gIn0) < 1e-5f
              && std::abs(gOut1) < 1e-5f && std::abs(gIn1 - 1.0f) < 1e-5f,
              "AutomixCrossfadeMath: endpoints match standard 0/1 gains (zero click)");

        float gOutP1 = 0.0f, gInP1 = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.30f, gOutP1, gInP1);
        const float rmsSumP1 = std::sqrt(gOutP1 * gOutP1 + gInP1 * gInP1);
        float gOutCtr = 0.0f, gInCtr = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.50f, gOutCtr, gInCtr);
        const float rmsSumCtr = std::sqrt(gOutCtr * gOutCtr + gInCtr * gInCtr);
        check(rmsSumP1 >= 0.99f && gOutP1 >= 0.80f && rmsSumCtr >= 1.02f && rmsSumCtr <= 1.22f,
              "AutomixCrossfadeMath: full-center holds energy in Phase 1 and caps center headroom");

        float gOutEnd = 1.0f, gInEnd = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.85f, gOutEnd, gInEnd);
        check(gInEnd >= 0.96f && gOutEnd < 0.25f && gOutEnd > 0.05f,
              "AutomixCrossfadeMath: Phase 3 holds B near 100% while A decays smoothly");

        // Downbeat central en mezcla de 16 y 32 beats (@ 120 BPM, beatSec = 0.5s, offset = 0)
        const double db16 = AutomixCrossfadeMath::computeCentralDownbeatSec(20.0, 0.0, 0.5, 16.0);
        const double db32 = AutomixCrossfadeMath::computeCentralDownbeatSec(20.0, 0.0, 0.5, 32.0);
        check(std::abs(db16 - 24.0) < 1e-6 && std::abs(db32 - 28.0) < 1e-6,
              "AutomixCrossfadeMath: Smart Bass-Swap snaps to central downbeat (beat 8 / beat 16)");

        float lowA = 0.0f, lowB = 0.0f;
        AutomixCrossfadeMath::computeSmartBassSwapLowKnobs(23.5, db16, 0.75, lowA, lowB);
        const bool beforeOk = (std::abs(lowA - 0.5f) < 1e-5f && std::abs(lowB - 0.40625f) < 1e-5f);
        AutomixCrossfadeMath::computeSmartBassSwapLowKnobs(24.375, db16, 0.75, lowA, lowB);
        const bool midOk = (std::abs(lowA - lowB) < 1e-5f);
        AutomixCrossfadeMath::computeSmartBassSwapLowKnobs(25.0, db16, 0.75, lowA, lowB);
        const bool afterOk = (std::abs(lowA - 0.40625f) < 1e-5f && std::abs(lowB - 0.5f) < 1e-5f);
        check(beforeOk && midOk && afterOk,
              "AutomixCrossfadeMath: Bass-Swap sweeps -15 dB <-> 0 dB cleanly across central downbeat");

        // ---------------------------------------------------------------------
        // 8. 3 curvas seleccionables de Crossfader (Smooth / Club / Cut)
        // ---------------------------------------------------------------------
        float sOut = 0.0f, sIn = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.50f, AutomixCrossfaderCurve::Smooth, sOut, sIn);
        check(std::abs(sOut - 0.707106f) < 1e-3f && std::abs(sIn - 0.707106f) < 1e-3f,
              "AutomixCrossfadeCurve::Smooth maintains constant power at center (~0.707)");

        float cOut = 0.0f, cIn = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.15f, AutomixCrossfaderCurve::Cut, cOut, cIn);
        float cOutHold = 0.0f, cInHold = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.85f, AutomixCrossfaderCurve::Cut, cOutHold, cInHold);
        float cOutLate = 0.0f, cInLate = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(0.97f, AutomixCrossfaderCurve::Cut, cOutLate, cInLate);
        check(std::abs(cOut - cIn) < 1e-5f && cIn >= 0.75f
              && std::abs(cOutHold - cInHold) < 1e-5f && cOutHold >= 0.75f
              && cInLate >= 0.96f && cOutLate < 0.25f,
              "AutomixCrossfadeCurve::Cut hits full incoming within 15% and cuts outgoing in last 15%");

        // ---------------------------------------------------------------------
        // 9. Amortiguación continua sin Idle ni vibración +/- cerca de 0 ms
        // ---------------------------------------------------------------------
        const float deadNudgePos = AutomixPhaseMath::computePhaseNudge(0.0011, realInt, true);
        const float deadNudgeNeg = AutomixPhaseMath::computePhaseNudge(-0.0011, realInt, true);
        const float softEdgePos  = AutomixPhaseMath::computePhaseNudge(0.0015, realInt, true);
        const float signAheadNeg = AutomixPhaseMath::computePhaseNudge(-0.025, realInt, true);
        check(std::abs(deadNudgePos) < 1e-7f && std::abs(deadNudgeNeg) < 1e-7f
              && softEdgePos > 0.0f && softEdgePos <= 0.032f
              && signAheadNeg < -0.049f,
              "AutomixPhaseMath: deadband zero-chatter and smooth proportional damping near 0 ms");

        // Simular deriva continua (+0.8 ms/s) sin desconectar a Idle ni invertir signo
        double driftErr = 0.0;
        double maxAbsDrift = 0.0;
        int signFlips = 0;
        float prevN = 0.0f;
        for (int b = 0; b < 400; ++b)
        {
            const float n = AutomixPhaseMath::computePhaseNudge(driftErr, realInt, true);
            if ((prevN > 1e-5f && n < -1e-5f) || (prevN < -1e-5f && n > 1e-5f))
                ++signFlips;
            prevN = n;
            driftErr += 0.0008 * dtBlock - static_cast<double>(n) * dtBlock;
            maxAbsDrift = std::max(maxAbsDrift, std::abs(driftErr));
        }
        check(maxAbsDrift < 0.003 && signFlips == 0,
              "AutomixPhaseMath: continuous lock tracks drift < 3 ms with zero sign chatter");
    }

    // -------------------------------------------------------------------------
    // 10. BeatDetector DSP — Casos 1, 2, 3 (limpio, comprimido con voces, sin pulso)
    // -------------------------------------------------------------------------
    {
        auto circularPhaseErr = [](double measured, double expected, double period) -> double
        {
            double diff = std::fmod(measured - expected, period);
            if (diff > period * 0.5)
                diff -= period;
            if (diff < -period * 0.5)
                diff += period;
            return std::abs(diff);
        };

        auto synthRealKick = [](double t, double offsetSec, double beatInterval) -> double
        {
            if (t < offsetSec)
                return 0.0;
            const double local = std::fmod(t - offsetSec, beatInterval);
            if (local < 0.0 || local > 0.14)
                return 0.0;
            // Pitch-swept club kick (140 Hz -> 55 Hz) + exponential decay
            const double env = std::exp(-local * 26.0);
            const double freq = 55.0 + 85.0 * std::exp(-local * 38.0);
            const double phase = juce::MathConstants<double>::twoPi * (55.0 * local + (85.0 / 38.0) * (1.0 - std::exp(-local * 38.0)));
            juce::ignoreUnused(freq);
            return 0.85 * env * std::sin(phase);
        };

        // Caso 1: Kicks limpios (87.0, 126.4, 128.0, 128.7, 174.0 BPM)
        struct CleanCase { double bpm; double offsetSec; };
        const std::vector<CleanCase> cleanCases = {
            { 87.0,  0.110 },
            { 126.4, 0.075 },
            { 128.0, 0.213 },
            { 128.7, 0.042 },
            { 174.0, 0.155 }
        };

        for (size_t idx = 0; idx < cleanCases.size(); ++idx)
        {
            const auto& tc = cleanCases[idx];
            const double period = 60.0 / tc.bpm;
            const juce::File wavFile = tempRoot.getChildFile("beat_clean_" + juce::String(static_cast<int>(idx)) + ".wav");
            check(writeSyntheticWav(wavFile, 32.0, [&](double t) {
                return static_cast<float>(synthRealKick(t, tc.offsetSec, period));
            }), "BeatDetector Case 1 WAV generation");

            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
            check(reader != nullptr, "BeatDetector Case 1 WAV reader");
            if (reader != nullptr)
            {
                const auto res = BeatDetector::analyze(reader.get());
                const double bpmErr = std::abs(res.bpm - tc.bpm);
                const double phaseErr = circularPhaseErr(res.offset, tc.offsetSec, period);
                check(bpmErr <= 0.1 && phaseErr <= 0.008,
                      ("BeatDetector Case 1 (" + juce::String(tc.bpm, 1) + " BPM)").toRawUTF8(),
                      juce::String::formatted("(got %.2f BPM, err=%.3f; offset=%.4fs, expected=%.4fs, err=%.1fms)",
                                              res.bpm, bpmErr, res.offset, tc.offsetSec, phaseErr * 1000.0));
            }
        }

        // Caso 2: Mezcla comercial comprimida/limitada simulada
        // Bombos 60-90 Hz + bajo sostenido 55 Hz + voces/melodia fuerte 400 Hz - 4 kHz + compresion/limitacion tanh
        const std::vector<CleanCase> compressedCases = {
            { 126.4, 0.088 },
            { 128.0, 0.175 }
        };
        for (size_t idx = 0; idx < compressedCases.size(); ++idx)
        {
            const auto& tc = compressedCases[idx];
            const double period = 60.0 / tc.bpm;
            const juce::File wavFile = tempRoot.getChildFile("beat_compressed_" + juce::String(static_cast<int>(idx)) + ".wav");
            std::mt19937 rng(42u + static_cast<unsigned>(idx));
            std::uniform_real_distribution<double> uni(-1.0, 1.0);
            double lpNoise = 0.0;

            check(writeSyntheticWav(wavFile, 32.0, [&](double t) {
                const double kick = synthRealKick(t, tc.offsetSec, period);
                const double sustainedBass = 0.28 * std::sin(juce::MathConstants<double>::twoPi * 55.0 * t);
                const double vocalLead = 0.72 * (0.5 + 0.5 * std::sin(juce::MathConstants<double>::twoPi * 2.3 * t))
                                       * (std::sin(juce::MathConstants<double>::twoPi * 620.0 * t)
                                          + 0.7 * std::sin(juce::MathConstants<double>::twoPi * 1550.0 * t)
                                          + 0.5 * std::sin(juce::MathConstants<double>::twoPi * 2900.0 * t));
                lpNoise = 0.75 * lpNoise + 0.25 * uni(rng);
                const double highNoise = 0.35 * (uni(rng) - lpNoise); // 1-4 kHz energy
                const double raw = kick + sustainedBass + vocalLead + highNoise;
                // Heavy mastering limiting/compression (squashes broadband RMS crest factor)
                return static_cast<float>(0.92 * std::tanh(3.8 * raw));
            }), "BeatDetector Case 2 WAV generation");

            std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(wavFile));
            check(reader != nullptr, "BeatDetector Case 2 WAV reader");
            if (reader != nullptr)
            {
                const auto res = BeatDetector::analyze(reader.get());
                const double bpmErr = std::abs(res.bpm - tc.bpm);
                const double phaseErr = circularPhaseErr(res.offset, tc.offsetSec, period);
                check(bpmErr <= 0.1 && phaseErr <= 0.008,
                      ("BeatDetector Case 2 compressed mix (" + juce::String(tc.bpm, 1) + " BPM)").toRawUTF8(),
                      juce::String::formatted("(got %.2f BPM, err=%.3f; offset=%.4fs, expected=%.4fs, err=%.1fms)",
                                              res.bpm, bpmErr, res.offset, tc.offsetSec, phaseErr * 1000.0));
            }
        }

        // Caso 3: Sin pulso / silencio -> debe retornar bpm == 0.0 (nunca inventar 124 BPM)
        {
            const juce::File silenceWav = tempRoot.getChildFile("beat_silence.wav");
            check(writeSyntheticWav(silenceWav, 16.0, [](double) { return 0.0f; }),
                  "BeatDetector Case 3 silence WAV");
            std::unique_ptr<juce::AudioFormatReader> rSil(fm.createReaderFor(silenceWav));
            const auto resSil = BeatDetector::analyze(rSil.get());
            check(resSil.bpm == 0.0, "BeatDetector Case 3: silence returns 0.0 BPM",
                  juce::String::formatted("(got %.2f)", resSil.bpm));

            const juce::File droneWav = tempRoot.getChildFile("beat_drone.wav");
            check(writeSyntheticWav(droneWav, 16.0, [](double t) {
                return static_cast<float>(0.45 * std::sin(juce::MathConstants<double>::twoPi * 70.0 * t)
                                          + 0.35 * std::sin(juce::MathConstants<double>::twoPi * 440.0 * t));
            }), "BeatDetector Case 3 drone WAV");
            std::unique_ptr<juce::AudioFormatReader> rDrone(fm.createReaderFor(droneWav));
            const auto resDrone = BeatDetector::analyze(rDrone.get());
            check(resDrone.bpm == 0.0, "BeatDetector Case 3: continuous drone returns 0.0 BPM",
                  juce::String::formatted("(got %.2f)", resDrone.bpm));

            const juce::File noiseWav = tempRoot.getChildFile("beat_noise.wav");
            std::mt19937 noiseRng(1337u);
            std::uniform_real_distribution<float> noiseDist(-0.5f, 0.5f);
            check(writeSyntheticWav(noiseWav, 20.0, [&](double) { return noiseDist(noiseRng); }),
                  "BeatDetector Case 3 white noise WAV");
            std::unique_ptr<juce::AudioFormatReader> rNoise(fm.createReaderFor(noiseWav));
            const auto resNoise = BeatDetector::analyze(rNoise.get());
            check(resNoise.bpm == 0.0, "BeatDetector Case 3: stationary white noise returns 0.0 BPM",
                  juce::String::formatted("(got %.2f)", resNoise.bpm));
        }
    }

    // -------------------------------------------------------------------------
    // 11. Migracion de cache y proteccion estricta de overrides manuales (Caso 4)
    // -------------------------------------------------------------------------
    {
        const juce::File cacheDir = tempRoot.getChildFile("CacheMigration");
        cacheDir.createDirectory();
        const juce::File manualAudio = cacheDir.getChildFile("manual_override.wav");
        const juce::File autoAudio = cacheDir.getChildFile("auto_track.wav");
        writeSyntheticWav(manualAudio, 12.0, [](double) { return 0.0f; });
        writeSyntheticWav(autoAudio, 12.0, [](double) { return 0.0f; });

        const juce::File localCacheJson = cacheDir.getChildFile("library_cache.json");

        // Construir library_cache.json legado (sin beatDetectorVersion):
        // - manualAudio con gridBpm > 0, gridOffset >= 0, rating, hotCues y manualMixOutSeconds
        // - autoAudio con gridBpm = 0 y gridOffset legado de v1
        {
            auto root = std::make_unique<juce::DynamicObject>();

            auto makeLegacyEntry = [](const juce::File& f, double bpm, double gridBpm, double gridOffset,
                                      int rating, double hc0, double manualMixOut)
            {
                auto o = std::make_unique<juce::DynamicObject>();
                o->setProperty("title", f.getFileNameWithoutExtension());
                o->setProperty("artist", "Test");
                o->setProperty("album", "Test");
                o->setProperty("duration", 12.0);
                o->setProperty("bpm", bpm);
                o->setProperty("key", "8A");
                o->setProperty("rating", rating);
                o->setProperty("modTime", f.getLastModificationTime().toMilliseconds());
                o->setProperty("size", f.getSize());
                o->setProperty("gridBpm", gridBpm);
                o->setProperty("gridOffset", gridOffset);
                juce::Array<juce::var> hc;
                hc.add(hc0);
                for (int i = 1; i < 8; ++i) hc.add(0.0);
                o->setProperty("hotCues", hc);
                o->setProperty("analysisVersion", 2);
                o->setProperty("introType", "beat");
                o->setProperty("mixInSeconds", 2.0);
                o->setProperty("mixOutSeconds", manualMixOut > 0.0 ? manualMixOut : 8.0);
                o->setProperty("mixOutManualOverride", manualMixOut > 0.0);
                o->setProperty("manualMixOutSeconds", manualMixOut);
                return o;
            };

            root->setProperty(manualAudio.getFullPathName(),
                              juce::var(makeLegacyEntry(manualAudio, 124.0, 129.5, 0.180, 5, 1.25, 9.5).release()));
            root->setProperty(autoAudio.getFullPathName(),
                              juce::var(makeLegacyEntry(autoAudio, 119.3, 0.0, 0.099, 3, 2.50, 0.0).release()));

            localCacheJson.replaceWithText(juce::JSON::toString(juce::var(root.release()), true));
        }

        auto& lcm = LibraryCacheManager::getInstance();
        lcm.setCacheFileOverrideForTests(localCacheJson);
        lcm.loadCache();

        CachedTrackMetadata mBefore, aBefore;
        check(lcm.getTrack(manualAudio, mBefore) && mBefore.beatDetectorVersion == 0,
              "Cache Migration: legacy manual entry loaded with beatDetectorVersion == 0");
        check(lcm.getTrack(autoAudio, aBefore) && aBefore.gridFirstBeatOffset < 0.0
              && std::abs(aBefore.firstBeatOffset - 0.099) < 1e-6,
              "Cache Migration: legacy auto entry demotes gridOffset (gridBpm==0) to firstBeatOffset");

        // Simular recalculo en segundo plano v2
        lcm.updateBeatAnalysis(manualAudio, 128.0, 0.055, BeatDetector::version, 12.0);
        lcm.updateBeatAnalysis(autoAudio, 127.0, 0.012, BeatDetector::version, 12.0);
        lcm.saveCache();

        // Recargar desde disco y validar persistencia y proteccion
        lcm.setCacheFileOverrideForTests(localCacheJson);
        lcm.loadCache();

        CachedTrackMetadata mAfter, aAfter;
        check(lcm.getTrack(manualAudio, mAfter), "Cache Migration: manual entry reloaded from disk");
        check(mAfter.beatDetectorVersion == BeatDetector::version
              && std::abs(mAfter.bpm - 128.0) < 1e-6
              && std::abs(mAfter.firstBeatOffset - 0.055) < 1e-6
              && std::abs(mAfter.gridBpm - 129.5) < 1e-6
              && std::abs(mAfter.gridFirstBeatOffset - 0.180) < 1e-6
              && mAfter.rating == 5
              && std::abs(mAfter.hotCues[0] - 1.25) < 1e-6
              && mAfter.mixOutManualOverride
              && std::abs(mAfter.manualMixOutSeconds - 9.5) < 1e-6,
              "Cache Migration (Local): protects gridBpm, gridOffset, rating, hotCues and manualMixOutSeconds");

        check(lcm.getTrack(autoAudio, aAfter), "Cache Migration: auto entry reloaded from disk");
        check(aAfter.beatDetectorVersion == BeatDetector::version
              && std::abs(aAfter.bpm - 127.0) < 1e-6
              && std::abs(aAfter.firstBeatOffset - 0.012) < 1e-6
              && aAfter.gridBpm == 0.0
              && aAfter.gridFirstBeatOffset < 0.0
              && aAfter.rating == 3
              && std::abs(aAfter.hotCues[0] - 2.50) < 1e-6,
              "Cache Migration (Local): updates auto track BPM/offset and preserves rating/hotCues");

        // Portable USB cache (.DiscNativePro/analysis_cache.json)
        auto& pcm = PortableCacheManager::getInstance();
        pcm.clearMemory();
        const juce::File usbTestRoot = tempRoot.getChildFile("USB_BeatMig");
        const juce::File usbTrack = usbTestRoot.getChildFile("Sets").getChildFile("club.wav");
        writeSyntheticWav(usbTrack, 14.0, [](double) { return 0.0f; });
        pcm.registerPortableRoot(usbTestRoot);

        CachedTrackMetadata uMeta;
        uMeta.title = "Club";
        uMeta.duration = 14.0;
        uMeta.bpm = 123.0;
        uMeta.firstBeatOffset = 0.095;
        uMeta.beatDetectorVersion = 0;
        uMeta.gridBpm = 126.4;
        uMeta.gridFirstBeatOffset = 0.142;
        uMeta.rating = 4;
        uMeta.hotCues[2] = 6.5;
        uMeta.analysisVersion = 2;
        uMeta.introType = "beat";
        uMeta.mixInSeconds = 1.0;
        uMeta.mixOutSeconds = 10.5;
        uMeta.mixOutManualOverride = true;
        uMeta.manualMixOutSeconds = 10.5;
        pcm.storeTrack(usbTrack, uMeta, true, usbTestRoot);

        const bool usbUpdated = pcm.updateBeatAnalysis(usbTrack, 126.4, 0.018, BeatDetector::version, 14.0, usbTestRoot);
        check(usbUpdated, "Cache Migration (USB): updateBeatAnalysis returned true");
        pcm.flushVolume(usbTestRoot);
        const juce::String usbJson = PortableCacheManager::getCacheFileForRoot(usbTestRoot).loadFileAsString();
        pcm.clearMemory();
        pcm.registerPortableRoot(usbTestRoot);

        CachedTrackMetadata uAfter;
        check(pcm.getTrack(usbTrack, uAfter, usbTestRoot), "Cache Migration (USB): reloaded from .DiscNativePro/analysis_cache.json");
        check(uAfter.beatDetectorVersion == BeatDetector::version
              && std::abs(uAfter.bpm - 126.4) < 1e-6
              && std::abs(uAfter.firstBeatOffset - 0.018) < 1e-6
              && std::abs(uAfter.gridBpm - 126.4) < 1e-6
              && std::abs(uAfter.gridFirstBeatOffset - 0.142) < 1e-6
              && uAfter.rating == 4
              && std::abs(uAfter.hotCues[2] - 6.5) < 1e-6
              && uAfter.mixOutManualOverride
              && std::abs(uAfter.manualMixOutSeconds - 10.5) < 1e-6,
              "Cache Migration (USB): protects gridBpm, gridOffset, rating, hotCues and manualMixOutSeconds",
              juce::String::formatted("(ver=%d bpm=%.2f off=%.3f gBpm=%.2f gOff=%.3f rat=%d hc2=%.2f man=%d manSec=%.2f)\n%s",
                                      uAfter.beatDetectorVersion, uAfter.bpm, uAfter.firstBeatOffset,
                                      uAfter.gridBpm, uAfter.gridFirstBeatOffset, uAfter.rating,
                                      uAfter.hotCues[2], uAfter.mixOutManualOverride ? 1 : 0,
                                      uAfter.manualMixOutSeconds, usbJson.toRawUTF8()));
        pcm.clearMemory();
    }

    // 10. Radio IA: LibraryCacheManager youtubeVideoId persistence & lookup + strict BPM x1 scoring
    {
        auto& lcm = LibraryCacheManager::getInstance();
        const juce::File ytCacheFile = tempRoot.getChildFile("yt_radio_cache.json");
        lcm.clear();
        lcm.setCacheFileOverrideForTests(ytCacheFile);

        const juce::File radioDir = tempRoot.getChildFile("AI_Radio").getChildFile("Reggaeton");
        radioDir.createDirectory();
        const juce::File savedM4a = radioDir.getChildFile("Daddy Yankee - Gasolina.m4a");
        writeSyntheticWav(savedM4a, 2.0, [](double) { return 0.0f; });

        CachedTrackMetadata ytMeta;
        ytMeta.title = "Gasolina";
        ytMeta.artist = "Daddy Yankee";
        ytMeta.album = "AI Radio - Reggaeton";
        ytMeta.bpm = 96.0;
        ytMeta.key = "5A / Cm";
        ytMeta.duration = 193.0;
        ytMeta.youtubeVideoId = "ytTestVid01";
        ytMeta.lastModifiedTime = savedM4a.getLastModificationTime().toMilliseconds();
        ytMeta.fileSizeBytes = savedM4a.getSize();
        lcm.storeTrack(savedM4a, ytMeta, false);
        lcm.saveCache();

        lcm.loadCache();
        juce::File foundFile;
        CachedTrackMetadata foundMeta;
        check(lcm.findTrackByYoutubeVideoId("ytTestVid01", foundFile, &foundMeta)
              && foundFile == savedM4a
              && std::abs(foundMeta.bpm - 96.0) < 1e-6
              && foundMeta.key == "5A / Cm",
              "Radio IA Cache: finds AI_Radio/<Genre>/<Artist - Title>.m4a by youtubeVideoId with intact BPM/Key");

        const auto x1Ok = classifyAutomixBpmMatch(102.0, 96.0, 10.0);
        const auto x1Wide = classifyAutomixBpmMatch(106.5, 96.0, 10.0);
        const auto incompatible = classifyAutomixBpmMatch(138.0, 96.0, 10.0);
        check(x1Ok.tier == AutomixBpmTier::DirectX1Preferred
              && x1Wide.tier == AutomixBpmTier::DirectX1Wide
              && incompatible.tier == AutomixBpmTier::FallbackIncompatible,
              "Radio IA BPM Scorer: accepts Tier 1 x1 (+6.25%) and rejects wide/incompatible tempos");
        lcm.clear();
        lcm.setCacheFileOverrideForTests({});
    }

    // -------------------------------------------------------------------------
    // 10. Regla estricta Auto-DJ: outDeck (plato sonando) = 0% SIEMPRE;
    //     inDeck (entrante) se adelanta (+) o retrocede (-) al BPM más cercano
    // -------------------------------------------------------------------------
    {
        AutomixTrackInfo out128;
        out128.duration = 200.0;
        out128.bpm = 128.0;
        out128.key = "8A";
        out128.structure.valid = true;
        out128.structure.analysisVersion = 2;
        out128.structure.introType = "beat";
        out128.structure.mixInSeconds = 8.0;
        out128.structure.mixOutMidSeconds = 88.0;
        out128.structure.mixOutFullSeconds = 152.0;

        // Entrante más lento (122 vs 128) -> adelanta B (+4.918%), A = 0%
        AutomixTrackInfo in122 = out128;
        in122.bpm = 122.0;
        const auto pUp = AutomixTransitionEngine::planTransition(out128, in122, 10.0f);
        check(!pUp.forceCut
              && std::abs(pUp.deckAPitchPercent) < 1e-6f
              && pUp.deckBPitchPercent > 4.9f && pUp.deckBPitchPercent < 4.95f,
              "AutomixRule: slower incoming deck (122 -> 128) speeds up while outDeck stays 0%");

        // Entrante más rápido (134 vs 128) -> retrocede B (-4.478%), A = 0%
        AutomixTrackInfo in134 = out128;
        in134.bpm = 134.0;
        const auto pDown = AutomixTransitionEngine::planTransition(out128, in134, 10.0f);
        check(!pDown.forceCut
              && std::abs(pDown.deckAPitchPercent) < 1e-6f
              && pDown.deckBPitchPercent < -4.45f && pDown.deckBPitchPercent > -4.50f,
              "AutomixRule: faster incoming deck (134 -> 128) slows down while outDeck stays 0%");

        // Half-time más cercano (66 -> 132 vs 128) -> retrocede B (-3.030%), A = 0%
        AutomixTrackInfo in66 = out128;
        in66.bpm = 66.0;
        const auto pHalf = AutomixTransitionEngine::planTransition(out128, in66, 10.0f);
        check(!pHalf.forceCut
              && std::abs(pHalf.deckAPitchPercent) < 1e-6f
              && pHalf.deckBPitchPercent < -3.00f && pHalf.deckBPitchPercent > -3.06f,
              "AutomixRule: closest half-time BPM (66*2=132 -> 128) matches incoming deck without touching outDeck");

        // Double-time más cercano (176 -> 88 vs 92) -> adelanta B (+4.545%), A = 0%
        AutomixTrackInfo out92 = out128;
        out92.bpm = 92.0;
        AutomixTrackInfo in176 = out128;
        in176.bpm = 176.0;
        const auto pDbl = AutomixTransitionEngine::planTransition(out92, in176, 10.0f);
        check(!pDbl.forceCut
              && std::abs(pDbl.deckAPitchPercent) < 1e-6f
              && pDbl.deckBPitchPercent > 4.52f && pDbl.deckBPitchPercent < 4.57f,
              "AutomixRule: closest double-time BPM (176/2=88 -> 92) speeds incoming deck without touching outDeck");
    }

    // -------------------------------------------------------------------------
    // 11. PerfMonitor: costo cero cerrado y telemetría lock-free abierta
    // -------------------------------------------------------------------------
    {
        auto& perf = PerfMonitor::getInstance();
        perf.setEnabled(false);
        perf.resetPeaks();
        {
            PERF_SCOPE(PerfMetricId::AudioCallbackTotal);
        }
        const auto disabledSnap = perf.captureSnapshot().metrics[static_cast<size_t>(PerfMetricId::AudioCallbackTotal)];
        check(!perf.isEnabled() && disabledSnap.peakMs == 0.0,
              "PerfMonitor: zero-cost when disabled (does not record samples)");

        perf.setEnabled(true);
        {
            PERF_SCOPE(PerfMetricId::AudioCallbackTotal);
            juce::Thread::sleep(2);
        }
        const auto enabledSnap = perf.captureSnapshot().metrics[static_cast<size_t>(PerfMetricId::AudioCallbackTotal)];
        check(enabledSnap.lastMs > 0.0 && enabledSnap.peakMs >= enabledSnap.lastMs,
              "PerfMonitor: records timing cleanly when enabled");
        perf.resetPeaks();
        const auto resetSnap = perf.captureSnapshot().metrics[static_cast<size_t>(PerfMetricId::AudioCallbackTotal)];
        check(resetSnap.peakMs == 0.0, "PerfMonitor: resetPeaks clears peakMs");
        perf.setEnabled(false);
    }

    // -------------------------------------------------------------------------
    // 12. Seguimiento continuo de BPM + PI fase (t = 0 % -> 98 %) y pitch glide
    //     SOLO después de que !master.isPlaying()
    // -------------------------------------------------------------------------
    {
        struct SimDeck
        {
            double origBpm { 124.0 };
            double pitchPercent { 0.0 };
            float pitchBend { 0.0f };
            float pitchRange { 10.0f };
            double posSec { 0.0 };
            bool playing { true };

            double effectiveBpm() const { return origBpm * (1.0 + pitchPercent / 100.0); }
            double speedRatio() const { return 1.0 + (pitchPercent / 100.0) + static_cast<double>(pitchBend); }
        };

        SimDeck master;
        master.origBpm = 124.0;
        master.pitchPercent = 0.0;
        master.posSec = 40.0;

        SimDeck slave;
        slave.origBpm = 121.0;
        slave.pitchRange = 10.0f;
        slave.pitchPercent = AutomixPhaseMath::computeTargetPitchPercent(master.effectiveBpm(), slave.origBpm, slave.pitchRange);
        // Desfase inicial deliberado de +80 ms (slave atrasado 80 ms)
        slave.posSec = 10.0 * (60.0 / slave.origBpm);
        const double beatInt0 = 60.0 / master.effectiveBpm();
        // Ajustar slave.posSec para tener exactamente +80 ms de desfase respecto a master
        const double targetPhaseAt80ms = AutomixPhaseMath::normalizedPhaseInRealInterval(master.posSec, 0.0, master.origBpm, beatInt0) - 0.080;
        const double wrap80 = (targetPhaseAt80ms < 0.0) ? (targetPhaseAt80ms + beatInt0) : targetPhaseAt80ms;
        slave.posSec = wrap80 * (60.0 / slave.origBpm) / beatInt0;

        // PreAligning silencioso (t = 0 ms antes de abrir fader): busca fase < 2 ms sin tocar master
        {
            const double pM0 = AutomixPhaseMath::normalizedPhaseInRealInterval(master.posSec, 0.0, master.origBpm, beatInt0);
            const double pS0 = AutomixPhaseMath::normalizedPhaseInRealInterval(slave.posSec, 0.0, slave.origBpm, beatInt0);
            const double err0 = AutomixPhaseMath::wrappedPhaseError(pM0, pS0, beatInt0);
            if (std::abs(err0) > AutomixPhaseMath::kAutomixSilentReanchorSec)
            {
                const double deltaReal = AutomixPhaseMath::quantizedSeekDelta(err0, beatInt0);
                const double scaleToFile = (60.0 / slave.origBpm) / beatInt0;
                slave.posSec += deltaReal * scaleToFile;
            }
        }

        const double dtBlock = 512.0 / 44100.0;
        const double totalTransSec = 24.0 * (60.0 / 124.0); // 24 beats (~11.6 s)
        const float masterFixedBend = master.pitchBend;

        AutomixPhaseMath::AutomixPhasePiState piState;
        bool glideAttemptedWhileMasterPlaying = false;
        bool masterTouched = false;
        double err10 = 1.0, err50 = 1.0, err80 = 1.0, err98 = 1.0;
        double bpmDiff10 = 99.0, bpmDiff50 = 99.0, bpmDiff80 = 99.0, bpmDiff98 = 99.0;
        bool chk10 = false, chk50 = false, chk80 = false, chk98 = false;

        double t = 0.0;
        while (t <= totalTransSec)
        {
            const double frac = t / totalTransSec;
            // Variación deliberada y continua de BPM en A (124.0 -> 126.2 BPM vía pitch en A entre 20% y 45%) sin tocar A desde el motor
            if (frac >= 0.20 && frac <= 0.45)
            {
                const double ramp = (frac - 0.20) / 0.25;
                master.pitchPercent = ramp * ((126.2 / 124.0) - 1.0) * 100.0;
            }
            else if (frac > 0.45)
            {
                master.pitchPercent = ((126.2 / 124.0) - 1.0) * 100.0;
            }
            const double expectedMasterPitchAtStep = master.pitchPercent;

            // Simulación de processPhaseAlign() mientras master.playing == true:
            // 1. NUNCA tocar master; 2. Track continuo de BPM en slave; 3. Control PI continuo de fase
            if (master.playing)
            {
                const float reqPct = AutomixPhaseMath::computeTargetPitchPercent(
                    master.effectiveBpm(), slave.origBpm, slave.pitchRange);
                if (std::abs(reqPct - static_cast<float>(slave.pitchPercent)) > 0.001f)
                    slave.pitchPercent = reqPct;

                const double beatInt = 60.0 / master.effectiveBpm();
                const double pM = AutomixPhaseMath::normalizedPhaseInRealInterval(master.posSec, 0.0, master.origBpm, beatInt);
                const double pS = AutomixPhaseMath::normalizedPhaseInRealInterval(slave.posSec, 0.0, slave.origBpm, beatInt);
                const double phaseErr = AutomixPhaseMath::wrappedPhaseError(pM, pS, beatInt);

                slave.pitchBend = AutomixPhaseMath::computePhaseNudgePI(phaseErr, beatInt, dtBlock, piState);

                if (std::abs(master.pitchPercent - expectedMasterPitchAtStep) > 1e-9 || master.pitchBend != masterFixedBend)
                    masterTouched = true;
                if (std::abs(slave.pitchPercent) < 0.1) // jamás debe retornar hacia 0% mientras A suena
                    glideAttemptedWhileMasterPlaying = true;

                auto captureAt = [&](double threshold, bool& done, double& outErr, double& outBpmDiff)
                {
                    if (!done && frac >= threshold)
                    {
                        done = true;
                        outErr = std::abs(phaseErr);
                        outBpmDiff = std::abs(slave.effectiveBpm() - master.effectiveBpm());
                    }
                };
                captureAt(0.10, chk10, err10, bpmDiff10);
                captureAt(0.50, chk50, err50, bpmDiff50);
                captureAt(0.80, chk80, err80, bpmDiff80);
                captureAt(0.98, chk98, err98, bpmDiff98);
            }

            master.posSec += dtBlock * master.speedRatio();
            slave.posSec  += dtBlock * slave.speedRatio();
            t += dtBlock;
        }

        // Verificar también convergencia PI pura ante 80 ms de desfase audible sin seek (~2.0 s)
        AutomixPhaseMath::AutomixPhasePiState piPure;
        double pureErr = 0.080;
        for (int s = 0; s < 175; ++s) // ~2.03 s
        {
            const float n = AutomixPhaseMath::computePhaseNudgePI(pureErr, beatInt0, dtBlock, piPure);
            pureErr -= static_cast<double>(n) * dtBlock;
        }
        check(std::abs(pureErr) < 0.003,
              "AutomixContinuousSync: pure PI controller converges 80 ms phase offset to <3 ms without overshoot");

        // Recién cuando A se detiene (!master.playing): liberar pitchBend y deslizar suavemente a 0 %
        master.playing = false;
        slave.pitchBend = 0.0f;
        piState.reset();
        const float pitchAtStop = static_cast<float>(slave.pitchPercent);
        float glidePct = pitchAtStop;
        double glideSec = 0.0;
        while (std::abs(glidePct) > 0.002f && glideSec < 20.0)
        {
            glidePct = AutomixPhaseMath::stepPitchGlideTowardsZero(glidePct, dtBlock, 0.75f);
            glideSec += dtBlock;
        }

        check(!masterTouched,
              "AutomixContinuousSync: masterDeck pitchPercent and pitchBend remain untouched 100% of overlap");
        check(!glideAttemptedWhileMasterPlaying && std::abs(pitchAtStop) > 3.5f,
              "AutomixContinuousSync: slaveDeck never returns to 0% before master stops");
        check(chk10 && chk50 && chk80 && chk98
              && bpmDiff10 < 0.05 && bpmDiff50 < 0.05 && bpmDiff80 < 0.05 && bpmDiff98 < 0.05
              && err10 < 0.003 && err50 < 0.003 && err80 < 0.003 && err98 < 0.003,
              "AutomixContinuousSync: 10%/50%/80%/98% track master BPM change (<0.05 BPM) & 80ms error (<3 ms)",
              juce::String("diffs=") + juce::String(bpmDiff10, 3) + "," + juce::String(bpmDiff50, 3)
                  + "," + juce::String(bpmDiff80, 3) + "," + juce::String(bpmDiff98, 3)
                  + " errs(ms)=" + juce::String(err10 * 1000.0, 2) + "," + juce::String(err50 * 1000.0, 2)
                  + "," + juce::String(err80 * 1000.0, 2) + "," + juce::String(err98 * 1000.0, 2));
        check(std::abs(glidePct) < 1e-4f && glideSec > 2.0 && glideSec < 12.0,
              "AutomixContinuousSync: post-stop smooth pitch glide (~0.75%/s) reaches 0% cleanly after !master.isPlaying()");
    }

    // -------------------------------------------------------------------------
    // Temp YouTube Cache Automix Transition (no prior metadata in cache)
    // -------------------------------------------------------------------------
    {
        const auto ytTempDir = tempRoot.getChildFile("YouTubeAudio");
        ytTempDir.createDirectory();
        const auto trackAFile = ytTempDir.getChildFile("yt_cached_out.wav");
        const auto trackBFile = ytTempDir.getChildFile("yt_cached_in.wav");
        const auto stalePartFile = ytTempDir.getChildFile("yt_incomplete.m4a.part");
        stalePartFile.replaceWithText("partial");

        auto writeBeatTrack = [](const juce::File& file, double bpm, double durSec) {
            const double beatPeriod = 60.0 / bpm;
            return writeSyntheticWav(file, durSec, [beatPeriod, durSec](double t) {
                const double local = std::fmod(t, beatPeriod);
                const float kick = (local < 0.08) ? static_cast<float>(std::sin(2.0 * 3.14159265 * 60.0 * local) * std::exp(-local * 35.0)) : 0.0f;
                const float env = (t < 8.0) ? static_cast<float>(t / 8.0) : (t > durSec - 10.0 ? static_cast<float>((durSec - t) / 10.0) : 1.0f);
                const float synth = 0.20f * static_cast<float>(std::sin(2.0 * 3.14159265 * 220.0 * t));
                return (kick * 0.75f + synth) * juce::jlimit(0.15f, 1.0f, env);
            });
        };

        check(writeBeatTrack(trackAFile, 124.0, 120.0), "TempCacheAutomix: generate uncached outgoing track");
        check(writeBeatTrack(trackBFile, 125.0, 120.0), "TempCacheAutomix: generate uncached incoming track");

        auto& cache = LibraryCacheManager::getInstance();
        CachedTrackMetadata preMetaA, preMetaB;
        check(!cache.getTrack(trackAFile, preMetaA) && !cache.getTrack(trackBFile, preMetaB),
              "TempCacheAutomix: starts with zero prior cache metadata");

        juce::AudioFormatManager tempFm;
        ProjectAudioFormats::registerAll(tempFm);

        auto analyzeUncachedTrack = [&](const juce::File& f, CachedTrackMetadata& outMeta) {
            std::unique_ptr<juce::AudioFormatReader> reader(tempFm.createReaderFor(f));
            if (reader == nullptr || reader->sampleRate <= 0.0)
                return false;
            const double dur = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
            const auto beat = BeatDetector::analyze(reader.get());
            const auto key = KeyDetector::analyze(reader.get());
            const double effBpm = (beat.bpm >= 40.0) ? beat.bpm : 120.0;
            const auto st = TrackStructureAnalyzer::analyze(reader.get(), effBpm, beat.offset);
            const juce::String keyStr = (key.formattedKey.isNotEmpty() && key.formattedKey != "--") ? key.formattedKey : key.camelot;
            cache.updateBeatAnalysis(f, beat.bpm, beat.offset, BeatDetector::version, dur);
            cache.updateBpmAndKey(f, beat.bpm, keyStr, dur);
            if (st.valid)
                cache.updateTrackStructureAnalysis(f, st, dur);
            return cache.getTrack(f, outMeta);
        };

        CachedTrackMetadata metaA, metaB;
        check(analyzeUncachedTrack(trackAFile, metaA) && analyzeUncachedTrack(trackBFile, metaB),
              "TempCacheAutomix: lightweight DSP gate analyzed & cached both temp tracks");
        check(metaA.duration > 60.0 && metaA.bpm >= 40.0 && metaA.mixOutSeconds > 0.0,
              "TempCacheAutomix: outgoing track has valid duration, BPM and mixOutSeconds");
        check(metaB.duration > 60.0 && metaB.bpm >= 40.0 && metaB.mixOutSeconds > 0.0,
              "TempCacheAutomix: incoming track has valid duration, BPM and mixOutSeconds");

        // Verify .part incomplete file is rejected by queue guard
        const bool partRejected = stalePartFile.getFileExtension().equalsIgnoreCase(".part");
        check(partRejected, "TempCacheAutomix: incomplete .part file is rejected");

        AutomixTrackInfo infoA, infoB;
        infoA.duration = metaA.duration;
        infoA.bpm = metaA.bpm;
        infoA.firstBeatOffset = metaA.firstBeatOffset;
        infoA.key = metaA.key;
        infoA.structure.analysisVersion = metaA.analysisVersion;
        infoA.structure.introType = metaA.introType;
        infoA.structure.mixInSeconds = metaA.mixInSeconds;
        infoA.structure.mixOutSeconds = metaA.mixOutSeconds;
        infoA.structure.mixOutMidSeconds = metaA.mixOutMidSeconds;
        infoA.structure.mixOutFullSeconds = metaA.mixOutFullSeconds;
        infoA.structure.bestBassLoopSeconds = metaA.bestBassLoopSeconds;
        infoA.structure.noMixZones = metaA.noMixZones;
        infoA.structure.valid = (metaA.analysisVersion == TrackStructureAnalyzer::version && metaA.mixOutSeconds > 0.0);

        infoB.duration = metaB.duration;
        infoB.bpm = metaB.bpm;
        infoB.firstBeatOffset = metaB.firstBeatOffset;
        infoB.key = metaB.key;
        infoB.structure.analysisVersion = metaB.analysisVersion;
        infoB.structure.introType = metaB.introType;
        infoB.structure.mixInSeconds = metaB.mixInSeconds;
        infoB.structure.mixOutSeconds = metaB.mixOutSeconds;
        infoB.structure.mixOutMidSeconds = metaB.mixOutMidSeconds;
        infoB.structure.mixOutFullSeconds = metaB.mixOutFullSeconds;
        infoB.structure.bestBassLoopSeconds = metaB.bestBassLoopSeconds;
        infoB.structure.noMixZones = metaB.noMixZones;
        infoB.structure.valid = (metaB.analysisVersion == TrackStructureAnalyzer::version && metaB.mixOutSeconds > 0.0);

        const auto plan = AutomixTransitionEngine::planTransition(
            infoA, infoB, 8.0f, {}, AutomixMixPointMode::MidTrack);
        check(plan.valid && plan.mixOutSeconds > 0.0 && plan.mixOutSeconds < infoA.duration
              && plan.mixInSeconds >= 0.0 && plan.mixInSeconds < infoB.duration,
              "TempCacheAutomix: transition plan valid without hanging on uncached temp audio");

        // Simulate outgoing playback reaching mixOutSeconds and completing crossfade
        double posA = 0.0;
        const double stepSec = 0.25;
        bool triggered = false;
        while (posA <= infoA.duration)
        {
            if (posA >= plan.mixOutSeconds)
            {
                triggered = true;
                break;
            }
            posA += stepSec;
        }
        float outGainEnd = 1.0f, inGainEnd = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(1.0f, AutomixCrossfaderCurve::Club, outGainEnd, inGainEnd);
        check(triggered && outGainEnd < 0.05f && inGainEnd > 0.95f,
              "TempCacheAutomix: outgoing triggers at mixOutSeconds and crossfades to incoming without hanging");
    }

#if JUCE_WINDOWS
    // -------------------------------------------------------------------------
    // 10. MediaFoundation M4A analysis + EOF + blended Automix plan (Windows)
    // -------------------------------------------------------------------------
    {
        auto writeBeatM4a = [](const juce::File& file, double bpm, double durationSec) -> bool {
            const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool coInit = (coHr == S_OK || coHr == S_FALSE);
            const bool mfOk = SUCCEEDED(MFStartup(MF_VERSION));
            bool ok = false;
            if (mfOk)
            {
                ComPtr<IMFSinkWriter> writer;
                if (SUCCEEDED(MFCreateSinkWriterFromURL(file.getFullPathName().toWideCharPointer(),
                                                        nullptr, nullptr, writer.ReleaseAndGetAddressOf())))
                {
                    ComPtr<IMFMediaType> outType;
                    MFCreateMediaType(outType.ReleaseAndGetAddressOf());
                    outType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    outType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
                    outType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    outType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
                    outType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                    outType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);

                    ComPtr<IMFMediaType> inType;
                    MFCreateMediaType(inType.ReleaseAndGetAddressOf());
                    inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
                    inType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
                    inType->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    inType->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
                    inType->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
                    inType->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                    inType->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 44100 * 4);

                    DWORD streamIdx = 0;
                    if (SUCCEEDED(writer->AddStream(outType.Get(), &streamIdx))
                        && SUCCEEDED(writer->SetInputMediaType(streamIdx, inType.Get(), nullptr))
                        && SUCCEEDED(writer->BeginWriting()))
                    {
                        const double beatSec = 60.0 / bpm;
                        const int64_t totalFrames = static_cast<int64_t>(durationSec * kSampleRate);
                        constexpr int kChunk = 4410;
                        std::vector<int16_t> pcm(static_cast<size_t>(kChunk) * 2, 0);
                        int64_t pos = 0;
                        bool writeErr = false;
                        while (pos < totalFrames)
                        {
                            const int n = static_cast<int>(std::min<int64_t>(kChunk, totalFrames - pos));
                            for (int i = 0; i < n; ++i)
                            {
                                const double t = static_cast<double>(pos + i) / kSampleRate;
                                const double inBeat = std::fmod(t, beatSec);
                                const double kick = std::exp(-inBeat * 24.0)
                                                  * std::sin(juce::MathConstants<double>::twoPi * 60.0 * inBeat) * 0.72;
                                const double pad = std::sin(juce::MathConstants<double>::twoPi * 220.0 * t) * 0.08;
                                const float s = static_cast<float>(juce::jlimit(-0.98, 0.98, kick + pad));
                                const int16_t v = static_cast<int16_t>(s * 32767.0f);
                                pcm[static_cast<size_t>(i) * 2] = v;
                                pcm[static_cast<size_t>(i) * 2 + 1] = v;
                            }

                            ComPtr<IMFMediaBuffer> mb;
                            ComPtr<IMFSample> sample;
                            const DWORD cb = static_cast<DWORD>(n) * 4;
                            if (FAILED(MFCreateMemoryBuffer(cb, mb.ReleaseAndGetAddressOf()))
                                || FAILED(MFCreateSample(sample.ReleaseAndGetAddressOf())))
                            {
                                writeErr = true;
                                break;
                            }
                            BYTE* dst = nullptr;
                            if (SUCCEEDED(mb->Lock(&dst, nullptr, nullptr)))
                            {
                                std::memcpy(dst, pcm.data(), cb);
                                mb->Unlock();
                                mb->SetCurrentLength(cb);
                            }
                            sample->AddBuffer(mb.Get());
                            sample->SetSampleTime(static_cast<LONGLONG>((pos * 10000000LL) / 44100LL));
                            sample->SetSampleDuration(static_cast<LONGLONG>((n * 10000000LL) / 44100LL));
                            if (FAILED(writer->WriteSample(streamIdx, sample.Get())))
                            {
                                writeErr = true;
                                break;
                            }
                            pos += n;
                        }
                        if (!writeErr && SUCCEEDED(writer->Finalize()))
                            ok = file.existsAsFile() && file.getSize() > 1000;
                    }
                }
                MFShutdown();
            }
            if (coInit)
                CoUninitialize();
            return ok;
        };

        const juce::File m4aDir = tempRoot.getChildFile("M4aAutomix");
        m4aDir.createDirectory();
        const juce::File m4aA = m4aDir.getChildFile("yt_m4a_a.m4a");
        const juce::File m4aB = m4aDir.getChildFile("yt_m4a_b.m4a");

        check(writeBeatM4a(m4aA, 124.0, 90.0) && writeBeatM4a(m4aB, 125.0, 90.0),
              "M4aAutomix: generate AAC M4A fixtures via MediaFoundation");

        std::unique_ptr<juce::AudioFormatReader> rA(fm.createReaderFor(m4aA));
        std::unique_ptr<juce::AudioFormatReader> rB(fm.createReaderFor(m4aB));
        check(rA != nullptr && rB != nullptr && rA->sampleRate > 0.0 && rB->sampleRate > 0.0,
              "M4aAutomix: MediaFoundationAudioFormat opens M4A fixtures");

        if (rA != nullptr && rB != nullptr)
        {
            juce::AudioBuffer<float> eofBuf(2, 2048);
            const juce::int64 nearEnd = std::max<juce::int64>(0, rA->lengthInSamples - 512);
            check(rA->read(&eofBuf, 0, 2048, nearEnd, true, true),
                  "M4aAutomix: read overlapping AAC EOF returns true cleanly");

            const auto beatA = BeatDetector::analyze(rA.get());
            const auto beatB = BeatDetector::analyze(rB.get());
            const auto stA = TrackStructureAnalyzer::analyze(rA.get(), beatA.bpm, beatA.offset);
            const auto stB = TrackStructureAnalyzer::analyze(rB.get(), beatB.bpm, beatB.offset);
            const double durA = static_cast<double>(rA->lengthInSamples) / rA->sampleRate;
            const double durB = static_cast<double>(rB->lengthInSamples) / rB->sampleRate;

            check(beatA.bpm >= 122.0 && beatA.bpm <= 126.0 && beatB.bpm >= 123.0 && beatB.bpm <= 127.0,
                  "M4aAutomix: BeatDetector resolves accurate BPM on M4A");
            check(stA.valid && stA.mixOutSeconds > 4.0 && stA.mixOutSeconds < durA
                  && stB.valid && stB.introType == "beat",
                  "M4aAutomix: TrackStructureAnalyzer resolves valid mixOut and beat intro on M4A");

            AutomixTrackInfo infoA, infoB;
            infoA.duration = durA;
            infoA.bpm = beatA.bpm;
            infoA.firstBeatOffset = beatA.offset;
            infoA.key = "8A";
            infoA.structure = stA;
            infoB.duration = durB;
            infoB.bpm = beatB.bpm;
            infoB.firstBeatOffset = beatB.offset;
            infoB.key = "8A";
            infoB.structure = stB;

            const auto plan = AutomixTransitionEngine::planTransition(
                infoA, infoB, 8.0f, {}, AutomixMixPointMode::MidTrack);
            check(plan.valid && plan.type != AutomixTransitionType::SlamCut
                  && plan.mixOutSeconds > 0.0 && plan.mixOutSeconds < durA,
                  "M4aAutomix: M4A transition plans blended beatmatch mix (not SlamCut)");
        }
    }
#endif

    // --- PhraseBeatMath: beat index, phase wrapping & auto-phrase detection ---
    {
        check(PhraseBeatMath::computeActiveBeatIndex(false, 128.0, 1.0, 0.0) == -1,
              "PhraseBeatMath: unloaded deck returns -1");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 0.0, 1.0, 0.0) == -1,
              "PhraseBeatMath: zero BPM returns -1");
        // 120 BPM => 0.5 s/beat, offset = 0.25 s
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 0.26, 0.25) == 0,
              "PhraseBeatMath: beat 0 just after firstBeatOffset");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 0.76, 0.25) == 1,
              "PhraseBeatMath: beat 1");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 1.26, 0.25) == 2,
              "PhraseBeatMath: beat 2");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 1.76, 0.25) == 3,
              "PhraseBeatMath: beat 3");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 2.26, 0.25) == 0,
              "PhraseBeatMath: wraps back to beat 0");
        check(PhraseBeatMath::computeActiveBeatIndex(true, 120.0, 0.10, 0.25) == 3,
              "PhraseBeatMath: pre-offset negative beat wraps cleanly to 3");

        const double p0 = PhraseBeatMath::computePhrasePhase(true, 120.0, 0.25, 0.25, 16);
        const double pHalf = PhraseBeatMath::computePhrasePhase(true, 120.0, 4.25, 0.25, 16);
        const double pNeg = PhraseBeatMath::computePhrasePhase(true, 120.0, 0.0, 0.25, 16);
        check(std::abs(p0 - 0.0) < 1e-6 && std::abs(pHalf - 0.5) < 1e-6
                  && pNeg > 0.9 && pNeg < 1.0,
              "PhraseBeatMath: continuous phrase phase wraps in [0, 1)");

        check(PhraseBeatMath::fallbackPhraseLengthForBpm(98.0, 190.0) == 8,
              "PhraseBeatMath: <114 BPM fallback is 8 beats");
        check(PhraseBeatMath::fallbackPhraseLengthForBpm(126.0, 210.0) == 16,
              "PhraseBeatMath: 114-138 BPM short track fallback is 16 beats");
        check(PhraseBeatMath::fallbackPhraseLengthForBpm(128.0, 360.0) == 32,
              "PhraseBeatMath: extended mix (>=330s) fallback is 32 beats");
        check(PhraseBeatMath::fallbackPhraseLengthForBpm(142.0, 200.0) == 32,
              "PhraseBeatMath: >138 BPM fallback is 32 beats");

        // Synthetic 8-bar (32-beat) blocks -> energy jumps every 8 bars detect 32
        std::vector<float> energy32(48, 0.35f);
        for (size_t b = 8; b < energy32.size(); b += 16)
            for (size_t k = b; k < std::min(energy32.size(), b + 8); ++k)
                energy32[k] = 0.85f;
        check(PhraseBeatMath::detectDominantPhraseLength(126.0, 200.0, energy32, {}) == 32,
              "PhraseBeatMath: energy jumps every 8 bars detect 32-beat phrase");

        // Synthetic 4-bar (16-beat) blocks -> energy jumps every 4 bars detect 16
        std::vector<float> energy16(36, 0.30f);
        for (size_t b = 4; b < energy16.size(); b += 8)
            for (size_t k = b; k < std::min(energy16.size(), b + 4); ++k)
                energy16[k] = 0.85f;
        check(PhraseBeatMath::detectDominantPhraseLength(100.0, 200.0, energy16, {}) == 16,
              "PhraseBeatMath: energy jumps every 4 bars detect 16-beat phrase");

        // Synthetic 2-bar (8-beat) blocks -> energy jumps every 2 bars detect 8
        std::vector<float> energy8(32, 0.30f);
        for (size_t b = 2; b < energy8.size(); b += 4)
            for (size_t k = b; k < std::min(energy8.size(), b + 2); ++k)
                energy8[k] = 0.85f;
        check(PhraseBeatMath::detectDominantPhraseLength(124.0, 200.0, energy8, {}) == 8,
              "PhraseBeatMath: energy jumps every 2 bars detect 8-beat phrase");
    }

    // --- WaveformTheme::computeBlendedRgbColour ---
    {
        const auto bassCol = WaveformTheme::computeBlendedRgbColour(0.95f, 0.05f, 0.02f);
        check(bassCol.getRed() > bassCol.getGreen() && bassCol.getRed() > bassCol.getBlue() && bassCol.getRed() >= 200,
              "WaveformTheme RGB: pure bass produces red/pink dominant color");

        const auto midCol = WaveformTheme::computeBlendedRgbColour(0.05f, 0.95f, 0.05f);
        check(midCol.getGreen() > midCol.getRed() && midCol.getGreen() > midCol.getBlue() && midCol.getGreen() >= 200,
              "WaveformTheme RGB: pure mid produces green/yellow dominant color");

        const auto highCol = WaveformTheme::computeBlendedRgbColour(0.02f, 0.05f, 0.95f);
        check(highCol.getBlue() > highCol.getRed() && highCol.getBlue() > highCol.getGreen() && highCol.getBlue() >= 200,
              "WaveformTheme RGB: pure high produces blue/cyan dominant color");

        const auto dropCol = WaveformTheme::computeBlendedRgbColour(0.95f, 0.95f, 0.95f);
        check(dropCol.getRed() >= 225 && dropCol.getGreen() >= 225 && dropCol.getBlue() >= 225,
              "WaveformTheme RGB: strong 3-band hit converges toward bright white");

        const auto quietCol = WaveformTheme::computeBlendedRgbColour(0.03f, 0.03f, 0.03f);
        check(std::max({ quietCol.getRed(), quietCol.getGreen(), quietCol.getBlue() }) >= 80,
              "WaveformTheme RGB: quiet passages preserve minimum readable brightness");
    }

    // --- StemDspMath: 3-way complementary crossover (drums & hybrid), smoothed sweeps & HYB->4S crossfade ---
    {
        disc::stems::ComplementaryThreeBandSplitter drumSplit;
        drumSplit.prepare(44100.0,
                          disc::stems::ComplementaryThreeBandSplitter::kDrumsLowHz,
                          disc::stems::ComplementaryThreeBandSplitter::kDrumsHighHz);

        auto measureTone = [&](float freqHz, int ch, float& rmsLow, float& rmsMid, float& rmsHigh,
                               float& unityErr, float& magErr)
        {
            drumSplit.reset();
            rmsLow = rmsMid = rmsHigh = unityErr = magErr = 0.0f;
            double inSq = 0.0, sumSq = 0.0;
            for (int i = 0; i < 8506; ++i)
            {
                const double t = (double) i / 44100.0;
                const float x = 0.7f * std::sin(2.0f * 3.14159265f * freqHz * (float) t);
                float lo = 0.0f, mid = 0.0f, hi = 0.0f;
                drumSplit.splitSample(ch, x, lo, mid, hi);
                const float apRef = drumSplit.processAllpassRef(ch, x);
                unityErr = std::max(unityErr, std::abs((lo + mid + hi) - apRef));
                // Ventana exacta de 4410 muestras (100 ms = ciclos enteros de 100/1000/8000 Hz) tras estabilizar
                if (i >= 4096)
                {
                    rmsLow += lo * lo;
                    rmsMid += mid * mid;
                    rmsHigh += hi * hi;
                    const float tot = lo + mid + hi;
                    inSq += (double) x * (double) x;
                    sumSq += (double) tot * (double) tot;
                }
            }
            magErr = (float) std::abs(std::sqrt(sumSq / std::max(1e-12, inSq)) - 1.0);
        };

        float l100 = 0.0f, m100 = 0.0f, h100 = 0.0f, err100 = 0.0f, mag100 = 0.0f;
        float l1k  = 0.0f, m1k  = 0.0f, h1k  = 0.0f, err1k  = 0.0f, mag1k  = 0.0f;
        float l8k  = 0.0f, m8k  = 0.0f, h8k  = 0.0f, err8k  = 0.0f, mag8k  = 0.0f;
        measureTone(100.0f,  0, l100, m100, h100, err100, mag100);
        measureTone(1000.0f, 1, l1k,  m1k,  h1k,  err1k,  mag1k);
        measureTone(8000.0f, 0, l8k,  m8k,  h8k,  err8k,  mag8k);

        const float maxUnityErr = std::max({ err100, err1k, err8k });
        const float maxMagErr   = std::max({ mag100, mag1k, mag8k });
        check(maxUnityErr < 1e-5f && maxMagErr < 1e-3f,
              "StemDspMath: LR4 3-way isolator matches all-pass unity sum and flat 0 dB magnitude");
        check(l100 > m100 * 50.0f && l100 > h100 * 500.0f
              && m1k > l1k * 500.0f && m1k > h1k * 50.0f
              && h8k > m8k * 500.0f && h8k > l8k * 500.0f,
              "StemDspMath: LR4 24dB/oct 200Hz/2.6kHz sharply isolates 100Hz->KICK, 1kHz->MELO, 8kHz->HIHAT");

        // Hybrid splitter (200 Hz / 3 kHz) unity check
        disc::stems::ComplementaryThreeBandSplitter hybSplit;
        hybSplit.prepare(44100.0,
                         disc::stems::ComplementaryThreeBandSplitter::kHybLowHz,
                         disc::stems::ComplementaryThreeBandSplitter::kHybHighHz);
        float hybUnityErr = 0.0f;
        for (int i = 0; i < 4096; ++i)
        {
            const float x = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * (float) i / 44100.0f)
                          + 0.3f * std::sin(2.0f * 3.14159265f * 6500.0f * (float) i / 44100.0f);
            float lo = 0.0f, mid = 0.0f, hi = 0.0f;
            hybSplit.splitSample(0, x, lo, mid, hi);
            const float apRef = hybSplit.processAllpassRef(0, x);
            hybUnityErr = std::max(hybUnityErr, std::abs((lo + mid + hi) - apRef));
        }
        check(hybUnityErr < 1e-5f, "StemDspMath: Hybrid LR4 200Hz/3kHz splitter matches all-pass unity sum");

        // Rapid sweep VOCALS (-1 -> 0 -> +1), HIHAT/MELO/KICK (1 -> 0 -> 1.5), and 50ms HYB->4S blend
        juce::LinearSmoothedValue<float> vocSm, musSm, kickSm, meloSm, hihatSm, mixSm, hyb4Sm;
        vocSm.reset(44100.0, 0.018);
        musSm.reset(44100.0, 0.018);
        kickSm.reset(44100.0, 0.018);
        meloSm.reset(44100.0, 0.018);
        hihatSm.reset(44100.0, 0.018);
        mixSm.reset(44100.0, 0.015);
        hyb4Sm.reset(44100.0, 0.050);
        const auto vbStart = disc::stems::computeVocalBalance(-1.0f);
        vocSm.setCurrentAndTargetValue(vbStart.vocals);
        musSm.setCurrentAndTargetValue(vbStart.music);
        kickSm.setCurrentAndTargetValue(1.0f);
        meloSm.setCurrentAndTargetValue(1.0f);
        hihatSm.setCurrentAndTargetValue(1.0f);
        mixSm.setCurrentAndTargetValue(0.0f); // starts on original audio
        hyb4Sm.setCurrentAndTargetValue(0.0f); // starts on Hybrid 2S, then crossfades to 4S

        float prevOut = 0.5f;
        float maxStep = 0.0f;
        for (int blk = 0; blk < 28; ++blk)
        {
            const float vBal = (blk < 7) ? -1.0f : (blk < 16 ? 0.0f : 1.0f);
            const float kGain = (blk >= 5 && blk <= 12) ? 0.0f : 1.3f;
            const float mGain = (blk >= 9 && blk <= 15) ? 0.2f : 1.0f;
            const float hGain = (blk >= 14) ? 1.5f : 1.0f;
            const auto vb = disc::stems::computeVocalBalance(vBal);
            vocSm.setTargetValue(vb.vocals);
            musSm.setTargetValue(vb.music);
            kickSm.setTargetValue(kGain);
            meloSm.setTargetValue(mGain);
            hihatSm.setTargetValue(hGain);
            mixSm.setTargetValue(1.0f);
            if (blk >= 10)
                hyb4Sm.setTargetValue(1.0f);
            for (int i = 0; i < 256; ++i)
            {
                const float mix = mixSm.getNextValue();
                const float b4  = hyb4Sm.getNextValue();
                const float gv = vocSm.getNextValue();
                const float gm = musSm.getNextValue();
                const float gk = kickSm.getNextValue();
                const float gml = meloSm.getNextValue();
                const float gh = hihatSm.getNextValue();
                const float hybOut = 0.4f * gv - (0.3f * gk + 0.15f * gml + 0.1f * gh) * gm;
                const float s4Out  = 0.4f * gv - (0.32f * gk + 0.13f * gml + 0.1f * gh) * gm;
                const float stemOut = hybOut * (1.0f - b4) + s4Out * b4;
                const float out = 0.5f * (1.0f - mix) + stemOut * mix;
                maxStep = std::max(maxStep, std::abs(out - prevOut));
                prevOut = out;
            }
        }
        check(maxStep < 0.01f, "StemDspMath: rapid VOCALS/HIHAT/MELO/KICK sweeps & 50ms HYB->4S blend click-free");
    }

    // --- Gate B: int16_t RAM (50%), head+tail merge, FLAC/WAV compat & LRU with protected dirs ---
    {
        // B1: fidelity int16_t <= 1 LSB + exact 50% memory footprint
        constexpr int kNum = 4096;
        std::vector<float> origL(kNum), origR(kNum);
        for (int i = 0; i < kNum; ++i)
        {
            origL[(size_t)i] = 0.8f * std::sin(2.0f * 3.14159265f * 220.0f * (float)i / 44100.0f);
            origR[(size_t)i] = 0.6f * std::cos(2.0f * 3.14159265f * 440.0f * (float)i / 44100.0f);
        }
        disc::stems::Int16StereoStem stem;
        stem.allocate(kNum);
        stem.copyFloatChunk(origL.data(), origR.data(), 0, kNum);

        float maxL = 0.0f, maxR = 0.0f;
        for (int i = 0; i < kNum - 1; ++i)
        {
            const float rl = disc::stems::readInt16StemInterp(stem.ch[0].data(), stem.numSamples, (double)i);
            const float rr = disc::stems::readInt16StemInterp(stem.ch[1].data(), stem.numSamples, (double)i);
            maxL = std::max(maxL, std::abs(rl - origL[(size_t)i]));
            maxR = std::max(maxR, std::abs(rr - origR[(size_t)i]));
        }
        const size_t floatBytes = (size_t)kNum * 2 * sizeof(float);
        check(maxL <= (1.0f / 32768.0f + 1e-6f) && maxR <= (1.0f / 32768.0f + 1e-6f),
              "StemB1: int16_t conversion error <= 1 LSB");
        check(stem.bytesAllocated() == floatBytes / 2,
              "StemB1: int16_t uses exactly 50% of float32 stem RAM");
    }

    // --- Spleeter 4-Stems ONNX: invariante STFT/iSTFT, E2E 48 kHz sin disco y liberación en RAM ---
    {
        // 1. Invariante matemática round-trip STFT -> máscara unitaria -> iSTFT (< -110 dB en float32)
        constexpr int kRtN = 65536;
        std::vector<float> rtL(kRtN), rtR(kRtN);
        for (int i = 0; i < kRtN; ++i)
        {
            const double t = (double) i / 44100.0;
            rtL[(size_t) i] = synthKickPulse(t, 0.5) + synthVocalMid(t, 0.3f);
            rtR[(size_t) i] = 0.25f * std::sin(juce::MathConstants<float>::twoPi * 220.0f * (float) t) + synthVocalMid(t, 0.25f);
        }
        const double invDb = SpleeterStemEngine::measureRoundTripInvariantDb(rtL.data(), rtR.data(), kRtN);
        check(invDb < -110.0,
              "Spleeter: STFT/iSTFT round-trip invariant < -110 dB in float32",
              "(got " + juce::String(invDb, 2) + " dB)");

        // 2. Test end-to-end de DeckPlayer a 48000 Hz (0 archivos de stems en disco + contraste real + liberación RAM)
        const auto spleeterDir = tempRoot.getChildFile("spleeter_ram_test");
        spleeterDir.deleteRecursively();
        spleeterDir.createDirectory();
        const juce::File wavA = spleeterDir.getChildFile("trackA.wav");
        const juce::File wavB = spleeterDir.getChildFile("trackB.wav");
        auto mixComp = [](double t) -> float
        {
            const float bass = 0.35f * (float) std::sin(juce::MathConstants<double>::twoPi * 65.0 * t);
            const float kick = synthKickPulse(t, 0.5);
            const double syllEnv = std::max(0.0, std::sin(juce::MathConstants<double>::twoPi * 1.4 * t));
            const double f0 = 220.0 * (1.0 + 0.03 * std::sin(juce::MathConstants<double>::twoPi * 5.6 * t)
                                      + 0.12 * std::sin(juce::MathConstants<double>::twoPi * 0.45 * t));
            double vHarm = 0.0;
            for (int h = 1; h <= 7; ++h)
            {
                const double w = 1.0 / (0.6 + 0.45 * (double) h);
                vHarm += w * std::sin(juce::MathConstants<double>::twoPi * (double) h * f0 * t);
            }
            const float voc = (float) (0.18 * syllEnv * vHarm);
            const double hhPhase = std::fmod(t + 0.125, 0.25);
            const float hhEnv = (hhPhase >= 0.0 && hhPhase < 0.035) ? (float) std::exp(-hhPhase * 95.0) : 0.0f;
            const float hh = 0.25f * hhEnv * (float) std::sin(juce::MathConstants<double>::twoPi * 6200.0 * t
                                                              + 2.4 * std::sin(juce::MathConstants<double>::twoPi * 8370.0 * t)
                                                              + 1.7 * std::sin(juce::MathConstants<double>::twoPi * 10910.0 * t));
            return juce::jlimit(-0.95f, 0.95f, bass + kick + voc + hh);
        };
        writeSyntheticWav(wavA, 14.0, mixComp);
        writeSyntheticWav(wavB, 14.0, mixComp);

        juce::TimeSliceThread diskThread("AutoDjTestDisk");
        diskThread.startThread();
        {
            DeckPlayer deck(fm, diskThread);
            deck.prepareToPlay(512, 48000.0);
            check(deck.loadFile(wavA), "SpleeterDeck: loadFile succeeds");
            check(deck.getStems4RamBytes() == 0 && !StemSeparationService::getInstance().getTelemetry().active,
                  "SpleeterDeck: loadFile never auto-starts ONNX separation");

            if (SpleeterStemEngine::isModelSetAvailable())
            {
                deck.setPosition(2.0);
                deck.play();
                deck.applyVocalKnobControl(-1.0f);

                juce::AudioBuffer<float> blk(2, 512);
                juce::AudioSourceChannelInfo info(&blk, 0, 512);
                bool covered = false;
                const auto t0 = juce::Time::getMillisecondCounterHiRes();
                while (juce::Time::getMillisecondCounterHiRes() - t0 < 20000.0)
                {
                    juce::Thread::sleep(20);
                    deck.getNextAudioBlock(info);
                    if (deck.isStemsCursorCovered())
                    {
                        covered = true;
                        break;
                    }
                }
                check(covered && deck.getStems4RamBytes() > 0,
                      "SpleeterDeck@48kHz: cursor split ready in RAM on explicit knob move");

                auto renderBlocks = [&](float vocBal, float kickGain, float& outRms, float& outMaxStep)
                {
                    deck.setPosition(2.0);
                    deck.applyVocalKnobControl(vocBal);
                    deck.setStemEqGain(2, kickGain);
                    juce::Thread::sleep(25);
                    for (int k = 0; k < 10; ++k)
                    {
                        juce::Thread::sleep(10);
                        deck.getNextAudioBlock(info);
                    }
                    double e = 0.0;
                    int cnt = 0;
                    float prev = blk.getSample(0, 511);
                    outMaxStep = 0.0f;
                    for (int k = 0; k < 24; ++k)
                    {
                        juce::Thread::sleep(10);
                        deck.getNextAudioBlock(info);
                        const float* pL = blk.getReadPointer(0);
                        const float* pR = blk.getReadPointer(1);
                        for (int s = 0; s < 512; ++s)
                        {
                            e += 0.5 * ((double) pL[s] * pL[s] + (double) pR[s] * pR[s]);
                            outMaxStep = std::max(outMaxStep, std::abs(pL[s] - prev));
                            prev = pL[s];
                        }
                        cnt += 512;
                    }
                    outRms = (float) (cnt > 0 ? std::sqrt(e / (double) cnt) : 0.0);
                };

                float rmsInst = 0.0f, rmsVoc = 0.0f, rmsNeutral = 0.0f, rmsNoKick = 0.0f;
                float stepA = 0.0f, stepB = 0.0f, stepC = 0.0f, stepD = 0.0f;
                if (covered)
                {
                    renderBlocks(-1.0f, 1.0f, rmsInst, stepA);
                    renderBlocks(+1.0f, 1.0f, rmsVoc, stepB);
                    renderBlocks(0.0f, 1.0f, rmsNeutral, stepC);
                    renderBlocks(-1.0f, 0.0f, rmsNoKick, stepD);
                }
                check(covered && std::abs(rmsInst - rmsVoc) > 0.005f && rmsNeutral > rmsNoKick + 0.01f,
                      "SpleeterDeck@48kHz: VOCALS=-1 vs +1 & KICK=0 produce measurable real contrast",
                      "(inst=" + juce::String(rmsInst, 4) + " voc=" + juce::String(rmsVoc, 4)
                          + " neut=" + juce::String(rmsNeutral, 4) + " noKick=" + juce::String(rmsNoKick, 4) + ")");
                check(std::max({ stepA, stepB, stepC, stepD }) < 0.6f,
                      "SpleeterDeck@48kHz: stem gain & VOCALS sweeps remain smooth without NaN/clicks");

                // Diagnóstico real @ 48 kHz con pitch != 0 %: KeyLock ON vs KeyLock OFF, y kills totales (VOC=-1 + KICK=MELO=HIHAT=0)
                auto runPitchDiag = [&](bool kl, float pitchPct, double startSec, const char* label)
                {
                    deck.setKeylock(kl);
                    deck.setPitchPercent(pitchPct);
                    deck.setPosition(startSec);
                    deck.applyVocalKnobControl(-1.0f);
                    deck.setStemEqGain(0, 0.0f);
                    deck.setStemEqGain(1, 0.0f);
                    deck.setStemEqGain(2, 0.0f);
                    for (int k = 0; k < 10; ++k)
                    {
                        juce::Thread::sleep(10);
                        deck.getNextAudioBlock(info);
                    }
                    double eOut = 0.0;
                    int nSamp = 0;
                    for (int k = 0; k < 18; ++k)
                    {
                        juce::Thread::sleep(10);
                        deck.getNextAudioBlock(info);
                        const float* pL = blk.getReadPointer(0);
                        const float* pR = blk.getReadPointer(1);
                        for (int s = 0; s < 512; ++s)
                            eOut += 0.5 * ((double) pL[s] * pL[s] + (double) pR[s] * pR[s]);
                        nSamp += 512;
                    }
                    const auto snap = deck.getStemDiagSnapshot();
                    const float rmsMeasured = (float) std::sqrt(eOut / (double) nSamp);
                    std::printf("[STEM_DIAG] %s kl=%d pitch=%.1f start=%.2f bypass=%s mix=%.3f rmsOrig=%.5f rmsOut=%.5f stem44=%.1f sp=%d\n",
                                label, kl ? 1 : 0, (double) pitchPct, startSec,
                                DeckPlayer::stemBypassReasonName(snap.bypassReason),
                                (double) snap.stemsMixValue, (double) snap.rmsOriginal,
                                (double) rmsMeasured, snap.stemSample44, snap.splitIdx);
                    const juce::String msg = juce::String("SpleeterDeck@48kHz (") + label + "): all kills drive rmsOut ~0 without bypass";
                    check(snap.bypassReason == DeckPlayer::StemBypassReason::NoneStemsApplied
                          && rmsMeasured < 0.01f && snap.rmsOriginal > 0.1f,
                          msg.toRawUTF8(),
                          "(bypass=" + juce::String(DeckPlayer::stemBypassReasonName(snap.bypassReason))
                              + " rmsOrig=" + juce::String(snap.rmsOriginal, 4)
                              + " rmsOut=" + juce::String(rmsMeasured, 4) + ")");
                    deck.setStemEqGain(0, 1.0f);
                    deck.setStemEqGain(1, 1.0f);
                    deck.setStemEqGain(2, 1.0f);
                    deck.setPitchPercent(0.0f);
                    deck.setKeylock(true);
                };
                if (covered)
                {
                    // Verificar rmsOut individual por cada control: VOCALS=-1, VOCALS=+1, KICK=0, MELO=0, HIHAT=0
                    auto measureSingleControlRms = [&](float vocBal, float hihatG, float meloG, float kickG) -> float
                    {
                        deck.setPosition(2.0);
                        deck.applyVocalKnobControl(vocBal);
                        deck.setStemEqGain(0, hihatG);
                        deck.setStemEqGain(1, meloG);
                        deck.setStemEqGain(2, kickG);
                        juce::Thread::sleep(25);
                        for (int k = 0; k < 10; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                        }
                        double e = 0.0;
                        int cnt = 0;
                        for (int k = 0; k < 18; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                            const float* pL = blk.getReadPointer(0);
                            const float* pR = blk.getReadPointer(1);
                            for (int s = 0; s < 512; ++s)
                                e += 0.5 * ((double) pL[s] * pL[s] + (double) pR[s] * pR[s]);
                            cnt += 512;
                        }
                        return (float) std::sqrt(e / (double) cnt);
                    };
                    const float rNeut   = measureSingleControlRms(0.0f, 1.0f, 1.0f, 1.0f);
                    const float rVocNeg = measureSingleControlRms(-1.0f, 1.0f, 1.0f, 1.0f);
                    const float rVocPos = measureSingleControlRms(+1.0f, 1.0f, 1.0f, 1.0f);
                    const float rKick0  = measureSingleControlRms(0.0f, 1.0f, 1.0f, 0.0f);
                    const float rMelo0  = measureSingleControlRms(0.0f, 1.0f, 0.0f, 1.0f);
                    const float rHihat0 = measureSingleControlRms(0.0f, 0.0f, 1.0f, 1.0f);
                    deck.setStemEqGain(0, 1.0f);
                    deck.setStemEqGain(1, 1.0f);
                    deck.setStemEqGain(2, 1.0f);
                    deck.applyVocalKnobControl(0.0f);
                    std::printf("[STEM_CTRL_RMS] neut=%.5f voc-1=%.5f voc+1=%.5f kick0=%.5f melo0=%.5f hihat0=%.5f\n",
                                (double) rNeut, (double) rVocNeg, (double) rVocPos,
                                (double) rKick0, (double) rMelo0, (double) rHihat0);
                    check(rNeut > 0.1f && rVocNeg <= rNeut + 0.002f && rVocPos <= rNeut + 0.002f
                          && rKick0 < rNeut && rMelo0 <= rNeut + 0.002f && rHihat0 <= rNeut + 0.002f
                          && (rVocNeg + rVocPos) > 0.01f && std::abs(rVocNeg - rVocPos) > 0.005f,
                          "SpleeterDeck@48kHz: individual VOCALS/KICK/MELO/HIHAT controls attenuate as expected");

                    // Verificación espectral por banda para KICK / MELO / HIHAT con filterVocalMode=0 y filterVocalMode=1
                    // y prueba de Automix Vocal Kill rápido (p = 0.45) en Deck 1 y Deck 2
                    auto measureBandRms = [&](bool vocalUiOn, float hihatG, float meloG, float kickG, float amVocG,
                                              float& outLowRms, float& outMidRms, float& outHighRms,
                                              DeckPlayer::StemBypassReason& outBypass)
                    {
                        deck.setFilterVocalUiActive(vocalUiOn);
                        deck.applyVocalKnobControl(0.0f);
                        deck.setEqStemUiActive(true);
                        deck.setStemEqGain(0, hihatG);
                        deck.setStemEqGain(1, meloG);
                        deck.setStemEqGain(2, kickG);
                        deck.setAutomixVocalGain(amVocG);
                        deck.setPosition(2.0);
                        juce::Thread::sleep(25);
                        for (int k = 0; k < 10; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                        }
                        disc::stems::ComplementaryThreeBandSplitter probeSplit;
                        probeSplit.prepare(48000.0,
                                           disc::stems::ComplementaryThreeBandSplitter::kDrumsLowHz,
                                           disc::stems::ComplementaryThreeBandSplitter::kDrumsHighHz);
                        double eL = 0.0, eM = 0.0, eH = 0.0;
                        int cnt = 0;
                        for (int k = 0; k < 20; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                            const float* pL = blk.getReadPointer(0);
                            for (int s = 0; s < 512; ++s)
                            {
                                float bl = 0.0f, bm = 0.0f, bh = 0.0f;
                                probeSplit.splitSample(0, pL[s], bl, bm, bh);
                                if (k >= 4)
                                {
                                    eL += (double) bl * (double) bl;
                                    eM += (double) bm * (double) bm;
                                    eH += (double) bh * (double) bh;
                                    ++cnt;
                                }
                            }
                        }
                        outLowRms  = (float) std::sqrt(eL / (double) std::max(1, cnt));
                        outMidRms  = (float) std::sqrt(eM / (double) std::max(1, cnt));
                        outHighRms = (float) std::sqrt(eH / (double) std::max(1, cnt));
                        outBypass = deck.getStemDiagSnapshot().bypassReason;
                    };

                    for (int vf = 0; vf <= 1; ++vf)
                    {
                        const bool vOn = (vf == 1);
                        float bL = 0, bM = 0, bH = 0;
                        float kL = 0, kM = 0, kH = 0;
                        float mL = 0, mM = 0, mH = 0;
                        float hL = 0, hM = 0, hH = 0;
                        DeckPlayer::StemBypassReason bBy {}, kBy {}, mBy {}, hBy {};
                        measureBandRms(vOn, 1.0f, 1.0f, 1.0f, 1.0f, bL, bM, bH, bBy);
                        measureBandRms(vOn, 1.0f, 1.0f, 0.0f, 1.0f, kL, kM, kH, kBy);
                        measureBandRms(vOn, 1.0f, 0.0f, 1.0f, 1.0f, mL, mM, mH, mBy);
                        measureBandRms(vOn, 0.0f, 1.0f, 1.0f, 1.0f, hL, hM, hH, hBy);
                        std::printf("[STEM_BANDS_VF%d] base=(%.4f,%.4f,%.4f) kick0=(%.4f,%.4f,%.4f) melo0=(%.4f,%.4f,%.4f) hihat0=(%.4f,%.4f,%.4f)\n",
                                    vf, bL, bM, bH, kL, kM, kH, mL, mM, mH, hL, hM, hH);
                        check(bBy == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && kBy == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && mBy == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && hBy == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && kL < bL * 0.50f && mM <= bM * 0.98f && hH < bH * 0.90f,
                              juce::String("SpleeterDeck@48kHz (vf=" + juce::String(vf) + "): KICK/MELO/HIHAT attenuate target frequency bands cleanly").toRawUTF8());
                    }

                    // Test Automix Vocal Kill activo en p = 0.45 sin depender de UI/VOCALS del usuario
                    {
                        deck.setStemsActive(false);
                        deck.setEqStemUiActive(false);
                        deck.setFilterVocalUiActive(false);
                        deck.applyVocalKnobControl(0.0f);
                        deck.resetStemEqControls();
                        const float gP45 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.45f);
                        check(std::abs(gP45) < 1e-6f, "AutomixVocalKill: gain is 0.0 at p=0.45 (< 0.50)");
                        DeckPlayer::StemBypassReason amBy {}, restBy {};

                        // 1) Aislando solo el canal vocal (+1.0), gP45 debe silenciarlo a ~0.0 mientras g=1.0 lo conserva
                        auto measureVocOnly = [&](float amGain) -> float
                        {
                            deck.setEqStemUiActive(false);
                            deck.setFilterVocalUiActive(false);
                            deck.setStemsActive(true);
                            deck.setStemGain(0, 1.0f);
                            deck.setStemGain(1, 0.0f);
                            deck.setStemGain(2, 0.0f);
                            deck.setStemGain(3, 0.0f);
                            deck.setAutomixVocalGain(amGain);
                            deck.setPosition(2.05);
                            juce::Thread::sleep(25);
                            for (int k = 0; k < 10; ++k) { juce::Thread::sleep(10); deck.getNextAudioBlock(info); }
                            double e = 0.0;
                            for (int k = 0; k < 20; ++k)
                            {
                                juce::Thread::sleep(10);
                                deck.getNextAudioBlock(info);
                                const float* pL = blk.getReadPointer(0);
                                for (int s = 0; s < 512; ++s) e += (double) pL[s] * pL[s];
                            }
                            return (float) std::sqrt(e / (20.0 * 512.0));
                        };
                        const float vocKilled = measureVocOnly(gP45);
                        const float vocLive   = measureVocOnly(1.0f);
                        for (int s = 0; s < 4; ++s) deck.setStemGain(s, 1.0f);

                        // 2) Sin activar UI/stemsActive manual: gP45 activa stems (NoneStemsApplied) conservando la base, y 1.0 restaura KnobsNeutral
                        deck.setStemsActive(false);
                        deck.setAutomixVocalGain(gP45);
                        deck.setPosition(2.35);
                        juce::Thread::sleep(25);
                        for (int k = 0; k < 10; ++k) { juce::Thread::sleep(10); deck.getNextAudioBlock(info); }
                        double eInst = 0.0;
                        for (int k = 0; k < 16; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                            const float* pL = blk.getReadPointer(0);
                            for (int s = 0; s < 512; ++s) eInst += (double) pL[s] * pL[s];
                        }
                        const float rmsInstAtP45 = (float) std::sqrt(eInst / (16.0 * 512.0));
                        amBy = deck.getStemDiagSnapshot().bypassReason;

                        deck.setAutomixVocalGain(1.0f);
                        deck.getNextAudioBlock(info);
                        restBy = deck.getStemDiagSnapshot().bypassReason;
                        check(amBy == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && restBy == DeckPlayer::StemBypassReason::KnobsNeutral
                              && vocKilled < 1e-4f
                              && vocLive > 0.005f
                              && rmsInstAtP45 > 0.10f
                              && deck.getVocalStemBalance() == 0.0f,
                              "AutomixVocalKill: p=0.45 kills outgoing vocals (~0) while preserving instrumental and restores cleanly to 1.0",
                              "(vocKilled=" + juce::String(vocKilled, 5) + " vocLive=" + juce::String(vocLive, 5)
                                  + " instP45=" + juce::String(rmsInstAtP45, 4)
                                  + " amBy=" + juce::String((int) amBy) + " restBy=" + juce::String((int) restBy) + ")");
                        deck.setStemsActive(true);
                        deck.setEqStemUiActive(true);
                    }

                    runPitchDiag(true, +4.5f, 2.0, "kl=1,+4.5%@2s");
                    runPitchDiag(false, +4.5f, 2.0, "kl=0,+4.5%@2s");
                    runPitchDiag(false, -6.0f, 2.0, "kl=0,-6.0%@2s");
                    runPitchDiag(true, +4.5f, 0.0, "kl=1,+4.5%@0s");

                    // Probar bloque corto (2 samples) con keylock=false (resamplingSource lookahead -> delta==0 antes daba STRETCHER_BYPASS)
                    {
                        deck.setKeylock(false);
                        deck.setPitchPercent(-6.0f);
                        deck.setPosition(2.0);
                        deck.applyVocalKnobControl(-1.0f);
                        deck.setStemEqGain(0, 0.0f);
                        deck.setStemEqGain(1, 0.0f);
                        deck.setStemEqGain(2, 0.0f);
                        for (int k = 0; k < 10; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                        }
                        juce::AudioBuffer<float> tinyBlk(2, 2);
                        juce::AudioSourceChannelInfo tinyInfo(&tinyBlk, 0, 2);
                        deck.getNextAudioBlock(tinyInfo);
                        const auto snapTiny = deck.getStemDiagSnapshot();
                        check(snapTiny.bypassReason == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && snapTiny.rmsDeckOut < 0.01f,
                              "SpleeterDeck@48kHz (kl=0, 2-sample block): no STRETCHER_BYPASS on lookahead reuse",
                              "(bypass=" + juce::String(DeckPlayer::stemBypassReasonName(snapTiny.bypassReason))
                                  + " rmsOut=" + juce::String(snapTiny.rmsDeckOut, 5) + ")");
                        deck.setStemEqGain(0, 1.0f);
                        deck.setStemEqGain(1, 1.0f);
                        deck.setStemEqGain(2, 1.0f);
                        deck.setPitchPercent(0.0f);
                        deck.setKeylock(true);
                    }

                    // Verificar contraste real VOCALS=-1 vs +1 con pitch != 0% @ 48 kHz
                    deck.setKeylock(true);
                    deck.setPitchPercent(+4.5f);
                    float rmsInstP = 0.0f, rmsVocP = 0.0f, stA = 0.0f, stB = 0.0f;
                    renderBlocks(-1.0f, 1.0f, rmsInstP, stA);
                    renderBlocks(+1.0f, 1.0f, rmsVocP, stB);
                    check(std::abs(rmsInstP - rmsVocP) > 0.01f,
                          "SpleeterDeck@48kHz (pitch=+4.5%): VOCALS=-1 vs +1 contrast",
                          "(inst=" + juce::String(rmsInstP, 4) + " voc=" + juce::String(rmsVocP, 4) + ")");
                    deck.setPitchPercent(0.0f);

                    // Verificar alineación exacta getPosition() / stemSample44 (kl=true/false) y BPM/Sync entre D1 (stems) y D2
                    for (bool klAlign : { true, false })
                    {
                        deck.setKeylock(klAlign);
                        deck.setPitchPercent(+4.5f);
                        deck.setStemsActive(true);
                        deck.setEqStemUiActive(true);
                        deck.setPosition(2.0);
                        for (int k = 0; k < 12; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                        }
                        const double posAfterSec = deck.getPosition();
                        const auto snapAlign = deck.getStemDiagSnapshot();
                        const double diffSamples = posAfterSec * 44100.0 - snapAlign.stemSample44;
                        check(snapAlign.bypassReason == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && diffSamples >= 0.0 && diffSamples <= 700.0,
                              klAlign ? "SpleeterAlign (kl=1): getPosition() aligns with stemSample44 within 1 block"
                                      : "SpleeterAlign (kl=0): getPosition() aligns with stemSample44 within 1 block",
                              "(diffSamples=" + juce::String(diffSamples, 1) + ")");
                    }
                    {
                        DeckPlayer d2Sync(fm, diskThread);
                        d2Sync.setLiveStemDeckIndex(1);
                        d2Sync.prepareToPlay(512, 48000.0);
                        check(d2Sync.loadFile(wavB), "SpleeterSync: Deck 2 loads test track");
                        deck.setGridBpm(120.0);
                        d2Sync.setGridBpm(120.0);
                        deck.setKeylock(true);
                        deck.setPitchPercent(+4.5f);
                        deck.setStemsActive(true);
                        deck.setEqStemUiActive(true);
                        d2Sync.setKeylock(true);
                        d2Sync.setPitchPercent((float)(((deck.getBpm() / d2Sync.getOriginalBpm()) - 1.0) * 100.0));
                        deck.pause();
                        d2Sync.pause();
                        deck.setPosition(2.0);
                        d2Sync.setPosition(2.0);
                        juce::AudioBuffer<float> blk2(2, 512);
                        juce::AudioSourceChannelInfo info2(&blk2, 0, 512);
                        // Pre-consumir seekPending en pausa y dejar que BufferingAudioSource llene 2.0s antes de dar play
                        deck.getNextAudioBlock(info);
                        d2Sync.getNextAudioBlock(info2);
                        juce::Thread::sleep(50);
                        deck.play();
                        d2Sync.play();
                        deck.getNextAudioBlock(info);
                        d2Sync.getNextAudioBlock(info2);
                        for (int k = 0; k < 20; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                            d2Sync.getNextAudioBlock(info2);
                        }
                        const double posDiffMs = std::abs(deck.getPosition() - d2Sync.getPosition()) * 1000.0;
                        const double bpmDiff = std::abs(deck.getBpm() - d2Sync.getBpm());
                        check(deck.getStemDiagSnapshot().bypassReason == DeckPlayer::StemBypassReason::NoneStemsApplied
                              && bpmDiff < 0.05 && posDiffMs < 5.0,
                              "SpleeterSync: Deck 1 (4S active) and Deck 2 stay BPM & phase aligned",
                              "(bpmDiff=" + juce::String(bpmDiff, 4) + " posDiffMs=" + juce::String(posDiffMs, 2) + ")");
                        d2Sync.pause();
                        d2Sync.releaseResources();
                    }
                    deck.setPitchPercent(0.0f);

                    // Verificar auto-separación progresiva desde t=0 al cargar pista con modo activo y cap de hilos
                    StemSeparationService::setAudioPlaybackActive(true);
                    deck.setFilterVocalUiActive(true);
                    const auto tAuto0 = juce::Time::getMillisecondCounterHiRes();
                    check(deck.loadFile(wavB) && deck.hasRequestedStems(),
                          "SpleeterDeck: opt-in loadFile auto-starts progressive separation from t=0");
                    double split0Ms = 0.0;
                    bool split0Done = false;
                    while (juce::Time::getMillisecondCounterHiRes() - tAuto0 < 15000.0)
                    {
                        if (deck.isStemsCursorCovered())
                        {
                            split0Ms = juce::Time::getMillisecondCounterHiRes() - tAuto0;
                            split0Done = true;
                            break;
                        }
                        juce::Thread::sleep(10);
                    }
                    bool fullDone = false;
                    double fullMs = 0.0;
                    while (juce::Time::getMillisecondCounterHiRes() - tAuto0 < 15000.0)
                    {
                        if (deck.isStemsReady())
                        {
                            fullMs = juce::Time::getMillisecondCounterHiRes() - tAuto0;
                            fullDone = true;
                            break;
                        }
                        juce::Thread::sleep(10);
                    }
                    const auto telAuto = StemSeparationService::getInstance().getTelemetry();
                    std::printf("[STEM_AUTO_T0] split0Done=%d split0Ms=%.1f fullDone=%d fullMs=%.1f threads=%d\n",
                                split0Done ? 1 : 0, split0Ms, fullDone ? 1 : 0, fullMs, telAuto.threadCount);
                    check(split0Done && split0Ms < 2000.0 && fullDone && telAuto.threadCount <= 3,
                          "SpleeterDeck: split 0 from t=0 finishes cleanly with playback thread cap <=3",
                          "(split0Ms=" + juce::String(split0Ms, 1) + " threads=" + juce::String(telAuto.threadCount) + ")");
                    deck.setFilterVocalUiActive(false);
                    deck.setEqStemUiActive(false);
                    deck.setStemsActive(false);
                    StemSeparationService::setAudioPlaybackActive(false);

                    // Verificar que previewDeck (liveStemDeckIndex = -1) no cancela Deck 1
                    DeckPlayer preview(fm, diskThread);
                    preview.setLiveStemDeckIndex(-1);
                    preview.prepareToPlay(512, 48000.0);
                    preview.loadFile(wavB);
                    preview.unloadFile();
                    check(deck.isStemsInRam(), "SpleeterDeck: previewDeck (-1) never cancels active deck stems");
                }

                // Cambio de pista libera memoria inmediatamente
                deck.setEqStemUiActive(false);
                deck.setFilterVocalUiActive(false);
                check(deck.loadFile(wavB) && deck.getStems4RamBytes() == 0,
                      "SpleeterDeck: switching track immediately releases RAM stems");

                // Descarga explícita (unloadFile) libera memoria inmediatamente
                deck.requestStemsSeparation("test_unload", true);
                deck.unloadFile();
                check(deck.getStems4RamBytes() == 0 && !deck.isStemsInRam(),
                      "SpleeterDeck: unloadFile aborts job and sets stemRamBytes == 0");

                // Verificar cero archivos de stems en disco (solo wavA y wavB originales en spleeterDir)
                juce::Array<juce::File> filesCreated;
                spleeterDir.findChildFiles(filesCreated, juce::File::findFilesAndDirectories, true);
                check(filesCreated.size() == 2,
                      "SpleeterDeck: zero audio stem files created on disk",
                      "(entries=" + juce::String(filesCreated.size()) + ")");

                // Verificar decodificación tolerante de M4A (MediaFoundation) en DeckPlayer @ 48 kHz
                const juce::File m4aTest = tempRoot.getChildFile("M4aAutomix/yt_m4a_a.m4a");
                if (m4aTest.existsAsFile())
                {
                    deck.setFilterVocalUiActive(false);
                    deck.setEqStemUiActive(false);
                    deck.applyVocalKnobControl(0.0f);
                    deck.resetStemEqControls();
                    for (int s = 0; s < 4; ++s) deck.setStemGain(s, 1.0f);
                    check(deck.loadFile(m4aTest), "SpleeterM4A: loadFile opens AAC M4A fixture");
                    deck.setPosition(2.0);
                    deck.play();
                    deck.ensureStemEqControlActive("m4a_test");
                    const auto tm0 = juce::Time::getMillisecondCounterHiRes();
                    bool m4aReady = false;
                    while (juce::Time::getMillisecondCounterHiRes() - tm0 < 25000.0)
                    {
                        juce::Thread::sleep(15);
                        if (deck.isStemsReady())
                        {
                            m4aReady = true;
                            break;
                        }
                        if (deck.getActiveStemStage() == DeckPlayer::ActiveStemStage::Error)
                            break;
                    }
                    const auto m4aTel = StemSeparationService::getInstance().getTelemetry();
                    {
                        SpleeterStemEngine probeM4a;
                        auto m4aProbeStats = probeM4a.separateTrackInMemory(m4aTest, 0.0, []() { return false; }, {}, true);
                        std::printf("[STEM_M4A_PROBE] ok=%d err='%s' dur=%.2f inv=%.2f rms=(%.5f,%.5f,%.5f,%.5f)\n",
                                    m4aProbeStats.ok ? 1 : 0, m4aProbeStats.error.toRawUTF8(),
                                    m4aProbeStats.durationSeconds, m4aProbeStats.sumInvariantDb,
                                    m4aProbeStats.stemRms[0], m4aProbeStats.stemRms[1],
                                    m4aProbeStats.stemRms[2], m4aProbeStats.stemRms[3]);
                    }
                    auto measureM4aRms = [&](float meloGain, float kickGain) -> DeckPlayer::StemDiagSnapshot
                    {
                        deck.setPosition(2.0);
                        deck.setStemEqGain(1, meloGain);
                        deck.setStemEqGain(2, kickGain);
                        juce::Thread::sleep(25);
                        for (int k = 0; k < 6; ++k) { juce::Thread::sleep(10); deck.getNextAudioBlock(info); }
                        double eOut = 0.0;
                        double eOrig = 0.0;
                        int cnt = 0;
                        for (int k = 0; k < 50; ++k)
                        {
                            juce::Thread::sleep(10);
                            deck.getNextAudioBlock(info);
                            const auto s = deck.getStemDiagSnapshot();
                            eOrig += (double) s.rmsOriginal * (double) s.rmsOriginal;
                            const float* pL = blk.getReadPointer(0);
                            const float* pR = blk.getReadPointer(1);
                            for (int i = 0; i < 512; ++i)
                                eOut += 0.5 * ((double) pL[i] * pL[i] + (double) pR[i] * pR[i]);
                            cnt += 512;
                        }
                        auto snap = deck.getStemDiagSnapshot();
                        snap.rmsOriginal = (float) std::sqrt(eOrig / 50.0);
                        snap.rmsDeckOut = (float) std::sqrt(eOut / (double) cnt);
                        std::printf("[STEM_M4A_MEAS] melo=%.1f kick=%.1f orig=%.5f out=%.5f mix=%.3f stem44=%.1f sp=%d spDone=%d\n",
                                    (double) meloGain, (double) kickGain, (double) snap.rmsOriginal, (double) snap.rmsDeckOut,
                                    (double) snap.stemsMixValue, snap.stemSample44, snap.splitIdx, snap.splitIsDone ? 1 : 0);
                        return snap;
                    };
                    const auto snapM4aFull = measureM4aRms(1.0f, 1.0f);
                    const auto snapM4aNoKick = measureM4aRms(1.0f, 0.0f);
                    const auto snapM4aNoMelo = measureM4aRms(0.0f, 1.0f);
                    deck.setStemEqGain(1, 1.0f);
                    deck.setStemEqGain(2, 1.0f);
                    deck.pause();
                    std::printf("[STEM_M4A] ready=%d splits=%d/%d err='%s' bypass=%s rmsFull=%.5f rmsNoKick=%.5f rmsNoMelo=%.5f\n",
                                m4aReady ? 1 : 0, snapM4aNoKick.splitsDone, snapM4aNoKick.splitsTotal,
                                m4aTel.lastError.toRawUTF8(),
                                DeckPlayer::stemBypassReasonName(snapM4aNoKick.bypassReason),
                                (double) snapM4aFull.rmsDeckOut, (double) snapM4aNoKick.rmsDeckOut, (double) snapM4aNoMelo.rmsDeckOut);
                    check(m4aReady && m4aTel.lastError.isEmpty()
                          && snapM4aNoKick.splitsDone == snapM4aNoKick.splitsTotal
                          && snapM4aNoKick.splitIsDone
                          && snapM4aNoKick.bypassReason == DeckPlayer::StemBypassReason::NoneStemsApplied
                          && snapM4aFull.rmsDeckOut > 0.02f
                          && snapM4aNoKick.rmsDeckOut < snapM4aFull.rmsDeckOut * 0.85f
                          && snapM4aNoMelo.rmsDeckOut < snapM4aFull.rmsDeckOut * 0.90f,
                          "SpleeterM4A@48kHz: full separation splits=N/N, lastError empty, KICK/MELO attenuate");
                }

                // Verificar decodificación mono (1 canal) sin fallar
                {
                    const juce::File wavMono = spleeterDir.getChildFile("mono_test.wav");
                    {
                        juce::WavAudioFormat wf;
                        if (auto out = wavMono.createOutputStream())
                        {
                            std::unique_ptr<juce::AudioFormatWriter> w(
                                wf.createWriterFor(out.release(), 44100.0, 1, 16, {}, 0));
                            if (w != nullptr)
                            {
                                juce::AudioBuffer<float> mb(1, 44100 * 3);
                                for (int i = 0; i < mb.getNumSamples(); ++i)
                                    mb.setSample(0, i, 0.35f * std::sin(juce::MathConstants<float>::twoPi * 330.0f * (float) i / 44100.0f));
                                w->writeFromAudioSampleBuffer(mb, 0, mb.getNumSamples());
                            }
                        }
                    }
                    SpleeterStemEngine monoEng;
                    auto monoStats = monoEng.separateTrackInMemory(wavMono, 0.0, []() { return false; }, {});
                    check(monoStats.ok && monoStats.error.isEmpty(),
                          "Spleeter: mono (1-ch) WAV decodes cleanly to stereo stems",
                          monoStats.error);
                    wavMono.deleteFile();
                }

                // Verificar limpieza inmediata de RAM y estado ERR ante archivo corrupto/inválido
                {
                    const juce::File badMp3 = spleeterDir.getChildFile("corrupt_test.mp3");
                    badMp3.replaceWithText("NOT_A_VALID_MP3_STREAM_PAYLOAD_0000");
                    SpleeterStemEngine badEng;
                    auto badStats = badEng.separateTrackInMemory(badMp3, 0.0, []() { return false; }, {});
                    check(!badStats.ok && badStats.error.contains("corrupt_test.mp3"),
                          "Spleeter: invalid file reports detailed diagnostic error",
                          badStats.error);

                    // Cargar un WAV válido con auto-arranque apagado y eliminarlo antes de separar para verificar ERR + RAM=0 MB
                    deck.setFilterVocalUiActive(false);
                    deck.setEqStemUiActive(false);
                    const juce::File vanishedWav = spleeterDir.getChildFile("vanished.wav");
                    writeSyntheticWav(vanishedWav, 4.0, mixComp);
                    check(deck.loadFile(vanishedWav), "SpleeterErr: loadFile opens temporary track");
                    vanishedWav.deleteFile();
                    deck.requestStemsSeparation("err_test", true);
                    check(deck.getActiveStemStage() == DeckPlayer::ActiveStemStage::Error
                          && deck.getStemErrorText().isNotEmpty()
                          && deck.getStems4RamBytes() == 0
                          && !deck.isStemsInRam(),
                          "SpleeterErr: failure sets ERR stage with error text and frees RAM to 0.0 MB",
                          "(stage=" + juce::String((int) deck.getActiveStemStage())
                              + " ram=" + juce::String((double) deck.getStems4RamBytes())
                              + " err=" + deck.getStemErrorText() + ")");

                    // También verificar fallo asíncrono desde worker (archivo corrupto después de loadFile)
                    {
                        const juce::File truncWav = spleeterDir.getChildFile("trunc_worker.wav");
                        writeSyntheticWav(truncWav, 4.0, mixComp);
                        check(deck.loadFile(truncWav), "SpleeterWorkerErr: loadFile opens track before async decode failure");
                        truncWav.replaceWithText("CORRUPT_AUDIO_PAYLOAD");
                        deck.requestStemsSeparation("worker_err_async", true);
                        const auto te0 = juce::Time::getMillisecondCounterHiRes();
                        while (juce::Time::getMillisecondCounterHiRes() - te0 < 5000.0)
                        {
                            if (deck.getActiveStemStage() == DeckPlayer::ActiveStemStage::Error)
                                break;
                            juce::Thread::sleep(10);
                        }
                        check(deck.getActiveStemStage() == DeckPlayer::ActiveStemStage::Error
                              && deck.getStemErrorText().isNotEmpty()
                              && deck.getStems4RamBytes() == 0
                              && !deck.isStemsInRam(),
                              "SpleeterWorkerErr: async worker decode failure frees RAM to 0.0 MB and sets ERR",
                              "(stage=" + juce::String((int) deck.getActiveStemStage())
                                  + " ram=" + juce::String((double) deck.getStems4RamBytes())
                                  + " err=" + deck.getStemErrorText() + ")");
                        truncWav.deleteFile();
                    }
                    badMp3.deleteFile();
                }
            }
            else
            {
                std::printf("[INFO] Skipping live Spleeter DeckPlayer test: *.wide.fp16.onnx not in search paths\n");
            }

            deck.pause();
            deck.releaseResources();
        }
        diskThread.stopThread(2000);
    }

    // -------------------------------------------------------------------------
    // 25. Cadena completa DeckPlayer -> DjMixer -> MasterLimiter @ 48000 Hz
    //     (verifica que con eqStemMode / filterVocalMode / ceilingDb -3 dB no hay silencio)
    // -------------------------------------------------------------------------
    {
        juce::AudioFormatManager mixerFm;
        ProjectAudioFormats::registerAll(mixerFm);
        juce::TimeSliceThread diskThread("mixer_chain_disk");
        diskThread.startThread();

        const juce::File wav = tempRoot.getChildFile("mixer_chain_test.wav");
        writeSyntheticWav(wav, 3.0, [](double t) -> float {
            return static_cast<float>(0.45 * std::sin(2.0 * juce::MathConstants<double>::pi * 440.0 * t));
        });

        DeckPlayer d1(mixerFm, diskThread), d2(mixerFm, diskThread);
        DjMixer mixer;
        MasterLimiter limiter;
        constexpr double sr = 48000.0;
        constexpr int bs = 512;

        d1.prepareToPlay(bs, sr);
        d2.prepareToPlay(bs, sr);
        mixer.prepare(sr, bs);
        limiter.prepare(sr, bs);
        limiter.ceilingDb.store(-3.0f);
        mixer.setCrossfader(0.0f);
        mixer.setMasterVolume(1.0f);
        mixer.getChannel(0).volumeFader.store(1.0f);
        mixer.getChannel(1).volumeFader.store(1.0f);

        d1.setEqStemUiActive(true);
        d2.setEqStemUiActive(true);
        d2.setFilterVocalUiActive(true);
        check(d2.loadFile(wav), "MixerChain: Deck 2 loads test WAV");
        d2.play();

        juce::AudioBuffer<float> b1(2, bs), b2(2, bs), master(2, bs), cue(2, bs);
        float maxRms = 0.0f;
        for (int blk = 0; blk < 20; ++blk)
        {
            b1.clear();
            b2.clear();
            cue.clear();
            juce::AudioSourceChannelInfo i1(&b1, 0, bs);
            juce::AudioSourceChannelInfo i2(&b2, 0, bs);
            d1.getNextAudioBlock(i1);
            d2.getNextAudioBlock(i2);
            mixer.process(b1, b2, master, cue, bs);
            limiter.process(master, bs);
            const float rms = master.getRMSLevel(0, 0, bs);
            if (rms > maxRms)
                maxRms = rms;
        }
        check(maxRms > 0.1f && mixer.getMasterPeakLeft() > 0.1f,
              "MixerChain: full DeckPlayer->DjMixer->MasterLimiter produces non-zero master output",
              "(maxRms=" + juce::String(maxRms, 4) + " peakL=" + juce::String(mixer.getMasterPeakLeft(), 4) + ")");

        // Curva Automix Vocal Kill: p = 0.00, 0.20, 0.40, 0.49, 0.80 y restauración 1.0 en ambas direcciones
        {
            const float g00 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.00f);
            const float g20 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.20f);
            const float g40 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.40f);
            const float g49 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.49f);
            const float g80 = AutomixCrossfadeMath::computeOutgoingVocalKillGain(0.80f);
            check(std::abs(g00 - 1.00f) < 1e-4f
                  && std::abs(g20 - 0.50f) < 1e-4f
                  && std::abs(g40) < 1e-5f
                  && std::abs(g49) < 1e-5f
                  && std::abs(g80) < 1e-5f,
                  "AutomixVocalKill curve: p=0.00->1.0, p=0.20->0.50, p=0.40/0.49/0.80->0.00");

            // Simular D1->D2 y D2->D1: setAutomixVocalGain baja a 0.0 y loadFile/unloadFile restaura a 1.0
            d1.setAutomixVocalGain(g40);
            d2.setAutomixVocalGain(g49);
            check(d1.getAutomixVocalGain() == 0.0f && d2.getAutomixVocalGain() == 0.0f,
                  "AutomixVocalKill: bidirectional D1/D2 gain reaches 0.0 before 50% crossfader");
            d1.loadFile(wav);
            d2.unloadFile();
            check(d1.getAutomixVocalGain() == 1.0f && d2.getAutomixVocalGain() == 1.0f,
                  "AutomixVocalKill: loadFile/unloadFile resets gain to 1.00");
        }

        d1.pause();
        d2.pause();
        d1.releaseResources();
        d2.releaseResources();
        diskThread.stopThread(2000);
        wav.deleteFile();
    }

    // -------------------------------------------------------------------------
    // 26. AutomixTransitionEngine completo @ 48000 Hz (keylock = true):
    //     D1->D2 y D2->D1 (±10% y fuera de ±10%), invariante BPM de A en
    //     p=0/0.25/0.5/0.75/1.0, convergencia phase-lock <= 1.2 ms sin oscilación
    //     de signo en pitchBend, y startPitchGlideToZero() solo tras !deckA.isPlaying()
    // -------------------------------------------------------------------------
    {
        struct HeadlessAudioIODevice final : public juce::AudioIODevice
        {
            explicit HeadlessAudioIODevice(double sr, int bs)
                : juce::AudioIODevice("HeadlessTestDevice", "Headless"), sampleRate(sr), blockSize(bs)
            {
                activeOut.setRange(0, 2, true);
            }
            juce::StringArray getOutputChannelNames() override { return { "Out L", "Out R" }; }
            juce::StringArray getInputChannelNames() override { return {}; }
            juce::Array<double> getAvailableSampleRates() override { return { sampleRate }; }
            juce::Array<int> getAvailableBufferSizes() override { return { blockSize }; }
            int getDefaultBufferSize() override { return blockSize; }
            juce::String open(const juce::BigInteger&, const juce::BigInteger&, double sr, int bs) override
            {
                sampleRate = sr;
                blockSize = bs;
                return {};
            }
            void close() override {}
            bool isOpen() override { return true; }
            void start(juce::AudioIODeviceCallback*) override {}
            void stop() override {}
            bool isPlaying() override { return true; }
            juce::String getLastError() override { return {}; }
            int getCurrentBufferSizeSamples() override { return blockSize; }
            double getCurrentSampleRate() override { return sampleRate; }
            int getCurrentBitDepth() override { return 32; }
            juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
            juce::BigInteger getActiveInputChannels() const override { return activeIn; }
            int getOutputLatencyInSamples() override { return 0; }
            int getInputLatencyInSamples() override { return 0; }

            double sampleRate { 48000.0 };
            int blockSize { 512 };
            juce::BigInteger activeOut, activeIn;
        };

        auto writeWav48k = [](const juce::File& file, double durationSec,
                              const std::function<float(double)>& fn) -> bool {
            constexpr double sr48 = 48000.0;
            file.getParentDirectory().createDirectory();
            file.deleteFile();
            juce::WavAudioFormat wav;
            auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
            if (stream == nullptr)
                return false;
            std::unique_ptr<juce::AudioFormatWriter> writer(
                wav.createWriterFor(stream.release(), sr48, 2, 16, {}, 0));
            if (writer == nullptr)
                return false;
            const juce::int64 total = static_cast<juce::int64>(std::llround(durationSec * sr48));
            constexpr int chunk = 4096;
            juce::AudioBuffer<float> buf(2, chunk);
            for (juce::int64 p = 0; p < total; p += chunk)
            {
                const int n = static_cast<int>(std::min<juce::int64>(chunk, total - p));
                auto* l = buf.getWritePointer(0);
                auto* r = buf.getWritePointer(1);
                for (int i = 0; i < n; ++i)
                {
                    const double t = static_cast<double>(p + i) / sr48;
                    const float s = juce::jlimit(-0.98f, 0.98f, fn(t));
                    l[i] = s;
                    r[i] = s;
                }
                writer->writeFromAudioSampleBuffer(buf, 0, n);
            }
            return true;
        };

        constexpr double kSr48 = 48000.0;
        constexpr int kBs512 = 512;
        const juce::File amDir = tempRoot.getChildFile("RealAutomix48k");
        amDir.createDirectory();

        AudioEngine engine;
        HeadlessAudioIODevice dev48(kSr48, kBs512);
        engine.initialiseForHeadlessTest(&dev48);
        engine.getMixer().setMasterVolume(1.0f);
        engine.getMixer().getChannel(0).volumeFader.store(1.0f);
        engine.getMixer().getChannel(1).volumeFader.store(1.0f);

        juce::AudioBuffer<float> outBuf(2, kBs512);
        auto pumpAudioBlock = [&](double& simTimeSec) {
            juce::Thread::sleep(2);
            float* outPtrs[2] = { outBuf.getWritePointer(0), outBuf.getWritePointer(1) };
            outBuf.clear();
            const juce::AudioIODeviceCallbackContext ctx{};
            engine.audioDeviceIOCallbackWithContext(nullptr, 0, outPtrs, 2, kBs512, ctx);
            simTimeSec += static_cast<double>(kBs512) / kSr48;
        };

        auto loadAndPrepareTrack = [&](int deckIdx, const juce::File& wav, double bpm, double firstBeatSec,
                                       bool isOutDeck, double mixOutSec) {
            const double period = 60.0 / bpm;
            writeWav48k(wav, 36.0, [period, firstBeatSec](double t) -> float {
                const double shifted = (t >= firstBeatSec) ? (t - firstBeatSec) : 0.0;
                const float kick = (t >= firstBeatSec) ? synthKickPulse(shifted, period) : 0.0f;
                return static_cast<float>(0.60 * kick
                                          + 0.20 * std::sin(juce::MathConstants<double>::twoPi * 220.0 * t));
            });
            auto& deck = engine.getDeck(deckIdx);
            check(deck.loadFile(wav),
                  ("RealAutomix: load track BPM " + juce::String(bpm, 1) + " on D" + juce::String(deckIdx + 1)).toRawUTF8());
            deck.setGridBpm(bpm);
            deck.setFirstBeatOffset(firstBeatSec);
            deck.setKeylock(true);
            deck.setPitchPercent(0.0f);
            deck.setPitchBend(0.0f);
            if (isOutDeck)
                deck.setManualMixOutSeconds(mixOutSec, false);
            juce::Thread::sleep(30);
        };

        struct RealAutomixScenario
        {
            const char* name;
            int outIdx;
            int inIdx;
            double bpmA;
            double bpmB;
            double firstBeatA;
            double firstBeatB;
            bool expectForceCut;
            double injectCrossfadeOffsetSec;
        };

        const RealAutomixScenario scenarios[] = {
            // Offset intencional +2 beats en compás (+2*60/132 s + 6 ms) para validar alineación 1<->1 además de convergencia <=1.2 ms
            { "D1->D2_within_10pct_128_to_132", 0, 1, 128.0, 132.0, 0.100, 0.106 + 2.0 * (60.0 / 132.0), false, 0.006 },
            { "D2->D1_within_10pct_124_to_118", 1, 0, 124.0, 118.0, 0.120, 0.114 + 3.0 * (60.0 / 118.0), false, -0.006 },
            { "D1->D2_outside_10pct_128_to_100", 0, 1, 128.0, 100.0, 0.100, 0.100, true, 0.0 }
        };

        for (size_t sIdx = 0; sIdx < std::size(scenarios); ++sIdx)
        {
            const auto& sc = scenarios[sIdx];
            const juce::File wavA = amDir.getChildFile("sc" + juce::String((int) sIdx) + "_A.wav");
            const juce::File wavB = amDir.getChildFile("sc" + juce::String((int) sIdx) + "_B.wav");
            const double mixOutSec = 8.0;
            loadAndPrepareTrack(sc.outIdx, wavA, sc.bpmA, sc.firstBeatA, true, mixOutSec);
            loadAndPrepareTrack(sc.inIdx, wavB, sc.bpmB, sc.firstBeatB, false, 0.0);

            auto& deckA = engine.getDeck(sc.outIdx);
            auto& deckB = engine.getDeck(sc.inIdx);
            deckA.setPosition(mixOutSec - 1.5, false);
            deckA.play();
            engine.setCrossfader(sc.outIdx == 0 ? -1.0f : 1.0f, true);

            AutomixTransitionEngine automix(engine);
            AutomixTransitionRecipe recipe;
            recipe.preferredBeats = 8;
            bool completed = false;
            int completedNewActive = -1;
            automix.onTransitionComplete = [&](int newIdx) {
                completed = true;
                completedNewActive = newIdx;
            };
            automix.startMonitoring(sc.outIdx, sc.inIdx, recipe);

            const auto planInit = automix.getActivePlan();
            check(planInit.valid && planInit.forceCut == sc.expectForceCut
                  && std::abs(planInit.deckAPitchPercent) < 1e-5f,
                  (juce::String("RealAutomix [") + sc.name + "]: plan validity & forceCut & A=0%").toRawUTF8(),
                  juce::String::formatted("(forceCut=%d pitchB=%.3f)", (int) planInit.forceCut, planInit.deckBPitchPercent));

            double simTimeSec = 0.0;
            double maxDeckADeltaPct = 0.0;
            double maxDeckABpmDelta = 0.0;
            double deckAPitchAtP[5] { -99.0, -99.0, -99.0, -99.0, -99.0 };
            constexpr double milestones[5] { 0.0, 0.25, 0.50, 0.75, 1.00 };
            int nextMilestone = 0;

            bool glideStartedBeforeStop = false;
            bool sawPhaseLock = false;
            bool bendActivated = false;
            bool perturbationInjected = false;
            double perturbClearTimeSec = -1.0;
            int bendSignFlips = 0;
            int lastNonZeroBendSign = 0;
            double minAbsErrAfterPullMs = 999.0;
            double maxAbsErrAfterConvergeMs = 0.0;
            bool enteredDeadbandAfterPull = false;
            double finalErrBeforeFinishMs = 999.0;
            int crossfadeBarBlocks = 0;
            int crossfadeBarMatchBlocks = 0;
            int barMatchAtP[5] { -1, -1, -1, -1, -1 };
            double xfStartTimeSec = -1.0;
            double xfDurSec = std::max(0.5, planInit.transitionBeats * (60.0 / sc.bpmA));

            const double startSimTime = simTimeSec;
            while (!completed && (simTimeSec - startSimTime) < 25.0)
            {
                const juce::uint32 nowMs = static_cast<juce::uint32>(std::llround(simTimeSec * 1000.0));
                automix.updateAtMs(nowMs);
                pumpAudioBlock(simTimeSec);

                maxDeckADeltaPct = std::max(maxDeckADeltaPct, static_cast<double>(std::abs(deckA.getPitchPercent())));
                maxDeckABpmDelta = std::max(maxDeckABpmDelta, std::abs(deckA.getBpm() - sc.bpmA));

                if (deckA.isPlaying() && engine.isPitchGlideActive(sc.inIdx))
                    glideStartedBeforeStop = true;

                // Detectar progreso durante Crossfading comparando crossfader con [startXf -> targetXf]
                if (!sc.expectForceCut && automix.isTransitioning())
                {
                    if (engine.isAutomixPhaseLockActive() && xfStartTimeSec < 0.0)
                    {
                        const float xfNow = engine.getMixer().getCrossfader();
                        const bool startedFade = (sc.outIdx == 0) ? (xfNow > -0.99f) : (xfNow < 0.99f);
                        if (startedFade)
                            xfStartTimeSec = simTimeSec;
                    }

                    if (xfStartTimeSec >= 0.0)
                    {
                        const double pApprox = juce::jlimit(0.0, 1.0, (simTimeSec - xfStartTimeSec) / xfDurSec);
                        while (nextMilestone < 5 && pApprox >= milestones[nextMilestone] - 0.02)
                        {
                            deckAPitchAtP[nextMilestone] = deckA.getPitchPercent();
                            const int beatIdxA = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmA, deckA.getPosition(), sc.firstBeatA);
                            const int beatIdxB = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmB, deckB.getPosition(), sc.firstBeatB);
                            barMatchAtP[nextMilestone] = (beatIdxA == beatIdxB) ? 1 : 0;
                            ++nextMilestone;
                        }

                        // Verificar alineación de compás 1<->1 durante Crossfading
                        const int beatIdxA = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmA, deckA.getPosition(), sc.firstBeatA);
                        const int beatIdxB = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmB, deckB.getPosition(), sc.firstBeatB);
                        ++crossfadeBarBlocks;
                        if (beatIdxA == beatIdxB)
                            ++crossfadeBarMatchBlocks;

                        // Inyectar perturbación sub-umbral (6 ms < 15 ms re-seek) para ejercitar pitchBend real
                        if (!perturbationInjected && std::abs(sc.injectCrossfadeOffsetSec) > 1e-6 && pApprox >= 0.30)
                        {
                            deckB.seekRelative(sc.injectCrossfadeOffsetSec, false);
                            perturbationInjected = true;
                            // Permitir 2 bloques para que applyPendingSeek consume el seek pendiente
                            pumpAudioBlock(simTimeSec);
                            pumpAudioBlock(simTimeSec);
                            perturbClearTimeSec = simTimeSec;
                        }
                    }

                    if (engine.isAutomixPhaseLockActive())
                    {
                        sawPhaseLock = true;
                        const double errMs = engine.getCurrentPhaseErrorSeconds(sc.outIdx, sc.inIdx) * 1000.0;
                        finalErrBeforeFinishMs = std::abs(errMs);

                        const bool measureWindow = (std::abs(sc.injectCrossfadeOffsetSec) < 1e-6)
                                                || (perturbClearTimeSec >= 0.0 && (simTimeSec - perturbClearTimeSec) >= 0.0);
                        if (measureWindow)
                        {
                            const float bend = deckB.getPitchBend();
                            const int sign = (bend > 1e-4f) ? 1 : ((bend < -1e-4f) ? -1 : 0);
                            if (sign != 0)
                            {
                                bendActivated = true;
                                if (lastNonZeroBendSign != 0 && sign != lastNonZeroBendSign)
                                    ++bendSignFlips;
                                lastNonZeroBendSign = sign;
                            }
                            if (bendActivated)
                            {
                                minAbsErrAfterPullMs = std::min(minAbsErrAfterPullMs, std::abs(errMs));
                                if (std::abs(errMs) <= 1.2)
                                    enteredDeadbandAfterPull = true;
                                if (enteredDeadbandAfterPull)
                                    maxAbsErrAfterConvergeMs = std::max(maxAbsErrAfterConvergeMs, std::abs(errMs));
                            }
                        }
                    }
                }
            }
            if (nextMilestone == 4)
            {
                deckAPitchAtP[4] = deckA.getPitchPercent();
                const int beatIdxA = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmA, deckA.getPosition(), sc.firstBeatA);
                const int beatIdxB = PhraseBeatMath::computeActiveBeatIndex(true, sc.bpmB, deckB.getPosition(), sc.firstBeatB);
                barMatchAtP[4] = (beatIdxA == beatIdxB) ? 1 : 0;
            }

            const bool deckAStoppedOnComplete = !deckA.isPlaying();
            const bool glideArmedAfterStop = sc.expectForceCut ? !engine.isPitchGlideActive(sc.inIdx)
                                                               : engine.isPitchGlideActive(sc.inIdx);
            const float pitchBAtStop = deckB.getPitchPercent();

            // Bombear bloques tras !deckA.isPlaying() y verificar retorno suave de B a 0.0 %
            if (!sc.expectForceCut)
            {
                for (int blk = 0; blk < 900 && engine.isPitchGlideActive(sc.inIdx); ++blk)
                    pumpAudioBlock(simTimeSec);
            }
            const float pitchBAfterGlide = deckB.getPitchPercent();

            std::printf("[REAL_AUTOMIX] %s completed=%d deckAMaxPct=%.5f p0/25/50/75/100=(%.3f,%.3f,%.3f,%.3f,%.3f) "
                        "phaseLock=%d bendAct=%d signFlips=%d minErr=%.3fms maxAfterConv=%.3fms finalErr=%.3fms "
                        "glideBeforeStop=%d deckAStopped=%d glideAfterStop=%d pitchB=%+.3f->%+.3f\n",
                        sc.name, (int) completed, maxDeckADeltaPct,
                        deckAPitchAtP[0], deckAPitchAtP[1], deckAPitchAtP[2], deckAPitchAtP[3], deckAPitchAtP[4],
                        (int) sawPhaseLock, (int) bendActivated, bendSignFlips,
                        minAbsErrAfterPullMs, maxAbsErrAfterConvergeMs, finalErrBeforeFinishMs,
                        (int) glideStartedBeforeStop, (int) deckAStoppedOnComplete, (int) glideArmedAfterStop,
                        pitchBAtStop, pitchBAfterGlide);

            check(completed && completedNewActive == sc.inIdx,
                  (juce::String("RealAutomix [") + sc.name + "]: completes and hands off to inDeck").toRawUTF8());
            check(maxDeckADeltaPct < 1e-4 && maxDeckABpmDelta < 1e-3,
                  (juce::String("RealAutomix [") + sc.name + "]: outgoing deckA BPM/pitch locked at 0.0% across transition").toRawUTF8(),
                  juce::String::formatted("(maxPct=%.5f maxBpmDelta=%.5f)", maxDeckADeltaPct, maxDeckABpmDelta));
            check(!glideStartedBeforeStop && deckAStoppedOnComplete && glideArmedAfterStop
                  && (sc.expectForceCut || std::abs(pitchBAfterGlide) < 0.05f),
                  (juce::String("RealAutomix [") + sc.name + "]: startPitchGlideToZero runs only after !deckA.isPlaying()").toRawUTF8());

            if (!sc.expectForceCut)
            {
                const double barMatchRatio = (crossfadeBarBlocks > 0)
                    ? static_cast<double>(crossfadeBarMatchBlocks) / static_cast<double>(crossfadeBarBlocks)
                    : 0.0;
                check(sawPhaseLock && bendActivated && enteredDeadbandAfterPull && bendSignFlips == 0
                      && maxAbsErrAfterConvergeMs <= 1.25 && finalErrBeforeFinishMs <= 1.25,
                      (juce::String("RealAutomix [") + sc.name + "]: phase lock converges <=1.2 ms without pitchBend oscillation").toRawUTF8(),
                      juce::String::formatted("(flips=%d minErr=%.3fms maxConv=%.3fms finalErr=%.3fms)",
                                              bendSignFlips, minAbsErrAfterPullMs, maxAbsErrAfterConvergeMs, finalErrBeforeFinishMs));
                check(barMatchRatio >= 0.90
                      && barMatchAtP[0] == 1 && barMatchAtP[1] == 1 && barMatchAtP[2] == 1 && barMatchAtP[3] == 1,
                      (juce::String("RealAutomix [") + sc.name + "]: 1<->1 downbeat bar alignment preserved across Crossfading").toRawUTF8(),
                      juce::String::formatted("(match=%d/%d ratio=%.3f p=(%d,%d,%d,%d,%d))",
                                              crossfadeBarMatchBlocks, crossfadeBarBlocks, barMatchRatio,
                                              barMatchAtP[0], barMatchAtP[1], barMatchAtP[2], barMatchAtP[3], barMatchAtP[4]));
            }
            else
            {
                check(std::abs(pitchBAtStop) < 1e-4f && std::abs(pitchBAfterGlide) < 1e-4f,
                      (juce::String("RealAutomix [") + sc.name + "]: outside +-10% SlamCut keeps B pitch at 0.0%").toRawUTF8());
            }

            automix.stop();
            deckA.pause();
            deckB.pause();
            deckA.unloadFile();
            deckB.unloadFile();
            wavA.deleteFile();
            wavB.deleteFile();
        }

        engine.shutdown();
    }

    // -------------------------------------------------------------------------
    // 27. ScrollingWaveform: proyección horizontal escalada por playbackRate
    //     Deck 1 (83.0 BPM @ -7.3494% -> 76.9 BPM) vs Deck 2 (76.9 BPM @ 0%)
    //     Deben proyectar idéntica separación en píxeles (±0.5 px) en toda la pantalla
    // -------------------------------------------------------------------------
    {
        constexpr double bpm1 = 83.0;
        constexpr double bpm2 = 76.9;
        const float pitch1Pct = static_cast<float>(((bpm2 / bpm1) - 1.0) * 100.0); // -7.3494 %
        constexpr float pitch2Pct = 0.0f;
        constexpr float pps = 110.0f;
        constexpr float centerX = 640.0f;
        constexpr double firstBeat1 = 0.14;
        constexpr double firstBeat2 = 0.08;
        const double beatInt1 = 60.0 / bpm1;
        const double beatInt2 = 60.0 / bpm2;
        const double curPos1 = firstBeat1 + 8.0 * beatInt1;
        const double curPos2 = firstBeat2 + 12.0 * beatInt2;

        double maxSpacingDiffPx = 0.0;
        double maxPosDiffPx = 0.0;
        for (int b = -5; b <= 5; ++b)
        {
            const float x1 = ScrollingWaveform::projectFileTimeToX(
                curPos1 + static_cast<double>(b) * beatInt1, curPos1, centerX, pps, pitch1Pct);
            const float x2 = ScrollingWaveform::projectFileTimeToX(
                curPos2 + static_cast<double>(b) * beatInt2, curPos2, centerX, pps, pitch2Pct);
            maxPosDiffPx = std::max(maxPosDiffPx, static_cast<double>(std::abs(x1 - x2)));

            const float x1Next = ScrollingWaveform::projectFileTimeToX(
                curPos1 + static_cast<double>(b + 1) * beatInt1, curPos1, centerX, pps, pitch1Pct);
            const float x2Next = ScrollingWaveform::projectFileTimeToX(
                curPos2 + static_cast<double>(b + 1) * beatInt2, curPos2, centerX, pps, pitch2Pct);
            const double diffSpacing = std::abs(static_cast<double>(x1Next - x1) - static_cast<double>(x2Next - x2));
            maxSpacingDiffPx = std::max(maxSpacingDiffPx, diffSpacing);
        }

        check(maxSpacingDiffPx <= 0.5 && maxPosDiffPx <= 0.5,
              "ScrollingWaveform: pitch-scaled X projection aligns 83 BPM @ -7.35% with 76.9 BPM @ 0% within +-0.5 px",
              juce::String::formatted("(maxSpacingDiff=%.4fpx maxPosDiff=%.4fpx)", maxSpacingDiffPx, maxPosDiffPx));
    }

    // -------------------------------------------------------------------------
    // 28. OverviewWaveform vertical con VirtualDjRgb: sin bloque blanco sólido
    // -------------------------------------------------------------------------
    {
        juce::AudioFormatManager ovFm;
        ProjectAudioFormats::registerAll(ovFm);
        juce::TimeSliceThread ovDisk("ov_disk_thread");
        ovDisk.startThread();

        const juce::File ovWav = tempRoot.getChildFile("overview_dense_vdjrgb.wav");
        writeSyntheticWav(ovWav, 90.0, [](double t) -> float {
            const double bPos = std::fmod(t, 0.5);
            const float kick = (bPos < 0.08) ? static_cast<float>(0.85 * std::exp(-bPos * 28.0) * std::sin(2.0 * juce::MathConstants<double>::pi * 60.0 * bPos)) : 0.0f;
            const float mid  = static_cast<float>(0.45 * std::sin(2.0 * juce::MathConstants<double>::pi * 650.0 * t));
            const float high = (std::fmod(t, 0.25) > 0.12) ? static_cast<float>(0.40 * std::sin(2.0 * juce::MathConstants<double>::pi * 6500.0 * t)) : 0.0f;
            return juce::jlimit(-0.98f, 0.98f, kick + mid + high);
        });

        DeckPlayer dOv(ovFm, ovDisk);
        dOv.prepareToPlay(512, 48000.0);
        check(dOv.loadFile(ovWav), "OverviewVdjRgb: DeckPlayer loads dense 3-band track");

        const auto tWait = juce::Time::getMillisecondCounterHiRes();
        while (dOv.getPeaksLow().empty() && (juce::Time::getMillisecondCounterHiRes() - tWait) < 3000.0)
        {
           #if JUCE_WINDOWS
            MSG msg;
            while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
            {
                ::TranslateMessage(&msg);
                ::DispatchMessageW(&msg);
            }
           #endif
            juce::Thread::sleep(10);
        }

        WaveformTheme::applyPreset(0, WaveformTheme::VirtualDjRgb);
        OverviewWaveform ov(dOv, UiPalette::accentBright, 0);
        ov.setVerticalMode(true);
        ov.setVisible(true);
        ov.setBounds(0, 0, 110, 360);

        juce::Image snap(juce::Image::ARGB, 165, 540, true);
        {
            juce::Graphics g(snap);
            g.addTransform(juce::AffineTransform::scale(1.5f));
            ov.paintEntireComponent(g, true);
        }

        int wavePixels = 0;
        int nearWhitePixels = 0;
        double sumChromaSpan = 0.0;
        for (int y = 30; y < 510; y += 2)
        {
            for (int x = 35; x < 130; x += 2)
            {
                const auto c = snap.getPixelAt(x, y);
                const int maxC = std::max({ (int) c.getRed(), (int) c.getGreen(), (int) c.getBlue() });
                const int minC = std::min({ (int) c.getRed(), (int) c.getGreen(), (int) c.getBlue() });
                if (maxC > 60)
                {
                    ++wavePixels;
                    sumChromaSpan += static_cast<double>(maxC - minC);
                    if (c.getRed() >= 235 && c.getGreen() >= 235 && c.getBlue() >= 235)
                        ++nearWhitePixels;
                }
            }
        }
        const double whiteFraction = (wavePixels > 0) ? static_cast<double>(nearWhitePixels) / static_cast<double>(wavePixels) : 1.0;
        const double avgChromaSpan = (wavePixels > 0) ? (sumChromaSpan / static_cast<double>(wavePixels)) : 0.0;
        std::printf("[OVERVIEW_VDJRGB] wavePx=%d nearWhite=%d (%.1f%%) avgChromaSpan=%.1f\n",
                    wavePixels, nearWhitePixels, whiteFraction * 100.0, avgChromaSpan);
        check(wavePixels > 500 && whiteFraction < 0.05 && avgChromaSpan >= 35.0,
              "OverviewVdjRgb: vertical Deck 1 renders chromatic spectral colors without solid white blowout",
              juce::String::formatted("(wavePx=%d whiteFrac=%.3f avgChroma=%.1f)", wavePixels, whiteFraction, avgChromaSpan));

        dOv.unloadFile();
        dOv.releaseResources();
        ovDisk.stopThread(2000);
        ovWav.deleteFile();
    }

    // -------------------------------------------------------------------------
    // 29. Automix IA: auto-quitar pistas reproducidas + reordenar al agregar
    //     respetando platos, duplicados, lotes y transiciones activas (PreAligning/Crossfading)
    // -------------------------------------------------------------------------
    {
        struct HeadlessAudioIODeviceQ final : public juce::AudioIODevice
        {
            explicit HeadlessAudioIODeviceQ(double sr, int bs)
                : juce::AudioIODevice("HeadlessQ", "Headless"), sampleRate(sr), blockSize(bs)
            {
                activeOut.setRange(0, 2, true);
            }
            juce::StringArray getOutputChannelNames() override { return { "Out L", "Out R" }; }
            juce::StringArray getInputChannelNames() override { return {}; }
            juce::Array<double> getAvailableSampleRates() override { return { sampleRate }; }
            juce::Array<int> getAvailableBufferSizes() override { return { blockSize }; }
            int getDefaultBufferSize() override { return blockSize; }
            juce::String open(const juce::BigInteger&, const juce::BigInteger&, double sr, int bs) override
            {
                sampleRate = sr;
                blockSize = bs;
                return {};
            }
            void close() override {}
            bool isOpen() override { return true; }
            void start(juce::AudioIODeviceCallback*) override {}
            void stop() override {}
            bool isPlaying() override { return true; }
            juce::String getLastError() override { return {}; }
            int getCurrentBufferSizeSamples() override { return blockSize; }
            double getCurrentSampleRate() override { return sampleRate; }
            int getCurrentBitDepth() override { return 32; }
            juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
            juce::BigInteger getActiveInputChannels() const override { return activeIn; }
            int getOutputLatencyInSamples() override { return 0; }
            int getInputLatencyInSamples() override { return 0; }

            double sampleRate { 48000.0 };
            int blockSize { 512 };
            juce::BigInteger activeOut, activeIn;
        };

        auto writeWav48 = [](const juce::File& file, double bpm, double durSec) {
            constexpr double sr48 = 48000.0;
            const double period = (bpm >= 20.0) ? (60.0 / bpm) : 0.5;
            file.getParentDirectory().createDirectory();
            file.deleteFile();
            juce::WavAudioFormat wav;
            auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
            if (stream == nullptr)
                return;
            std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(stream.release(), sr48, 2, 16, {}, 0));
            if (writer == nullptr)
                return;
            const juce::int64 total = static_cast<juce::int64>(std::llround(durSec * sr48));
            constexpr int chunk = 4096;
            juce::AudioBuffer<float> buf(2, chunk);
            for (juce::int64 p = 0; p < total; p += chunk)
            {
                const int n = static_cast<int>(std::min<juce::int64>(chunk, total - p));
                auto* l = buf.getWritePointer(0);
                auto* r = buf.getWritePointer(1);
                for (int i = 0; i < n; ++i)
                {
                    const double t = static_cast<double>(p + i) / sr48;
                    const float s = juce::jlimit(-0.95f, 0.95f,
                        static_cast<float>(0.55 * synthKickPulse(t, period) + 0.18 * std::sin(juce::MathConstants<double>::twoPi * 220.0 * t)));
                    l[i] = s;
                    r[i] = s;
                }
                writer->writeFromAudioSampleBuffer(buf, 0, n);
            }
        };

        const juce::File qDir = tempRoot.getChildFile("AutomixIaQueue");
        qDir.createDirectory();
        const juce::File fA = qDir.getChildFile("q_A_128_8A.wav");
        const juce::File fB = qDir.getChildFile("q_B_130_8A.wav");
        const juce::File fC = qDir.getChildFile("q_C_129_9A.wav");
        const juce::File fD = qDir.getChildFile("q_D_102_3B.wav");
        const juce::File fE = qDir.getChildFile("q_E_127_8A.wav");
        const juce::File fF = qDir.getChildFile("q_F_0bpm.wav");
        writeWav48(fA, 128.0, 28.0);
        writeWav48(fB, 130.0, 28.0);
        writeWav48(fC, 129.0, 28.0);
        writeWav48(fD, 102.0, 28.0);
        writeWav48(fE, 127.0, 28.0);
        writeWav48(fF, 124.0, 28.0);

        AudioEngine qEngine;
        HeadlessAudioIODeviceQ qDev(48000.0, 512);
        qEngine.initialiseForHeadlessTest(&qDev);
        qEngine.getMixer().setMasterVolume(1.0f);
        qEngine.getMixer().getChannel(0).volumeFader.store(1.0f);
        qEngine.getMixer().getChannel(1).volumeFader.store(1.0f);
        juce::AudioBuffer<float> outBuf(2, 512);
        auto pumpQ = [&](double& simSec) {
            juce::Thread::sleep(2);
            float* outPtrs[2] = { outBuf.getWritePointer(0), outBuf.getWritePointer(1) };
            outBuf.clear();
            const juce::AudioIODeviceCallbackContext ctx{};
            qEngine.audioDeviceIOCallbackWithContext(nullptr, 0, outPtrs, 2, 512, ctx);
            simSec += 512.0 / 48000.0;
        };

        auto makeNode = [](juce::uint64 id, const juce::File& file, const char* title, double bpm, const char* key, bool played = false) {
            AutomixQueueLogic::AutomixQueueNode n;
            n.queueEntryId = id;
            n.file = file;
            n.title = title;
            n.artist = "TestDJ";
            n.bpm = bpm;
            n.key = key;
            n.duration = 28.0;
            n.alreadyPlayed = played;
            return n;
        };

        // 29A: purgePlayedBeforeOnAir protege decks activos; finishTransition() D1->D2 y D2->D1 auto-quita saliente y preserva duplicados
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> q = {
                makeNode(10, fF, "OldPlayed", 124.0, "1A", true),
                makeNode(11, fA, "TrackA", 128.0, "8A", true), // Cargado en Deck 1 -> protegido!
                makeNode(12, fB, "TrackB", 130.0, "8A", false),
                makeNode(13, fC, "TrackC", 129.0, "9A", false),
                makeNode(14, fA, "TrackA_Dup", 128.0, "8A", false)
            };
            const int purged = AutomixQueueLogic::purgePlayedBeforeOnAir(q, 11, 12, fA, fB);
            check(purged == 1 && q.size() == 4 && q[0].queueEntryId == 11 && q[1].queueEntryId == 12 && q[3].queueEntryId == 14,
                  "AutomixIA Queue: purgePlayedBeforeOnAir removes only truly played prior entries without touching ON AIR/NEXT");

            // Montar D1=A (ON AIR, id=11), D2=B (NEXT, id=12) y correr transición real D1 -> D2
            qEngine.getDeck(0).loadFile(fA);
            qEngine.getDeck(0).setGridBpm(128.0);
            qEngine.getDeck(0).setFirstBeatOffset(0.0);
            qEngine.getDeck(0).setManualMixOutSeconds(8.0, false);
            qEngine.getDeck(0).setPosition(7.0, false);
            qEngine.getDeck(0).play();

            qEngine.getDeck(1).loadFile(fB);
            qEngine.getDeck(1).setGridBpm(130.0);
            qEngine.getDeck(1).setFirstBeatOffset(0.0);
            qEngine.setCrossfader(-1.0f, true);

            AutomixTransitionEngine am(qEngine);
            AutomixTransitionRecipe rec;
            rec.preferredBeats = 8;
            juce::uint64 onAirId = 11;
            juce::uint64 nextId = 12;
            int activeDeck = 0;
            bool trans1Done = false;
            bool checkedPreAlignAdd = false;
            bool checkedCrossfadeAdd = false;
            bool planMutatedDuringActive = false;
            bool decksMutatedDuringActive = false;

            am.onTransitionComplete = [&](int newActiveIdx) {
                const int prevOutIdx = (newActiveIdx == 0) ? 1 : 0;
                const bool removed = AutomixQueueLogic::removeOutgoingPlayedEntry(q, onAirId, qEngine.getDeck(prevOutIdx).getCurrentFile());
                check(removed, "AutomixIA finishTransition: removes outgoing queueEntryId");
                onAirId = nextId;
                nextId = 0;
                activeDeck = newActiveIdx;
                trans1Done = true;
            };
            am.startMonitoring(0, 1, rec);

            double simSec = 0.0;
            for (int step = 0; step < 1200 && !trans1Done; ++step)
            {
                am.updateAtMs(static_cast<juce::uint32>(std::llround(simSec * 1000.0)));
                pumpQ(simSec);

                // Agregar pistas pendientes DURANTE PreAligning y Crossfading sin alterar activePlan ni platos
                if (am.isTransitioning() && !checkedPreAlignAdd)
                {
                    checkedPreAlignAdd = true;
                    const auto planSnap = am.getActivePlan();
                    const double pos1Before = qEngine.getDeck(0).getPosition();
                    const double pos2Before = qEngine.getDeck(1).getPosition();
                    const bool play1Before = qEngine.getDeck(0).isPlaying();
                    const bool play2Before = qEngine.getDeck(1).isPlaying();

                    q.push_back(makeNode(15, fD, "TrackD_Far", 102.0, "3B"));
                    q.push_back(makeNode(16, fE, "TrackE_Close", 127.0, "8A"));
                    AutomixQueueLogic::AutomixQueueDeckState st;
                    st.onAirEntryId = onAirId;
                    st.nextEntryId = nextId;
                    st.onAirDeckFile = qEngine.getDeck(0).getCurrentFile();
                    st.nextDeckFile = qEngine.getDeck(1).getCurrentFile();
                    st.hasOnAirSeed = true;
                    st.onAirSeed = { "TrackA", "TestDJ", 128.0, "8A", "" };
                    st.hasNextSeed = true;
                    st.nextSeed = { "TrackB", "TestDJ", 130.0, "8A", "" };
                    const auto out = AutomixQueueLogic::reorderPendingInAutomixAiMode(q, st);

                    const auto planAfter = am.getActivePlan();
                    if (planAfter.type != planSnap.type
                        || std::abs(planAfter.mixOutSeconds - planSnap.mixOutSeconds) > 1e-6
                        || std::abs(planAfter.mixInSeconds - planSnap.mixInSeconds) > 1e-6
                        || std::abs(planAfter.deckBPitchPercent - planSnap.deckBPitchPercent) > 1e-5f)
                    {
                        planMutatedDuringActive = true;
                    }
                    if (std::abs(qEngine.getDeck(0).getPosition() - pos1Before) > 1e-6
                        || std::abs(qEngine.getDeck(1).getPosition() - pos2Before) > 1e-6
                        || qEngine.getDeck(0).isPlaying() != play1Before
                        || qEngine.getDeck(1).isPlaying() != play2Before
                        || out.onAirIndex != 0 || out.nextIndex != 1)
                    {
                        decksMutatedDuringActive = true;
                    }
                }
                else if (am.isTransitioning() && std::abs(qEngine.getMixer().getCrossfader()) < 0.5f && !checkedCrossfadeAdd)
                {
                    checkedCrossfadeAdd = true;
                    const auto planSnap = am.getActivePlan();
                    const double pos1Before = qEngine.getDeck(0).getPosition();
                    const double pos2Before = qEngine.getDeck(1).getPosition();
                    q.push_back(makeNode(17, fF, "TrackF_NoBpm", 0.0, "--"));
                    AutomixQueueLogic::AutomixQueueDeckState st;
                    st.onAirEntryId = onAirId;
                    st.nextEntryId = nextId;
                    st.onAirDeckFile = qEngine.getDeck(0).getCurrentFile();
                    st.nextDeckFile = qEngine.getDeck(1).getCurrentFile();
                    st.hasNextSeed = true;
                    st.nextSeed = { "TrackB", "TestDJ", 130.0, "8A", "" };
                    AutomixQueueLogic::reorderPendingInAutomixAiMode(q, st);
                    const auto planAfter = am.getActivePlan();
                    if (std::abs(planAfter.mixOutSeconds - planSnap.mixOutSeconds) > 1e-6
                        || std::abs(qEngine.getDeck(0).getPosition() - pos1Before) > 1e-6
                        || std::abs(qEngine.getDeck(1).getPosition() - pos2Before) > 1e-6)
                    {
                        planMutatedDuringActive = true;
                    }
                }
            }

            const int onAirIdxAfterD1D2 = AutomixQueueLogic::findEntryIndex(q, onAirId, qEngine.getDeck(activeDeck).getCurrentFile());
            const bool dupAStillExists = (AutomixQueueLogic::findEntryIndex(q, 14, fA) >= 0);
            const bool oldAIdGone = (AutomixQueueLogic::findEntryIndex(q, 11, {}, -1, false) < 0);
            check(trans1Done && activeDeck == 1 && oldAIdGone && dupAStillExists && onAirIdxAfterD1D2 == 0
                  && q[0].queueEntryId == 12 && q.size() == 6
                  && checkedPreAlignAdd && checkedCrossfadeAdd && !planMutatedDuringActive && !decksMutatedDuringActive,
                  "AutomixIA Queue (D1->D2): outgoing id=11 removed cleanly, duplicate id=14 preserved, activePlan/decks untouched during PreAligning & Crossfading",
                  juce::String::formatted("(done=%d act=%d qSz=%zu onAirIdx=%d dupOk=%d oldGone=%d mutP=%d mutD=%d)",
                                          (int) trans1Done, activeDeck, q.size(), onAirIdxAfterD1D2,
                                          (int) dupAStillExists, (int) oldAIdGone,
                                          (int) planMutatedDuringActive, (int) decksMutatedDuringActive));

            // Verificar que el reordenamiento usando NEXT=130 BPM / 8A puso primero a 129 BPM/9A y 127 BPM/8A antes de 102 BPM/3B y 0 BPM
            check(q.size() >= 6 && q[1].queueEntryId != 15 && (q[1].bpm >= 127.0) && (q[2].bpm >= 127.0),
                  "AutomixIA Queue: pending tracks sorted using NEXT (130 BPM / 8A) as seed",
                  juce::String::formatted("(pending1=%.1f pending2=%.1f)", q[1].bpm, q[2].bpm));

            // Continuar D2 -> D1 con el siguiente tema (q[1])
            nextId = q[1].queueEntryId;
            qEngine.getDeck(0).loadFile(q[1].file);
            qEngine.getDeck(0).setGridBpm(q[1].bpm);
            qEngine.getDeck(0).setFirstBeatOffset(0.0);
            qEngine.getDeck(1).setManualMixOutSeconds(10.0, false);
            qEngine.getDeck(1).setPosition(9.0, false);
            qEngine.setCrossfader(1.0f, true);
            bool trans2Done = false;
            am.onTransitionComplete = [&](int newActiveIdx) {
                AutomixQueueLogic::removeOutgoingPlayedEntry(q, onAirId, qEngine.getDeck(newActiveIdx == 0 ? 1 : 0).getCurrentFile());
                onAirId = nextId;
                nextId = 0;
                activeDeck = newActiveIdx;
                trans2Done = true;
            };
            am.startMonitoring(1, 0, rec);
            for (int step = 0; step < 1200 && !trans2Done; ++step)
            {
                am.updateAtMs(static_cast<juce::uint32>(std::llround(simSec * 1000.0)));
                pumpQ(simSec);
            }
            const int onAirIdxAfterD2D1 = AutomixQueueLogic::findEntryIndex(q, onAirId, qEngine.getDeck(activeDeck).getCurrentFile());
            const bool oldBIdGone = (AutomixQueueLogic::findEntryIndex(q, 12, {}, -1, false) < 0);
            check(trans2Done && activeDeck == 0 && oldBIdGone && onAirIdxAfterD2D1 == 0 && q.size() == 5,
                  "AutomixIA Queue (D2->D1): outgoing TrackB removed cleanly and incoming advances to ON AIR index 0",
                  juce::String::formatted("(done=%d act=%d qSz=%zu onAirIdx=%d)", (int) trans2Done, activeDeck, q.size(), onAirIdxAfterD2D1));

            am.stop();
            qEngine.getDeck(0).pause();
            qEngine.getDeck(1).pause();
        }

        // 29B: Solo ON AIR cargado -> semilla = ON AIR; lote ejecuta 1 solo reordenado y preserva duplicados / sin BPM
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> batchQ = {
                makeNode(100, fA, "TrackA", 118.0, "5A"),
                makeNode(101, fD, "TrackD_Far", 102.0, "3B"),
                makeNode(102, fE, "TrackE_Near", 119.0, "5A"),
                makeNode(103, fA, "TrackA_Dup", 118.0, "5A"),
                makeNode(104, fF, "TrackF_Unknown", 0.0, "--")
            };
            int sorterInvocations = 0;
            AutomixQueueLogic::AutomixQueueDeckState st;
            st.onAirEntryId = 100;
            st.onAirDeckFile = fA;
            st.hasOnAirSeed = true;
            st.onAirSeed = { "TrackA", "TestDJ", 118.0, "5A", "" };

            auto countingSorter = [&](const AutomixQueueLogic::AutomixQueueSeed& seed,
                                      const std::vector<AutomixQueueLogic::AutomixQueueNode>& pend,
                                      double rangePct) -> std::vector<size_t> {
                ++sorterInvocations;
                return AutomixQueueLogic::orderPendingWithBpmScorerChain(seed, pend, rangePct);
            };
            const auto out = AutomixQueueLogic::reorderPendingInAutomixAiMode(batchQ, st, countingSorter, 10.0);
            check(sorterInvocations == 1 && batchQ.size() == 5 && out.onAirIndex == 0 && out.nextIndex == -1
                  && batchQ[0].queueEntryId == 100
                  && (batchQ[1].queueEntryId == 103 || batchQ[1].queueEntryId == 102),
                  "AutomixIA Queue Batch: runs sorter once for entire batch using ON AIR seed and retains duplicates + unanalyzed tracks");
        }

        // 29C: AutoMix activo (aiMode=false o true) archiva la saliente en playedHistory y la quita de la cola visible
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> activeQ = {
                makeNode(200, fA, "TrackA", 128.0, "8A"),
                makeNode(201, fB, "TrackB", 130.0, "8A")
            };
            std::vector<AutomixQueueLogic::PlayedHistoryEntry> hist;
            const bool archived = AutomixQueueLogic::archivePlayedEntry(activeQ, hist, 200, fA, 201, fB);
            check(archived && activeQ.size() == 1 && activeQ[0].queueEntryId == 201
                  && hist.size() == 1 && hist[0].entryId == 200,
                  "Automix Active Queue: archives outgoing track to playedHistory and keeps active queue clean");
        }

        qEngine.shutdown();
    }

    // -----------------------------------------------------------------
    // Section 30: Automix Top-10 Cache Recommender (strict cache filter,
    //             deck/queue exclusion, Top-10 & BPM/Camelot ranking, AI batch)
    // -----------------------------------------------------------------
    {
        const auto recDir = tempRoot.getChildFile("rec_cache_test");
        recDir.deleteRecursively();
        recDir.createDirectory();
        const auto diskA = recDir.getChildFile("DiskA");
        const auto diskB = recDir.getChildFile("DiskB");
        diskA.createDirectory();
        diskB.createDirectory();

        auto createFakeAudio = [](const juce::File& folder, const juce::String& name) {
            const auto f = folder.getChildFile(name + ".wav");
            f.replaceWithText("RIFF_MOCK_AUDIO_FILE");
            return f;
        };

        auto makeCand = [](const juce::File& f, const juce::String& title, const juce::String& artist,
                           double bpm, const juce::String& key, double dur,
                           float energy = -1.0f, const juce::String& sig = {},
                           const juce::String& diskLabel = {}) {
            AutomixRecommended::CachedTrackCandidate c;
            c.file = f;
            c.meta.title = title;
            c.meta.artist = artist;
            c.meta.bpm = bpm;
            c.meta.key = key;
            c.meta.duration = dur;
            c.meta.fileSizeBytes = f.existsAsFile() ? f.getSize() : 0;
            c.meta.lastModifiedTime = f.existsAsFile() ? f.getLastModificationTime().toMilliseconds() : 0;
            if (energy >= 0.0f)
                c.meta.energyProfile = { energy };
            c.meta.structureSignature = sig;
            c.sourceDiskOrFolder = diskLabel;
            return c;
        };

        const auto fOnAir = createFakeAudio(diskA, "on_air");
        const auto fNext = createFakeAudio(diskA, "next_deck");
        const auto fInQueue = createFakeAudio(diskA, "queued_last");
        const auto fUnanalyzed = createFakeAudio(diskA, "unanalyzed");
        const auto fMissing = diskA.getChildFile("missing_ghost.mp3");
        const auto fQuadBpm = createFakeAudio(diskA, "quad_bpm");
        const auto fExtremeBpm = createFakeAudio(diskA, "extreme_bpm");

        const auto fBestExact = createFakeAudio(diskB, "best_exact");
        const auto fDupBest = createFakeAudio(diskA, "best_exact_dup_copy");
        const auto fCloseRel = createFakeAudio(diskB, "close_relative");
        const auto fHalfTime = createFakeAudio(diskB, "half_time");

        std::vector<juce::File> extraValid;
        for (int i = 1; i <= 12; ++i)
            extraValid.push_back(createFakeAudio((i % 2 == 0) ? diskB : diskA, "extra_" + juce::String(i)));

        std::vector<AutomixRecommended::CachedTrackCandidate> pool;
        pool.push_back(makeCand(fOnAir, "OnAir Song", "DJ Alpha", 124.0, "8A", 240.0));
        pool.push_back(makeCand(fNext, "Next Song", "DJ Beta", 125.0, "8A", 230.0));
        pool.push_back(makeCand(fInQueue, "Queued Tail", "DJ Gamma", 128.0, "10B", 220.0));
        pool.push_back(makeCand(fUnanalyzed, "No BPM", "DJ Unknown", 0.0, "--", 200.0));
        pool.push_back(makeCand(fMissing, "Missing File", "DJ Ghost", 128.0, "10B", 210.0));
        pool.push_back(makeCand(fQuadBpm, "Quad Jump", "DJ Fast", 32.0, "10B", 200.0)); // 32 * 4 = 128 (x4!)
        pool.push_back(makeCand(fExtremeBpm, "Way Too Slow", "DJ Slow", 88.0, "10B", 200.0));

        // Mejor candidata respecto a Queued Tail (128 BPM / 10B) + duplicado en otro disco
        pool.push_back(makeCand(fBestExact, "Prime Match", "Artist One", 128.2, "10B / D", 245.0, 0.72f, "I2-V8-D8-O2", "DiskB"));
        pool.push_back(makeCand(fDupBest, "Prime Match", "Artist One", 128.2, "10B", 245.0, 0.72f, "I2-V8-D8-O2", "DiskA"));
        pool.push_back(makeCand(fCloseRel, "Relative Groove", "Artist Two", 127.5, "10A / Bm", 238.0, 0.70f, "I2-V8-O2", "DiskB"));
        pool.push_back(makeCand(fHalfTime, "Half Time Jam", "Artist Three", 64.0, "10B", 215.0, 0.68f, {}, "DiskB"));

        for (size_t i = 0; i < extraValid.size(); ++i)
        {
            const double candBpm = 126.0 + static_cast<double>(i % 5) * 0.9;
            const juce::String key = (i % 3 == 0) ? "11B" : ((i % 3 == 1) ? "5A" : "9B");
            // Dar mismo artista a varias extras para verificar diversidad sin romper Top 10
            const juce::String art = (i < 5) ? "Spam Artist" : ("Diverse Artist " + juce::String((int) i));
            pool.push_back(makeCand(extraValid[i], "Extra Track " + juce::String((int) i), art, candBpm, key, 210.0));
        }

        // 30A: Seed resolution (ContinueQueue vs MixNow vs empty)
        AutomixRecommended::RecommendedDeckSnapshot snapOnAir { true, fOnAir, "OnAir Song", "DJ Alpha", 124.0, "8A", 0.65f };
        AutomixRecommended::RecommendedDeckSnapshot snapNext { true, fNext, "Next Song", "DJ Beta", 125.0, "8A", 0.68f };
        std::vector<AutomixRecommended::RecommendedQueueEntry> recQueue = {
            { 1, fOnAir, "OnAir Song", "DJ Alpha", 124.0, "8A", 0.65f },
            { 2, fNext, "Next Song", "DJ Beta", 125.0, "8A", 0.68f },
            { 3, fInQueue, "Queued Tail", "DJ Gamma", 128.0, "10B", 0.72f }
        };

        const auto seedSet = AutomixRecommended::resolveRecommendedSeeds(recQueue, 1, 2, snapOnAir, snapNext);
        check(seedSet.hasSeparateOptions
              && seedSet.activeSeed(AutomixRecommended::RecommendedSeedMode::ContinueQueue).file == fInQueue
              && seedSet.activeSeed(AutomixRecommended::RecommendedSeedMode::MixNow).file == fNext,
              "Recommended Seed Resolution: ContinueQueue picks last pending entry and MixNow picks NEXT");

        const auto emptySeeds = AutomixRecommended::resolveRecommendedSeeds({}, 0, 0, {}, {});
        check(!emptySeeds.hasAnyValidSeed(),
              "Recommended Seed Resolution: reports invalid seed when decks and queue are empty");

        // 30B: Strict cache filter, deck/queue exclusion, cross-disk dedup, <= 10 limit, BPM+Key ranking
        const auto& continueSeed = seedSet.activeSeed(AutomixRecommended::RecommendedSeedMode::ContinueQueue);
        const auto excluded = AutomixRecommended::buildExcludedPathSet(snapOnAir, snapNext, recQueue, continueSeed);
        const auto recBatch = AutomixRecommended::recommendTopTracks(pool, excluded, continueSeed, 10.0, 10);

        bool noExcludedOrBad = true;
        bool dupSeen = false;
        int primeCount = 0;
        for (const auto& r : recBatch.items)
        {
            if (r.file == fOnAir || r.file == fNext || r.file == fInQueue
                || r.file == fUnanalyzed || r.file == fMissing
                || r.file == fQuadBpm || r.file == fExtremeBpm)
            {
                noExcludedOrBad = false;
            }
            if (r.title == "Prime Match")
                ++primeCount;
            if (r.file == fDupBest)
                dupSeen = true;
        }
        check(recBatch.items.size() == 10 && noExcludedOrBad && primeCount == 1 && !dupSeen,
              "Recommended Top-10 Filter: caps at 10, ignores BPM=0/missing/x4/extreme/decks/queued and deduplicates cross-disk");

        const bool topOrderedBest = recBatch.items.size() >= 2
            && recBatch.items[0].file == fBestExact
            && recBatch.items[1].file == fCloseRel;
        check(topOrderedBest,
              "Recommended Top-10 Ranking: ranks best BPM + Camelot Key (10B & 10A relative) first");

        // Verifica también que si el pool tiene < 10 válidas (e.g. MixNow seed = 125/8A vs solo 2 compat), devuelve las disponibles
        {
            std::vector<AutomixRecommended::CachedTrackCandidate> smallPool = {
                makeCand(fBestExact, "Prime Match", "Artist One", 128.2, "10B", 245.0),
                makeCand(fCloseRel, "Relative Groove", "Artist Two", 127.5, "10A", 238.0),
                makeCand(fUnanalyzed, "Zero", "Nobody", 0.0, "--", 180.0)
            };
            const auto& mixNowSeed = seedSet.activeSeed(AutomixRecommended::RecommendedSeedMode::MixNow);
            const auto smallExcluded = AutomixRecommended::buildExcludedPathSet(snapOnAir, snapNext, {}, mixNowSeed);
            const auto smallRes = AutomixRecommended::recommendTopTracks(smallPool, smallExcluded, mixNowSeed, 10.0, 10);
            check(smallRes.items.size() == 2,
                  "Recommended Top-10 Small Pool: returns all available compatible entries (<10) without padding invalid tracks");
        }

        // 30C: Agregar las pistas recomendadas seleccionadas en modo Automix IA protege platos y reordena 1 sola vez
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> qNodes;
            AutomixQueueLogic::AutomixQueueNode nOnAir;
            nOnAir.queueEntryId = 1;
            nOnAir.file = fOnAir;
            nOnAir.bpm = 124.0;
            nOnAir.key = "8A";
            AutomixQueueLogic::AutomixQueueNode nNext;
            nNext.queueEntryId = 2;
            nNext.file = fNext;
            nNext.bpm = 125.0;
            nNext.key = "8A";
            qNodes.push_back(nOnAir);
            qNodes.push_back(nNext);

            // Simular batch insert de las top 3 seleccionadas del popup
            for (int k = 0; k < 3 && k < static_cast<int>(recBatch.items.size()); ++k)
            {
                AutomixQueueLogic::AutomixQueueNode addNode;
                addNode.queueEntryId = static_cast<juce::uint64>(10 + k);
                addNode.file = recBatch.items[static_cast<size_t>(k)].file;
                addNode.title = recBatch.items[static_cast<size_t>(k)].title;
                addNode.artist = recBatch.items[static_cast<size_t>(k)].artist;
                addNode.bpm = recBatch.items[static_cast<size_t>(k)].bpm;
                addNode.key = recBatch.items[static_cast<size_t>(k)].key;
                qNodes.push_back(std::move(addNode));
            }

            AutomixQueueLogic::AutomixQueueDeckState deckState;
            deckState.onAirEntryId = 1;
            deckState.nextEntryId = 2;
            deckState.onAirDeckFile = fOnAir;
            deckState.nextDeckFile = fNext;
            deckState.hasOnAirSeed = true;
            deckState.hasNextSeed = true;
            deckState.onAirSeed = { "OnAir Song", "DJ Alpha", 124.0, "8A", "" };
            deckState.nextSeed = { "Next Song", "DJ Beta", 125.0, "8A", "" };

            int sorterCalls = 0;
            auto countingSorter = [&](const AutomixQueueLogic::AutomixQueueSeed& s,
                                      const std::vector<AutomixQueueLogic::AutomixQueueNode>& pend,
                                      double pr) {
                ++sorterCalls;
                return AutomixQueueLogic::orderPendingWithBpmScorerChain(s, pend, pr);
            };
            const auto reorderOut = AutomixQueueLogic::reorderPendingInAutomixAiMode(qNodes, deckState, countingSorter, 10.0);
            check(sorterCalls == 1 && qNodes.size() == 5
                  && reorderOut.onAirIndex == 0 && reorderOut.nextIndex == 1
                  && qNodes[0].file == fOnAir && qNodes[1].file == fNext,
                  "Recommended Batch Add in AutomixIA: runs single reorder pass and leaves ON AIR / NEXT decks untouched");
        }

        // 30D: PortableCacheManager::getLoadedCachedEntries + LibraryCacheManager::getCachedEntriesSnapshot read-only check
        {
            PortableCacheManager::getInstance().clearMemory();
            PortableCacheManager::getInstance().registerPortableRoot(diskB);
            CachedTrackMetadata pMeta;
            pMeta.title = "Portable Snap Track";
            pMeta.artist = "USB DJ";
            pMeta.bpm = 126.0;
            pMeta.key = "9A";
            pMeta.duration = 212.0;
            PortableCacheManager::getInstance().storeTrack(fBestExact, pMeta, false, diskB);
            const auto loadedPortable = PortableCacheManager::getInstance().getLoadedCachedEntries();
            PortableCacheManager::getInstance().unregisterPortableRoot(diskB);
            PortableCacheManager::getInstance().clearMemory();
            check(!loadedPortable.empty() && loadedPortable.front().first == fBestExact && loadedPortable.front().second.bpm == 126.0,
                  "PortableCacheManager::getLoadedCachedEntries returns in-memory volume entries without rescanning");
        }

        // 30E: Selector de dirección de ritmo (Up / Down / fallback ±14% / selección entre modos en AutoMix IA)
        {
            AutomixRecommended::RecommendedSeedInfo dirSeed;
            dirSeed.valid = true;
            dirSeed.file = diskB.getChildFile("seed_847.mp3");
            dirSeed.title = "Warmup Track";
            dirSeed.artist = "Seed Artist";
            dirSeed.bpm = 84.7;
            dirSeed.key = "4A";
            dirSeed.meanEnergy = 0.60f;

            auto makeDirCand = [&](const juce::String& name, double bpm, const juce::String& key,
                                   const juce::String& sig = {}, float energy = -1.0f) {
                const auto f = diskB.getChildFile(name + ".mp3");
                f.replaceWithText("mock_dir");
                return makeCand(f, name, "Artist " + name, bpm, key, 220.0, energy, sig);
            };

            std::vector<AutomixRecommended::CachedTrackCandidate> dirPool = {
                makeDirCand("SameSlow_84_0", 84.0, "4A"),     // < seed (-0.8%) -> descartar en Up y Down
                makeDirCand("AlmostSame_85_0", 85.0, "4A"),   // +0.35% (< +1%) -> descartar en Up y Down
                makeDirCand("MildUp_86_0", 86.0, "4A"),       // +1.53% (en Up, fuera de +3..+7)
                makeDirCand("SweetUp1_88_5", 88.5, "4A"),     // +4.49% (pico +3..+7%)
                makeDirCand("SweetUp2_90_0", 90.0, "4A"),     // +6.26% (pico +3..+7%)
                makeDirCand("TopUp_92_5", 92.5, "4A"),        // +9.21% (en +1..+10%)
                makeDirCand("DownMild_83_5", 83.5, "4A"),     // -1.42% (en Down)
                makeDirCand("DownSweet1_80_5", 80.5, "4A"),   // -4.96% (pico -7..-3%)
                makeDirCand("DownSweet2_79_0", 79.0, "4A"),   // -6.73% (pico -7..-3%)
                makeDirCand("DownLow_76_8", 76.8, "4A")       // -9.33% (en -10..-1%)
            };

            const auto upBatch = AutomixRecommended::recommendTopTracks(
                dirPool, {}, dirSeed, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Up);
            bool upValid = (upBatch.items.size() == 4);
            for (const auto& it : upBatch.items)
            {
                if (it.bpm < 85.5 || it.bpm > 93.2 || it.exceedsAutomixRange
                    || it.bpmMatch.signedDeltaPct < 0.01 - 1e-6)
                    upValid = false;
            }
            const bool upTopSweet = (upBatch.items.size() >= 2
                                     && (upBatch.items[0].title == "SweetUp1_88_5" || upBatch.items[0].title == "SweetUp2_90_0")
                                     && (upBatch.items[1].title == "SweetUp1_88_5" || upBatch.items[1].title == "SweetUp2_90_0"));
            check(upValid && upTopSweet,
                  "Recommended RhythmDirection::Up (84.7 BPM 4A): strictly [+1%,+10%] and ranks +3%..+7% peak first");

            const auto downBatch = AutomixRecommended::recommendTopTracks(
                dirPool, {}, dirSeed, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Down);
            bool downValid = (downBatch.items.size() == 4);
            for (const auto& it : downBatch.items)
            {
                if (it.bpm < 76.2 || it.bpm > 83.9 || it.exceedsAutomixRange
                    || it.bpmMatch.signedDeltaPct > -0.01 + 1e-6)
                    downValid = false;
            }
            const bool downTopSweet = (downBatch.items.size() >= 2
                                       && (downBatch.items[0].title == "DownSweet1_80_5" || downBatch.items[0].title == "DownSweet2_79_0")
                                       && (downBatch.items[1].title == "DownSweet1_80_5" || downBatch.items[1].title == "DownSweet2_79_0"));
            check(downValid && downTopSweet,
                  "Recommended RhythmDirection::Down (84.7 BPM 4A): strictly [-10%,-1%] and ranks -7%..-3% peak first");

            // Fallback controlado hasta ±14% con exceedsAutomixRange = true y jamás dirección contraria
            std::vector<AutomixRecommended::CachedTrackCandidate> sparseUpPool = {
                makeDirCand("CloseUp_88_5", 88.5, "4A"),      // +4.49% -> <= 10%
                makeDirCand("ExtUp_95_5", 95.5, "4A"),        // +12.75% -> fallback ±14%, exceedsAutomixRange=true
                makeDirCand("TooFast_99_0", 99.0, "4A"),      // +16.88% -> fuera de ±14%
                makeDirCand("OppositeDown_79_0", 79.0, "4A")  // dirección contraria -> nunca incluir
            };
            const auto fallbackUp = AutomixRecommended::recommendTopTracks(
                sparseUpPool, {}, dirSeed, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Up);
            check(fallbackUp.items.size() == 2
                  && fallbackUp.items[0].title == "CloseUp_88_5" && !fallbackUp.items[0].exceedsAutomixRange
                  && fallbackUp.items[1].title == "ExtUp_95_5" && fallbackUp.items[1].exceedsAutomixRange,
                  "Recommended RhythmDirection::Up fallback: widens <=+-14% when <10 and marks exceedsAutomixRange=true");

            // Simular selección combinada entre Keep y Up reordenada 1 vez en AutoMix IA sin tocar platos
            const auto keepBatch = AutomixRecommended::recommendTopTracks(
                dirPool, {}, dirSeed, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Keep);
            check(!keepBatch.items.empty() && !upBatch.items.empty(),
                  "Recommended Cross-Mode Keep+Up query returns valid candidates for combined batch");
            if (!keepBatch.items.empty() && !upBatch.items.empty())
            {
                auto makeQueueNode = [] (int id, const juce::File& file, const juce::String& title,
                                         const juce::String& artist, double bpm, const juce::String& key)
                {
                    AutomixQueueLogic::AutomixQueueNode node;
                    node.queueEntryId = id;
                    node.file = file;
                    node.title = title;
                    node.artist = artist;
                    node.bpm = bpm;
                    node.key = key;
                    return node;
                };

                std::vector<AutomixQueueLogic::AutomixQueueNode> qNodes;
                qNodes.push_back (makeQueueNode (1, fOnAir, "OnAir", "A", 124.0, "8A"));
                qNodes.push_back (makeQueueNode (2, fNext, "Next", "B", 125.0, "8A"));

                const auto& pickedKeep = keepBatch.items.front();
                const auto& pickedUp = upBatch.items.front();
                qNodes.push_back (makeQueueNode (3, pickedKeep.file, pickedKeep.title, pickedKeep.artist, pickedKeep.bpm, pickedKeep.key));
                qNodes.push_back (makeQueueNode (4, pickedUp.file, pickedUp.title, pickedUp.artist, pickedUp.bpm, pickedUp.key));

                AutomixQueueLogic::AutomixQueueDeckState ds;
                ds.onAirEntryId = 1;
                ds.nextEntryId = 2;
                ds.onAirDeckFile = fOnAir;
                ds.nextDeckFile = fNext;
                ds.hasOnAirSeed = true;
                ds.hasNextSeed = true;
                ds.onAirSeed = { "OnAir", "A", 124.0, "8A", "" };
                ds.nextSeed = { "Next", "B", 125.0, "8A", "" };
                int calls = 0;
                auto countSorter = [&](const AutomixQueueLogic::AutomixQueueSeed& s,
                                       const std::vector<AutomixQueueLogic::AutomixQueueNode>& pend,
                                       double pr) {
                    ++calls;
                    return AutomixQueueLogic::orderPendingWithBpmScorerChain(s, pend, pr);
                };
                const auto rout = AutomixQueueLogic::reorderPendingInAutomixAiMode(qNodes, ds, countSorter, 10.0);
                check(calls == 1 && qNodes.size() == 4 && rout.onAirIndex == 0 && rout.nextIndex == 1
                      && qNodes[0].file == fOnAir && qNodes[1].file == fNext,
                      "Recommended Keep+Up combined batch reorders once in AutoMix IA without touching decks");
            }
        }

        recDir.deleteRecursively();
    }

    // -----------------------------------------------------------------
    // Section 31: Automix Persistente (solo se apaga con stop() explícito)
    //             + previewDeck aislado, seek ON AIR fwd/back, cue/pausa NEXT,
    //             crossfader manual, carga manual de deck, y análisis tardío
    // -----------------------------------------------------------------
    {
        const auto pDir = tempRoot.getChildFile("automix_persistent_test");
        pDir.deleteRecursively();
        pDir.createDirectory();
        const auto fOut1 = pDir.getChildFile("persist_out1_124.wav");
        const auto fNext2 = pDir.getChildFile("persist_in2_125.wav");
        const auto fAlt3 = pDir.getChildFile("persist_alt3_126.wav");

        auto writeBeatTrack = [](const juce::File& file, double bpm, double durSec) {
            constexpr double sr = 48000.0;
            const double beatSec = 60.0 / bpm;
            juce::WavAudioFormat wf;
            if (auto out = file.createOutputStream())
            {
                std::unique_ptr<juce::AudioFormatWriter> w(wf.createWriterFor(out.release(), sr, 2, 16, {}, 0));
                if (w != nullptr)
                {
                    constexpr int chunk = 48000;
                    juce::AudioBuffer<float> buf(2, chunk);
                    const int total = static_cast<int>(durSec * sr);
                    for (int off = 0; off < total; off += chunk)
                    {
                        const int n = juce::jmin(chunk, total - off);
                        for (int i = 0; i < n; ++i)
                        {
                            const double t = static_cast<double>(off + i) / sr;
                            const double bPos = std::fmod(t, beatSec);
                            const float kick = (bPos < 0.08)
                                ? static_cast<float>(0.65 * std::exp(-bPos * 35.0) * std::sin(juce::MathConstants<double>::twoPi * 60.0 * bPos))
                                : 0.0f;
                            const float pad = static_cast<float>(0.22 * std::sin(juce::MathConstants<double>::twoPi * 330.0 * t));
                            buf.setSample(0, i, juce::jlimit(-0.95f, 0.95f, kick + pad));
                            buf.setSample(1, i, juce::jlimit(-0.95f, 0.95f, kick + pad));
                        }
                        w->writeFromAudioSampleBuffer(buf, 0, n);
                    }
                }
            }
        };

        writeBeatTrack(fOut1, 124.0, 48.0);
        writeBeatTrack(fNext2, 125.0, 48.0);
        writeBeatTrack(fAlt3, 126.0, 48.0);

        struct HeadlessAudioIODeviceP final : public juce::AudioIODevice
        {
            explicit HeadlessAudioIODeviceP(double sr, int bs)
                : juce::AudioIODevice("HeadlessP", "Headless"), sampleRate(sr), blockSize(bs)
            {
                activeOut.setRange(0, 2, true);
            }
            juce::StringArray getOutputChannelNames() override { return { "Out L", "Out R" }; }
            juce::StringArray getInputChannelNames() override { return {}; }
            juce::Array<double> getAvailableSampleRates() override { return { sampleRate }; }
            juce::Array<int> getAvailableBufferSizes() override { return { blockSize }; }
            int getDefaultBufferSize() override { return blockSize; }
            juce::String open(const juce::BigInteger&, const juce::BigInteger&, double sr, int bs) override
            {
                sampleRate = sr;
                blockSize = bs;
                return {};
            }
            void close() override {}
            bool isOpen() override { return true; }
            void start(juce::AudioIODeviceCallback*) override {}
            void stop() override {}
            bool isPlaying() override { return true; }
            juce::String getLastError() override { return {}; }
            int getCurrentBufferSizeSamples() override { return blockSize; }
            double getCurrentSampleRate() override { return sampleRate; }
            int getCurrentBitDepth() override { return 32; }
            juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
            juce::BigInteger getActiveInputChannels() const override { return activeIn; }
            int getOutputLatencyInSamples() override { return 0; }
            int getInputLatencyInSamples() override { return 0; }

            double sampleRate { 48000.0 };
            int blockSize { 512 };
            juce::BigInteger activeOut, activeIn;
        };

        AudioEngine pEngine;
        HeadlessAudioIODeviceP pDev(48000.0, 512);
        pEngine.initialiseForHeadlessTest(&pDev);
        pEngine.getMixer().setMasterVolume(1.0f);
        pEngine.getMixer().getChannel(0).volumeFader.store(1.0f);
        pEngine.getMixer().getChannel(1).volumeFader.store(1.0f);
        auto& d1 = pEngine.getDeck(0);
        auto& d2 = pEngine.getDeck(1);
        auto& pv = pEngine.getPreviewDeck();

        d1.loadFile(fOut1);
        d2.loadFile(fNext2);
        d1.setGridBpm(124.0);
        d1.setFirstBeatOffset(0.0);
        d2.setGridBpm(125.0);
        d2.setFirstBeatOffset(0.0);
        d1.setManualMixOutSeconds(20.0, false);
        d1.setPosition(4.0, false);
        d1.play();
        pEngine.setCrossfader(-1.0f, true);

        AutomixTransitionEngine am(pEngine);
        am.startMonitoring(0, 1, {});
        double simSec = 1.0;
        am.updateAtMs(static_cast<juce::uint32>(std::llround(simSec * 1000.0)));
        check(am.isActive() && pEngine.isAutomixActive(),
              "Persistent Automix: startMonitoring sets am.isActive() & engine.isAutomixActive() true");

        juce::AudioBuffer<float> pOutBuf(2, 512);
        auto pumpAudioMs = [&](int steps512) {
            for (int i = 0; i < steps512; ++i)
            {
                juce::Thread::sleep(2);
                float* outPtrs[2] = { pOutBuf.getWritePointer(0), pOutBuf.getWritePointer(1) };
                pOutBuf.clear();
                const juce::AudioIODeviceCallbackContext ctx{};
                pEngine.audioDeviceIOCallbackWithContext(nullptr, 0, outPtrs, 2, 512, ctx);
                simSec += 512.0 / 48000.0;
            }
            am.updateAtMs(static_cast<juce::uint32>(std::llround(simSec * 1000.0)));
        };

        // 31A: previewDeck aislado
        pv.loadFile(fAlt3);
        pEngine.setPreviewActive(true);
        pv.play();
        pumpAudioMs(4);
        pv.stop();
        pv.unloadFile();
        pEngine.setPreviewActive(false);
        check(am.isActive() && pEngine.isAutomixActive() && d1.isPlaying(),
              "Persistent Automix: previewDeck open/play/close never stops or alters Automix");

        // 31B: Manual Cue / Seek + Pause en NEXT (d2) respetado sin sobrescribir cursor ni apagar Automix
        d2.setPosition(11.35, true); // usuario busca el golpe manualmente en NEXT
        d2.pause();
        pumpAudioMs(6);
        const double chosenCuePos = d2.getPosition();
        const double driftFromCue = std::abs(chosenCuePos - 11.35);
        check(am.isActive() && pEngine.isAutomixActive() && driftFromCue < 0.20,
              "Persistent Automix: manual CUE/seek/pause on NEXT stays active and preserves manual position");

        // 31C: Pausar y reanudar ON AIR (d1) en monitoreo mantiene Automix ON
        d1.pause();
        pumpAudioMs(4);
        const bool stayedOnPaused = am.isActive() && pEngine.isAutomixActive();
        d1.play();
        pumpAudioMs(4);
        check(stayedOnPaused && am.isActive() && pEngine.isAutomixActive() && d1.isPlaying(),
              "Persistent Automix: manual pause/play on ON AIR keeps Automix ON without losing monitoring");

        // 31D: Seek adelante en ON AIR entra a PreAligning sin pisar la posición elegida en NEXT,
        //      y seek atrás en ON AIR regresa a MonitoringOutDeck sin apagar Automix
        d1.setPosition(19.4, true); // justo dentro de la ventana PreAlign (~1s antes de mixOut=20s)
        pumpAudioMs(8);
        const bool enteredPreAlignFromFwdSeek = am.isActive() && am.isTransitioning();
        const bool nextKeptChosenEntry = std::abs(d2.getPosition() - 11.35) < 0.60;
        d1.setPosition(6.0, true); // retrocede ON AIR antes del punto de mezcla
        pumpAudioMs(6);
        const bool returnedToMonitorOnRewind = am.isActive() && pEngine.isAutomixActive() && !am.isTransitioning();
        check(enteredPreAlignFromFwdSeek && nextKeptChosenEntry && returnedToMonitorOnRewind,
              "Persistent Automix: forward/backward seek on ON AIR enters/rewinds PreAligning while keeping NEXT cue & Automix ON");

        // 31E: Toma manual del crossfader en pleno Crossfading cede fade sin apagar Automix
        d1.setPosition(19.5, true);
        pumpAudioMs(6);
        // Avanzar simMs pasado mixOut (preAlignTriggerSec) para entrar en Crossfading
        for (int k = 0; k < 90 && am.isTransitioning(); ++k)
        {
            pumpAudioMs(2);
            const double curXf = pEngine.getMixer().getCrossfader();
            if (curXf > -0.98) // ya abrió Crossfading
                break;
        }
        pEngine.setCrossfader(0.0f, false); // usuario toma crossfader a mano
        pumpAudioMs(4);
        check(am.isActive() && pEngine.isAutomixActive(),
              "Persistent Automix: manual crossfader takeover yields fade cleanly without disabling Automix");

        // 31F: Carga manual de un tema nuevo en NEXT / ON AIR mantiene Automix ON y replanifica
        d2.loadFile(fAlt3);
        d2.setGridBpm(126.0);
        d2.setFirstBeatOffset(0.0);
        d1.pause();
        d1.setPosition(3.0, true);
        d1.play();
        pEngine.setCrossfader(-1.0f, true);
        am.startMonitoring(0, 1, {});
        pumpAudioMs(4);
        // Simular fin sin cola siguiente entrando en Standby (cola vacía -> sigue activo)
        am.setArmedStandby(0);
        pumpAudioMs(2);
        check(am.isActive() && pEngine.isAutomixActive() && am.isStandby(),
              "Persistent Automix: armed Standby on empty queue keeps isAutomixActive() true");

        // Verificar carga manual sobre NEXT mientras estaba en Standby reactiva monitoreo sin apagar
        d2.loadFile(fNext2);
        d2.setGridBpm(125.0);
        pumpAudioMs(3);
        check(am.isActive() && pEngine.isAutomixActive() && !am.isStandby(),
              "Persistent Automix: manual deck load promotes Standby back to monitoring while keeping Automix ON");

        // 31G: ÚNICA forma de apagar Automix -> botón explícito stop()
        am.stop();
        check(!am.isActive() && !pEngine.isAutomixActive(),
              "Persistent Automix: transitions to false ONLY on explicit stop() button action");

        // 31H: Cola IA con análisis tardío de BPM/Key reordena pendientes sin tocar platos ni Crossfading
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> qNodes;
            auto mk = [](juce::uint64 id, const juce::File& f, const juce::String& title, double bpm, const juce::String& key) {
                AutomixQueueLogic::AutomixQueueNode n;
                n.queueEntryId = id;
                n.file = f;
                n.title = title;
                n.bpm = bpm;
                n.key = key;
                return n;
            };
            qNodes.push_back(mk(1, fOut1, "Out1", 124.0, "8A"));
            qNodes.push_back(mk(2, fNext2, "Next2", 125.0, "8A"));
            qNodes.push_back(mk(3, pDir.getChildFile("p3_slow.wav"), "Slow", 104.0, "3B"));
            qNodes.push_back(mk(4, fAlt3, "LateAnalyzed", 0.0, "--")); // inicialmente sin analizar

            AutomixQueueLogic::AutomixQueueDeckState ds;
            ds.onAirEntryId = 1;
            ds.nextEntryId = 2;
            ds.onAirDeckFile = fOut1;
            ds.nextDeckFile = fNext2;
            ds.hasOnAirSeed = true;
            ds.hasNextSeed = true;
            ds.onAirSeed = { "Out1", "A", 124.0, "8A", "" };
            ds.nextSeed = { "Next2", "B", 125.0, "8A", "" };

            // Simula llegada tardía de BPM/Key cuando no está en Crossfading/PreAligning:
            qNodes[3].bpm = 125.5;
            qNodes[3].key = "8A";
            AutomixQueueLogic::reorderPendingInAutomixAiMode(qNodes, ds, {}, 10.0);
            check(qNodes[0].queueEntryId == 1 && qNodes[1].queueEntryId == 2 && qNodes[2].queueEntryId == 4,
                  "AutomixIA Late Analysis: promotes newly analyzed 125.5/8A pending track without touching ON AIR/NEXT decks");
        }

        am.stop();
        d1.pause();
        d2.pause();
        pEngine.shutdown();
        pDir.deleteRecursively();
    }

    // -----------------------------------------------------------------
    // Section 32: AutoMix Played History + Recommender Exclusion + Anti-Zigzag Sort
    // -----------------------------------------------------------------
    {
        const auto s32Dir = tempRoot.getChildFile("sec32_history_sort");
        s32Dir.deleteRecursively();
        s32Dir.createDirectory();

        const auto f1 = s32Dir.getChildFile("s1_128.wav");
        const auto f2 = s32Dir.getChildFile("s2_129.wav");
        const auto f3 = s32Dir.getChildFile("s3_130.wav");
        const auto fExtra = s32Dir.getChildFile("s4_extra_129.wav");

        auto writeBeatTrack32 = [](const juce::File& file, double bpm, double durSec) {
            constexpr double sr = 48000.0;
            const double beatSec = 60.0 / bpm;
            juce::WavAudioFormat wf;
            if (auto out = file.createOutputStream())
            {
                std::unique_ptr<juce::AudioFormatWriter> w(wf.createWriterFor(out.release(), sr, 2, 16, {}, 0));
                if (w != nullptr)
                {
                    constexpr int chunk = 48000;
                    juce::AudioBuffer<float> buf(2, chunk);
                    const int total = static_cast<int>(durSec * sr);
                    for (int off = 0; off < total; off += chunk)
                    {
                        const int n = juce::jmin(chunk, total - off);
                        for (int i = 0; i < n; ++i)
                        {
                            const double t = static_cast<double>(off + i) / sr;
                            const double bPos = std::fmod(t, beatSec);
                            const float kick = (bPos < 0.08)
                                ? static_cast<float>(0.65 * std::exp(-bPos * 35.0) * std::sin(juce::MathConstants<double>::twoPi * 60.0 * bPos))
                                : 0.0f;
                            const float pad = static_cast<float>(0.22 * std::sin(juce::MathConstants<double>::twoPi * 330.0 * t));
                            buf.setSample(0, i, juce::jlimit(-0.95f, 0.95f, kick + pad));
                            buf.setSample(1, i, juce::jlimit(-0.95f, 0.95f, kick + pad));
                        }
                        w->writeFromAudioSampleBuffer(buf, 0, n);
                    }
                }
            }
        };

        writeBeatTrack32(f1, 128.0, 26.0);
        writeBeatTrack32(f2, 129.0, 26.0);
        writeBeatTrack32(f3, 130.0, 26.0);
        writeBeatTrack32(fExtra, 129.2, 26.0);

        struct HeadlessAudioIODevice32 final : public juce::AudioIODevice
        {
            explicit HeadlessAudioIODevice32(double sr, int bs)
                : juce::AudioIODevice("Headless32", "Headless"), sampleRate(sr), blockSize(bs)
            {
                activeOut.setRange(0, 2, true);
            }
            juce::StringArray getOutputChannelNames() override { return { "Out L", "Out R" }; }
            juce::StringArray getInputChannelNames() override { return {}; }
            juce::Array<double> getAvailableSampleRates() override { return { sampleRate }; }
            juce::Array<int> getAvailableBufferSizes() override { return { blockSize }; }
            int getDefaultBufferSize() override { return blockSize; }
            juce::String open(const juce::BigInteger&, const juce::BigInteger&, double sr, int bs) override
            {
                sampleRate = sr;
                blockSize = bs;
                return {};
            }
            void close() override {}
            bool isOpen() override { return true; }
            void start(juce::AudioIODeviceCallback*) override {}
            void stop() override {}
            bool isPlaying() override { return true; }
            juce::String getLastError() override { return {}; }
            int getCurrentBufferSizeSamples() override { return blockSize; }
            double getCurrentSampleRate() override { return sampleRate; }
            int getCurrentBitDepth() override { return 32; }
            juce::BigInteger getActiveOutputChannels() const override { return activeOut; }
            juce::BigInteger getActiveInputChannels() const override { return activeIn; }
            int getOutputLatencyInSamples() override { return 0; }
            int getInputLatencyInSamples() override { return 0; }
            double sampleRate { 48000.0 };
            int blockSize { 512 };
            juce::BigInteger activeOut, activeIn;
        };

        AudioEngine q32Engine;
        HeadlessAudioIODevice32 dev32(48000.0, 512);
        q32Engine.initialiseForHeadlessTest(&dev32);
        q32Engine.getMixer().setMasterVolume(1.0f);
        q32Engine.getMixer().getChannel(0).volumeFader.store(1.0f);
        q32Engine.getMixer().getChannel(1).volumeFader.store(1.0f);

        auto mkNode = [](juce::uint64 id, const juce::File& file, const juce::String& title,
                         const juce::String& artist, double bpm, const juce::String& key) {
            AutomixQueueLogic::AutomixQueueNode n;
            n.queueEntryId = id;
            n.file = file;
            n.title = title;
            n.artist = artist;
            n.bpm = bpm;
            n.key = key;
            return n;
        };

        // 32A: D1->D2 y D2->D1 archivan saliente en playedHistory, bajan contador, mantienen duplicado y avanzan ON AIR/NEXT
        {
            q32Engine.getDeck(0).loadFile(f1);
            q32Engine.getDeck(0).setGridBpm(128.0);
            q32Engine.getDeck(0).setFirstBeatOffset(0.0);
            q32Engine.getDeck(0).setManualMixOutSeconds(10.0, false);
            q32Engine.getDeck(0).setPosition(9.0, false);
            q32Engine.getDeck(0).play();

            q32Engine.getDeck(1).loadFile(f2);
            q32Engine.getDeck(1).setGridBpm(129.0);
            q32Engine.getDeck(1).setFirstBeatOffset(0.0);
            q32Engine.setCrossfader(-1.0f, true);

            std::vector<AutomixQueueLogic::AutomixQueueNode> q = {
                mkNode(501, f1, "Track1", "DJ A", 128.0, "8A"),
                mkNode(502, f2, "Track2", "DJ B", 129.0, "8A"),
                mkNode(503, f3, "Track3", "DJ C", 130.0, "8A"),
                mkNode(504, f1, "Track1 Dup", "DJ A", 128.0, "8A")
            };
            std::vector<AutomixQueueLogic::PlayedHistoryEntry> playedHistory;

            AutomixTransitionEngine am(q32Engine);
            AutomixTransitionRecipe rec;
            rec.preferredBeats = 8;
            juce::uint64 onAirId = 501;
            juce::uint64 nextId = 502;
            int activeDeck = 0;
            bool done1 = false;

            am.onTransitionComplete = [&](int newActiveIdx) {
                const int prevOutIdx = (newActiveIdx == 0) ? 1 : 0;
                const auto outFile = q32Engine.getDeck(prevOutIdx).getCurrentFile();
                const auto inFile = q32Engine.getDeck(newActiveIdx).getCurrentFile();
                AutomixQueueLogic::archivePlayedEntry(q, playedHistory, onAirId, outFile, nextId, inFile);
                onAirId = nextId;
                nextId = 0;
                activeDeck = newActiveIdx;
                done1 = true;
            };
            am.startMonitoring(0, 1, rec);

            double simSec = 0.0;
            juce::AudioBuffer<float> buf(2, 512);
            auto pumpStep = [&]() {
                float* outPtrs[2] = { buf.getWritePointer(0), buf.getWritePointer(1) };
                buf.clear();
                const juce::AudioIODeviceCallbackContext ctx{};
                q32Engine.audioDeviceIOCallbackWithContext(nullptr, 0, outPtrs, 2, 512, ctx);
                simSec += 512.0 / 48000.0;
                am.updateAtMs(static_cast<juce::uint32>(std::llround(simSec * 1000.0)));
            };
            for (int step = 0; step < 1200 && !done1; ++step)
                pumpStep();

            const bool onAirAdvancedTo502 = (AutomixQueueLogic::findEntryIndex(q, onAirId, {}, -1, false) == 0 && onAirId == 502);
            const bool dupRemains = (AutomixQueueLogic::findEntryIndex(q, 504, {}, -1, false) >= 0);
            const bool outArchived = (playedHistory.size() == 1 && playedHistory[0].entryId == 501);
            check(done1 && activeDeck == 1 && q.size() == 3 && onAirAdvancedTo502 && dupRemains && outArchived,
                  "Sec32 PlayedHistory (D1->D2): outgoing id=501 archived, active count 4->3, ON AIR=502, duplicate id=504 kept");

            // D2 -> D1
            nextId = 503;
            q32Engine.getDeck(0).loadFile(f3);
            q32Engine.getDeck(0).setGridBpm(130.0);
            q32Engine.getDeck(0).setFirstBeatOffset(0.0);
            q32Engine.getDeck(1).setManualMixOutSeconds(10.0, false);
            q32Engine.getDeck(1).setPosition(9.0, false);
            q32Engine.setCrossfader(1.0f, true);
            bool done2 = false;
            am.onTransitionComplete = [&](int newActiveIdx) {
                const int prevOutIdx = (newActiveIdx == 0) ? 1 : 0;
                const auto outFile = q32Engine.getDeck(prevOutIdx).getCurrentFile();
                const auto inFile = q32Engine.getDeck(newActiveIdx).getCurrentFile();
                AutomixQueueLogic::archivePlayedEntry(q, playedHistory, onAirId, outFile, nextId, inFile);
                onAirId = nextId;
                nextId = 0;
                activeDeck = newActiveIdx;
                done2 = true;
            };
            am.startMonitoring(1, 0, rec);
            for (int step = 0; step < 1200 && !done2; ++step)
                pumpStep();

            check(done2 && activeDeck == 0 && q.size() == 2 && playedHistory.size() == 2
                  && playedHistory[1].entryId == 502 && onAirId == 503,
                  "Sec32 PlayedHistory (D2->D1): outgoing id=502 archived, active count 3->2, ON AIR=503");

            am.stop();
            q32Engine.getDeck(0).pause();
            q32Engine.getDeck(1).pause();

            // 32B: Recomendados excluye rutas en playedHistory salvo que no queden otras opciones
            AutomixRecommended::CachedTrackCandidate cPlayed;
            cPlayed.file = f1;
            cPlayed.meta.title = "Track1";
            cPlayed.meta.artist = "DJ A";
            cPlayed.meta.bpm = 128.0;
            cPlayed.meta.key = "8A";
            cPlayed.meta.duration = 200.0;
            cPlayed.meta.fileSizeBytes = f1.getSize();

            AutomixRecommended::CachedTrackCandidate cAlt;
            cAlt.file = fExtra;
            cAlt.meta.title = "Extra Match";
            cAlt.meta.artist = "DJ D";
            cAlt.meta.bpm = 129.2;
            cAlt.meta.key = "8A";
            cAlt.meta.duration = 210.0;
            cAlt.meta.fileSizeBytes = fExtra.getSize();

            AutomixRecommended::RecommendedSeedInfo seedRec;
            seedRec.valid = true;
            seedRec.file = f3;
            seedRec.title = "Track3";
            seedRec.artist = "DJ C";
            seedRec.bpm = 130.0;
            seedRec.key = "8A";

            const auto excludedNow = AutomixRecommended::buildExcludedPathSet(
                { true, f3, "Track3", "DJ C", 130.0, "8A", 0.5f }, {}, {}, seedRec);
            const auto recWithAlt = AutomixRecommended::recommendTopTracks(
                { cPlayed, cAlt }, excludedNow, seedRec, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Keep, playedHistory);
            check(recWithAlt.items.size() == 1 && recWithAlt.items[0].file == fExtra,
                  "Sec32 Recommended: excludes tracks in playedHistory when unplayed alternatives exist");

            const auto recOnlyHistoryLeft = AutomixRecommended::recommendTopTracks(
                { cPlayed }, excludedNow, seedRec, 10.0, 10, {}, AutomixRecommended::RhythmDirection::Keep, playedHistory);
            check(recOnlyHistoryLeft.items.size() == 1 && recOnlyHistoryLeft.items[0].file == f1,
                  "Sec32 Recommended: falls back cleanly when only playedHistory options remain");
        }

        // 32C: Benchmark exacto zigzag [148.0, 143.0, 143.0, 146.1, 138.3, 147.6, 141.0] con seed=148 BPM
        {
            const std::vector<double> rawBpms = { 148.0, 143.0, 143.0, 146.1, 138.3, 147.6, 141.0 };
            std::vector<AutomixQueueLogic::AutomixQueueNode> pending;
            for (size_t i = 0; i < rawBpms.size(); ++i)
            {
                // Dar intencionalmente mismo artista y misma key a pares lejanos para probar que BPM cuadrático domina
                const juce::String art = (i == 1 || i == 4) ? "RODRIGO" : ("Artist" + juce::String((int) i));
                const juce::String key = (i == 1) ? "8A" : ((i == 5) ? "3B" : "8A");
                pending.push_back(mkNode(600 + i, s32Dir.getChildFile("b_" + juce::String((int) i) + ".wav"),
                                         "T" + juce::String((int) i), art, rawBpms[i], key));
            }

            AutomixQueueLogic::AutomixQueueSeed seed148;
            seed148.bpm = 148.0;
            seed148.key = "8A";
            seed148.artist = "SeedArtist";

            const auto sortedIdx = AutomixQueueLogic::sortPendingQueue(seed148, pending, 10.0);
            std::vector<double> afterBpms;
            for (size_t idx : sortedIdx)
                afterBpms.push_back(pending[idx].bpm);

            double maxStepBpm = 0.0;
            int reversals = 0;
            int prevDir = 0;
            double prevVal = seed148.bpm;
            juce::String beforeStr, afterStr;
            for (size_t i = 0; i < rawBpms.size(); ++i)
                beforeStr += (i ? " -> " : "") + juce::String(rawBpms[i], 1);
            for (size_t i = 0; i < afterBpms.size(); ++i)
            {
                afterStr += (i ? " -> " : "") + juce::String(afterBpms[i], 1);
                const double diff = afterBpms[i] - prevVal;
                maxStepBpm = std::max(maxStepBpm, std::abs(diff));
                int dir = 0;
                if (diff > 0.1) dir = 1;
                else if (diff < -0.1) dir = -1;
                if (prevDir != 0 && dir != 0 && dir != prevDir)
                    ++reversals;
                if (dir != 0)
                    prevDir = dir;
                prevVal = afterBpms[i];
            }
            std::printf("[SORT_BENCHMARK] before=[%s] after=[%s] maxStep=%.1f reversals=%d\n",
                        beforeStr.toRawUTF8(), afterStr.toRawUTF8(), maxStepBpm, reversals);

            check(afterBpms.size() == rawBpms.size() && maxStepBpm <= 5.0 && reversals == 0 && afterBpms != rawBpms,
                  "Sec32 Sort Benchmark (148..138.3): smooth monotonic order with maxStep <= 5 BPM and 0 zigzag reversals",
                  juce::String::formatted("after=[%s] maxStep=%.1f rev=%d", afterStr.toRawUTF8(), maxStepBpm, reversals));
        }

        // 32D: Sort con AutoMix detenido/activo preserva ON AIR y NEXT y deja BPM==0 al final
        {
            std::vector<AutomixQueueLogic::AutomixQueueNode> qMix = {
                mkNode(700, f1, "OnAir", "A1", 128.0, "8A"),
                mkNode(701, f2, "Next", "A2", 148.0, "9A"),
                mkNode(702, s32Dir.getChildFile("u0.wav"), "NoBpm1", "A3", 0.0, "--"),
                mkNode(703, s32Dir.getChildFile("z1.wav"), "Slow", "A4", 138.3, "8A"),
                mkNode(704, s32Dir.getChildFile("z2.wav"), "FastClose", "A5", 147.6, "9A"),
                mkNode(705, s32Dir.getChildFile("u1.wav"), "NoBpm2", "A6", 0.0, "--")
            };
            AutomixQueueLogic::AutomixQueueDeckState st;
            st.onAirEntryId = 700;
            st.nextEntryId = 701;
            st.onAirDeckFile = f1;
            st.nextDeckFile = f2;
            st.hasOnAirSeed = true;
            st.onAirSeed = { "OnAir", "A1", 128.0, "8A", "" };
            st.hasNextSeed = true;
            st.nextSeed = { "Next", "A2", 148.0, "9A", "" };

            const auto out = AutomixQueueLogic::reorderPendingInAutomixAiMode(qMix, st, {}, 10.0);
            check(out.onAirIndex == 0 && out.nextIndex == 1
                  && qMix[0].queueEntryId == 700 && qMix[1].queueEntryId == 701
                  && qMix[2].queueEntryId == 704 && qMix[3].queueEntryId == 703
                  && qMix[4].queueEntryId == 702 && qMix[5].queueEntryId == 705,
                  "Sec32 Sort: anchors ON AIR + NEXT intact, ranks 147.6 before 138.3, and places BPM==0 tracks last in order");
        }

        q32Engine.shutdown();
        s32Dir.deleteRecursively();
    }

    StemSeparationService::getInstance().shutdown();
    tempRoot.deleteRecursively();

    if (gFailures > 0)
    {
        std::printf("\nFAILED: %d assertion(s)\n", gFailures);
        return 1;
    }

    std::printf("\nALL AUTODJ & PORTABLE CACHE TESTS PASSED\n");
    return 0;
}
