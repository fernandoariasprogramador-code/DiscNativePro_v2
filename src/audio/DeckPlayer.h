#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>
#include "TrackSection.h"
#include "TrackStructureAnalyzer.h"
#include "KeyDetector.h"
#include "StemDspMath.h"
#include "../services/PerfMonitor.h"

class StretchAdapter; // PIMPL: signalsmith-stretch (pesado) no contamina los TUs que incluyen esto

class DeckPlayer : public juce::AudioSource
{
public:
    DeckPlayer(juce::AudioFormatManager& formatManager, juce::TimeSliceThread& thread);
    ~DeckPlayer() override;

    // Load/unload track from file path using disk streaming
    bool loadFile(const juce::File& audioFile);
    void unloadFile();

    // AudioSource interface
    void prepareToPlay(int samplesPerBlockExpected, double sampleRate) override;
    void releaseResources() override;
    void getNextAudioBlock(const juce::AudioSourceChannelInfo& bufferToFill) override;

    void setRenderPerfMetric(PerfMetricId id) noexcept { renderPerfMetric = id; }
    size_t getStems4RamBytes() const noexcept { return stems4RamBytes.load(std::memory_order_relaxed); }
    size_t getStemsRamBytes() const noexcept  { return stems4RamBytes.load(std::memory_order_relaxed); }

    // Transport controls
    void play();
    void pause();
    void stop();
    void triggerCue();
    void setCuePosition();

    bool isPlaying() const { return playing.load(); }
    bool isLoaded() const  { return loaded.load(); }
    void setExternalAudioActive(bool active) { externalAudioActive.store(active); }

    // Navigation & position
    // userInitiated = true cuando el salto lo pide una persona (onda, MIDI,
    // jog). El controlador de fase usa false: sus seeks no deben desarmarlo.
    void setPosition(double seconds, bool userInitiated = true);
    bool isSeekPending() const { return seekPending.load(std::memory_order_acquire); }
    juce::uint32 getUserSeekSerial() const { return userSeekSerial.load(); }
    double getPosition() const;
    double getLengthInSeconds() const { return trackDurationSeconds.load(); }

    // Beat phase (P3)
    double getFirstBeatOffset() const { return firstBeatOffsetSeconds.load(); }
    double getBeatPhase() const;
    uint64_t getCurrentFileHash() const noexcept { return currentFilePathHash.load(std::memory_order_relaxed); }

    // Tempo / Pitch
    void setPitchPercent(float percent); // -10.0 to +10.0 por defecto
    float getPitchPercent() const { return pitchPercent.load(); }
    bool isPitchClamped() const { return pitchClamped.load(); }
    void setPitchBend(float bend); // Temporary nudge (e.g. +/- 0.05)
    float getPitchBend() const { return pitchBend.load(); }
    void setPitchRange(float range) { pitchRange.store(juce::jmax(1.0f, range)); }
    float getPitchRange() const     { return pitchRange.load(); }

    // Jog wheel behavior: 0 = Vinyl (center scratch + edge bend), 1 = CDJ (bend all over)
    void setJogMode(int mode) { jogMode.store(mode == 1 ? 1 : 0); }
    int getJogMode() const    { return jogMode.load(); }

    // Key Lock / Master Tempo: pitch cambia tempo sin desafinar (default ON)
    void setKeylock(bool on) { keylock.store(on); updatePlaybackSpeed(); }
    bool isKeylock() const   { return keylock.load(); }

    // P20: Key Shift — transpone ±semitonos sin cambiar el tempo (mezcla armónica).
    // Con Key Lock ON lo aplica el stretcher; con OFF va por resample (pitch clásico).
    void setKeyShiftSemitones(int st) { keyShiftSemitones.store(juce::jlimit(-6, 6, st)); updatePlaybackSpeed(); }
    int getKeyShiftSemitones() const  { return keyShiftSemitones.load(); }

    // Stems Spleeter 4-Stems ONNX (CPU puro, 100 % en RAM, cero caché en disco).
    // Los buffers int16_t[4] viven solo mientras la pista está cargada.
    bool isStemsInRam() const noexcept  { return stemsInRam.load(std::memory_order_acquire); }
    bool isStemsReady() const noexcept  { return stemsFullDone.load(std::memory_order_acquire); }
    bool isStemsActive() const noexcept { return stemsActive.load(std::memory_order_acquire); }
    bool isStemsLoaded() const noexcept { return stemsInRam.load(std::memory_order_acquire); }
    bool isStemsCursorCovered() const noexcept;
    void setStemsActive(bool on);
    float getStemGain(int index) const
    {
        return (index >= 0 && index < 4) ? stemGain[(size_t)index].load() : 0.0f;
    }
    void setStemGain(int index, float gain)
    {
        if (index >= 0 && index < 4)
            stemGain[(size_t)index].store(juce::jlimit(0.0f, 1.5f, gain));
    }
    // Perillas continuas estilo VirtualDJ (0=HIHAT, 1=MELO, 2=KICK; rango 0.0..1.5)
    // y balance vocal bipolar (VOCALS: -1.0 instrumental, 0.0 normal, +1.0 a capella).
    void setStemEqGain(int index, float gain) noexcept
    {
        if (index >= 0 && index < 3)
            stemEqGain[(size_t)index].store(juce::jlimit(0.0f, 1.5f, gain), std::memory_order_relaxed);
    }
    float getStemEqGain(int index) const noexcept
    {
        return (index >= 0 && index < 3) ? stemEqGain[(size_t)index].load(std::memory_order_relaxed) : 1.0f;
    }
    void setVocalStemBalance(float balance) noexcept
    {
        vocalStemBalance.store(juce::jlimit(-1.0f, 1.0f, balance), std::memory_order_relaxed);
    }
    float getVocalStemBalance() const noexcept
    {
        return vocalStemBalance.load(std::memory_order_relaxed);
    }
    // Multiplicador dedicado para Vocal Kill rápido en Automix IA (aislado del slider/perilla del usuario).
    void setAutomixVocalGain(float gain) noexcept
    {
        automixVocalGain.store(juce::jlimit(0.0f, 1.0f, gain), std::memory_order_relaxed);
    }
    float getAutomixVocalGain() const noexcept
    {
        return automixVocalGain.load(std::memory_order_relaxed);
    }
    void resetStemEqControls() noexcept
    {
        for (auto& g : stemEqGain)
            g.store(1.0f, std::memory_order_relaxed);
    }
    enum class ActiveStemStage { Off, Separating, Ready, Error };
    enum class StemBypassReason : uint8_t
    {
        NotRequested = 0,
        KnobsNeutral,
        BufferNull,
        SplitNotDone,
        IndexOutOfRange,
        MixSmootherZero,
        StretcherBypass,
        NoneStemsApplied
    };
    struct StemDiagSnapshot
    {
        bool loaded { false };
        bool playing { false };
        bool eqStemMode { false };
        bool filterVocalMode { false };
        float hihatGain { 1.0f };
        float meloGain { 1.0f };
        float kickGain { 1.0f };
        float vocalsBalance { 0.0f };
        float automixVocGain { 1.0f };
        bool stemBufferAllocated { false };
        int splitsDone { 0 };
        int splitsTotal { 0 };
        juce::int64 playbackSample { 0 };
        double stemSample44 { 0.0 };
        int splitIdx { -1 };
        bool splitIsDone { false };
        float stemsMixValue { 0.0f };
        StemBypassReason bypassReason { StemBypassReason::NotRequested };
        float rmsOriginal { 0.0f };
        float rmsDeckOut { 0.0f };
    };
    static const char* stemBypassReasonName(StemBypassReason r) noexcept;
    ActiveStemStage getActiveStemStage() const noexcept;
    juce::String getStemErrorText() const;
    void getFourStemStreamProgress(int& doneOut, int& totalOut) const noexcept;
    void setEqStemUiActive(bool on) noexcept;
    void setFilterVocalUiActive(bool on) noexcept;
    bool isEqStemUiActive() const noexcept { return eqStemUiActive.load(std::memory_order_relaxed); }
    bool isFilterVocalUiActive() const noexcept { return filterVocalUiActive.load(std::memory_order_relaxed); }
    bool hasRequestedStems() const noexcept
    {
        return stemRequestedFlag.load(std::memory_order_relaxed) || stemsInRam.load(std::memory_order_acquire);
    }
    void setLiveStemDeckIndex(int idx) noexcept { stemLiveDeckBit = idx; }
    StemDiagSnapshot getStemDiagSnapshot() const noexcept;
    bool isStemsCapable() const noexcept
    {
        if (!loaded.load() || !stemsModelOk.load())
            return false;
        const double durSec = trackDurationSeconds.load();
        return durSec > 0.0 && durSec <= 900.0;
    }
    bool requestStemsSeparation(const juce::String& triggerReason = "manual", bool activateMaster = true);
    void ensureStemEqControlActive(const juce::String& triggerReason = "stem_eq_knob");
    void applyVocalKnobControl(float balance);
    bool isStemsMasterAvailable() const noexcept { return isStemsCapable(); }
    bool isStemsMasterActive() const noexcept    { return stemsActive.load(std::memory_order_acquire); }
    void toggleStemsMaster();
    void ensureStemsRequestedOnPad();
    void cancelAndReleaseStems();
    static const char* stemName(int index)
    {
        static const char* names[] = { "vocals", "drums", "bass", "other" };
        return (index >= 0 && index < 4) ? names[index] : "";
    }

    // Scratch v2: la mano es dueña de la aguja. UI publica velocidad (rev/s
    // con signo); el hilo de audio integra la posición por bloque.
    void beginScratch();
    void endScratch();
    void setScratchVelocity(float revsPerSecond) { scratchVelRevPerSec.store(revsPerSecond); }
    bool isScratching() const { return scratchTouch.load(); }

    // Hot Cues (índices 0..numHotCues-1)
    static constexpr int numHotCues = 8;

    // F1: paleta fija por índice, compartida por los pads y los marcadores de la onda.
    static juce::Colour hotCueColour(int index)
    {
        static constexpr juce::uint32 argb[numHotCues] = {
            0xffff334b, // rojo
            0xffff9f1c, // naranja
            0xfffacc15, // amarillo
            0xff22c55e, // verde
            0xff2ec4b6, // cian
            0xff3b82f6, // azul
            0xff8b5cf6, // violeta
            0xffec4899  // magenta
        };
        return juce::Colour(argb[static_cast<size_t>(juce::jlimit(0, numHotCues - 1, index))]);
    }

    void setHotCue(int index, double positionSeconds);
    void jumpToHotCue(int index);
    void clearHotCue(int index);
    bool hasHotCue(int index) const;
    double getHotCue(int index) const;

    // F6: Magic Cues. Preset automático sobre la estructura (F0/F3): Intro,
    // 4 compases antes de la primera voz, Drop, Outro y Outro-8 compases.
    // Mientras está activo, has/jump/getHotCue usan el preset; guardar o borrar
    // un cue manual lo desactiva (el usuario toma el control).
    static constexpr int autoCuesVersion = 1;
    bool isMagicCuesEnabled() const { return magicOn.load(); }
    bool hasMagicCues() const { return autoCuesReady.load(); }
    void setMagicCuesEnabled(bool enabled);
    void recomputeAutoCues();

    // Loop
    void setLoop(double startSeconds, double lengthSeconds, bool enabled);
    void exitLoop();
    bool isLooping() const { return loopActive.load(); }
    double getLoopStart() const { return loopStartSeconds.load(); }
    double getLoopLength() const { return loopLengthSeconds.load(); }

    // F5: frase = sección detectada (F0). phraseLoop arma un loop sobre la
    // sección actual (toggle si ya está activo); phraseJump salta al inicio de
    // la sección anterior (-1) o siguiente (+1).
    void phraseLoop();
    void phraseJump(int direction);

    // Performance: beat jump, loop roll momentaneo y slip mode.
    // Matematica pura (testeable sin audio): saltos/anclas cuantizadas al grid.
    static double quantizedBeatPos(double pos, double firstBeat, double interval, double beats);
    static double rollStartFor(double pos, double firstBeat, double interval, double beats);

    void jumpBeats(double beats);        // salto cuantizado al beatgrid
    void startLoopRoll(double beats);    // loop momentaneo anclado a subdivision
    void releaseLoopRoll();              // al soltar: fin del loop (o posicion virtual con slip)

    // Slip: con loop/scratch activos el track sigue avanzando en una posicion
    // virtual; al soltar, retoma donde habria estado.
    void setSlipEnabled(bool on) { slipEnabled.store(on); }
    bool isSlipEnabled() const   { return slipEnabled.load(); }

    // BPM & Beatgrid
    double getBpm() const         { return currentBpm.load(); }
    double getOriginalBpm() const { return originalBpm.load(); }
    double getBeatIntervalSeconds() const { return beatInterval(); }
    void seekRelative(double deltaSeconds, bool userInitiated = true);

    // P16: editor de beat grid. El override gana al publish (async) del
    // análisis; los valores detectados se conservan para resetGrid().
    void setGridBpm(double bpm);          // clamp 40..250, recalcula currentBpm con el pitch
    void setFirstBeatOffset(double sec);  // clamp [0, duración]
    void resetGrid();                     // vuelve a los valores detectados
    bool hasGridOverride() const { return gridBpmOverride.load() > 0.0 || gridOffsetOverride.load() >= 0.0; }
    double getDetectedBpm() const    { return detectedBpm.load(); }
    double getDetectedOffset() const { return detectedOffsetSeconds.load(); }

    // Waveform peak data (3 frequency bands + total envelope peak)
    const std::vector<float>& getPeaksLow() const   { return peaksLow; }
    const std::vector<float>& getPeaksMid() const   { return peaksMid; }
    const std::vector<float>& getPeaksHigh() const  { return peaksHigh; }
    const std::vector<float>& getPeaksTotal() const { return peaksTotal; }
    bool hasWaveformData() const { return !peaksLow.empty(); }

    // Los vectores de secciones pertenecen al hilo de mensajes, nunca al callback de audio.
    const std::vector<TrackSection>& getSections() const { return sections; }
    bool hasSections() const { return sectionsReady.load(); }
    juce::uint32 getSectionRevision() const { return sectionRevision; }
    int sectionIndexAt(double seconds) const { return ::sectionIndexAt(sections, seconds); }
    const TrackSection* getCurrentSection() const;
    const TrackSection* getNextSection() const;
    int getSectionBarsRemaining(double seconds) const;

    // Auto-DJ: análisis estructural (introType, mixInSeconds, mixOutSeconds, noMixZones, bestBassLoopSeconds).
    const TrackStructureResult& getTrackStructure() const { return trackStructure; }
    bool hasTrackStructure() const { return structureReady.load(); }
    juce::uint32 getStructureRevision() const { return structureRevision.load(); }
    double getActiveMixOutSeconds() const;
    double getMixInSeconds() const { return structureReady.load() ? trackStructure.mixInSeconds : 0.0; }
    double getBestBassLoopSeconds() const { return structureReady.load() ? trackStructure.bestBassLoopSeconds : 0.0; }
    bool isMixOutManualOverride() const { return structureReady.load() && trackStructure.mixOutManualOverride; }
    void setManualMixOutSeconds(double rawSeconds, bool quantizeToGrid = true);
    void resetManualMixOutToAuto(int minPct, int maxPct);
    void updateMixOutWindowHot(int minPct, int maxPct);

    // F7: pre-triggering. Cola SPSC de 8 acciones: se encola desde el hilo de
    // mensajes y solo se ejecuta en el hilo de audio al cruzar `targetSec`
    // (sin locks ni asignaciones en el callback).
    struct PendingAction
    {
        enum class Type { JumpSection, LoopSection, StopAtBoundary, StemSet };
        Type type { Type::JumpSection };
        double targetSec { 0.0 };
        double endSec { 0.0 };    // LoopSection: fin de la sección
        int stemIndex { -1 };     // StemSet
        float stemGain { 0.0f };  // StemSet
        int order { 0 };          // 1-based, para los badges de la UI
    };
    static constexpr int pendingCapacity = 8;
    bool enqueuePendingAction(PendingAction action);
    void clearPendingActions();
    int getPendingCount() const;
    void setStemGainDeferred(int stemIndex, float gain, double atSec);
    // F7: relevo entre decks. `boundaryStopFired` es one-shot: lo consume
    // AudioEngine en el mismo bloque para arrancar el otro deck.
    std::atomic<bool> stopAtBoundary { false };
    std::atomic<bool> startAtBoundary { false };
    std::atomic<bool> boundaryStopFired { false };

    // F2: tonalidad por tramo (modulaciones). El vector pertenece al hilo de
    // mensajes, igual que el de secciones; el callback de audio no lo toca.
    const std::vector<KeySectionResult>& getKeySections() const { return keySections; }
    bool hasKeySections() const { return keySectionsReady.load(); }
    juce::uint32 getKeySectionRevision() const { return keySectionRevision; }
    int keySectionIndexAt(double seconds) const;
    // Clave a mostrar en el deck: la del tramo actual, o la de entrada si la
    // pista aún no tiene tramos analizados.
    juce::String getDisplayKey() const;
    juce::String getDisplayCamelot() const;
    juce::Colour getDisplayKeyColour() const;
    // true si el tramo actual difiere de la tonalidad dominante de la pista.
    bool isKeyModulating() const;
    juce::String getDominantKey() const;

    // F3: envolvente de actividad vocal (0..1, buckets uniformes) para la onda.
    // Sale de los stems (4-stem en RAM o caché 2-stem); sin stems no hay línea.
    static constexpr int vocalActivityPoints = 512;
    static constexpr int vocalActivityVersion = 1;
    const std::vector<float>& getVocalActivity() const { return vocalActivity; }

    juce::String getTrackTitle() const;
    juce::String getTrackArtist() const;
    juce::String getTrackKey() const;
    juce::String getTrackCamelot() const;
    juce::Colour getTrackKeyColour() const;
    const juce::File& getCurrentFile() const { return currentFile; }

private:
    // B1: publica «el ratio cambió» y nada más. Puede llamarse desde el hilo MIDI
    // o el de UI sin el lock del deck, y loadFile() destruye resamplingSource
    // bajo ese lock: desreferenciar los sources aquí era un UAF.
    void updatePlaybackSpeed();
    // B1: aplica el ratio de verdad. Solo bajo `lock` (hilo de audio con
    // try-lock, loadFile, prepareToPlay).
    void applyPlaybackSpeed();
    void updateRateFactor();
    double beatInterval() const;

    juce::AudioFormatManager& formatManager;
    juce::TimeSliceThread& diskThread;

    juce::CriticalSection lock;

    std::unique_ptr<juce::AudioFormatReaderSource> readerSource;
    std::unique_ptr<juce::BufferingAudioSource> bufferingSource;
    std::unique_ptr<juce::ResamplingAudioSource> resamplingSource;
    std::unique_ptr<StretchAdapter> stretcher; // Key Lock (solo se usa con keylock ON)
    int numSrcChannels { 2 };
    int expectedSamplesPerBlock { 512 };

    juce::File currentFile;
    juce::String trackTitle;
    juce::String trackArtist;
    juce::String trackKey { "--" };
    juce::String trackCamelot { "--" };

    std::atomic<bool> loaded { false };
    std::atomic<bool> playing { false };
    std::atomic<bool> externalAudioActive { false };
    std::atomic<double> trackDurationSeconds { 0.0 };
    std::atomic<double> cuePositionSeconds { 0.0 };
    std::atomic<double> originalBpm { 0.0 };
    std::atomic<double> currentBpm { 0.0 };
    std::atomic<double> firstBeatOffsetSeconds { 0.0 };

    // P16: grid corregido a mano. detected* guarda lo que publicó el análisis
    // (para RESET); los overrides son lo que manda mientras estén activos.
    std::atomic<double> gridBpmOverride { 0.0 };      // 0 = sin override
    std::atomic<double> gridOffsetOverride { -1.0 };  // <0 = sin override
    std::atomic<double> detectedBpm { 0.0 };
    std::atomic<double> detectedOffsetSeconds { 0.0 };

    // Seek seguro (sin lock, sin reset en el llamante)
    std::atomic<bool> seekPending { false };
    std::atomic<double> seekTargetSec { 0.0 };
    std::atomic<juce::int64> playbackPosSamples { 0 };
    // Contador monótono de seeks pedidos por el usuario (nunca por el
    // controlador de fase). AudioEngine lo compara para desarmar la alineación.
    std::atomic<juce::uint32> userSeekSerial { 0 };

    void applyPendingSeek(double targetSec);

    // F7: cola SPSC. `pendingHead` la consume solo el hilo de audio.
    std::array<PendingAction, pendingCapacity> pendingActions {};
    std::atomic<int> pendingHead { 0 };
    std::atomic<int> pendingTail { 0 };
    void drainPendingActions();

    std::atomic<float> pitchPercent { 0.0f };
    std::atomic<float> pitchBend { 0.0f };
    std::atomic<float> pitchRange { 10.0f };
    std::atomic<bool> pitchClamped { false };
    std::atomic<int> jogMode { 0 };
    std::atomic<bool> keylock { true };
    std::atomic<int> keyShiftSemitones { 0 }; // P20: ±6 semitonos
    // B1: «hay un ratio pendiente de aplicar». Lo escribe updatePlaybackSpeed()
    // desde cualquier hilo y lo consume el hilo de audio con exchange() una vez
    // por bloque, así un bend MIDI no recalcula el resampler en cada mensaje.
    std::atomic<bool> speedApplyPending { true };

    // Scratch state (atómicos UI<>audio; anclas solo hilo de audio)
    std::atomic<bool> scratchTouch { false };
    std::atomic<float> scratchVelRevPerSec { 0.0f };
    double scratchAnchorSec { 0.0 };
    int scratchDir { 0 }; // +1 adelante, -1 atrás, 0 quieto (solo hilo de audio)
    bool scratchAnchorInit { false };

    // Scratch v3b: anillo de historial (lo último escuchado, device-rate).
    // La reversa lee de aquí: determinista, sin disco ni hilo de fondo.
    static constexpr int scratchRingSize = 768000; // ~8 s estéreo a 48 kHz (~3 MB)
    static constexpr int scratchTailSize = 128;
    static constexpr int scratchXfade = 64;
    juce::AudioBuffer<float> scratchRing;
    juce::AudioBuffer<float> scratchTail;
    int ringWritePos { 0 }; // solo hilo de audio
    int ringValid { 0 };    // samples válidos (solo hilo de audio)
    double revHead { 0.0 }; // cabeza fraccional en samples de anillo (solo hilo de audio)

    void writeScratchRing(const juce::AudioSourceChannelInfo& info);
    float readScratchRing(int ch, double pos) const;

    std::atomic<bool> loopActive { false };
    std::atomic<double> loopStartSeconds { 0.0 };
    std::atomic<double> loopLengthSeconds { 0.0 };

    // Correccion de loop: el bloque se renderiza entero y puede pasarse del
    // final del loop; esas muestras se sustituyen por las primeras del loop
    // re-renderizadas desde `start` (buffer preasignado en prepareToPlay, y
    // bandera para que la re-entrada no vuelva a corregir).
    juce::AudioBuffer<float> loopScratch;
    bool inLoopCorrection { false };
    // Muestras de archivo consumidas por muestra de salida (medida en el bloque
    // anterior): sirve para trocear el render justo en el borde del loop.
    double samplesPerOutput { 1.0 };
    // Un bloque que contiene un seek no sirve para medir el ratio: el cursor salta.
    bool seekJustApplied { false };

    // Slip mode (P15): atómicos UI<>audio; el resto es solo hilo de audio.
    std::atomic<bool> slipEnabled { false };
    std::atomic<double> slipVirtualSec { 0.0 };
    bool slipActive { false };           // slip enganchado (hilo de audio)
    juce::int64 prevReadPos { -1 };      // para medir el avance real por bloque

    std::array<std::atomic<double>, numHotCues> hotCues;
    std::array<std::atomic<bool>, numHotCues> hotCuesActive;
    // F6: preset automático y switch Magic (atómico: lo lee el hilo MIDI).
    std::array<std::atomic<double>, numHotCues> autoCues;
    std::atomic<bool> autoCuesReady { false };
    std::atomic<bool> magicOn { true };

    // Los peaks solo se escriben en el hilo de mensajes (los pintores son de
    // mensajes); el worker de análisis nunca toca estos vectores.
    std::vector<float> peaksLow;
    std::vector<float> peaksMid;
    std::vector<float> peaksHigh;
    std::vector<float> peaksTotal;
    std::vector<TrackSection> sections;
    std::atomic<bool> sectionsReady { false };
    juce::uint32 sectionRevision { 0 };
    double sectionsBpm { 0.0 };
    TrackStructureResult trackStructure;
    std::atomic<bool> structureReady { false };
    std::atomic<juce::uint32> structureRevision { 0 };

    // F2: tramos de tonalidad. dominantKeySection es el índice del tramo que más
    // tiempo cubre; es la referencia contra la que se decide si hay modulación.
    std::vector<KeySectionResult> keySections;
    std::atomic<bool> keySectionsReady { false };
    juce::uint32 keySectionRevision { 0 };
    int dominantKeySection { -1 };

    // F3: envolvente de voz. Solo se escribe en el hilo de mensajes (los
    // workers publican vía callAsync) y solo lo leen las ondas; el callback
    // de audio no la toca.
    std::vector<float> vocalActivity;
    std::atomic<bool> vocalActivityReady { false };
    void publishVocalActivity(std::vector<float>&& activity);
    // F6: guarda autoCues/magicOn en la caché de la pista actual.
    void persistAutoCues();

    // P5: análisis en segundo plano. El worker usa su propio reader (un
    // AudioFormatReader no es seguro para lectura concurrente) y publica los
    // resultados en el hilo de mensajes.
    struct AnalysisShared
    {
        std::atomic<bool> alive { true };  // el destructor lo pone a false
        std::atomic<int> generation { 0 }; // ++ en cada loadFile: descarta trabajos viejos
        std::atomic<int> sectionGeneration { 0 }; // también invalida cambios de grid
        std::atomic<int> keySectionGeneration { 0 }; // F2: descarta análisis de clave obsoletos
    };

    std::shared_ptr<AnalysisShared> analysis;

    // P22: stems en RAM. Los buffers solo se publican en el hilo de mensajes
    // Spleeter 4-Stems ONNX 100 % en RAM (int16_t a 44.1 kHz estéreo, cero disco).
    // Se asignan en MT antes de stemsInRam=true; el worker solo escribe en
    // stemBuffers y publica stemSplitDone[splitIdx] con memory_order_release.
    static constexpr int kMaxStemTrackSeconds = 900;
    std::atomic<bool> stemsModelOk { false };
    std::atomic<bool> stemsInRam { false };
    std::atomic<bool> stemsFullDone { false };
    std::atomic<bool> stemsFailed { false };
    std::atomic<bool> stemsActive { false };
    mutable std::mutex stemErrorMutex;
    juce::String stemLastError;
    std::atomic<bool> eqStemUiActive { false };
    std::atomic<bool> filterVocalUiActive { false };
    std::atomic<bool> stemRequestedFlag { false };
    std::atomic<juce::int64> diagPlaybackSample { 0 };
    std::atomic<double> diagStemSample44 { 0.0 };
    std::atomic<int> diagSplitIdx { -1 };
    std::atomic<bool> diagSplitIsDone { false };
    std::atomic<float> diagStemsMixValue { 0.0f };
    std::atomic<uint8_t> diagBypassReason { 0 };
    std::atomic<float> diagRmsOriginal { 0.0f };
    std::atomic<float> diagRmsDeckOut { 0.0f };
    double lastStemStartSec { -1.0 };
    std::array<std::atomic<float>, 4> stemGain;
    std::array<std::atomic<float>, 3> stemEqGain; // 0=HIHAT, 1=MELO, 2=KICK (neutral 1.0f)
    std::atomic<float> vocalStemBalance { 0.0f }; // -1..+1 (centro 0.0f)
    std::atomic<float> automixVocalGain { 1.0f }; // 0.0..1.0 (Automix vocal kill aislado)
    std::array<juce::LinearSmoothedValue<float>, 4> stemPadSmoother;
    std::array<juce::LinearSmoothedValue<float>, 3> stemEqSmoother;
    juce::LinearSmoothedValue<float> vocalBalVocSmoother;
    juce::LinearSmoothedValue<float> vocalBalMusSmoother;
    juce::LinearSmoothedValue<float> automixVocalSmoother;
    juce::LinearSmoothedValue<float> stemsMixSmoother;
    disc::stems::ComplementaryDrumCrossover drumCrossover;

    disc::stems::Int16StereoStem stemBuffers[4]; // [voc, drm, bas, oth] @ 44100 Hz
    std::unique_ptr<std::atomic<uint8_t>[]> stemSplitDone;
    std::atomic<int> stemTotalSamples44 { 0 };
    std::atomic<int> stemTotalSplits { 0 };
    std::atomic<int> stemSplitsDoneCount { 0 };
    std::atomic<bool> stemCursorCovered { false };
    std::atomic<size_t> stems4RamBytes { 0 };
    std::atomic<juce::uint64> stemJobGeneration { 0 };

    // P26: factor de conversión file→device (origFileSampleRate/currentSampleRate).
    std::atomic<double> rateFactor { 1.0 };

    double origFileSampleRate { 44100.0 };
    std::atomic<uint64_t> currentFilePathHash { 0 };
    double effectiveStretcherLatencySeconds() const noexcept;
    PerfMetricId renderPerfMetric { PerfMetricId::Deck1Render };
    int stemLiveDeckBit { 0 };
    static std::atomic<int> nextStemDeckBit;

    void startAnalysis(std::shared_ptr<juce::AudioFormatReader> analysisReader, int generation);
    void startSectionAnalysis(std::shared_ptr<juce::AudioFormatReader> reader = {});
    void startKeySectionAnalysis();
    static void computeQuickOverview(juce::AudioFormatReader* reader, size_t numPoints,
                                     std::vector<float>& low, std::vector<float>& mid,
                                     std::vector<float>& high, std::vector<float>& total);
    static void computeFullOverview(juce::AudioFormatReader* reader, size_t numPoints,
                                    std::vector<float>& low, std::vector<float>& mid,
                                    std::vector<float>& high, std::vector<float>& total);
    static void publishIfCurrent(const std::shared_ptr<AnalysisShared>& shared, int generation,
                                 std::function<void()> publishFn);

    double currentSampleRate { 44100.0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DeckPlayer)
};
