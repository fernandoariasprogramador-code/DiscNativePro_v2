#pragma once

#include "CachedTrackMetadata.h"
#include <juce_audio_formats/juce_audio_formats.h>
#include <functional>

struct LightweightDspResult
{
    bool ok { false };
    CachedTrackMetadata meta;
};

// Análisis liviano DSP compartido entre BackgroundBpmScanner, AutomixPrepThread y
// el pipeline look-ahead de YouTube Radio IA.
// NUNCA dispara StemSeparationService / OnnxStemEngine / TwoStemEngine.
LightweightDspResult runLightweightDspAnalysisForFile(
    juce::AudioFormatManager& fm,
    const juce::File& file,
    bool force,
    const std::function<bool()>& shouldExit = {},
    bool includeSections = true);
