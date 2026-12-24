#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/DjMixer.h"
#include "FxSlotComponent.h"
#include "DjButton.h"
#include <functional>

class FxPanelComponent : public juce::Component
{
public:
    FxPanelComponent(DjMixer& djMixer);
    ~FxPanelComponent() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    bool isExpanded() const noexcept { return expanded; }
    int getPreferredHeight() const noexcept { return expanded ? 88 : 44; }
    std::function<void()> onExpandedChanged;

private:
    DjMixer& mixer;

    // Deck 1 FX slots
    FxSlotComponent slot1_1;
    FxSlotComponent slot1_2;
    FxSlotComponent slot1_3;

    // Center divider: Mode selector + "+ FX" expand button
    juce::Label fxTitleLabel;
    DjButton manualBtn;
    DjButton instantBtn;
    DjButton expandBtn;
    bool isInstantMode { false };
    bool expanded { false };

    // Deck 2 FX slots
    FxSlotComponent slot2_1;
    FxSlotComponent slot2_2;
    FxSlotComponent slot2_3;

    void updateModeButtons();
    void updateExpandState();
    // F9: persistencia del macro de filtro (settings.json «fxMacro»).
    void applyMacroSettings();
    void saveMacroSettings();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(FxPanelComponent)
};
