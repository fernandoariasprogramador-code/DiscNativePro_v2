#include "DeckPlayer.h"
#include "BeatDetector.h"
#include "KeyDetector.h"
#include "SectionAnalyzer.h"
#include "TrackStructureAnalyzer.h"
#include "StretchAdapter.h"
#if !defined(DISCNATIVEPRO_HEADLESS_TEST)
#include "AudioEngine.h"
#endif
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include "../services/StemSeparationService.h"
#include <juce_events/juce_events.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace
{
// P5: pool dedicado de 1 hilo. El análisis (decodificación + onsets + key)
// nunca corre en el hilo de mensajes ni compite con el streaming de disco
// (TimeSliceThread) ni con el callback de audio.
juce::ThreadPool& analysisPool()
{
    static juce::ThreadPool pool(1);
    return pool;
}

// Normaliza una banda a su máximo: los temas con master bajo muestran picos
// igual que los altos (beneficia al overview y al vertical).
void normaliseBand(std::vector<float>& band)
{
    float maxV = 1e-6f;
    for (const float v : band)
        maxV = juce::jmax(maxV, v);
    for (float& v : band)
        v /= maxV;
}

// F6: estado inicial de Magic Cues (settings.json, "magicCuesDefault", ON por
// defecto). Sin clave o JSON inválido → true.
bool readMagicCuesDefaultSetting()
{
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
    return true;
#else
    auto file = AudioEngine::getSettingsFile();
    if (!file.existsAsFile())
        return true;

    auto json = juce::JSON::parse(file);
    if (!json.isObject() || !json.hasProperty("magicCuesDefault"))
        return true;

    return json["magicCuesDefault"];
#endif
}

void readMixWindowPctSetting(int& minPct, int& maxPct)
{
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
    minPct = 45;
    maxPct = 65;
#else
    AudioEngine::getMixWindowPctSetting(minPct, maxPct);
#endif
}

// F2: etiqueta de clave con el mismo criterio que usa analyze() en el deck.
juce::String keyLabel(const KeyAnalysisResult& key)
{
    return (key.formattedKey.isNotEmpty() && key.formattedKey != "--") ? key.formattedKey : key.camelot;
}

// F2: índice del tramo que más tiempo cubre. Es la referencia contra la que se
// decide si el tramo actual es una modulación.
int dominantKeySectionIndex(const std::vector<KeySectionResult>& sections)
{
    int best = -1;
    double bestSpan = -1.0;
    for (size_t i = 0; i < sections.size(); ++i)
    {
        const double span = sections[i].endSec - sections[i].startSec;
        if (span > bestSpan)
        {
            bestSpan = span;
            best = static_cast<int>(i);
        }
    }
    return best;
}

// F3: convierte sumas de energía por bucket en la envolvente 0..1: RMS,
// normalización por el percentil 95 (un grito aislado no aplana el resto de
// la pista) y suavizado de un polo para que la línea no vibre a 60 Hz.
std::vector<float> finaliseVocalActivity(const std::vector<double>& sums,
                                         const std::vector<juce::int64>& counts)
{
    const int points = (int)sums.size();
    std::vector<float> out((size_t)points, 0.0f);
    std::vector<float> sorted;
    sorted.reserve((size_t)points);
    for (int i = 0; i < points; ++i)
    {
        const auto n = counts[(size_t)i];
        if (n <= 0)
            continue;
        const float rms = (float)std::sqrt(sums[(size_t)i] / (double)n);
        out[(size_t)i] = rms;
        if (rms > 0.0f)
            sorted.push_back(rms);
    }
    if (sorted.empty())
        return {};
    std::sort(sorted.begin(), sorted.end());
    const float ref = juce::jmax(1e-5f, sorted[(size_t)(0.95 * (double)(sorted.size() - 1))]);
    const float scale = 1.0f / ref;
    float prev = 0.0f;
    for (float& v : out)
    {
        v = juce::jlimit(0.0f, 1.0f, v * scale);
        prev = 0.6f * prev + 0.4f * v;
        v = prev;
    }
    return out;
}

// F3: envolvente a partir del stem de voz completo en RAM (int16_t en Etapa B1).
// Se recorre por bucket (rangos contiguos, cache-friendly) para no hacer división por muestra.
std::vector<float> vocalActivityFromStem(const disc::stems::Int16StereoStem& stem)
{
    const int n = stem.numSamples;
    if (n <= 0 || stem.ch[0].size() < (size_t)n)
        return {};
    const int points = DeckPlayer::vocalActivityPoints;
    std::vector<double> sums((size_t)points, 0.0);
    std::vector<juce::int64> counts((size_t)points, 0);
    constexpr double kInv32768 = 1.0 / 32768.0;
    for (int b = 0; b < points; ++b)
    {
        const juce::int64 start = (juce::int64)b * n / points;
        const juce::int64 end = (juce::int64)(b + 1) * n / points;
        double sum = 0.0;
        juce::int64 count = 0;
        for (int c = 0; c < 2; ++c)
        {
            const int16_t* data = stem.ch[(size_t)c].data();
            for (juce::int64 i = start; i < end; ++i)
            {
                const double v = (double)data[i] * kInv32768;
                sum += v * v;
                ++count;
            }
        }
        sums[(size_t)b] = sum;
        counts[(size_t)b] = count;
    }
    return finaliseVocalActivity(sums, counts);
}
} // namespace

std::atomic<int> DeckPlayer::nextStemDeckBit { 0 };

DeckPlayer::DeckPlayer(juce::AudioFormatManager& fm, juce::TimeSliceThread& thread)
    : formatManager(fm), diskThread(thread),
      stretcher(std::make_unique<StretchAdapter>()),
      analysis(std::make_shared<AnalysisShared>()),
      stemLiveDeckBit(nextStemDeckBit.fetch_add(1) & 1)
{
    for (size_t i = 0; i < hotCues.size(); ++i)
    {
        hotCues[i].store(0.0);
        hotCuesActive[i].store(false);
    }
    for (auto& g : stemGain)
        g.store(1.0f);
    for (auto& g : stemEqGain)
        g.store(1.0f);
    vocalStemBalance.store(0.0f);
    automixVocalGain.store(1.0f);
    scratchRing.setSize(2, scratchRingSize);
    scratchRing.clear();
    scratchTail.setSize(2, scratchTailSize);
    scratchTail.clear();
    playbackPosSamples.store(0);
    seekPending.store(false);
    seekTargetSec.store(0.0);
    firstBeatOffsetSeconds.store(0.0);
}
DeckPlayer::~DeckPlayer()
{
    if (analysis != nullptr)
        analysis->alive.store(false);

    cancelAndReleaseStems();
    releaseResources();
}

bool DeckPlayer::loadFile(const juce::File& audioFile)
{
    if (!audioFile.existsAsFile())
        return false;

    auto* reader = formatManager.createReaderFor(audioFile);
    if (reader == nullptr)
        return false;

    // Abortar y liberar stems de la pista anterior fuera del lock RT.
    cancelAndReleaseStems();

    // P5: segundo reader, exclusivo del worker de análisis. Los
    // AudioFormatReader no son seguros para lecturas concurrentes con la
    // reproducción, así que ambos caminos nunca comparten handle.
    std::shared_ptr<juce::AudioFormatReader> analysisReader(formatManager.createReaderFor(audioFile));

    // Toda carga invalida el trabajo anterior: sus resultados se descartan.
    const int generation = analysis->generation.fetch_add(1) + 1;

    {
        const juce::ScopedLock sl(lock);

        // Stop and clear previous pipeline
        playing.store(false);
        loaded.store(false);

        resamplingSource.reset();
        bufferingSource.reset();
        readerSource.reset();

        currentFile = audioFile;
        currentFilePathHash.store(static_cast<uint64_t>(audioFile.getFullPathName().hashCode64()),
                                    std::memory_order_relaxed);

        // Metadata extraction
        trackTitle = reader->metadataValues.getValue("title", audioFile.getFileNameWithoutExtension());
        trackArtist = reader->metadataValues.getValue("artist", "Artista Local");
        trackKey = "--";
        trackCamelot = "--";

        double duration = (double)reader->lengthInSamples / reader->sampleRate;
        trackDurationSeconds.store(duration);
        cuePositionSeconds.store(0.0);
        origFileSampleRate = reader->sampleRate > 0.0 ? (double)reader->sampleRate : 44100.0;
        updateRateFactor();

        // P3 sobre P5: la pista nueva no hereda seek pendiente, fase ni
        // posicion de la anterior (el analisis llega despues y repone el offset).
        seekPending.store(false);
        seekTargetSec.store(0.0);
        playbackPosSamples.store(0);
        firstBeatOffsetSeconds.store(0.0);

        // P16: el grid corregido de la pista anterior no se hereda (si la
        // pista tenía corrección persistida, el llamante la reaplica después).
        gridBpmOverride.store(0.0);
        gridOffsetOverride.store(-1.0);
        detectedBpm.store(0.0);
        detectedOffsetSeconds.store(0.0);

        // Fase rápida: sin analizadores ni waveform. BPM/peaks quedan vacíos
        // hasta que el worker publique (la UI muestra "--" y el waveform se
        // rellena en cuanto llega el overview rápido).
        originalBpm.store(0.0);
        currentBpm.store(0.0);
        peaksLow.clear();
        peaksMid.clear();
        peaksHigh.clear();
        peaksTotal.clear();
        sectionsReady.store(false);
        sections.clear();
        sectionsBpm = 0.0;
        ++sectionRevision;
        analysis->sectionGeneration.fetch_add(1);
        structureReady.store(false);
        trackStructure = TrackStructureResult{};
        structureRevision.fetch_add(1);

        // F2: los tramos de tonalidad tampoco se heredan de la pista anterior.
        keySectionsReady.store(false);
        keySections.clear();
        dominantKeySection = -1;
        ++keySectionRevision;
        analysis->keySectionGeneration.fetch_add(1);

        // F3: la envolvente de voz tampoco se hereda (se repone desde la
        // caché si ya estaba calculada para esta pista).
        vocalActivity.clear();
        vocalActivityReady.store(false);

        // F6: Magic Cues no se heredan de la pista anterior; el switch vuelve
        // al default global y el preset se repone desde caché o al analizar.
        magicOn.store(readMagicCuesDefaultSetting());
        autoCuesReady.store(false);
        for (auto& cue : autoCues)
            cue.store(0.0);
        // F7: la cola y el relevo pertenecen a la pista anterior.
        clearPendingActions();

        // Reset hot cues
        for (size_t i = 0; i < hotCues.size(); ++i)
        {
            hotCues[i].store(0.0);
            hotCuesActive[i].store(false);
        }
        // P27: reaplicar hotcues persistidos por pista (0 = vacío).
        CachedTrackMetadata meta;
        bool haveCachedMeta = PortableCacheManager::getInstance().getTrack(audioFile, meta);
        if (!haveCachedMeta)
            haveCachedMeta = LibraryCacheManager::getInstance().getTrack(audioFile, meta);
        if (haveCachedMeta)
        {
            if (meta.beatDetectorVersion == BeatDetector::version
                && meta.bpm >= 40.0 && meta.firstBeatOffset >= 0.0)
            {
                detectedBpm.store(meta.bpm);
                detectedOffsetSeconds.store(meta.firstBeatOffset);
                originalBpm.store(meta.bpm);
                currentBpm.store(meta.bpm * (1.0 + (double)pitchPercent.load() / 100.0));
                firstBeatOffsetSeconds.store(meta.firstBeatOffset);
            }
            if (meta.gridBpm > 0.0)
            {
                gridBpmOverride.store(meta.gridBpm);
                originalBpm.store(meta.gridBpm);
                currentBpm.store(meta.gridBpm * (1.0 + (double)pitchPercent.load() / 100.0));
            }
            if (meta.gridFirstBeatOffset >= 0.0)
            {
                gridOffsetOverride.store(meta.gridFirstBeatOffset);
                firstBeatOffsetSeconds.store(meta.gridFirstBeatOffset);
            }
            if (meta.sectionsVersion == SectionAnalyzer::version && validTrackSections(meta.sections, duration))
            {
                sections = meta.sections;
                sectionsBpm = meta.sectionsBpm;
                sectionsReady.store(true);
            }
            if (meta.keySectionsVersion == KeyDetector::keySectionsVersion
                && validKeySections(meta.keySections, duration))
            {
                keySections = meta.keySections;
                dominantKeySection = dominantKeySectionIndex(keySections);
                keySectionsReady.store(true);
            }
            // F3: envolvente de voz ya calculada para esta pista.
            if (meta.vocalActivityVersion == vocalActivityVersion
                && meta.vocalActivity.size() == (size_t)vocalActivityPoints)
            {
                vocalActivity = meta.vocalActivity;
                vocalActivityReady.store(true);
            }
            for (size_t i = 0; i < hotCues.size(); ++i)
            {
                if (meta.hotCues[i] > 0.0 && meta.hotCues[i] < duration)
                {
                    hotCues[i].store(meta.hotCues[i]);
                    hotCuesActive[i].store(true);
                }
            }
            // F6: preset Magic y switch guardados para esta pista.
            if (meta.autoCuesVersion == autoCuesVersion)
            {
                bool any = false;
                for (size_t i = 0; i < autoCues.size(); ++i)
                {
                    const double c = meta.autoCues[i];
                    const bool valid = c > 0.0 && c < duration;
                    autoCues[i].store(valid ? c : 0.0);
                    any = any || valid;
                }
                autoCuesReady.store(any);
            }
            magicOn.store(meta.magicOn);

            if (meta.analysisVersion == TrackStructureAnalyzer::version)
            {
                TrackStructureResult restored;
                restored.analysisVersion = meta.analysisVersion;
                restored.introType = meta.introType;
                restored.mixInSeconds = meta.mixInSeconds;
                restored.mixOutSeconds = meta.mixOutSeconds;
                restored.mixOutMidSeconds = meta.mixOutMidSeconds > 0.0 ? meta.mixOutMidSeconds : meta.mixOutSeconds;
                restored.mixOutFullSeconds = meta.mixOutFullSeconds > 0.0 ? meta.mixOutFullSeconds : meta.mixOutSeconds;
                restored.bestBassLoopSeconds = meta.bestBassLoopSeconds;
                restored.mixOutManualOverride = meta.mixOutManualOverride;
                restored.manualMixOutSeconds = meta.manualMixOutSeconds;
                if (restored.mixOutManualOverride && restored.manualMixOutSeconds > 0.0)
                    restored.mixOutSeconds = restored.manualMixOutSeconds;
                restored.vocalInMixWindow = meta.vocalInMixWindow;
                restored.noMixZones = meta.noMixZones;
                restored.energyProfile = meta.energyProfile;
                restored.valid = true;
                if (isValidTrackStructure(restored, duration))
                {
                    if (!restored.mixOutManualOverride)
                    {
                        int minPct = 45, maxPct = 65;
                        readMixWindowPctSetting(minPct, maxPct);
                        const double bpmVal = originalBpm.load() >= 40.0 ? originalBpm.load() : meta.bpm;
                        const double offVal = firstBeatOffsetSeconds.load();
                        const double winOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(
                            restored, duration, bpmVal, offVal, minPct, maxPct);
                        if (winOut > 0.0)
                            restored.mixOutSeconds = winOut;
                    }
                    trackStructure = std::move(restored);
                    structureReady.store(true);
                    structureRevision.fetch_add(1);
                }
            }
        }
        // F6: con secciones ya restauradas de caché el preset se calcula aquí
        // mismo (sin esperar al análisis asíncrono).
        if (sectionsReady.load() && !autoCuesReady.load())
            recomputeAutoCues();
        loopActive.store(false);
        // La region de loop pertenece a la pista: se limpia al cargar otra,
        // si no la onda podria mostrar el loop de la pista anterior (P40).
        loopStartSeconds.store(0.0);
        loopLengthSeconds.store(0.0);

        // Build the streaming audio pipeline
        // 1. AudioFormatReaderSource takes ownership of reader
        numSrcChannels = (int)reader->numChannels;
        readerSource = std::make_unique<juce::AudioFormatReaderSource>(reader, true);

        // 2. BufferingAudioSource reads ahead in background thread (approx 4 seconds of buffer)
        // Memory footprint is tiny (~1-2MB) even for 2-hour long sets!
        constexpr int bufferSize = 32768 * 4;
        // ponytail: prefill desactivado (6.º argumento). El prefills por defecto
        // duerme ~10 ms en prepareToPlay (2 tandas de 5 ms) y eso es justo el
        // bloqueo que P5 elimina. El hilo de disco llena el buffer en paralelo
        // en cuanto el deck suena; el peor caso es un bloque de silencio si se
        // pulsa PLAY en el mismo milisegundo de la carga.
        bufferingSource = std::make_unique<juce::BufferingAudioSource>(readerSource.get(), diskThread, false, bufferSize, 2, false);

        // 3. ResamplingAudioSource allows smooth pitch / tempo changes (+/- 8%, etc.)
        resamplingSource = std::make_unique<juce::ResamplingAudioSource>(bufferingSource.get(), false, 2);

        if (currentSampleRate > 0.0)
        {
            int blockSize = expectedSamplesPerBlock > 0 ? expectedSamplesPerBlock : 512;
            bufferingSource->prepareToPlay(blockSize, currentSampleRate);
            resamplingSource->prepareToPlay(blockSize, currentSampleRate);
            stretcher->prepare(currentSampleRate);
        }

        stretcher->reset();
        // B1: bajo lock y con los sources recién creados, aquí el ratio se
        // aplica directamente en vez de encolar el aviso.
        applyPlaybackSpeed();

        stemsActive.store(false);
        stemsInRam.store(false);
        stemsFullDone.store(false);
        stemsFailed.store(false, std::memory_order_release);
        {
            std::lock_guard<std::mutex> elk(stemErrorMutex);
            stemLastError.clear();
        }
        stemsModelOk.store(false);
        stemCursorCovered.store(false);
        stemTotalSamples44.store(0);
        stemTotalSplits.store(0);
        stemSplitsDoneCount.store(0);
        stemRequestedFlag.store(false, std::memory_order_relaxed);
        diagPlaybackSample.store(0, std::memory_order_relaxed);
        diagStemSample44.store(0.0, std::memory_order_relaxed);
        diagSplitIdx.store(-1, std::memory_order_relaxed);
        diagSplitIsDone.store(false, std::memory_order_relaxed);
        diagStemsMixValue.store(0.0f, std::memory_order_relaxed);
        diagBypassReason.store(static_cast<uint8_t>(StemBypassReason::NotRequested), std::memory_order_relaxed);
        diagRmsOriginal.store(0.0f, std::memory_order_relaxed);
        diagRmsDeckOut.store(0.0f, std::memory_order_relaxed);
        lastStemStartSec = -1.0;
        drumCrossover.reset();
        automixVocalGain.store(1.0f, std::memory_order_relaxed);
        automixVocalSmoother.setCurrentAndTargetValue(1.0f);
        stemsMixSmoother.setCurrentAndTargetValue(0.0f);

        loaded.store(true);
    }

    const double durSec = trackDurationSeconds.load();
    stemsModelOk.store(durSec > 0.0 && durSec <= (double) kMaxStemTrackSeconds
                       && StemSeparationService::isModelAvailable());

    // Fase de análisis: worker propio, resultados publicados en el hilo de mensajes.
    startAnalysis(std::move(analysisReader), generation);

    // Auto-separación progresiva desde t=0 (opt-in si el canal ya tiene activo Stems o VOCALS).
    if ((stemLiveDeckBit == 0 || stemLiveDeckBit == 1)
        && stemsModelOk.load()
        && (eqStemUiActive.load(std::memory_order_relaxed)
            || filterVocalUiActive.load(std::memory_order_relaxed)))
    {
        requestStemsSeparation("auto_on_load", true);
    }

    return true;
}

void DeckPlayer::unloadFile()
{
    if (analysis != nullptr)
        analysis->generation.fetch_add(1);

    cancelAndReleaseStems();

    {
        const juce::ScopedLock sl(lock);
        playing.store(false);
        loaded.store(false);
        resamplingSource.reset();
        bufferingSource.reset();
        readerSource.reset();
        currentFile = juce::File();
        currentFilePathHash.store(0, std::memory_order_relaxed);
        trackDurationSeconds.store(0.0);
        playbackPosSamples.store(0);
        stemsModelOk.store(false);
        automixVocalGain.store(1.0f, std::memory_order_relaxed);
        automixVocalSmoother.setCurrentAndTargetValue(1.0f);
    }
}

void DeckPlayer::startAnalysis(std::shared_ptr<juce::AudioFormatReader> analysisReader, int generation)
{
    if (analysisReader == nullptr || analysis == nullptr)
        return;

    auto shared = analysis;
    analysisPool().addJob([this, shared, reader = std::move(analysisReader), generation]()
    {
        auto isCurrent = [&shared, generation]()
        {
            return shared->alive.load() && shared->generation.load() == generation;
        };

        // 1) Overview rápido (~2000 puntos, ventanas cortas repartidas): la
        //    bandeja pinta un waveform real en milisegundos.
        {
            std::vector<float> low, mid, high, total;
            computeQuickOverview(reader.get(), 2000, low, mid, high, total);
            if (!isCurrent())
                return;
            publishIfCurrent(shared, generation, [this, low, mid, high, total]() mutable
            {
                peaksLow = std::move(low);
                peaksMid = std::move(mid);
                peaksHigh = std::move(high);
                peaksTotal = std::move(total);
            });
        }

        // 2) Overview completo de alta definición (~150 pts/s, acotado [8000, 90000]).
        {
            const double sr = (reader->sampleRate > 100.0) ? reader->sampleRate : 44100.0;
            const double durSec = (reader->lengthInSamples > 0)
                ? static_cast<double>(reader->lengthInSamples) / sr
                : 0.0;
            const size_t fullPoints = static_cast<size_t>(
                juce::jlimit(8000, 90000, static_cast<int>(std::round(durSec * 150.0))));

            std::vector<float> low, mid, high, total;
            computeFullOverview(reader.get(), fullPoints, low, mid, high, total);
            if (!isCurrent())
                return;
            publishIfCurrent(shared, generation, [this, low, mid, high, total]() mutable
            {
                peaksLow = std::move(low);
                peaksMid = std::move(mid);
                peaksHigh = std::move(high);
                peaksTotal = std::move(total);
            });
        }

        // 3) BPM + offset del primer beat (solo atomos: el label se refresca en
        //    el timer de la UI y el controlador de fase lee el offset).
        const bool alreadyV2 = (detectedBpm.load() >= 40.0 && detectedOffsetSeconds.load() >= 0.0);
        if (!alreadyV2)
        {
            const auto beatRes = BeatDetector::analyze(reader.get());
            if (!isCurrent())
                return;
            if (beatRes.bpm > 0.0 && currentFile.existsAsFile())
            {
                const double durSec = (reader->lengthInSamples > 0 && reader->sampleRate > 0.0)
                                          ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
                                          : 0.0;
                LibraryCacheManager::getInstance().updateBeatAnalysis(
                    currentFile, beatRes.bpm, beatRes.offset, BeatDetector::version, durSec);
                PortableCacheManager::getInstance().updateBeatAnalysis(
                    currentFile, beatRes.bpm, beatRes.offset, BeatDetector::version, durSec);
            }
            publishIfCurrent(shared, generation, [this, bpm = beatRes.bpm, offset = beatRes.offset]()
            {
                detectedBpm.store(bpm);
                detectedOffsetSeconds.store(offset);
                // P16: si hay grid corregido a mano, el análisis no lo pisa.
                const double gBpm = gridBpmOverride.load();
                if (gBpm > 0.0)
                {
                    originalBpm.store(gBpm);
                    currentBpm.store(gBpm * (1.0 + (double)pitchPercent.load() / 100.0));
                }
                else
                {
                    originalBpm.store(bpm);
                    currentBpm.store(bpm * (1.0 + (double)pitchPercent.load() / 100.0));
                }
                const double gOff = gridOffsetOverride.load();
                firstBeatOffsetSeconds.store(gOff >= 0.0 ? gOff : offset);
            });
        }

        // 4) Tonalidad (Camelot + musical).
        const auto keyRes = KeyDetector::analyze(reader.get());
        if (!isCurrent())
            return;
        publishIfCurrent(shared, generation,
                         [this,
                          key = (keyRes.formattedKey.isNotEmpty() && keyRes.formattedKey != "--")
                                    ? keyRes.formattedKey
                                    : keyRes.camelot,
                          camelot = keyRes.camelot, reader]()
        {
            {
                const juce::ScopedLock sl(lock);
                trackKey = key;
                trackCamelot = camelot;
            }
            startSectionAnalysis(reader);
            startKeySectionAnalysis();
        });
    });
}

double DeckPlayer::getActiveMixOutSeconds() const
{
    if (!structureReady.load())
        return 0.0;
    if (trackStructure.mixOutManualOverride && trackStructure.manualMixOutSeconds > 0.0)
        return trackStructure.manualMixOutSeconds;
    return trackStructure.mixOutSeconds;
}

void DeckPlayer::setManualMixOutSeconds(double rawSeconds, bool quantizeToGrid)
{
    if (!loaded.load())
        return;
    const double dur = getLengthInSeconds();
    if (dur <= 0.5)
        return;

    const double q = quantizeToGrid
        ? TrackStructureAnalyzer::quantizeTimeToBeatgrid(rawSeconds, dur, getOriginalBpm(), getFirstBeatOffset())
        : juce::jlimit(std::min(0.5, dur * 0.25), std::max(0.5, dur - 0.5), rawSeconds);

    if (!structureReady.load())
    {
        trackStructure.analysisVersion = TrackStructureAnalyzer::version;
        trackStructure.valid = true;
        structureReady.store(true);
    }
    trackStructure.mixOutManualOverride = true;
    trackStructure.manualMixOutSeconds = q;
    trackStructure.mixOutSeconds = q;
    structureRevision.fetch_add(1);

    if (currentFile.existsAsFile())
    {
        LibraryCacheManager::getInstance().updateManualMixOut(currentFile, true, q, dur);
        PortableCacheManager::getInstance().updateManualMixOut(currentFile, true, q, dur);
    }
}

void DeckPlayer::resetManualMixOutToAuto(int minPct, int maxPct)
{
    if (!loaded.load())
        return;
    const double dur = getLengthInSeconds();
    if (dur <= 0.5)
        return;

    trackStructure.mixOutManualOverride = false;
    trackStructure.manualMixOutSeconds = 0.0;

    const double autoOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(
        trackStructure, dur, getOriginalBpm(), getFirstBeatOffset(), minPct, maxPct);
    if (autoOut > 0.0)
        trackStructure.mixOutSeconds = autoOut;
    else if (trackStructure.mixOutMidSeconds > 0.0)
        trackStructure.mixOutSeconds = trackStructure.mixOutMidSeconds;

    structureRevision.fetch_add(1);

    if (currentFile.existsAsFile())
    {
        LibraryCacheManager::getInstance().updateManualMixOut(currentFile, false, 0.0, dur);
        PortableCacheManager::getInstance().updateManualMixOut(currentFile, false, 0.0, dur);
    }
}

void DeckPlayer::updateMixOutWindowHot(int minPct, int maxPct)
{
    if (!loaded.load() || !structureReady.load() || trackStructure.mixOutManualOverride)
        return;
    const double dur = getLengthInSeconds();
    if (dur <= 0.5)
        return;

    const double winOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(
        trackStructure, dur, getOriginalBpm(), getFirstBeatOffset(), minPct, maxPct);
    if (winOut > 0.0)
    {
        trackStructure.mixOutSeconds = winOut;
        trackStructure.mixOutMidSeconds = winOut;
        structureRevision.fetch_add(1);
    }
}

const TrackSection* DeckPlayer::getCurrentSection() const
{
    const int index = sectionIndexAt(getPosition());
    return index >= 0 ? &sections[static_cast<size_t>(index)] : nullptr;
}

const TrackSection* DeckPlayer::getNextSection() const
{
    const int index = sectionIndexAt(getPosition());
    return index >= 0 && static_cast<size_t>(index + 1) < sections.size()
        ? &sections[static_cast<size_t>(index + 1)] : nullptr;
}

int DeckPlayer::getSectionBarsRemaining(double seconds) const
{
    const int index = sectionIndexAt(seconds);
    if (index < 0) return 0;
    const double bpm = getOriginalBpm();
    return sectionBarsRemaining(sections[static_cast<size_t>(index)], seconds, bpm > 0.0 ? bpm : sectionsBpm);
}

void DeckPlayer::startSectionAnalysis(std::shared_ptr<juce::AudioFormatReader> reader)
{
    if (!isLoaded() || getOriginalBpm() <= 0.0) return;
    auto shared = analysis;
    const int generation = shared->generation.load();
    const int sectionGeneration = shared->sectionGeneration.fetch_add(1) + 1;
    const double bpm = getOriginalBpm(), offset = getFirstBeatOffset();
    const auto file = currentFile;
    sectionsReady.store(false);
    sections.clear();
    ++sectionRevision;

    CachedTrackMetadata meta;
    bool haveMeta = PortableCacheManager::getInstance().getTrack(file, meta);
    if (!haveMeta)
        haveMeta = LibraryCacheManager::getInstance().getTrack(file, meta);
    const bool needSections = !(haveMeta
        && meta.sectionsVersion == SectionAnalyzer::version
        && std::abs(meta.sectionsBpm - bpm) < 1e-6 && std::abs(meta.sectionsOffset - offset) < 1e-6
        && validTrackSections(meta.sections, getLengthInSeconds()));

    if (!needSections)
    {
        sections = std::move(meta.sections);
        sectionsBpm = bpm;
        sectionsReady.store(true);
        recomputeAutoCues();
    }

    bool needStructure = true;
    if (haveMeta && meta.analysisVersion == TrackStructureAnalyzer::version)
    {
        TrackStructureResult restored;
        restored.analysisVersion = meta.analysisVersion;
        restored.introType = meta.introType;
        restored.mixInSeconds = meta.mixInSeconds;
        restored.mixOutSeconds = meta.mixOutSeconds;
        restored.mixOutMidSeconds = meta.mixOutMidSeconds > 0.0 ? meta.mixOutMidSeconds : meta.mixOutSeconds;
        restored.mixOutFullSeconds = meta.mixOutFullSeconds > 0.0 ? meta.mixOutFullSeconds : meta.mixOutSeconds;
        restored.bestBassLoopSeconds = meta.bestBassLoopSeconds;
        restored.mixOutManualOverride = meta.mixOutManualOverride;
        restored.manualMixOutSeconds = meta.manualMixOutSeconds;
        if (restored.mixOutManualOverride && restored.manualMixOutSeconds > 0.0)
            restored.mixOutSeconds = restored.manualMixOutSeconds;
        restored.vocalInMixWindow = meta.vocalInMixWindow;
        restored.noMixZones = meta.noMixZones;
        restored.energyProfile = meta.energyProfile;
        restored.valid = true;
        if (isValidTrackStructure(restored, getLengthInSeconds()))
        {
            if (!restored.mixOutManualOverride)
            {
                int minPct = 45, maxPct = 65;
                readMixWindowPctSetting(minPct, maxPct);
                const double winOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(
                    restored, getLengthInSeconds(), bpm, offset, minPct, maxPct);
                if (winOut > 0.0)
                    restored.mixOutSeconds = winOut;
            }
            trackStructure = std::move(restored);
            structureReady.store(true);
            structureRevision.fetch_add(1);
            needStructure = false;
        }
    }

    if (!needSections && !needStructure)
        return;

    if (reader == nullptr) reader.reset(formatManager.createReaderFor(file));
    if (reader == nullptr) return;
    const auto modTime = file.getLastModificationTime().toMilliseconds();
    const auto fileSize = file.getSize();
    analysisPool().addJob([this, shared, generation, sectionGeneration, reader, bpm, offset, file, modTime, fileSize, needSections, needStructure]
    {
        auto cancelled = [shared, generation, sectionGeneration]
        {
            return !shared->alive.load() || shared->generation.load() != generation
                || shared->sectionGeneration.load() != sectionGeneration;
        };
        std::vector<TrackSection> secResult;
        if (needSections)
        {
            secResult = SectionAnalyzer::analyze(reader.get(), bpm, offset, cancelled);
            if (cancelled()) return;
        }
        TrackStructureResult structResult;
        if (needStructure)
        {
            structResult = TrackStructureAnalyzer::analyze(reader.get(), bpm, offset, cancelled);
            if (cancelled()) return;
        }
        if (secResult.empty() && !structResult.valid)
            return;
        publishIfCurrent(shared, generation,
                         [this, shared, sectionGeneration, analysedSections = std::move(secResult),
                          analysedStructure = std::move(structResult), bpm, file, offset, modTime, fileSize,
                          needSections, needStructure]() mutable
        {
            if (shared->sectionGeneration.load() != sectionGeneration
                || file.getLastModificationTime().toMilliseconds() != modTime || file.getSize() != fileSize)
                return;
            if (needSections && !analysedSections.empty())
            {
                sections = std::move(analysedSections);
                sectionsBpm = bpm;
                sectionsReady.store(true);
                ++sectionRevision;
                LibraryCacheManager::getInstance().updateSections(file, sections, bpm, offset);
                recomputeAutoCues();
            }
            if (needStructure && analysedStructure.valid)
            {
                if (!analysedStructure.mixOutManualOverride)
                {
                    int minPct = 45, maxPct = 65;
                    readMixWindowPctSetting(minPct, maxPct);
                    const double winOut = TrackStructureAnalyzer::computeMixOutForPercentWindow(
                        analysedStructure, getLengthInSeconds(), bpm, offset, minPct, maxPct);
                    if (winOut > 0.0)
                        analysedStructure.mixOutSeconds = winOut;
                }
                trackStructure = std::move(analysedStructure);
                structureReady.store(true);
                structureRevision.fetch_add(1);
                LibraryCacheManager::getInstance().updateTrackStructureAnalysis(file, trackStructure, getLengthInSeconds());
                PortableCacheManager::getInstance().updateTrackStructure(file, trackStructure, getLengthInSeconds());
            }
        });
    });
}

void DeckPlayer::startKeySectionAnalysis()
{
    // loadFile ya restauró los tramos desde caché si eran válidos.
    if (!isLoaded() || keySectionsReady.load()) return;
    auto shared = analysis;
    const int generation = shared->generation.load();
    const int keyGeneration = shared->keySectionGeneration.fetch_add(1) + 1;
    const auto file = currentFile;

    // Reader propio: un AudioFormatReader no es seguro para lectura concurrente
    // y este trabajo no debe depender del reader del análisis de secciones.
    auto reader = std::shared_ptr<juce::AudioFormatReader>(formatManager.createReaderFor(file));
    if (reader == nullptr) return;
    const auto modTime = file.getLastModificationTime().toMilliseconds();
    const auto fileSize = file.getSize();
    analysisPool().addJob([this, shared, generation, keyGeneration, reader, file, modTime, fileSize]
    {
        auto cancelled = [shared, generation, keyGeneration]
        {
            return !shared->alive.load() || shared->generation.load() != generation
                || shared->keySectionGeneration.load() != keyGeneration;
        };
        auto result = KeyDetector::analyzeSections(reader.get(), 8.0, 4.0, cancelled);
        if (cancelled() || result.empty()) return;
        publishIfCurrent(shared, generation,
                         [this, shared, keyGeneration, analysed = std::move(result), file, modTime, fileSize]() mutable
        {
            if (shared->keySectionGeneration.load() != keyGeneration
                || file.getLastModificationTime().toMilliseconds() != modTime || file.getSize() != fileSize)
                return;
            keySections = std::move(analysed);
            dominantKeySection = dominantKeySectionIndex(keySections);
            keySectionsReady.store(true);
            ++keySectionRevision;
            LibraryCacheManager::getInstance().updateKeySections(file, keySections);
        });
    });
}

void DeckPlayer::publishIfCurrent(const std::shared_ptr<AnalysisShared>& shared, int generation,
                                  std::function<void()> publishFn)
{
    // callAsync preserva el orden (rápido antes que completo) y los pintores son
    // del hilo de mensajes: allí se asignan peaks, BPM y tonalidad sin carreras.
    juce::MessageManager::callAsync([shared, generation, publish = std::move(publishFn)]() mutable
    {
        if (!shared->alive.load() || shared->generation.load() != generation)
            return; // deck destruido u otra pista cargada: resultado obsoleto
        publish();
    });
}

void DeckPlayer::prepareToPlay(int samplesPerBlockExpected, double sampleRate)
{
    currentSampleRate = sampleRate;
    expectedSamplesPerBlock = samplesPerBlockExpected;

    const juce::ScopedLock sl(lock);

    updateRateFactor();

    // Buffer para sustituir el exceso del loop (fuera del hilo de audio).
    if (loopScratch.getNumSamples() < juce::jmax (1, samplesPerBlockExpected))
        loopScratch.setSize (2, juce::jmax (1, samplesPerBlockExpected), false, true, true);

    const double smootherSr = sampleRate > 0.0 ? sampleRate : 44100.0;
    drumCrossover.prepare(smootherSr, disc::stems::ComplementaryThreeBandSplitter::kDrumsLowHz,
                                    disc::stems::ComplementaryThreeBandSplitter::kDrumsHighHz);
    for (int s = 0; s < 4; ++s)
    {
        stemPadSmoother[(size_t)s].reset(smootherSr, 0.018);
        stemPadSmoother[(size_t)s].setCurrentAndTargetValue(stemGain[(size_t)s].load());
    }
    for (int k = 0; k < 3; ++k)
    {
        stemEqSmoother[(size_t)k].reset(smootherSr, 0.018);
        stemEqSmoother[(size_t)k].setCurrentAndTargetValue(stemEqGain[(size_t)k].load());
    }
    const auto vbInit = disc::stems::computeVocalBalance(vocalStemBalance.load());
    vocalBalVocSmoother.reset(smootherSr, 0.018);
    vocalBalVocSmoother.setCurrentAndTargetValue(vbInit.vocals);
    vocalBalMusSmoother.reset(smootherSr, 0.018);
    vocalBalMusSmoother.setCurrentAndTargetValue(vbInit.music);
    automixVocalSmoother.reset(smootherSr, 0.018);
    automixVocalSmoother.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, automixVocalGain.load(std::memory_order_relaxed)));
    stemsMixSmoother.reset(smootherSr, 0.015);
    stemsMixSmoother.setCurrentAndTargetValue((stemsActive.load() && stemsInRam.load()) ? 1.0f : 0.0f);

    if (bufferingSource != nullptr)
        bufferingSource->prepareToPlay(samplesPerBlockExpected, sampleRate);

    if (resamplingSource != nullptr)
    {
        resamplingSource->prepareToPlay(samplesPerBlockExpected, sampleRate);
        stretcher->prepare(sampleRate);
        // B1: prepareToPlay toma el lock de forma bloqueante desde el hilo de
        // dispositivo, así que el ratio se aplica aquí y no se encola.
        applyPlaybackSpeed();
    }
    else if (stretcher != nullptr)
    {
        stretcher->prepare(sampleRate);
    }
}

void DeckPlayer::releaseResources()
{
    const juce::ScopedLock sl(lock);
    if (resamplingSource != nullptr)
        resamplingSource->releaseResources();
    if (bufferingSource != nullptr)
        bufferingSource->releaseResources();
}

void DeckPlayer::getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill)
{
    PERF_SCOPE(renderPerfMetric);

    if (!loaded.load() || externalAudioActive.load())
    {
        bufferToFill.clearActiveBufferRegion();
        return;
    }

    // Nunca bloquear el hilo de audio: loadFile() retiene este mismo lock
    // mientras hace la busqueda en LibraryCacheManager y construye el
    // BufferingAudioSource (~1 MB). Bloqueando ahi se produce un dropout por
    // inversion de prioridad; con try-lock el peor caso es un bloque de silencio
    // mientras carga la pista.
    const juce::ScopedTryLock stl(lock);
    if (! stl.isLocked())
    {
        bufferToFill.clearActiveBufferRegion();
        return;
    }

    if (resamplingSource == nullptr || bufferingSource == nullptr)
    {
        bufferToFill.clearActiveBufferRegion();
        return;
    }

    // B1: aplicar el ratio de pitch/keylock aquí, bajo el try-lock de arriba.
    // AudioEngine::processPhaseAlign() corre ANTES de este callback, así que el
    // hilo de audio entra por aquí sin pasar por ningún otro candado del deck:
    // es la única ruta segura para tocar resamplingSource/stretcher. Exchange()
    // lo consume una vez por bloque, así un bend MIDI no recalcula el resampler
    // por cada mensaje. Se hace antes del early-return de pausa para que el ratio
    // quede correcto también con el transporte parado.
    if (speedApplyPending.exchange(false, std::memory_order_acq_rel))
        applyPlaybackSpeed();

    // P3: el seek se aplica tambien con el transporte en pausa (la aguja, el
    // tiempo y la onda deben moverse al hacer clic o arrastrar sobre la onda).
    if (seekPending.exchange(false))
        applyPendingSeek(seekTargetSec.load());

    if (!playing.load())
    {
        bufferToFill.clearActiveBufferRegion();
        return;
    }

    // F7: la cola de pre-triggering solo avanza con el transporte sonando y
    // respeta el orden de encolado (la cabeza bloquea al resto).
    drainPendingActions();

    // Loop exacto por tramos. Se renderiza hasta el borde del loop, se reancla
    // al inicio y se sigue rellenando el MISMO bloque. Antes se renderizaba el
    // bloque entero y se corregia despues: eso dejaba el cursor en start+exceso
    // y el inicio del loop rotaba ~2,3 ms en cada pasada (se iba de mezcla).
    if (loopActive.load() && ! scratchTouch.load() && bufferingSource != nullptr
        && ! inLoopCorrection && ! seekPending.load())
    {
        const double startSec   = loopStartSeconds.load();
        const double lengthSec  = loopLengthSeconds.load();
        const double deviceRate = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;

        if (lengthSec > 0.0 && lengthSec * deviceRate > 2.0 * (double) bufferToFill.numSamples)
        {
            const double endSec = startSec + lengthSec;
            const int total = bufferToFill.numSamples;
            int written = 0;
            int guard = 0;

            while (written < total && guard++ < 512)
            {
                const double posSec = getPosition();

                if (posSec >= endSec - 0.5 / deviceRate)
                {
                    applyPendingSeek (startSec); // reancla al inicio del loop
                    continue;
                }

                // OJO con las unidades: samplesPerOutput son MUESTRAS DE ARCHIVO
                // por muestra de salida, asi que el numerador va en muestras de
                // archivo (fileSr), no del dispositivo. Con deviceRate, un MP3 de
                // 44,1 kHz en un dispositivo de 48 kHz sobreestimaba el tramo un
                // 8,8 % en cada vuelta: el loop derivaba.
                const double fileSr = origFileSampleRate > 0.0 ? origFileSampleRate : deviceRate;
                const double toEndOut = ((endSec - posSec) * fileSr)
                                            / juce::jmax (0.2, samplesPerOutput);
                const int chunk = juce::jlimit (1, total - written,
                                   juce::jmin (total - written, (int) std::lround (toEndOut)));

                juce::AudioSourceChannelInfo part (bufferToFill.buffer,
                                                   bufferToFill.startSample + written, chunk);
                inLoopCorrection = true;
                getNextAudioBlock (part);
                inLoopCorrection = false;
                written += chunk;

                if (! playing.load())
                {
                    bufferToFill.clearActiveBufferRegion();
                    return;
                }
            }

            return;
        }
    }

    // Scratch v3: pitch sigue a la mano. Adelante = resampler existente con
    // ratio dinámico (barrido de pitch real). Atrás = render invertido real
    // con pitch-tracking. Transiciones con crossfade; transporte congelado.
    if (scratchTouch.load())
    {
        double sr = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
        // P26: el cursor de BufferingAudioSource vive en muestras de ARCHIVO;
        // las conversiones cursor<->segundos del scratch usan fileSr. El anillo
        // de historial y el avance slip siguen en muestras de dispositivo (sr).
        const double fileSr = origFileSampleRate > 0.0 ? origFileSampleRate : 44100.0;
        double dur = trackDurationSeconds.load();
        int N = bufferToFill.numSamples;
        double rate = (double)scratchVelRevPerSec.load() * 1.8; // audio-sec por sec, con signo

        // Slip (P15): bajo la mano el track sigue a tempo nominal en una
        // posicion virtual; al soltar, retoma donde habria estado.
        if (slipEnabled.load())
        {
            if (!slipActive)
            {
                slipActive = true;
                slipVirtualSec.store(getPosition());
            }
            // B2: pitchPercent se guarda EN PORCENTAJE (AudioEngine.cpp:769-773).
            // Sin /100, un pitch de +8 % pedía ratio 9.0 y el jlimit lo dejaba en
            // 4.0: la posicion virtual avanzaba 4x de mas durante el scratch y al
            // soltar el deck retomaba en otro lugar. Con -8 % hacia el otro
            // extremo (ratio 0.25).
            const double tempoRate = juce::jlimit(0.25, 4.0,
                1.0 + (double) pitchPercent.load() / 100.0);
            slipVirtualSec.store(slipVirtualSec.load() + (double) N / sr / tempoRate);
        }

        // P3: la aguja y el tiempo siguen a la mano tambien durante el scratch.
        // getPosition() descuenta la latencia del stretcher, asi que se repone
        // aqui para que la posicion publicada sea la que se esta oyendo.
        auto publishScratchPos = [&]()
        {
            const double latency = effectiveStretcherLatencySeconds();
            playbackPosSamples.store((juce::int64)((scratchAnchorSec + latency) * fileSr));
        };

        if (!scratchAnchorInit)
        {
            scratchAnchorSec = (double)bufferingSource->getNextReadPosition() / fileSr;
            scratchDir = 0;
            scratchAnchorInit = true;
            scratchTail.clear();
        }

        int dir = (rate > 0.005) ? 1 : ((rate < -0.005) ? -1 : 0);
        if (dir != scratchDir)
        {
            if (dir >= 0)
                bufferingSource->setNextReadPosition((juce::int64)(scratchAnchorSec * fileSr));
            else
                revHead = (double)ringWritePos; // reversa: cabeza = lo último escuchado
            scratchTail.clear();
            scratchDir = dir;
        }

        if (dir == 0)
        {
            bufferToFill.clearActiveBufferRegion(); // mano quieta = vinilo parado
            return;
        }

        if (dir > 0)
        {
            if (keylock.load())
            {
                // Con Key Lock el tempo lo maneja el stretch (pitch intacto).
                stretcher->setTempoRate(juce::jlimit(0.02, 4.0, rate));
                float* dstPtrs[2] = { nullptr, nullptr };
                auto* fwdBuf = bufferToFill.buffer;
                int fwdCh = fwdBuf->getNumChannels();
                for (int ch = 0; ch < juce::jmin(fwdCh, 2); ++ch)
                    dstPtrs[ch] = fwdBuf->getWritePointer(ch, bufferToFill.startSample);
                stretcher->render(bufferingSource.get(), numSrcChannels, dstPtrs, juce::jmin(fwdCh, 2), N);
            }
            else
            {
                // P26: el ratio es muestras-de-entrada/salida; con rateFactor el
                // scratch avanza fileRate/deviceRate muestras por muestra.
                resamplingSource->setResamplingRatio(juce::jlimit(0.02, 4.0, rate * rateFactor.load()));
                resamplingSource->getNextAudioBlock(bufferToFill);
            }
            writeScratchRing(bufferToFill); // lo escuchado queda en historial
            scratchAnchorSec = (double)bufferingSource->getNextReadPosition() / fileSr;
            if (dur > 0.0 && scratchAnchorSec > dur)
                scratchAnchorSec = dur; // tope sin auto-stop
            publishScratchPos();
            prevReadPos = (juce::int64)(scratchAnchorSec * fileSr);
            return;
        }

        // --- Atrás: consumir del anillo de historial (siempre caliente) ---
        double speed = juce::jmin(-rate, 4.0);
        double step = speed * (double)N; // samples de anillo por bloque
        double oldest = (double)ringWritePos - (double)ringValid;
        double avail = revHead - oldest;
        if (avail < 8.0 || N > scratchRingSize / 2)
        {
            bufferToFill.clearActiveBufferRegion(); // sin historial: silencio limpio
            return;
        }
        if (step > avail)
            step = avail; // tope suave al inicio del historial

        auto* outBuf = bufferToFill.buffer;
        int outCh = outBuf->getNumChannels();
        int ringCh = scratchRing.getNumChannels();
        for (int ch = 0; ch < outCh; ++ch)
        {
            int rc = ch % ringCh;
            float* d = outBuf->getWritePointer(ch, bufferToFill.startSample);
            const float* tail = scratchTail.getReadPointer(rc % scratchTail.getNumChannels());
            for (int i = 0; i < N; ++i)
            {
                // Ventana [revHead - step, revHead] recorrida al revés con pitch-tracking
                double p = revHead - ((double)i * step / (double)juce::jmax(1, N - 1));
                float v = readScratchRing(rc, p);
                if (i < scratchXfade)
                {
                    float t = (float)i / (float)scratchXfade;
                    float g = t * t * (3.0f - 2.0f * t);
                    v = tail[i] * (1.0f - g) + v * g;
                }
                d[i] = v;
            }
            float* t = scratchTail.getWritePointer(rc % scratchTail.getNumChannels());
            const float* tailSrc = outBuf->getReadPointer(ch, bufferToFill.startSample + N - scratchXfade);
            for (int i = 0; i < scratchXfade; ++i)
                t[i] = tailSrc[i];
        }

        revHead -= step;
        scratchAnchorSec -= step / sr; // aguja UI sigue a la mano
        if (scratchAnchorSec < 0.0)
            scratchAnchorSec = 0.0;
        bufferingSource->setNextReadPosition((juce::int64)(scratchAnchorSec * fileSr)); // cursor = aguja
        publishScratchPos();
        prevReadPos = (juce::int64)(scratchAnchorSec * fileSr);
        return; // sin loop-wrap ni auto-stop durante el toque
    }

    // Seek seguro: el pendiente ya se aplico al inicio del bloque (tambien en
    // pausa), antes de decidir si hay audio que renderizar.

    // Process audio block from streaming reader.
    // Key Lock ON: tempo por stretch (pitch intacto). OFF: resample clásico.
    const juce::int64 rpBefore = bufferingSource->getNextReadPosition();
    if (keylock.load())
    {
        float* dstPtrs[2] = { nullptr, nullptr };
        auto* outBuf = bufferToFill.buffer;
        int outCh = outBuf->getNumChannels();
        int useCh = juce::jmin(outCh, 2);
        for (int ch = 0; ch < useCh; ++ch)
            dstPtrs[ch] = outBuf->getWritePointer(ch, bufferToFill.startSample);
        stretcher->render(bufferingSource.get(), numSrcChannels, dstPtrs, useCh, bufferToFill.numSamples);
    }
    else
    {
        resamplingSource->getNextAudioBlock(bufferToFill);
    }

    // Ruta única RT-safe de Spleeter 4-Stems en RAM (44.1 kHz int16_t):
    // 0 = vocals, 1 = drums (crossover complementario 3 vías 180 Hz / 3.5 kHz), 2 = bass, 3 = other.
    const bool stemsAlloc = stemsInRam.load(std::memory_order_acquire);
    const bool eqStemOn = eqStemUiActive.load(std::memory_order_relaxed);
    const float vocBalNow = vocalStemBalance.load(std::memory_order_relaxed);
    const float amVocNow = juce::jlimit(0.0f, 1.0f, automixVocalGain.load(std::memory_order_relaxed));
    const bool wantStemEngage = stemsActive.load(std::memory_order_acquire)
                             || eqStemOn
                             || std::abs(vocBalNow) > 0.02f
                             || amVocNow < 0.999f;

    const juce::int64 rpAfter = bufferingSource->getNextReadPosition();
    const double stemBlockDelta = (double) (rpAfter - rpBefore);
    bool canFollow = stemBlockDelta > 0.0 && stemBlockDelta < origFileSampleRate * 8.0 && bufferToFill.numSamples > 0;

    float rmsOrig = 0.0f;
    {
        auto* outBuf = bufferToFill.buffer;
        const int outCh = outBuf != nullptr ? juce::jmin(outBuf->getNumChannels(), 2) : 0;
        const int N = bufferToFill.numSamples;
        if (outCh > 0 && N > 0)
        {
            double acc = 0.0;
            for (int ch = 0; ch < outCh; ++ch)
            {
                const float* rd = outBuf->getReadPointer(ch, bufferToFill.startSample);
                for (int i = 0; i < N; ++i)
                    acc += (double) rd[i] * (double) rd[i];
            }
            rmsOrig = (float) std::sqrt(acc / (double) (outCh * N));
        }
    }

    bool coveredNow = false;
    bool indexInRange = false;
    bool splitCovered = false;
    double stemStartSec = 0.0;
    double stepSec = 0.0;
    double b44Diag = 0.0;
    int splitIdxDiag = -1;

    if (stemsAlloc && !canFollow && !keylock.load() && resamplingSource != nullptr
        && lastStemStartSec >= 0.0 && bufferToFill.numSamples > 0 && origFileSampleRate > 0.0)
    {
        // ResamplingAudioSource puede satisfacer bloques cortos desde su búfer lookahead sin leer de bufferingSource.
        stemStartSec = lastStemStartSec;
        stepSec = resamplingSource->getResamplingRatio() / origFileSampleRate;
        lastStemStartSec = stemStartSec + stepSec * (double) bufferToFill.numSamples;
        canFollow = true;
    }
    else if (canFollow)
    {
        const double latencySec = effectiveStretcherLatencySeconds();
        stemStartSec = ((double) rpBefore - latencySec * origFileSampleRate) / origFileSampleRate;
        if (keylock.load() && currentSampleRate > 0.0)
        {
            const double totalSpeed = juce::jlimit(0.2, 2.0,
                1.0 + (double) pitchPercent.load() / 100.0 + (double) pitchBend.load());
            stepSec = totalSpeed / currentSampleRate;
        }
        else
        {
            stepSec = (stemBlockDelta / origFileSampleRate) / (double) bufferToFill.numSamples;
        }
        lastStemStartSec = stemStartSec + stepSec * (double) bufferToFill.numSamples;
    }
    else
    {
        lastStemStartSec = -1.0;
    }

    if (stemsAlloc && canFollow && stemSplitDone != nullptr)
    {
        const double b44Raw = stemStartSec * 44100.0;
        const double e44Raw = (stemStartSec + stepSec * (double) (bufferToFill.numSamples - 1)) * 44100.0;
        b44Diag = b44Raw;
        const int tot44 = stemTotalSamples44.load(std::memory_order_acquire);
        const int numSp = stemTotalSplits.load(std::memory_order_acquire);
        // Permitir pre-roll inicial del stretcher (-0.25s..0s) y cola final del track sin caer en bypass.
        if (numSp > 0 && tot44 > 1 && e44Raw >= -0.25 * 44100.0 && b44Raw < (double) (tot44 - 1))
        {
            indexInRange = true;
            const double b44 = juce::jlimit(0.0, (double) (tot44 - 1), b44Raw);
            const double e44 = juce::jlimit(0.0, (double) (tot44 - 1), e44Raw);
            const int s0 = juce::jlimit(0, numSp - 1, (int) b44 / 524288);
            const int s1 = juce::jlimit(0, numSp - 1, (int) e44 / 524288);
            splitIdxDiag = s0;
            splitCovered = (stemSplitDone[(size_t) s0].load(std::memory_order_acquire) != 0)
                        && (stemSplitDone[(size_t) s1].load(std::memory_order_acquire) != 0);
            coveredNow = splitCovered;
        }
    }
    stemCursorCovered.store(coveredNow, std::memory_order_relaxed);

    const bool wantMix = wantStemEngage && coveredNow;
    const bool mixActiveOrFading = wantMix || stemsMixSmoother.isSmoothing()
                                || stemsMixSmoother.getCurrentValue() > 0.0001f;

    if (mixActiveOrFading)
    {
        for (int s = 0; s < 4; ++s)
            stemPadSmoother[(size_t) s].setTargetValue(stemGain[(size_t) s].load(std::memory_order_relaxed));
        for (int k = 0; k < 3; ++k)
            stemEqSmoother[(size_t) k].setTargetValue(stemEqGain[(size_t) k].load(std::memory_order_relaxed));
        const auto vb = disc::stems::computeVocalBalance(vocBalNow);
        vocalBalVocSmoother.setTargetValue(vb.vocals);
        vocalBalMusSmoother.setTargetValue(vb.music);
        automixVocalSmoother.setTargetValue(amVocNow);
    }

    float mixEndVal = stemsMixSmoother.getCurrentValue();
    bool appliedStemsBlock = false;
    if (stemsAlloc && coveredNow && mixActiveOrFading)
    {
        auto* outBuf = bufferToFill.buffer;
        const int outCh = juce::jmin(outBuf->getNumChannels(), 2);
        const int N = bufferToFill.numSamples;

        stemsMixSmoother.setTargetValue(wantMix ? 1.0f : 0.0f);

        const int16_t* stemPtr[4][2] {};
        int stemLen[4] {};
        for (int s = 0; s < 4; ++s)
        {
            const auto& buf = stemBuffers[(size_t) s];
            stemLen[s] = buf.numSamples;
            if (stemLen[s] > 0 && buf.ch[0].size() >= (size_t) stemLen[s])
            {
                stemPtr[s][0] = buf.ch[0].data();
                stemPtr[s][1] = buf.ch[1].size() >= (size_t) stemLen[s] ? buf.ch[1].data() : buf.ch[0].data();
            }
        }

        float* outPtr[2] {};
        for (int ch = 0; ch < outCh; ++ch)
            outPtr[ch] = outBuf->getWritePointer(ch, bufferToFill.startSample);

        for (int i = 0; i < N; ++i)
        {
            const float gPadVoc = stemPadSmoother[0].getNextValue();
            const float gPadDrm = stemPadSmoother[1].getNextValue();
            const float gPadBas = stemPadSmoother[2].getNextValue();
            const float gPadOth = stemPadSmoother[3].getNextValue();
            const float gHihat  = stemEqSmoother[0].getNextValue();
            const float gMelo   = stemEqSmoother[1].getNextValue();
            const float gKick   = stemEqSmoother[2].getNextValue();
            const float gBalVoc = vocalBalVocSmoother.getNextValue();
            const float gBalMus = vocalBalMusSmoother.getNextValue();
            const float gAmVoc  = automixVocalSmoother.getNextValue();
            const float mix     = stemsMixSmoother.getNextValue();
            const float invMix  = 1.0f - mix;
            mixEndVal = mix;

            const double p44 = (stemStartSec + stepSec * (double) i) * 44100.0;

            for (int ch = 0; ch < outCh; ++ch)
            {
                const float voc = disc::stems::readInt16StemInterp(stemPtr[0][ch], stemLen[0], p44);
                const float drm = disc::stems::readInt16StemInterp(stemPtr[1][ch], stemLen[1], p44);
                const float bas = disc::stems::readInt16StemInterp(stemPtr[2][ch], stemLen[2], p44);
                const float oth = disc::stems::readInt16StemInterp(stemPtr[3][ch], stemLen[3], p44);

                float drmLow = 0.0f, drmMid = 0.0f, drmHigh = 0.0f;
                drumCrossover.splitSample(ch, drm, drmLow, drmMid, drmHigh);

                const float stemSum = voc * (gPadVoc * gBalVoc * gAmVoc)
                                    + (drmLow * gKick + drmMid * gMelo + drmHigh * gHihat) * (gPadDrm * gBalMus)
                                    + bas * (gPadBas * gKick * gBalMus)
                                    + oth * (gPadOth * gMelo * gBalMus);

                outPtr[ch][i] = outPtr[ch][i] * invMix + stemSum * mix;
            }
        }
        appliedStemsBlock = true;
    }
    else
    {
        if (!canFollow)
            drumCrossover.reset();
        stemsMixSmoother.setCurrentAndTargetValue(0.0f);
        mixEndVal = 0.0f;
    }

    float rmsOut = rmsOrig;
    if (appliedStemsBlock)
    {
        auto* outBuf = bufferToFill.buffer;
        const int outCh = outBuf != nullptr ? juce::jmin(outBuf->getNumChannels(), 2) : 0;
        const int N = bufferToFill.numSamples;
        if (outCh > 0 && N > 0)
        {
            double acc = 0.0;
            for (int ch = 0; ch < outCh; ++ch)
            {
                const float* rd = outBuf->getReadPointer(ch, bufferToFill.startSample);
                for (int i = 0; i < N; ++i)
                    acc += (double) rd[i] * (double) rd[i];
            }
            rmsOut = (float) std::sqrt(acc / (double) (outCh * N));
        }
    }

    StemBypassReason reason = StemBypassReason::NoneStemsApplied;
    if (!stemRequestedFlag.load(std::memory_order_relaxed) && !stemsAlloc)
        reason = StemBypassReason::NotRequested;
    else if (!wantStemEngage)
        reason = StemBypassReason::KnobsNeutral;
    else if (!stemsAlloc || stemSplitDone == nullptr)
        reason = StemBypassReason::BufferNull;
    else if (!canFollow)
        reason = StemBypassReason::StretcherBypass;
    else if (!indexInRange)
        reason = StemBypassReason::IndexOutOfRange;
    else if (!splitCovered)
        reason = StemBypassReason::SplitNotDone;
    else if (!appliedStemsBlock || mixEndVal <= 0.0001f)
        reason = StemBypassReason::MixSmootherZero;
    else
        reason = StemBypassReason::NoneStemsApplied;

    diagPlaybackSample.store(rpBefore, std::memory_order_relaxed);
    diagStemSample44.store(b44Diag, std::memory_order_relaxed);
    diagSplitIdx.store(splitIdxDiag, std::memory_order_relaxed);
    diagSplitIsDone.store(splitCovered, std::memory_order_relaxed);
    diagStemsMixValue.store(mixEndVal, std::memory_order_relaxed);
    diagBypassReason.store(static_cast<uint8_t>(reason), std::memory_order_relaxed);
    diagRmsOriginal.store(rmsOrig, std::memory_order_relaxed);
    diagRmsDeckOut.store(rmsOut, std::memory_order_relaxed);

    writeScratchRing(bufferToFill); // historial para la reversa del scratch

    // Actualizar posición atómica sin lock para getPosition
    if (bufferingSource != nullptr && currentSampleRate > 0.0)
    {
        auto rp = bufferingSource->getNextReadPosition();
        playbackPosSamples.store(rp);

        if (bufferToFill.numSamples > 0 && ! seekJustApplied)
        {
            const double measured = (double) (rp - rpBefore) / (double) bufferToFill.numSamples;

            // Solo medidas plausibles (un seek o un salto dan valores absurdos).
            if (measured > 0.5 && measured < 2.0)
                samplesPerOutput = measured;
        }

        seekJustApplied = false;

        // Slip (P15): durante loop, la posicion virtual avanza con el delta
        // real del cursor (respeta keylock y resample). Al terminar el loop o
        // el scratch (condicion falsa), retoma en la posicion virtual.
        const bool loopOn = loopActive.load();
        if (!slipEnabled.load())
        {
            slipActive = false; // slip apagado en caliente: descarta la virtual
        }
        else
        {
            if (!slipActive && loopOn)
            {
                slipActive = true;
                slipVirtualSec.store(getPosition());
                prevReadPos = rp;
            }
            if (slipActive)
            {
                const juce::int64 delta = rp - prevReadPos;
                // P26: el delta es en muestras de archivo; el avance virtual es
                // en segundos de pista.
                if (delta > 0 && delta < (juce::int64) origFileSampleRate)
                    slipVirtualSec.store(slipVirtualSec.load()
                                         + (double) delta / origFileSampleRate);
                prevReadPos = rp;

                if (!loopOn)
                {
                    // el loop/scratch termino: retomar donde habria estado
                    slipActive = false;
                    seekPending.store(true);
                    seekTargetSec.store(juce::jlimit(0.0, trackDurationSeconds.load(),
                                                     slipVirtualSec.load()));
                }
            }
        }
    }

    // Fallback para loops mas cortos que un bloque (no se trocean): se pide el
    // seek al inicio y se aplica en el bloque siguiente.
    if (loopActive.load() && ! scratchTouch.load() && bufferingSource != nullptr)
    {
        const double startSec  = loopStartSeconds.load();
        const double lengthSec = loopLengthSeconds.load();

        if (lengthSec > 0.0 && getPosition() >= startSec + lengthSec)
        {
            seekPending.store (true);
            seekTargetSec.store (startSec);
        }
    }
    // Check End of Track
    if (!scratchTouch.load() && trackDurationSeconds.load() > 0.0 && getPosition() >= trackDurationSeconds.load())
    {
        playing.store(false);
        seekPending.store(true);
        seekTargetSec.store(trackDurationSeconds.load());
    }
}

void DeckPlayer::writeScratchRing(const juce::AudioSourceChannelInfo& info)
{
    int N = info.numSamples;
    if (N <= 0 || N > scratchRingSize || info.buffer == nullptr)
        return;
    int chs = juce::jmin(info.buffer->getNumChannels(), scratchRing.getNumChannels());
    int first = juce::jmin(N, scratchRingSize - ringWritePos);
    for (int ch = 0; ch < chs; ++ch)
    {
        const float* s = info.buffer->getReadPointer(ch, info.startSample);
        float* d = scratchRing.getWritePointer(ch);
        std::memcpy(d + ringWritePos, s, sizeof(float) * (size_t)first);
        if (first < N)
            std::memcpy(d, s + first, sizeof(float) * (size_t)(N - first));
    }
    ringWritePos = (ringWritePos + N) % scratchRingSize;
    ringValid = juce::jmin(ringValid + N, scratchRingSize);
}

float DeckPlayer::readScratchRing(int ch, double pos) const
{
    int sz = scratchRingSize;
    double q = pos - std::floor(pos / (double)sz) * (double)sz; // módulo siempre positivo
    int i0 = (int)q;
    int i1 = (i0 + 1 < sz) ? i0 + 1 : 0;
    double fr = q - (double)i0;
    const float* s = scratchRing.getReadPointer(ch);
    return s[i0] + (float)fr * (s[i1] - s[i0]);
}

void DeckPlayer::beginScratch(){
    scratchVelRevPerSec.store(0.0f);
    scratchAnchorInit = false;
    scratchDir = 0;
    scratchTouch.store(true);
}

void DeckPlayer::endScratch()
{
    scratchTouch.store(false);
    scratchVelRevPerSec.store(0.0f);
    updatePlaybackSpeed(); // restaura ratio de pitch
}

void DeckPlayer::play()
{
    if (loaded.load())
    {
        // P84: tras llegar al fin, el cursor queda parked en la duración y el
        // check de fin re-apagaba el transporte. Comportamiento estándar DJ:
        // play desde el final reinicia desde el principio (salvo que ya haya un seek pendiente).
        const double dur = trackDurationSeconds.load();
        if (!seekPending.load(std::memory_order_acquire) && dur > 0.0 && getPosition() >= dur - 1e-4)
            setPosition(0.0);
        playing.store(true);
    }
}

void DeckPlayer::pause()
{
    playing.store(false);
}

void DeckPlayer::stop()
{
    playing.store(false);
    setPosition(0.0);
}

void DeckPlayer::triggerCue()
{
    if (!loaded.load())
        return;

    if (playing.load())
    {
        // Pioneer DJ behavior: If playing, pause and jump to cue point
        pause();
        setPosition(cuePositionSeconds.load());
    }
    else
    {
        // If paused, jump to cue point and preview
        setPosition(cuePositionSeconds.load());
    }
}

void DeckPlayer::setCuePosition()
{
    if (loaded.load())
    {
        cuePositionSeconds.store(getPosition());
    }
}

void DeckPlayer::setPosition(double seconds, bool userInitiated)
{
    if (currentSampleRate <= 0.0)
        return;
    double dur = trackDurationSeconds.load();
    double target = seconds;
    if (dur > 0.0)
        target = juce::jlimit(0.0, dur, target);
    else
        target = juce::jmax(0.0, target);
    if (userInitiated)
    {
        userSeekSerial.fetch_add(1);
        // F7: un seek de la persona invalida lo que estaba pre-cargado.
        clearPendingActions();
    }
    seekTargetSec.store(target);
    seekPending.store(true);
}

void DeckPlayer::applyPendingSeek(double targetSec)
{
    if (bufferingSource == nullptr || currentSampleRate <= 0.0 || stretcher == nullptr)
        return;

    // El cursor de lectura va a saltar: el avance de este bloque no sirve para
    // medir samplesPerOutput (salia ~0.02 y el tramo del loop se estimaba mal,
    // de ahi que el loop siguiera desplazandose).
    seekJustApplied = true;
    lastStemStartSec = -1.0;
    drumCrossover.reset();
    // P26: el cursor vive en muestras de archivo — la conversión usa file-rate.
    double sr = origFileSampleRate > 0.0 ? origFileSampleRate : currentSampleRate;
    double dur = trackDurationSeconds.load();
    double target = targetSec;
    if (dur > 0.0)
        target = juce::jlimit(0.0, dur, target);
    else
        target = juce::jmax(0.0, target);

    // P3: con Key Lock, getPosition() descuenta la latencia del stretcher, asi
    // que el cursor de lectura tiene que compensarla. Sin esto setPosition() y
    // getPosition() no son inversas y cada seek relativo se anula (el
    // controlador de fase queda clavado a la latencia del stretcher).
    if (keylock.load())
        target += effectiveStretcherLatencySeconds();

    int64_t targetSample = (int64_t)(target * sr);
    targetSample = juce::jmax((int64_t)0, targetSample);
    bufferingSource->setNextReadPosition(targetSample);
    playbackPosSamples.store(targetSample);

    double rate = 1.0;
    if (keylock.load())
    {
        rate = juce::jlimit(0.02, 4.0, (double)1.0f + ((double)pitchPercent.load() / 100.0) + (double)pitchBend.load());
        rate *= rateFactor.load(); // P26: seek() pide el ratio entrada/salida efectivo
    }
    if (stretcher->reanchorWithPreRoll(bufferingSource.get(), targetSample, rate))
    {
    }
    else
    {
        stretcher->reset();
    }
}

bool DeckPlayer::enqueuePendingAction(PendingAction action)
{
    const int tail = pendingTail.load(std::memory_order_relaxed);
    const int next = (tail + 1) % pendingCapacity;
    if (next == pendingHead.load(std::memory_order_acquire))
        return false;

    const int head = pendingHead.load(std::memory_order_acquire);
    action.order = ((tail - head + pendingCapacity) % pendingCapacity) + 1;
    pendingActions[(size_t)tail] = action;
    pendingTail.store(next, std::memory_order_release);
    return true;
}

void DeckPlayer::clearPendingActions()
{
    // A2: aquí la cabeza se SALTA a la cola (no avanza de a uno). El hilo de
    // audio es el único que la avanza incrementalmente, y su drain publica con
    // CAS: si este clear corre a mitad de un drenaje, el CAS falla y la acción
    // obsoleta se descarta en vez de reescribir una cabeza vieja que «resucitaría»
    // un StopAtBoundary o un StemSet de la pista anterior en el bloque siguiente.
    pendingHead.store(pendingTail.load(std::memory_order_acquire), std::memory_order_release);
    stopAtBoundary.store(false);
    startAtBoundary.store(false);
    boundaryStopFired.store(false);
}

int DeckPlayer::getPendingCount() const
{
    const int head = pendingHead.load(std::memory_order_acquire);
    const int tail = pendingTail.load(std::memory_order_acquire);
    return (tail - head + pendingCapacity) % pendingCapacity;
}

void DeckPlayer::setStemGainDeferred(int stemIndex, float gain, double atSec)
{
    PendingAction action;
    action.type = PendingAction::Type::StemSet;
    action.stemIndex = stemIndex;
    action.stemGain = juce::jlimit(0.0f, 1.5f, gain);
    action.targetSec = atSec;
    enqueuePendingAction(action);
}

void DeckPlayer::drainPendingActions()
{
    const double pos = getPosition();
    for (;;)
    {
        const int head = pendingHead.load(std::memory_order_acquire);
        if (head == pendingTail.load(std::memory_order_acquire))
            return;

        const PendingAction& next = pendingActions[(size_t)head];
        if (pos + 1e-6 < next.targetSec)
            return;

        const PendingAction action = next;
        // A2: publicar con CAS. clearPendingActions() salta la cabeza a la cola;
        // si eso ocurre entre la lectura de `head` y esta publicación, un store
        // normal la pisaría con head+1 (valor viejo) y el bucle siguiente vería
        // la cola "no vacía" y ejecutaría la acción de la pista anterior.
        int expected = head;
        if (!pendingHead.compare_exchange_strong(expected, (head + 1) % pendingCapacity,
                                                 std::memory_order_acq_rel,
                                                 std::memory_order_acquire))
            return; // hubo un clear: la cola quedó vacía y esta acción se descarta

        switch (action.type)
        {
            case PendingAction::Type::JumpSection:
                if (action.targetSec > 0.0)
                    setPosition(action.targetSec, false);
                break;
            case PendingAction::Type::LoopSection:
                if (action.endSec > action.targetSec)
                    setLoop(action.targetSec, action.endSec - action.targetSec, true);
                break;
            case PendingAction::Type::StopAtBoundary:
                stopAtBoundary.store(false);
                boundaryStopFired.store(true);
                pause();
                break;
            case PendingAction::Type::StemSet:
                if (action.stemIndex >= 0 && action.stemIndex < 4)
                    stemGain[(size_t)action.stemIndex].store(action.stemGain);
                break;
        }
    }
}

double DeckPlayer::effectiveStretcherLatencySeconds() const noexcept
{
    if (!keylock.load() || stretcher == nullptr)
        return 0.0;
    // Excluir pitchBend transitorio: processPhaseAlign() lee getPosition() para calcular
    // pitchBend (±5 %), por lo que incluirlo desplazaría outputLatency * pitchBend (~±4.5 ms)
    // de golpe e inyectaría saltos casi 4x mayores que la banda muerta de 1.2 ms.
    const double pitchRate = juce::jlimit(0.2, 2.0,
        1.0 + (double)pitchPercent.load() / 100.0);
    return stretcher->getLatencySeconds(origFileSampleRate, pitchRate);
}

double DeckPlayer::getPosition() const
{
    if (currentSampleRate <= 0.0)
        return 0.0;
    // P26: playbackPosSamples son muestras de archivo; el tiempo es sobre el
    // sample rate del archivo (trackDurationSeconds usa el mismo espacio).
    const double fileSr = origFileSampleRate > 0.0 ? origFileSampleRate : currentSampleRate;
    double pos = (double)playbackPosSamples.load() / fileSr;
    if (keylock.load() && stretcher != nullptr)
        pos -= effectiveStretcherLatencySeconds();
    if (pos < 0.0) pos = 0.0;
    return pos;
}

double DeckPlayer::getBeatPhase() const
{
    // P28: fase sobre el grid del archivo (file-time), igual que beatInterval.
    double bpm = originalBpm.load();
    if (bpm <= 0.0)
        bpm = getBpm();
    if (bpm <= 0.0) bpm = 120.0;
    double interval = 60.0 / bpm;
    if (interval <= 0.0) interval = 0.5;
    double offset = firstBeatOffsetSeconds.load();
    double pos = getPosition();
    double phase = std::fmod(pos - offset, interval);
    if (phase < 0.0) phase += interval;
    return phase / interval;
}

void DeckPlayer::seekRelative(double deltaSeconds, bool userInitiated)
{
    double cur = getPosition();
    double target = cur + deltaSeconds;
    double maxDur = trackDurationSeconds.load();
    if (maxDur > 0.0)
        target = juce::jlimit(0.0, maxDur, target);
    else
        target = juce::jmax(0.0, target);
    setPosition(target, userInitiated);
}

void DeckPlayer::setPitchPercent(float percent)
{
    float range = pitchRange.load();
    float clamped = juce::jlimit(-range, range, percent);
    pitchClamped.store(std::abs(percent - clamped) > 1e-6f);
    pitchPercent.store(clamped);
    currentBpm.store(originalBpm.load() * (1.0 + (double)clamped / 100.0));
    updatePlaybackSpeed();
}

void DeckPlayer::setPitchBend(float bend)
{
    pitchBend.store(bend);
    updatePlaybackSpeed();
}

void DeckPlayer::updatePlaybackSpeed()
{
    // B1: solo publica el aviso. pitchPercent, pitchBend, keylock,
    // keyShiftSemitones y rateFactor ya son atómicos, así que no hay estado que
    // copiar: lo que cambia es QUÉ hilo aplica el ratio. Este método lo llaman
    // el hilo MIDI (pitch bend, keylock desde la UI) y el hilo de audio
    // (endScratch, phase-align) sin el lock del deck; loadFile() reemplaza
    // resamplingSource bajo ese lock, y desreferenciar el unique_ptr viejo ahí
    // era un uso tras free. El cálculo vive en applyPlaybackSpeed().
    speedApplyPending.store(true, std::memory_order_release);
}

void DeckPlayer::applyPlaybackSpeed()
{
    // B1: requiere `lock` tomado (getNextAudioBlock con try-lock, loadFile y
    // prepareToPlay con lock completo).
    // 0% pitch = ratio 1.0; +8% pitch = ratio 1.08; -8% pitch = ratio 0.92
    float totalSpeed = 1.0f + (pitchPercent.load() / 100.0f) + pitchBend.load();
    totalSpeed = juce::jlimit(0.2f, 2.0f, totalSpeed);

    // P20: Key Shift — factor de transposición (±6 semitonos máx.)
    const int st = keyShiftSemitones.load();
    const double shift = std::pow(2.0, (double)st / 12.0);

    if (keylock.load())
    {
        // Key Lock: el tempo lo maneja el stretch, el resampler queda neutro.
        // La transposición la aplica el stretcher (no altera el tempo).
        stretcher->setTempoRate((double)totalSpeed);
        stretcher->setInputRateFactor(rateFactor.load()); // P26
        // P31: el stretcher corre al rate del dispositivo pero recibe muestras
        // al rate del archivo; inputRateFactor corrige el tempo, no el tono. El
        // tono queda desplazado deviceRate/fileRate y se cancela con un transpose
        // de 12*log2(fileRate/deviceRate) semitonos (= 12*log2(rateFactor)).
        const double ratePitchCorrection = 12.0 * std::log2(rateFactor.load());
        stretcher->setTransposeSemitones((double)st + ratePitchCorrection);
        if (resamplingSource != nullptr)
            resamplingSource->setResamplingRatio(1.0);
    }
    else if (resamplingSource != nullptr)
    {
        // Sin Key Lock la transposición va por resample: cambia pitch y tempo
        // a la vez (comportamiento clásico de giradiscos). P26: el factor
        // file→device corrige el tempo si el archivo no está al rate del device.
        resamplingSource->setResamplingRatio((double)totalSpeed * shift * rateFactor.load());
    }
}

void DeckPlayer::updateRateFactor()
{
    const double dev = currentSampleRate > 0.0 ? currentSampleRate : 44100.0;
    const double file = origFileSampleRate > 0.0 ? origFileSampleRate : 44100.0;
    rateFactor.store(juce::jlimit(0.25, 4.0, file / dev));
}

// ---------------- P22: stems ----------------

void DeckPlayer::publishVocalActivity(std::vector<float>&& activity)
{
    if (activity.size() != (size_t)vocalActivityPoints)
        return;
    // F3: persistir primero; la próxima carga pinta la línea sin recalcular.
    if (currentFile.existsAsFile())
        LibraryCacheManager::getInstance().updateVocalActivity(currentFile, activity, vocalActivityVersion);
    vocalActivity = std::move(activity);
    vocalActivityReady.store(true);
    // F6: la primera voz mejora el cue "4 compases antes".
    recomputeAutoCues();
}

void DeckPlayer::cancelAndReleaseStems()
{
    stemJobGeneration.fetch_add(1, std::memory_order_acq_rel);
    stemsInRam.store(false, std::memory_order_release);
    stemsFullDone.store(false, std::memory_order_release);
    stemsFailed.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> elk(stemErrorMutex);
        stemLastError.clear();
    }
    stemsActive.store(false, std::memory_order_release);
    stemCursorCovered.store(false, std::memory_order_release);
    stemSplitsDoneCount.store(0, std::memory_order_release);
    stemTotalSplits.store(0, std::memory_order_release);
    stemTotalSamples44.store(0, std::memory_order_release);
    stemRequestedFlag.store(false, std::memory_order_relaxed);
    diagPlaybackSample.store(0, std::memory_order_relaxed);
    diagStemSample44.store(0.0, std::memory_order_relaxed);
    diagSplitIdx.store(-1, std::memory_order_relaxed);
    diagSplitIsDone.store(false, std::memory_order_relaxed);
    diagStemsMixValue.store(0.0f, std::memory_order_relaxed);
    diagBypassReason.store(static_cast<uint8_t>(StemBypassReason::NotRequested), std::memory_order_relaxed);
    diagRmsOriginal.store(0.0f, std::memory_order_relaxed);
    diagRmsDeckOut.store(0.0f, std::memory_order_relaxed);
    lastStemStartSec = -1.0;

    if (stemLiveDeckBit >= 0 && stemLiveDeckBit <= 1)
        StemSeparationService::getInstance().cancelDeckJob(stemLiveDeckBit, true);

    for (auto& buf : stemBuffers)
        buf.clear();
    stemSplitDone.reset();
    stems4RamBytes.store(0, std::memory_order_relaxed);
}

bool DeckPlayer::isStemsCursorCovered() const noexcept
{
    if (!stemsInRam.load(std::memory_order_acquire) || stemSplitDone == nullptr)
        return false;
    const int numSp = stemTotalSplits.load(std::memory_order_acquire);
    if (numSp <= 0)
        return false;
    const double curSec = seekPending.load() ? seekTargetSec.load() : getPosition();
    const juce::int64 cur44 = juce::jmax((juce::int64) 0, (juce::int64) std::llround(curSec * 44100.0));
    const int spIdx = juce::jlimit(0, numSp - 1, (int) (cur44 / SpleeterStemEngine::kSplitSamples));
    return stemSplitDone[(size_t) spIdx].load(std::memory_order_acquire) != 0;
}

DeckPlayer::ActiveStemStage DeckPlayer::getActiveStemStage() const noexcept
{
    if (!loaded.load())
        return ActiveStemStage::Off;
    if (stemsFailed.load(std::memory_order_acquire))
        return ActiveStemStage::Error;
    if (stemsFullDone.load(std::memory_order_acquire))
        return ActiveStemStage::Ready;
    if (stemsInRam.load(std::memory_order_acquire)
        && (stemsActive.load(std::memory_order_acquire)
            || eqStemUiActive.load(std::memory_order_relaxed)
            || filterVocalUiActive.load(std::memory_order_relaxed)))
        return ActiveStemStage::Separating;
    return ActiveStemStage::Off;
}

juce::String DeckPlayer::getStemErrorText() const
{
    std::lock_guard<std::mutex> elk(stemErrorMutex);
    return stemLastError;
}

void DeckPlayer::getFourStemStreamProgress(int& doneOut, int& totalOut) const noexcept
{
    doneOut = stemSplitsDoneCount.load(std::memory_order_relaxed);
    totalOut = stemTotalSplits.load(std::memory_order_relaxed);
}

void DeckPlayer::setEqStemUiActive(bool on) noexcept
{
    eqStemUiActive.store(on, std::memory_order_relaxed);
}

void DeckPlayer::setFilterVocalUiActive(bool on) noexcept
{
    filterVocalUiActive.store(on, std::memory_order_relaxed);
}

const char* DeckPlayer::stemBypassReasonName(StemBypassReason r) noexcept
{
    switch (r)
    {
        case StemBypassReason::NotRequested:     return "NOT_REQUESTED";
        case StemBypassReason::KnobsNeutral:     return "KNOBS_NEUTRAL";
        case StemBypassReason::BufferNull:       return "BUFFER_NULL";
        case StemBypassReason::SplitNotDone:     return "SPLIT_NOT_DONE";
        case StemBypassReason::IndexOutOfRange:  return "INDEX_OUT_OF_RANGE";
        case StemBypassReason::MixSmootherZero:  return "MIX_SMOOTHER_ZERO";
        case StemBypassReason::StretcherBypass:  return "STRETCHER_BYPASS";
        case StemBypassReason::NoneStemsApplied: return "NONE_STEMS_APPLIED";
        default:                                 return "NOT_REQUESTED";
    }
}

DeckPlayer::StemDiagSnapshot DeckPlayer::getStemDiagSnapshot() const noexcept
{
    StemDiagSnapshot s;
    s.loaded = loaded.load(std::memory_order_relaxed);
    s.playing = playing.load(std::memory_order_relaxed);
    s.eqStemMode = eqStemUiActive.load(std::memory_order_relaxed);
    s.filterVocalMode = filterVocalUiActive.load(std::memory_order_relaxed);
    s.hihatGain = stemEqGain[0].load(std::memory_order_relaxed);
    s.meloGain = stemEqGain[1].load(std::memory_order_relaxed);
    s.kickGain = stemEqGain[2].load(std::memory_order_relaxed);
    s.vocalsBalance = vocalStemBalance.load(std::memory_order_relaxed);
    s.automixVocGain = automixVocalGain.load(std::memory_order_relaxed);
    s.stemBufferAllocated = stemsInRam.load(std::memory_order_acquire) && stemSplitDone != nullptr;
    s.splitsDone = stemSplitsDoneCount.load(std::memory_order_relaxed);
    s.splitsTotal = stemTotalSplits.load(std::memory_order_relaxed);
    s.playbackSample = diagPlaybackSample.load(std::memory_order_relaxed);
    s.stemSample44 = diagStemSample44.load(std::memory_order_relaxed);
    s.splitIdx = diagSplitIdx.load(std::memory_order_relaxed);
    s.splitIsDone = diagSplitIsDone.load(std::memory_order_relaxed);
    s.stemsMixValue = diagStemsMixValue.load(std::memory_order_relaxed);
    s.bypassReason = static_cast<StemBypassReason>(diagBypassReason.load(std::memory_order_relaxed));
    s.rmsOriginal = diagRmsOriginal.load(std::memory_order_relaxed);
    s.rmsDeckOut = diagRmsDeckOut.load(std::memory_order_relaxed);
    return s;
}

void DeckPlayer::setStemsActive(bool on)
{
    if (!on)
    {
        stemsActive.store(false, std::memory_order_release);
        return;
    }
    if (stemsInRam.load(std::memory_order_acquire))
        stemsActive.store(true, std::memory_order_release);
    else
        requestStemsSeparation("set_stems_active", true);
}

bool DeckPlayer::requestStemsSeparation(const juce::String& triggerReason, bool activateMaster)
{
    juce::ignoreUnused(triggerReason);
    if (stemLiveDeckBit < 0 || stemLiveDeckBit > 1 || !loaded.load() || !stemsModelOk.load())
        return false;
    stemRequestedFlag.store(true, std::memory_order_relaxed);
    const double durSec = trackDurationSeconds.load();
    if (durSec <= 0.0 || durSec > (double) kMaxStemTrackSeconds)
        return false;

    if (stemsInRam.load(std::memory_order_acquire))
    {
        if (activateMaster)
            stemsActive.store(true, std::memory_order_release);
        return true;
    }

    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm != nullptr && !mm->isThisTheMessageThread())
    {
        juce::MessageManager::callAsync([this, triggerReason, activateMaster]()
        {
            requestStemsSeparation(triggerReason, activateMaster);
        });
        return true;
    }

    if (stemsInRam.load(std::memory_order_acquire))
    {
        if (activateMaster)
            stemsActive.store(true, std::memory_order_release);
        return true;
    }

    const int bufCap44 = juce::jlimit(1, kMaxStemTrackSeconds * 44100 + 8192,
                                      (int) std::ceil(durSec * 44100.0) + 8192);
    const int maxFrames = (SpleeterStemEngine::kPad + bufCap44 + SpleeterStemEngine::kHop - 1)
                        / SpleeterStemEngine::kHop;
    const int numSplitSlots = (maxFrames + SpleeterStemEngine::kSplitFrames - 1)
                            / SpleeterStemEngine::kSplitFrames;

    const juce::uint64 gen = stemJobGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    stemsFailed.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> elk(stemErrorMutex);
        stemLastError.clear();
    }
    const juce::File fileToSeparate = currentFile;
    if (!fileToSeparate.existsAsFile())
    {
        {
            std::lock_guard<std::mutex> elk(stemErrorMutex);
            stemLastError = "Archivo no encontrado: " + fileToSeparate.getFullPathName();
        }
        stemsFailed.store(true, std::memory_order_release);
        return false;
    }

    size_t ramBytes = 0;
    for (auto& buf : stemBuffers)
    {
        buf.allocate(bufCap44);
        ramBytes += buf.bytesAllocated();
    }
    stemSplitDone = std::make_unique<std::atomic<uint8_t>[]>((size_t) juce::jmax(1, numSplitSlots));
    for (int i = 0; i < numSplitSlots; ++i)
        stemSplitDone[(size_t) i].store(0, std::memory_order_relaxed);

    stemTotalSamples44.store(bufCap44, std::memory_order_release);
    stemTotalSplits.store(numSplitSlots, std::memory_order_release);
    stemSplitsDoneCount.store(0, std::memory_order_release);
    stemsFullDone.store(false, std::memory_order_release);
    stems4RamBytes.store(ramBytes, std::memory_order_relaxed);
    stemsInRam.store(true, std::memory_order_release);
    if (activateMaster)
        stemsActive.store(true, std::memory_order_release);

    const double cursorSec = seekPending.load() ? seekTargetSec.load() : getPosition();
    auto shared = analysis;
    const int trackGen = shared != nullptr ? shared->generation.load() : 0;

    StemSeparationService::RamJobRequest req;
    req.deckIndex = stemLiveDeckBit;
    req.generation = gen;
    req.audioFile = fileToSeparate;
    req.initialCursorSeconds = juce::jmax(0.0, cursorSec);
    req.isCursorCovered = [this]() -> bool { return isStemsCursorCovered(); };
    req.isDeckPlaying = [this]() -> bool { return playing.load(std::memory_order_relaxed); };
    req.isStillRelevant = [this, shared, trackGen, gen]() -> bool
    {
        return shared != nullptr && shared->alive.load()
            && shared->generation.load() == trackGen
            && stemJobGeneration.load(std::memory_order_acquire) == gen
            && stemsInRam.load(std::memory_order_acquire);
    };
    req.onBlockReady = [this, shared, trackGen, gen, bufCap44, numSplitSlots](
        int splitIndex, int totalSplits,
        int startSample, int endSample,
        const std::array<const float*, 4>& stemL,
        const std::array<const float*, 4>& stemR,
        int blockLen, double /*splitMs*/)
    {
        juce::ignoreUnused(blockLen);
        if (shared == nullptr || !shared->alive.load()
            || shared->generation.load() != trackGen
            || stemJobGeneration.load(std::memory_order_acquire) != gen
            || !stemsInRam.load(std::memory_order_acquire))
            return;

        if (startSample >= bufCap44 || endSample <= 0)
            return;

        const int clampedStart = juce::jmax(0, startSample);
        const int clampedEnd = juce::jmin(bufCap44, endSample);
        const int copyCount = clampedEnd - clampedStart;
        if (copyCount <= 0)
            return;

        const int srcOffset = clampedStart - startSample;
        for (int idx = 0; idx < 4; ++idx)
            stemBuffers[(size_t) idx].copyFloatChunk(stemL[(size_t) idx] + srcOffset,
                                                     stemR[(size_t) idx] + srcOffset,
                                                     clampedStart, copyCount);

        if (startSample == splitIndex * SpleeterStemEngine::kSplitSamples
            && splitIndex >= 0 && splitIndex < numSplitSlots)
        {
            const int validSplits = juce::jlimit(1, numSplitSlots, totalSplits);
            stemTotalSplits.store(validSplits, std::memory_order_relaxed);
            if (stemSplitDone[(size_t) splitIndex].exchange(1, std::memory_order_release) == 0)
            {
                const int doneNow = stemSplitsDoneCount.fetch_add(1, std::memory_order_acq_rel) + 1;
                if (doneNow >= validSplits)
                    stemsFullDone.store(true, std::memory_order_release);
            }
        }
    };
    req.onFinished = [this, shared, trackGen, gen](bool ok, const juce::String& err)
    {
        if (shared == nullptr || !shared->alive.load()
            || shared->generation.load() != trackGen
            || stemJobGeneration.load(std::memory_order_acquire) != gen)
            return;

        if (!ok)
        {
            if (err != "cancelled")
            {
                {
                    std::lock_guard<std::mutex> elk(stemErrorMutex);
                    stemLastError = err.isNotEmpty() ? err : "Error decodificando archivo de audio";
                }
                stemsFailed.store(true, std::memory_order_release);
                diagBypassReason.store(static_cast<uint8_t>(StemBypassReason::BufferNull), std::memory_order_relaxed);
            }

            stemsInRam.store(false, std::memory_order_release);
            stemsFullDone.store(false, std::memory_order_release);
            stemsActive.store(false, std::memory_order_release);
            stemCursorCovered.store(false, std::memory_order_release);
            stemSplitsDoneCount.store(0, std::memory_order_release);
            stemTotalSplits.store(0, std::memory_order_release);
            stemTotalSamples44.store(0, std::memory_order_release);
            stemRequestedFlag.store(false, std::memory_order_relaxed);
            diagSplitIdx.store(-1, std::memory_order_relaxed);
            diagSplitIsDone.store(false, std::memory_order_relaxed);
            diagStemsMixValue.store(0.0f, std::memory_order_relaxed);

            std::array<disc::stems::Int16StereoStem, 4> toFree;
            std::unique_ptr<std::atomic<uint8_t>[]> doneToFree;
            {
                const juce::ScopedLock sl(lock);
                for (int idx = 0; idx < 4; ++idx)
                    toFree[(size_t) idx] = std::move(stemBuffers[(size_t) idx]);
                doneToFree = std::move(stemSplitDone);
            }
            for (auto& buf : toFree)
                buf.clear();
            doneToFree.reset();
            stems4RamBytes.store(0, std::memory_order_relaxed);
            return;
        }

        stemsFailed.store(false, std::memory_order_release);
        stemsFullDone.store(true, std::memory_order_release);
        if (!vocalActivityReady.load() && stemsInRam.load(std::memory_order_acquire))
        {
            auto env = vocalActivityFromStem(stemBuffers[0]);
            if (!env.empty())
                publishVocalActivity(std::move(env));
        }
    };

    StemSeparationService::getInstance().requestDeckSeparation(std::move(req));
    return true;
}

void DeckPlayer::ensureStemEqControlActive(const juce::String& triggerReason)
{
    if (!loaded.load())
        return;
    eqStemUiActive.store(true, std::memory_order_relaxed);
    requestStemsSeparation(triggerReason, true);
}

void DeckPlayer::applyVocalKnobControl(float balance)
{
    setVocalStemBalance(balance);
    if (std::abs(balance) <= 0.02f || !loaded.load())
        return;
    requestStemsSeparation("vocals_knob", true);
}

void DeckPlayer::toggleStemsMaster()
{
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr)
        return;
    if (!mm->isThisTheMessageThread())
    {
        juce::MessageManager::callAsync([this]() { toggleStemsMaster(); });
        return;
    }

    if (stemsInRam.load(std::memory_order_acquire))
        setStemsActive(!stemsActive.load(std::memory_order_acquire));
    else
        requestStemsSeparation("master_toggle", true);
}

void DeckPlayer::ensureStemsRequestedOnPad()
{
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr)
        return;
    if (!mm->isThisTheMessageThread())
    {
        juce::MessageManager::callAsync([this]() { ensureStemsRequestedOnPad(); });
        return;
    }

    if (!loaded.load())
        return;
    requestStemsSeparation("pad", true);
}

void DeckPlayer::setHotCue(int index, double positionSeconds)
{
    if (index >= 0 && index < numHotCues)
    {
        // P28: cuantizar al beat más cercano del grid del archivo si hay BPM.
        // Si no hay BPM (currentBpm/originalBpm en 0) la posición queda cruda.
        if (originalBpm.load() > 0.0)
        {
            positionSeconds = quantizedBeatPos(positionSeconds, getFirstBeatOffset(),
                                               60.0 / originalBpm.load(), 0.0);
            positionSeconds = juce::jlimit(0.0, juce::jmax(0.0, getLengthInSeconds()),
                                           positionSeconds);
        }
        auto uIdx = static_cast<size_t>(index);
        hotCues[uIdx].store(positionSeconds);
        hotCuesActive[uIdx].store(true);
        // F6: guardar un cue manual desactiva Magic (el usuario toma control).
        if (magicOn.exchange(false))
            persistAutoCues();
    }
}

void DeckPlayer::jumpToHotCue(int index)
{
    if (index >= 0 && index < numHotCues)
    {
        const double position = getHotCue(index);
        if (hasHotCue(index) && position > 0.0)
        {
            setPosition(position);
            play();
        }
    }
}

void DeckPlayer::clearHotCue(int index)
{
    if (index >= 0 && index < numHotCues)
    {
        auto uIdx = static_cast<size_t>(index);
        hotCuesActive[uIdx].store(false);
        // F6: borrar un cue manual también desactiva Magic.
        if (magicOn.exchange(false))
            persistAutoCues();
    }
}

bool DeckPlayer::hasHotCue(int index) const
{
    return index >= 0 && index < numHotCues && getHotCue(index) > 0.0;
}

double DeckPlayer::getHotCue(int index) const
{
    if (index < 0 || index >= numHotCues)
        return 0.0;

    const auto uIdx = static_cast<size_t>(index);
    // F6: con Magic activo manda el preset; los slots sin preset caen al cue
    // manual del usuario (comportamiento acumulativo, no destructivo).
    if (magicOn.load() && autoCuesReady.load())
    {
        const double magic = autoCues[uIdx].load();
        if (magic > 0.0)
            return magic;
    }

    return hotCuesActive[uIdx].load() ? hotCues[uIdx].load() : 0.0;
}

void DeckPlayer::setMagicCuesEnabled(bool enabled)
{
    magicOn.store(enabled);
    persistAutoCues();
}

void DeckPlayer::recomputeAutoCues()
{
    std::array<double, numHotCues> cues {};
    const double duration = getLengthInSeconds();

    if (!sections.empty() && duration > 0.0)
    {
        double bpm = getOriginalBpm();
        if (bpm <= 20.0) bpm = sectionsBpm;
        if (bpm <= 20.0) bpm = 120.0;
        const double barSec = 4.0 * 60.0 / bpm;

        const TrackSection* verse = nullptr;
        const TrackSection* drop = nullptr;
        const TrackSection* chorus = nullptr;
        const TrackSection* outro = nullptr;
        for (const auto& s : sections)
        {
            if (s.type == SectionType::Verse && verse == nullptr)       verse = &s;
            else if (s.type == SectionType::Drop && drop == nullptr)    drop = &s;
            else if (s.type == SectionType::Chorus && chorus == nullptr) chorus = &s;
            else if (s.type == SectionType::Outro)                      outro = &s;
        }

        cues[0] = sections.front().startSec;

        // Primera voz real (F3) o, sin stems, el inicio del primer verso.
        double voiceStart = -1.0;
        if (vocalActivityReady.load() && vocalActivity.size() >= 8)
        {
            for (size_t i = 0; i < vocalActivity.size(); ++i)
            {
                if (vocalActivity[i] > 0.25f)
                {
                    voiceStart = (double)i * duration / (double)vocalActivity.size();
                    break;
                }
            }
        }
        if (voiceStart < 0.0 && verse != nullptr)
            voiceStart = verse->startSec;
        if (voiceStart >= 0.0)
            cues[1] = juce::jmax(0.0, voiceStart - 4.0 * barSec);

        if (drop != nullptr)         cues[2] = drop->startSec;
        else if (chorus != nullptr)  cues[2] = chorus->startSec;

        if (outro != nullptr)
        {
            cues[3] = outro->startSec;
            cues[4] = juce::jmax(outro->startSec, outro->endSec - 8.0 * barSec);
        }
        else
        {
            cues[3] = juce::jmax(0.0, duration - 16.0 * barSec);
            cues[4] = juce::jmax(0.0, duration - 8.0 * barSec);
        }
    }

    bool any = false;
    for (size_t i = 0; i < autoCues.size(); ++i)
    {
        const double c = (cues[i] > 0.0 && cues[i] < duration) ? cues[i] : 0.0;
        autoCues[i].store(c);
        any = any || c > 0.0;
    }
    autoCuesReady.store(any);
    persistAutoCues();
}

void DeckPlayer::persistAutoCues()
{
    if (!currentFile.existsAsFile())
        return;

    std::array<double, numHotCues> cues {};
    for (size_t i = 0; i < autoCues.size(); ++i)
        cues[i] = autoCues[i].load();

    LibraryCacheManager::getInstance().updateAutoCues(currentFile, cues, autoCuesVersion, magicOn.load());
}

void DeckPlayer::setLoop(double startSeconds, double lengthSeconds, bool enabled)
{
    // Una longitud <= 0 haria que la comprobacion de fin de loop
    // (currentPos >= start + length) fuese siempre cierta y el deck re-seekearia
    // en cada bloque. Se rechaza el loop y se desactiva.
    if (lengthSeconds <= 0.0 || startSeconds < 0.0)
    {
        loopActive.store(false);
        return;
    }

    // Cuantizacion del INICIO del loop a la rejilla: si se pulsa el loop unas
    // decimas tarde, el loop nacia desplazado y habia que adelantarlo a mano en
    // cada pista. Se ajusta al beat mas cercano cuando hay grid fiable.
    double start = startSeconds;
    const double bpm = originalBpm.load();
    if (enabled && bpm > 30.0 && trackDurationSeconds.load() > 0.0)
    {
        const double beat = 60.0 / bpm;
        const double gridOffset = firstBeatOffsetSeconds.load();
        const double k = std::round((start - gridOffset) / beat);
        const double snapped = gridOffset + k * beat;

        // Solo si el ajuste es pequeno (menos de 1/4 de beat): una pulsacion
        // tardia. Asi no se mueve un loop puesto a proposito fuera del grid.
        if (std::abs(snapped - start) <= beat * 0.25 && snapped >= 0.0)
            start = snapped;
    }

    loopStartSeconds.store(start);
    loopLengthSeconds.store(lengthSeconds);
    loopActive.store(enabled);
}

void DeckPlayer::exitLoop()
{
    loopActive.store(false);
}

void DeckPlayer::phraseLoop()
{
    if (!isLoaded() || !hasSections())
        return;

    const int index = sectionIndexAt(getPosition());
    if (index < 0)
        return;

    const auto& section = sections[static_cast<size_t>(index)];
    const double start = loopStartSeconds.load();
    const double length = loopLengthSeconds.load();

    // Toggle: si el loop activo cae dentro de esta sección, se suelta.
    if (loopActive.load()
        && start >= section.startSec - 0.01
        && start + length <= section.endSec + 0.01)
    {
        exitLoop();
        return;
    }

    setLoop(section.startSec, section.endSec - section.startSec, true);
}

void DeckPlayer::phraseJump(int direction)
{
    if (direction == 0 || !isLoaded() || !hasSections())
        return;

    const int index = sectionIndexAt(getPosition());
    if (index < 0)
        return;

    const int target = index + (direction < 0 ? -1 : 1);
    if (target < 0 || target >= static_cast<int>(sections.size()))
        return;

    setPosition(sections[static_cast<size_t>(target)].startSec);
}

double DeckPlayer::quantizedBeatPos(double pos, double firstBeat, double interval, double beats)
{
    if (interval <= 0.0)
        return pos;
    const double idx = std::round((pos - firstBeat) / interval) + beats;
    return firstBeat + idx * interval;
}

double DeckPlayer::rollStartFor(double pos, double firstBeat, double interval, double beats)
{
    const double length = beats * interval;
    if (length <= 0.0)
        return pos;
    const double k = std::floor((pos - firstBeat) / length);
    return firstBeat + k * length;
}

double DeckPlayer::beatInterval() const
{
    // P28: el grid describe el ARCHIVO y las posiciones están en tiempo de
    // archivo (P26), así que el intervalo debe ser file-time (originalBpm),
    // no el BPM ajustado por pitch — con pitch ≠ 0 beat jump / roll derivaban.
    double bpm = originalBpm.load();
    if (bpm <= 0.0)
        bpm = currentBpm.load();
    if (bpm <= 0.0)
        bpm = 120.0;
    return 60.0 / bpm;
}

void DeckPlayer::jumpBeats(double beats)
{
    const double interval = beatInterval();
    if (interval <= 0.0)
        return;
    setPosition(quantizedBeatPos(getPosition(), getFirstBeatOffset(), interval, beats), true);
}

void DeckPlayer::startLoopRoll(double beats)
{
    const double interval = beatInterval();
    if (interval <= 0.0 || beats <= 0.0)
        return;
    const double start = juce::jmax(0.0, rollStartFor(getPosition(), getFirstBeatOffset(),
                                                      interval, beats));
    setLoop(start, beats * interval, true);
}

void DeckPlayer::releaseLoopRoll()
{
    if (!loopActive.load())
        return;
    const double end = loopStartSeconds.load() + loopLengthSeconds.load();
    loopActive.store(false);
    if (!slipEnabled.load())
        setPosition(end, false); // sin slip: continuar desde el fin del loop
    // con slip: el hilo de audio desengancha y retoma en la posicion virtual
}

void DeckPlayer::setGridBpm(double bpm)
{
    const double clamped = juce::jlimit(40.0, 250.0, bpm);
    gridBpmOverride.store(clamped);
    originalBpm.store(clamped);
    currentBpm.store(clamped * (1.0 + (double)pitchPercent.load() / 100.0));
    if (detectedBpm.load() > 0.0) startSectionAnalysis();
}

void DeckPlayer::setFirstBeatOffset(double seconds)
{
    const double dur = juce::jmax(0.0, trackDurationSeconds.load());
    const double clamped = juce::jlimit(0.0, dur, seconds);
    gridOffsetOverride.store(clamped);
    firstBeatOffsetSeconds.store(clamped);
    if (detectedBpm.load() > 0.0) startSectionAnalysis();
}

void DeckPlayer::resetGrid()
{
    gridBpmOverride.store(0.0);
    gridOffsetOverride.store(-1.0);
    const double bpm = detectedBpm.load();
    originalBpm.store(bpm);
    currentBpm.store(bpm * (1.0 + (double)pitchPercent.load() / 100.0));
    firstBeatOffsetSeconds.store(detectedOffsetSeconds.load());
    if (bpm > 0.0) startSectionAnalysis();
}

juce::String DeckPlayer::getTrackTitle() const
{
    const juce::ScopedLock sl(lock);
    return trackTitle;
}

juce::String DeckPlayer::getTrackArtist() const
{
    const juce::ScopedLock sl(lock);
    return trackArtist;
}

juce::String DeckPlayer::getTrackKey() const
{
    const juce::ScopedLock sl(lock);
    return trackKey;
}

juce::String DeckPlayer::getTrackCamelot() const
{
    const juce::ScopedLock sl(lock);
    return trackCamelot;
}

juce::Colour DeckPlayer::getTrackKeyColour() const
{
    const juce::ScopedLock sl(lock);
    return KeyDetector::getCamelotColour(trackKey);
}

int DeckPlayer::keySectionIndexAt(double seconds) const
{
    if (keySections.empty() || !std::isfinite(seconds)
        || seconds < keySections.front().startSec || seconds > keySections.back().endSec)
        return -1;
    const auto it = std::upper_bound(keySections.begin(), keySections.end(), seconds,
                                     [](double sec, const KeySectionResult& section) { return sec < section.startSec; });
    return static_cast<int>(std::distance(keySections.begin(), it)) - 1;
}

juce::String DeckPlayer::getDisplayKey() const
{
    const int index = keySectionIndexAt(getPosition());
    if (index >= 0)
        return keyLabel(keySections[static_cast<size_t>(index)].key);
    const juce::ScopedLock sl(lock);
    return trackKey;
}

juce::String DeckPlayer::getDisplayCamelot() const
{
    const int index = keySectionIndexAt(getPosition());
    if (index >= 0)
        return keySections[static_cast<size_t>(index)].key.camelot;
    const juce::ScopedLock sl(lock);
    return trackCamelot;
}

juce::Colour DeckPlayer::getDisplayKeyColour() const
{
    return KeyDetector::getCamelotColour(getDisplayCamelot());
}

bool DeckPlayer::isKeyModulating() const
{
    if (!keySectionsReady.load() || dominantKeySection < 0) return false;
    const int index = keySectionIndexAt(getPosition());
    if (index < 0 || index == dominantKeySection) return false;
    const auto& current = keySections[static_cast<size_t>(index)].key;
    const auto& dominant = keySections[static_cast<size_t>(dominantKeySection)].key;
    return current.camelot != dominant.camelot;
}

juce::String DeckPlayer::getDominantKey() const
{
    if (dominantKeySection < 0 || dominantKeySection >= static_cast<int>(keySections.size()))
        return {};
    return keyLabel(keySections[static_cast<size_t>(dominantKeySection)].key);
}

void DeckPlayer::computeQuickOverview(juce::AudioFormatReader* reader, size_t numPoints,
                                     std::vector<float>& low, std::vector<float>& mid,
                                     std::vector<float>& high, std::vector<float>& total)
{
    // Overview rápido: ventanas cortas repartidas por la pista. Coste
    // proporcional a numPoints (2000 lecturas de ~21 ms a 48 kHz), no a la
    // duración total: sirve para pintar algo real mientras llega el completo.
    low.assign(numPoints, 0.0f);
    mid.assign(numPoints, 0.0f);
    high.assign(numPoints, 0.0f);
    total.assign(numPoints, 0.0f);

    if (reader == nullptr || reader->lengthInSamples <= 0 || numPoints == 0)
        return;

    const int64_t totalSamples = reader->lengthInSamples;
    const int numCh = juce::jmax(1, (int)reader->numChannels);
    const int window = (int)juce::jmin<int64_t>(1024, totalSamples);
    if (window <= 0)
        return;

    juce::AudioBuffer<float> windowBuf(numCh, window);

    for (size_t p = 0; p < numPoints; ++p)
    {
        const int64_t pos = (int64_t)((double)p / (double)numPoints * (double)totalSamples);
        const int n = (int)juce::jmin<int64_t>((int64_t)window, totalSamples - pos);
        if (n <= 0 || !reader->read(&windowBuf, 0, n, pos, true, true))
            break;

        const float* left = windowBuf.getReadPointer(0);
        const float* right = (numCh > 1) ? windowBuf.getReadPointer(1) : nullptr;

        double peak = 0.0, sum = 0.0;
        for (int i = 0; i < n; ++i)
        {
            double v = std::abs((double)left[i]);
            if (right != nullptr)
                v = std::max(v, std::abs((double)right[i]));
            peak = juce::jmax(peak, v);
            sum += v;
        }
        const double avg = sum / (double)n;

        const float env = (float)juce::jlimit(0.0, 1.0, peak * 0.95);
        total[p] = env;
        low[p]   = env;
        mid[p]   = (float)juce::jlimit(0.0, 1.0, avg * 1.5);
        high[p]  = (float)juce::jlimit(0.0, 1.0, (peak - avg) * 1.25);
    }

    normaliseBand(total);
    normaliseBand(low);
    normaliseBand(mid);
    normaliseBand(high);
}

void DeckPlayer::computeFullOverview(juce::AudioFormatReader* reader, size_t numPoints,
                                     std::vector<float>& low, std::vector<float>& mid,
                                     std::vector<float>& high, std::vector<float>& total)
{
    // Alta definición (~150 pts/s, tope 90000 pts): una sola pasada secuencial.
    // Preserva el pico máximo instantáneo por bin de las 3 bandas (Low <= 200 Hz,
    // Mid 200..3000 Hz, High > 3000 Hz) junto con el pico total de envolvente.
    low.assign(numPoints, 0.0f);
    mid.assign(numPoints, 0.0f);
    high.assign(numPoints, 0.0f);
    total.assign(numPoints, 0.0f);

    if (reader == nullptr || reader->lengthInSamples <= 0 || numPoints == 0)
        return;

    const int64_t totalSamples = reader->lengthInSamples;
    const int numCh = juce::jmax(1, (int)reader->numChannels);
    const double sr = (reader->sampleRate > 100.0) ? reader->sampleRate : 44100.0;

    struct BiquadLpf
    {
        double b0 { 0.0 }, b1 { 0.0 }, b2 { 0.0 }, a1 { 0.0 }, a2 { 0.0 };
        double z1 { 0.0 }, z2 { 0.0 };

        void configure(double cutoffHz, double sampleRate) noexcept
        {
            const double fc = juce::jlimit(20.0, sampleRate * 0.45, cutoffHz);
            const double w0 = juce::MathConstants<double>::twoPi * fc / sampleRate;
            const double cosW0 = std::cos(w0);
            const double alpha = std::sin(w0) / (2.0 * 0.70710678);
            const double a0 = 1.0 + alpha;
            b0 = ((1.0 - cosW0) * 0.5) / a0;
            b1 = (1.0 - cosW0) / a0;
            b2 = b0;
            a1 = (-2.0 * cosW0) / a0;
            a2 = (1.0 - alpha) / a0;
            z1 = z2 = 0.0;
        }

        double process(double x) noexcept
        {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    BiquadLpf lpfLow;
    BiquadLpf lpfMid;
    lpfLow.configure(200.0, sr);
    lpfMid.configure(3000.0, sr);

    std::vector<float> ptTotalPeak(numPoints, 0.0f);
    std::vector<float> ptLowPeak(numPoints, 0.0f);
    std::vector<float> ptMidPeak(numPoints, 0.0f);
    std::vector<float> ptHighPeak(numPoints, 0.0f);

    constexpr int chunkSize = 65536;
    juce::AudioBuffer<float> chunkBuf(numCh, chunkSize);
    int64_t pos = 0;
    const double invTotalSamples = (totalSamples > 0) ? (static_cast<double>(numPoints) / static_cast<double>(totalSamples)) : 0.0;

    while (pos < totalSamples)
    {
        const int n = static_cast<int>(juce::jmin<int64_t>(static_cast<int64_t>(chunkSize), totalSamples - pos));
        if (!reader->read(&chunkBuf, 0, n, pos, true, true))
            break;

        const float* left = chunkBuf.getReadPointer(0);
        const float* right = (numCh > 1) ? chunkBuf.getReadPointer(1) : nullptr;

        for (int i = 0; i < n; ++i)
        {
            const double lSample = static_cast<double>(left[i]);
            const double rSample = (right != nullptr) ? static_cast<double>(right[i]) : lSample;
            const double mono = 0.5 * (lSample + rSample);
            const float absTotal = static_cast<float>(std::max(std::abs(lSample), std::abs(rSample)));

            const double lowSample = lpfLow.process(mono);
            const double lowMidSample = lpfMid.process(mono);
            const double midSample = lowMidSample - lowSample;
            const double highSample = mono - lowMidSample;

            const float absLow = static_cast<float>(std::abs(lowSample));
            const float absMid = static_cast<float>(std::abs(midSample));
            const float absHigh = static_cast<float>(std::abs(highSample));

            size_t p = static_cast<size_t>(static_cast<double>(pos + i) * invTotalSamples);
            if (p >= numPoints)
                p = numPoints - 1;

            if (absTotal > ptTotalPeak[p]) ptTotalPeak[p] = absTotal;
            if (absLow   > ptLowPeak[p])   ptLowPeak[p]   = absLow;
            if (absMid   > ptMidPeak[p])   ptMidPeak[p]   = absMid;
            if (absHigh  > ptHighPeak[p])  ptHighPeak[p]  = absHigh;
        }
        pos += n;
    }

    auto computePercentile = [](const std::vector<float>& band, double pct) -> float {
        if (band.empty())
            return 0.0f;
        std::vector<float> sorted = band;
        const size_t idx = std::min(sorted.size() - 1,
                                    static_cast<size_t>(std::floor(pct * static_cast<double>(sorted.size() - 1))));
        std::nth_element(sorted.begin(), sorted.begin() + static_cast<ptrdiff_t>(idx), sorted.end());
        return sorted[idx];
    };

    const float refTotal = juce::jmax(1e-4f, computePercentile(ptTotalPeak, 0.990));
    const float refLow   = juce::jmax(refTotal * 0.45f, computePercentile(ptLowPeak, 0.990));
    const float refMid   = juce::jmax(refTotal * 0.40f, computePercentile(ptMidPeak, 0.990));
    const float refHigh  = juce::jmax(refTotal * 0.22f, computePercentile(ptHighPeak, 0.990));

    for (size_t p = 0; p < numPoints; ++p)
    {
        total[p] = juce::jlimit(0.0f, 1.0f, ptTotalPeak[p] / refTotal);
        low[p]   = juce::jlimit(0.0f, 1.0f, ptLowPeak[p]   / refLow);
        mid[p]   = juce::jlimit(0.0f, 1.0f, ptMidPeak[p]   / refMid);
        high[p]  = juce::jlimit(0.0f, 1.0f, ptHighPeak[p]  / refHigh);
    }
}



