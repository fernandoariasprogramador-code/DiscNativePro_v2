#include "VerticalWaveform.h"
#include "../audio/AudioEngine.h"
#include "../services/WaveformTheme.h"
#include "../services/LanguageManager.h"
#include "../services/PerfMonitor.h"
#include <cmath>
#include "UiPalette.h"

VerticalWaveform::VerticalWaveform(DeckPlayer& p1, DeckPlayer& p2)
    : deck1(p1), deck2(p2)
{
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    addAndMakeVisible(beatKeeper);
    beatKeeper.updateFromDecks(deck1, deck2);
    // P72: arrancar siempre. visibilityChanged() con isShowing() podía dejar
    // el timer detenido si la ventana aún no era visible al construir el
    // componente (wave congelado aunque la pista sonara).
    startTimerHz(AudioEngine::getWaveformFpsSetting());
}

void VerticalWaveform::resized()
{
    constexpr int keeperW = 70;
    constexpr int keeperH = 20;
    beatKeeper.setVisible(getWidth() >= 110 && getHeight() >= 48);
    beatKeeper.setBounds((getWidth() - keeperW) / 2, 3, keeperW, keeperH);
}

void VerticalWaveform::visibilityChanged()
{
    // P72: usar isVisible() (estado propio) en vez de isShowing() (depende de
    // toda la jerarquía/peer). En modo ONDA el mixer nos oculta y paramos; al
    // volver a 2 decks, arrancamos otra vez.
    if (isVisible())
    {
        lastPos1 = -1.0;
        lastPos2 = -1.0;
        beatKeeper.updateFromDecks(deck1, deck2);
        startTimerHz(AudioEngine::getWaveformFpsSetting());
        repaint();
    }
    else
    {
        stopTimer();
    }
}

void VerticalWaveform::applyRefreshRate(int fps)
{
    if (isVisible())
        startTimerHz(fps >= 45 ? 60 : 30);
}

VerticalWaveform::~VerticalWaveform()
{
    stopTimer();
}

void VerticalWaveform::timerCallback()
{
    beatKeeper.updateFromDecks(deck1, deck2);

    const double p1 = deck1.getPosition();
    const double p2 = deck2.getPosition();
    const float pitch1 = deck1.getPitchPercent();
    const float pitch2 = deck2.getPitchPercent();
    const double bpm1 = deck1.getOriginalBpm();
    const double bpm2 = deck2.getOriginalBpm();
    // Tambien repinta con el transporte parado: un seek/pitch en pausa mueve la
    // aguja o reescala el grid sin que ningun deck este sonando.
    // P40: tambien repinta si cambia el loop de un deck (activarlo en pausa
    // tiene que mostrar la region al instante, no al siguiente beat).
    const juce::uint64 themeRev = WaveformTheme::getRevision();
    if (deck1.isPlaying() || deck2.isPlaying()
        || std::abs(p1 - lastPos1) > 1e-4
        || std::abs(p2 - lastPos2) > 1e-4
        || std::abs(pitch1 - lastPitch1) > 1e-4f
        || std::abs(pitch2 - lastPitch2) > 1e-4f
        || std::abs(bpm1 - lastBpm1) > 1e-3
        || std::abs(bpm2 - lastBpm2) > 1e-3
        || lastLoop1.differsFrom(deck1)
        || lastLoop2.differsFrom(deck2)
        || lastSections1 != deck1.getSectionRevision() || lastSections2 != deck2.getSectionRevision()
        || lastPeaks1 != deck1.getPeaksLow().size() || lastPeaks2 != deck2.getPeaksLow().size()
        || lastVocal1 != deck1.getVocalActivity().size() || lastVocal2 != deck2.getVocalActivity().size()
        || lastThemeRev != themeRev)
    {
        lastPos1 = p1;
        lastPos2 = p2;
        lastPitch1 = pitch1;
        lastPitch2 = pitch2;
        lastBpm1 = bpm1;
        lastBpm2 = bpm2;
        lastSections1 = deck1.getSectionRevision();
        lastSections2 = deck2.getSectionRevision();
        lastPeaks1 = deck1.getPeaksLow().size();
        lastPeaks2 = deck2.getPeaksLow().size();
        lastVocal1 = deck1.getVocalActivity().size();
        lastVocal2 = deck2.getVocalActivity().size();
        lastThemeRev = themeRev;
        lastLoop1 = { deck1.isLooping(), deck1.getLoopStart(), deck1.getLoopLength() };
        lastLoop2 = { deck2.isLooping(), deck2.getLoopStart(), deck2.getLoopLength() };
        repaint();
    }
}

DeckPlayer& VerticalWaveform::deckForX(float x) const
{
    return x < (float)getWidth() * 0.5f ? deck1 : deck2;
}

void VerticalWaveform::applyDragPosition(const juce::MouseEvent& e)
{
    auto& d = (dragDeck == 0) ? deck1 : deck2;
    const double dur = d.getLengthInSeconds();
    if (dur <= 0.0)
        return;

    const double rate = juce::jlimit(0.2, 2.0, 1.0 + static_cast<double>(d.getPitchPercent()) / 100.0);
    const double effPps = static_cast<double>(pixelsPerSecond) / rate;
    const double delta = (double)(dragAnchorY - e.position.y) / effPps;
    d.setPosition(juce::jlimit(0.0, dur, dragAnchorPos + delta));
    repaint();
}

void VerticalWaveform::mouseDown(const juce::MouseEvent& e)
{
    auto& d = deckForX(e.position.x);
    if (!d.isLoaded() || d.getLengthInSeconds() <= 0.0)
    {
        dragDeck = -1;
        return;
    }

    dragDeck = (&d == &deck1) ? 0 : 1;
    // P51: el clic suelto NO reubica la aguja (igual que en las ondas ONDA).
    // El ancla es la posición actual; solo mouseDrag desplaza la onda.
    dragAnchorPos = d.getPosition();
    dragAnchorY = e.position.y;
}

void VerticalWaveform::mouseDrag(const juce::MouseEvent& e)
{
    if (dragDeck < 0)
        return;
    applyDragPosition(e);
}

void VerticalWaveform::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    // Zoom continuo alrededor de la aguja (centro). Solo en memoria.
    const float factor = std::pow(2.0f, wheel.deltaY * 2.0f);
    const float nuevo = juce::jlimit(20.0f, 300.0f, pixelsPerSecond * factor);
    if (std::abs(nuevo - pixelsPerSecond) < 0.01f)
        return;
    pixelsPerSecond = nuevo;
    repaint();
}

void VerticalWaveform::renderDeckHalf(juce::Graphics& g,
                                      DeckPlayer& player,
                                      float startX,
                                      float deckWidth,
                                      float centerY,
                                      float totalHeight,
                                      bool isLeft)
{
    float deckCenterX = std::floor(startX + deckWidth * 0.5f);

    if (!player.isLoaded() || player.getLengthInSeconds() <= 0.0)
    {
        // Subtle vertical centerline guide when no track is loaded
        g.setColour(juce::Colour::fromRGB(20, 22, 31));
        g.drawVerticalLine(static_cast<int>(deckCenterX), 0.0f, totalHeight);
        return;
    }

    const auto& low = player.getPeaksLow();
    const auto& mid = player.getPeaksMid();
    const auto& high = player.getPeaksHigh();
    const auto& total = player.getPeaksTotal();
    if (low.empty()) return;

    size_t numPeaks = low.size();
    double totalDur = player.getLengthInSeconds();
    double currentTime = player.getPosition();
    double bpm = player.getOriginalBpm();
    if (bpm <= 20.0) bpm = player.getBpm();
    if (bpm <= 20.0) bpm = 124.0;
    double beatInterval = 60.0 / bpm;

    const double rate = juce::jlimit(0.2, 2.0, 1.0 + static_cast<double>(player.getPitchPercent()) / 100.0);
    const double effPps = static_cast<double>(pixelsPerSecond) / rate;

    // Zoom de la vista (rueda del raton). Ventana por defecto ~7-8 s escalada a tiempo real.
    float maxHalfAmp = deckWidth * 0.44f;
    float rowStep = 2.0f;

    // Time window visible on screen (scrolling downwards into centerY)
    double pastTimeSpan = (totalHeight - centerY + 10.0f) / effPps;
    double futureTimeSpan = (centerY + 10.0f) / effPps;

    double minVisibleTime = std::max(0.0, currentTime - pastTimeSpan);
    double maxVisibleTime = std::min(totalDur, currentTime + futureTimeSpan);

    for (const auto& section : player.getSections())
    {
        const float top = juce::jmax(0.0f, centerY - static_cast<float>((section.endSec - currentTime) * effPps));
        const float bottom = juce::jmin(totalHeight, centerY - static_cast<float>((section.startSec - currentTime) * effPps));
        if (bottom <= top) continue;
        const bool active = currentTime >= section.startSec && currentTime < section.endSec;
        const auto colour = sectionColour(section.type);
        g.setColour(colour.withAlpha(active ? 0.14f : 0.08f));
        g.fillRect(startX, top, deckWidth, bottom - top);
        g.setColour(colour.withAlpha(active ? 0.8f : 0.35f));
        g.drawRect(startX, top, deckWidth, bottom - top, 1.0f);
    }

    // Renderizado nítido de barritas de 1 px alineadas a píxel exacto + max-pooling
    const int deckIndex = isLeft ? 0 : 1;
    const bool rgbBlended = WaveformTheme::isRgbBlended(deckIndex);
    const bool hasTotal = (total.size() == numPeaks);
    const int totalHInt = std::max(0, static_cast<int>(std::floor(totalHeight)));
    const double invDurPeaks = static_cast<double>(numPeaks) / totalDur;

    juce::RectangleList<float> lowRects, midRects, highRects;
    if (!rgbBlended)
    {
        lowRects.ensureStorageAllocated(totalHInt);
        midRects.ensureStorageAllocated(totalHInt);
        highRects.ensureStorageAllocated(totalHInt / 2);
    }

    for (int py = 0; py < totalHInt; ++py)
    {
        const double t0 = currentTime + (centerY - static_cast<float>(py + 1)) / effPps;
        const double t1 = currentTime + (centerY - static_cast<float>(py)) / effPps;
        if (t1 < 0.0 || t0 > totalDur)
            continue;

        const double c0 = std::max(0.0, t0);
        const double c1 = std::min(totalDur, t1);
        const size_t i0 = std::min(numPeaks - 1, static_cast<size_t>(std::floor(c0 * invDurPeaks)));
        const size_t i1 = std::min(numPeaks - 1, static_cast<size_t>(std::floor(c1 * invDurPeaks)));

        float lowV = 0.0f, midV = 0.0f, highV = 0.0f, totalV = 0.0f;
        for (size_t i = i0; i <= i1; ++i)
        {
            if (low[i] > lowV) lowV = low[i];
            if (i < mid.size() && mid[i] > midV) midV = mid[i];
            if (i < high.size() && high[i] > highV) highV = high[i];
            if (hasTotal && total[i] > totalV) totalV = total[i];
        }
        if (!hasTotal)
            totalV = std::max({ lowV, midV, highV });

        if (totalV < 0.008f)
            continue;

        const float fy = static_cast<float>(py);
        const float envAmp = totalV * maxHalfAmp * 0.96f;
        if (envAmp < 0.5f)
            continue;

        const float coreAmp = std::min(envAmp, std::max(midV * 0.72f, totalV * 0.46f) * maxHalfAmp);

        if (rgbBlended)
        {
            const juce::Colour col = WaveformTheme::computeBlendedRgbColour(lowV, midV, highV);
            g.setColour(col.withAlpha(0.94f));
            g.fillRect(deckCenterX - envAmp, fy, envAmp * 2.0f, 1.0f);
            if (coreAmp >= 1.0f)
            {
                g.setColour(col.brighter(0.35f).withAlpha(0.96f));
                g.fillRect(deckCenterX - coreAmp, fy, coreAmp * 2.0f, 1.0f);
            }
        }
        else
        {
            lowRects.addWithoutMerging({ deckCenterX - envAmp, fy, envAmp * 2.0f, 1.0f });
            if (coreAmp >= 0.5f)
                midRects.addWithoutMerging({ deckCenterX - coreAmp, fy, coreAmp * 2.0f, 1.0f });
            if (lowV >= 0.50f || highV >= 0.50f)
            {
                const float crestAmp = std::min(envAmp, std::max(lowV, highV) * maxHalfAmp * 0.56f);
                if (crestAmp >= 0.5f)
                    highRects.addWithoutMerging({ deckCenterX - crestAmp, fy, crestAmp * 2.0f, 1.0f });
            }
        }
    }

    if (!rgbBlended)
    {
        if (!lowRects.isEmpty())
        {
            g.setColour(WaveformTheme::low(deckIndex));
            g.fillRectList(lowRects);
        }
        if (!midRects.isEmpty())
        {
            g.setColour(WaveformTheme::mid(deckIndex));
            g.fillRectList(midRects);
        }
        if (!highRects.isEmpty())
        {
            g.setColour(WaveformTheme::high(deckIndex));
            g.fillRectList(highRects);
        }
    }

    // Region de loop (P40): mismo criterio de color que el overview
    // (OverviewWaveform.cpp:120-130), proyectado al eje temporal vertical
    // (el tiempo crece hacia arriba). Loop activo = relleno + bordes claros;
    // loop definido pero inactivo = solo bordes tenues.
    const double loopLength = player.getLoopLength();
    if (loopLength > 0.0)
    {
        const double loopStart = player.getLoopStart();
        const double loopEnd = loopStart + loopLength;

        const float yStart = centerY - (float) ((loopStart - currentTime) * effPps);
        const float yEnd   = centerY - (float) ((loopEnd   - currentTime) * effPps);

        // Recorte a la ventana visible (el loop puede quedar fuera).
        const float top    = juce::jmax(0.0f, juce::jmin(yStart, yEnd));
        const float bottom = juce::jmin(totalHeight, juce::jmax(yStart, yEnd));

        if (bottom > top)
        {
            const bool active = player.isLooping();
            g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(active ? 0.35f : 0.10f));
            g.fillRect(startX, top, deckWidth, bottom - top);
            g.setColour(UiPalette::accent.withAlpha(active ? 1.0f : 0.40f));
            g.drawHorizontalLine((int) top,    startX, startX + deckWidth);
            g.drawHorizontalLine((int) bottom, startX, startX + deckWidth);
        }
    }

    // Región ya reproducida (debajo de la aguja): sombreado como el overview
    g.setColour(juce::Colours::black.withAlpha(0.25f));
    g.fillRect(startX, centerY, deckWidth, totalHeight - centerY);

    // F3: actividad vocal. Linea fina en el borde exterior de la bandeja, solo
    // donde hay voz; tramos contiguos para no generar un fillRect por fila.
    const auto& vocal = player.getVocalActivity();
    if (vocal.size() >= 2)
    {
        const int numVocal = (int)vocal.size();
        const float lineX = isLeft ? startX + 2.0f : startX + deckWidth - 4.0f;
        g.setColour(UiPalette::accent.withAlpha(0.85f));
        float runTop = -1.0f;
        for (float y = 0.0f; y < totalHeight; y += rowStep)
        {
            const double sliceTime = currentTime + (centerY - y) / effPps;
            float v = 0.0f;
            if (sliceTime >= 0.0 && sliceTime <= totalDur)
            {
                const double fIdx = (sliceTime / totalDur) * (double)numVocal;
                size_t i0 = (size_t)fIdx;
                if (i0 >= (size_t)numVocal) i0 = (size_t)numVocal - 1;
                const size_t i1 = (i0 + 1 < (size_t)numVocal) ? i0 + 1 : i0;
                const float fr = (float)(fIdx - (double)i0);
                v = vocal[i0] + fr * (vocal[i1] - vocal[i0]);
            }
            if (v > 0.25f)
            {
                if (runTop < 0.0f)
                    runTop = y;
            }
            else if (runTop >= 0.0f)
            {
                g.fillRect(lineX, runTop, 2.0f, y - runTop);
                runTop = -1.0f;
            }
        }
        if (runTop >= 0.0f)
            g.fillRect(lineX, runTop, 2.0f, totalHeight - runTop);
    }

    // Beatgrid lines and downbeat measure numbers (P16: respetan el offset del
    // primer beat; antes se dibujaban desde t=0 y el grid editado no se veía).
    const double firstBeatOffset = player.getFirstBeatOffset();
    int firstBeat = static_cast<int>(std::floor((minVisibleTime - firstBeatOffset) / beatInterval));
    int lastBeat = static_cast<int>(std::ceil((maxVisibleTime - firstBeatOffset) / beatInterval));

    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));

    for (int b = firstBeat; b <= lastBeat; ++b)
    {
        double beatTime = firstBeatOffset + (double)b * beatInterval;
        float y = centerY - static_cast<float>((beatTime - currentTime) * effPps);

        if (y >= 0.0f && y <= totalHeight)
        {
            bool isBar = (((b % 4) + 4) % 4) == 0;
            int measureNum = (b >= 0 ? b : b - 3) / 4 + 1;

            if (isBar)
            {
                g.setColour(juce::Colours::white.withAlpha(0.45f));
                g.drawHorizontalLine(static_cast<int>(y), startX + (isLeft ? 8.0f : 0.0f), startX + deckWidth - (isLeft ? 0.0f : 8.0f));

                // Measure number text along the center line
                g.setColour(juce::Colours::white.withAlpha(0.85f));
                float textX = isLeft ? (startX + deckWidth - 14.0f) : (startX + 4.0f);
                g.drawText(juce::String(measureNum),
                           static_cast<int>(textX), static_cast<int>(y - 12.0f), 16, 12,
                           isLeft ? juce::Justification::centredRight : juce::Justification::centredLeft, false);
            }
            else
            {
                g.setColour(juce::Colours::white.withAlpha(0.12f));
                g.drawHorizontalLine(static_cast<int>(y), startX + (isLeft ? 16.0f : 0.0f), startX + deckWidth - (isLeft ? 0.0f : 16.0f));
            }
        }
    }

    for (const auto& section : player.getSections())
    {
        const float top = juce::jmax(0.0f, centerY - static_cast<float>((section.endSec - currentTime) * effPps));
        const float bottom = juce::jmin(totalHeight, centerY - static_cast<float>((section.startSec - currentTime) * effPps));
        const int labelY = juce::jmax(24, static_cast<int>(top) + 3);
        if (bottom - top < 30.0f || deckWidth < 78.0f || static_cast<float>(labelY + 12) > bottom) continue;
        g.setColour(sectionColour(section.type));
        g.drawText(sectionName(section.type, LanguageManager::getInstance().isSpanish()),
                   static_cast<int>(startX) + (isLeft ? 5 : 24), labelY, static_cast<int>(deckWidth) - 29, 12,
                   isLeft ? juce::Justification::centredLeft : juce::Justification::centredRight, true);
    }
}

void VerticalWaveform::paint(juce::Graphics& g)
{
    PERF_SCOPE(PerfMetricId::VerticalWaveformPaint);
    auto bounds = getLocalBounds().toFloat();
    float width = bounds.getWidth();
    float height = bounds.getHeight();
    float halfWidth = std::floor(width * 0.5f);
    float centerY = std::floor(height * 0.5f);

    // 1. Deep dark background #090a0e
    g.fillAll(juce::Colour::fromRGB(9, 10, 14));

    // 2. Render Deck 1 (Left Half)
    renderDeckHalf(g, deck1, 0.0f, halfWidth, centerY, height, true);

    // 3. Render Deck 2 (Right Half)
    renderDeckHalf(g, deck2, halfWidth, halfWidth, centerY, height, false);

    // 4. Center Divider line #1a1d26
    g.setColour(juce::Colour::fromRGB(26, 29, 38));
    g.drawVerticalLine(static_cast<int>(halfWidth), 0.0f, height);

    // 5. Horizontal Center Playhead Needle (Glowing Red #ff2a4b)
    g.setColour(juce::Colour::fromRGB(255, 42, 75).withAlpha(0.35f));
    g.drawLine(0.0f, centerY, width, centerY, 4.0f);

    g.setColour(juce::Colour::fromRGB(255, 42, 75));
    g.drawLine(0.0f, centerY, width, centerY, 2.0f);

    // 6. Top Deck Badges (Cyan "1" on left, Cyan "2" on right)
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.setColour(UiPalette::accentBright);
    g.drawText("1", 0, 4, static_cast<int>(halfWidth), 16, juce::Justification::centred, false);
    g.drawText("2", static_cast<int>(halfWidth), 4, static_cast<int>(halfWidth), 16, juce::Justification::centred, false);
}
