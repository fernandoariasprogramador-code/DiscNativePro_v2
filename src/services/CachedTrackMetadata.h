#pragma once

#include <juce_core/juce_core.h>
#include "../audio/TrackSection.h"
#include "../audio/TrackStructureAnalyzer.h"
#include "../audio/KeyDetector.h"
#include <array>
#include <vector>

struct CachedTrackMetadata
{
    juce::String title;
    juce::String artist;
    juce::String album;
    double duration { 0.0 };
    double bpm { 0.0 };
    double firstBeatOffset { -1.0 }; // Offset auto-detectado por BeatDetector (< 0 = sin analizar)
    int beatDetectorVersion { 0 };
    juce::String key;
    // Valoración personal por pista (0 = sin valorar; 1–5 estrellas).
    int rating { 0 };
    // P16: beat grid corregido a mano. gridBpm <= 0 / gridFirstBeatOffset < 0 = sin corrección manual.
    double gridBpm { 0.0 };
    double gridFirstBeatOffset { -1.0 };
    // P27: hotcues persistentes por pista (segundos; 0 = vacío). F1: 8 slots.
    std::array<double, 8> hotCues {};
    juce::int64 lastModifiedTime { 0 };
    juce::int64 fileSizeBytes { 0 };
    // P22: separación de stems. "none" / "processing" / "ready".
    juce::String stemsStatus { "none" };
    juce::String stemsDir;
    std::vector<TrackSection> sections;
    juce::String structureSignature;
    double sectionsBpm { 0.0 };
    double sectionsOffset { 0.0 };
    int sectionsVersion { 0 };
    // F2: tonalidad por tramo (modulaciones) y versión del algoritmo.
    std::vector<KeySectionResult> keySections;
    int keySectionsVersion { 0 };
    // F3: envolvente de actividad vocal (buckets uniformes 0..1) y versión.
    std::vector<float> vocalActivity;
    int vocalActivityVersion { 0 };
    // F6: preset Magic Cues (segundos; 0 = sin cue), versión y switch por pista.
    std::array<double, 8> autoCues {};
    int autoCuesVersion { 0 };
    bool magicOn { true };
    // Auto-DJ: análisis estructural de intro, puntos mixIn/mixOut, zonas prohibidas y perfil energético.
    int analysisVersion { 0 };
    juce::String introType { "beat" };
    double mixInSeconds { 0.0 };
    double mixOutSeconds { 0.0 };
    double mixOutMidSeconds { 0.0 };
    double mixOutFullSeconds { 0.0 };
    double bestBassLoopSeconds { 0.0 };
    bool mixOutManualOverride { false };
    double manualMixOutSeconds { 0.0 };
    bool vocalInMixWindow { false };
    std::vector<NoMixZone> noMixZones;
    std::vector<float> energyProfile;
    juce::String youtubeVideoId;
};
