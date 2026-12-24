#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/AudioEngine.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"
#include <functional>

/**
 * Panel dedicado CURVA MIX (AutoMix) intercambiable con la columna central del mezclador.
 * Preserva siempre visibles las perillas de EQ/Stems, MASTER, PHONES, Crossfader y Faders 1/2.
 */
class AiMixControlPanel : public juce::Component,
                          public LanguageManager::Listener
{
public:
    explicit AiMixControlPanel(AudioEngine& engine);
    ~AiMixControlPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void languageChanged() override;

    // Sincroniza estado visual desde AudioEngine / settings (sin feedback loop)
    void syncFromEngine();

    std::function<void()> onMixWindowChanged;
    std::function<void()> onTransitionDurationChanged;
    std::function<void()> onCrossfaderCurveChanged;
    std::function<void()> onMixNowClicked;

private:
    class MixRangeLookAndFeel;
    std::unique_ptr<MixRangeLookAndFeel> rangeLookAndFeel;

    void refreshLanguage();
    void updateWindowLabel(int minPct, int maxPct);
    void updateDurationButtons(int beats);
    void updateCurveButtons(AutomixCrossfaderCurve curve);
    void updateBassLoopButton(bool engaged);

    AudioEngine& audioEngine;

    juce::Label titleLabel;
    juce::Label mixWindowLabel;
    juce::Slider mixWindowSlider;

    juce::Label durationLabel;
    DjButton dur8Btn { "8B" };
    DjButton dur16Btn { "16B" };
    DjButton dur32Btn { "32B" };
    DjButton durCutBtn { "CORTE" };

    juce::Label curveLabel;
    DjButton curveSmoothBtn { "Suave" };
    DjButton curveClubBtn { "Club" };
    DjButton curveCutBtn { "Corte" };

    DjButton bassLoopBtn { "BASE 4B" };
    DjButton mixNowBtn { "MEZCLAR YA" };

    bool suppressSliderCallback { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AiMixControlPanel)
};
