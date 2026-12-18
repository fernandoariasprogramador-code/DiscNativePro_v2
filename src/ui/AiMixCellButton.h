#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DjButton.h"
#include "UiPalette.h"
#include "../services/LanguageManager.h"
#include <functional>

/**
 * Reusable table cell button for the "AUTOMIX IA" / "AI MIX" column.
 * Tracks the bound row key so TableListBox cell recycling never leaks visual
 * feedback or stale callbacks across scroll/sort operations.
 */
class AiMixCellButton : public juce::Component
{
public:
    enum class VisualState { Idle, Downloading, Added };

    AiMixCellButton()
    {
        btn.setFontSize(10.0f);
        btn.setCornerRadius(3.0f);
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
        const juce::String expectedKey = trackKey;
        applyVisualState(VisualState::Added);
        juce::Timer::callAfterDelay(800,
            [safe = juce::Component::SafePointer<AiMixCellButton>(this), expectedKey]() {
                if (safe != nullptr && safe->trackKey == expectedKey && safe->currentState == VisualState::Added)
                    safe->applyVisualState(VisualState::Idle);
            });
    }

    void resized() override
    {
        auto area = getLocalBounds();
        const int btnH = juce::jmin(24, area.getHeight() - 4);
        const int y = (area.getHeight() - btnH) / 2;
        btn.setBounds(area.getX() + 4, y, juce::jmax(20, area.getWidth() - 8), btnH);
    }

private:
    void updateTooltip()
    {
        if (currentState == VisualState::Downloading)
        {
            btn.setTooltip(LanguageManager::trUtf8("Descargando audio a caché temporal...",
                                                   "Downloading audio to temp cache..."));
        }
        else
        {
            btn.setTooltip(LanguageManager::trUtf8("Enviar a la cola de Automix IA",
                                                   "Send to AI Automix queue"));
        }
    }

    void applyVisualState(VisualState state)
    {
        currentState = state;
        switch (state)
        {
            case VisualState::Idle:
                btn.setFontSize(10.0f);
                btn.setText("+ AI MIX");
                btn.setCustomColours(UiPalette::accent.withAlpha(0.18f),
                                     UiPalette::accentBright,
                                     UiPalette::accentBright,
                                     UiPalette::accent.withAlpha(0.45f));
                break;

            case VisualState::Downloading:
                btn.setFontSize(9.0f);
                btn.setText(LanguageManager::trUtf8("Bajando...", "Downloading..."));
                btn.setCustomColours(juce::Colour::fromRGB(245, 158, 11).withAlpha(0.20f),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(245, 158, 11).withAlpha(0.45f));
                break;

            case VisualState::Added:
                btn.setFontSize(10.0f);
                btn.setText(juce::String::fromUTF8("\xE2\x9C\x93"));
                btn.setCustomColours(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.24f),
                                     juce::Colour::fromRGB(52, 211, 153),
                                     juce::Colour::fromRGB(52, 211, 153),
                                     juce::Colour::fromRGB(16, 185, 129).withAlpha(0.50f));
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
