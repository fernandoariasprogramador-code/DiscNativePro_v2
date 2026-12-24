#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DjButton.h"
#include "UiPalette.h"
#include "../services/LanguageManager.h"
#include <functional>

/**
 * Compact square cell button for the "COLA" / "QUEUE" column.
 * Shows "+" when idle and violet "✓" when already in the AutoMix queue.
 */
class AiMixCellButton : public juce::Component
{
public:
    enum class VisualState { Idle, Downloading, Added };

    AiMixCellButton()
    {
        btn.setFontSize(12.0f);
        btn.setCornerRadius(4.0f);
        btn.onClick = [this]() {
            if (onTrigger)
                onTrigger();
        };
        addAndMakeVisible(btn);
        applyVisualState(VisualState::Idle);
    }

    void configure(const juce::String& newTrackKey,
                   VisualState state,
                   std::function<void()> callback)
    {
        const bool keyChanged = (trackKey != newTrackKey);
        trackKey = newTrackKey;
        onTrigger = std::move(callback);
        if (keyChanged || currentState != state)
            applyVisualState(state);
        else
            updateTooltip();
    }

    void setTemporaryAddedFeedback()
    {
        applyVisualState(VisualState::Added);
    }

    void resized() override
    {
        auto area = getLocalBounds();
        const int side = juce::jlimit(20, 26, juce::jmin(area.getWidth() - 6, area.getHeight() - 6));
        btn.setBounds(area.withSizeKeepingCentre(side, side));
    }

private:
    void updateTooltip()
    {
        if (currentState == VisualState::Downloading)
        {
            btn.setTooltip(LanguageManager::trUtf8("Descargando audio a caché temporal...",
                                                   "Downloading audio to temp cache..."));
        }
        else if (currentState == VisualState::Added)
        {
            btn.setTooltip(LanguageManager::trUtf8("Ya está en la cola de AutoMix",
                                                   "Already in the AutoMix queue"));
        }
        else
        {
            btn.setTooltip(LanguageManager::trUtf8("Agregar a la cola de AutoMix",
                                                   "Add to AutoMix queue"));
        }
    }

    void applyVisualState(VisualState state)
    {
        currentState = state;
        switch (state)
        {
            case VisualState::Idle:
                btn.setFontSize(13.0f);
                btn.setText("+");
                btn.setBorderWidth(1.0f);
                btn.setCustomColours(UiPalette::hwKeyBg,
                                     UiPalette::hwKeyText,
                                     UiPalette::hwActiveLed,
                                     UiPalette::hwKeyBorder);
                break;

            case VisualState::Downloading:
                btn.setFontSize(10.0f);
                btn.setText("...");
                btn.setBorderWidth(1.0f);
                btn.setCustomColours(juce::Colour::fromRGB(245, 158, 11).withAlpha(0.20f),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(245, 158, 11).withAlpha(0.55f));
                break;

            case VisualState::Added:
                btn.setFontSize(12.5f);
                btn.setText(juce::String::fromUTF8("\xE2\x9C\x93"));
                btn.setBorderWidth(1.5f);
                btn.setCustomColours(UiPalette::hwActiveBg,
                                     UiPalette::hwActiveLed,
                                     UiPalette::hwActiveLed,
                                     UiPalette::hwActiveBorder);
                break;
        }
        updateTooltip();
    }

    DjButton btn;
    juce::String trackKey;
    VisualState currentState { VisualState::Idle };
    std::function<void()> onTrigger;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AiMixCellButton)
};
