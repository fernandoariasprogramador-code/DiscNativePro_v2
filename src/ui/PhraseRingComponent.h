#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/AudioEngine.h"
#include "../services/LanguageManager.h"
#include <array>

// Anillo concéntrico de fraseo autoadaptable (8 / 16 / 32 tiempos) estilo VDJ:
// anillo interior = Deck 1 (azul acero), anillo exterior = Deck 2 (terracota).
// Un clic cicla AUTO -> 8 -> 16 -> 32 -> AUTO y persiste en settings.json.
class PhraseRingComponent : public juce::Component,
                            public juce::SettableTooltipClient,
                            public LanguageManager::Listener
{
public:
    enum class Mode
    {
        Auto = 0,
        Beats8 = 8,
        Beats16 = 16,
        Beats32 = 32
    };

    explicit PhraseRingComponent(AudioEngine& engine);
    ~PhraseRingComponent() override;

    void updateFromEngine();
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void languageChanged() override;

    Mode getMode() const noexcept { return currentMode; }
    int getActivePhraseLength() const noexcept { return activePhraseLength; }

private:
    struct TrackFingerprint
    {
        bool loaded { false };
        double originalBpm { 0.0 };
        double durationSec { 0.0 };
        juce::uint32 sectionRev { 0 };
        juce::uint32 structureRev { 0 };
        juce::String filePath;

        bool operator!=(const TrackFingerprint& other) const noexcept
        {
            return loaded != other.loaded
                || std::abs(originalBpm - other.originalBpm) > 1e-6
                || std::abs(durationSec - other.durationSec) > 1e-4
                || sectionRev != other.sectionRev
                || structureRev != other.structureRev
                || filePath != other.filePath;
        }
    };

    int resolveMasterDeckIndex() const noexcept;
    void loadModeFromSettings();
    void saveModeToSettings() const;
    void updateTooltip();

    AudioEngine& audioEngine;

    Mode currentMode { Mode::Auto };
    int activePhraseLength { 16 };
    int lastMasterIndex { 0 };
    TrackFingerprint lastMasterFingerprint;
    int cachedAutoPhraseLength { 16 };

    std::array<bool, 2> deckReady { { false, false } };
    std::array<double, 2> deckPhase { { -1.0, -1.0 } };

    Mode lastTooltipMode { Mode::Auto };
    int lastTooltipLength { -1 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PhraseRingComponent)
};
