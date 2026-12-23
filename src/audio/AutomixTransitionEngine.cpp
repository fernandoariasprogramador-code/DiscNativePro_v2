#include "AutomixTransitionEngine.h"
#include "AudioEngine.h"
#include "AutomixCrossfadeMath.h"
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include "../services/StemSeparationService.h"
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

float AutomixTransitionEngine::computeOutgoingVocalKillGain(float progress) noexcept
{
    return AutomixCrossfadeMath::computeOutgoingVocalKillGain(progress);
}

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
    // Usar BPM efectivo en el plato saliente para emparejar al entrante sin alterar al saliente
    if (deckIndex == outDeck && deck.getBpm() >= 20.0)
        info.bpm = deck.getBpm();
    else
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
    resetTransitionRuntime(false);

    outDeck = juce::jlimit(0, 1, outDeckIdx);
    inDeck = (outDeck == 0) ? 1 : 0;
    juce::ignoreUnused(inDeckIdx);
    currentRecipe = aiRecipe;

    // Desactivar Tempo Blend para no alterar el BPM del saliente; prohibido tocar pitch/BPM de A.
    audioEngine.setTempoBlend(false);
    audioEngine.setAutomixSessionActive(true);

    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);
    lastOutFileObserved = deckA.getCurrentFile();
    lastInFileObserved = deckB.getCurrentFile();
    lastOutUserSeekSerial = deckA.getUserSeekSerial();
    lastInUserSeekSerial = deckB.getUserSeekSerial();
    inDeckManualOverride = false;
    inDeckManualPitchOverride = false;
    lastInPitchApplied = deckB.getPitchPercent();

    lastInBpmObserved = 0.0;
    lastInStructureObserved = false;
    preCueApplied = false;
    echoArmedOnOutDeck = false;
    stemActivatedOnOutDeck = false;
    automixStemPrewarmRequested = false;

    state = (deckA.isLoaded() && deckB.isLoaded()) ? State::MonitoringOutDeck : State::Standby;
    if (state == State::MonitoringOutDeck)
        refreshPlanForMonitoring();
}

void AutomixTransitionEngine::setArmedStandby(int currentOutDeckIdx)
{
    resetTransitionRuntime(false);
    outDeck = juce::jlimit(0, 1, currentOutDeckIdx);
    inDeck = (outDeck == 0) ? 1 : 0;
    audioEngine.setTempoBlend(false);
    audioEngine.setAutomixSessionActive(true);
    activePlan = AutomixTransitionPlan{};
    lastOutFileObserved = audioEngine.getDeck(outDeck).getCurrentFile();
    lastInFileObserved = audioEngine.getDeck(inDeck).getCurrentFile();
    lastOutUserSeekSerial = audioEngine.getDeck(outDeck).getUserSeekSerial();
    lastInUserSeekSerial = audioEngine.getDeck(inDeck).getUserSeekSerial();
    inDeckManualOverride = false;
    inDeckManualPitchOverride = false;
    preCueApplied = false;
    state = State::Standby;
}

void AutomixTransitionEngine::resetTransitionRuntime(bool deactivateSession)
{
    audioEngine.cancelAtomicSlamCut();
    audioEngine.disarmPhaseAlign();
    audioEngine.setAutomixTransitionActive(false);
    if (deactivateSession)
        audioEngine.setAutomixSessionActive(false);
    audioEngine.resetAutomixManualXfOverride();
    audioEngine.getMixer().setAutomixOrganicCurve(false, outDeck);

    if (state != State::Idle)
    {
        restoreNeutralState(0);
        restoreNeutralState(1);
    }

    echoArmedOnOutDeck = false;
    stemActivatedOnOutDeck = false;
    automixStemPrewarmRequested = false;
}

void AutomixTransitionEngine::stop()
{
    resetTransitionRuntime(true);
    state = State::Idle;
    activePlan = AutomixTransitionPlan{};
    preCueApplied = false;
    inDeckManualOverride = false;
    inDeckManualPitchOverride = false;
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

    lastOutFileObserved = deckA.getCurrentFile();
    lastInFileObserved = deckB.getCurrentFile();
    lastOutBpmObserved = deckA.getBpm();
    lastOutOffsetObserved = deckA.getFirstBeatOffset();
    lastOutStructureObserved = deckA.hasTrackStructure();
    lastInBpmObserved = deckB.getOriginalBpm();
    lastInOffsetObserved = deckB.getFirstBeatOffset();
    lastInStructureObserved = deckB.hasTrackStructure();

    // Prohibido modificar pitch/BPM del saliente (outDeck); preparar KeyLock + BPM únicamente en B
    if (!inDeckManualPitchOverride)
    {
        deckB.setKeylock(true);
        deckB.setPitchPercent(activePlan.deckBPitchPercent);
        lastInPitchApplied = activePlan.deckBPitchPercent;
    }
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

    if (activePlan.type != AutomixTransitionType::SlamCut
        && !automixStemPrewarmRequested
        && StemSeparationService::isModelAvailable()
        && !deckA.isStemsInRam()
        && !deckA.hasRequestedStems())
    {
        automixStemPrewarmRequested = true;
        deckA.requestStemsSeparation("automix_trigger_now", false);
    }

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
    if (inDeckManualOverride)
        return;

    auto& deckB = audioEngine.getDeck(inDeck);
    if (!deckB.isLoaded() || deckB.isPlaying() || !activePlan.valid)
        return;

    const double targetPos = juce::jlimit(0.0, std::max(0.0, deckB.getLengthInSeconds() - 1.0), activePlan.mixInSeconds);
    if (!preCueApplied)
    {
        deckB.setPosition(targetPos, false);
        lastInUserSeekSerial = deckB.getUserSeekSerial();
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
    deck.setAutomixVocalGain(1.0f);
    deck.setStemGain(0, 1.0f);
    deck.setStemGain(1, 1.0f);
    deck.setStemGain(2, 1.0f);
    deck.setStemGain(3, 1.0f);
    if (deckIdx == outDeck)
        stemActivatedOnOutDeck = false;
}

void AutomixTransitionEngine::finishTransition()
{
    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);
    // Regla estricta: detener A ANTES de desarmar phase-lock o permitir retorno de pitch en B
    if (deckA.isPlaying())
        deckA.pause();

    audioEngine.cancelAtomicSlamCut();
    audioEngine.disarmPhaseAlign();
    audioEngine.setAutomixTransitionActive(false);
    // La sesión Automix permanece armada (Standby) hasta pulsar Detener Automix explícitamente
    audioEngine.setAutomixSessionActive(true);
    audioEngine.resetAutomixManualXfOverride();
    audioEngine.getMixer().setAutomixOrganicCurve(false, outDeck);

    audioEngine.setCrossfader(targetCrossfader, true);
    restoreNeutralState(outDeck);
    restoreNeutralState(inDeck);

    // Liberar buffers 4S del saliente si el usuario no dejó modos Stems/VOCALS activos en ese canal
    if (!deckA.isEqStemUiActive() && !deckA.isFilterVocalUiActive() && !deckA.isStemsMasterActive())
        deckA.cancelAndReleaseStems();
    automixStemPrewarmRequested = false;

    // Recién después de !deckA.isPlaying(), iniciar glide suave hacia 0 % con Key Lock ON sobre B solo
    if (deckB.isLoaded() && std::abs(deckB.getPitchPercent()) > 0.01f)
    {
        deckB.setKeylock(true);
        audioEngine.startPitchGlideToZero(inDeck, 0.75f);
    }

    const int completedNewActive = inDeck;
    state = State::Standby;
    activePlan = AutomixTransitionPlan{};
    lastOutFileObserved = deckA.getCurrentFile();
    lastInFileObserved = deckB.getCurrentFile();
    inDeckManualOverride = false;
    inDeckManualPitchOverride = false;
    preCueApplied = false;

    if (onTransitionComplete)
        onTransitionComplete(completedNewActive);
}

void AutomixTransitionEngine::update()
{
    updateAtMs(juce::Time::getMillisecondCounter());
}

void AutomixTransitionEngine::updateAtMs(juce::uint32 nowMs)
{
    if (state == State::Idle)
        return;

    // Mantener siempre encendida la sesión Automix mientras no se pulse Detener explícitamente
    if (!audioEngine.isAutomixActive())
        audioEngine.setAutomixSessionActive(true);

    auto& deckA = audioEngine.getDeck(outDeck);
    auto& deckB = audioEngine.getDeck(inDeck);

    if (state == State::Standby)
    {
        if (deckA.isLoaded() && deckB.isLoaded())
        {
            const bool outChanged = (deckA.getCurrentFile() != lastOutFileObserved);
            const bool inChanged = (deckB.getCurrentFile() != lastInFileObserved);
            if (outChanged || inChanged)
            {
                if (inChanged)
                {
                    preCueApplied = false;
                    inDeckManualOverride = false;
                    inDeckManualPitchOverride = false;
                    lastInUserSeekSerial = deckB.getUserSeekSerial();
                    lastInPitchApplied = deckB.getPitchPercent();
                }
                if (outChanged)
                {
                    lastOutUserSeekSerial = deckA.getUserSeekSerial();
                    automixStemPrewarmRequested = false;
                    echoArmedOnOutDeck = false;
                }
                state = State::MonitoringOutDeck;
                refreshPlanForMonitoring();
            }
        }
        return;
    }

    if (!deckA.isLoaded())
    {
        if (state == State::PreAligning || state == State::Crossfading || state == State::PreEchoSlamCut)
            resetTransitionRuntime(false);
        state = State::Standby;
        return;
    }

    if (state == State::ManualCrossfaderWait)
    {
        const float xf = audioEngine.getMixer().getCrossfader();
        if (deckB.isLoaded() && deckB.isPlaying()
            && (!deckA.isPlaying() || std::abs(xf - targetCrossfader) <= 0.05f))
        {
            finishTransition();
            return;
        }
        if (deckA.isLoaded() && std::abs(xf - startCrossfader) <= 0.05f && !deckB.isPlaying())
        {
            state = deckB.isLoaded() ? State::MonitoringOutDeck : State::Standby;
            if (state == State::MonitoringOutDeck)
                refreshPlanForMonitoring();
        }
        return;
    }

    if (state == State::MonitoringOutDeck)
    {
        if (!deckB.isLoaded())
        {
            state = State::Standby;
            return;
        }

        // Respetar intervención manual en NEXT (CUE, seek, scratch, pitch) sin sobrescribirla
        const juce::uint32 curInSeek = deckB.getUserSeekSerial();
        if (curInSeek != lastInUserSeekSerial || deckB.isScratching())
        {
            lastInUserSeekSerial = curInSeek;
            inDeckManualOverride = true;
        }
        if (!inDeckManualPitchOverride && std::abs(deckB.getPitchPercent() - lastInPitchApplied) > 0.05f)
            inDeckManualPitchOverride = true;

        const bool outFileChanged = (deckA.getCurrentFile() != lastOutFileObserved);
        const bool inFileChanged = (deckB.getCurrentFile() != lastInFileObserved);
        if (inFileChanged)
        {
            preCueApplied = false;
            inDeckManualOverride = false;
            inDeckManualPitchOverride = false;
            lastInUserSeekSerial = deckB.getUserSeekSerial();
        }
        if (outFileChanged)
        {
            lastOutUserSeekSerial = deckA.getUserSeekSerial();
            automixStemPrewarmRequested = false;
            echoArmedOnOutDeck = false;
        }

        // Si el análisis asíncrono (o grid/pitch/archivo) de A o B llegó o cambió mientras B espera, replanificar B sin tocar A
        const double curOutBpm = deckA.getBpm();
        const double curOutOffset = deckA.getFirstBeatOffset();
        const bool curOutStruct = deckA.hasTrackStructure();
        const double curInBpm = deckB.getOriginalBpm();
        const double curInOffset = deckB.getFirstBeatOffset();
        const bool curInStruct = deckB.hasTrackStructure();
        if (!activePlan.valid
            || outFileChanged
            || inFileChanged
            || std::abs(curOutBpm - lastOutBpmObserved) > 0.02
            || std::abs(curOutOffset - lastOutOffsetObserved) > 0.002
            || curOutStruct != lastOutStructureObserved
            || std::abs(curInBpm - lastInBpmObserved) > 0.02
            || std::abs(curInOffset - lastInOffsetObserved) > 0.002
            || curInStruct != lastInStructureObserved)
        {
            refreshPlanForMonitoring();
        }
        else if (!preCueApplied && !inDeckManualOverride)
        {
            applyPreCueForIncomingDeck();
        }

        lastOutUserSeekSerial = deckA.getUserSeekSerial();

        const double bpmA = (deckA.getOriginalBpm() > 40.0) ? deckA.getOriginalBpm() : 120.0;
        const double beatSec = 60.0 / bpmA;
        const double posA = deckA.getPosition();
        const double durA = deckA.getLengthInSeconds();

        const double echoPreSec = (activePlan.type == AutomixTransitionType::SlamCut && activePlan.useEchoTail)
                                      ? (2.0 * beatSec)
                                      : 0.0;
        const double triggerAt = juce::jmax(0.0, activePlan.mixOutSeconds - echoPreSec);
        const bool outEnded = !deckA.isPlaying() && durA > 0.0 && posA >= durA - 0.15;

        // Pre-preparar Spleeter 4S en RAM (0 MB en disco) ~20 s antes del cruce del tema saliente
        constexpr double kAutomixStemPrewarmLeadSec = 20.0;
        const bool isBlendedMix = (activePlan.type != AutomixTransitionType::SlamCut && !outEnded);
        if (isBlendedMix
            && deckA.isPlaying()
            && !automixStemPrewarmRequested
            && (triggerAt - posA) <= kAutomixStemPrewarmLeadSec
            && StemSeparationService::isModelAvailable()
            && !deckA.isStemsInRam()
            && !deckA.hasRequestedStems())
        {
            automixStemPrewarmRequested = true;
            deckA.requestStemsSeparation("automix_prewarm", false);
        }

        // Pre-alineado en silencio (1-2 beats antes de mixOutSeconds) solo para transiciones mezcladas
        const double preAlignLeadSec = isBlendedMix ? juce::jlimit(0.60, 1.50, 2.0 * beatSec) : 0.0;
        const double enterWindowAt = isBlendedMix ? std::max(0.0, triggerAt - preAlignLeadSec) : triggerAt;

        if (!(deckA.isPlaying() && posA >= enterWindowAt) && !outEnded)
            return;

        startCrossfader = (outDeck == 0) ? -1.0f : 1.0f;
        targetCrossfader = (outDeck == 0) ? 1.0f : -1.0f;

        const double chosenMixInSec = inDeckManualOverride ? deckB.getPosition() : activePlan.mixInSeconds;

        if (activePlan.type == AutomixTransitionType::SlamCut || outEnded)
        {
            audioEngine.cancelPitchGlide(outDeck);
            audioEngine.cancelPitchGlide(inDeck);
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

            audioEngine.armAtomicSlamCut(outDeck, inDeck, cutAt,
                                         inDeckManualOverride ? -1.0 : chosenMixInSec,
                                         targetCrossfader);
            transitionStartMs = nowMs;
            transitionDurationSec = std::max(0.5, echoPreSec + 1.0);
            state = State::PreEchoSlamCut;
            return;
        }

        // Preparar bandeja entrante B en silencio con volumen en 0 (crossfader aparcado en A)
        audioEngine.cancelPitchGlide(outDeck);
        audioEngine.cancelPitchGlide(inDeck);
        audioEngine.resetAutomixManualXfOverride();
        audioEngine.setAutomixTransitionActive(true);
        audioEngine.getMixer().setAutomixOrganicCurve(false, outDeck);
        audioEngine.setCrossfader(startCrossfader, true);

        auto& stripB = audioEngine.getMixer().getChannel(inDeck);
        stripB.eqLow.store(AutomixCrossfadeMath::kLowCutKnob); // -15 dB suave al entrar
        stripB.filterKnob.store(activePlan.type == AutomixTransitionType::IntroLayer ? 0.28f : 0.0f);

        auto& stripA = audioEngine.getMixer().getChannel(outDeck);
        stripA.eqLow.store(AutomixCrossfadeMath::kLowUnityKnob); // A conserva sus graves al 100 %
        stripA.filterKnob.store(0.0f);

        if (!automixStemPrewarmRequested
            && StemSeparationService::isModelAvailable()
            && !deckA.isStemsInRam()
            && !deckA.hasRequestedStems())
        {
            automixStemPrewarmRequested = true;
            deckA.requestStemsSeparation("automix_prealign", false);
        }

        audioEngine.releaseAiBaseLoop(inDeck);
        if (!inDeckManualPitchOverride)
        {
            deckB.setKeylock(true);
            deckB.setPitchPercent(activePlan.deckBPitchPercent);
            lastInPitchApplied = activePlan.deckBPitchPercent;
        }

        // Si el usuario buscó el golpe/cue a mano en NEXT, respetar su posición sin pisarle el cursor
        if (!inDeckManualOverride)
        {
            const double preCuePos = (activePlan.mixInSeconds >= preAlignLeadSec + 0.1)
                                         ? (activePlan.mixInSeconds - preAlignLeadSec)
                                         : activePlan.mixInSeconds;
            if (std::abs(deckB.getPosition() - preCuePos) > 0.04)
                deckB.setPosition(preCuePos, false);

            if (!deckB.isPitchClamped())
                audioEngine.armAutomixPhaseLock(outDeck, inDeck);
        }
        deckB.play();

        preAlignStartMs = nowMs;
        preAlignTriggerSec = triggerAt;
        lastOutUserSeekSerial = deckA.getUserSeekSerial();
        state = State::PreAligning;
        return;
    }

    if (state == State::PreAligning)
    {
        if (audioEngine.consumeAutomixManualXfOverride())
        {
            audioEngine.getMixer().setAutomixOrganicCurve(false, outDeck);
            audioEngine.setAutomixTransitionActive(false);
            audioEngine.disarmPhaseAlign();
            restoreNeutralState(outDeck);
            restoreNeutralState(inDeck);
            state = State::ManualCrossfaderWait;
            if (onManualCrossfaderOverride)
                onManualCrossfaderOverride();
            return;
        }

        if (!deckB.isLoaded())
        {
            audioEngine.setAutomixTransitionActive(false);
            audioEngine.disarmPhaseAlign();
            restoreNeutralState(outDeck);
            restoreNeutralState(inDeck);
            state = State::Standby;
            return;
        }

        const double bpmA = (deckA.getBpm() > 40.0) ? deckA.getBpm()
                                                    : ((deckA.getOriginalBpm() > 40.0) ? deckA.getOriginalBpm() : 120.0);
        const double beatSec = 60.0 / bpmA;
        const double posA = deckA.getPosition();
        const double durA = deckA.getLengthInSeconds();
        const double preAlignLeadSec = juce::jlimit(0.60, 1.50, 2.0 * beatSec);
        const double enterWindowAt = std::max(0.0, preAlignTriggerSec - preAlignLeadSec);

        // Si el usuario retrocedió ON AIR antes de la ventana o lo pausó manualmente, volver a MonitoringOutDeck sin apagar Automix
        const bool outRewoundBeforeWindow = (posA < enterWindowAt - 0.35);
        const bool outManuallyPausedMidTrack = (!deckA.isPlaying() && durA > 0.0 && posA < durA - 0.15);
        if (outRewoundBeforeWindow || outManuallyPausedMidTrack)
        {
            if (deckB.isPlaying() && !inDeckManualOverride)
                deckB.pause();
            audioEngine.setAutomixTransitionActive(false);
            audioEngine.disarmPhaseAlign();
            restoreNeutralState(outDeck);
            restoreNeutralState(inDeck);
            audioEngine.setCrossfader(startCrossfader, true);
            lastOutUserSeekSerial = deckA.getUserSeekSerial();
            state = State::MonitoringOutDeck;
            return;
        }

        // Mantener B inaudible mientras el sincronizador realiza el seek silencioso exacto (< 2 ms)
        audioEngine.setCrossfader(startCrossfader, true);

        const bool outEnded = !deckA.isPlaying() && durA > 0.0 && posA >= durA - 0.15;
        const double preAlignElapsed = static_cast<double>(nowMs - preAlignStartMs) * 0.001;
        const double errAbs = std::abs(audioEngine.getCurrentPhaseErrorSeconds(outDeck, inDeck));

        if (!inDeckManualOverride && !inDeckManualPitchOverride
            && !deckB.isPitchClamped() && !audioEngine.isAutomixPhaseLockActive())
        {
            audioEngine.armAutomixPhaseLock(outDeck, inDeck);
        }

        const bool readyToOpenFader = outEnded
            || (posA >= preAlignTriggerSec
                && (inDeckManualOverride || errAbs < 0.002 || preAlignElapsed >= 1.8 || deckB.isPitchClamped()));
        if (!readyToOpenFader)
            return;

        transitionStartMs = nowMs;
        transitionDurationSec = juce::jlimit(2.5, 32.0, activePlan.transitionBeats * beatSec);
        bassSwapDownbeatSec = AutomixCrossfadeMath::computeCentralDownbeatSec(
            posA, deckA.getFirstBeatOffset(), beatSec, activePlan.transitionBeats);
        bassSwapWindowSec = juce::jlimit(0.35, 1.50, 1.5 * beatSec);
        audioEngine.getMixer().setAutomixOrganicCurve(true, outDeck);
        state = State::Crossfading;
        return;
    }

    if (state == State::PreEchoSlamCut)
    {
        const bool cutDone = audioEngine.consumeAtomicSlamCutCompleted();
        const double elapsedSec = static_cast<double>(nowMs - transitionStartMs) * 0.001;
        if (cutDone || !deckA.isPlaying() || elapsedSec > transitionDurationSec + 1.0)
        {
            if (!cutDone)
            {
                deckA.pause();
                if (deckB.isLoaded())
                {
                    if (!inDeckManualOverride && std::abs(deckB.getPosition() - activePlan.mixInSeconds) > 0.05)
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
        // Prioridad manual: ceder el control de este fade puntual sin apagar el modo Automix
        if (audioEngine.consumeAutomixManualXfOverride())
        {
            audioEngine.getMixer().setAutomixOrganicCurve(false, outDeck);
            audioEngine.setAutomixTransitionActive(false);
            audioEngine.disarmPhaseAlign();
            restoreNeutralState(outDeck);
            restoreNeutralState(inDeck);
            state = State::ManualCrossfaderWait;
            if (onManualCrossfaderOverride)
                onManualCrossfaderOverride();
            return;
        }

        const double elapsedSec = static_cast<double>(nowMs - transitionStartMs) * 0.001;
        const float progress = static_cast<float>(juce::jlimit(0.0, 1.0, elapsedSec / std::max(0.5, transitionDurationSec)));
        const float tSmooth = AutomixCrossfadeMath::smoothstep01(progress);

        const float xf = startCrossfader + (targetCrossfader - startCrossfader) * tSmooth;
        audioEngine.setCrossfader(xf, true);

        auto& stripA = audioEngine.getMixer().getChannel(outDeck);
        auto& stripB = audioEngine.getMixer().getChannel(inDeck);

        if (activePlan.type == AutomixTransitionType::IntroLayer)
        {
            const float filterSweep = juce::jlimit(0.0f, 0.28f, 0.28f * (1.0f - progress / 0.70f));
            stripB.filterKnob.store(filterSweep);
        }

        // Smart Bass-Swap sincronizado al downbeat central (rápido en curva Cut, musical en Smooth/Club)
        const auto activeCurve = audioEngine.getMixer().getAutomixCrossfaderCurve();
        const double activeBpmA = (deckA.getBpm() > 40.0) ? deckA.getBpm() : deckA.getOriginalBpm();
        const double beatSecNow = (activeBpmA > 40.0) ? (60.0 / activeBpmA) : 0.5;
        const double activeSwapWin = (activeCurve == AutomixCrossfaderCurve::Cut)
                                         ? juce::jlimit(0.15, 0.35, 0.5 * beatSecNow)
                                         : bassSwapWindowSec;
        float lowA = AutomixCrossfadeMath::kLowUnityKnob;
        float lowB = AutomixCrossfadeMath::kLowUnityKnob;
        AutomixCrossfadeMath::computeSmartBassSwapLowKnobs(
            deckA.getPosition(), bassSwapDownbeatSec, activeSwapWin, lowA, lowB);
        stripA.eqLow.store(lowA);
        stripB.eqLow.store(lowB);

        // Vocal Kill rápido en Mezcla IA: retira 100% la voz saliente antes de llegar al 50% (en p = 0.40)
        // manteniendo intacta la base instrumental hasta completar el cruce, sin pisar la perilla del usuario.
        deckA.setAutomixVocalGain(computeOutgoingVocalKillGain(progress));

        const bool outEnded = !deckA.isPlaying() && deckA.getLengthInSeconds() > 0.0
                              && deckA.getPosition() >= deckA.getLengthInSeconds() - 0.15;
        if (progress >= 1.0f || outEnded)
            finishTransition();
    }
}
