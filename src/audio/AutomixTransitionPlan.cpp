#include "AutomixTransitionEngine.h"
#include "../services/AutomixBpmScorer.h"
#include <algorithm>
#include <cmath>

namespace
{
double normalizeBpmToRef(double bpm, double referenceBpm, float effectiveRangePct)
{
    if (bpm <= 0.0 || referenceBpm <= 0.0)
        return bpm;

    // Priorizar x1 directo si está dentro del rango permitido; solo recurrir a x2 / ÷2 si x1 no alcanza.
    // Descartar x4 / ÷4 por completo en Automix.
    const double directPct = std::abs((referenceBpm / bpm) - 1.0) * 100.0;
    if (directPct <= static_cast<double>(effectiveRangePct) + 1e-4)
        return bpm;

    if (isAutomixQuadrupleMultiple(bpm, referenceBpm))
        return bpm;

    double best = bpm;
    double bestDiff = std::abs(best - referenceBpm);
    const double candidates[] = { bpm, bpm * 2.0, bpm / 2.0 };
    for (double cand : candidates)
    {
        if (cand < 30.0 || cand > 300.0)
            continue;
        const double diff = std::abs(cand - referenceBpm);
        if (diff < bestDiff - 1e-9)
        {
            bestDiff = diff;
            best = cand;
        }
    }
    return best;
}

double clampMixOutForTrack(double candidate, double duration)
{
    if (duration <= 0.0)
        return 0.0;
    if (duration <= 6.0)
        return juce::jlimit(0.5, std::max(0.5, duration - 0.5), duration * 0.75);
    return juce::jlimit(4.0, duration - 1.5, candidate);
}
} // namespace

AutomixTransitionPlan AutomixTransitionEngine::planTransition(const AutomixTrackInfo& trackA,
                                                              const AutomixTrackInfo& trackB,
                                                              float deckBPitchRange,
                                                              const AutomixTransitionRecipe& aiRecipe,
                                                              AutomixMixPointMode mixPointMode)
{
    AutomixTransitionPlan plan;
    plan.deckAPitchPercent = 0.0f; // Regla 4: nunca mover velocidad de la pista saliente A

    const double durA = std::max(0.0, trackA.duration);
    const double bpmA = (std::isfinite(trackA.bpm) && trackA.bpm >= 40.0 && trackA.bpm <= 250.0) ? trackA.bpm : 120.0;
    const double beatIntervalA = 60.0 / bpmA;

    // --- Reglas 3 y 5: override manual > slider / mixOutMidSeconds / mixOutFullSeconds ---
    double rawMixOut = 0.0;
    const bool hasManualOverride = trackA.structure.valid && trackA.structure.mixOutManualOverride
                                && trackA.structure.manualMixOutSeconds > 0.0;
    if (hasManualOverride)
    {
        rawMixOut = trackA.structure.manualMixOutSeconds;
    }
    else if (mixPointMode == AutomixMixPointMode::MidTrack)
    {
        if (trackA.structure.valid && trackA.structure.mixOutSeconds > 0.0)
            rawMixOut = trackA.structure.mixOutSeconds;
        else if (trackA.structure.valid && trackA.structure.mixOutMidSeconds > 0.0)
            rawMixOut = trackA.structure.mixOutMidSeconds;
        else if (durA > 20.0)
            rawMixOut = durA * 0.45;
        else if (durA > 0.0)
            rawMixOut = durA * 0.55;
    }
    else
    {
        if (trackA.structure.valid && trackA.structure.mixOutFullSeconds > 0.0)
            rawMixOut = trackA.structure.mixOutFullSeconds;
        else if (trackA.structure.valid && trackA.structure.mixOutSeconds > 0.0)
            rawMixOut = trackA.structure.mixOutSeconds;
        else if (durA > 20.0)
            rawMixOut = std::max(durA * 0.72, durA - 16.0);
        else if (durA > 0.0)
            rawMixOut = durA * 0.80;
    }

    if (durA > 0.0)
    {
        if (hasManualOverride)
        {
            plan.mixOutSeconds = juce::jlimit(0.5, std::max(0.5, durA - 0.5), rawMixOut);
        }
        else
        {
            rawMixOut = TrackStructureAnalyzer::adjustMixOutForNoMixZones(
                rawMixOut, durA, beatIntervalA, trackA.firstBeatOffset, trackA.structure.noMixZones);
            plan.mixOutSeconds = clampMixOutForTrack(rawMixOut, durA);
        }
    }

    // --- Regla 4: ajuste de BPM en B dentro del límite seguro (±10% o rango del deck) ---
    const float effectiveRange = juce::jlimit(1.0f, kMaxAutomixPitchRangePercent, deckBPitchRange);
    if (trackA.bpm >= 20.0 && trackB.bpm >= 20.0)
    {
        if (isAutomixQuadrupleMultiple(trackB.bpm, trackA.bpm))
        {
            plan.forceCut = true;
            plan.deckBPitchPercent = 0.0f;
        }
        else
        {
            const double normalizedB = normalizeBpmToRef(trackB.bpm, trackA.bpm, effectiveRange);
            const float reqPitchB = static_cast<float>(((trackA.bpm / normalizedB) - 1.0) * 100.0);
            if (std::abs(reqPitchB) > effectiveRange + 1e-4f)
            {
                plan.forceCut = true;
                plan.deckBPitchPercent = 0.0f;
            }
            else
            {
                plan.deckBPitchPercent = reqPitchB;
            }
        }
    }

    // --- Reglas 1 y 2 + Receta IA opcional ---
    const bool harmonicCompat = KeyDetector::areKeysCompatible(trackA.key, trackB.key);
    const bool bIsVocalIntro = trackB.structure.valid && trackB.structure.introType == "vocal";
    const bool bIsLongMelodicIntro = trackB.structure.valid && trackB.structure.introType == "melodic_long";
    const double bMixIn = (trackB.structure.valid && trackB.structure.mixInSeconds >= 0.0
                           && (trackB.duration <= 0.0 || trackB.structure.mixInSeconds < trackB.duration))
                              ? trackB.structure.mixInSeconds
                              : 0.0;

    if (aiRecipe.preferredBeats == 0)
    {
        plan.type = AutomixTransitionType::SlamCut;
        plan.mixInSeconds = bMixIn;
        plan.useEchoTail = true;
        plan.transitionBeats = 2.0;
    }
    else if (plan.forceCut || bIsVocalIntro)
    {
        // Regla 2 (entrada vocal) o Regla 4 (salto de BPM > ±10%): Corte seco en downbeat
        plan.type = AutomixTransitionType::SlamCut;
        plan.mixInSeconds = bIsVocalIntro ? 0.0 : bMixIn;
        plan.useEchoTail = bIsVocalIntro;
        plan.transitionBeats = bIsVocalIntro ? 2.0 : 0.0;
    }
    else if (bIsLongMelodicIntro)
    {
        // Regla 1: Intro larga / sin base rítmica
        if (harmonicCompat)
        {
            // Intro melódica armónicamente compatible -> Intro Layering desde 0:00
            plan.type = AutomixTransitionType::IntroLayer;
            plan.mixInSeconds = 0.0;
            const double bpmB = (trackB.bpm > 40.0) ? trackB.bpm : bpmA;
            const double beatsToBase = std::max(0.0, (bMixIn - trackB.firstBeatOffset) * bpmB / 60.0);
            plan.transitionBeats = juce::jlimit(8.0, 32.0, std::max(16.0, std::round(beatsToBase / 4.0) * 4.0));
        }
        else
        {
            // No encaja armónicamente -> Cue-In Skip directo a mixInSeconds
            plan.type = (aiRecipe.type == "eq_swap_32") ? AutomixTransitionType::EqSwap32
                                                       : AutomixTransitionType::EqSwap16;
            plan.mixInSeconds = bMixIn;
            plan.transitionBeats = (plan.type == AutomixTransitionType::EqSwap32) ? 32.0 : 16.0;
        }
    }
    else
    {
        // Intro con beat estándar (o estructura aún sin analizar): aceptar receta creativa válida
        if (aiRecipe.type == "slam_cut")
        {
            plan.type = AutomixTransitionType::SlamCut;
            plan.mixInSeconds = bMixIn;
            plan.useEchoTail = true;
            plan.transitionBeats = 2.0;
        }
        else if (aiRecipe.type == "intro_layer" && harmonicCompat)
        {
            plan.type = AutomixTransitionType::IntroLayer;
            plan.mixInSeconds = 0.0;
            plan.transitionBeats = 16.0;
        }
        else if (aiRecipe.type == "eq_swap_32")
        {
            plan.type = AutomixTransitionType::EqSwap32;
            plan.mixInSeconds = bMixIn;
            plan.transitionBeats = 32.0;
        }
        else
        {
            plan.type = AutomixTransitionType::EqSwap16;
            plan.mixInSeconds = bMixIn;
            plan.transitionBeats = 16.0;
        }
    }

    if (aiRecipe.preferredBeats > 0 && plan.type != AutomixTransitionType::SlamCut)
        plan.transitionBeats = static_cast<double>(juce::jlimit(4, 32, aiRecipe.preferredBeats));

    const bool aHasVocal = trackA.structure.vocalInMixWindow || trackA.hasVocalActivity;
    const bool bHasVocal = (trackB.structure.valid && trackB.structure.introType == "vocal")
                        || trackB.hasVocalActivity;
    plan.useVocalStemDuck = aiRecipe.useStems
                         || (aHasVocal && bHasVocal)
                         || (trackA.structure.vocalInMixWindow && plan.type != AutomixTransitionType::SlamCut);
    plan.valid = true;
    return plan;
}
