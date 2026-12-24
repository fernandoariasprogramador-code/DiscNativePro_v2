#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DjButton.h"
#include "../services/LanguageManager.h"
#include <functional>

class TopBarComponent : public juce::Component,
                        public juce::Timer,
                        public LanguageManager::Listener
{
public:
    TopBarComponent();
    ~TopBarComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void mouseUp(const juce::MouseEvent& event) override;
    void languageChanged() override;
    void refreshLanguage();

    enum class LayoutMode : int
    {
        TwoDecks = 0,
        Waves = 1,
        Ddj200 = 2
    };

    void setRecordingState(bool recording, double elapsedSeconds = 0.0);
    bool isRecordingActive() const { return isRecording; }
    void setFxActive(bool active);
    void setSmpActive(bool active);
    void setWavesActive(bool active);
    void setLayoutMode(LayoutMode mode);
    LayoutMode getLayoutMode() const { return currentLayoutMode; }
    void applyUiScale();

    std::function<void()> onRecClicked;
    std::function<void()> onFxClicked;
    std::function<void()> onSmpClicked;
    std::function<void()> onWavesClicked;
    std::function<void(LayoutMode)> onLayoutModeChanged;
    std::function<void(int scalePercent)> onUiScaleChanged;
    std::function<void()> onSettingsClicked;
    std::function<void()> onFullscreenClicked;
    std::function<void()> onPerfClicked;

private:
    void updateClock();
    void updateMemoryUsage();
    double getProcessMemoryMB();

    // Left buttons
    DjButton recButton;
    DjButton fxButton;
    DjButton smpButton;

    // Center logo (bounds del logo calculadas en resized() para que no se
    // separe del texto del título)
    juce::Label brandLabel;
    juce::Rectangle<float> discLogoBounds;

    // Right elements
    juce::Label ramLabel;
    juce::Label clockLabel;
    DjButton layoutBadge;
    DjButton scaleButton;
    DjButton perfButton;
    DjButton settingsButton;
    DjButton fullscreenButton;

    bool isRecording { false };
    bool isWavesActive { false };
    LayoutMode currentLayoutMode { LayoutMode::TwoDecks };
    double currentRecSeconds { 0.0 };
    juce::String timeString;
    juce::String memoryString;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TopBarComponent)
};
