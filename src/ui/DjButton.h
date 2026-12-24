#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "LucideIcons.h"
#include <optional>

class DjButton : public juce::Button
{
public:
    DjButton(const juce::String& buttonName = {})
        : Button(buttonName), buttonText(buttonName)
    {
    }

    void setIcon(LucideIcons::IconType type, float size = 15.0f)
    {
        if (icon.has_value() && *icon == type && std::abs(iconSize - size) < 0.01f)
            return;
        icon = type;
        iconSize = size;
        repaint();
    }

    void clearIcon()
    {
        if (!icon.has_value())
            return;
        icon.reset();
        repaint();
    }

    void setText(const juce::String& newText)
    {
        if (buttonText == newText)
            return;
        buttonText = newText;
        repaint();
    }

    const juce::String& getText() const { return buttonText; }

    void setCustomColours(juce::Colour bg,
                          juce::Colour textCol,
                          juce::Colour iconCol,
                          juce::Colour border = juce::Colours::transparentBlack)
    {
        if (bgColour == bg && textColour == textCol && iconColour == iconCol && borderColour == border)
            return;
        bgColour = bg;
        textColour = textCol;
        iconColour = iconCol;
        borderColour = border;
        repaint();
    }

    void setCornerRadius(float r)
    {
        if (std::abs(cornerRadius - r) < 0.01f)
            return;
        cornerRadius = r;
        repaint();
    }

    void setFontSize(float fs)
    {
        if (std::abs(fontSize - fs) < 0.01f)
            return;
        fontSize = fs;
        repaint();
    }

    void setBorderWidth(float bw)
    {
        if (std::abs(borderWidth - bw) < 0.01f)
            return;
        borderWidth = bw;
        repaint();
    }

    void setIndicatorDot(bool show, juce::Colour col = juce::Colours::white)
    {
        if (showIndicatorDot == show && indicatorDotColour == col)
            return;
        showIndicatorDot = show;
        indicatorDotColour = col;
        repaint();
    }

    // Layout apilado (menus verticales tipo sidebar): icono centrado arriba,
    // etiqueta centrada debajo. Default: icono + texto en linea.
    void setStackedLayout(bool stacked) { stackedLayout = stacked; repaint(); }

    // Icono + texto alineados a la izquierda (listas/árboles tipo Finder).
    void setAlignLeft(bool left) { alignLeft = left; repaint(); }

    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        auto bounds = getLocalBounds().toFloat();

        auto bg = bgColour;
        if (shouldDrawButtonAsDown)
            bg = bg.darker(0.18f);
        else if (shouldDrawButtonAsHighlighted)
            bg = bg.brighter(0.12f);

        g.setColour(bg);
        g.fillRoundedRectangle(bounds.reduced(1.0f), cornerRadius);

        if (!bg.isTransparent() && !shouldDrawButtonAsDown)
        {
            g.setColour(juce::Colours::white.withAlpha(0.06f));
            g.drawLine(bounds.getX() + 3.0f, bounds.getY() + 1.4f,
                       bounds.getRight() - 3.0f, bounds.getY() + 1.4f, 0.9f);
        }

        auto border = borderColour.isTransparent() ? bg.brighter(0.2f) : borderColour;
        if (shouldDrawButtonAsHighlighted)
            border = border.brighter(0.25f);

        g.setColour(border);
        g.drawRoundedRectangle(bounds.reduced(1.0f), cornerRadius, borderWidth);

        if (showIndicatorDot)
        {
            const float dotR = 2.8f;
            const float dotX = bounds.getRight() - 8.5f;
            const float dotY = bounds.getCentreY();
            g.setColour(indicatorDotColour.withAlpha(0.32f));
            g.fillEllipse(dotX - dotR * 1.7f, dotY - dotR * 1.7f, dotR * 3.4f, dotR * 3.4f);
            g.setColour(indicatorDotColour);
            g.fillEllipse(dotX - dotR, dotY - dotR, dotR * 2.0f, dotR * 2.0f);
        }

        if (icon.has_value() && buttonText.isNotEmpty())
        {
            if (stackedLayout)
            {
                auto font = juce::FontOptions(fontSize, juce::Font::bold);

                auto iconArea = juce::Rectangle<float>(bounds.getCentreX() - iconSize * 0.5f,
                                                       bounds.getY() + 5.0f,
                                                       iconSize, iconSize);
                LucideIcons::draw(g, *icon, iconArea, iconColour, 1.8f);

                auto textArea = juce::Rectangle<float>(bounds.getX(),
                                                       iconArea.getBottom() + 2.0f,
                                                       bounds.getWidth(),
                                                       bounds.getBottom() - iconArea.getBottom() - 2.0f);
                g.setColour(textColour);
                g.setFont(font);
                g.drawText(buttonText, textArea, juce::Justification::centredTop, false);
                return;
            }

            // Measure total width to centre both icon and text
            auto font = juce::FontOptions(fontSize, juce::Font::bold);
            juce::GlyphArrangement ga;
            ga.addLineOfText(juce::Font(font), buttonText, 0.0f, 0.0f);
            float textWidth = ga.getBoundingBox(0, -1, false).getWidth();

            float gap = 5.0f;
            float totalWidth = iconSize + gap + textWidth;
            float startX = (bounds.getWidth() - totalWidth) * 0.5f;
            if (alignLeft)
                startX = 7.0f;
            if (startX < 4.0f) startX = 4.0f;

            auto iconArea = juce::Rectangle<float>(startX, (bounds.getHeight() - iconSize) * 0.5f, iconSize, iconSize);
            LucideIcons::draw(g, *icon, iconArea, iconColour, 1.8f);

            auto textArea = juce::Rectangle<float>(startX + iconSize + gap, 0.0f, textWidth + 8.0f, bounds.getHeight());
            if (alignLeft)
            {
                // Toda la anchura restante: textos largos se recortan con "…"
                // en el borde del botón en vez de salirse de él.
                textArea.setWidth(bounds.getRight() - textArea.getX() - (showIndicatorDot ? 14.0f : 2.0f));
            }
            else if (showIndicatorDot)
            {
                startX = juce::jmax(4.0f, (bounds.getWidth() - 12.0f - totalWidth) * 0.5f);
                iconArea.setX(startX);
                textArea.setX(startX + iconSize + gap);
            }
            g.setColour(textColour);
            g.setFont(font);
            g.drawText(buttonText, textArea, juce::Justification::centredLeft, alignLeft);
        }
        else if (icon.has_value())
        {
            auto iconArea = bounds.withSizeKeepingCentre(iconSize, iconSize);
            LucideIcons::draw(g, *icon, iconArea, iconColour, 1.8f);
        }
        else
        {
            auto textBounds = showIndicatorDot ? bounds.withTrimmedRight(11.0f) : bounds;
            g.setColour(textColour);
            g.setFont(juce::FontOptions(fontSize, juce::Font::bold));
            g.drawText(buttonText, textBounds, juce::Justification::centred, false);
        }
    }

private:
    std::optional<LucideIcons::IconType> icon;
    juce::String buttonText;
    float iconSize { 15.0f };
    float cornerRadius { 3.0f };
    float fontSize { 11.5f };
    float borderWidth { 1.0f };
    bool showIndicatorDot { false };
    juce::Colour indicatorDotColour { juce::Colours::white };
    bool stackedLayout { false };
    bool alignLeft { false };

    juce::Colour bgColour { juce::Colour::fromRGB(24, 26, 34) };
    juce::Colour textColour { juce::Colours::white };
    juce::Colour iconColour { juce::Colour::fromRGB(156, 163, 175) };
    juce::Colour borderColour { juce::Colour::fromRGB(38, 43, 56) };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DjButton)
};
