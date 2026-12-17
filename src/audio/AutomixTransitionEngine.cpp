#include "AutomixTransitionEngine.h"
#include "AudioEngine.h"
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include <algorithm>
#include <cmath>

namespace
{
bool trackHasStrongVocals(const DeckPlayer& deck, const CachedTrackMetadata* meta)
{
    const auto& activity = deck.getVocalActivity();
    const std::vector<float>* src = !activity.empty() ? &activity : (meta != nullptr ? &meta->vocalActivity : nullptr);
    if (src == nullptr || src->empty())
        return false;

    int activeCount = 0;
    for (float v : *src)
    {
        if (v >= 0.35f)
            ++activeCount;
    }
    return static_cast<double>(activeCount) / static_cast<double>(src->size()) >= 0.12;
}
} // namespace

AutomixMixPointMode AutomixTransitionEngine::getMixPointModeSetting()
{
    const auto file = AudioEngine::getSettingsFile();
    if (!file.existsAsFile())
        return AutomixMixPointMode::MidTrack;

    const auto parsed = juce::JSON::parse(file);
    if (!parsed.isObject())
        return AutomixMixPointMode::MidTrack;

    const auto modeStr = parsed.getProperty("automix.mixPointMode", "mid").toString().toLowerCase().trim();
    if (modeStr == "full")
        return AutomixMixPointMode::FullTrack;
    return AutomixMixPointMode::MidTrack;
}

void AutomixTransitionEngine::setMixPointModeSetting(AutomixMixPointMode mode)
{
    const auto file = AudioEngine::getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("automix.mixPointMode",
                         mode == AutomixMixPointMode::FullTrack ? "full" : "mid");

    file.replaceWithText(juce::JSON::toString(json));
}

AutomixTransitionEngine::AutomixTransitionEngine(AudioEngine& engine)
    : audioEngine(engine)
{
}

AutomixTransitionEngine::~AutomixTransitionEngine()
{
    stop();
}

AutomixTrackInfo AutomixTransitionEngine::buildTrackInfoForDeck(int deckIndex) const
{
    AutomixTrackInfo info;
    const auto& deck = audioEngine.getDeck(deckIndex);
    if (!deck.isLoaded())
        return info;

    info.duration = deck.getLengthInSeconds();
    info.bpm = deck.getOriginalBpm();
    info.firstBeatOffset = deck.getFirstBeatOffset();
    info.key = deck.getTrackCamelot();
    if (info.key.isEmpty() || info.key == "--")
        info.key = deck.getTrackKey();

    CachedTrackMetadata meta;
    bool haveMeta = false;
    const auto file = deck.getCurrentFile();
    if (file.existsAsFile())
    {
        haveMeta = PortableCacheManager::getInstance().getTrack(file, meta);
        if (!haveMeta)
            haveMeta = LibraryCacheManager::getInstance().getTrack(file, meta);
    }

    if (deck.hasTrackStructure())
    {
        info.structure = deck.getTrackStructure();
    }
    else if (haveMeta && meta.analysisVersion == TrackStructureAnalyzer::version)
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
        if (isValidTrackStructure(restored, info.duration))
            info.structure = std::move(restored);
    }

    info.hasVocalActivity = trackHasStrongVocals(deck, haveMeta ? &meta : nullptr);
    return info;
}

void AutomixTransitionEngine::startMonitoring(int outDeckIdx, int inDeckIdx, const AutomixTransitionRecipe& aiRecipe)
{
    stop();

    outDeck = juce::jlimit(0, 1, outDeckIdx);
    inDeck = (outDeck == 0) ? 1 : 0;
    juce::ignoreUnused(inDeckIdx);
    currentRecipe = aiRecipe;

    // Regla 4: desactivar Tempo Blend para proteger el BPM de A
    audioEngine.setTempoBlend(false);
    audioEngine.getDeck(outDeck).setPitchPercent(0.0f);

    lastInBpmObserved = 0.0;
    lastInStructureObserved = false;
    preCueApplied = false;
    echoArmedOnOutDeck = false;
    stemActivatedOnOutDeck = false;

    state = State::MonitoringOutDeck;
    refreshPlanForMonitoring();
}

void AutomixTransitionEngine::stop()
{
    audioEngine.cancelAtomicSlamCut();
    audioEngine.disarmPhaseAlign();

    if (state != State::Idle)
    {
        restoreNeutralState(0);
        restoreNeutralState(1);
    }

    state = State::Idle;
    activePlan = AutomixTransitionPlan{};
    echoArmedOnOutDeck = false;
    stemActivatedOnOutDeck = false;
    preCueApplied = false;
}

void AutomixTransitionEngine::refreshPlanForMonitoring()
{
    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);
    if (!deckA.isLoaded() || !deckB.isLoaded())
        return;

    const auto infoA = buildTrackInfoForDeck(outDeck);
    const auto infoB = buildTrackInfoForDeck(inDeck);
    auto recipe = currentRecipe;
    recipe.preferredBeats = AudioEngine::getAutomixTransitionBeatsSetting();
    activePlan = planTransition(infoA, infoB, deckB.getPitchRange(), recipe, getMixPointModeSetting());

    lastInBpmObserved = deckB.getOriginalBpm();
    lastInStructureObserved = deckB.hasTrackStructure();

    // Regla 4: proteger velocidad de A; preparar pitch + KeyLock de B
    deckA.setPitchPercent(0.0f);
    deckB.setKeylock(true);
    deckB.setPitchPercent(activePlan.deckBPitchPercent);
    applyPreCueForIncomingDeck();
}

void AutomixTransitionEngine::notifyMixWindowOrOverrideChanged()
{
    if (state != State::MonitoringOutDeck)
        return;
    refreshPlanForMonitoring();
}

bool AutomixTransitionEngine::triggerMixNow()
{
    if (state != State::MonitoringOutDeck)
        return false;

    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);
    if (!deckA.isLoaded() || !deckB.isLoaded() || !deckA.isPlaying())
        return false;

    const double bpmA = (deckA.getOriginalBpm() > 40.0) ? deckA.getOriginalBpm() : 120.0;
    const double beatSec = 60.0 / bpmA;
    const double posA = deckA.getPosition();
    const double durA = deckA.getLengthInSeconds();
    const double firstBeat = deckA.getFirstBeatOffset();

    // Siguiente downbeat disponible de A (>= posA)
    const double barSec = 4.0 * beatSec;
    double nextDownbeat = firstBeat + std::ceil(std::max(0.0, posA - firstBeat) / barSec) * barSec;
    if (nextDownbeat - posA > barSec * 0.75)
        nextDownbeat = DeckPlayer::quantizedBeatPos(posA, firstBeat, beatSec, 1.0);
    if (nextDownbeat < posA)
        nextDownbeat = posA + 0.05;
    if (durA > 0.5)
        nextDownbeat = std::min(nextDownbeat, std::max(0.25, durA - 0.25));

    activePlan.mixOutSeconds = nextDownbeat;
    return true;
}

void AutomixTransitionEngine::applyPreCueForIncomingDeck()
{
    auto& deckB = audioEngine.getDeck(inDeck);
    if (!deckB.isLoaded() || deckB.isPlaying() || !activePlan.valid)
        return;

    const double targetPos = juce::jlimit(0.0, std::max(0.0, deckB.getLengthInSeconds() - 1.0), activePlan.mixInSeconds);
    if (!preCueApplied || std::abs(deckB.getPosition() - targetPos) > 0.10)
    {
        deckB.setPosition(targetPos, false);
        preCueApplied = true;
    }
}

void AutomixTransitionEngine::restoreNeutralState(int deckIdx)
{
    auto& strip = audioEngine.getMixer().getChannel(deckIdx);
    strip.eqHigh.store(0.5f);
    strip.eqMid.store(0.5f);
    strip.eqLow.store(0.5f);
    strip.filterKnob.store(0.0f);

    if (echoArmedOnOutDeck && deckIdx == outDeck)
    {
        auto& slot0 = audioEngine.getMixer().getFxChain(deckIdx).getSlot(0);
        slot0.enabled.store(false);
        slot0.wetDry.store(0.0f);
        echoArmedOnOutDeck = false;
    }

    auto& deck = audioEngine.getDeck(deckIdx);
    deck.setStemGain(0, 1.0f);
    deck.setStemGain(1, 1.0f);
    deck.setStemGain(2, 1.0f);
    deck.setStemGain(3, 1.0f);
    // Detener el worker efímero de TwoStemEngine en ambas bandejas al finalizar
    // o cancelar la transición para devolver el uso de IA a 0 %.
    if (!deck.isStems2Cached())
        deck.setStems2Active(false, false);
    if (deckIdx == outDeck)
        stemActivatedOnOutDeck = false;
}

void AutomixTransitionEngine::finishTransition()
{
    audioEngine.cancelAtomicSlamCut();
    audioEngine.disarmPhaseAlign();

    auto& deckA = audioEngine.getDeck(outDeck);
    if (deckA.isPlaying())
        deckA.pause();

    audioEngine.setCrossfader(targetCrossfader);
    restoreNeutralState(outDeck);
    restoreNeutralState(inDeck);

    const int completedNewActive = inDeck;
    state = State::Idle;
    activePlan = AutomixTransitionPlan{};

    if (onTransitionComplete)
        onTransitionComplete(completedNewActive);
}

void AutomixTransitionEngine::update()
{
    if (state == State::Idle)
        return;

    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);

    if (!deckA.isLoaded())
    {
        state = State::Idle;
        return;
    }

    if (state == State::MonitoringOutDeck)
    {
        if (!deckB.isLoaded())
            return;

        // Si el análisis asíncrono de B acaba de llegar mientras B sigue pausado, replanificar
        const double curInBpm = deckB.getOriginalBpm();
        const bool curInStruct = deckB.hasTrackStructure();
        if (!activePlan.valid
            || std::abs(curInBpm - lastInBpmObserved) > 0.05
            || curInStruct != lastInStructureObserved)
        {
            refreshPlanForMonitoring();
        }
        else if (!preCueApplied)
        {
            applyPreCueForIncomingDeck();
        }

        const double bpmA = (deckA.getOriginalBpm() > 40.0) ? deckA.getOriginalBpm() : 120.0;
        const double beatSec = 60.0 / bpmA;
        const double posA = deckA.getPosition();
        const double durA = deckA.getLengthInSeconds();

        const double echoPreSec = (activePlan.type == AutomixTransitionType::SlamCut && activePlan.useEchoTail)
                                      ? (2.0 * beatSec)
                                      : 0.0;
        const double triggerAt = juce::jmax(0.0, activePlan.mixOutSeconds - echoPreSec);
        const bool outEnded = !deckA.isPlaying() && durA > 0.0 && posA >= durA - 0.15;

        // Just-in-Time 2-stem únicamente en RAM (0 MB en disco), 12 s antes del mixOut,
        // solo cuando el análisis/receta indica stems vocales y la mezcla no es SlamCut.
        constexpr double kJitStemPrewarmSec = 12.0;
        if (!stemActivatedOnOutDeck
            && activePlan.useVocalStemDuck
            && activePlan.type != AutomixTransitionType::SlamCut
            && deckA.isPlaying()
            && posA >= std::max(0.0, triggerAt - kJitStemPrewarmSec))
        {
            if (!deckA.isStemsReady() && !deckA.isStems2Active())
            {
                deckA.setStems2Active(true, /*persistCache=*/false);
                stemActivatedOnOutDeck = true;
            }
        }

        if (!(deckA.isPlaying() && posA >= triggerAt) && !outEnded)
            return;

        startCrossfader = (outDeck == 0) ? -1.0f : 1.0f;
        targetCrossfader = (outDeck == 0) ? 1.0f : -1.0f;

        if (activePlan.type == AutomixTransitionType::SlamCut || outEnded)
        {
            audioEngine.releaseAiBaseLoop(inDeck);
            const double cutAt = outEnded ? posA : activePlan.mixOutSeconds;
            if (activePlan.useEchoTail && !outEnded)
            {
                auto& slot0 = audioEngine.getMixer().getFxChain(outDeck).getSlot(0);
                slot0.type.store(static_cast<int>(FxType::Echo));
                slot0.beatDivision.store(1); // 1/2 beat
                slot0.parameter.store(0.35f);
                slot0.wetDry.store(0.45f);
                slot0.enabled.store(true);
                echoArmedOnOutDeck = true;
            }

            audioEngine.armAtomicSlamCut(outDeck, inDeck, cutAt, activePlan.mixInSeconds, targetCrossfader);
            transitionStartMs = juce::Time::getMillisecondCounter();
            transitionDurationSec = std::max(0.5, echoPreSec + 1.0);
            state = State::PreEchoSlamCut;
            return;
        }

        // Arrancar transición mezclada (EqSwap16 / EqSwap32 / IntroLayer)
        auto& stripB = audioEngine.getMixer().getChannel(inDeck);
        stripB.eqLow.store(0.0f);
        stripB.filterKnob.store(activePlan.type == AutomixTransitionType::IntroLayer ? 0.28f : 0.0f);

        auto& stripA = audioEngine.getMixer().getChannel(outDeck);
        stripA.eqLow.store(0.5f);
        stripA.filterKnob.store(0.0f);

        if (!stemActivatedOnOutDeck && activePlan.useVocalStemDuck)
        {
            if (!deckA.isStemsReady() && !deckA.isStems2Active())
            {
                deckA.setStems2Active(true, /*persistCache=*/false);
                stemActivatedOnOutDeck = true;
            }
        }

        audioEngine.releaseAiBaseLoop(inDeck);
        deckB.setKeylock(true);
        deckB.setPitchPercent(activePlan.deckBPitchPercent);
        if (std::abs(deckB.getPosition() - activePlan.mixInSeconds) > 0.05)
            deckB.setPosition(activePlan.mixInSeconds, false);

        // Regla 4: alinear fase hacia B sin activar Tempo Blend (A mantiene 0%)
        audioEngine.armPhaseAlign(outDeck, true);
        deckB.play();

        transitionStartMs = juce::Time::getMillisecondCounter();
        transitionDurationSec = juce::jlimit(2.5, 32.0, activePlan.transitionBeats * beatSec);
        state = State::Crossfading;
        return;
    }

    if (state == State::PreEchoSlamCut)
    {
        const bool cutDone = audioEngine.consumeAtomicSlamCutCompleted();
        const double elapsedSec = static_cast<double>(juce::Time::getMillisecondCounter() - transitionStartMs) * 0.001;
        if (cutDone || !deckA.isPlaying() || elapsedSec > transitionDurationSec + 1.0)
        {
            if (!cutDone)
            {
                deckA.pause();
                if (deckB.isLoaded())
                {
                    if (std::abs(deckB.getPosition() - activePlan.mixInSeconds) > 0.05)
                        deckB.setPosition(activePlan.mixInSeconds, false);
                    deckB.play();
                }
            }
            finishTransition();
        }
        return;
    }

    if (state == State::Crossfading)
    {
        const double elapsedSec = static_cast<double>(juce::Time::getMillisecondCounter() - transitionStartMs) * 0.001;
        const float progress = static_cast<float>(juce::jlimit(0.0, 1.0, elapsedSec / std::max(0.5, transitionDurationSec)));

        const float xf = startCrossfader + (targetCrossfader - startCrossfader) * progress;
        audioEngine.setCrossfader(xf);

        auto& stripA = audioEngine.getMixer().getChannel(outDeck);
        auto& stripB = audioEngine.getMixer().getChannel(inDeck);

        if (activePlan.type == AutomixTransitionType::IntroLayer)
        {
            // Regla 1 (Intro Layering): B entra con graves en kill y HPF suave;
            // al llegar al 70% (caída de base en B), abre graves de B y recorta los de A.
            const float filterSweep = juce::jlimit(0.0f, 0.28f, 0.28f * (1.0f - progress / 0.70f));
            stripB.filterKnob.store(filterSweep);

            const float swapPhase = juce::jlimit(0.0f, 1.0f, (progress - 0.65f) / 0.25f);
            stripB.eqLow.store(0.5f * swapPhase);
            stripA.eqLow.store(0.5f * (1.0f - swapPhase));
        }
        else
        {
            // EQ Swap centrado en la mitad de la frase (0.35 .. 0.65)
            const float swapPhase = juce::jlimit(0.0f, 1.0f, (progress - 0.35f) / 0.30f);
            stripB.eqLow.store(0.5f * swapPhase);
            stripA.eqLow.store(0.5f * (1.0f - swapPhase));
        }

        if (activePlan.useVocalStemDuck && (deckA.isStemsActive() || deckA.isStems2Active()))
        {
            const float vocDuck = 1.0f - juce::jlimit(0.0f, 1.0f, (progress - 0.25f) / 0.45f);
            deckA.setStemGain(0, vocDuck);
        }

        const bool outEnded = !deckA.isPlaying() && deckA.getLengthInSeconds() > 0.0
                              && deckA.getPosition() >= deckA.getLengthInSeconds() - 0.15;
        if (progress >= 1.0f || outEnded)
            finishTransition();
    }
}
