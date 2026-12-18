#include "MixerComponent.h"
#include "UiPalette.h"

MixerComponent::MixerComponent(AudioEngine& engine)
    : channel1(0, engine.getMixer().getChannel(0), UiPalette::accentBright),
      centerColumn(engine),
      channel2(1, engine.getMixer().getChannel(1), juce::Colour::fromRGB(148, 163, 184))
{
    centerColumn.onAiMixModeChanged = [this](bool active) {
        channel1.setAiMixMode(active);
        channel2.setAiMixMode(active);
    };
    addAndMakeVisible(channel1);
    addAndMakeVisible(centerColumn);
    addAndMakeVisible(channel2);
}

MixerComponent::~MixerComponent()
{
}

void MixerComponent::setOndaMode(bool active)
{
    centerColumn.setOndaMode(active);
    channel1.setOndaMode(active);
    channel2.setOndaMode(active);
    resized();
}

void MixerComponent::setAiMixMode(bool active)
{
    centerColumn.setAiMixMode(active);
    channel1.setAiMixMode(active);
    channel2.setAiMixMode(active);
    resized();
}

void MixerComponent::setRadioAiMode(bool active)
{
    centerColumn.setRadioAiMode(active);
    channel1.setAiMixMode(false);
    channel2.setAiMixMode(false);
    resized();
}

void MixerComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour::fromRGB(12, 13, 18));
}

void MixerComponent::resized()
{
    auto area = getLocalBounds();

    int stripWidth = 96;
    channel1.setBounds(area.removeFromLeft(stripWidth));
    channel2.setBounds(area.removeFromRight(stripWidth));
    centerColumn.setBounds(area);
}
