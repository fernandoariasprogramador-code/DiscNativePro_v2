#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/AudioEngine.h"
#include "ChannelStripComponent.h"
#include "CenterColumnComponent.h"

class MixerComponent : public juce::Component
{
public:
    MixerComponent(AudioEngine& engine);
    ~MixerComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    // P52/P53: modo ONDA cambia la onda central por los faders de bandeja.
    void setOndaMode(bool active);
    void setAiMixMode(bool active);
    void setRadioAiMode(bool active);
    AiMixControlPanel& getAiMixPanel() { return centerColumn.getAiMixPanel(); }
    RadioAiControlPanel& getRadioAiPanel() { return centerColumn.getRadioAiPanel(); }
    VerticalWaveform& getVerticalWaveform() { return centerColumn.getVerticalWaveform(); }

private:
    ChannelStripComponent channel1;
    CenterColumnComponent centerColumn;
    ChannelStripComponent channel2;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixerComponent)
};
