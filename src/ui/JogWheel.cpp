#include "JogWheel.h"
#include "BpmFormat.h"
#include "CoverArtGenerator.h"
#include "../services/PerfMonitor.h"
#include <algorithm>
#include <cmath>

JogWheel::JogWheel(DeckPlayer& player, juce::Colour accentColour)
    : deck(player), accent(accentColour)
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    startTimerHz(60);
}

JogWheel::~JogWheel()
{
    stopTimer();
}

void JogWheel::visibilityChanged()
{
    if (isVisible())
    {
        rotationTracker.reset(currentAngleRadians);
        startTimerHz(60);
    }
    else
    {
        stopTimer();
    }
}

void JogWheel::setTrackInfo(const juce::String& title, double bpm, juce::Colour deckColor)
{
    const bool titleChanged = (trackTitle != title);
    const bool bpmChanged = (std::abs(trackBpm - bpm) > 0.01);
    const bool accentChanged = (accent != deckColor);
    if (!titleChanged && !bpmChanged && !accentChanged)
        return;

    trackTitle = title;
    trackBpm = bpm;
    accent = deckColor;
    if (titleChanged)
        coverArtImage = CoverArtGenerator::getCoverForTrack(title, 256);
    ++rotorContentRevision;
    repaint();
}

void JogWheel::setCustomCoverArt(const juce::Image& image)
{
    if (image.isValid())
    {
        coverArtImage = image;
        ++rotorContentRevision;
        repaint();
    }
}

void JogWheel::setAccentColour(juce::Colour c)
{
    if (accent == c)
        return;
    accent = c;
    ++rotorContentRevision;
    repaint();
}

void JogWheel::updateAngle()
{
    if (scratching || bending)
        return;

    // Cuando el timer de 60 Hz está activo durante reproducción, mantiene cadencia uniforme sin ticks extra.
    if (isTimerRunning() && deck.isPlaying())
        return;

    if (rotationTracker.step(deck))
    {
        currentAngleRadians = rotationTracker.getAngleRadians();
        repaint();
    }
}

void JogWheel::timerCallback()
{
    if (!isVisible() || scratching || bending)
        return;

    if (rotationTracker.step(deck))
    {
        currentAngleRadians = rotationTracker.getAngleRadians();
        repaint();
    }
}

float JogWheel::getAngleFromPoint(juce::Point<float> pt) const
{
    auto center = getLocalBounds().toFloat().getCentre();
    return std::atan2(pt.y - center.y, pt.x - center.x);
}

void JogWheel::mouseDown(const juce::MouseEvent& e)
{
    auditioning = false;
    bending = false;
    scratching = false;
    smoothRevPerSec = 0.0f;
    if (!deck.isPlaying() && deck.isLoaded())
    {
        // Estilo VirtualDJ: tocar la bandeja en pausa entra en audition
        // para que el movimiento suene; al soltar vuelve a pausa.
        deck.play();
        auditioning = true;
    }
    // La zona se decide al tocar (no cambia a mitad del gesto).
    scratching = deck.isLoaded() && deck.getJogMode() == 0 && !isEdgeZone(e.position);
    if (scratching)
        deck.beginScratch();
    lastMouseAngle = getAngleFromPoint(e.position);
    lastMoveMs = juce::Time::getMillisecondCounter();
}

void JogWheel::mouseDrag(const juce::MouseEvent& e)
{
    float newAngle = getAngleFromPoint(e.position);
    float delta = newAngle - lastMouseAngle;

    // Handle circular wrap-around
    if (delta > juce::MathConstants<float>::pi)
        delta -= juce::MathConstants<float>::twoPi;
    else if (delta < -juce::MathConstants<float>::pi)
        delta += juce::MathConstants<float>::twoPi;

    lastMouseAngle = newAngle;

    juce::uint32 now = juce::Time::getMillisecondCounter();
    double dt = (now - lastMoveMs) / 1000.0;
    lastMoveMs = now;

    if (scratching)
    {
        // Scratch v2: publico velocidad (rev/s con signo, suavizada).
        // El hilo de audio integra la aguja: atrás y quieto incluidos.
        if (dt > 0.0)
        {
            float inst = (float)((delta / juce::MathConstants<float>::twoPi) / dt);
            smoothRevPerSec += (inst - smoothRevPerSec) * 0.35f;
            deck.setScratchVelocity(juce::jlimit(-10.0f, 10.0f, smoothRevPerSec));
        }
        currentAngleRadians = PlatterRotationTracker::wrapTwoPi(currentAngleRadians + delta);
        rotationTracker.setManualAngle(currentAngleRadians);
    }
    else
    {
        // Borde (vinilo) o toda la superficie (CDJ): pitch bend momentáneo.
        if (dt > 0.0)
        {
            float bend = juce::jlimit(-0.08f, 0.08f, (float)(delta / dt) * 0.01f);
            deck.setPitchBend(bend);
            bending = true;
        }
        currentAngleRadians = PlatterRotationTracker::wrapTwoPi(currentAngleRadians + delta);
        rotationTracker.setManualAngle(currentAngleRadians);
    }
    repaint();
}

void JogWheel::mouseUp(const juce::MouseEvent& /*e*/)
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
}

bool JogWheel::isEdgeZone(juce::Point<float> pt) const
{
    auto bounds = getLocalBounds().toFloat();
    float diameter = juce::jmin(226.0f, juce::jmin(bounds.getWidth(), bounds.getHeight()) - 6.0f);
    if (diameter <= 20.0f) return false;
    return pt.getDistanceFrom(bounds.getCentre()) > diameter * 0.5f * 0.8f;
}

void JogWheel::ensureCaches(int width, int height, float scale)
{
    const bool sizeChanged = (width != cachedW || height != cachedH || std::abs(scale - cachedScale) > 0.01f);
    const bool rotorDirty = sizeChanged || (cachedRotorRevision != rotorContentRevision) || !vinylRotorCache.isValid();
    if (!sizeChanged && !rotorDirty && chassisCache.isValid())
        return;

    const int imgW = std::max(1, juce::roundToInt(static_cast<float>(width) * scale));
    const int imgH = std::max(1, juce::roundToInt(static_cast<float>(height) * scale));
    const auto bounds = juce::Rectangle<float>(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
    const float diameter = juce::jmin(226.0f, juce::jmin(bounds.getWidth(), bounds.getHeight()) - 6.0f);
    if (diameter <= 20.0f)
        return;

    const auto center = bounds.getCentre();
    const float radius = diameter * 0.5f;

    if (sizeChanged || !chassisCache.isValid())
    {
        chassisCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
        juce::Graphics cg(chassisCache);
        cg.addTransform(juce::AffineTransform::scale(scale));

        // 1. Turntable Platter Chassis Base (#111215 with border #242730)
        cg.setColour(juce::Colour::fromRGB(17, 18, 21));
        cg.fillEllipse(center.x - radius, center.y - radius, diameter, diameter);

        cg.setColour(juce::Colour::fromRGB(36, 39, 48));
        cg.drawEllipse(center.x - radius, center.y - radius, diameter, diameter, 2.0f);

        // Outer Strobe Dots Rim (dashed border #383d4c)
        const float strobeR = radius - 3.0f;
        constexpr int numTicks = 44;
        cg.setColour(juce::Colour::fromRGB(56, 61, 76).withAlpha(0.7f));
        for (int i = 0; i < numTicks; ++i)
        {
            const float a = static_cast<float>(i) * (juce::MathConstants<float>::twoPi / static_cast<float>(numTicks));
            const float x1 = center.x + std::cos(a) * (strobeR - 1.0f);
            const float y1 = center.y + std::sin(a) * (strobeR - 1.0f);
            const float x2 = center.x + std::cos(a) * (strobeR - 3.5f);
            const float y2 = center.y + std::sin(a) * (strobeR - 3.5f);
            cg.drawLine(x1, y1, x2, y2, 1.2f);
        }
    }

    if (rotorDirty)
    {
        vinylRotorCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
        juce::Graphics vg(vinylRotorCache);
        vg.addTransform(juce::AffineTransform::scale(scale));

        const float vinylRadius = radius - 6.0f;
        const float vinylDia = vinylRadius * 2.0f;
        const float labelRadius = vinylRadius * 0.38f;
        const float labelDia = labelRadius * 2.0f;

        // Vinyl grooves background (.vinyl-grooves radial gradient)
        juce::ColourGradient vinylGrad(juce::Colour::fromRGB(27, 28, 32), center.x, center.y,
                                       juce::Colour::fromRGB(22, 23, 27), center.x, center.y - vinylRadius, true);
        vinylGrad.addColour(0.18, juce::Colour::fromRGB(15, 16, 19));
        vinylGrad.addColour(0.25, juce::Colour::fromRGB(35, 38, 44));
        vinylGrad.addColour(0.38, juce::Colour::fromRGB(19, 20, 23));
        vinylGrad.addColour(0.50, juce::Colour::fromRGB(37, 40, 48));
        vinylGrad.addColour(0.65, juce::Colour::fromRGB(18, 19, 22));
        vinylGrad.addColour(0.75, juce::Colour::fromRGB(31, 33, 39));
        vinylGrad.addColour(0.88, juce::Colour::fromRGB(14, 15, 18));
        vg.setGradientFill(vinylGrad);
        vg.fillEllipse(center.x - vinylRadius, center.y - vinylRadius, vinylDia, vinylDia);

        // Concentric microgroove rings
        vg.setColour(juce::Colour::fromRGB(45, 48, 58).withAlpha(0.35f));
        for (int r = 1; r <= 6; ++r)
        {
            const float stepR = labelRadius + (vinylRadius - labelRadius) * (static_cast<float>(r) / 7.0f);
            vg.drawEllipse(center.x - stepR, center.y - stepR, stepR * 2.0f, stepR * 2.0f, 0.7f);
        }

        // Realistic Vinyl Sheen Overlay (conic butterfly reflections)
        juce::Path sheen;
        sheen.addPieSegment(center.x - vinylRadius, center.y - vinylRadius, vinylDia, vinylDia,
                            0.78f, 1.40f, 0.38f);
        sheen.addPieSegment(center.x - vinylRadius, center.y - vinylRadius, vinylDia, vinylDia,
                            3.92f, 4.54f, 0.38f);
        vg.setColour(juce::Colours::white.withAlpha(0.065f));
        vg.fillPath(sheen);

        juce::Path sheen2;
        sheen2.addPieSegment(center.x - vinylRadius, center.y - vinylRadius, vinylDia, vinylDia,
                             2.35f, 2.85f, 0.38f);
        sheen2.addPieSegment(center.x - vinylRadius, center.y - vinylRadius, vinylDia, vinylDia,
                             5.50f, 6.00f, 0.38f);
        vg.setColour(juce::Colours::white.withAlpha(0.045f));
        vg.fillPath(sheen2);

        // Scratch Position White Cue Tape Line (Matte hardware stripe pointing at 12 o'clock)
        const float tapeTop = center.y - vinylRadius + 1.0f;
        const float tapeBottom = center.y - labelRadius;
        constexpr float tapeWidth = 3.5f;
        vg.setColour(juce::Colours::white.withAlpha(0.92f));
        vg.fillRoundedRectangle(center.x - tapeWidth * 0.5f, tapeTop, tapeWidth, tapeBottom - tapeTop, 3.0f);

        // 3. Center Label (Record Sticker)
        juce::Path labelCircle;
        labelCircle.addEllipse(center.x - labelRadius, center.y - labelRadius, labelDia, labelDia);

        {
            juce::Graphics::ScopedSaveState labelState(vg);
            vg.reduceClipRegion(labelCircle);

            if (coverArtImage.isValid())
            {
                vg.drawImage(coverArtImage,
                             juce::Rectangle<float>(center.x - labelRadius, center.y - labelRadius, labelDia, labelDia),
                             juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination);
                vg.setColour(juce::Colours::black.withAlpha(0.35f));
                vg.fillRect(center.x - labelRadius, center.y - labelRadius, labelDia, labelDia);
            }
            else
            {
                juce::ColourGradient stickerBg(juce::Colour::fromRGB(27, 30, 39), center.x, center.y - labelRadius,
                                               juce::Colour::fromRGB(13, 14, 18), center.x, center.y + labelRadius, false);
                vg.setGradientFill(stickerBg);
                vg.fillAll();
            }

            vg.setColour(accent);
            vg.fillRoundedRectangle(center.x - 12.0f, center.y - 2.5f, 24.0f, 2.0f, 3.0f);

            vg.setColour(juce::Colours::white.withAlpha(0.85f));
            vg.setFont(juce::FontOptions(7.5f));
            juce::String bpmText = formatBpm(trackBpm);
            if (trackBpm > 0.0)
                bpmText += " BPM";
            vg.drawText(bpmText,
                        juce::Rectangle<float>(center.x - labelRadius, center.y + 1.5f, labelDia, 11.0f),
                        juce::Justification::centred, false);
        }

        // Center Label Border
        vg.setColour(juce::Colour::fromRGB(51, 56, 70));
        vg.drawEllipse(center.x - labelRadius, center.y - labelRadius, labelDia, labelDia, 2.0f);

        // 4. Center Spindle Hole
        constexpr float spindleRadius = 7.0f;
        vg.setColour(juce::Colour::fromRGB(10, 11, 13));
        vg.fillEllipse(center.x - spindleRadius, center.y - spindleRadius, spindleRadius * 2.0f, spindleRadius * 2.0f);
        vg.setColour(juce::Colour::fromRGB(75, 82, 99));
        vg.drawEllipse(center.x - spindleRadius, center.y - spindleRadius, spindleRadius * 2.0f, spindleRadius * 2.0f, 1.5f);

        vg.setColour(juce::Colour::fromRGB(190, 195, 205));
        vg.fillEllipse(center.x - 1.5f, center.y - 1.5f, 3.0f, 3.0f);
    }

    cachedW = width;
    cachedH = height;
    cachedScale = scale;
    cachedRotorRevision = rotorContentRevision;
}

void JogWheel::paint(juce::Graphics& g)
{
    PERF_SCOPE(PerfMetricId::JogWheelPaint);
    const int width = getWidth();
    const int height = getHeight();
    const float diameter = juce::jmin(226.0f, static_cast<float>(juce::jmin(width, height)) - 6.0f);
    if (diameter <= 20.0f)
        return;

    const float scale = juce::jlimit(1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    ensureCaches(width, height, scale);

    if (chassisCache.isValid())
    {
        g.setOpacity(1.0f);
        g.drawImage(chassisCache,
                    0, 0, width, height,
                    0, 0, chassisCache.getWidth(), chassisCache.getHeight());
    }

    if (vinylRotorCache.isValid())
    {
        const auto center = getLocalBounds().toFloat().getCentre();
        g.setOpacity(1.0f);
        g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
        g.drawImageTransformed(vinylRotorCache,
                               juce::AffineTransform::scale(1.0f / scale)
                                   .rotated(currentAngleRadians, center.x, center.y));
    }
}
