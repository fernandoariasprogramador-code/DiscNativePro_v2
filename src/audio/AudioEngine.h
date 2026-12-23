#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include "DeckPlayer.h"
#include "DjMixer.h"
#include "AudioRecorder.h"
#include "BroadcastService.h"
#include "SamplerBank.h"
#include "MicChannel.h"
#include "MasterLimiter.h"
#include "AutomixPhaseMath.h"

class AudioEngine : public juce::AudioIODeviceCallback,
                    public juce::ChangeListener,
                    public juce::AsyncUpdater
{
public:
    AudioEngine();
    ~AudioEngine() override;

    bool initialise();
    void shutdown();
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
    void initialiseForHeadlessTest(juce::AudioIODevice* device)
    {
        isShuttingDown.store(false);
        diskReaderThread.startThread(juce::Thread::Priority::normal);
        audioDeviceAboutToStart(device);
    }
#endif

    // AudioIODeviceCallback interface
    void audioDeviceAboutToStart(juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;
    void audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                          int numInputChannels,
                                          float* const* outputChannelData,
                                          int numOutputChannels,
                                          int numSamples,
                                          const juce::AudioIODeviceCallbackContext& context) override;

    // ChangeListener & AsyncUpdater interfaces
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void handleAsyncUpdate() override;

    // Audio device resilience & auto-recovery
    bool ensureAudioDeviceRunning();

    // Deck & Mixer access
    DeckPlayer& getDeck(int deckIndex) { return deckIndex == 0 ? deck1 : deck2; }
    // P45 (Notion #21): previsualización para el GridEditor sin bandeja.
    DeckPlayer& getPreviewDeck()      { return previewDeck; }
    void setPreviewActive(bool active) { previewActive.store(active); }
    DjMixer& getMixer()                { return djMixer; }
    SamplerBank& getSampler()          { return samplerBank; }
    juce::AudioDeviceManager& getDeviceManager() { return deviceManager; }
    juce::AudioFormatManager& getFormatManager() { return formatManager; }
    AudioRecorder& getRecorder()       { return audioRecorder; }
    BroadcastService& getBroadcastService() { return broadcastService; }
    MicChannel& getMicChannel()        { return micChannel; }
    bool isMicAvailable() const        { return micAvailable.load(std::memory_order_relaxed); }
    MasterLimiter& getMasterLimiter()  { return masterLimiter; }

    // Micrófono: setters con persistencia en settings.json (patrón loadLock).
    void setMicEnabled(bool on);
    void setMicDuckEnabled(bool on);
    void setMicGainDb(float db);
    void setMicDuckDepthDb(float db);

    // Limiter master: techo en dBFS (persistido en settings.json).
    void setMasterCeilingDb(float db);

    // Control EQ / Filter unificado para UI y MIDI: enruta a Stems EQ / VOCALS cuando el canal está en ese modo.
    void applyControlEqKnob(int deckIdx, int bandIdx, float normVal) noexcept;
    void applyControlFilterKnob(int deckIdx, float bipolarVal) noexcept;

    // Recording convenience methods
    bool toggleRecording(juce::String& outFilePath);
    bool isRecording() const { return audioRecorder.isRecording(); }
    double getRecordingDuration() const { return audioRecorder.getRecordingDurationSeconds(); }
    juce::File getRecordingDirectory() const;
    void setRecordingDirectory(const juce::File& dir);
    juce::File getDefaultRecordingDirectory() const;
    static juce::File getSettingsFile();

    // Tempo Blend & Crossfader
    void setTempoBlend(bool active);
    bool isTempoBlendActive() const { return tempoBlendActive.load(); }

    // Load Lock: impide cargar en una bandeja que esta reproduciendo.
    // Persistido en settings.json (misma clave/patron que tempoBlend).
    void setLoadLockEnabled(bool enabled);
    bool isLoadLockEnabled() const { return loadLockEnabled.load(); }

    // Autoplay al cargar: reproduce la pista al cargarla en la bandeja.
    // Persistido en settings.json; por defecto activado (true).
    void setAutoplayOnLoadEnabled(bool enabled);
    bool isAutoplayOnLoadEnabled() const { return autoplayOnLoadEnabled.load(); }
    // One-shot pitch match: deckIndex takes the current BPM of the other deck.
    // Returns false when the sync is not applicable (other deck unloaded / invalid BPM).
    bool syncDeckTo(int deckIndex);
    // Pioneer DDJ-200 Phrase Sync (SHIFT + TRANSITION FX): BPM + fase + barra de frase.
    bool phraseSyncDeckTo(int deckIndex);
    // Enganche Automático IA: activa un loop de 4 tiempos sobre una base del tema entrante.
    bool engageAiBaseLoop(int incomingDeckIndex);
    void releaseAiBaseLoop(int incomingDeckIndex);
    bool isAiBaseLoopEngaged(int deckIndex) const;
    int determineWaitingDeckIndex() const;

    // Configuración persistente de panel AI MIX & rendimiento gráfico (settings.json).
    static void getMixWindowPctSetting(int& outMinPct, int& outMaxPct);
    static void setMixWindowPctSetting(int minPct, int maxPct);
    static int getAutomixTransitionBeatsSetting(); // -1 auto, 0 = SlamCut ("Corte"), 8/16/32
    static void setAutomixTransitionBeatsSetting(int beats);
    static AutomixCrossfaderCurve getAutomixCrossfaderCurveSetting();
    static void setAutomixCrossfaderCurveSetting(AutomixCrossfaderCurve curve);
    static int getWaveformFpsSetting();            // 30 (default) o 60
    static void setWaveformFpsSetting(int fps);
    static bool getMixerEqStemModeSetting(int channelIdx);     // 0=Deck1, 1=Deck2
    static void setMixerEqStemModeSetting(int channelIdx, bool enabled);
    static bool getMixerFilterVocalModeSetting(int channelIdx); // 0=Deck1, 1=Deck2
    static void setMixerFilterVocalModeSetting(int channelIdx, bool enabled);

    void setCrossfader(float val, bool fromAutomix = false);
    void setAutomixTransitionActive(bool active) { automixTransitionActive.store(active, std::memory_order_release); }
    void setAutomixSessionActive(bool active) { automixSessionActive.store(active, std::memory_order_release); }
    bool isAutomixActive() const { return automixSessionActive.load(std::memory_order_acquire); }
    void resetAutomixManualXfOverride() { automixManualXfOverride.store(false, std::memory_order_release); }
    bool consumeAutomixManualXfOverride() { return automixManualXfOverride.exchange(false, std::memory_order_acq_rel); }
    void applyTempoBlend(float crossfaderVal);

    // P3-bis / P3-ter: matematicas puras de alineacion de fase (estaticas y testeables)
    // Error con signo entre dos fases dentro del mismo grid de beat, en [-I/2, +I/2).
    // Positivo = el master va por delante del slave (hay que acelerar el slave).
    static double wrappedPhaseError(double masterPhaseSec, double slavePhaseSec, double interval);

    // Salto minimo SIEMPRE hacia delante que deja la fase del slave sobre la del
    // master: delta = error + (error < 0 ? I : 0). Nunca negativo ni nulo.
    static double quantizedSeekDelta(double errorSec, double interval);

    // Marca el cruce de zona como pendiente; el controlador por bloque lo consume
    // y decide nudge / re-anclaje. masterDeckIndex: 0 = deck1, 1 = deck2.
    void armPhaseAlign(int masterDeckIndex, bool automixWithoutTempoBlend = false);
    void disarmPhaseAlign();
    void armAutomixPhaseLock(int masterDeckIndex, int slaveDeckIndex);
    void disarmAutomixPhaseLock();
    void startPitchGlideToZero(int deckIndex, float ratePercentPerSec = 0.75f);
    void cancelPitchGlide(int deckIndex);
    bool isPitchGlideActive(int deckIndex) const;
    double getCurrentPhaseErrorSeconds(int masterDeckIndex, int slaveDeckIndex) const;
    bool isPhaseUserOverrideActive() const { return phaseUserOverride.load(std::memory_order_acquire); }
    bool isAutomixPhaseAlignActive() const { return automixPhaseLockActive.load(std::memory_order_acquire); }
    bool isAutomixPhaseLockActive() const { return automixPhaseLockActive.load(std::memory_order_acquire); }
    int getAutomixMasterDeck() const { return automixMasterDeck.load(std::memory_order_acquire); }
    int getAutomixSlaveDeck() const { return automixSlaveDeck.load(std::memory_order_acquire); }

    // Auto-DJ Regla 2 / 4: corte seco atómico en el mismo bloque de audio (RT-safe).
    void armAtomicSlamCut(int outDeckIndex, int inDeckIndex,
                          double triggerAtOutSec, double inStartSec,
                          float targetCrossfader);
    void cancelAtomicSlamCut();
    bool consumeAtomicSlamCutCompleted();

    static double normalizeBpmTo(double bpm, double referenceBpm);

    double getSampleRate() const { return currentSampleRate; }
    int getBlockSize() const     { return currentBlockSize; }
    juce::String getAudioOutputDeviceName() const;
    juce::String getSystemDefaultOutputDeviceName() const;
    double getAudioCpuPercent() const { return deviceManager.getCpuUsage() * 100.0; }
    double getBufferBudgetUs() const
    {
        return (currentSampleRate > 0.0 && currentBlockSize > 0)
            ? (static_cast<double>(currentBlockSize) / currentSampleRate) * 1000000.0
            : (512.0 / 44100.0) * 1000000.0;
    }
    void getStemsRamBreakdownMB(double& out4StemMB, double& out2StemMB) const
    {
        constexpr double kToMB = 1.0 / (1024.0 * 1024.0);
        out4StemMB = static_cast<double>(deck1.getStems4RamBytes() + deck2.getStems4RamBytes()) * kToMB;
        out2StemMB = 0.0;
    }

    // Audio Output Channel Routing (0 = Ch 1-2, 1 = Ch 3-4)
    void setMasterChannelPair(int pair) { masterChannelPair.store(pair); }
    int getMasterChannelPair() const    { return masterChannelPair.load(); }
    void setCueChannelPair(int pair)    { cueChannelPair.store(pair); }
    int getCueChannelPair() const       { return cueChannelPair.load(); }
    int getNumActiveOutputChannels() const { return currentNumOutputChannels.load(); }
    bool is4ChannelOutputAvailable() const { return currentNumOutputChannels.load() >= 4; }
    // Salida Splitter Mono (L = Master mono, R = Cue mono) para cable splitter DDJ-200
    void setSplitMonoOutput(bool enabled);
    bool isSplitMonoOutput() const { return splitMonoOutput.load(); }

    // Pitch / Tempo Range
    void setPitchRange(float range) {
        deck1.setPitchRange(range);
        deck2.setPitchRange(range);
    }
    float getPitchRange() const { return deck1.getPitchRange(); }

private:
    juce::AudioDeviceManager deviceManager;
    juce::TimeSliceThread diskReaderThread { "DJ Disk Streaming Thread" };
    juce::AudioFormatManager formatManager;

    DeckPlayer deck1;
    DeckPlayer deck2;
    // P45 (Notion #21): deck de previsualización para editar el beat grid sin
    // cargar la pista en una bandeja. Miembro por valor como deck1/deck2: el
    // callback de audio lo consulta por flag atómico, sin punteros cruzando
    // hilos. No pasa por crossfader/EQ/recorder: monitoreo directo al master.
    DeckPlayer previewDeck;
    DjMixer djMixer;
    SamplerBank samplerBank;
    std::array<juce::uint32, 2> samplerSeekSerial {};
    AudioRecorder audioRecorder;
    BroadcastService broadcastService;
    MicChannel micChannel;
    MasterLimiter masterLimiter;
    std::atomic<bool> micAvailable { false };

    // Preallocated buffers for real-time safety (no malloc in audio callback)
    juce::AudioBuffer<float> deck1Buffer;
    juce::AudioBuffer<float> deck2Buffer;
    juce::AudioBuffer<float> masterBuffer;
    juce::AudioBuffer<float> cueBuffer;
    juce::AudioBuffer<float> previewBuffer;

    double currentSampleRate { 44100.0 };
    int currentBlockSize { 512 };
    std::atomic<int> currentNumOutputChannels { 2 };
    std::atomic<int> masterChannelPair { 0 }; // Pair 0 = Ch 1-2 (Master RCA on DDJ-SB2)
    std::atomic<int> cueChannelPair { 1 };    // Pair 1 = Ch 3-4 (Headphones on DDJ-SB2)
    std::atomic<bool> splitMonoOutput { false };
    std::array<std::atomic<bool>, 2> aiHookActive {};

    std::atomic<bool> tempoBlendActive { false };
    std::atomic<bool> previewActive { false }; // P45: deck de previsualización
    std::atomic<bool> loadLockEnabled { false };
    std::atomic<bool> autoplayOnLoadEnabled { true };
    std::atomic<float> currentCrossfaderVal { 0.0f };
    std::atomic<bool> automixTransitionActive { false };
    std::atomic<bool> automixSessionActive { false };
    std::atomic<bool> automixManualXfOverride { false };
    enum class CrossfaderZone { Deck1, Center, Deck2 };
    CrossfaderZone lastCrossfaderZone { CrossfaderZone::Center };
    mutable juce::File customRecordDir;

    // P3-ter: controlador de fase por bloque (audio thread). Sin allocs ni locks nuevos.
    enum class PhaseAlignState { Idle, Settle, Measure };
    PhaseAlignState phaseAlignState { PhaseAlignState::Idle };
    int phaseAlignMasterIndexVal { 0 };
    int phaseAlignSettleBlocks { 0 };
    int phaseAlignSeekCount { 0 };
    static constexpr int phaseAlignSettleBlocksCount = 2;
    static constexpr int phaseAlignMaxSeeks = 8;
    static constexpr double phaseAlignDriftRearmSec = 0.025; // ~25 ms para auto re-armado

    bool phaseAlignArmedFlag { false };
    bool phaseNudgeActiveFlag { false };
    float phaseAppliedNudgeVal { 0.0f }; // ultimo bend escrito por el controlador

    // Un seek manual manda: desarma la alineacion hasta el proximo armPhaseAlign
    // (cruce del crossfader al centro) o hasta reactivar Tempo Blend. Sin esto el
    // rearme por deriva volvia a alinear y arrastraba la otra bandeja al seek.
    std::atomic<bool> phaseUserOverride { false };
    std::atomic<bool> automixPhaseLockActive { false };
    std::atomic<int> automixMasterDeck { -1 };
    std::atomic<int> automixSlaveDeck { -1 };
    float automixAppliedNudgeVal { 0.0f };
    int automixSilentSeekCount { 0 };
    int automixSilentSeekSettleBlocks { 0 };
    AutomixPhaseMath::AutomixPhasePiState automixPhasePi {};
    std::array<std::atomic<bool>, 2> pitchGlideToZeroActive {};
    std::array<std::atomic<float>, 2> pitchGlideRatePerSec { { 0.75f, 0.75f } };
    juce::uint32 lastUserSeek1 { 0 };
    juce::uint32 lastUserSeek2 { 0 };

    // Auto-DJ Slam Cut atómico (lock-free, hilo de mensajes -> hilo de audio)
    std::atomic<bool> slamCutArmed { false };
    std::atomic<bool> slamCutCompleted { false };
    std::atomic<int> slamCutOutDeck { 0 };
    std::atomic<int> slamCutInDeck { 1 };
    std::atomic<double> slamCutTriggerSec { 0.0 };
    std::atomic<double> slamCutInStartSec { 0.0 };
    std::atomic<float> slamCutTargetXf { 1.0f };

    void processPhaseAlign(double blockDtSec);
    void processPitchGlides(double blockDtSec);
    void processAtomicSlamCut();

    // Abre el dispositivo por defecto intentando 2 entradas + 4 salidas (mic);
    // si el dispositivo no tiene entradas, cae a solo salida. Actualiza
    // currentNumOutputChannels y micAvailable.
    bool openDefaultAudioDevice();

    std::atomic<bool> isShuttingDown { false };
    std::atomic<bool> isRecoveringDevice { false };
    juce::String lastKnownDefaultOutputDevice;

    struct StemDiagLogger final : public juce::Timer
    {
        explicit StemDiagLogger(AudioEngine& o) : owner(o) {}
        void timerCallback() override { owner.appendStemDiagLogSnapshot(); }
        AudioEngine& owner;
    };
    StemDiagLogger stemDiagLogger { *this };
    void appendStemDiagLogSnapshot();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioEngine)
};
