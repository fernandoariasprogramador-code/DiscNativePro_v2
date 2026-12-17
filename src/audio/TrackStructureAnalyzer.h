#pragma once

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>
#include <functional>
#include <vector>

struct NoMixZone
{
    double start { 0.0 };
    double end { 0.0 };
};

struct TrackStructureResult
{
    static constexpr int currentAnalysisVersion = 2;

    int analysisVersion { 0 };
    juce::String introType { "beat" }; // "beat", "melodic_long", "vocal"
    double mixInSeconds { 0.0 };
    double mixOutSeconds { 0.0 };      // Alias por defecto (= mixOutMidSeconds)
    double mixOutMidSeconds { 0.0 };   // Primer descenso post-coro en 35%-60% (o ~45%)
    double mixOutFullSeconds { 0.0 };  // Salida tradicional post-coro en 65%-85%
    double bestBassLoopSeconds { 0.0 }; // Downbeat de bloque de 4 beats con máx graves y mín voz
    bool mixOutManualOverride { false }; // True cuando el usuario arrastró manualmente AI MIX
    double manualMixOutSeconds { 0.0 };  // Punto manual cuantizado al beatgrid
    bool vocalInMixWindow { false };   // Presencia vocal significativa en la ventana de mixOut
    std::vector<NoMixZone> noMixZones;
    std::vector<float> energyProfile; // 4-beat block normalized energy [0..1]
    bool valid { false };
};

inline bool isValidIntroType(const juce::String& introType)
{
    return introType == "beat" || introType == "melodic_long" || introType == "vocal";
}

inline bool isValidTrackStructure(const TrackStructureResult& result, double duration)
{
    if (!result.valid || result.analysisVersion <= 0)
        return false;
    if (!std::isfinite(duration) || duration <= 0.0)
        return false;
    if (!isValidIntroType(result.introType))
        return false;
    if (!std::isfinite(result.mixInSeconds) || result.mixInSeconds < 0.0 || result.mixInSeconds >= duration)
        return false;
    if (!std::isfinite(result.mixOutSeconds) || result.mixOutSeconds <= 0.0 || result.mixOutSeconds > duration)
        return false;
    if (!std::isfinite(result.mixOutMidSeconds) || result.mixOutMidSeconds < 0.0 || result.mixOutMidSeconds > duration)
        return false;
    if (!std::isfinite(result.mixOutFullSeconds) || result.mixOutFullSeconds < 0.0 || result.mixOutFullSeconds > duration)
        return false;
    if (!std::isfinite(result.bestBassLoopSeconds) || result.bestBassLoopSeconds < 0.0 || result.bestBassLoopSeconds > duration)
        return false;
    if (!std::isfinite(result.manualMixOutSeconds) || result.manualMixOutSeconds < 0.0 || result.manualMixOutSeconds > duration)
        return false;

    for (const auto& zone : result.noMixZones)
    {
        if (!std::isfinite(zone.start) || !std::isfinite(zone.end)
            || zone.start < 0.0 || zone.end > duration + 1e-4 || zone.start >= zone.end)
            return false;
    }

    if (result.energyProfile.size() > 4096)
        return false;

    for (float e : result.energyProfile)
    {
        if (!std::isfinite(e) || e < 0.0f || e > 1.0f)
            return false;
    }

    return true;
}

class TrackStructureAnalyzer
{
public:
    static constexpr int version = TrackStructureResult::currentAnalysisVersion;

    static TrackStructureResult analyze(juce::AudioFormatReader* reader,
                                        double bpm,
                                        double firstBeatOffset,
                                        const std::function<bool()>& shouldCancel = {});

    // Desplaza un mixOutSeconds candidato fuera de cualquier NoMixZone hacia
    // el primer downbeat posterior donde el ritmo regresa de forma estable.
    static double adjustMixOutForNoMixZones(double candidateMixOut,
                                              double duration,
                                              double beatInterval,
                                              double firstBeatOffset,
                                              const std::vector<NoMixZone>& zones);

    // Recálculo instantáneo (<1 ms, sin leer disco) del punto mixOut dentro de [minPct, maxPct] %
    // usando energyProfile + noMixZones ya cacheados en memoria.
    static double computeMixOutForPercentWindow(const TrackStructureResult& result,
                                                double duration,
                                                double bpm,
                                                double firstBeatOffset,
                                                int minPct,
                                                int maxPct);

    // Cuantiza un instante arbitrario al beat / downbeat más cercano si bpm > 0.
    static double quantizeTimeToBeatgrid(double targetSec,
                                         double duration,
                                         double bpm,
                                         double firstBeatOffset);
};
