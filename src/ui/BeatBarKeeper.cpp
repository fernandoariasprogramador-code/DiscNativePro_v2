#include "BeatBarKeeper.h"
#include "PhraseBeatMath.h"
#include "UiPalette.h"

BeatBarKeeper::BeatBarKeeper()
{
    setOpaque(false);
    setInterceptsMouseClicks(false, false);
}

void BeatBarKeeper::updateFromDecks(const DeckPlayer& deck1, const DeckPlayer& deck2)
{
    const DeckPlayer* decks[2] = { &deck1, &deck2 };
    bool changed = false;

    for (int i = 0; i < 2; ++i)
    {
        const auto& d = *decks[i];
        const bool loaded = d.isLoaded();
        const double bpm = d.getOriginalBpm();
        const bool ready = loaded && bpm > 0.0;
        const int beat = ready
            ? PhraseBeatMath::computeActiveBeatIndex(true, bpm, d.getPosition(), d.getFirstBeatOffset())
            : -1;

        if (ready != lastReady[static_cast<size_t>(i)] || beat != lastBeat[static_cast<size_t>(i)])
        {
            lastReady[static_cast<size_t>(i)] = ready;
            lastBeat[static_cast<size_t>(i)] = beat;
            changed = true;
        }
    }

    if (changed)
        repaint();
}

void BeatBarKeeper::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    if (bounds.getWidth() < 16.0f || bounds.getHeight() < 10.0f)
        return;

    // Fondo sutil tipo píldora para garantizar contraste sobre la onda
    juce::Path bgPath;
    bgPath.addRoundedRectangle(bounds.reduced(0.5f), 4.0f);
    g.setColour(juce::Colour::fromRGB(14, 16, 22).withAlpha(0.90f));
    g.fillPath(bgPath);
    g.setColour(juce::Colour::fromRGB(38, 43, 56).withAlpha(0.85f));
    g.strokePath(bgPath, juce::PathStrokeType(1.0f));

    auto inner = bounds.reduced(4.0f, 3.0f);
    constexpr float rowGap = 2.5f;
    constexpr float colGap = 3.0f;
    const float rowH = std::max(3.0f, (inner.getHeight() - rowGap) * 0.5f);
    const float capW = std::max(4.0f, (inner.getWidth() - colGap * 3.0f) / 4.0f);
    const float corner = std::min(2.5f, rowH * 0.5f);

    const juce::Colour offFill = juce::Colour::fromRGB(26, 29, 38); // #1A1D26
    const juce::Colour offBorder = juce::Colour::fromRGB(40, 45, 58);

    for (int deckIdx = 0; deckIdx < 2; ++deckIdx)
    {
        const float y = inner.getY() + static_cast<float>(deckIdx) * (rowH + rowGap);
        const bool ready = lastReady[static_cast<size_t>(deckIdx)];
        const int activeBeat = lastBeat[static_cast<size_t>(deckIdx)];

        const juce::Colour activeFill = (deckIdx == 0)
            ? UiPalette::accentBright
            : UiPalette::waveHighDeckTwo;
        const juce::Colour accentBase = (deckIdx == 0)
            ? UiPalette::accent
            : UiPalette::deckTwoLoadFill;
        const juce::Colour downbeatIdleBorder = (deckIdx == 0)
            ? UiPalette::accentBright.withAlpha(0.55f)
            : UiPalette::waveHighDeckTwo.withAlpha(0.55f);

        for (int b = 0; b < 4; ++b)
        {
            const float x = inner.getX() + static_cast<float>(b) * (capW + colGap);
            const juce::Rectangle<float> capRect(x, y, capW, rowH);
            juce::Path capPath;
            capPath.addRoundedRectangle(capRect, corner);

            const bool isLit = ready && (b == activeBeat);
            const bool isDownbeat = (b == 0);

            if (isLit)
            {
                // Resplandor sutil del LED activo
                juce::Path glowPath;
                glowPath.addRoundedRectangle(capRect.expanded(0.8f), corner + 0.5f);
                g.setColour(accentBase.withAlpha(deckIdx == 0 ? 0.35f : 0.45f));
                g.fillPath(glowPath);

                g.setColour(activeFill);
                g.fillPath(capPath);

                if (isDownbeat)
                {
                    g.setColour(juce::Colours::white.withAlpha(0.80f));
                    g.strokePath(capPath, juce::PathStrokeType(1.0f));
                }
            }
            else
            {
                g.setColour(offFill);
                g.fillPath(capPath);
                g.setColour((ready && isDownbeat) ? downbeatIdleBorder : offBorder);
                g.strokePath(capPath, juce::PathStrokeType((ready && isDownbeat) ? 0.9f : 0.7f));
            }
        }
    }
}
