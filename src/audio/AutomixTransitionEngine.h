#pragma once

#include "TrackStructureAnalyzer.h"
#include "KeyDetector.h"
#include <functional>

class AudioEngine;

struct AutomixTransitionRecipe
{
    juce::String type; // "", "eq_swap_16", "eq_swap_32", "slam_cut", "intro_layer"
    bool useStems { false };
    int preferredBeats { -1 }; // -1 = auto, 0 = SlamCut ("Corte"), 8/16/32 = beats
};

struct AutomixTrackInfo
{
    double duration { 0.0 };
    double bpm { 0.0 };
    double firstBeatOffset { 0.0 };
    juce::String key;
    bool hasVocalActivity { false };
    TrackStructureResult structure;
};

enum class AutomixTransitionType
{
    EqSwap16,
    EqSwap32,
    IntroLayer,
    SlamCut
};

enum class AutomixMixPointMode
{
    MidTrack = 0,  // Mitad del tema (~40-60%, tras el primer coro)
    FullTrack = 1  // Tema completo (~65-85%, tras el último coro)
};

struct AutomixTransitionPlan
{
    AutomixTransitionType type { AutomixTransitionType::EqSwap16 };
    double mixOutSeconds { 0.0 };      // Punto de disparo en la pista saliente A
    double mixInSeconds { 0.0 };       // Punto de arranque en la pista entrante B
    double transitionBeats { 16.0 };   // Duración en beats (o 2 beats pre-echo)
    float deckAPitchPercent { 0.0f };  // Regla 4: siempre 0.0f
    float deckBPitchPercent { 0.0f };  // Ajuste calculado para B o 0.0f si forceCut
    bool forceCut { false };           // Regla 4: ajuste requerido excede ±10% (o rango del deck)
    bool useEchoTail { false };        // Regla 2: remate Echo 1/2 beat en A (2 beats antes del corte)
    bool useVocalStemDuck { false };   // Atenuar stem vocal de A durante cruce vocal
    bool valid { false };
};

/**
 * Máquina de estados de transición inteligente para Auto-DJ (Reglas 1–5).
 * Se ejecuta en el hilo de mensajes (timer) y controla el audio exclusivamente
 * a través de interfaces atómicas/lock-free de AudioEngine/DeckPlayer/DjMixer.
 */
class AutomixTransitionEngine
{
public:
    static constexpr float kMaxAutomixPitchRangePercent = 10.0f;

    explicit AutomixTransitionEngine(AudioEngine& engine);
    ~AutomixTransitionEngine();

    // Planificador determinístico puro (testeable sin hardware de audio)
    static AutomixTransitionPlan planTransition(const AutomixTrackInfo& trackA,
                                                const AutomixTrackInfo& trackB,
                                                float deckBPitchRange = kMaxAutomixPitchRangePercent,
                                                const AutomixTransitionRecipe& aiRecipe = {},
                                                AutomixMixPointMode mixPointMode = AutomixMixPointMode::MidTrack);

    // Curva coseno suave de Vocal Kill del deck saliente: llega a 0.0 en p >= 0.40 (< 0.50).
    static float computeOutgoingVocalKillGain(float progress) noexcept;

    // Persistencia de modo de mezcla Auto-DJ en settings.json ("automix.mixPointMode")
    static AutomixMixPointMode getMixPointModeSetting();
    static void setMixPointModeSetting(AutomixMixPointMode mode);

    // Inicia monitoreo de A para transicionar hacia B (precargado en inDeckIdx)
    void startMonitoring(int outDeckIdx, int inDeckIdx, const AutomixTransitionRecipe& aiRecipe = {});

    // Mantiene la sesión Automix encendida en espera armada (cola vacía o un solo plato)
    void setArmedStandby(int currentOutDeckIdx);

    // Recalcula el plan en caliente (cuando cambia slider [min%, max%] o override manual AI MIX)
    void notifyMixWindowOrOverrideChanged();

    // Dispara la transición en el siguiente downbeat disponible sin esperar a mixOutSeconds
    bool triggerMixNow();

    // Única parada explícita: apaga Automix (Idle) y restaura controles a neutro
    void stop();

    // Tick periódico desde el hilo de mensajes (~30 Hz)
    void update();
    // Variante determinista con reloj explícito en ms (para tests headless sin espera de reloj real)
    void updateAtMs(juce::uint32 nowMs);

    bool isActive() const { return state != State::Idle; }
    bool isStandby() const { return state == State::Standby; }
    bool isTransitioning() const { return state == State::PreAligning || state == State::PreEchoSlamCut || state == State::Crossfading; }
    int getOutDeckIndex() const { return outDeck; }
    int getInDeckIndex() const { return inDeck; }
    const AutomixTransitionPlan& getActivePlan() const { return activePlan; }

    std::function<void(int newActiveDeckIdx)> onTransitionComplete;
    std::function<void()> onManualCrossfaderOverride;

private:
    enum class State
    {
        Idle,
        Standby,
        MonitoringOutDeck,
        PreAligning,
        PreEchoSlamCut,
        Crossfading,
        ManualCrossfaderWait
    };

    AutomixTrackInfo buildTrackInfoForDeck(int deckIndex) const;
    void refreshPlanForMonitoring();
    void applyPreCueForIncomingDeck();
    void restoreNeutralState(int deckIdx);
    void resetTransitionRuntime(bool deactivateSession);
    void finishTransition();

    AudioEngine& audioEngine;
    State state { State::Idle };
    int outDeck { 0 };
    int inDeck { 1 };
    AutomixTransitionRecipe currentRecipe;
    AutomixTransitionPlan activePlan;

    // Estado para detectar si BPM/offset/estructura o archivos cambiaron mientras espera
    juce::File lastOutFileObserved;
    juce::File lastInFileObserved;
    double lastOutBpmObserved { 0.0 };
    double lastOutOffsetObserved { 0.0 };
    bool lastOutStructureObserved { false };
    double lastInBpmObserved { 0.0 };
    double lastInOffsetObserved { 0.0 };
    bool lastInStructureObserved { false };
    bool preCueApplied { false };
    juce::uint32 lastOutUserSeekSerial { 0 };
    juce::uint32 lastInUserSeekSerial { 0 };
    bool inDeckManualOverride { false };
    bool inDeckManualPitchOverride { false };
    float lastInPitchApplied { 0.0f };

    // Estado de la transición en curso
    juce::uint32 transitionStartMs { 0 };
    juce::uint32 preAlignStartMs { 0 };
    double preAlignTriggerSec { 0.0 };
    double transitionDurationSec { 8.0 };
    double bassSwapDownbeatSec { 0.0 };
    double bassSwapWindowSec { 0.75 };
    float startCrossfader { -1.0f };
    float targetCrossfader { 1.0f };
    bool echoArmedOnOutDeck { false };
    bool stemActivatedOnOutDeck { false };
    bool automixStemPrewarmRequested { false };
};
