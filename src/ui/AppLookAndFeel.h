#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "AppFonts.h"
#include "UiPalette.h"

// P37: sustituye el sans/mono de JUCE por las caras embebidas, eligiendo el
// peso real (Bold de la familia, no sintetizado). setDefaultSansSerifTypeface
// a secas ignoraría el bold, por eso la sustitución va por este override.
class AppLookAndFeel : public juce::LookAndFeel_V4
{
public:
    AppLookAndFeel()
    {
        setColour(juce::ScrollBar::backgroundColourId, UiPalette::scrollbarTrack);
        setColour(juce::ScrollBar::trackColourId, UiPalette::scrollbarTrack);
        setColour(juce::ScrollBar::thumbColourId, UiPalette::scrollbarThumb);
        setColour(juce::PopupMenu::backgroundColourId, UiPalette::bgCard);
        setColour(juce::PopupMenu::textColourId, UiPalette::textPrimary);
        setColour(juce::PopupMenu::highlightedBackgroundColourId, UiPalette::aiViolet.withAlpha(0.28f));
        setColour(juce::PopupMenu::highlightedTextColourId, UiPalette::textPrimary);
    }

    juce::Typeface::Ptr getTypefaceForFont (const juce::Font& font) override
    {
        const auto name = font.getTypefaceName();
        const bool bold = font.isBold();
        juce::Typeface::Ptr face;

        if (name == juce::Font::getDefaultSansSerifFontName() || name == "Sora")
            face = bold ? AppFonts::sansBold() : AppFonts::sansRegular();
        else if (name == "Menlo" || name == juce::Font::getDefaultMonospacedFontName() || name == "JetBrains Mono")
            face = bold ? AppFonts::monoBold() : AppFonts::monoRegular();

        // Sora no publica itálica: el único italic de la app cae a regular.
        // Si una cara no cargó, se degrada al comportamiento base de JUCE.
        if (face != nullptr)
            return face;

        return juce::LookAndFeel_V4::getTypefaceForFont (font);
    }

    int getDefaultScrollbarWidth() override
    {
        return 7;
    }

    void drawScrollbar (juce::Graphics& g,
                        juce::ScrollBar& scrollbar,
                        int x, int y, int width, int height,
                        bool isScrollbarVertical,
                        int thumbStartPosition,
                        int thumbSize,
                        bool isMouseOver,
                        bool isMouseDown) override
    {
        juce::ignoreUnused(scrollbar);
        const auto trackBounds = juce::Rectangle<int>(x, y, width, height).toFloat();
        g.setColour(UiPalette::scrollbarTrack);
        g.fillRect(trackBounds);

        if (thumbSize <= 0)
            return;

        juce::Rectangle<float> thumb;
        if (isScrollbarVertical)
        {
            const float pad = juce::jmax(1.0f, (float)width * 0.18f);
            thumb = juce::Rectangle<float>((float)x + pad, (float)thumbStartPosition + 1.0f,
                                           juce::jmax(2.0f, (float)width - pad * 2.0f),
                                           juce::jmax(8.0f, (float)thumbSize - 2.0f));
        }
        else
        {
            const float pad = juce::jmax(1.0f, (float)height * 0.18f);
            thumb = juce::Rectangle<float>((float)thumbStartPosition + 1.0f, (float)y + pad,
                                           juce::jmax(8.0f, (float)thumbSize - 2.0f),
                                           juce::jmax(2.0f, (float)height - pad * 2.0f));
        }

        const auto thumbCol = (isMouseOver || isMouseDown)
            ? UiPalette::scrollbarThumbHover
            : UiPalette::scrollbarThumb;
        g.setColour(thumbCol);
        g.fillRoundedRectangle(thumb, 3.0f);
    }
};
