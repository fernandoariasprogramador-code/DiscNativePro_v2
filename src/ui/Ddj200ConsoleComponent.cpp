#include "Ddj200ConsoleComponent.h"
#include "PlatterRotationTracker.h"
#include "UiPalette.h"
#include "UiTypeScale.h"
#include "BpmFormat.h"
#include "TimeFormat.h"
#include "LucideIcons.h"
#include "../services/YouTubeService.h"
#include "../services/WaveformTheme.h"
#include "../services/StemSeparationService.h"
#include "../audio/StemDspMath.h"
#include <cmath>

namespace
{
inline float ddjStemGainToKnob(float gain) noexcept
{
    const float g = juce::jlimit(0.0f, 1.5f, gain);
    return (g <= 1.0f) ? (g * 0.5f) : (0.5f + (g - 1.0f));
}
}

namespace
{
constexpr float kPi = juce::MathConstants<float>::pi;
constexpr float kTwoPi = juce::MathConstants<float>::twoPi;

juce::String formatTrackTime(double seconds)
{
    return TimeFormat::formatMmSs(seconds);
}

const char* transitionPresetName(int presetIdx)
{
    switch (presetIdx)
    {
        case 0: return "Filter+Echo";
        case 1: return "Echo Wash";
        case 2: return "HPF Sweep";
        case 3: return "Brake Cut";
        default: return "Filter+Echo";
    }
}
} // namespace

// =============================================================================
// Sub-widgets Hardware Pioneer DDJ-200
// =============================================================================

class Ddj200ConsoleComponent::JogWidget : public juce::Component,
                                         private juce::Timer
{
public:
    JogWidget(DeckPlayer& player, juce::Colour accentCol, std::function<bool()> shiftQuery)
        : deck(player), accent(accentCol), isShiftFn(std::move(shiftQuery))
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        startTimerHz(60);
    }

    ~JogWidget() override
    {
        stopTimer();
    }

    void visibilityChanged() override
    {
        if (isVisible())
        {
            rotationTracker.reset(angleRad);
            startTimerHz(60);
        }
        else
        {
            stopTimer();
        }
    }

    void updateFromDeck()
    {
        if (scratching || bending || searching)
            return;

        if (isTimerRunning() && deck.isPlaying())
            return;

        const bool angleChanged = rotationTracker.step(deck);
        const bool infoChanged = checkOledMetadataChanged();
        if (angleChanged)
            angleRad = rotationTracker.getAngleRadians();
        if (angleChanged || infoChanged)
            repaint();
    }

    void timerCallback() override
    {
        if (!isVisible() || scratching || bending || searching)
            return;

        const bool angleChanged = rotationTracker.step(deck);
        const bool infoChanged = checkOledMetadataChanged();
        if (angleChanged)
            angleRad = rotationTracker.getAngleRadians();
        if (angleChanged || infoChanged)
            repaint();
    }

    static constexpr float kCenterPlatterFactor = 0.54f;

    static void resolveOledTrackLabels(const DeckPlayer& srcDeck, juce::String& outTitle, juce::String& outArtist)
    {
        if (!srcDeck.isLoaded())
        {
            outTitle.clear();
            outArtist.clear();
            return;
        }

        outTitle = srcDeck.getTrackTitle().replaceCharacter('_', ' ').trim();
        if (outTitle.isEmpty())
            outTitle = srcDeck.getCurrentFile().getFileNameWithoutExtension().replaceCharacter('_', ' ').trim();

        outArtist = srcDeck.getTrackArtist().trim();
        const bool genericArtist = outArtist.isEmpty()
                                || outArtist.equalsIgnoreCase("Artista Local")
                                || outArtist.equalsIgnoreCase("Local Artist");
        if (genericArtist)
        {
            outArtist.clear();
            const int sep = outTitle.indexOf(" - ");
            if (sep > 0)
            {
                const auto parsedArtist = outTitle.substring(0, sep).trim();
                const auto parsedTitle = outTitle.substring(sep + 3).trim();
                if (parsedArtist.isNotEmpty() && parsedTitle.isNotEmpty()
                    && !parsedArtist.equalsIgnoreCase("Artista Local")
                    && !parsedArtist.equalsIgnoreCase("Local Artist"))
                {
                    outArtist = parsedArtist;
                    outTitle = parsedTitle;
                }
            }
        }
    }

    bool checkOledMetadataChanged() const
    {
        const bool loaded = deck.isLoaded();
        if (loaded != cachedOledLoaded)
            return true;
        if (!loaded)
            return false;

        juce::String curTitle, curArtist;
        resolveOledTrackLabels(deck, curTitle, curArtist);
        const double curBpm = deck.getBpm();
        const juce::String curBpmTxt = (curBpm > 0.0) ? formatBpm(curBpm) : juce::String("--");
        const juce::String curKeyTxt = deck.getDisplayCamelot();
        const juce::String curRemTxt = TimeFormat::formatRemainingMmSs(deck.getPosition(), deck.getLengthInSeconds());
        return curTitle != cachedOledTitle
            || curArtist != cachedOledArtist
            || curBpmTxt != cachedOledBpm
            || curKeyTxt != cachedOledKey
            || curRemTxt != cachedOledRem;
    }

    void ensureCaches(int width, int height, float scale, bool activeGlow)
    {
        const bool sizeChanged = (width != cachedW || height != cachedH || std::abs(scale - cachedScale) > 0.01f);
        const bool glowChanged = (cachedGlow != activeGlow);
        const bool accentChanged = (cachedAccent != accent);
        const bool baseDirty = sizeChanged || glowChanged || accentChanged || !backdropCache.isValid() || !rotorCache.isValid();

        const float w = static_cast<float>(width);
        const float h = static_cast<float>(height);
        const float size = juce::jmin(w, h);
        if (size < 20.0f)
            return;

        const int imgW = std::max(1, juce::roundToInt(w * scale));
        const int imgH = std::max(1, juce::roundToInt(h * scale));
        const float cx = w * 0.5f;
        const float cy = h * 0.5f;
        const float outerR = size * 0.485f;
        const float platterR = outerR * 0.81f;
        const float centerR = platterR * kCenterPlatterFactor;

        if (baseDirty && (sizeChanged || glowChanged || accentChanged || !backdropCache.isValid()))
        {
            backdropCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
            juce::Graphics bg(backdropCache);
            bg.addTransform(juce::AffineTransform::scale(scale));

            const auto circle = juce::Rectangle<float>(cx - outerR, cy - outerR, outerR * 2.0f, outerR * 2.0f);

            // Sombra profunda del plato
            bg.setColour(juce::Colours::black.withAlpha(0.72f));
            bg.fillEllipse(circle.translated(0.0f, 3.5f).expanded(3.0f));

            // Aro exterior elevado con bisel radial + gradiente
            juce::ColourGradient outerBezel(juce::Colour::fromRGB(54, 60, 74), cx, cy - outerR,
                                            juce::Colour::fromRGB(14, 16, 22), cx, cy + outerR, false);
            bg.setGradientFill(outerBezel);
            bg.fillEllipse(circle);
            bg.setColour(juce::Colours::white.withAlpha(0.11f));
            bg.drawEllipse(circle.reduced(0.6f), 1.0f);
            bg.setColour(juce::Colours::black.withAlpha(0.55f));
            bg.drawEllipse(circle.reduced(outerR * 0.085f), 1.2f);

            // 54 muescas táctiles con caras opuestas luz / sombra (biselado real)
            for (int i = 0; i < 54; ++i)
            {
                const float a = static_cast<float>(i) * (kTwoPi / 54.0f);
                const float r0 = outerR * 0.922f;
                const float r1 = outerR * 0.986f;
                const float cosA = std::cos(a);
                const float sinA = std::sin(a);
                const float tx = -sinA * 0.9f;
                const float ty = cosA * 0.9f;
                const float x0 = cx + cosA * r0;
                const float y0 = cy + sinA * r0;
                const float x1 = cx + cosA * r1;
                const float y1 = cy + sinA * r1;

                bg.setColour(juce::Colours::black.withAlpha(0.60f));
                bg.drawLine(x0 + tx, y0 + ty, x1 + tx, y1 + ty, 1.4f);
                bg.setColour(juce::Colours::white.withAlpha(0.14f));
                bg.drawLine(x0 - tx * 0.6f, y0 - ty * 0.6f, x1 - tx * 0.6f, y1 - ty * 0.6f, 1.0f);
            }

            // Anillo luminoso multi-paso (4 trazos difusos + núcleo brillante)
            const float ringR = outerR * 0.875f;
            const auto ringRect = juce::Rectangle<float>(cx - ringR, cy - ringR, ringR * 2.0f, ringR * 2.0f);
            const float glowGain = activeGlow ? 1.0f : 0.74f;
            bg.setColour(accent.withAlpha(0.08f * glowGain));
            bg.drawEllipse(ringRect, 11.0f);
            bg.setColour(accent.withAlpha(0.16f * glowGain));
            bg.drawEllipse(ringRect, 7.0f);
            bg.setColour(accent.withAlpha(0.36f * glowGain));
            bg.drawEllipse(ringRect, 4.2f);
            bg.setColour(accent.withAlpha(0.88f * glowGain));
            bg.drawEllipse(ringRect, 2.6f);
            bg.setColour(accent.interpolatedWith(juce::Colours::white, 0.56f).withAlpha(activeGlow ? 0.95f : 0.72f));
            bg.drawEllipse(ringRect, 1.3f);

            // Superficie interior negro mate radial (#1A1D24 -> #0B0D11)
            juce::ColourGradient platterGrad(juce::Colour::fromRGB(26, 29, 36), cx, cy,
                                             juce::Colour::fromRGB(11, 13, 17), cx, cy + platterR, true);
            bg.setGradientFill(platterGrad);
            bg.fillEllipse(cx - platterR, cy - platterR, platterR * 2.0f, platterR * 2.0f);

            // Microsurcos concéntricos suaves (alpha 0.04–0.07) irradiando alrededor del OLED
            const float grooveAlphas[7] = { 0.065f, 0.042f, 0.060f, 0.045f, 0.058f, 0.042f, 0.055f };
            for (int gIdx = 0; gIdx < 7; ++gIdx)
            {
                const float frac = 0.94f - static_cast<float>(gIdx) * 0.075f;
                const float r = platterR * frac;
                if (r > centerR + 3.0f)
                {
                    bg.setColour(juce::Colours::white.withAlpha(grooveAlphas[gIdx]));
                    bg.drawEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f, 0.8f);
                }
            }

            // Discretos "-" y "+" en el borde exterior estriado (pitch bend)
            if (outerR >= 44.0f)
            {
                const float signR = outerR * 0.93f;
                const float signFs = juce::jlimit(8.5f, 11.5f, outerR * 0.11f);
                bg.setFont(juce::FontOptions(signFs, juce::Font::bold));
                bg.setColour(UiPalette::textSecondary.withAlpha(0.88f));
                bg.drawText("-", juce::Rectangle<float>(cx - signR - 7.0f, cy - 7.0f, 14.0f, 14.0f), juce::Justification::centred);
                bg.drawText("+", juce::Rectangle<float>(cx + signR - 7.0f, cy - 7.0f, 14.0f, 14.0f), juce::Justification::centred);
            }

            // Sombra interna profunda alrededor del OLED
            const auto oledCircle = juce::Rectangle<float>(cx - centerR, cy - centerR, centerR * 2.0f, centerR * 2.0f);
            bg.setColour(juce::Colours::black.withAlpha(0.75f));
            bg.fillEllipse(oledCircle.expanded(3.5f));
            bg.setColour(juce::Colours::black.withAlpha(0.45f));
            bg.drawEllipse(oledCircle.expanded(5.0f), 2.5f);
            bg.setColour(juce::Colour::fromRGB(8, 10, 14));
            bg.fillEllipse(oledCircle);
            bg.setColour(juce::Colours::white.withAlpha(0.09f));
            bg.drawEllipse(oledCircle, 1.0f);
        }

        if (baseDirty && (sizeChanged || accentChanged || !rotorCache.isValid()))
        {
            rotorCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
            juce::Graphics rg(rotorCache);
            rg.addTransform(juce::AffineTransform::scale(scale));

            // Dos cuñas de brillo especular opuestas (~-45° y ~+135°, white @ 0.06 -> 0.0)
            for (int s = 0; s < 2; ++s)
            {
                const float centerA = (s == 0) ? (-kPi * 0.25f) : (kPi * 0.75f);
                constexpr int steps = 5;
                for (int k = 0; k < steps; ++k)
                {
                    const float t = static_cast<float>(k) / static_cast<float>(steps);
                    const float halfSpan = 0.42f * (1.0f - t * 0.72f);
                    const float alpha = 0.06f * (1.0f - t) * (1.0f - t);
                    juce::Path sheen;
                    sheen.addPieSegment(cx - platterR, cy - platterR, platterR * 2.0f, platterR * 2.0f,
                                        centerA - halfSpan, centerA + halfSpan, kCenterPlatterFactor);
                    rg.setColour(juce::Colours::white.withAlpha(alpha / static_cast<float>(steps) * 2.2f));
                    rg.fillPath(sheen);
                }
            }

            // Única aguja blanca afilada con sutil sombra y punta cian/coral hasta el anillo luminoso
            const float markerAngle = -kPi * 0.5f;
            const float rStart = centerR * 1.04f;
            const float rTipStart = centerR + (platterR * 0.96f - centerR) * 0.68f;
            const float rEnd = platterR * 0.96f;
            const float cosA = std::cos(markerAngle);
            const float sinA = std::sin(markerAngle);

            rg.setColour(juce::Colours::black.withAlpha(0.55f));
            rg.drawLine(cx + cosA * rStart + 1.0f, cy + sinA * rStart + 1.0f,
                        cx + cosA * rEnd + 1.0f, cy + sinA * rEnd + 1.0f, 3.0f);

            rg.setColour(juce::Colours::white.withAlpha(0.96f));
            rg.drawLine(cx + cosA * rStart, cy + sinA * rStart,
                        cx + cosA * rTipStart, cy + sinA * rTipStart, 2.2f);
            rg.setColour(accent);
            rg.drawLine(cx + cosA * rTipStart, cy + sinA * rTipStart,
                        cx + cosA * rEnd, cy + sinA * rEnd, 2.6f);
        }

        // Caché del contenido OLED (artista opcional, título centrado, BPM grande, Key y tiempo restante)
        const bool loaded = deck.isLoaded();
        juce::String curTitle, curArtist, curBpmTxt, curKeyTxt, curRemTxt;
        juce::Colour curKeyCol = UiPalette::textSecondary;
        if (loaded)
        {
            resolveOledTrackLabels(deck, curTitle, curArtist);
            const double bpm = deck.getBpm();
            curBpmTxt = (bpm > 0.0) ? formatBpm(bpm) : juce::String("--");
            curKeyTxt = deck.getDisplayCamelot();
            if (curKeyTxt.isEmpty()) curKeyTxt = "--";
            curKeyCol = (curKeyTxt != "--") ? deck.getDisplayKeyColour() : UiPalette::textSecondary;
            curRemTxt = TimeFormat::formatRemainingMmSs(deck.getPosition(), deck.getLengthInSeconds());
        }

        const bool oledDirty = sizeChanged || accentChanged || !oledTextCache.isValid()
                            || loaded != cachedOledLoaded
                            || curTitle != cachedOledTitle
                            || curArtist != cachedOledArtist
                            || curBpmTxt != cachedOledBpm
                            || curKeyTxt != cachedOledKey
                            || curRemTxt != cachedOledRem;

        if (oledDirty)
        {
            oledTextCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
            juce::Graphics tg(oledTextCache);
            tg.addTransform(juce::AffineTransform::scale(scale));

            const float innerR = centerR - 6.0f;
            if (centerR >= 16.0f && innerR > 6.0f)
            {
                juce::Path clipOled;
                clipOled.addEllipse(cx - innerR, cy - innerR, innerR * 2.0f, innerR * 2.0f);
                juce::Graphics::ScopedSaveState clipState(tg);
                tg.reduceClipRegion(clipOled);

                if (!loaded)
                {
                    tg.setFont(juce::FontOptions("Menlo", juce::jlimit(9.0f, 13.0f, centerR * 0.34f), juce::Font::bold));
                    tg.setColour(UiPalette::textMuted);
                    tg.drawText("--",
                                juce::Rectangle<float>(cx - innerR, cy - innerR, innerR * 2.0f, innerR * 2.0f),
                                juce::Justification::centred, false);
                }
                else
                {
                    const bool hasArtist = curArtist.isNotEmpty();
                    const float artistSize = juce::jlimit(7.5f, 10.5f, innerR * 0.18f);
                    const float titleSize  = juce::jlimit(9.5f, 14.0f, innerR * 0.25f);
                    const float bpmSize    = juce::jlimit(12.0f, 20.0f, innerR * 0.34f);
                    const float subSize    = juce::jlimit(8.0f, 11.5f, innerR * 0.21f);

                    if (hasArtist)
                    {
                        tg.setFont(juce::FontOptions(artistSize, juce::Font::plain));
                        tg.setColour(UiPalette::textSecondary);
                        tg.drawFittedText(
                            curArtist,
                            juce::Rectangle<int>(juce::roundToInt(cx - innerR * 0.70f),
                                                 juce::roundToInt(cy - innerR * 0.80f),
                                                 juce::roundToInt(innerR * 1.40f),
                                                 juce::roundToInt(innerR * 0.24f)),
                            juce::Justification::centred, 1, 0.85f);

                        tg.setFont(juce::FontOptions(titleSize, juce::Font::bold));
                        tg.setColour(UiPalette::textPrimary);
                        tg.drawFittedText(
                            curTitle,
                            juce::Rectangle<int>(juce::roundToInt(cx - innerR * 0.86f),
                                                 juce::roundToInt(cy - innerR * 0.54f),
                                                 juce::roundToInt(innerR * 1.72f),
                                                 juce::roundToInt(innerR * 0.52f)),
                            juce::Justification::centred, 2, 0.82f);
                    }
                    else
                    {
                        // Sin artista: centrar verticalmente el título automáticamente en la zona superior-media
                        tg.setFont(juce::FontOptions(titleSize, juce::Font::bold));
                        tg.setColour(UiPalette::textPrimary);
                        tg.drawFittedText(
                            curTitle,
                            juce::Rectangle<int>(juce::roundToInt(cx - innerR * 0.86f),
                                                 juce::roundToInt(cy - innerR * 0.72f),
                                                 juce::roundToInt(innerR * 1.72f),
                                                 juce::roundToInt(innerR * 0.66f)),
                            juce::Justification::centred, 2, 0.82f);
                    }

                    // Fila central-baja: BPM grande (18–20 px Bold tabular) + sufijo pequeño "BPM"
                    const float bpmY = cy - innerR * 0.02f;
                    const float bpmH = innerR * 0.42f;
                    const juce::String bpmFull = curBpmTxt + " BPM";
                    juce::ignoreUnused(bpmFull);
                    auto bpmRow = juce::Rectangle<float>(cx - innerR * 0.82f, bpmY, innerR * 1.64f, bpmH);
                    const float suffixW = juce::jmax(20.0f, innerR * 0.38f);
                    const float numW = juce::jmin(bpmRow.getWidth() - suffixW, innerR * 0.96f);
                    auto bpmCluster = bpmRow.withSizeKeepingCentre(numW + suffixW, bpmH);
                    tg.setFont(juce::FontOptions("JetBrains Mono", bpmSize, juce::Font::bold));
                    tg.setColour(UiPalette::textPrimary);
                    tg.drawText(curBpmTxt, bpmCluster.removeFromLeft(numW), juce::Justification::centredRight, false);
                    tg.setFont(juce::FontOptions(juce::jlimit(6.5f, 8.8f, innerR * 0.16f), juce::Font::bold));
                    tg.setColour(UiPalette::textSecondary);
                    tg.drawText(" BPM", bpmCluster, juce::Justification::centredLeft, false);

                    // Fila inferior limpia: 9B  ·  -03:34
                    auto botRow = juce::Rectangle<float>(cx - innerR * 0.76f, cy + innerR * 0.42f,
                                                         innerR * 1.52f, innerR * 0.32f);
                    tg.setFont(juce::FontOptions("JetBrains Mono", subSize, juce::Font::bold));
                    tg.setColour(curKeyCol.interpolatedWith(UiPalette::textPrimary, 0.25f));
                    tg.drawText(curKeyTxt + juce::String::fromUTF8(" \xC2\xB7 ") + curRemTxt,
                                botRow, juce::Justification::centred, false);
                }
            }

            cachedOledLoaded = loaded;
            cachedOledTitle = std::move(curTitle);
            cachedOledArtist = std::move(curArtist);
            cachedOledBpm = std::move(curBpmTxt);
            cachedOledKey = std::move(curKeyTxt);
            cachedOledRem = std::move(curRemTxt);
        }

        cachedW = width;
        cachedH = height;
        cachedScale = scale;
        cachedGlow = activeGlow;
        cachedAccent = accent;
    }

    void paint(juce::Graphics& g) override
    {
        const int width = getWidth();
        const int height = getHeight();
        const auto bounds = getLocalBounds().toFloat();
        const float size = juce::jmin(bounds.getWidth(), bounds.getHeight());
        if (size < 20.0f)
            return;

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float outerR = size * 0.485f;
        const float platterR = outerR * 0.81f;
        const float centerR = platterR * kCenterPlatterFactor;
        const auto oledCircle = juce::Rectangle<float>(cx - centerR, cy - centerR, centerR * 2.0f, centerR * 2.0f);

        const float scale = juce::jlimit(1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
        const bool activeGlow = deck.isPlaying() || scratching || bending;
        ensureCaches(width, height, scale, activeGlow);

        if (backdropCache.isValid())
        {
            g.setOpacity(1.0f);
            g.drawImage(backdropCache,
                        0, 0, width, height,
                        0, 0, backdropCache.getWidth(), backdropCache.getHeight());
        }

        // Halo suave de feedback al hacer hover o arrastre + pulso sutil al beat
        if (deck.isPlaying() && deck.getOriginalBpm() > 20.0)
        {
            const double beatInterval = 60.0 / deck.getOriginalBpm();
            const double beatPhase = std::fmod(std::max(0.0, deck.getPosition() - deck.getFirstBeatOffset()), beatInterval) / beatInterval;
            const float pulse = static_cast<float>(std::exp(-beatPhase * 5.0));
            const float ringR = outerR * 0.875f;
            g.setColour(accent.withAlpha(0.14f + 0.24f * pulse));
            g.drawEllipse(cx - ringR, cy - ringR, ringR * 2.0f, ringR * 2.0f, 3.0f);
        }
        else if (isHovered || scratching || bending)
        {
            const float ringR = outerR * 0.875f;
            g.setColour(accent.withAlpha((scratching || bending) ? 0.35f : 0.16f));
            g.drawEllipse(cx - ringR, cy - ringR, ringR * 2.0f, ringR * 2.0f, 2.5f);
        }

        if (rotorCache.isValid())
        {
            g.setOpacity(1.0f);
            g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
            g.drawImageTransformed(rotorCache,
                                   juce::AffineTransform::scale(1.0f / scale)
                                       .rotated(angleRad, cx, cy));
        }

        // Redibujar aro interior OLED limpio sobre la base de la aguja
        g.setColour(juce::Colour::fromRGB(8, 10, 14));
        g.fillEllipse(oledCircle.reduced(1.0f));

        // Pista circular completa 360° gris tenue (white @ 0.10) + progreso + micro-marcas Hot Cue / AutoMix MIX
        const float trackR = centerR - 2.8f;
        g.setColour(juce::Colours::white.withAlpha(0.10f));
        g.drawEllipse(cx - trackR, cy - trackR, trackR * 2.0f, trackR * 2.0f, 2.0f);

        const double dur = deck.getLengthInSeconds();
        if (deck.isLoaded() && dur > 0.0)
        {
            const float prog = juce::jlimit(0.0f, 1.0f, static_cast<float>(deck.getPosition() / dur));
            juce::Path progArc;
            progArc.addCentredArc(cx, cy, trackR, trackR, 0.0f,
                                  0.0f, prog * kTwoPi, true);
            g.setColour(accent.withAlpha(0.95f));
            g.strokePath(progArc, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

            auto drawRingTick = [&](double timeSec, juce::Colour tickCol, float thickness)
            {
                if (timeSec <= 0.0 || timeSec > dur)
                    return;
                const float frac = juce::jlimit(0.0f, 1.0f, static_cast<float>(timeSec / dur));
                const float ang = frac * kTwoPi - kPi * 0.5f;
                const float rIn = trackR - 2.8f;
                const float rOut = trackR + 2.5f;
                g.setColour(tickCol);
                g.drawLine(cx + std::cos(ang) * rIn, cy + std::sin(ang) * rIn,
                           cx + std::cos(ang) * rOut, cy + std::sin(ang) * rOut, thickness);
            };

            for (int c = 0; c < DeckPlayer::numHotCues; ++c)
            {
                if (deck.hasHotCue(c))
                    drawRingTick(deck.getHotCue(c), DeckPlayer::hotCueColour(c), 1.8f);
            }

            if (deck.hasTrackStructure())
            {
                drawRingTick(deck.getMixInSeconds(), UiPalette::aiVioletBright, 2.2f);
                drawRingTick(deck.getActiveMixOutSeconds(), UiPalette::aiVioletBright, 2.4f);
            }
        }

        if (oledTextCache.isValid())
        {
            g.setOpacity(1.0f);
            g.drawImage(oledTextCache,
                        0, 0, width, height,
                        0, 0, oledTextCache.getWidth(), oledTextCache.getHeight());
        }

        // Indicador sutil SCRATCH únicamente al pasar el mouse sobre la zona de scratch
        if (isHovered && !scratching && !bending && deck.getJogMode() == 0 && !isEdgeZone(hoverPos)
            && hoverPos.getDistanceFrom({ cx, cy }) > centerR && outerR >= 44.0f)
        {
            const float pillW = juce::jmin(56.0f, platterR * 0.60f);
            const float pillY = cy + centerR + (platterR - centerR) * 0.5f - 7.0f;
            const auto pill = juce::Rectangle<float>(cx - pillW * 0.5f, pillY, pillW, 13.0f);
            g.setColour(UiPalette::bgBase.withAlpha(0.84f));
            g.fillRoundedRectangle(pill, 4.0f);
            g.setColour(accent.withAlpha(0.65f));
            g.drawRoundedRectangle(pill, 4.0f, 0.9f);
            g.setFont(juce::FontOptions(7.6f, juce::Font::bold));
            g.setColour(UiPalette::textPrimary);
            g.drawText("SCRATCH", pill, juce::Justification::centred);
        }
    }

    void mouseEnter(const juce::MouseEvent& e) override
    {
        isHovered = true;
        hoverPos = e.position;
        repaint();
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        hoverPos = e.position;
        if (isHovered)
            repaint();
    }

    void mouseExit(const juce::MouseEvent&) override
    {
        isHovered = false;
        repaint();
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        auditioning = false;
        bending = false;
        scratching = false;
        searching = (isShiftFn && isShiftFn()) || e.mods.isShiftDown();
        smoothRevPerSec = 0.0f;

        if (!searching)
        {
            if (!deck.isPlaying() && deck.isLoaded())
            {
                deck.play();
                auditioning = true;
            }
            scratching = deck.isLoaded() && deck.getJogMode() == 0 && !isEdgeZone(e.position);
            if (scratching)
                deck.beginScratch();
            else
                bending = deck.isLoaded();
        }

        lastMouseAngle = getAngleFromPoint(e.position);
        lastMoveMs = juce::Time::getMillisecondCounter();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        const float newAngle = getAngleFromPoint(e.position);
        float delta = newAngle - lastMouseAngle;
        if (delta > kPi) delta -= kTwoPi;
        else if (delta < -kPi) delta += kTwoPi;
        lastMouseAngle = newAngle;

        const juce::uint32 now = juce::Time::getMillisecondCounter();
        const double dt = static_cast<double>(now - lastMoveMs) / 1000.0;
        lastMoveMs = now;

        if (searching || (isShiftFn && isShiftFn()) || e.mods.isShiftDown())
        {
            if (deck.isLoaded())
                deck.seekRelative(static_cast<double>(delta) * 4.5);
            angleRad = PlatterRotationTracker::wrapTwoPi(angleRad + delta);
            rotationTracker.setManualAngle(angleRad);
            repaint();
            return;
        }

        if (scratching)
        {
            if (dt > 0.0)
            {
                const float inst = static_cast<float>((delta / kTwoPi) / dt);
                smoothRevPerSec += (inst - smoothRevPerSec) * 0.35f;
                deck.setScratchVelocity(juce::jlimit(-10.0f, 10.0f, smoothRevPerSec));
            }
            angleRad = PlatterRotationTracker::wrapTwoPi(angleRad + delta);
            rotationTracker.setManualAngle(angleRad);
            repaint();
        }
        else if (bending)
        {
            if (deck.isPlaying())
                deck.setPitchBend(juce::jlimit(-0.08f, 0.08f, delta * 0.55f));
            else if (deck.isLoaded())
                deck.seekRelative(static_cast<double>(delta) * 0.8);
            angleRad = PlatterRotationTracker::wrapTwoPi(angleRad + delta);
            rotationTracker.setManualAngle(angleRad);
            repaint();
        }
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        if (scratching)
        {
            deck.setScratchVelocity(0.0f);
            deck.endScratch();
            scratching = false;
        }
        if (bending)
        {
            deck.setPitchBend(0.0f);
            bending = false;
        }
        if (auditioning)
        {
            deck.pause();
            auditioning = false;
        }
        searching = false;
        repaint();
    }

private:
    float getAngleFromPoint(juce::Point<float> pt) const
    {
        const auto c = getLocalBounds().toFloat().getCentre();
        return std::atan2(pt.y - c.y, pt.x - c.x);
    }

    bool isEdgeZone(juce::Point<float> pt) const
    {
        const auto b = getLocalBounds().toFloat();
        const float r = juce::jmin(b.getWidth(), b.getHeight()) * 0.485f;
        const float dist = b.getCentre().getDistanceFrom(pt);
        return dist > (r * 0.78f);
    }

    DeckPlayer& deck;
    juce::Colour accent;
    std::function<bool()> isShiftFn;
    PlatterRotationTracker rotationTracker;
    float angleRad { 0.0f };
    float lastMouseAngle { 0.0f };
    float smoothRevPerSec { 0.0f };
    juce::uint32 lastMoveMs { 0 };
    bool scratching { false };
    bool bending { false };
    bool auditioning { false };
    bool searching { false };
    bool isHovered { false };
    juce::Point<float> hoverPos;

    juce::Image backdropCache;
    juce::Image rotorCache;
    juce::Image oledTextCache;
    int cachedW { 0 };
    int cachedH { 0 };
    float cachedScale { 0.0f };
    bool cachedGlow { false };
    juce::Colour cachedAccent;
    bool cachedOledLoaded { false };
    juce::String cachedOledTitle;
    juce::String cachedOledArtist;
    juce::String cachedOledBpm;
    juce::String cachedOledKey;
    juce::String cachedOledRem;
};

class Ddj200ConsoleComponent::KnobWidget : public juce::Component
{
public:
    KnobWidget(const juce::String& labelText, float minVal, float maxVal, float defVal,
               bool isBipolar, bool isVolumeStyle = false,
               juce::String leftSubText = {}, juce::String rightSubText = {},
               juce::Colour volumeArcCol = juce::Colour::fromRGB(56, 189, 248))
        : label(labelText), minValue(minVal), maxValue(maxVal), defaultValue(defVal), value(defVal),
          bipolar(isBipolar), volumeStyle(isVolumeStyle), subLeft(std::move(leftSubText)),
          subRight(std::move(rightSubText)), volumeAccent(volumeArcCol)
    {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    }

    void setValueFromEngine(float v)
    {
        if (dragging)
            return;
        const float clamped = juce::jlimit(minValue, maxValue, v);
        if (std::abs(clamped - value) > 0.002f)
        {
            value = clamped;
            repaint();
        }
    }

private:
    bool stemHighlight { false };
    float labelRightReserve { 0.0f };

public:

    float getValue() const { return value; }
    std::function<void(float)> onValueChange;

    void setLabelText(const juce::String& newLabel)
    {
        if (label != newLabel)
        {
            label = newLabel;
            repaint();
        }
    }

    void setSubLabels(const juce::String& left, const juce::String& right)
    {
        if (subLeft != left || subRight != right)
        {
            subLeft = left;
            subRight = right;
            repaint();
        }
    }

    void setStemAccent(bool active)
    {
        if (stemHighlight != active)
        {
            stemHighlight = active;
            repaint();
        }
    }

    void setLabelRightReserve(float px)
    {
        if (std::abs(labelRightReserve - px) > 0.1f)
        {
            labelRightReserve = px;
            repaint();
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        const bool showSub = b.getHeight() >= 40.0f;
        const float labelH = showSub ? 11.5f : 10.0f;
        const float subH = showSub ? 9.0f : 0.0f;
        const auto knobArea = b.withTrimmedTop(labelH).withTrimmedBottom(subH).reduced(1.0f);
        const float diameter = juce::jmin(knobArea.getWidth(), knobArea.getHeight());
        if (diameter < 12.0f)
            return;

        const float cx = knobArea.getCentreX();
        const float cy = knobArea.getCentreY();
        const float r = diameter * 0.43f;

        // Etiqueta superior reservando espacio a la derecha si convive con botón [▼]
        const float labelFs = juce::jlimit(8.0f, 12.0f, UiScale::px(labelRightReserve > 1.0f ? 8.8f : (showSub ? 9.8f : 8.6f)));
        g.setFont(juce::FontOptions(labelFs, juce::Font::bold));
        g.setColour(stemHighlight ? UiPalette::accentBright : UiPalette::textPrimary);
        auto labelBounds = b.withHeight(labelH);
        if (labelRightReserve > 1.0f)
            labelBounds = labelBounds.withTrimmedRight(labelRightReserve);
        g.drawFittedText(label, labelBounds.toNearestInt(), juce::Justification::centred, 1, 0.85f);

        const float norm = (value - minValue) / juce::jmax(0.0001f, maxValue - minValue);
        const float startAng = -kPi * 0.75f;
        const float endAng = kPi * 0.75f;
        const float curAng = startAng + norm * (endAng - startAng);

        // Puntos de escala alrededor
        for (int i = 0; i <= 10; ++i)
        {
            const float t = static_cast<float>(i) / 10.0f;
            const float a = startAng + t * (endAng - startAng) - kPi * 0.5f;
            const float dotR = (i == 5) ? 1.6f : 0.9f;
            const float dist = r + 3.0f;
            g.setColour((i == 5) ? juce::Colours::white.withAlpha(0.85f)
                                 : juce::Colour::fromRGB(140, 148, 165).withAlpha(0.75f));
            g.fillEllipse(cx + std::cos(a) * dist - dotR, cy + std::sin(a) * dist - dotR, dotR * 2.0f, dotR * 2.0f);
        }

        // Arco luminoso de valor (CFX: LOW cian / HI ámbar; Volumen: desde inicio hasta valor; EQ: desde centro)
        if (volumeStyle)
        {
            if (norm > 0.01f)
            {
                juce::Path arc;
                arc.addCentredArc(cx, cy, r + 1.8f, r + 1.8f, 0.0f, startAng, curAng, true);
                g.setColour(volumeAccent);
                g.strokePath(arc, juce::PathStrokeType(2.1f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }
        }
        else if (std::abs(norm - 0.5f) > 0.02f)
        {
            juce::Path arc;
            const float midAng = 0.0f;
            arc.addCentredArc(cx, cy, r + 1.8f, r + 1.8f, 0.0f,
                              juce::jmin(midAng, curAng), juce::jmax(midAng, curAng), true);
            const juce::Colour arcCol = stemHighlight
                ? UiPalette::accentBright
                : (bipolar
                    ? (norm < 0.5f ? juce::Colour::fromRGB(56, 189, 248) : juce::Colour::fromRGB(251, 146, 60))
                    : juce::Colour::fromRGB(148, 163, 184).withAlpha(0.85f));
            g.setColour(arcCol);
            g.strokePath(arc, juce::PathStrokeType(1.9f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }

        // Cuerpo de perilla Pioneer negro mate
        g.setColour(juce::Colours::black.withAlpha(0.6f));
        g.fillEllipse(cx - r, cy - r + 1.2f, r * 2.0f, r * 2.0f);
        juce::ColourGradient capGrad(juce::Colour::fromRGB(48, 52, 62), cx, cy - r,
                                     juce::Colour::fromRGB(16, 18, 22), cx, cy + r, false);
        g.setGradientFill(capGrad);
        g.fillEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
        g.setColour(juce::Colour::fromRGB(75, 82, 96));
        g.drawEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f, 1.0f);

        // Línea indicadora blanca
        const float ptrAng = curAng - kPi * 0.5f;
        g.setColour(juce::Colours::white);
        g.drawLine(cx + std::cos(ptrAng) * (r * 0.25f),
                   cy + std::sin(ptrAng) * (r * 0.25f),
                   cx + std::cos(ptrAng) * (r * 0.90f),
                   cy + std::sin(ptrAng) * (r * 0.90f), 2.0f);

        // Sub-etiquetas inferiores (-26 / +6, LOW / HI, o MIN / MAX) ajustadas al contorno del dial
        if (showSub)
        {
            g.setFont(juce::FontOptions(juce::jlimit(8.0f, 11.5f, UiScale::px(8.8f)), juce::Font::plain));
            g.setColour(UiPalette::textSecondary);
            const float span = juce::jmin(b.getWidth() - 4.0f, (r + 10.0f) * 2.0f);
            auto subRow = juce::Rectangle<float>(cx - span * 0.5f, b.getBottom() - subH, span, subH);
            const juce::String leftTxt = subLeft.isNotEmpty() ? subLeft : (bipolar ? "LOW" : "-26");
            const juce::String rightTxt = subRight.isNotEmpty() ? subRight : (bipolar ? "HI" : "+6");
            g.drawText(leftTxt, subRow.removeFromLeft(span * 0.5f), juce::Justification::centredLeft);
            g.drawText(rightTxt, subRow, juce::Justification::centredRight);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        dragStartY = e.position.y;
        dragStartValue = value;
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        const float dy = dragStartY - e.position.y;
        const float range = maxValue - minValue;
        const float sensitivity = e.mods.isShiftDown() ? 260.0f : 120.0f;
        const float next = juce::jlimit(minValue, maxValue, dragStartValue + (dy / sensitivity) * range);
        if (std::abs(next - value) > 0.0005f)
        {
            value = next;
            if (onValueChange)
                onValueChange(value);
            repaint();
        }
    }

    void mouseUp(const juce::MouseEvent&) override { dragging = false; }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        value = defaultValue;
        if (onValueChange)
            onValueChange(value);
        repaint();
    }

    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel) override
    {
        const float step = (maxValue - minValue) * 0.04f;
        value = juce::jlimit(minValue, maxValue, value + wheel.deltaY * step);
        if (onValueChange)
            onValueChange(value);
        repaint();
    }

private:
    juce::String label;
    float minValue { 0.0f };
    float maxValue { 1.0f };
    float defaultValue { 0.5f };
    float value { 0.5f };
    bool bipolar { false };
    bool volumeStyle { false };
    juce::String subLeft;
    juce::String subRight;
    juce::Colour volumeAccent { juce::Colour::fromRGB(56, 189, 248) };
    bool dragging { false };
    float dragStartY { 0.0f };
    float dragStartValue { 0.5f };
};

class Ddj200ConsoleComponent::VerticalFaderWidget : public juce::Component
{
public:
    VerticalFaderWidget(float minVal, float maxVal, float defVal, bool isTempoInverted)
        : minValue(minVal), maxValue(maxVal), defaultValue(defVal), value(defVal), tempoMode(isTempoInverted)
    {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    }

    void setValueFromEngine(float v)
    {
        if (dragging)
            return;
        const float clamped = juce::jlimit(minValue, maxValue, v);
        if (std::abs(clamped - value) > 0.002f)
        {
            value = clamped;
            repaint();
        }
    }

private:
    bool stemHighlight { false };
    float labelRightReserve { 0.0f };

public:

    void setRange(float newMin, float newMax)
    {
        if (std::abs(minValue - newMin) < 1e-4f && std::abs(maxValue - newMax) < 1e-4f)
            return;
        minValue = newMin;
        maxValue = newMax;
        value = juce::jlimit(minValue, maxValue, value);
        repaint();
    }

    std::function<void(float)> onValueChange;

    void paint(juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        if (b.getHeight() < 36.0f)
            return;

        const float padY = 12.0f;
        const float trackTop = b.getY() + padY;
        const float trackBot = b.getBottom() - padY;
        const float trackH = juce::jmax(10.0f, trackBot - trackTop);
        const float cx = b.getCentreX();

        // Etiquetas superiores / inferiores
        if (tempoMode)
        {
            g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
            g.setColour(juce::Colour::fromRGB(185, 192, 205));
            g.drawText("-", juce::Rectangle<float>(b.getX(), b.getY(), b.getWidth(), 11.0f), juce::Justification::centred);
            g.drawText("+", juce::Rectangle<float>(b.getX(), b.getBottom() - 11.0f, b.getWidth(), 11.0f), juce::Justification::centred);
        }

        // Ranura vertical del fader (desplazada ligeramente a la izq en canal para dejar espacio a 10/0)
        const float faderCx = tempoMode ? cx : (cx - 4.0f);
        const auto slot = juce::Rectangle<float>(faderCx - 2.0f, trackTop, 4.0f, trackH);
        g.setColour(juce::Colour::fromRGB(8, 9, 12));
        g.fillRoundedRectangle(slot, 2.0f);
        g.setColour(juce::Colour::fromRGB(42, 46, 56));
        g.drawRoundedRectangle(slot, 2.0f, 0.8f);

        // Marcas graduadas a ambos lados
        const int numTicks = tempoMode ? 8 : 10;
        for (int i = 0; i <= numTicks; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(numTicks);
            const float y = trackTop + t * trackH;
            const bool isMajor = tempoMode ? (i == numTicks / 2 || i == 0 || i == numTicks)
                                           : (i == 0 || i == numTicks / 2 || i == numTicks);
            const float tickLen = isMajor ? 7.0f : 4.5f;
            g.setColour(isMajor ? UiPalette::textSecondary
                                : juce::Colour::fromRGB(130, 138, 152).withAlpha(0.65f));
            g.drawLine(faderCx - 4.5f - tickLen, y, faderCx - 4.5f, y, isMajor ? 1.3f : 0.9f);
            g.drawLine(faderCx + 4.5f, y, faderCx + 4.5f + tickLen, y, isMajor ? 1.3f : 0.9f);

            if (!tempoMode && (i == 0 || i == numTicks))
            {
                g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
                g.setColour(UiPalette::textSecondary);
                g.drawText(i == 0 ? "10" : "0",
                           juce::Rectangle<float>(faderCx + 13.0f, y - 6.0f, 16.0f, 12.0f),
                           juce::Justification::centredLeft);
            }
            else if (tempoMode && i == numTicks / 2)
            {
                g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
                g.setColour(UiPalette::textSecondary);
                g.drawText("0",
                           juce::Rectangle<float>(faderCx + 13.0f, y - 5.5f, 12.0f, 11.0f),
                           juce::Justification::centredLeft);
            }
        }

        // Posición normalizada:
        // Tempo Pioneer: arriba = min (-), abajo = max (+)
        // Canal volumen: arriba = max (10), abajo = min (0)
        const float norm = (value - minValue) / juce::jmax(0.0001f, maxValue - minValue);
        const float yFrac = tempoMode ? norm : (1.0f - norm);
        const float capY = trackTop + yFrac * trackH;

        const float capW = tempoMode ? juce::jmin(26.0f, b.getWidth() - 4.0f)
                                     : juce::jmin(20.0f, b.getWidth() - 16.0f);
        const float capH = 14.0f;
        const auto capRect = juce::Rectangle<float>(faderCx - capW * 0.5f, capY - capH * 0.5f, capW, capH);

        g.setColour(juce::Colours::black.withAlpha(0.65f));
        g.fillRoundedRectangle(capRect.translated(0.0f, 2.0f), 2.5f);
        juce::ColourGradient capGrad(juce::Colour::fromRGB(58, 63, 74), capRect.getTopLeft(),
                                     juce::Colour::fromRGB(24, 27, 34), capRect.getBottomLeft(), false);
        g.setGradientFill(capGrad);
        g.fillRoundedRectangle(capRect, 2.5f);
        g.setColour(juce::Colour::fromRGB(88, 94, 110));
        g.drawRoundedRectangle(capRect, 2.5f, 1.0f);

        // Línea central blanca del fader Pioneer
        g.setColour(juce::Colours::white);
        g.drawLine(capRect.getX() + 2.5f, capY, capRect.getRight() - 2.5f, capY, 2.0f);
        juce::ignoreUnused(cx);
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        updateFromY(e.position.y);
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        updateFromY(e.position.y);
    }

    void mouseUp(const juce::MouseEvent&) override { dragging = false; }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        value = defaultValue;
        if (onValueChange)
            onValueChange(value);
        repaint();
    }

private:
    void updateFromY(float y)
    {
        const float padY = 12.0f;
        const float trackTop = padY;
        const float trackH = juce::jmax(10.0f, static_cast<float>(getHeight()) - padY * 2.0f);
        const float frac = juce::jlimit(0.0f, 1.0f, (y - trackTop) / trackH);
        float norm = tempoMode ? frac : (1.0f - frac);
        if (tempoMode && std::abs(norm - 0.5f) < 0.025f)
            norm = 0.5f; // Center detent 0.0%
        value = minValue + norm * (maxValue - minValue);
        if (onValueChange)
            onValueChange(value);
        repaint();
    }

    float minValue;
    float maxValue;
    float defaultValue;
    float value;
    bool tempoMode;
    bool dragging { false };
};

class Ddj200ConsoleComponent::CrossfaderWidget : public juce::Component
{
public:
    CrossfaderWidget() { setMouseCursor(juce::MouseCursor::LeftRightResizeCursor); }

    void setValueFromEngine(float v)
    {
        if (dragging)
            return;
        const float clamped = juce::jlimit(-1.0f, 1.0f, v);
        if (std::abs(clamped - value) > 0.002f)
        {
            value = clamped;
            repaint();
        }
    }

    std::function<void(float)> onValueChange;

    void paint(juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        if (b.getWidth() < 40.0f)
            return;

        const float padX = 18.0f;
        const float trackL = b.getX() + padX;
        const float trackR = b.getRight() - padX;
        const float trackW = juce::jmax(10.0f, trackR - trackL);
        const float cy = b.getCentreY();

        // Etiquetas <  >
        g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
        g.setColour(juce::Colour::fromRGB(185, 192, 204));
        g.drawText("<", juce::Rectangle<float>(b.getX(), b.getY(), 14.0f, b.getHeight()), juce::Justification::centred);
        g.drawText(">", juce::Rectangle<float>(b.getRight() - 14.0f, b.getY(), 14.0f, b.getHeight()), juce::Justification::centred);

        // Ranura horizontal
        const auto slot = juce::Rectangle<float>(trackL, cy - 2.0f, trackW, 4.0f);
        g.setColour(juce::Colour::fromRGB(8, 9, 12));
        g.fillRoundedRectangle(slot, 2.0f);
        g.setColour(juce::Colour::fromRGB(45, 50, 62));
        g.drawRoundedRectangle(slot, 2.0f, 0.8f);

        // Marcas verticales
        for (int i = 0; i <= 8; ++i)
        {
            const float x = trackL + (static_cast<float>(i) / 8.0f) * trackW;
            const bool center = (i == 4);
            const float h = center ? 9.0f : 5.0f;
            g.setColour(center ? juce::Colours::white.withAlpha(0.85f)
                               : juce::Colour::fromRGB(130, 138, 152).withAlpha(0.65f));
            g.drawLine(x, cy - 5.0f - h, x, cy - 5.0f, center ? 1.4f : 0.9f);
            g.drawLine(x, cy + 5.0f, x, cy + 5.0f + h, center ? 1.4f : 0.9f);
        }

        // Capuchón crossfader Pioneer
        const float norm = (value + 1.0f) * 0.5f;
        const float capX = trackL + norm * trackW;
        const float capW = 14.0f;
        const float capH = juce::jmin(24.0f, b.getHeight() - 4.0f);
        const auto capRect = juce::Rectangle<float>(capX - capW * 0.5f, cy - capH * 0.5f, capW, capH);

        g.setColour(juce::Colours::black.withAlpha(0.65f));
        g.fillRoundedRectangle(capRect.translated(0.0f, 2.0f), 2.5f);
        juce::ColourGradient capGrad(juce::Colour::fromRGB(60, 65, 76), capRect.getTopLeft(),
                                     juce::Colour::fromRGB(24, 27, 34), capRect.getBottomRight(), false);
        g.setGradientFill(capGrad);
        g.fillRoundedRectangle(capRect, 2.5f);
        g.setColour(juce::Colour::fromRGB(92, 98, 114));
        g.drawRoundedRectangle(capRect, 2.5f, 1.0f);

        g.setColour(juce::Colours::white);
        g.drawLine(capX, capRect.getY() + 2.5f, capX, capRect.getBottom() - 2.5f, 2.0f);
    }

    void mouseDown(const juce::MouseEvent& e) override { dragging = true; updateFromX(e.position.x); }
    void mouseDrag(const juce::MouseEvent& e) override { updateFromX(e.position.x); }
    void mouseUp(const juce::MouseEvent&) override { dragging = false; }
    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        value = 0.0f;
        if (onValueChange) onValueChange(value);
        repaint();
    }

private:
    void updateFromX(float x)
    {
        const float padX = 18.0f;
        const float trackW = juce::jmax(10.0f, static_cast<float>(getWidth()) - padX * 2.0f);
        float norm = juce::jlimit(0.0f, 1.0f, (x - padX) / trackW);
        if (std::abs(norm - 0.5f) < 0.025f)
            norm = 0.5f;
        value = norm * 2.0f - 1.0f;
        if (onValueChange) onValueChange(value);
        repaint();
    }

    float value { 0.0f };
    bool dragging { false };
};

class Ddj200ConsoleComponent::RoundLedButton : public juce::Component,
                                              public juce::SettableTooltipClient
{
public:
    enum class Style { PlayPause, Cue, BeatSync, TransitionFx, Shift };

    RoundLedButton(Style s, const juce::String& mainLabel, const juce::String& shiftSubLabel = {})
        : style(s), label(mainLabel), shiftLabel(shiftSubLabel)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void setLit(bool active, bool pulse = false)
    {
        if (lit != active || pulsing != pulse)
        {
            lit = active;
            pulsing = pulse;
            repaint();
        }
    }

    void setShiftOverlay(bool active)
    {
        if (shiftOverlay != active)
        {
            shiftOverlay = active;
            repaint();
        }
    }

    void setDeckAccent(juce::Colour c)
    {
        if (deckAccent != c)
        {
            deckAccent = c;
            repaint();
        }
    }

    void setPulsePhase(float p)
    {
        if (pulsing)
        {
            pulseAlpha = 0.45f + 0.55f * (0.5f + 0.5f * std::sin(p));
            repaint();
        }
    }

    std::function<void(bool shiftHeld)> onPress;

    void paint(juce::Graphics& g) override
    {
        const auto b = getLocalBounds().toFloat();
        if (style == Style::Shift)
        {
            const auto r = b.reduced(1.0f);
            g.setColour(lit ? juce::Colour::fromRGB(245, 158, 11) : juce::Colour::fromRGB(36, 40, 48));
            g.fillRoundedRectangle(r, 4.0f);
            g.setColour(lit ? juce::Colours::white : juce::Colour::fromRGB(85, 92, 108));
            g.drawRoundedRectangle(r, 4.0f, 1.1f);
            g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
            g.setColour(lit ? juce::Colours::black : juce::Colour::fromRGB(220, 224, 232));
            g.drawText(label, r, juce::Justification::centred);
            return;
        }

        if (style == Style::BeatSync)
        {
            const float subH = shiftLabel.isNotEmpty() ? 10.0f : 0.0f;
            const auto area = b.withTrimmedBottom(subH);
            const float pillW = juce::jlimit(46.0f, 74.0f, area.getWidth() - 2.0f);
            const float pillH = juce::jlimit(22.0f, 28.0f, area.getHeight() - 2.0f);
            const auto pill = area.withSizeKeepingCentre(pillW, pillH);
            const float corner = pillH * 0.5f;

            if (lit)
            {
                g.setColour(deckAccent.withAlpha(0.24f));
                g.fillRoundedRectangle(pill.expanded(1.5f), corner + 1.0f);
            }

            const auto fillTop = lit ? deckAccent.withMultipliedBrightness(0.32f)
                                     : (pressed ? juce::Colour::fromRGB(24, 28, 36) : juce::Colour::fromRGB(32, 36, 46));
            const auto fillBot = lit ? deckAccent.withMultipliedBrightness(0.18f) : juce::Colour::fromRGB(16, 18, 24);
            juce::ColourGradient pillGrad(fillTop, pill.getTopLeft(), fillBot, pill.getBottomLeft(), false);
            g.setGradientFill(pillGrad);
            g.fillRoundedRectangle(pill, corner);

            g.setColour(deckAccent.withAlpha(lit ? 0.98f : 0.72f));
            g.drawRoundedRectangle(pill, corner, lit ? 1.8f : 1.3f);

            g.setFont(juce::FontOptions(juce::jlimit(9.5f, 11.5f, UiScale::px(10.5f)), juce::Font::bold));
            g.setColour(lit ? juce::Colours::white : UiPalette::textPrimary);
            g.drawText(label, pill, juce::Justification::centred, false);

            if (subH > 0.0f)
            {
                const auto subRect = juce::Rectangle<float>(b.getX(), b.getBottom() - subH, b.getWidth(), subH);
                g.setFont(juce::FontOptions(7.5f, shiftOverlay ? juce::Font::bold : juce::Font::plain));
                g.setColour(shiftOverlay ? juce::Colour::fromRGB(251, 191, 36) : UiPalette::textSecondary);
                g.drawText(shiftLabel, subRect, juce::Justification::centred);
            }
            return;
        }

        const float subH = shiftLabel.isNotEmpty() ? 11.0f : 0.0f;
        const auto btnBox = b.withTrimmedBottom(subH).reduced(2.0f);
        const float d = juce::jmin(btnBox.getWidth(), btnBox.getHeight());
        if (d < 12.0f)
            return;

        const float cx = btnBox.getCentreX();
        const float cy = btnBox.getCentreY();
        const float r = d * 0.47f;
        const auto circle = juce::Rectangle<float>(cx - r, cy - r, r * 2.0f, r * 2.0f);

        juce::Colour ledCol = juce::Colour::fromRGB(34, 197, 94);
        if (style == Style::Cue)           ledCol = juce::Colour::fromRGB(245, 158, 11);
        else if (style == Style::BeatSync) ledCol = juce::Colour::fromRGB(239, 68, 68);
        else if (style == Style::TransitionFx) ledCol = juce::Colour::fromRGB(244, 63, 94);

        const float intensity = lit ? 1.0f : (pulsing ? pulseAlpha : 0.22f);

        // Anillo LED exterior
        if (lit || pulsing)
        {
            g.setColour(ledCol.withAlpha(0.28f * intensity));
            g.drawEllipse(circle.expanded(1.8f), 3.4f);
        }

        // Cuerpo botón
        juce::Colour baseTop = (style == Style::Cue) ? juce::Colour::fromRGB(88, 94, 106) : juce::Colour::fromRGB(40, 44, 52);
        juce::Colour baseBot = (style == Style::Cue) ? juce::Colour::fromRGB(48, 52, 60)  : juce::Colour::fromRGB(20, 22, 28);
        if (pressed)
        {
            baseTop = baseTop.darker(0.25f);
            baseBot = baseBot.darker(0.25f);
        }
        juce::ColourGradient grad(baseTop, cx, cy - r, baseBot, cx, cy + r, false);
        g.setGradientFill(grad);
        g.fillEllipse(circle);

        g.setColour(ledCol.withAlpha(intensity));
        g.drawEllipse(circle, juce::jmax(1.8f, r * 0.13f));

        // Icono / texto interior
        g.setColour(juce::Colours::white.withAlpha(lit ? 0.98f : 0.86f));
        if (style == Style::PlayPause)
        {
            const float ic = r * 0.36f;
            juce::Path p;
            p.addTriangle(cx - ic * 0.78f, cy - ic * 0.65f,
                          cx - ic * 0.78f, cy + ic * 0.65f,
                          cx + ic * 0.08f, cy);
            g.fillPath(p);
            g.fillRect(cx + ic * 0.22f, cy - ic * 0.55f, ic * 0.24f, ic * 1.1f);
            g.fillRect(cx + ic * 0.60f, cy - ic * 0.55f, ic * 0.24f, ic * 1.1f);
        }
        else
        {
            const float fSize = (style == Style::Cue) ? juce::jlimit(8.0f, 11.0f, r * 0.45f)
                                                      : juce::jlimit(6.0f, 8.2f, r * 0.34f);
            const float minScale = (style == Style::TransitionFx) ? 0.62f : 0.85f;
            g.setFont(juce::FontOptions(fSize, juce::Font::bold));
            g.drawFittedText(label, circle.reduced(2.5f).toNearestInt(), juce::Justification::centred, 2, minScale);
        }

        if (subH > 0.0f)
        {
            const auto subRect = juce::Rectangle<float>(b.getX(), b.getBottom() - subH, b.getWidth(), subH);
            g.setFont(juce::FontOptions(7.5f, shiftOverlay ? juce::Font::bold : juce::Font::plain));
            g.setColour(shiftOverlay ? juce::Colour::fromRGB(251, 191, 36)
                                     : juce::Colour::fromRGB(145, 152, 168));
            g.drawText(shiftLabel, subRect, juce::Justification::centred);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        pressed = true;
        repaint();
        if (onPress)
            onPress(e.mods.isShiftDown());
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        pressed = false;
        repaint();
    }

private:
    Style style;
    juce::String label;
    juce::String shiftLabel;
    juce::Colour deckAccent { UiPalette::deck1Bright };
    bool lit { false };
    bool pulsing { false };
    bool shiftOverlay { false };
    bool pressed { false };
    float pulseAlpha { 1.0f };
};

class Ddj200ConsoleComponent::PadButton : public juce::Component
{
public:
    PadButton() { setMouseCursor(juce::MouseCursor::PointingHandCursor); }

    void setVisualState(const juce::String& text, juce::Colour col, bool isActive, bool hasData, bool shiftHint, const juce::String& sub = {})
    {
        if (label != text || subLabel != sub || ledColour != col || active != isActive || assigned != hasData || showShiftHint != shiftHint)
        {
            label = text;
            subLabel = sub;
            ledColour = col;
            active = isActive;
            assigned = hasData;
            showShiftHint = shiftHint;
            repaint();
        }
    }

    std::function<void(bool isShift, bool isDown)> onPadEvent;

    void paint(juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat().reduced(1.5f);
        if (r.getWidth() < 8.0f || r.getHeight() < 8.0f)
            return;

        // Glow LED si activo o asignado
        if (active || assigned)
        {
            g.setColour(ledColour.withAlpha(active ? 0.34f : 0.14f));
            g.fillRoundedRectangle(r.expanded(1.2f), 7.0f);
        }

        // Cuerpo de pad goma negra con relieve sutil
        const auto topCol = active ? ledColour.withAlpha(0.28f)
                                   : (pressed ? juce::Colour::fromRGB(36, 40, 48) : juce::Colour::fromRGB(27, 30, 38));
        const auto botCol = active ? ledColour.withAlpha(0.16f)
                                   : juce::Colour::fromRGB(17, 19, 25);
        juce::ColourGradient padGrad(topCol, r.getTopLeft(), botCol, r.getBottomLeft(), false);
        g.setGradientFill(padGrad);
        g.fillRoundedRectangle(r, 6.0f);

        // Borde LED estilo DDJ-200 + sutil bisel superior
        g.setColour(ledColour.withAlpha(active ? 0.98f : (assigned ? 0.72f : 0.28f)));
        g.drawRoundedRectangle(r, 6.0f, active ? 1.8f : 1.1f);
        g.setColour(juce::Colours::white.withAlpha(0.08f));
        g.drawLine(r.getX() + 5.0f, r.getY() + 0.8f, r.getRight() - 5.0f, r.getY() + 0.8f, 0.8f);

        // Barra LED superior del pad
        const auto bar = juce::Rectangle<float>(r.getX() + 6.0f, r.getY() + 3.0f, r.getWidth() - 12.0f, 2.5f);
        g.setColour(ledColour.withAlpha(active ? 1.0f : (assigned ? 0.85f : 0.28f)));
        g.fillRoundedRectangle(bar, 1.25f);

        auto textArea = r.withTrimmedTop(4.5f);
        if (subLabel.isNotEmpty() && r.getHeight() >= 24.0f)
        {
            auto top = textArea.removeFromTop(textArea.getHeight() * 0.54f);
            g.setFont(juce::FontOptions(juce::jlimit(7.5f, 9.5f, r.getHeight() * 0.30f), juce::Font::bold));
            g.setColour(active ? juce::Colours::white : UiPalette::textPrimary);
            g.drawText(label, top, juce::Justification::centred);

            g.setFont(juce::FontOptions("JetBrains Mono", juce::jlimit(7.0f, 8.8f, r.getHeight() * 0.26f), juce::Font::plain));
            g.setColour(UiPalette::textSecondary);
            g.drawText(subLabel, textArea, juce::Justification::centred);
        }
        else
        {
            g.setFont(juce::FontOptions(juce::jlimit(8.0f, 10.0f, r.getHeight() * 0.32f), juce::Font::bold));
            g.setColour(active ? juce::Colours::white : juce::Colour::fromRGB(205, 212, 224).withAlpha(assigned ? 0.95f : 0.65f));
            g.drawText(label, textArea, juce::Justification::centred);
        }

        if (showShiftHint && assigned)
        {
            g.setFont(juce::FontOptions(7.0f, juce::Font::bold));
            g.setColour(juce::Colour::fromRGB(251, 191, 36));
            g.drawText("CLR", r.reduced(3.0f), juce::Justification::bottomRight);
        }
    }

    void mouseDown(const juce::MouseEvent& e) override
    {
        pressed = true;
        repaint();
        if (onPadEvent)
            onPadEvent(e.mods.isShiftDown() || e.mods.isRightButtonDown(), true);
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        pressed = false;
        repaint();
        if (onPadEvent)
            onPadEvent(e.mods.isShiftDown(), false);
    }

private:
    juce::String label;
    juce::String subLabel;
    juce::Colour ledColour { juce::Colour::fromRGB(255, 68, 58) };
    bool active { false };
    bool assigned { false };
    bool showShiftHint { false };
    bool pressed { false };
};

// =============================================================================
// Ddj200ConsoleComponent
// =============================================================================

Ddj200ConsoleComponent::Ddj200ConsoleComponent(AudioEngine& engine, MidiManager& midiMgr)
    : audioEngine(engine),
      midiManager(midiMgr),
      dualWaveform(engine.getDeck(0), engine.getDeck(1)),
      aiMixPanel(engine)
{
    dualWaveform.setCenteredMirrorMode(true);
    addAndMakeVisible(dualWaveform);
    setupDeck(0);
    setupDeck(1);
    setupMixer();

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();
    syncFromEngineToUi();
    startTimerHz(30);
}

Ddj200ConsoleComponent::~Ddj200ConsoleComponent()
{
    LanguageManager::getInstance().removeListener(this);
    stopTimer();
}

void Ddj200ConsoleComponent::visibilityChanged()
{
    if (isVisible())
    {
        syncFromEngineToUi();
        startTimerHz(30);
    }
    else
    {
        stopTimer();
    }
}

void Ddj200ConsoleComponent::languageChanged()
{
    refreshLanguage();
}

void Ddj200ConsoleComponent::refreshLanguage()
{
    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        ui.keyLockBtn.setTooltip(LanguageManager::trUtf8("Key Lock (Master Tempo)", "Key Lock (Master Tempo)"));
        ui.gridBtn.setTooltip(LanguageManager::trUtf8("Editar Beat Grid", "Edit Beat Grid"));
        ui.rangeBtn.setTooltip(LanguageManager::trUtf8("Rango de Tempo (\xC2\xB1" "6% / \xC2\xB1" "10% / \xC2\xB1" "16% / WIDE)",
                                                       "Tempo Range (\xC2\xB1" "6% / \xC2\xB1" "10% / \xC2\xB1" "16% / WIDE)"));
        ui.shiftBtn->setTooltip(LanguageManager::trUtf8("SHIFT: funciones secundarias (Shift+Sync = Modo Pads, Shift+Cue = Inicio, Shift+Transition FX = Phrase Sync)",
                                                        "SHIFT: secondary layer (Shift+Sync = Pad Mode, Shift+Cue = Start, Shift+Transition FX = Phrase Sync)"));
        ui.beatSyncBtn->setTooltip(LanguageManager::trUtf8("SYNC: sincronizar BPM y fase al otro plato",
                                                           "SYNC: match BPM and phase to the other deck"));
        ui.cueBtn->setTooltip(LanguageManager::trUtf8("CUE (con SHIFT: volver al inicio)", "CUE (with SHIFT: return to start)"));
        ui.playBtn->setTooltip(LanguageManager::trUtf8("Reproducir / Pausar", "Play / Pause"));
        ui.modeTabs[0].setText("HOT CUE");
        ui.modeTabs[1].setText("LOOP");
        ui.modeTabs[2].setText("JUMP");
        ui.modeTabs[3].setText("SAMPLER");
    }

    cueMasterBtn.setTooltip(LanguageManager::trUtf8("Escuchar mezcla Master en auriculares", "Monitor Master mix in headphones"));
    cueDeckBtns[0].setTooltip(LanguageManager::trUtf8("Preescucha Canal 1 (PFL)", "Headphone Cue Channel 1 (PFL)"));
    cueDeckBtns[1].setTooltip(LanguageManager::trUtf8("Preescucha Canal 2 (PFL)", "Headphone Cue Channel 2 (PFL)"));
    transitionFxBtn->setTooltip(LanguageManager::trUtf8("TRANSITION FX ON/OFF (con SHIFT: PHRASE SYNC)",
                                                        "TRANSITION FX ON/OFF (with SHIFT: PHRASE SYNC)"));
    transitionFxPresetBtn.setTooltip(LanguageManager::trUtf8("Elegir efecto de transición", "Select Transition FX preset"));
    aiHookBtn.setText(LanguageManager::trUtf8("\xE2\x9C\xA6 Loop IA", "\xE2\x9C\xA6 AI Loop"));
    aiHookBtn.setTooltip(LanguageManager::trUtf8("Loop IA: activa un loop de 4 tiempos sobre una base del tema entrante hasta desactivarlo",
                                                 "AI Loop: locks a 4-beat loop on an incoming track groove until turned off"));
    splitMonoBtn.setTooltip(LanguageManager::trUtf8("Salida Splitter Mono (L = Master, R = Auriculares Cue) para cable Pioneer DDJ-200",
                                                    "Mono Splitter Output (L = Master, R = Headphones Cue) for Pioneer DDJ-200 cable"));
    aiMixModeBtn.setText(LanguageManager::trUtf8("CURVA MIX", "MIX CURVE"));
    aiMixModeBtn.setTooltip(LanguageManager::trUtf8(
        "Alterna la columna central entre controles FX/Cue y el panel compacto CURVA MIX (mantiene visibles los 8 controles de Stems/EQ, MASTER, PHONES y Faders)",
        "Toggle center column between FX/Cue controls and compact MIX CURVE panel (keeps all 8 Stems/EQ knobs, MASTER, PHONES & Faders visible)"));
}

void Ddj200ConsoleComponent::setupDeck(int d)
{
    auto& ui = decks[static_cast<size_t>(d)];
    auto& player = audioEngine.getDeck(d);
    const juce::Colour accent = (d == 0) ? juce::Colour::fromRGB(0, 212, 255) : juce::Colour::fromRGB(255, 107, 74);

    ui.titleLabel.setFont(juce::FontOptions(14.0f, juce::Font::bold));
    ui.titleLabel.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    ui.titleLabel.setText(LanguageManager::trUtf8("Deck ", "Deck ") + juce::String(d + 1)
                          + LanguageManager::trUtf8(" — Arrastra una pista", " — Drop a track"),
                          juce::dontSendNotification);
    addAndMakeVisible(ui.titleLabel);

    ui.artistLabel.setFont(juce::FontOptions(11.5f, juce::Font::plain));
    ui.artistLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    addAndMakeVisible(ui.artistLabel);

    ui.bpmLabel.setFont(juce::FontOptions("JetBrains Mono", 15.5f, juce::Font::bold));
    ui.bpmLabel.setColour(juce::Label::textColourId, accent);
    ui.bpmLabel.setText("-- BPM", juce::dontSendNotification);
    ui.bpmLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(ui.bpmLabel);

    ui.keyBadge.setFont(juce::FontOptions("JetBrains Mono", 11.5f, juce::Font::bold));
    ui.keyBadge.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    ui.keyBadge.setColour(juce::Label::backgroundColourId, UiPalette::bgElevated);
    ui.keyBadge.setJustificationType(juce::Justification::centred);
    ui.keyBadge.setText("--", juce::dontSendNotification);
    addAndMakeVisible(ui.keyBadge);

    ui.timeLabel.setFont(juce::FontOptions("JetBrains Mono", 15.5f, juce::Font::bold));
    ui.timeLabel.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    ui.timeLabel.setJustificationType(juce::Justification::centredRight);
    ui.timeLabel.setText("00:00", juce::dontSendNotification);
    addAndMakeVisible(ui.timeLabel);

    ui.keyLockBtn.setText("KEY");
    ui.keyLockBtn.setFontSize(9.0f);
    ui.keyLockBtn.setCornerRadius(4.0f);
    ui.keyLockBtn.onClick = [this, d]() {
        auto& p = audioEngine.getDeck(d);
        p.setKeylock(!p.isKeylock());
    };
    addAndMakeVisible(ui.keyLockBtn);

    ui.gridBtn.setText("GRID");
    ui.gridBtn.setFontSize(9.0f);
    ui.gridBtn.setCornerRadius(4.0f);
    ui.gridBtn.setCustomColours(juce::Colour::fromRGB(26, 30, 40), juce::Colour::fromRGB(205, 214, 230),
                                UiPalette::accentBright, juce::Colour::fromRGB(54, 62, 80));
    ui.gridBtn.onClick = [this, d]() {
        if (onEditGrid) onEditGrid(d);
    };
    addAndMakeVisible(ui.gridBtn);

    ui.rangeBtn.setFontSize(9.0f);
    ui.rangeBtn.setCornerRadius(4.0f);
    ui.rangeBtn.setCustomColours(juce::Colour::fromRGB(24, 27, 35), juce::Colour::fromRGB(215, 222, 234),
                                 UiPalette::accentBright, juce::Colour::fromRGB(54, 62, 80));
    ui.rangeBtn.onClick = [this, d]() {
        auto& p = audioEngine.getDeck(d);
        const float cur = p.getPitchRange();
        float next = 6.0f;
        if (cur < 8.0f)       next = 10.0f;
        else if (cur < 13.0f) next = 16.0f;
        else if (cur < 30.0f) next = 50.0f;
        else                  next = 6.0f;
        p.setPitchRange(next);
        updateRangeLabel(d);
    };
    addAndMakeVisible(ui.rangeBtn);

    ui.jog = std::make_unique<JogWidget>(player, accent, [this]() { return isShiftActive(); });
    addAndMakeVisible(*ui.jog);

    ui.shiftBtn = std::make_unique<RoundLedButton>(RoundLedButton::Style::Shift, "SHIFT");
    ui.shiftBtn->onPress = [this](bool) {
        uiShiftLatched = !uiShiftLatched;
        const bool active = isShiftActive();
        for (int idx = 0; idx < 2; ++idx)
        {
            decks[static_cast<size_t>(idx)].shiftBtn->setLit(active);
            decks[static_cast<size_t>(idx)].beatSyncBtn->setShiftOverlay(active);
            decks[static_cast<size_t>(idx)].cueBtn->setShiftOverlay(active);
            updatePadAppearance(idx);
        }
        transitionFxBtn->setShiftOverlay(active);
    };
    addAndMakeVisible(*ui.shiftBtn);

    ui.beatSyncBtn = std::make_unique<RoundLedButton>(RoundLedButton::Style::BeatSync, "SYNC");
    ui.beatSyncBtn->setDeckAccent(accent);
    ui.beatSyncBtn->onPress = [this, d](bool modShift) {
        if (isShiftActive() || modShift)
        {
            cyclePadMode(d);
            if (uiShiftLatched && !modShift)
            {
                uiShiftLatched = false;
                setHardwareShiftHeld(hwShiftHeld);
            }
            return;
        }
        if (audioEngine.syncDeckTo(d))
            audioEngine.armPhaseAlign(d == 0 ? 1 : 0);
    };
    addAndMakeVisible(*ui.beatSyncBtn);

    ui.cueBtn = std::make_unique<RoundLedButton>(RoundLedButton::Style::Cue, "CUE", "<<");
    ui.cueBtn->onPress = [this, d](bool modShift) {
        if (isShiftActive() || modShift)
        {
            audioEngine.getDeck(d).setPosition(0.0, true);
            if (uiShiftLatched && !modShift)
            {
                uiShiftLatched = false;
                setHardwareShiftHeld(hwShiftHeld);
            }
            return;
        }
        if (onTriggerCue) onTriggerCue(d);
        else audioEngine.getDeck(d).triggerCue();
    };
    addAndMakeVisible(*ui.cueBtn);

    ui.playBtn = std::make_unique<RoundLedButton>(RoundLedButton::Style::PlayPause, "PLAY");
    ui.playBtn->onPress = [this, d](bool) {
        if (onTogglePlayPause) onTogglePlayPause(d);
        else
        {
            auto& p = audioEngine.getDeck(d);
            if (p.isPlaying()) p.pause();
            else p.play();
        }
    };
    addAndMakeVisible(*ui.playBtn);

    const float initRange = player.getPitchRange();
    ui.tempoFader = std::make_unique<VerticalFaderWidget>(-initRange, initRange, 0.0f, true);
    ui.tempoFader->onValueChange = [this, d](float pct) {
        audioEngine.getDeck(d).setPitchPercent(pct);
        decks[static_cast<size_t>(d)].lastTempoPct = pct;
        repaint(decks[static_cast<size_t>(d)].tempoScaleArea);
    };
    addAndMakeVisible(*ui.tempoFader);

    ui.sideOverview = std::make_unique<OverviewWaveform>(player, accent, d);
    ui.sideOverview->setVerticalMode(true);
    ui.sideOverview->onMixOutEdited = [this]() {
        if (onMixOutEdited)
            onMixOutEdited();
    };
    addChildComponent(*ui.sideOverview);

    for (int m = 0; m < 4; ++m)
    {
        auto& btn = ui.modeTabs[static_cast<size_t>(m)];
        btn.setFontSize(8.2f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, d, m]() {
            decks[static_cast<size_t>(d)].activePadMode = static_cast<PadMode>(m);
            updatePadModeButtons(d);
            updatePadAppearance(d);
        };
        addAndMakeVisible(btn);
    }

    for (int p = 0; p < 8; ++p)
    {
        ui.pads[static_cast<size_t>(p)] = std::make_unique<PadButton>();
        ui.pads[static_cast<size_t>(p)]->onPadEvent = [this, d, p](bool modShift, bool isDown) {
            executePadAction(d, p, isShiftActive() || modShift, isDown);
        };
        addAndMakeVisible(*ui.pads[static_cast<size_t>(p)]);
    }

    updateRangeLabel(d);
    updatePadModeButtons(d);
    updatePadAppearance(d);
}

void Ddj200ConsoleComponent::setupMixer()
{
    const char* eqNames[3] = { "HI", "MID", "LOW" };
    for (int ch = 0; ch < 2; ++ch)
    {
        for (int band = 0; band < 3; ++band)
        {
            eqKnobs[ch][static_cast<size_t>(band)] = std::make_unique<KnobWidget>(eqNames[band], 0.0f, 1.0f, 0.5f, false);
            eqKnobs[ch][static_cast<size_t>(band)]->onValueChange = [this, ch, band](float val) {
                auto& strip = audioEngine.getMixer().getChannel(ch);
                if (eqStemMode[static_cast<size_t>(ch)])
                {
                    if (band == 0)      strip.eqHigh.store(0.5f);
                    else if (band == 1) strip.eqMid.store(0.5f);
                    else                strip.eqLow.store(0.5f);
                    auto& deck = audioEngine.getDeck(ch);
                    deck.setStemEqGain(band, disc::stems::stemEqKnobToGain(val));
                    if (std::abs(val - 0.5f) > 0.02f)
                        deck.ensureStemEqControlActive("ddj_stem_eq_knob");
                }
                else
                {
                    if (band == 0)      strip.eqHigh.store(val);
                    else if (band == 1) strip.eqMid.store(val);
                    else                strip.eqLow.store(val);
                }
            };
            addAndMakeVisible(*eqKnobs[ch][static_cast<size_t>(band)]);
        }

        cfxKnobs[ch] = std::make_unique<KnobWidget>("CFX", -1.0f, 1.0f, 0.0f, true);
        cfxKnobs[ch]->setLabelRightReserve(17.0f);
        cfxKnobs[ch]->onValueChange = [this, ch](float val) {
            auto& strip = audioEngine.getMixer().getChannel(ch);
            if (cfxVocalMode[static_cast<size_t>(ch)])
            {
                strip.filterKnob.store(0.0f);
                audioEngine.getDeck(ch).applyVocalKnobControl(val);
            }
            else
            {
                strip.filterKnob.store(val);
            }
        };
        addAndMakeVisible(*cfxKnobs[ch]);

        auto& eqBtn = eqModeBtns[static_cast<size_t>(ch)];
        eqBtn.setIcon(LucideIcons::IconType::ChevronDown, 9.0f);
        eqBtn.setCornerRadius(3.0f);
        eqBtn.setTooltip(LanguageManager::trUtf8(
            "Cambiar bloque EQ entre Clásico (HI/MID/LOW) y Stems (HIHAT/MELO/KICK)",
            "Switch EQ block between Classic (HI/MID/LOW) and Stems (HIHAT/MELO/KICK)"));
        eqBtn.onClick = [this, ch]() { showEqModeMenu(ch); };
        addAndMakeVisible(eqBtn);

        auto& cfxBtn = cfxModeBtns[static_cast<size_t>(ch)];
        cfxBtn.setIcon(LucideIcons::IconType::ChevronDown, 9.0f);
        cfxBtn.setCornerRadius(3.0f);
        cfxBtn.setTooltip(LanguageManager::trUtf8(
            "Cambiar perilla entre FILTER (CFX) y VOCALS (Instrumental ↔ A capella)",
            "Switch knob between FILTER (CFX) and VOCALS (Instrumental ↔ Acapella)"));
        cfxBtn.onClick = [this, ch]() { showCfxModeMenu(ch); };
        addAndMakeVisible(cfxBtn);

        auto& sepBadge = eqSepBadges[static_cast<size_t>(ch)];
        sepBadge.setText("STEM", juce::dontSendNotification);
        sepBadge.setFont(juce::FontOptions(7.5f, juce::Font::bold));
        sepBadge.setColour(juce::Label::textColourId, UiPalette::stemSlateText);
        sepBadge.setColour(juce::Label::backgroundColourId, UiPalette::stemSlateBg);
        sepBadge.setColour(juce::Label::outlineColourId, UiPalette::stemSlateBorder);
        sepBadge.setJustificationType(juce::Justification::centred);
        sepBadge.setTooltip(LanguageManager::trUtf8(
            "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
            "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
        addChildComponent(sepBadge);

        applyEqStemMode(ch, AudioEngine::getMixerEqStemModeSetting(ch), false);
        applyCfxVocalMode(ch, AudioEngine::getMixerFilterVocalModeSetting(ch), false);

        channelFaders[ch] = std::make_unique<VerticalFaderWidget>(0.0f, 1.0f, 1.0f, false);
        channelFaders[ch]->onValueChange = [this, ch](float val) {
            audioEngine.getMixer().getChannel(ch).volumeFader.store(val);
        };
        addAndMakeVisible(*channelFaders[ch]);
        addAndMakeVisible(channelMeters[static_cast<size_t>(ch)]);
    }

    masterVolKnob = std::make_unique<KnobWidget>("MASTER", 0.0f, 2.0f, 1.0f, false, true, "MIN", "MAX",
                                                 juce::Colour::fromRGB(251, 146, 60));
    masterVolKnob->onValueChange = [this](float val) {
        audioEngine.getMixer().setMasterVolume(val);
    };
    addAndMakeVisible(*masterVolKnob);

    phonesVolKnob = std::make_unique<KnobWidget>("PHONES", 0.0f, 2.0f, 1.0f, false, true, "MIN", "MAX",
                                                 juce::Colour::fromRGB(56, 189, 248));
    phonesVolKnob->onValueChange = [this](float val) {
        audioEngine.getMixer().setPhonesVolume(val);
    };
    addAndMakeVisible(*phonesVolKnob);

    cueMasterBtn.setFontSize(8.5f);
    cueMasterBtn.setCornerRadius(4.0f);
    cueMasterBtn.onClick = [this]() { toggleHeadphoneMasterCue(); };
    addAndMakeVisible(cueMasterBtn);

    for (int d = 0; d < 2; ++d)
    {
        cueDeckBtns[static_cast<size_t>(d)].setFontSize(9.5f);
        cueDeckBtns[static_cast<size_t>(d)].setIcon(LucideIcons::IconType::Headphones, 10.0f);
        cueDeckBtns[static_cast<size_t>(d)].setCornerRadius(4.0f);
        cueDeckBtns[static_cast<size_t>(d)].onClick = [this, d]() {
            auto& strip = audioEngine.getMixer().getChannel(d);
            strip.setCue(!strip.isCue());
        };
        addAndMakeVisible(cueDeckBtns[static_cast<size_t>(d)]);
    }

    transitionFxBtn = std::make_unique<RoundLedButton>(RoundLedButton::Style::TransitionFx, "FX AUTO", "PHRASE SYNC");
    transitionFxBtn->onPress = [this](bool modShift) {
        if (isShiftActive() || modShift)
        {
            triggerPhraseSync();
            if (uiShiftLatched && !modShift)
            {
                uiShiftLatched = false;
                setHardwareShiftHeld(hwShiftHeld);
            }
            return;
        }
        toggleTransitionFx();
    };
    addAndMakeVisible(*transitionFxBtn);

    transitionFxPresetBtn.setFontSize(8.5f);
    transitionFxPresetBtn.setCornerRadius(4.0f);
    transitionFxPresetBtn.setCustomColours(juce::Colour::fromRGB(24, 27, 34),
                                           juce::Colour::fromRGB(220, 224, 234),
                                           juce::Colour::fromRGB(244, 63, 94),
                                           juce::Colour::fromRGB(55, 62, 76));
    transitionFxPresetBtn.onClick = [this]() { showTransitionPresetMenu(); };
    addAndMakeVisible(transitionFxPresetBtn);

    aiHookBtn.setFontSize(8.5f);
    aiHookBtn.setCornerRadius(4.0f);
    aiHookBtn.onClick = [this]() { toggleAiHook(); };
    addAndMakeVisible(aiHookBtn);

    splitMonoBtn.setFontSize(8.0f);
    splitMonoBtn.setCornerRadius(3.5f);
    splitMonoBtn.onClick = [this]() {
        audioEngine.setSplitMonoOutput(!audioEngine.isSplitMonoOutput());
        if (onSplitMonoChanged)
            onSplitMonoChanged();
    };
    addAndMakeVisible(splitMonoBtn);

    aiMixModeBtn.setFontSize(8.0f);
    aiMixModeBtn.setCornerRadius(3.5f);
    aiMixModeBtn.onClick = [this]() { setAiMixMode(!aiMixMode); };
    addAndMakeVisible(aiMixModeBtn);

    addChildComponent(aiMixPanel);

    crossfader = std::make_unique<CrossfaderWidget>();
    crossfader->onValueChange = [this](float val) {
        audioEngine.setCrossfader(val);
    };
    addAndMakeVisible(*crossfader);
    setAiMixMode(false);
}

void Ddj200ConsoleComponent::showTransitionPresetMenu()
{
    juce::PopupMenu menu;
    const int cur = audioEngine.getMixer().getTransitionFxType();
    for (int i = 0; i < 4; ++i)
        menu.addItem(i + 1, transitionPresetName(i), true, cur == i);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(transitionFxPresetBtn),
                       [this](int res) {
        if (res > 0)
        {
            audioEngine.getMixer().setTransitionFxType(res - 1);
            transitionFxPresetBtn.setText(transitionPresetName(res - 1));
        }
    });
}

void Ddj200ConsoleComponent::applyEqStemMode(int ch, bool stemMode, bool userAction)
{
    if (ch < 0 || ch > 1)
        return;

    eqStemMode[static_cast<size_t>(ch)] = stemMode;
    auto& deck = audioEngine.getDeck(ch);
    auto& strip = audioEngine.getMixer().getChannel(ch);
    auto& eqBtn = eqModeBtns[static_cast<size_t>(ch)];
    const juce::Colour stemCol = UiPalette::accentBright;

    if (stemMode)
    {
        const char* stemNames[3] = { "HIHAT", "MELO", "KICK" };
        for (int b = 0; b < 3; ++b)
        {
            eqKnobs[ch][static_cast<size_t>(b)]->setLabelText(stemNames[b]);
            eqKnobs[ch][static_cast<size_t>(b)]->setStemAccent(true);
        }
        eqBtn.setCustomColours(juce::Colour::fromRGB(22, 34, 52),
                               stemCol,
                               stemCol,
                               stemCol.withAlpha(0.75f));
        strip.eqHigh.store(0.5f);
        strip.eqMid.store(0.5f);
        strip.eqLow.store(0.5f);
        if (userAction)
        {
            deck.resetStemEqControls();
            for (int b = 0; b < 3; ++b)
                eqKnobs[ch][static_cast<size_t>(b)]->setValueFromEngine(0.5f);
        }
        deck.setEqStemUiActive(true);
        if (userAction && deck.isLoaded())
            deck.requestStemsSeparation("ddj_eq_stem_menu", true);
    }
    else
    {
        const char* classicNames[3] = { "HI", "MID", "LOW" };
        for (int b = 0; b < 3; ++b)
        {
            eqKnobs[ch][static_cast<size_t>(b)]->setLabelText(classicNames[b]);
            eqKnobs[ch][static_cast<size_t>(b)]->setStemAccent(false);
        }
        eqBtn.setCustomColours(juce::Colour::fromRGB(22, 25, 34),
                               juce::Colour::fromRGB(150, 158, 176),
                               stemCol,
                               juce::Colour::fromRGB(42, 48, 62));
        eqSepBadges[static_cast<size_t>(ch)].setVisible(false);
        deck.setEqStemUiActive(false);
        if (userAction)
        {
            deck.resetStemEqControls();
            strip.eqHigh.store(0.5f);
            strip.eqMid.store(0.5f);
            strip.eqLow.store(0.5f);
            for (int b = 0; b < 3; ++b)
                eqKnobs[ch][static_cast<size_t>(b)]->setValueFromEngine(0.5f);
        }
    }
}

void Ddj200ConsoleComponent::applyCfxVocalMode(int ch, bool vocalMode, bool userAction)
{
    if (ch < 0 || ch > 1)
        return;

    cfxVocalMode[static_cast<size_t>(ch)] = vocalMode;
    auto& deck = audioEngine.getDeck(ch);
    deck.setFilterVocalUiActive(vocalMode);
    auto& strip = audioEngine.getMixer().getChannel(ch);
    auto& cfxBtn = cfxModeBtns[static_cast<size_t>(ch)];
    const juce::Colour stemCol = UiPalette::accentBright;

    if (vocalMode)
    {
        cfxKnobs[ch]->setLabelText("VOCALS");
        cfxKnobs[ch]->setSubLabels("INST", "VOC");
        cfxKnobs[ch]->setStemAccent(true);
        cfxBtn.setCustomColours(juce::Colour::fromRGB(22, 34, 52),
                                stemCol,
                                stemCol,
                                stemCol.withAlpha(0.75f));
        strip.filterKnob.store(0.0f);
        if (userAction)
        {
            deck.setVocalStemBalance(0.0f);
            cfxKnobs[ch]->setValueFromEngine(0.0f);
            if (deck.isLoaded())
                deck.requestStemsSeparation("ddj_vocal_menu", true);
        }
    }
    else
    {
        cfxKnobs[ch]->setLabelText("CFX");
        cfxKnobs[ch]->setSubLabels("LOW", "HI");
        cfxKnobs[ch]->setStemAccent(false);
        cfxBtn.setCustomColours(juce::Colour::fromRGB(22, 25, 34),
                                juce::Colour::fromRGB(150, 158, 176),
                                stemCol,
                                juce::Colour::fromRGB(42, 48, 62));
        if (userAction)
        {
            deck.setVocalStemBalance(0.0f);
            strip.filterKnob.store(0.0f);
            cfxKnobs[ch]->setValueFromEngine(0.0f);
        }
    }
}

void Ddj200ConsoleComponent::showEqModeMenu(int ch)
{
    if (ch < 0 || ch > 1)
        return;

    juce::PopupMenu menu;
    menu.addItem(1, LanguageManager::trUtf8("EQ Clásico (HI / MID / LOW)", "Classic EQ (HI / MID / LOW)"),
                 true, !eqStemMode[static_cast<size_t>(ch)]);
    menu.addItem(2, LanguageManager::trUtf8("Stems (HIHAT / MELO / KICK)", "Stems (HIHAT / MELO / KICK)"),
                 true, eqStemMode[static_cast<size_t>(ch)]);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(eqModeBtns[static_cast<size_t>(ch)]),
                       [safe = juce::Component::SafePointer<Ddj200ConsoleComponent>(this), ch](int res)
                       {
                           if (safe == nullptr || res == 0)
                               return;
                           const bool wantStem = (res == 2);
                           AudioEngine::setMixerEqStemModeSetting(ch, wantStem);
                           safe->applyEqStemMode(ch, wantStem, true);
                       });
}

void Ddj200ConsoleComponent::showCfxModeMenu(int ch)
{
    if (ch < 0 || ch > 1)
        return;

    juce::PopupMenu menu;
    menu.addItem(1, LanguageManager::trUtf8("FILTER (CFX)", "FILTER (CFX)"),
                 true, !cfxVocalMode[static_cast<size_t>(ch)]);
    menu.addItem(2, LanguageManager::trUtf8("VOCALS (Inst ↔ Acapella)", "VOCALS (Inst ↔ Acapella)"),
                 true, cfxVocalMode[static_cast<size_t>(ch)]);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(cfxModeBtns[static_cast<size_t>(ch)]),
                       [safe = juce::Component::SafePointer<Ddj200ConsoleComponent>(this), ch](int res)
                       {
                           if (safe == nullptr || res == 0)
                               return;
                           const bool wantVocal = (res == 2);
                           AudioEngine::setMixerFilterVocalModeSetting(ch, wantVocal);
                           safe->applyCfxVocalMode(ch, wantVocal, true);
                       });
}

void Ddj200ConsoleComponent::cyclePadMode(int deckIndex)
{
    if (deckIndex < 0 || deckIndex > 1)
        return;
    auto& ui = decks[static_cast<size_t>(deckIndex)];
    const int next = (static_cast<int>(ui.activePadMode) + 1) % 4;
    ui.activePadMode = static_cast<PadMode>(next);
    updatePadModeButtons(deckIndex);
    updatePadAppearance(deckIndex);
}

Ddj200ConsoleComponent::PadMode Ddj200ConsoleComponent::getPadMode(int deckIndex) const
{
    if (deckIndex < 0 || deckIndex > 1)
        return PadMode::HotCue;
    return decks[static_cast<size_t>(deckIndex)].activePadMode;
}

void Ddj200ConsoleComponent::handleHardwarePad(int deckIndex, int padIndex, bool shifted, bool isNoteOn)
{
    executePadAction(deckIndex, padIndex, shifted, isNoteOn);
}

void Ddj200ConsoleComponent::executePadAction(int d, int padIdx, bool shifted, bool isNoteOn)
{
    if (d < 0 || d > 1 || padIdx < 0 || padIdx >= 8)
        return;

    auto& deck = audioEngine.getDeck(d);
    const PadMode mode = decks[static_cast<size_t>(d)].activePadMode;

    if (mode == PadMode::HotCue)
    {
        if (!isNoteOn)
            return;
        if (shifted)
            deck.clearHotCue(padIdx);
        else if (deck.hasHotCue(padIdx))
            deck.jumpToHotCue(padIdx);
        else
            deck.setHotCue(padIdx, deck.getPosition());
        updatePadAppearance(d);
        return;
    }

    if (mode == PadMode::BeatLoop)
    {
        if (!isNoteOn)
            return;
        static constexpr double loopBeats[7] = { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0 };
        if (padIdx == 7 || shifted)
        {
            deck.exitLoop();
            if (aiHookEngaged && aiHookDeck == d)
                aiHookEngaged = false;
        }
        else if (deck.isLoaded())
        {
            const double beats = loopBeats[padIdx];
            const double interval = deck.getBeatIntervalSeconds();
            const double len = beats * interval;
            if (deck.isLooping() && std::abs(deck.getLoopLength() - len) < 0.02)
            {
                deck.exitLoop();
            }
            else
            {
                const double start = DeckPlayer::rollStartFor(deck.getPosition(), deck.getFirstBeatOffset(), interval, 1.0);
                deck.setLoop(juce::jmax(0.0, start), len, true);
            }
        }
        updatePadAppearance(d);
        return;
    }

    if (mode == PadMode::BeatJump)
    {
        if (!isNoteOn || !deck.isLoaded())
            return;
        static constexpr double jumps[8] = { -8.0, -4.0, -2.0, -1.0, 1.0, 2.0, 4.0, 8.0 };
        deck.jumpBeats(jumps[padIdx]);
        return;
    }

    if (mode == PadMode::Sampler)
    {
        if (isNoteOn)
            audioEngine.getSampler().trigger(padIdx);
        else if (shifted)
            audioEngine.getSampler().stopSlot(padIdx);
        updatePadAppearance(d);
    }
}

void Ddj200ConsoleComponent::toggleTransitionFx()
{
    auto& mx = audioEngine.getMixer();
    mx.setTransitionFxEnabled(!mx.isTransitionFxEnabled());
    syncFromEngineToUi();
}

void Ddj200ConsoleComponent::triggerPhraseSync()
{
    const float xf = audioEngine.getMixer().getCrossfader();
    const int targetDeck = (xf <= 0.0f) ? 1 : 0;
    audioEngine.phraseSyncDeckTo(targetDeck);
}

void Ddj200ConsoleComponent::toggleHeadphoneMasterCue()
{
    auto& mx = audioEngine.getMixer();
    mx.setCueMix(mx.getCueMix() < 0.25f ? 0.5f : 0.0f);
    syncFromEngineToUi();
}

int Ddj200ConsoleComponent::determineIncomingDeckForAi() const
{
    const float xf = audioEngine.getMixer().getCrossfader();
    const bool d1Loaded = audioEngine.getDeck(0).isLoaded();
    const bool d2Loaded = audioEngine.getDeck(1).isLoaded();
    if (!d1Loaded && !d2Loaded)
        return -1;
    if (d1Loaded && !d2Loaded)
        return 0;
    if (d2Loaded && !d1Loaded)
        return 1;
    // Con ambos cargados: si el crossfader está en Deck 1 (<=0), el entrante es Deck 2 (1), y viceversa
    return (xf <= 0.0f) ? 1 : 0;
}

void Ddj200ConsoleComponent::toggleAiHook()
{
    if (aiHookEngaged)
    {
        if (aiHookDeck >= 0 && aiHookDeck <= 1)
            audioEngine.releaseAiBaseLoop(aiHookDeck);
        aiHookEngaged = false;
        aiHookDeck = -1;
    }
    else
    {
        const int target = determineIncomingDeckForAi();
        if (target >= 0 && audioEngine.engageAiBaseLoop(target))
        {
            aiHookEngaged = true;
            aiHookDeck = target;
        }
    }
    syncFromEngineToUi();
}

void Ddj200ConsoleComponent::setHardwareShiftHeld(bool held)
{
    hwShiftHeld = held;
    const bool active = isShiftActive();
    for (int d = 0; d < 2; ++d)
    {
        decks[static_cast<size_t>(d)].shiftBtn->setLit(active);
        decks[static_cast<size_t>(d)].beatSyncBtn->setShiftOverlay(active);
        decks[static_cast<size_t>(d)].cueBtn->setShiftOverlay(active);
        updatePadAppearance(d);
    }
    transitionFxBtn->setShiftOverlay(active);
}

bool Ddj200ConsoleComponent::isShiftActive() const
{
    return uiShiftLatched || hwShiftHeld;
}

void Ddj200ConsoleComponent::updateRangeLabel(int d)
{
    auto& ui = decks[static_cast<size_t>(d)];
    const float r = audioEngine.getDeck(d).getPitchRange();
    juce::String txt = juce::String::fromUTF8("\xC2\xB1" "10%");
    if (r < 8.0f)       txt = juce::String::fromUTF8("\xC2\xB1" "6%");
    else if (r < 13.0f) txt = juce::String::fromUTF8("\xC2\xB1" "10%");
    else if (r < 30.0f) txt = juce::String::fromUTF8("\xC2\xB1" "16%");
    else                txt = "WIDE";
    ui.rangeBtn.setText(txt);
    ui.tempoFader->setRange(-r, r);
}

void Ddj200ConsoleComponent::updatePadModeButtons(int d)
{
    auto& ui = decks[static_cast<size_t>(d)];
    for (int m = 0; m < 4; ++m)
    {
        const bool sel = (static_cast<int>(ui.activePadMode) == m);
        ui.modeTabs[static_cast<size_t>(m)].setCustomColours(
            sel ? juce::Colour::fromRGB(239, 68, 68).withAlpha(0.24f) : juce::Colour::fromRGB(20, 22, 28),
            sel ? juce::Colour::fromRGB(255, 110, 96) : juce::Colour::fromRGB(130, 138, 152),
            juce::Colour::fromRGB(255, 110, 96),
            sel ? juce::Colour::fromRGB(239, 68, 68).withAlpha(0.85f) : juce::Colour::fromRGB(40, 44, 54));
    }
}

void Ddj200ConsoleComponent::updatePadAppearance(int d)
{
    auto& ui = decks[static_cast<size_t>(d)];
    const auto& deck = audioEngine.getDeck(d);
    const bool shiftOn = isShiftActive();
    const juce::Colour coralLed = juce::Colour::fromRGB(255, 68, 58);

    if (ui.activePadMode == PadMode::HotCue)
    {
        for (int p = 0; p < 8; ++p)
        {
            const bool has = deck.hasHotCue(p);
            const juce::Colour col = has ? DeckPlayer::hotCueColour(p) : coralLed;
            juce::String ts;
            if (has)
            {
                const int sec = juce::jmax(0, static_cast<int>(std::floor(deck.getHotCue(p) + 0.05)));
                ts = juce::String::formatted("%d:%02d", sec / 60, sec % 60);
            }
            ui.pads[static_cast<size_t>(p)]->setVisualState("CUE " + juce::String(p + 1), col, false, has, shiftOn, ts);
        }
    }
    else if (ui.activePadMode == PadMode::BeatLoop)
    {
        static const char* labels[8] = { "1/4", "1/2", "1", "2", "4", "8", "16", "EXIT" };
        static constexpr double beats[7] = { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0 };
        const bool looping = deck.isLooping();
        const double curLen = deck.getLoopLength();
        const double interval = deck.getBeatIntervalSeconds();
        for (int p = 0; p < 8; ++p)
        {
            const bool isThis = looping && (p < 7) && std::abs(curLen - beats[p] * interval) < 0.025;
            ui.pads[static_cast<size_t>(p)]->setVisualState(labels[p],
                p == 7 ? juce::Colour::fromRGB(245, 158, 11) : coralLed,
                isThis, p == 7 ? looping : true, false);
        }
    }
    else if (ui.activePadMode == PadMode::BeatJump)
    {
        static const char* labels[8] = { "-8", "-4", "-2", "-1", "+1", "+2", "+4", "+8" };
        for (int p = 0; p < 8; ++p)
            ui.pads[static_cast<size_t>(p)]->setVisualState(labels[p], coralLed, false, deck.isLoaded(), false);
    }
    else // Sampler
    {
        auto& smp = audioEngine.getSampler();
        for (int p = 0; p < 8; ++p)
        {
            const bool loaded = smp.isLoaded(p);
            ui.pads[static_cast<size_t>(p)]->setVisualState("S" + juce::String(p + 1),
                juce::Colour::fromRGB(251, 113, 133), false, loaded, false);
        }
    }
}

void Ddj200ConsoleComponent::updateDeckHeader(int d)
{
    auto& ui = decks[static_cast<size_t>(d)];
    auto& deck = audioEngine.getDeck(d);

    if (deck.isLoaded())
    {
        const auto title = deck.getTrackTitle();
        const auto cleanTitle = title.isNotEmpty() ? title : deck.getCurrentFile().getFileNameWithoutExtension();
        const auto displayArtist = TimeFormat::sanitizeDisplayArtist(deck.getTrackArtist(), cleanTitle);
        ui.titleLabel.setText(cleanTitle, juce::dontSendNotification);
        ui.artistLabel.setText(displayArtist, juce::dontSendNotification);

        const double bpm = deck.getBpm();
        ui.bpmLabel.setText(bpm > 0.0 ? formatBpm(bpm) + " BPM" : "-- BPM", juce::dontSendNotification);

        const auto keyTxt = deck.getDisplayCamelot();
        ui.keyBadge.setText(keyTxt.isNotEmpty() ? keyTxt : "--", juce::dontSendNotification);
        ui.keyBadge.setColour(juce::Label::textColourId,
                              keyTxt != "--" ? deck.getDisplayKeyColour() : juce::Colour::fromRGB(160, 168, 182));

        ui.timeLabel.setText(TimeFormat::formatRemainingMmSs(deck.getPosition(), deck.getLengthInSeconds()),
                             juce::dontSendNotification);
    }
    else
    {
        ui.titleLabel.setText(LanguageManager::trUtf8("Deck ", "Deck ") + juce::String(d + 1)
                              + LanguageManager::trUtf8(" — Arrastra una pista", " — Drop a track"),
                              juce::dontSendNotification);
        ui.artistLabel.setText("", juce::dontSendNotification);
        ui.bpmLabel.setText("-- BPM", juce::dontSendNotification);
        ui.keyBadge.setText("--", juce::dontSendNotification);
        ui.keyBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(145, 152, 168));
        ui.timeLabel.setText("00:00", juce::dontSendNotification);
    }

    const bool loaded = deck.isLoaded();
    const bool klActive = loaded && deck.isKeylock();
    ui.keyLockBtn.setCustomColours(
        klActive ? UiPalette::accent.withAlpha(0.24f) : UiPalette::bgCard,
        klActive ? UiPalette::accentBright : (loaded ? UiPalette::textSecondary : UiPalette::textMuted),
        loaded ? UiPalette::accentBright : UiPalette::textSecondary,
        klActive ? UiPalette::accent.withAlpha(0.75f) : UiPalette::borderSubtle);
}

void Ddj200ConsoleComponent::syncFromEngineToUi()
{
    auto& mx = audioEngine.getMixer();
    const float pulsePhase = static_cast<float>(juce::Time::getMillisecondCounter() * 0.006);

    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        auto& deck = audioEngine.getDeck(d);
        auto& other = audioEngine.getDeck(d == 0 ? 1 : 0);

        updateDeckHeader(d);
        ui.jog->updateFromDeck();
        if (ui.sideOverview && ui.sideOverview->isVisible())
            ui.sideOverview->updateWaveform();
        updateRangeLabel(d);
        const float pitchPct = deck.getPitchPercent();
        ui.tempoFader->setValueFromEngine(pitchPct);
        if (std::abs(pitchPct - ui.lastTempoPct) > 0.04f)
        {
            ui.lastTempoPct = pitchPct;
            repaint(ui.tempoScaleArea);
        }

        const bool playing = deck.isPlaying();
        const bool loaded = deck.isLoaded();
        ui.playBtn->setLit(playing, loaded && !playing);
        ui.playBtn->setPulsePhase(pulsePhase);
        ui.cueBtn->setLit(loaded && !playing);

        const bool synced = loaded && other.isLoaded() && deck.getBpm() > 0.0 && other.getBpm() > 0.0
                         && std::abs(AudioEngine::normalizeBpmTo(other.getBpm(), deck.getBpm()) - deck.getBpm()) < 0.08;
        ui.beatSyncBtn->setLit(synced);

        updatePadAppearance(d);

        const bool persistedEq = AudioEngine::getMixerEqStemModeSetting(d);
        if (persistedEq != eqStemMode[static_cast<size_t>(d)])
            applyEqStemMode(d, persistedEq, false);
        const bool persistedCfx = AudioEngine::getMixerFilterVocalModeSetting(d);
        if (persistedCfx != cfxVocalMode[static_cast<size_t>(d)])
            applyCfxVocalMode(d, persistedCfx, false);

        const auto curFile = loaded ? deck.getCurrentFile() : juce::File();
        if (curFile != eqLastTrackFile[static_cast<size_t>(d)])
        {
            eqLastTrackFile[static_cast<size_t>(d)] = curFile;
            if (eqStemMode[static_cast<size_t>(d)] && loaded)
            {
                bool anyMoved = false;
                for (int b = 0; b < 3; ++b)
                {
                    const float kv = eqKnobs[d][static_cast<size_t>(b)]->getValue();
                    deck.setStemEqGain(b, disc::stems::stemEqKnobToGain(kv));
                    if (std::abs(kv - 0.5f) > 0.02f)
                        anyMoved = true;
                }
                if (anyMoved)
                    deck.ensureStemEqControlActive("ddj_stem_eq_track_load");
            }
            if (cfxVocalMode[static_cast<size_t>(d)] && loaded)
                deck.applyVocalKnobControl(cfxKnobs[d]->getValue());
            if ((eqStemMode[static_cast<size_t>(d)] || cfxVocalMode[static_cast<size_t>(d)])
                && loaded && !deck.hasRequestedStems())
            {
                deck.requestStemsSeparation("ddj_track_load_stem_mode", true);
            }
        }

        const bool stemUiOn = eqStemMode[static_cast<size_t>(d)];
        const bool sepEnabled = (stemUiOn || cfxVocalMode[static_cast<size_t>(d)]) && loaded;
        const auto stage = sepEnabled
            ? deck.getActiveStemStage()
            : DeckPlayer::ActiveStemStage::Off;
        const bool showSep = stemUiOn || (stage != DeckPlayer::ActiveStemStage::Off);
        auto& badge = eqSepBadges[static_cast<size_t>(d)];
        if (showSep)
        {
            juce::String txt;
            if (stage == DeckPlayer::ActiveStemStage::Error)
            {
                txt = "ERR";
                badge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(248, 113, 113));
                badge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(46, 16, 20));
                badge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(220, 38, 38));
                const juce::String errTxt = deck.getStemErrorText();
                badge.setTooltip(LanguageManager::trUtf8("Error en Stems: ", "Stems Error: ")
                                 + (errTxt.isNotEmpty() ? errTxt : "Decode error"));
            }
            else if (stage == DeckPlayer::ActiveStemStage::Ready)
            {
                txt = "4S";
                badge.setColour(juce::Label::textColourId, UiPalette::stemSlateText);
                badge.setColour(juce::Label::backgroundColourId, UiPalette::stemSlateBg);
                badge.setColour(juce::Label::outlineColourId, UiPalette::stemSlateBorder);
                badge.setTooltip(LanguageManager::trUtf8(
                    "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
                    "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
            }
            else if (stage != DeckPlayer::ActiveStemStage::Off)
            {
                int done4 = 0, tot4 = 0;
                deck.getFourStemStreamProgress(done4, tot4);
                const int pct = (tot4 > 0) ? juce::jlimit(12, 99, (int)std::round(100.0 * done4 / tot4)) : 12;
                txt = juce::String(pct) + "%";
                badge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(245, 158, 11));
                badge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(36, 26, 12));
                badge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(146, 64, 14));
                badge.setTooltip(LanguageManager::trUtf8(
                    "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
                    "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
            }
            else
            {
                // Mismo tamaño y píldora simétrica en ambos decks cuando Stems está seleccionado pero inactivo
                txt = "STEM";
                badge.setColour(juce::Label::textColourId, UiPalette::textMuted);
                badge.setColour(juce::Label::backgroundColourId, UiPalette::bgCard);
                badge.setColour(juce::Label::outlineColourId, UiPalette::borderSubtle);
                badge.setTooltip(LanguageManager::trUtf8(
                    "Modo Stems armado (carga una pista para activar separación 4S)",
                    "Stems mode armed (load a track to run 4S separation)"));
            }
            if (badge.getText() != txt)
                badge.setText(txt, juce::dontSendNotification);
        }
        if (badge.isVisible() != showSep)
            badge.setVisible(showSep);

        auto& strip = mx.getChannel(d);
        if (eqStemMode[static_cast<size_t>(d)])
        {
            eqKnobs[d][0]->setValueFromEngine(ddjStemGainToKnob(deck.getStemEqGain(0)));
            eqKnobs[d][1]->setValueFromEngine(ddjStemGainToKnob(deck.getStemEqGain(1)));
            eqKnobs[d][2]->setValueFromEngine(ddjStemGainToKnob(deck.getStemEqGain(2)));
        }
        else
        {
            eqKnobs[d][0]->setValueFromEngine(strip.eqHigh.load());
            eqKnobs[d][1]->setValueFromEngine(strip.eqMid.load());
            eqKnobs[d][2]->setValueFromEngine(strip.eqLow.load());
        }
        cfxKnobs[d]->setValueFromEngine(cfxVocalMode[static_cast<size_t>(d)]
                                            ? deck.getVocalStemBalance()
                                            : strip.filterKnob.load());
        channelFaders[d]->setValueFromEngine(strip.volumeFader.load());
        channelMeters[static_cast<size_t>(d)].setLevels(strip.meterPeakLeft.load(), strip.meterPeakRight.load());

        const bool cueOn = strip.isCue();
        cueDeckBtns[static_cast<size_t>(d)].setCustomColours(
            cueOn ? juce::Colour::fromRGB(245, 158, 11).withAlpha(0.28f) : juce::Colour::fromRGB(24, 27, 35),
            cueOn ? juce::Colour::fromRGB(251, 191, 36) : juce::Colour::fromRGB(165, 172, 186),
            juce::Colour::fromRGB(251, 191, 36),
            cueOn ? juce::Colour::fromRGB(245, 158, 11) : juce::Colour::fromRGB(48, 54, 70));
    }

    if (crossfader != nullptr)
        crossfader->setValueFromEngine(mx.getCrossfader());
    if (masterVolKnob)
        masterVolKnob->setValueFromEngine(mx.getMasterVolume());
    if (phonesVolKnob)
        phonesVolKnob->setValueFromEngine(mx.getPhonesVolume());

    const bool masterCueOn = mx.getCueMix() >= 0.25f;
    cueMasterBtn.setCustomColours(
        masterCueOn ? juce::Colour::fromRGB(245, 158, 11).withAlpha(0.32f) : juce::Colour::fromRGB(24, 27, 35),
        masterCueOn ? juce::Colour::fromRGB(251, 191, 36) : juce::Colour::fromRGB(185, 192, 206),
        juce::Colour::fromRGB(251, 191, 36),
        masterCueOn ? juce::Colour::fromRGB(245, 158, 11) : juce::Colour::fromRGB(52, 58, 72));

    const bool tFxOn = mx.isTransitionFxEnabled();
    transitionFxBtn->setLit(tFxOn);
    transitionFxPresetBtn.setText(transitionPresetName(mx.getTransitionFxType()));

    // Si el usuario apagó el loop manualmente en el deck, reflejar en AI LOOP
    if (aiHookEngaged && !audioEngine.isAiBaseLoopEngaged(aiHookDeck))
    {
        aiHookEngaged = false;
        aiHookDeck = -1;
    }
    aiHookBtn.setCustomColours(
        aiHookEngaged ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
        aiHookEngaged ? UiPalette::hwActiveLed : UiPalette::hwKeyText,
        UiPalette::hwActiveLed,
        aiHookEngaged ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
    aiHookBtn.setBorderWidth(aiHookEngaged ? 1.5f : 1.0f);
    aiHookBtn.setIndicatorDot(aiHookEngaged, UiPalette::hwActiveLed);

    const bool splitOn = audioEngine.isSplitMonoOutput();
    splitMonoBtn.setCustomColours(
        splitOn ? UiPalette::liveGreenBg : UiPalette::bgCard,
        splitOn ? UiPalette::liveGreenBright : UiPalette::textSecondary,
        UiPalette::liveGreenBright,
        splitOn ? UiPalette::liveGreen : UiPalette::borderStrong);

    aiMixModeBtn.setCustomColours(
        aiMixMode ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
        UiPalette::hwKeyText,
        UiPalette::hwActiveLed,
        aiMixMode ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
    aiMixModeBtn.setBorderWidth(aiMixMode ? 1.5f : 1.0f);
    aiMixModeBtn.setIndicatorDot(aiMixMode, UiPalette::hwActiveLed);
    if (aiMixMode)
        aiMixPanel.syncFromEngine();
}

void Ddj200ConsoleComponent::setAiMixMode(bool active)
{
    aiMixMode = active;
    const bool showCenterFx = !active;
    // Keep all 8 EQ/Stems knobs (HIHAT/MELO/KICK/VOCALS) always visible!
    for (int ch = 0; ch < 2; ++ch)
    {
        for (int b = 0; b < 3; ++b)
            if (eqKnobs[ch][static_cast<size_t>(b)])
                eqKnobs[ch][static_cast<size_t>(b)]->setVisible(true);
        if (cfxKnobs[ch])
            cfxKnobs[ch]->setVisible(true);
        eqModeBtns[static_cast<size_t>(ch)].setVisible(true);
        cfxModeBtns[static_cast<size_t>(ch)].setVisible(true);
    }
    cueMasterBtn.setVisible(showCenterFx);
    if (transitionFxBtn)
        transitionFxBtn->setVisible(showCenterFx);
    transitionFxPresetBtn.setVisible(showCenterFx);
    aiHookBtn.setVisible(showCenterFx);
    aiMixPanel.setVisible(active);
    syncFromEngineToUi();
    resized();
    repaint();
}

void Ddj200ConsoleComponent::timerCallback()
{
    syncFromEngineToUi();
    repaint(midiLedBounds.expanded(4));
    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        if (ui.sideOverview != nullptr)
            ui.sideOverview->updateWaveform();
        if (!ui.sideOverviewArea.isEmpty())
        {
            const auto& deck = audioEngine.getDeck(d);
            const bool loaded = deck.isLoaded();
            const juce::uint32 secRev = deck.getSectionRevision();
            const int secIdx = loaded ? deck.sectionIndexAt(deck.getPosition()) : -1;
            const int posSec = loaded ? TimeFormat::elapsedWholeSeconds(deck.getPosition(), deck.getLengthInSeconds()) : -1;
            const int lenSec = loaded ? TimeFormat::totalWholeSeconds(deck.getLengthInSeconds()) : -1;
            if (loaded != ui.lastSideLoaded || secRev != ui.lastSideSectionRev || secIdx != ui.lastSideSectionIdx)
            {
                ui.lastSideLoaded = loaded;
                ui.lastSideSectionRev = secRev;
                ui.lastSideSectionIdx = secIdx;
                ui.lastSidePosSec = posSec;
                ui.lastSideLenSec = lenSec;
                repaint(ui.sideOverviewArea);
            }
            else if (posSec != ui.lastSidePosSec || lenSec != ui.lastSideLenSec)
            {
                ui.lastSidePosSec = posSec;
                ui.lastSideLenSec = lenSec;
                repaint(ui.sideOverviewArea.withTop(ui.sideOverviewArea.getBottom() - 28));
            }
        }
    }
}

void Ddj200ConsoleComponent::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour::fromRGB(12, 13, 17));

    // Fondo de cabeceras de pista superiores con línea acento por deck
    for (int d = 0; d < 2; ++d)
    {
        const auto hdr = decks[static_cast<size_t>(d)].headerArea.toFloat();
        if (hdr.isEmpty())
            continue;
        const juce::Colour accent = (d == 0) ? juce::Colour::fromRGB(0, 212, 255) : juce::Colour::fromRGB(255, 107, 74);
        juce::ColourGradient hdrGrad(juce::Colour::fromRGB(22, 25, 34), hdr.getTopLeft(),
                                     juce::Colour::fromRGB(16, 18, 25), hdr.getBottomLeft(), false);
        g.setGradientFill(hdrGrad);
        g.fillRoundedRectangle(hdr, 5.0f);
        g.setColour(juce::Colour::fromRGB(42, 48, 62));
        g.drawRoundedRectangle(hdr, 5.0f, 1.0f);

        // Barra lateral luminosa identificadora de Deck 1 / Deck 2
        g.setColour(accent);
        const float barX = (d == 0) ? (hdr.getX() + 1.5f) : (hdr.getRight() - 4.5f);
        g.fillRoundedRectangle(barX, hdr.getY() + 3.0f, 3.0f, hdr.getHeight() - 6.0f, 1.5f);
    }

    if (chassisBounds.isEmpty())
        return;

    // Paneles laterales de onda completa (solo visibles en monitores anchos >= 1340 px)
    for (int d = 0; d < 2; ++d)
    {
        const auto& ui = decks[static_cast<size_t>(d)];
        if (ui.sideOverviewArea.isEmpty())
            continue;

        const auto sa = ui.sideOverviewArea.toFloat();
        const juce::Colour accent = (d == 0) ? juce::Colour::fromRGB(0, 212, 255) : juce::Colour::fromRGB(255, 107, 74);

        juce::ColourGradient cardGrad(juce::Colour::fromRGB(22, 25, 34), sa.getTopLeft(),
                                      juce::Colour::fromRGB(13, 15, 20), sa.getBottomLeft(), false);
        g.setGradientFill(cardGrad);
        g.fillRoundedRectangle(sa, 8.0f);
        g.setColour(accent.withAlpha(0.24f));
        g.drawRoundedRectangle(sa, 8.0f, 1.1f);

        // Línea superior luminosa del deck
        g.setColour(accent.withAlpha(0.85f));
        g.fillRoundedRectangle(sa.getX() + 10.0f, sa.getY() + 1.5f, sa.getWidth() - 20.0f, 2.2f, 1.1f);

        auto cardInner = sa.reduced(6.0f, 6.0f);
        auto topRow = cardInner.removeFromTop(16.0f);
        g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
        g.setColour(accent);
        g.drawText("DECK " + juce::String(d + 1),
                   topRow.removeFromLeft(44.0f), juce::Justification::centredLeft);

        const auto& deck = audioEngine.getDeck(d);
        const bool spanish = LanguageManager::getInstance().isSpanish();
        if (deck.isLoaded())
        {
            g.setFont(juce::FontOptions("JetBrains Mono", 8.8f, juce::Font::bold));
            g.setColour(UiPalette::textSecondary);
            g.drawText(TimeFormat::formatMmSs(deck.getLengthInSeconds()), topRow, juce::Justification::centredRight);
        }

        auto hintRow = cardInner.removeFromTop(13.0f);
        if (deck.isLoaded())
        {
            if (const auto* sec = deck.getCurrentSection())
            {
                const auto sCol = sectionColour(sec->type);
                const auto pill = hintRow.reduced(2.0f, 0.5f);
                g.setColour(sCol.withAlpha(0.18f));
                g.fillRoundedRectangle(pill, 3.0f);
                g.setColour(sCol.withAlpha(0.85f));
                g.drawRoundedRectangle(pill, 3.0f, 0.8f);
                g.setFont(juce::FontOptions(7.8f, juce::Font::bold));
                g.drawText(sectionName(sec->type, spanish), pill, juce::Justification::centred);
            }
        }
        else
        {
            g.setFont(juce::FontOptions(7.6f, juce::Font::plain));
            g.setColour(UiPalette::textMuted);
            g.drawFittedText(LanguageManager::trUtf8("Arrastra una pista", "Drop a track"),
                             hintRow.toNearestInt(), juce::Justification::centred, 1, 0.80f);
        }

        auto botRow = cardInner.removeFromBottom(20.0f);
        const double pos = deck.isLoaded() ? deck.getPosition() : 0.0;
        const double len = deck.isLoaded() ? deck.getLengthInSeconds() : 0.0;
        const float prog = (len > 0.01) ? juce::jlimit(0.0f, 1.0f, static_cast<float>(pos / len)) : 0.0f;

        auto barArea = botRow.removeFromTop(4.0f).reduced(0.0f, 1.0f);
        g.setColour(juce::Colour::fromRGB(28, 32, 42));
        g.fillRoundedRectangle(barArea, 1.0f);
        if (prog > 0.0f)
        {
            g.setColour(accent.withAlpha(0.88f));
            g.fillRoundedRectangle(barArea.withWidth(barArea.getWidth() * prog), 1.0f);
        }

        botRow.removeFromTop(2.0f);
        g.setFont(juce::FontOptions("Menlo", 9.0f, juce::Font::bold));
        g.setColour(UiPalette::textPrimary);
        g.drawText(deck.isLoaded() ? TimeFormat::formatElapsedMmSs(pos, len) : "00:00",
                   botRow.removeFromLeft(botRow.getWidth() * 0.48f), juce::Justification::centredLeft);
        g.drawText(deck.isLoaded() ? TimeFormat::formatRemainingMmSs(pos, len) : "00:00",
                   botRow, juce::Justification::centredRight);
    }

    const auto cb = chassisBounds.toFloat();

    // Chasis principal negro cepillado Pioneer DDJ-200 con reflejo superior metálico
    juce::ColourGradient chassisGrad(juce::Colour::fromRGB(30, 33, 42), cb.getTopLeft(),
                                     juce::Colour::fromRGB(14, 15, 20), cb.getBottomLeft(), false);
    g.setGradientFill(chassisGrad);
    g.fillRoundedRectangle(cb, 10.0f);

    // Textura aluminio cepillado horizontal sutil
    g.setColour(juce::Colours::white.withAlpha(0.016f));
    for (float y = cb.getY() + 6.0f; y < cb.getBottom() - 6.0f; y += 3.0f)
        g.drawHorizontalLine(static_cast<int>(y), cb.getX() + 8.0f, cb.getRight() - 8.0f);

    // Chasis metálico 3D cepillado en cada deck (#14171E -> #0C0E13 + micro-líneas + bisel)
    for (int d = 0; d < 2; ++d)
    {
        const auto dc = decks[static_cast<size_t>(d)].deckChassisArea.toFloat();
        if (dc.isEmpty())
            continue;
        const juce::Colour accent = (d == 0) ? juce::Colour::fromRGB(0, 212, 255) : juce::Colour::fromRGB(255, 107, 74);

        g.setColour(juce::Colours::black.withAlpha(0.50f));
        g.fillRoundedRectangle(dc.translated(0.0f, 1.8f), 6.0f);

        juce::ColourGradient deckMetal(juce::Colour::fromRGB(20, 23, 30), dc.getTopLeft(),
                                       juce::Colour::fromRGB(12, 14, 19), dc.getBottomLeft(), false);
        g.setGradientFill(deckMetal);
        g.fillRoundedRectangle(dc, 6.0f);

        {
            juce::Graphics::ScopedSaveState clipState(g);
            juce::Path deckPath;
            deckPath.addRoundedRectangle(dc, 6.0f);
            g.reduceClipRegion(deckPath);
            g.setColour(juce::Colours::white.withAlpha(0.028f));
            for (float y = dc.getY() + 3.0f; y < dc.getBottom() - 2.0f; y += 2.0f)
                g.drawHorizontalLine(static_cast<int>(y), dc.getX(), dc.getRight());
        }

        g.setColour(accent.withAlpha(0.22f));
        g.drawRoundedRectangle(dc, 6.0f, 1.0f);
        g.setColour(juce::Colours::white.withAlpha(0.08f));
        g.drawLine(dc.getX() + 6.0f, dc.getY() + 0.8f, dc.getRight() - 6.0f, dc.getY() + 0.8f, 1.0f);
    }

    // Borde metálico exterior
    g.setColour(juce::Colour::fromRGB(72, 80, 98));
    g.drawRoundedRectangle(cb, 10.0f, 1.4f);

    // Tornillos decorativos en las 4 esquinas del chasis
    g.setColour(juce::Colour::fromRGB(52, 56, 68));
    for (const auto pt : { juce::Point<float>(cb.getX() + 10.0f, cb.getY() + 10.0f),
                           juce::Point<float>(cb.getRight() - 10.0f, cb.getY() + 10.0f),
                           juce::Point<float>(cb.getX() + 10.0f, cb.getBottom() - 10.0f),
                           juce::Point<float>(cb.getRight() - 10.0f, cb.getBottom() - 10.0f) })
    {
        g.fillEllipse(pt.x - 2.5f, pt.y - 2.5f, 5.0f, 5.0f);
    }

    // Sección mixer central rebajada
    const auto mb = mixerBounds.toFloat();
    g.setColour(juce::Colour::fromRGB(17, 19, 24));
    g.fillRoundedRectangle(mb, 6.0f);
    g.setColour(juce::Colour::fromRGB(45, 50, 62));
    g.drawRoundedRectangle(mb, 6.0f, 1.0f);

    // Serigrafías Pioneer DJ / DDJ-200
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.setColour(juce::Colour::fromRGB(235, 240, 248));
    g.drawText("Pioneer DJ", juce::Rectangle<float>(mb.getX() + 8.0f, mb.getY() + 4.0f, 92.0f, 16.0f),
               juce::Justification::centredLeft);

    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    g.setColour(juce::Colour::fromRGB(175, 184, 200));
    g.drawText("DDJ-200", juce::Rectangle<float>(mb.getRight() - 78.0f, mb.getY() + 4.0f, 70.0f, 16.0f),
               juce::Justification::centredRight);

    // Indicadores superiores del mixer: Bluetooth + MIDI LED
    if (!btBadgeBounds.isEmpty())
    {
        const auto bt = btBadgeBounds.toFloat();
        g.setColour(juce::Colour::fromRGB(56, 189, 248).withAlpha(0.85f));
        // Icono Bluetooth vectorial simple
        const float bx = bt.getCentreX();
        const float by = bt.getCentreY();
        const float bh = juce::jmin(bt.getHeight(), 12.0f) * 0.45f;
        juce::Path btPath;
        btPath.startNewSubPath(bx - bh * 0.5f, by - bh * 0.45f);
        btPath.lineTo(bx + bh * 0.55f, by + bh * 0.45f);
        btPath.lineTo(bx, by + bh);
        btPath.lineTo(bx, by - bh);
        btPath.lineTo(bx + bh * 0.55f, by - bh * 0.45f);
        btPath.lineTo(bx - bh * 0.5f, by + bh * 0.45f);
        g.strokePath(btPath, juce::PathStrokeType(1.3f));
    }

    if (!midiLedBounds.isEmpty())
    {
        const auto ml = midiLedBounds.toFloat();
        const bool connected = midiManager.isAnyDeviceConnected();
        const juce::uint32 sinceAct = juce::Time::getMillisecondCounter() - midiManager.getLastActivityMs();
        const bool flashing = connected && (midiManager.getLastActivityMs() > 0 && sinceAct < 160);
        const juce::Colour ledCol = flashing ? juce::Colour::fromRGB(74, 222, 128)
                                             : (connected ? juce::Colour::fromRGB(34, 197, 94)
                                                          : juce::Colour::fromRGB(70, 76, 90));

        const float dotR = 3.5f;
        const float dotX = ml.getX() + 6.0f;
        const float dotY = ml.getCentreY();
        if (connected)
        {
            g.setColour(ledCol.withAlpha(flashing ? 0.45f : 0.2f));
            g.fillEllipse(dotX - dotR * 2.0f, dotY - dotR * 2.0f, dotR * 4.0f, dotR * 4.0f);
        }
        g.setColour(ledCol);
        g.fillEllipse(dotX - dotR, dotY - dotR, dotR * 2.0f, dotR * 2.0f);

        g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
        g.setColour(connected ? juce::Colours::white : juce::Colour::fromRGB(130, 138, 152));
        g.drawText("MIDI", juce::Rectangle<float>(dotX + 6.0f, ml.getY(), ml.getWidth() - 14.0f, ml.getHeight()),
                   juce::Justification::centredLeft);
    }

    // Etiquetas serigrafiadas de sección EQ sobre cada canal y HEADPHONES CUE
    {
        g.setFont(juce::FontOptions(7.8f, juce::Font::bold));
        g.setColour(UiPalette::textSecondary);
        const float eqLabelY = static_cast<float>(eqKnobs[0][0]->getY()) - 10.0f;
        for (int ch = 0; ch < 2; ++ch)
        {
            if (eqSepBadges[static_cast<size_t>(ch)].isVisible())
                continue;
            const auto& k = *eqKnobs[ch][0];
            g.setColour(eqStemMode[static_cast<size_t>(ch)] ? UiPalette::accentBright : UiPalette::textSecondary);
            g.drawText(eqStemMode[static_cast<size_t>(ch)] ? "STEM" : "EQ",
                       juce::Rectangle<float>(static_cast<float>(k.getX()), eqLabelY,
                                              static_cast<float>(juce::jmax(16, k.getWidth() - 15)), 10.0f),
                       juce::Justification::centred);
        }

        if (!aiMixMode)
        {
            const float cueHdrY = static_cast<float>(cueMasterBtn.getY()) - 14.0f;
            g.setColour(UiPalette::textSecondary);
            g.drawText("CUE", juce::Rectangle<float>(static_cast<float>(cueMasterBtn.getX()), cueHdrY,
                                                     static_cast<float>(cueMasterBtn.getWidth()), 11.0f),
                       juce::Justification::centred);
        }
    }

    for (int d = 0; d < 2; ++d)
    {
        const auto& ui = decks[static_cast<size_t>(d)];
        if (!ui.padModeHeaderArea.isEmpty())
        {
            g.setFont(juce::FontOptions(8.0f, juce::Font::bold));
            g.setColour(UiPalette::textSecondary);
            g.drawText("PAD MODE", ui.padModeHeaderArea.toFloat(), juce::Justification::centredLeft);
        }
        if (!ui.tempoScaleArea.isEmpty())
        {
            auto tArea = ui.tempoScaleArea.toFloat();
            g.setFont(juce::FontOptions(7.8f, juce::Font::bold));
            g.setColour(UiPalette::textSecondary);
            g.drawText("TEMPO", tArea.removeFromTop(10.0f), juce::Justification::centred);

            const float pct = audioEngine.getDeck(d).getPitchPercent();
            const juce::String pctTxt = (pct >= 0.05f ? "+" : "") + juce::String(pct, 1) + "%";
            g.setFont(juce::FontOptions("JetBrains Mono", 11.5f, juce::Font::bold));
            g.setColour(std::abs(pct) >= 0.05f ? UiPalette::textPrimary : UiPalette::textSecondary);
            g.drawText(pctTxt, tArea, juce::Justification::centred);
        }
    }
}

void Ddj200ConsoleComponent::paintOverChildren(juce::Graphics& g)
{
    if (dragHoverDeck == 0 || dragHoverDeck == 1)
    {
        const auto half = (dragHoverDeck == 0)
            ? getLocalBounds().removeFromLeft(getWidth() / 2).toFloat().reduced(4.0f)
            : getLocalBounds().removeFromRight(getWidth() / 2).toFloat().reduced(4.0f);
        g.setColour(UiPalette::accentBright.withAlpha(0.14f));
        g.fillRoundedRectangle(half, 8.0f);
        g.setColour(UiPalette::accentBright);
        g.drawRoundedRectangle(half, 8.0f, 2.2f);
        g.setFont(juce::FontOptions(15.0f, juce::Font::bold));
        g.drawText(LanguageManager::trUtf8("Cargar en Deck ", "Load to Deck ") + juce::String(dragHoverDeck + 1),
                   half, juce::Justification::centred);
    }
}

void Ddj200ConsoleComponent::resized()
{
    auto area = getLocalBounds().reduced(6, 3);

    // 1. Cabeceras compactas superiores (Deck 1 izq | Deck 2 der)
    const int hdrH = juce::jlimit(28, 34, UiScale::ipx(30));
    auto hdrRow = area.removeFromTop(hdrH);
    const int halfW = (hdrRow.getWidth() - 8) / 2;
    decks[0].headerArea = hdrRow.removeFromLeft(halfW);
    hdrRow.removeFromLeft(8);
    decks[1].headerArea = hdrRow;

    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        auto h = ui.headerArea.reduced(8, 2);
        ui.rangeBtn.setBounds(h.removeFromRight(juce::jlimit(44, 58, UiScale::ipx(48))).reduced(1, 2));
        h.removeFromRight(3);
        ui.gridBtn.setBounds(h.removeFromRight(juce::jlimit(40, 52, UiScale::ipx(42))).reduced(1, 2));
        h.removeFromRight(3);
        ui.keyLockBtn.setBounds(h.removeFromRight(juce::jlimit(36, 48, UiScale::ipx(38))).reduced(1, 2));
        h.removeFromRight(5);
        ui.timeLabel.setBounds(h.removeFromRight(juce::jlimit(56, 78, UiScale::ipx(64))));
        h.removeFromRight(5);
        ui.keyBadge.setBounds(h.removeFromRight(juce::jlimit(36, 48, UiScale::ipx(38))).reduced(0, 2));
        h.removeFromRight(5);
        ui.bpmLabel.setBounds(h.removeFromRight(juce::jlimit(76, 108, UiScale::ipx(86))));
        h.removeFromRight(6);

        auto topText = h.removeFromTop(h.getHeight() * 58 / 100);
        ui.titleLabel.setBounds(topText);
        ui.artistLabel.setBounds(h);
    }

    area.removeFromTop(2);

    // 2. Franja de ondas duales compactas (~160-170 px total arriba con TopBar y cabecera)
    const int waveH = juce::jlimit(58, 92, area.getHeight() * 19 / 100);
    dualWaveform.setBounds(area.removeFromTop(waveH));
    area.removeFromTop(3);

    // 3. Chasis hardware Pioneer DDJ-200 (+ ondas completas verticales borde a borde, sin franjas muertas)
    const int availW = area.getWidth();
    if (availW >= 1260)
    {
        const int sideW = juce::jlimit(76, 98, availW * 5 / 100);
        const int targetChassisW = availW - sideW * 2 - 12;
        auto chassisRow = area;
        decks[0].sideOverviewArea = chassisRow.removeFromLeft(sideW);
        chassisRow.removeFromLeft(6);
        chassisBounds = chassisRow.removeFromLeft(targetChassisW);
        chassisRow.removeFromLeft(6);
        decks[1].sideOverviewArea = chassisRow;
    }
    else
    {
        decks[0].sideOverviewArea = {};
        decks[1].sideOverviewArea = {};
        chassisBounds = area;
    }

    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        if (!ui.sideOverview)
            continue;
        if (ui.sideOverviewArea.isEmpty())
        {
            ui.sideOverview->setVisible(false);
        }
        else
        {
            ui.sideOverview->setVisible(true);
            auto wfBox = ui.sideOverviewArea.reduced(6, 6);
            wfBox.removeFromTop(31);
            wfBox.removeFromBottom(23);
            ui.sideOverview->setBounds(wfBox);
        }
    }

    auto inner = chassisBounds.reduced(8, 6);

    const int mixerW = juce::jlimit(300, 424, inner.getWidth() * 32 / 100);
    const int deckW = (inner.getWidth() - mixerW - 12) / 2;

    decks[0].deckChassisArea = inner.removeFromLeft(deckW);
    inner.removeFromLeft(6);
    mixerBounds = inner.removeFromLeft(mixerW);
    inner.removeFromLeft(6);
    decks[1].deckChassisArea = inner;

    // Layout de cada Deck (unidad física agrupada y grilla CUE 1..8 acotada 2.2:1..2.5:1)
    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        auto dArea = ui.deckChassisArea.reduced(6, 4);

        // Grilla inferior compacta con relación ~2.2:1..2.5:1 (nunca estirada a 3.6:1)
        const int maxPadSecH = juce::jlimit(76, 104, dArea.getHeight() * 31 / 100);
        auto padBlockFull = dArea.removeFromBottom(maxPadSecH);
        const int rowsAvailH = juce::jmax(34, padBlockFull.getHeight() - 33);
        const int padRowH = juce::jlimit(18, 36, (rowsAvailH - 4) / 2);
        const int colW = juce::jlimit(56, 86, static_cast<int>(std::round(static_cast<float>(padRowH) * 2.38f)));
        const int padGap = 5;
        const int padGridW = juce::jmin(padBlockFull.getWidth(), colW * 4 + padGap * 3);

        auto padBlock = padBlockFull.withSizeKeepingCentre(padGridW, padBlockFull.getHeight());
        ui.padArea = padBlock;

        ui.padModeHeaderArea = padBlock.removeFromTop(11);
        auto modeBar = padBlock.removeFromTop(17);
        const int tabW = (modeBar.getWidth() - 9) / 4;
        for (int m = 0; m < 4; ++m)
        {
            ui.modeTabs[static_cast<size_t>(m)].setBounds(modeBar.removeFromLeft(tabW));
            if (m < 3) modeBar.removeFromLeft(3);
        }
        padBlock.removeFromTop(3);

        const int actualRowH = (padBlock.getHeight() - 4) / 2;
        const int actualColW = (padBlock.getWidth() - padGap * 3) / 4;
        for (int r = 0; r < 2; ++r)
        {
            auto rowArea = padBlock.removeFromTop(actualRowH);
            for (int c = 0; c < 4; ++c)
            {
                const int idx = r * 4 + c;
                ui.pads[static_cast<size_t>(idx)]->setBounds(rowArea.removeFromLeft(actualColW));
                if (c < 3) rowArea.removeFromLeft(padGap);
            }
            if (r == 0) padBlock.removeFromTop(4);
        }

        dArea.removeFromBottom(4);

        const int leftColW = 74;
        const int rightColW = 62;
        const int colGap = (dArea.getWidth() >= 380) ? 14 : 8;
        const int availJogW = juce::jmax(100, dArea.getWidth() - leftColW - rightColW - colGap * 2);
        const int platterSize = juce::jlimit(110, 340, juce::jmin(dArea.getHeight(), availJogW));
        const int unitW = juce::jmin(dArea.getWidth(), leftColW + colGap + platterSize + colGap + rightColW);

        // Unidad superior agrupada y centrada alrededor del disco
        auto topUnit = dArea.withSizeKeepingCentre(unitW, dArea.getHeight());
        auto leftCol = topUnit.removeFromLeft(leftColW);
        topUnit.removeFromLeft(colGap);
        auto rightCol = topUnit.removeFromRight(rightColW);
        topUnit.removeFromRight(colGap);

        ui.jog->setBounds(topUnit.withSizeKeepingCentre(platterSize, platterSize));

        // Columna izquierda continua y pegada al bisel sin hueco entre SYNC y CUE
        const int syncH = juce::jlimit(25, 29, leftCol.getHeight() / 6);
        const int playSize = juce::jlimit(36, 52, leftCol.getHeight() * 26 / 100);
        const int cueSize = juce::jlimit(32, 46, leftCol.getHeight() * 23 / 100);
        const int stackH = juce::jmin(leftCol.getHeight(), 18 + 4 + syncH + 6 + cueSize + 4 + playSize);
        auto lc = leftCol.withSizeKeepingCentre(leftColW, stackH);
        ui.shiftBtn->setBounds(lc.removeFromTop(18).reduced(4, 0));
        lc.removeFromTop(4);
        ui.beatSyncBtn->setBounds(lc.removeFromTop(syncH));
        lc.removeFromTop(6);
        ui.cueBtn->setBounds(lc.removeFromTop(cueSize));
        lc.removeFromTop(4);
        ui.playBtn->setBounds(lc.removeFromTop(playSize));

        // Columna derecha pegada al disco: TEMPO + readout 0.0% a la altura del fader
        const int faderBlockH = juce::jmin(rightCol.getHeight(), juce::jmax(130, platterSize * 86 / 100));
        auto rc = rightCol.withSizeKeepingCentre(rightColW, faderBlockH);
        ui.tempoScaleArea = rc.removeFromTop(26);
        rc.removeFromTop(2);
        ui.tempoFader->setBounds(rc.reduced(2, 2));
    }

    // Layout del Mixer Central (fiel a Pioneer DDJ-200: EQ/CFX arriba,
    // CUE/Faders a izq/der y MASTER/TRANSITION FX/AI LOOP en la columna central)
    {
        auto m = mixerBounds.reduced(6, 4);

        // Fila superior logos + CURVA MIX + Bluetooth + MIDI LED + SPLIT MONO
        auto topStatus = m.removeFromTop(18);
        topStatus.removeFromLeft(72); // espacio para "Pioneer DJ"
        topStatus.removeFromRight(54); // espacio para "DDJ-200"
        splitMonoBtn.setBounds(topStatus.removeFromRight(42).reduced(0, 1));
        topStatus.removeFromRight(3);
        midiLedBounds = topStatus.removeFromRight(40);
        btBadgeBounds = topStatus.removeFromRight(16);
        topStatus.removeFromRight(4);
        aiMixModeBtn.setBounds(topStatus.removeFromRight(72).reduced(0, 1));

        m.removeFromTop(8);

        // Crossfader abajo
        const int xfH = juce::jlimit(24, 34, m.getHeight() * 10 / 100);
        crossfader->setBounds(m.removeFromBottom(xfH).reduced(12, 0));
        m.removeFromBottom(4);

        m.removeFromTop(6); // espacio limpio para etiquetas "EQ" sobre cada columna

        // Distribución de 5 columnas sobre todo el alto del mixer:
        // [Fader 1 + VU 1] | [EQ1 + CFX1] | [MASTER/PHONES + CUE MASTER + FX AUTO + Pills] | [EQ2 + CFX2] | [Fader 2 + VU 2]
        const int faderColW = juce::jlimit(52, 74, m.getWidth() * 17 / 100);
        auto leftMixer = m.removeFromLeft(faderColW);
        auto rightMixer = m.removeFromRight(faderColW);
        auto midArea = m.reduced(3, 0);

        // Columnas exteriores: CUE 1/2 arriba + Sliders de volumen ocupando todo el alto libre hasta el crossfader
        const int cueH = juce::jlimit(16, 21, midArea.getHeight() * 9 / 100);
        cueDeckBtns[0].setBounds(leftMixer.removeFromTop(cueH).reduced(3, 0));
        cueDeckBtns[1].setBounds(rightMixer.removeFromTop(cueH).reduced(3, 0));
        leftMixer.removeFromTop(4);
        rightMixer.removeFromTop(4);

        channelMeters[0].setBounds(leftMixer.removeFromRight(10).reduced(0, 4));
        leftMixer.removeFromRight(2);
        channelFaders[0]->setBounds(leftMixer.reduced(1, 0));

        channelMeters[1].setBounds(rightMixer.removeFromLeft(10).reduced(0, 4));
        rightMixer.removeFromLeft(2);
        channelFaders[1]->setBounds(rightMixer.reduced(1, 0));

        // Subcolumnas interiores: EQ Canal 1 | Centro | EQ Canal 2
        const int eqColW = juce::jlimit(50, 62, midArea.getWidth() * 23 / 100);
        auto eq1 = midArea.removeFromLeft(eqColW);
        auto eq2 = midArea.removeFromRight(eqColW);
        auto centerMixer = midArea.reduced(3, 0);

        const int knobH = juce::jlimit(28, 48, eq1.getHeight() / 4);
        for (int band = 0; band < 3; ++band)
        {
            eqKnobs[0][static_cast<size_t>(band)]->setBounds(eq1.removeFromTop(knobH));
            eqKnobs[1][static_cast<size_t>(band)]->setBounds(eq2.removeFromTop(knobH));
        }
        cfxKnobs[0]->setBounds(eq1.removeFromTop(knobH));
        cfxKnobs[1]->setBounds(eq2.removeFromTop(knobH));

        for (int ch = 0; ch < 2; ++ch)
        {
            const auto topEqB = eqKnobs[ch][0]->getBounds();
            eqModeBtns[static_cast<size_t>(ch)].setBounds(topEqB.getRight() - 15, topEqB.getY() - 9, 15, 14);
            eqSepBadges[static_cast<size_t>(ch)].setBounds(topEqB.getX(), topEqB.getY() - 10,
                                                           juce::jmax(22, topEqB.getWidth() - 17), 11);
            const auto cfxB = cfxKnobs[ch]->getBounds();
            cfxModeBtns[static_cast<size_t>(ch)].setBounds(cfxB.getRight() - 15, cfxB.getY() - 1, 15, 14);
            eqModeBtns[static_cast<size_t>(ch)].toFront(false);
            cfxModeBtns[static_cast<size_t>(ch)].toFront(false);
            eqSepBadges[static_cast<size_t>(ch)].toFront(false);
        }

        // Columna central superior: MASTER y PHONES más grandes que los EQ, con aire entre MAX y MIN
        const int masterPhonesH = juce::jmin(knobH + 18, juce::jlimit(50, 74, centerMixer.getHeight() * 30 / 100));
        auto mpRow = centerMixer.removeFromTop(masterPhonesH);
        const int mpGap = juce::jlimit(10, 18, mpRow.getWidth() / 10);
        const int mpW = (mpRow.getWidth() - mpGap) / 2;
        if (masterVolKnob)
            masterVolKnob->setBounds(mpRow.removeFromLeft(mpW));
        mpRow.removeFromLeft(mpGap);
        if (phonesVolKnob)
            phonesVolKnob->setBounds(mpRow);

        centerMixer.removeFromTop(16); // espacio limpio para etiqueta "CUE" encima de MASTER

        // Debajo en columna central: modo CURVA MIX compacto (alto exacto al contenido, sin hueco negro)
        if (aiMixMode)
        {
            const int panelH = juce::jmin(centerMixer.getHeight(), 184);
            aiMixPanel.setBounds(centerMixer.removeFromTop(panelH).reduced(1, 0));
        }
        else
        {
            auto masterRow = centerMixer.removeFromTop(cueH);
            const int masterW = juce::jmin(68, juce::jmax(38, masterRow.getWidth() - 4));
            cueMasterBtn.setBounds(masterRow.withSizeKeepingCentre(masterW, cueH));
            centerMixer.removeFromTop(4);

            auto bottomPills = centerMixer.removeFromBottom(18);
            const int halfPill = (bottomPills.getWidth() - 4) / 2;
            aiHookBtn.setBounds(bottomPills.removeFromLeft(halfPill));
            bottomPills.removeFromLeft(4);
            transitionFxPresetBtn.setBounds(bottomPills);
            centerMixer.removeFromBottom(2);

            const int fxW = juce::jmin(66, centerMixer.getWidth());
            const int fxH = juce::jmin(52, centerMixer.getHeight());
            transitionFxBtn->setBounds(centerMixer.withSizeKeepingCentre(fxW, fxH));
        }
    }
}

void Ddj200ConsoleComponent::applyUiScale()
{
    const float titleFs = juce::jlimit(13.0f, 17.5f, UiScale::px(14.0f));
    const float artistFs = juce::jlimit(11.0f, 14.5f, UiScale::px(11.5f));
    const float tabFs = juce::jlimit(14.0f, 19.0f, UiScale::px(15.5f));
    const float keyFs = juce::jlimit(10.5f, 14.5f, UiScale::px(11.5f));
    const float btnFs = juce::jlimit(8.5f, 12.0f, UiScale::px(9.2f));

    for (int d = 0; d < 2; ++d)
    {
        auto& ui = decks[static_cast<size_t>(d)];
        ui.titleLabel.setFont(juce::FontOptions(titleFs, juce::Font::bold));
        ui.artistLabel.setFont(juce::FontOptions(artistFs, juce::Font::plain));
        ui.bpmLabel.setFont(juce::FontOptions("JetBrains Mono", tabFs, juce::Font::bold));
        ui.timeLabel.setFont(juce::FontOptions("JetBrains Mono", tabFs, juce::Font::bold));
        ui.keyBadge.setFont(juce::FontOptions("JetBrains Mono", keyFs, juce::Font::bold));
        ui.keyLockBtn.setFontSize(btnFs);
        ui.gridBtn.setFontSize(btnFs);
        ui.rangeBtn.setFontSize(btnFs);
        for (auto& m : ui.modeTabs)
            m.setFontSize(juce::jlimit(8.2f, 11.5f, UiScale::px(9.0f)));
    }
    aiMixModeBtn.setFontSize(juce::jlimit(8.0f, 11.0f, UiScale::px(8.5f)));
    aiHookBtn.setFontSize(juce::jlimit(8.0f, 11.0f, UiScale::px(8.8f)));
    resized();
    repaint();
}

int Ddj200ConsoleComponent::deckAtPoint(juce::Point<int> pt) const
{
    return (pt.x < getWidth() / 2) ? 0 : 1;
}

bool Ddj200ConsoleComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
    {
        if (f.endsWithIgnoreCase(".mp3") || f.endsWithIgnoreCase(".wav")
            || f.endsWithIgnoreCase(".aiff") || f.endsWithIgnoreCase(".flac")
            || f.endsWithIgnoreCase(".ogg") || f.endsWithIgnoreCase(".m4a"))
            return true;
    }
    return false;
}

void Ddj200ConsoleComponent::fileDragEnter(const juce::StringArray&, int x, int y)
{
    dragHoverDeck = deckAtPoint({ x, y });
    repaint();
}

void Ddj200ConsoleComponent::fileDragExit(const juce::StringArray&)
{
    dragHoverDeck = -1;
    repaint();
}

void Ddj200ConsoleComponent::filesDropped(const juce::StringArray& files, int x, int y)
{
    const int d = deckAtPoint({ x, y });
    dragHoverDeck = -1;
    if (!files.isEmpty() && onLoadAudioFile)
        onLoadAudioFile(d, juce::File(files[0]));
    repaint();
}

bool Ddj200ConsoleComponent::isInterestedInDragSource(const SourceDetails& dragSourceDetails)
{
    return dragSourceDetails.description.toString().isNotEmpty();
}

void Ddj200ConsoleComponent::itemDragEnter(const SourceDetails& dragSourceDetails)
{
    dragHoverDeck = deckAtPoint(dragSourceDetails.localPosition);
    repaint();
}

void Ddj200ConsoleComponent::itemDragExit(const SourceDetails&)
{
    dragHoverDeck = -1;
    repaint();
}

void Ddj200ConsoleComponent::itemDropped(const SourceDetails& dragSourceDetails)
{
    const int d = deckAtPoint(dragSourceDetails.localPosition);
    dragHoverDeck = -1;
    const juce::String desc = dragSourceDetails.description.toString();

    if (desc.startsWith("yt:"))
    {
        auto parts = juce::StringArray::fromTokens(desc.substring(3), "\t", "");
        YouTubeSearchResult res;
        res.id = parts.size() > 0 ? parts[0] : "";
        res.title = parts.size() > 1 && parts[1].isNotEmpty() ? parts[1] : ("YouTube (" + res.id + ")");
        res.artist = parts.size() > 2 && parts[2].isNotEmpty() ? parts[2] : "YouTube";
        res.thumbnailUrl = parts.size() > 3 ? parts[3] : "";
        res.durationSeconds = parts.size() > 4 ? parts[4].getIntValue() : 180;
        res.durationText = parts.size() > 5 ? parts[5] : "3:00";

        if (onLoadYouTubeVideo)
            onLoadYouTubeVideo(d, res);
    }
    else
    {
        const juce::File file(desc.upToFirstOccurrenceOf("\n", false, false).trim());
        if (file.existsAsFile() && onLoadAudioFile)
            onLoadAudioFile(d, file);
    }
    repaint();
}
