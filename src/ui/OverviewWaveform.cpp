#include "OverviewWaveform.h"
#include "../services/WaveformTheme.h"
#include "UiPalette.h"

OverviewWaveform::OverviewWaveform(DeckPlayer& player, juce::Colour deckAccent, int deckIndex)
    : deck(player), accent(deckAccent), deckIdx(deckIndex)
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

OverviewWaveform::~OverviewWaveform()
{
}

void OverviewWaveform::seekToMouse(juce::Point<float> pos)
{
    const float span = verticalMode ? static_cast<float>(getHeight()) : static_cast<float>(getWidth());
    if (span <= 0.0f)
        return;

    const float coord = verticalMode ? pos.y : pos.x;
    float norm = juce::jlimit(0.0f, 1.0f, coord / span);
    if (isVideoProgressActive())
    {
        if (onVideoSeek)
            onVideoSeek((double)norm * videoDur);
        repaint();
        return;
    }

    double dur = deck.getLengthInSeconds();
    if (dur > 0.0)
    {
        deck.setPosition((double)norm * dur);
        repaint();
    }
}

void OverviewWaveform::mouseDown(const juce::MouseEvent& e)
{
    seekToMouse(e.position);
}

void OverviewWaveform::mouseDrag(const juce::MouseEvent& e)
{
    seekToMouse(e.position);
}

void OverviewWaveform::updateWaveform()
{
    repaint();
}

void OverviewWaveform::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    float width = bounds.getWidth();
    float height = bounds.getHeight();
    float halfWidth = width * 0.5f;
    float halfHeight = height * 0.5f;

    // Background #111317
    g.setColour(juce::Colour::fromRGB(17, 19, 23));
    g.fillRoundedRectangle(bounds, 3.0f);

    g.setColour(juce::Colour::fromRGB(36, 40, 50));
    g.drawRoundedRectangle(bounds, 3.0f, 1.0f);

    // Center baseline
    g.setColour(juce::Colour::fromRGB(35, 39, 48));
    if (verticalMode)
        g.drawVerticalLine((int)halfWidth, bounds.getY(), bounds.getBottom());
    else
        g.drawHorizontalLine((int)halfHeight, bounds.getX(), bounds.getRight());

    double dur = deck.getLengthInSeconds();
    if ((!deck.isLoaded() || dur <= 0.0) && !isVideoProgressActive())
    {
        return;
    }

    if (isVideoProgressActive())
    {
        // Barra de progreso plana para video YouTube (sin picos locales):
        // tramo reproducido en acento tenue + aguja.
        if (verticalMode)
        {
            float playedY = (float)(videoPos / videoDur) * height;
            g.setColour(accent.withAlpha(0.35f));
            g.fillRoundedRectangle(0.0f, 0.0f, width, playedY, 3.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
            g.drawLine(0.0f, playedY, width, playedY, 4.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75));
            g.drawLine(0.0f, playedY, width, playedY, 1.5f);
        }
        else
        {
            float playedX = (float)(videoPos / videoDur) * width;
            g.setColour(accent.withAlpha(0.35f));
            g.fillRoundedRectangle(0.0f, 0.0f, playedX, height, 3.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
            g.drawLine(playedX, 0.0f, playedX, height, 4.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75));
            g.drawLine(playedX, 0.0f, playedX, height, 1.5f);
        }
        return;
    }

    const double position = deck.getPosition();
    for (const auto& section : deck.getSections())
    {
        const bool active = position >= section.startSec && position < section.endSec;
        if (verticalMode)
        {
            const float top = static_cast<float>(section.startSec / dur) * height;
            const float bottom = static_cast<float>(section.endSec / dur) * height;
            g.setColour(sectionColour(section.type).withAlpha(active ? 0.22f : 0.12f));
            g.fillRect(1.0f, top, width - 2.0f, bottom - top);
            g.setColour(sectionColour(section.type).withAlpha(0.75f));
            g.fillRect(1.0f, top, 2.5f, bottom - top);
        }
        else
        {
            const float left = static_cast<float>(section.startSec / dur) * width;
            const float right = static_cast<float>(section.endSec / dur) * width;
            g.setColour(sectionColour(section.type).withAlpha(active ? 0.22f : 0.12f));
            g.fillRect(left, 1.0f, right - left, height - 2.0f);
            g.setColour(sectionColour(section.type).withAlpha(0.7f));
            g.fillRect(left, 1.0f, right - left, 2.0f);
        }
    }

    const auto& low = deck.getPeaksLow();
    const auto& mid = deck.getPeaksMid();
    const auto& high = deck.getPeaksHigh();

    if (!low.empty())
    {
        size_t numPeaks = low.size();

        if (verticalMode)
        {
            for (int y = 0; y < (int)height; ++y)
            {
                size_t idx = static_cast<size_t>((float)y / height * (float)numPeaks);
                if (idx >= numPeaks) idx = numPeaks - 1;

                float lAmp = low[idx] * halfWidth;
                float mAmp = mid[idx] * halfWidth;
                float hAmp = high[idx] * halfWidth;

                g.setColour(WaveformTheme::low(deckIdx));
                g.fillRect(halfWidth - lAmp * 0.8f, (float)y, lAmp * 1.6f, 1.0f);

                g.setColour(WaveformTheme::mid(deckIdx));
                g.fillRect(halfWidth - mAmp * 0.9f, (float)y, mAmp * 1.8f, 1.0f);

                g.setColour(WaveformTheme::high(deckIdx));
                g.fillRect(halfWidth - hAmp, (float)y, hAmp * 2.0f, 1.0f);
            }
        }
        else
        {
            for (int x = 0; x < (int)width; ++x)
            {
                size_t idx = static_cast<size_t>((float)x / width * (float)numPeaks);
                if (idx >= numPeaks) idx = numPeaks - 1;

                float lAmp = low[idx] * halfHeight;
                float mAmp = mid[idx] * halfHeight;
                float hAmp = high[idx] * halfHeight;

                // 1. Low frequency bass base (tema de esta bandeja)
                g.setColour(WaveformTheme::low(deckIdx));
                g.fillRect((float)x, halfHeight - lAmp * 0.8f, 1.0f, lAmp * 1.6f);

                // 2. Mid frequency vocals/leads (tema de esta bandeja)
                g.setColour(WaveformTheme::mid(deckIdx));
                g.fillRect((float)x, halfHeight - mAmp * 0.9f, 1.0f, mAmp * 1.8f);

                // 3. High frequency transients (tema de esta bandeja)
                g.setColour(WaveformTheme::high(deckIdx));
                g.fillRect((float)x, halfHeight - hAmp, 1.0f, hAmp * 2.0f);
            }
        }
    }

    // Active Loop Region
    if (deck.isLooping())
    {
        if (verticalMode)
        {
            float loopStartY = (float)(deck.getLoopStart() / dur) * height;
            float loopHeightY = (float)(deck.getLoopLength() / dur) * height;

            g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(0.35f));
            g.fillRect(0.0f, loopStartY, width, loopHeightY);
            g.setColour(UiPalette::accentBright);
            g.drawRect(0.0f, loopStartY, width, loopHeightY, 1.0f);
        }
        else
        {
            float loopStartX = (float)(deck.getLoopStart() / dur) * width;
            float loopWidthX = (float)(deck.getLoopLength() / dur) * width;

            g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(0.35f));
            g.fillRect(loopStartX, 0.0f, loopWidthX, height);
            g.setColour(UiPalette::accentBright);
            g.drawRect(loopStartX, 0.0f, loopWidthX, height, 1.0f);
        }
    }

    // Hot Cue Markers (F1: paleta por índice, la misma que los pads)
    for (int i = 0; i < DeckPlayer::numHotCues; ++i)
    {
        if (deck.hasHotCue(i))
        {
            g.setColour(DeckPlayer::hotCueColour(i));
            if (verticalMode)
            {
                float cueY = (float)(deck.getHotCue(i) / dur) * height;
                g.drawHorizontalLine((int)cueY, 0.0f, width);

                juce::Path flag;
                flag.startNewSubPath(0.0f, cueY);
                flag.lineTo(0.0f, cueY + 8.0f);
                flag.lineTo(7.0f, cueY);
                flag.closeSubPath();
                g.fillPath(flag);
            }
            else
            {
                float cueX = (float)(deck.getHotCue(i) / dur) * width;
                g.drawVerticalLine((int)cueX, 0.0f, height);

                // Cue flag marker
                juce::Path flag;
                flag.startNewSubPath(cueX, 0.0f);
                flag.lineTo(cueX + 8.0f, 0.0f);
                flag.lineTo(cueX, 7.0f);
                flag.closeSubPath();
                g.fillPath(flag);
            }
        }
    }

    // Playhead Needle
    double currentPos = deck.getPosition();
    if (verticalMode)
    {
        float needleY = (float)(currentPos / dur) * height;

        // Darkened played portion
        g.setColour(juce::Colours::black.withAlpha(0.25f));
        g.fillRect(0.0f, 0.0f, width, needleY);

        // Glowing needle line
        g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
        g.drawLine(0.0f, needleY, width, needleY, 4.0f);

        g.setColour(juce::Colour::fromRGB(255, 51, 75));
        g.drawLine(0.0f, needleY, width, needleY, 1.5f);
    }
    else
    {
        float needleX = (float)(currentPos / dur) * width;

        // Darkened played portion
        g.setColour(juce::Colours::black.withAlpha(0.25f));
        g.fillRect(0.0f, 0.0f, needleX, height);

        // Glowing needle line
        g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
        g.drawLine(needleX, 0.0f, needleX, height, 4.0f);

        g.setColour(juce::Colour::fromRGB(255, 51, 75));
        g.drawLine(needleX, 0.0f, needleX, height, 1.5f);
    }
}
