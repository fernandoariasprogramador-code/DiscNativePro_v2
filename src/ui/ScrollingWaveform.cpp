#include "ScrollingWaveform.h"
#include "../audio/AudioEngine.h"
#include "../services/WaveformTheme.h"
#include "../services/LanguageManager.h"
#include "../services/PerfMonitor.h"
#include "UiPalette.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
uint64_t mixHash(uint64_t h, uint64_t v) noexcept
{
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

uint32_t floatBits(float f) noexcept
{
    uint32_t u = 0;
    std::memcpy(&u, &f, sizeof(u));
    return u;
}

uint64_t computePeaksSignature(const DeckPlayer& player)
{
    const auto& low = player.getPeaksLow();
    const auto& mid = player.getPeaksMid();
    const auto& high = player.getPeaksHigh();
    if (low.empty())
        return 0;

    uint64_t h = 0x517cc1b727220a95ULL;
    h = mixHash(h, static_cast<uint64_t>(low.size()));
    h = mixHash(h, reinterpret_cast<uintptr_t>(low.data()));
    h = mixHash(h, static_cast<uint64_t>(player.getCurrentFile().getFullPathName().hashCode64()));

    const size_t n = low.size();
    const size_t probes[3] = { 0, n / 2, n - 1 };
    for (size_t idx : probes)
    {
        h = mixHash(h, floatBits(low[idx]));
        if (idx < mid.size())
            h = mixHash(h, floatBits(mid[idx]));
        if (idx < high.size())
            h = mixHash(h, floatBits(high[idx]));
    }
    return h;
}

uint64_t computeThemeSignature(int deckIndex)
{
    uint64_t h = 0x9e3779b97f4a7c15ULL;
    h = mixHash(h, WaveformTheme::low(deckIndex).getARGB());
    h = mixHash(h, WaveformTheme::mid(deckIndex).getARGB());
    h = mixHash(h, WaveformTheme::high(deckIndex).getARGB());
    return h;
}

void resolveMirrorWaveColours(int deckIndex, bool mirrorMode,
                              juce::Colour& outOuter, juce::Colour& outBody, juce::Colour& outKick)
{
    const auto themeLow = WaveformTheme::low(deckIndex);
    const auto themeMid = WaveformTheme::mid(deckIndex);
    const auto themeHigh = WaveformTheme::high(deckIndex);

    // Si el usuario eligió monocromo gris (SilverMono), respetar su escala de grises
    const bool isMono = themeLow.getSaturation() < 0.08f
                     && themeMid.getSaturation() < 0.08f
                     && themeHigh.getSaturation() < 0.08f;
    if (!mirrorMode || isMono)
    {
        outOuter = themeLow;
        outBody  = themeMid;
        outKick  = themeHigh.brighter(0.25f);
        return;
    }

    // Paleta de 3 capas tonales del mismo matiz por deck (azul/cian Deck 1, rojo Deck 2)
    // para alto contraste sobre fondo oscuro #101115 y lectura clara de golpes graves.
    if (deckIndex == 0)
    {
        outOuter = juce::Colour::fromRGB(11, 70, 96);
        outBody  = juce::Colour::fromRGB(16, 151, 206);
        outKick  = juce::Colour::fromRGB(140, 228, 255);
    }
    else
    {
        outOuter = juce::Colour::fromRGB(93, 16, 24);
        outBody  = juce::Colour::fromRGB(214, 40, 57);
        outKick  = juce::Colour::fromRGB(255, 154, 164);
    }
}

void samplePeaksForPixel(const std::vector<float>& low,
                         const std::vector<float>& mid,
                         const std::vector<float>& high,
                         double totalDur,
                         double tStart,
                         double tEnd,
                         float& outLow,
                         float& outMid,
                         float& outHigh) noexcept
{
    const size_t numPeaks = low.size();
    if (numPeaks == 0 || totalDur <= 0.0 || tEnd <= 0.0 || tStart >= totalDur)
    {
        outLow = outMid = outHigh = 0.0f;
        return;
    }

    const double cStart = std::max(0.0, tStart);
    const double cEnd = std::min(totalDur, tEnd);
    const double scale = static_cast<double>(numPeaks) / totalDur;
    const double f0 = juce::jlimit(0.0, static_cast<double>(numPeaks - 1), cStart * scale);
    const double f1 = juce::jlimit(0.0, static_cast<double>(numPeaks - 1), cEnd * scale);

    const size_t i0 = static_cast<size_t>(std::floor(f0));
    const size_t i1 = static_cast<size_t>(std::floor(f1));

    if (i1 > i0)
    {
        float maxL = 0.0f, maxM = 0.0f, maxH = 0.0f;
        const size_t end = std::min(i1, numPeaks - 1);
        for (size_t i = i0; i <= end; ++i)
        {
            if (low[i] > maxL) maxL = low[i];
            if (i < mid.size() && mid[i] > maxM) maxM = mid[i];
            if (i < high.size() && high[i] > maxH) maxH = high[i];
        }
        outLow = maxL;
        outMid = maxM;
        outHigh = maxH;
    }
    else
    {
        const double fMid = 0.5 * (f0 + f1);
        const size_t idx = std::min(static_cast<size_t>(fMid), numPeaks - 1);
        const size_t next = (idx + 1 < numPeaks) ? idx + 1 : idx;
        const float fr = static_cast<float>(fMid - static_cast<double>(idx));

        outLow = low[idx] + fr * (low[next] - low[idx]);
        outMid = (idx < mid.size())
                     ? (mid[idx] + fr * ((next < mid.size() ? mid[next] : mid[idx]) - mid[idx]))
                     : 0.0f;
        outHigh = (idx < high.size())
                      ? (high[idx] + fr * ((next < high.size() ? high[next] : high[idx]) - high[idx]))
                      : 0.0f;
    }
}

void buildSymmetricSilhouette(juce::Path& path,
                              const std::vector<float>& heightsPx,
                              int pad,
                              int visibleWidth,
                              float centerY,
                              float minHeightPx)
{
    path.clear();
    const int total = static_cast<int>(heightsPx.size());
    int i = 0;
    while (i < total)
    {
        while (i < total && heightsPx[static_cast<size_t>(i)] < minHeightPx)
            ++i;
        if (i >= total)
            break;

        const int segStart = i;
        while (i < total && heightsPx[static_cast<size_t>(i)] >= minHeightPx)
            ++i;
        const int segEnd = i - 1;

        const int drawStart = std::max(0, segStart - 1);
        const int drawEnd = std::min(total - 1, segEnd + 1);
        const float x0 = static_cast<float>(drawStart - pad);
        const float xLast = static_cast<float>(drawEnd - pad);
        if (xLast < -2.0f || x0 > static_cast<float>(visibleWidth + 2))
            continue;

        path.startNewSubPath(x0, centerY - heightsPx[static_cast<size_t>(drawStart)]);
        for (int k = drawStart + 1; k <= drawEnd; ++k)
            path.lineTo(static_cast<float>(k - pad), centerY - heightsPx[static_cast<size_t>(k)]);

        for (int k = drawEnd; k >= drawStart; --k)
            path.lineTo(static_cast<float>(k - pad), centerY + heightsPx[static_cast<size_t>(k)]);

        path.closeSubPath();
    }
}

void buildDirectionalSilhouette(juce::Path& path,
                                const std::vector<float>& heightsPx,
                                int pad,
                                int visibleWidth,
                                float baselineY,
                                float dir,
                                float minHeightPx)
{
    path.clear();
    const int total = static_cast<int>(heightsPx.size());
    int i = 0;
    while (i < total)
    {
        while (i < total && heightsPx[static_cast<size_t>(i)] < minHeightPx)
            ++i;
        if (i >= total)
            break;

        const int segStart = i;
        while (i < total && heightsPx[static_cast<size_t>(i)] >= minHeightPx)
            ++i;
        const int segEnd = i - 1;

        const int drawStart = std::max(0, segStart - 1);
        const int drawEnd = std::min(total - 1, segEnd + 1);
        const float x0 = static_cast<float>(drawStart - pad);
        const float xLast = static_cast<float>(drawEnd - pad);
        if (xLast < -2.0f || x0 > static_cast<float>(visibleWidth + 2))
            continue;

        path.startNewSubPath(x0, baselineY);
        for (int k = drawStart; k <= drawEnd; ++k)
            path.lineTo(static_cast<float>(k - pad), baselineY + dir * heightsPx[static_cast<size_t>(k)]);
        path.lineTo(xLast, baselineY);
        path.closeSubPath();
    }
}
} // namespace

void ScrollingWaveform::DeckTileCache::invalidateIfChanged(double dur, size_t peaksCount, uint64_t sig, uint64_t thSig,
                                                          int h, float sc, float pps, bool mirror, bool inv)
{
    if (std::abs(duration - dur) > 1e-6
        || numPeaks != peaksCount
        || dataSig != sig
        || themeSig != thSig
        || laneHeight != h
        || std::abs(scale - sc) > 0.01f
        || std::abs(pixelsPerSecond - pps) > 0.01f
        || mirrorMode != mirror
        || invert != inv)
    {
        tiles.clear();
        duration = dur;
        numPeaks = peaksCount;
        dataSig = sig;
        themeSig = thSig;
        laneHeight = h;
        scale = sc;
        pixelsPerSecond = pps;
        mirrorMode = mirror;
        invert = inv;
    }
}

const ScrollingWaveform::WaveTile* ScrollingWaveform::DeckTileCache::getOrRenderTile(
    int tileIdx,
    const DeckPlayer& player,
    int deckIndex)
{
    if (tileIdx < 0 || laneHeight <= 0 || pixelsPerSecond <= 0.0f || duration <= 0.0)
        return nullptr;

    ++useCounter;
    for (auto& t : tiles)
    {
        if (t.tileIndex == tileIdx && t.image.isValid())
        {
            t.lastUsedTick = useCounter;
            return &t;
        }
    }

    const int imgW = std::max(1, juce::roundToInt(static_cast<float>(kTileWidthPx) * scale));
    const int imgH = std::max(1, juce::roundToInt(static_cast<float>(laneHeight) * scale));

    WaveTile newTile;
    newTile.tileIndex = tileIdx;
    newTile.lastUsedTick = useCounter;
    newTile.image = juce::Image(juce::Image::ARGB, imgW, imgH, true);

    {
        juce::Graphics tg(newTile.image);
        tg.addTransform(juce::AffineTransform::scale(scale));

        const auto& low = player.getPeaksLow();
        const auto& mid = player.getPeaksMid();
        const auto& high = player.getPeaksHigh();
        if (!low.empty())
        {
            const float height = static_cast<float>(laneHeight);
            const float centerY = height * 0.5f;
            const float baselineY = invert ? 0.0f : height;
            const double invPps = 1.0 / static_cast<double>(pixelsPerSecond);
            const double tileStartSec = static_cast<double>(tileIdx * kTileWidthPx) * invPps;
            const float maxExtent = mirrorMode ? (height * 0.45f) : (height * 0.86f);

            constexpr int kPad = 2;
            const int sampleLen = kTileWidthPx + kPad * 2 + 1;
            std::vector<float> rawOuter(static_cast<size_t>(sampleLen), 0.0f);
            std::vector<float> rawBody(static_cast<size_t>(sampleLen), 0.0f);
            std::vector<float> kickPx(static_cast<size_t>(sampleLen), 0.0f);

            for (int idx = 0; idx < sampleLen; ++idx)
            {
                const int px = idx - kPad;
                const double t0 = tileStartSec + static_cast<double>(px) * invPps;
                const double t1 = t0 + invPps;

                float lowV = 0.0f, midV = 0.0f, highV = 0.0f;
                samplePeaksForPixel(low, mid, high, duration, t0, t1, lowV, midV, highV);

                if (lowV >= 0.008f)
                    rawOuter[static_cast<size_t>(idx)] = lowV * maxExtent * 0.96f;

                if (midV >= 0.008f)
                    rawBody[static_cast<size_t>(idx)] = std::min(rawOuter[static_cast<size_t>(idx)], midV * maxExtent * 0.72f);

                // Resalte afilado solo en ataques reales de golpes graves / kicks
                if (highV >= 0.28f)
                {
                    const float normK = (highV - 0.28f) / 0.72f;
                    const float peakCap = std::max(rawOuter[static_cast<size_t>(idx)],
                                                   rawBody[static_cast<size_t>(idx)] * 1.10f);
                    kickPx[static_cast<size_t>(idx)] = std::min(maxExtent,
                                                                peakCap * (0.45f + 0.55f * normK));
                }
            }

            // Suavizado ligero de 5 puntos en silueta exterior y cuerpo para curvas orgánicas continuas
            std::vector<float> outerPx(static_cast<size_t>(sampleLen), 0.0f);
            std::vector<float> bodyPx(static_cast<size_t>(sampleLen), 0.0f);
            for (int idx = 0; idx < sampleLen; ++idx)
            {
                const size_t iM2 = static_cast<size_t>(std::max(0, idx - 2));
                const size_t iM1 = static_cast<size_t>(std::max(0, idx - 1));
                const size_t i0  = static_cast<size_t>(idx);
                const size_t iP1 = static_cast<size_t>(std::min(sampleLen - 1, idx + 1));
                const size_t iP2 = static_cast<size_t>(std::min(sampleLen - 1, idx + 2));
                outerPx[i0] = 0.12f * rawOuter[iM2] + 0.22f * rawOuter[iM1] + 0.32f * rawOuter[i0]
                            + 0.22f * rawOuter[iP1] + 0.12f * rawOuter[iP2];
                bodyPx[i0]  = 0.12f * rawBody[iM2]  + 0.22f * rawBody[iM1]  + 0.32f * rawBody[i0]
                            + 0.22f * rawBody[iP1]  + 0.12f * rawBody[iP2];
            }

            juce::Path outerPath, bodyPath, kickPath;
            if (mirrorMode)
            {
                buildSymmetricSilhouette(outerPath, outerPx, kPad, kTileWidthPx, centerY, 0.4f);
                buildSymmetricSilhouette(bodyPath, bodyPx, kPad, kTileWidthPx, centerY, 0.4f);
                buildSymmetricSilhouette(kickPath, kickPx, kPad, kTileWidthPx, centerY, 0.6f);
            }
            else
            {
                const float dir = invert ? 1.0f : -1.0f;
                buildDirectionalSilhouette(outerPath, outerPx, kPad, kTileWidthPx, baselineY, dir, 0.4f);
                buildDirectionalSilhouette(bodyPath, bodyPx, kPad, kTileWidthPx, baselineY, dir, 0.4f);
                buildDirectionalSilhouette(kickPath, kickPx, kPad, kTileWidthPx, baselineY, dir, 0.6f);
            }

            juce::Colour outerCol, bodyCol, kickCol;
            resolveMirrorWaveColours(deckIndex, mirrorMode, outerCol, bodyCol, kickCol);

            // 1) Silueta exterior oscura
            if (!outerPath.isEmpty())
            {
                tg.setColour(outerCol.withAlpha(0.95f));
                tg.fillPath(outerPath);
            }
            // 2) Cuerpo energético medio
            if (!bodyPath.isEmpty())
            {
                tg.setColour(bodyCol.withAlpha(0.96f));
                tg.fillPath(bodyPath);
            }
            // 3) Resalte brillante de golpes graves / kicks
            if (!kickPath.isEmpty())
            {
                tg.setColour(kickCol.withAlpha(0.98f));
                tg.fillPath(kickPath);
            }
        }
    }

    if (tiles.size() >= kMaxCachedTilesPerDeck)
    {
        auto oldest = std::min_element(tiles.begin(), tiles.end(),
                                       [](const WaveTile& a, const WaveTile& b) {
                                           return a.lastUsedTick < b.lastUsedTick;
                                       });
        if (oldest != tiles.end())
            *oldest = std::move(newTile);
        else
            tiles.push_back(std::move(newTile));
    }
    else
    {
        tiles.push_back(std::move(newTile));
    }

    for (const auto& t : tiles)
    {
        if (t.tileIndex == tileIdx)
            return &t;
    }
    return nullptr;
}

ScrollingWaveform::ScrollingWaveform(DeckPlayer& d1, DeckPlayer& d2)
    : deck1(d1), deck2(d2)
{
    setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    // P72: arrancar siempre (mismo criterio que VerticalWaveform).
    startTimerHz(AudioEngine::getWaveformFpsSetting());
}

ScrollingWaveform::~ScrollingWaveform()
{
    stopTimer();
}

void ScrollingWaveform::visibilityChanged()
{
    // El timer solo corre con la vista visible: en la vista clásica
    // este componente no gasta CPU.
    if (isVisible())
    {
        lastPos1 = -1.0;
        lastPos2 = -1.0;
        smoother1.reset(deck1.getPosition());
        smoother2.reset(deck2.getPosition());
        startTimerHz(AudioEngine::getWaveformFpsSetting());
        repaint();
    }
    else
    {
        stopTimer();
    }
}

void ScrollingWaveform::applyRefreshRate(int fps)
{
    if (isVisible())
        startTimerHz(fps >= 45 ? 60 : 30);
}

void ScrollingWaveform::resized()
{
    if (!zoomInitialised && getWidth() > 0)
    {
        // Ventana por defecto ~8 s de track visible.
        pixelsPerSecond = juce::jlimit(20.0f, 300.0f, (float)getWidth() / 8.0f);
        zoomInitialised = true;
    }
}

void ScrollingWaveform::timerCallback()
{
    prunePendingBadges();
    const double p1 = deck1.getPosition();
    const double p2 = deck2.getPosition();
    // Repinta tambien con el transporte parado: un seek en pausa mueve la
    // aguja sin que ningun deck este sonando (patron VerticalWaveform/P40).
    if (deck1.isPlaying() || deck2.isPlaying()
        || std::abs(p1 - lastPos1) > 1e-4
        || std::abs(p2 - lastPos2) > 1e-4
        || lastLoop1.differsFrom(deck1)
        || lastLoop2.differsFrom(deck2)
        || lastSections1 != deck1.getSectionRevision() || lastSections2 != deck2.getSectionRevision()
        || lastPeaks1 != deck1.getPeaksLow().size() || lastPeaks2 != deck2.getPeaksLow().size()
        || lastVocal1 != deck1.getVocalActivity().size() || lastVocal2 != deck2.getVocalActivity().size())
    {
        lastPos1 = p1;
        lastPos2 = p2;
        lastSections1 = deck1.getSectionRevision();
        lastSections2 = deck2.getSectionRevision();
        lastPeaks1 = deck1.getPeaksLow().size();
        lastPeaks2 = deck2.getPeaksLow().size();
        lastVocal1 = deck1.getVocalActivity().size();
        lastVocal2 = deck2.getVocalActivity().size();
        lastLoop1 = { deck1.isLooping(), deck1.getLoopStart(), deck1.getLoopLength() };
        lastLoop2 = { deck2.isLooping(), deck2.getLoopStart(), deck2.getLoopLength() };
        repaint();
    }
}

DeckPlayer& ScrollingWaveform::deckForY(float y) const
{
    return y < (float)getHeight() * 0.5f ? deck1 : deck2;
}

void ScrollingWaveform::prunePendingBadges()
{
    const size_t before = pendingBadges.size();
    pendingBadges.erase(std::remove_if(pendingBadges.begin(), pendingBadges.end(),
                                       [this](const PendingBadge& b)
                                       {
                                           auto& d = (b.deck == 0) ? deck1 : deck2;
                                           return !d.isLoaded() || d.getPosition() >= b.startSec - 0.05;
                                       }),
                        pendingBadges.end());
    if (pendingBadges.size() != before)
        repaint();
}

void ScrollingWaveform::applyDragPosition(const juce::MouseEvent& e)
{
    auto& d = (dragDeck == 0) ? deck1 : deck2;
    auto& sm = (dragDeck == 0) ? smoother1 : smoother2;
    const double dur = d.getLengthInSeconds();
    if (dur <= 0.0)
        return;

    const double delta = (double)(dragAnchorX - e.position.x) / (double)pixelsPerSecond;
    const double clamped = juce::jlimit(0.0, dur, dragAnchorPos + delta);
    d.setPosition(clamped);
    sm.reset(clamped);
    // F7: el seek manual invalida la cola pre-cargada de ese deck.
    pendingBadges.erase(std::remove_if(pendingBadges.begin(), pendingBadges.end(),
                                       [this](const PendingBadge& b) { return b.deck == dragDeck; }),
                        pendingBadges.end());
    repaint();
}

void ScrollingWaveform::mouseDown(const juce::MouseEvent& e)
{
    auto& d = deckForY(e.position.y);
    if (!d.isLoaded() || d.getLengthInSeconds() <= 0.0)
    {
        dragDeck = -1;
        return;
    }

    // F7: Cmd/Ctrl+clic pre-carga un salto al inicio de la sección bajo el
    // cursor; no mueve la aguja ni inicia arrastre.
    if (e.mods.isCommandDown() || e.mods.isCtrlDown())
    {
        dragDeck = -1;
        if (!d.hasSections())
            return;
        const float centerX = std::floor((float)getWidth() * 0.5f);
        const double tapped = d.getPosition() + (double)(e.position.x - centerX) / (double)pixelsPerSecond;
        const int index = d.sectionIndexAt(tapped);
        if (index < 0)
            return;
        const auto& section = d.getSections()[static_cast<size_t>(index)];
        DeckPlayer::PendingAction action;
        action.type = DeckPlayer::PendingAction::Type::JumpSection;
        action.targetSec = section.startSec;
        action.endSec = section.endSec;
        if (!d.enqueuePendingAction(action))
            return;
        pendingBadges.push_back({ (&d == &deck1) ? 0 : 1, index,
                                  section.startSec, section.endSec, action.order });
        repaint();
        return;
    }

    dragDeck = (&d == &deck1) ? 0 : 1;
    // P50: el clic suelto NO reubica la aguja. El ancla es la posición actual;
    // solo mouseDrag desplaza la onda, de forma relativa al arrastre.
    dragAnchorPos = d.getPosition();
    dragAnchorX = e.position.x;
}

void ScrollingWaveform::mouseDrag(const juce::MouseEvent& e)
{
    if (dragDeck < 0)
        return;
    applyDragPosition(e);
}

void ScrollingWaveform::mouseUp(const juce::MouseEvent& e)
{
    const int which = dragDeck;
    dragDeck = -1;

    // F5: solo un tap (sin arrastre) y con secciones listas. Salta al inicio de
    // la sección bajo el cursor; el resto de taps no mueven la aguja (P50).
    if (which < 0 || !e.mouseWasClicked())
        return;

    auto& d = (which == 0) ? deck1 : deck2;
    auto& sm = (which == 0) ? smoother1 : smoother2;
    if (!d.isLoaded() || !d.hasSections())
        return;

    const float centerX = std::floor((float)getWidth() * 0.5f);
    const double tapped = d.getPosition() + (double)(e.position.x - centerX) / (double)pixelsPerSecond;
    const int index = d.sectionIndexAt(tapped);
    if (index < 0)
        return;

    const double target = d.getSections()[static_cast<size_t>(index)].startSec;
    d.setPosition(target);
    sm.reset(target);
    pendingBadges.erase(std::remove_if(pendingBadges.begin(), pendingBadges.end(),
                                       [which](const PendingBadge& b) { return b.deck == which; }),
                        pendingBadges.end());
    repaint();
}

void ScrollingWaveform::mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& wheel)
{
    // Zoom continuo alrededor de la aguja (centro), compartido por ambas
    // lanes. Solo en memoria, por sesion (igual que VerticalWaveform).
    const float factor = std::pow(2.0f, wheel.deltaY * 2.0f);
    const float nuevo = juce::jlimit(20.0f, 300.0f, pixelsPerSecond * factor);
    if (std::abs(nuevo - pixelsPerSecond) < 0.01f)
        return;
    pixelsPerSecond = nuevo;
    repaint();
}

void ScrollingWaveform::drawDeckWaveform(juce::Graphics& g, DeckPlayer& player,
                                         juce::Rectangle<float> area, int deckIndex, bool invert,
                                         double currentPos)
{
    g.setColour(juce::Colour::fromRGB(16, 17, 21));
    g.fillRect(area);

    const double totalDur = player.getLengthInSeconds();
    if (!player.isLoaded() || totalDur <= 0.0)
        return;

    const auto& low = player.getPeaksLow();
    if (low.empty())
        return;

    const float width = area.getWidth();
    const float height = area.getHeight();
    const float centerX = std::floor(area.getCentreX());
    const float centerY = area.getCentreY();

    double bpm = player.getOriginalBpm();
    if (bpm <= 20.0) bpm = player.getBpm();
    if (bpm <= 20.0) bpm = 124.0;
    const double beatInterval = 60.0 / bpm;
    const double firstBeatOffset = player.getFirstBeatOffset();

    const double minVisibleTime = currentPos - (double)centerX / (double)pixelsPerSecond;
    const double maxVisibleTime = currentPos + (double)(width - centerX) / (double)pixelsPerSecond;
    const int firstBeat = static_cast<int>(std::floor((minVisibleTime - firstBeatOffset) / beatInterval));
    const int lastBeat  = static_cast<int>(std::ceil((maxVisibleTime - firstBeatOffset) / beatInterval));

    for (const auto& section : player.getSections())
    {
        const float left = juce::jmax(area.getX(), centerX + static_cast<float>((section.startSec - currentPos) * pixelsPerSecond));
        const float right = juce::jmin(area.getRight(), centerX + static_cast<float>((section.endSec - currentPos) * pixelsPerSecond));
        if (right <= left) continue;
        const bool active = currentPos >= section.startSec && currentPos < section.endSec;
        const auto colour = sectionColour(section.type);
        if (!centeredMirrorMode)
        {
            g.setColour(colour.withAlpha(active ? 0.11f : 0.05f));
            g.fillRect(left, area.getY(), right - left, height);
        }
        else
        {
            const float stripY = (deckIndex == 0) ? area.getY() : (area.getBottom() - 2.0f);
            g.setColour(colour.withAlpha(active ? 0.70f : 0.30f));
            g.fillRect(left, stripY, right - left, 2.0f);
        }
        g.setColour(colour.withAlpha(active ? 0.50f : 0.20f));
        g.fillRect(left, area.getY(), 1.0f, height);
    }

    // Beatgrid detrás de la onda: más sutil en modo espejo (donde la regla central lleva el peso de los beats)
    const float barAlpha = centeredMirrorMode ? 0.14f : 0.36f;
    const float beatAlpha = centeredMirrorMode ? 0.04f : 0.09f;
    for (int b = firstBeat; b <= lastBeat; ++b)
    {
        const double beatTime = firstBeatOffset + (double)b * beatInterval;
        const float x = centerX + (float)((beatTime - currentPos) * (double)pixelsPerSecond);
        if (x < area.getX() || x > area.getRight())
            continue;

        const bool isBar = (((b % 4) + 4) % 4) == 0;
        g.setColour(juce::Colours::white.withAlpha(isBar ? barAlpha : beatAlpha));
        g.fillRect(x - 0.5f, area.getY(), isBar ? 1.15f : 0.8f, height);
    }

    if (centeredMirrorMode)
    {
        g.setColour(juce::Colours::white.withAlpha(0.06f));
        g.fillRect(area.getX(), centerY - 0.5f, width, 1.0f);
    }

    // 2. Onda continua pre-renderizada por tiles HiDPI (silueta + cuerpo + golpes graves)
    const float scale = juce::jlimit(1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
    const int laneH = juce::jmax(1, juce::roundToInt(height));
    const uint64_t dataSig = computePeaksSignature(player);
    const uint64_t themeSig = computeThemeSignature(deckIndex);

    auto& cache = tileCaches[juce::jlimit(0, 1, deckIndex)];
    cache.invalidateIfChanged(totalDur, low.size(), dataSig, themeSig,
                              laneH, scale, pixelsPerSecond, centeredMirrorMode, invert);

    const double visStartClamped = std::max(0.0, minVisibleTime);
    const double visEndClamped = std::min(totalDur, maxVisibleTime);
    if (visEndClamped > visStartClamped)
    {
        const int firstTile = std::max(0, static_cast<int>(std::floor((visStartClamped * pixelsPerSecond) / static_cast<double>(kTileWidthPx))));
        const int lastTile = std::max(firstTile, static_cast<int>(std::floor((visEndClamped * pixelsPerSecond) / static_cast<double>(kTileWidthPx))));

        juce::Graphics::ScopedSaveState clipScope(g);
        g.reduceClipRegion(area.toNearestInt());
        g.setImageResamplingQuality(juce::Graphics::mediumResamplingQuality);
        // JUCE multiplica drawImageTransformed por el alpha actual de Graphics;
        // restaurar 1.0 para que el tile no herede el 0.06 del eje central ni del beatgrid.
        g.setOpacity(1.0f);

        const double scrollPx = currentPos * static_cast<double>(pixelsPerSecond);
        for (int tIdx = firstTile; tIdx <= lastTile; ++tIdx)
        {
            const auto* tile = cache.getOrRenderTile(tIdx, player, deckIndex);
            if (tile == nullptr || !tile->image.isValid())
                continue;

            const float tileX = centerX + static_cast<float>(static_cast<double>(tIdx * kTileWidthPx) - scrollPx);
            g.drawImageTransformed(tile->image,
                                   juce::AffineTransform::scale(1.0f / scale)
                                       .translated(tileX, area.getY()));
        }
    }

    // 3. Region de loop (P40)
    const double loopLength = player.getLoopLength();
    if (loopLength > 0.0)
    {
        const double loopStart = player.getLoopStart();
        const float xStart = centerX + (float)((loopStart - currentPos) * (double)pixelsPerSecond);
        const float xEnd   = centerX + (float)((loopStart + loopLength - currentPos) * (double)pixelsPerSecond);

        const float left  = juce::jmax(area.getX(), juce::jmin(xStart, xEnd));
        const float right = juce::jmin(area.getRight(), juce::jmax(xStart, xEnd));

        if (right > left)
        {
            const bool active = player.isLooping();
            g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(active ? 0.32f : 0.10f));
            g.fillRect(left, area.getY(), right - left, height);
            g.setColour(UiPalette::accent.withAlpha(active ? 1.0f : 0.40f));
            g.fillRect(left - 0.5f,  area.getY(), 1.2f, height);
            g.fillRect(right - 0.5f, area.getY(), 1.2f, height);
        }
    }

    // 4. Region ya reproducida (oscurecida muy sutilmente para mantener vivos los golpes)
    g.setColour(juce::Colours::black.withAlpha(centeredMirrorMode ? 0.12f : 0.24f));
    g.fillRect(area.getX(), area.getY(), centerX - area.getX(), height);

    // 5. F3: actividad vocal
    const auto& vocal = player.getVocalActivity();
    if (vocal.size() >= 2)
    {
        const int numVocal = (int)vocal.size();
        const float lineY = invert ? area.getBottom() - 28.0f : area.getY() + 18.0f;
        g.setColour(UiPalette::accent.withAlpha(0.85f));
        float runStart = -1.0f;
        constexpr float kVocalStep = 2.0f;
        for (float x = area.getX(); x < area.getRight(); x += kVocalStep)
        {
            const double trackTime = currentPos + (double)(x - centerX) / (double)pixelsPerSecond;
            float v = 0.0f;
            if (trackTime >= 0.0 && trackTime <= totalDur)
            {
                const double fIdx = (trackTime / totalDur) * (double)numVocal;
                size_t i0 = (size_t)fIdx;
                if (i0 >= (size_t)numVocal) i0 = (size_t)numVocal - 1;
                const size_t i1 = (i0 + 1 < (size_t)numVocal) ? i0 + 1 : i0;
                const float fr = (float)(fIdx - (double)i0);
                v = vocal[i0] + fr * (vocal[i1] - vocal[i0]);
            }
            if (v > 0.25f)
            {
                if (runStart < 0.0f)
                    runStart = x;
            }
            else if (runStart >= 0.0f)
            {
                g.fillRect(runStart, lineY, x - runStart, 2.0f);
                runStart = -1.0f;
            }
        }
        if (runStart >= 0.0f)
            g.fillRect(runStart, lineY, area.getRight() - runStart, 2.0f);
    }

    // Regla de sección y compás sin superposiciones
    const float minTextX = area.getX() + 26.0f;
    const bool avoidPhaseHeader = (deckIndex == 0 && deck1.isLoaded() && deck2.isLoaded());
    const float phaseLeft = centerX - 118.0f;
    const float phaseRight = centerX + 80.0f;

    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    for (const auto& section : player.getSections())
    {
        const float left = juce::jmax(minTextX, centerX + static_cast<float>((section.startSec - currentPos) * pixelsPerSecond));
        const float right = juce::jmin(area.getRight(), centerX + static_cast<float>((section.endSec - currentPos) * pixelsPerSecond));
        if (right - left < 78.0f) continue;
        g.setColour(sectionColour(section.type));
        const float y = centeredMirrorMode ? (deckIndex == 0 ? (area.getY() + 2.0f) : (area.getBottom() - 13.0f))
                                           : (invert ? area.getBottom() - 14.0f : area.getY() + 2.0f);
        g.drawText(sectionName(section.type, LanguageManager::getInstance().isSpanish()),
                   static_cast<int>(left) + 4, static_cast<int>(y), static_cast<int>(right - left) - 8, 12,
                   juce::Justification::centredLeft, true);
    }

    g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    g.setColour(juce::Colours::white.withAlpha(0.78f));
    const float textY = centeredMirrorMode ? (deckIndex == 0 ? (area.getY() + 14.0f) : (area.getBottom() - 25.0f))
                                           : (invert ? area.getY() + 2.0f : area.getBottom() - 13.0f);
    for (int b = firstBeat; b <= lastBeat; ++b)
    {
        if ((((b % 4) + 4) % 4) != 0)
            continue;

        const double beatTime = firstBeatOffset + (double)b * beatInterval;
        const float x = centerX + (float)((beatTime - currentPos) * (double)pixelsPerSecond);
        if (x < minTextX || x > area.getRight() - 4.0f)
            continue;
        if (avoidPhaseHeader && deckIndex == 0 && x >= phaseLeft - 36.0f && x <= phaseRight)
            continue;

        const int measureNum = (b >= 0 ? b : b - 3) / 4 + 1;
        g.drawText(juce::String(measureNum) + ".1",
                   juce::roundToInt(x) + 3, static_cast<int>(textY), 34, 12,
                   juce::Justification::centredLeft, false);
    }

    // 7. F7: badges numerados de saltos pre-cargados (Cmd/Ctrl+clic).
    for (const auto& badge : pendingBadges)
    {
        if (badge.deck != deckIndex)
            continue;
        const float x = centerX + (float)((badge.startSec - currentPos) * (double)pixelsPerSecond);
        if (x < area.getX() || x > area.getRight())
            continue;
        const float badgeY = area.getY() + 4.0f;
        g.setColour(UiPalette::accent);
        g.fillEllipse(x - 8.0f, badgeY, 16.0f, 16.0f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
        g.drawText(juce::String(badge.order), (int)(x - 8.0f), (int)badgeY, 16, 16,
                   juce::Justification::centred, false);
    }
}

void ScrollingWaveform::drawCenterBeatStrip(juce::Graphics& g, juce::Rectangle<float> stripArea,
                                            double renderPos1, double renderPos2)
{
    g.setColour(juce::Colour::fromRGB(16, 17, 21));
    g.fillRect(stripArea);

    const float midY = stripArea.getCentreY();
    const float centerX = std::floor(stripArea.getCentreX());

    auto drawDeckTicks = [&](const DeckPlayer& player, int deckIndex, double currentPos, float yTop, float rowH)
    {
        const double totalDur = player.getLengthInSeconds();
        if (!player.isLoaded() || totalDur <= 0.0)
            return;

        double bpm = player.getOriginalBpm();
        if (bpm <= 20.0) bpm = player.getBpm();
        if (bpm <= 20.0) bpm = 124.0;
        const double beatInterval = 60.0 / bpm;
        const double firstBeatOffset = player.getFirstBeatOffset();

        const double minVisibleTime = currentPos - (double)(centerX - stripArea.getX()) / (double)pixelsPerSecond;
        const double maxVisibleTime = currentPos + (double)(stripArea.getRight() - centerX) / (double)pixelsPerSecond;
        const int firstBeat = static_cast<int>(std::floor((minVisibleTime - firstBeatOffset) / beatInterval));
        const int lastBeat = static_cast<int>(std::ceil((maxVisibleTime - firstBeatOffset) / beatInterval));

        juce::Colour outerCol, bodyCol, kickCol;
        resolveMirrorWaveColours(deckIndex, centeredMirrorMode, outerCol, bodyCol, kickCol);
        const juce::Colour downbeatCol = bodyCol;
        const juce::Colour tickCol = juce::Colour::fromRGB(145, 154, 172).withAlpha(0.75f);

        for (int b = firstBeat; b <= lastBeat; ++b)
        {
            const double beatTime = firstBeatOffset + (double)b * beatInterval;
            const float x = centerX + static_cast<float>((beatTime - currentPos) * static_cast<double>(pixelsPerSecond));
            if (x < stripArea.getX() || x > stripArea.getRight())
                continue;

            const bool isBar = (((b % 4) + 4) % 4) == 0;
            if (isBar)
            {
                g.setColour(downbeatCol);
                g.fillRect(x - 1.5f, yTop + 0.5f, 3.2f, rowH - 1.0f);
            }
            else
            {
                g.setColour(tickCol);
                g.fillRect(x - 0.5f, yTop + 1.0f, 1.0f, rowH - 2.0f);
            }
        }
    };

    const float halfStripH = stripArea.getHeight() * 0.5f;
    drawDeckTicks(deck1, 0, renderPos1, stripArea.getY(), halfStripH);
    drawDeckTicks(deck2, 1, renderPos2, midY, halfStripH);
}

void ScrollingWaveform::drawPhaseIndicator(juce::Graphics& g, juce::Rectangle<float> bounds)
{
    if (!deck1.isLoaded() || !deck2.isLoaded()
        || deck1.getLengthInSeconds() <= 0.0 || deck2.getLengthInSeconds() <= 0.0)
        return;

    // Desfase de fase envuelto a [-0.5, 0.5): 0 = beats alineados.
    double diff = deck1.getBeatPhase() - deck2.getBeatPhase();
    diff -= std::floor(diff + 0.5);

    const float meterW = 150.0f;
    const float meterH = 14.0f;
    const float centerX = std::floor(bounds.getCentreX());
    juce::Rectangle<float> meter(centerX - meterW * 0.5f, bounds.getY() + 3.0f, meterW, meterH);

    g.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    g.setColour(juce::Colour::fromRGB(142, 149, 165));
    g.drawText(LanguageManager::trUtf8("FASE", "PHASE"),
               (int)(meter.getX() - 38.0f), (int)meter.getY(), 34, (int)meterH,
               juce::Justification::centredRight, false);

    g.setColour(juce::Colour::fromRGB(22, 24, 32).withAlpha(0.92f));
    g.fillRoundedRectangle(meter, 4.0f);
    g.setColour(juce::Colour::fromRGB(45, 50, 65));
    g.drawRoundedRectangle(meter, 4.0f, 1.0f);

    g.setColour(juce::Colours::white.withAlpha(0.35f));
    g.drawVerticalLine((int)centerX, meter.getY() + 2.0f, meter.getBottom() - 2.0f);

    const float markerX = juce::jlimit(meter.getX() + 4.0f, meter.getRight() - 4.0f,
                                       centerX + (float)diff * (meterW - 12.0f));
    const bool aligned = std::abs(diff) < 0.06;
    g.setColour(aligned ? juce::Colour::fromRGB(74, 222, 128)
                        : juce::Colour::fromRGB(245, 158, 11));
    g.fillRoundedRectangle(markerX - 2.0f, meter.getY() + 2.0f, 4.0f, meterH - 4.0f, 2.0f);
}

void ScrollingWaveform::paint(juce::Graphics& g)
{
    PERF_SCOPE(PerfMetricId::ScrollingWaveformPaint);
    auto bounds = getLocalBounds().toFloat();

    const double renderPos1 = (dragDeck == 0) ? deck1.getPosition() : smoother1.step(deck1);
    const double renderPos2 = (dragDeck == 1) ? deck2.getPosition() : smoother2.step(deck2);

    float dividerY = std::floor(bounds.getHeight() * 0.5f);
    if (centeredMirrorMode && bounds.getHeight() >= 48.0f)
    {
        constexpr float kBeatStripH = 12.0f;
        const float laneH = std::floor((bounds.getHeight() - kBeatStripH) * 0.5f);
        auto topLane = bounds.removeFromTop(laneH);
        auto stripArea = bounds.removeFromTop(kBeatStripH);
        auto botLane = bounds;

        drawDeckWaveform(g, deck1, topLane, 0, true, renderPos1);
        drawCenterBeatStrip(g, stripArea, renderPos1, renderPos2);
        drawDeckWaveform(g, deck2, botLane, 1, false, renderPos2);
        dividerY = topLane.getBottom();
    }
    else
    {
        const float halfH = std::floor(bounds.getHeight() * 0.5f);
        drawDeckWaveform(g, deck1, bounds.removeFromTop(halfH), 0, true, renderPos1);
        drawDeckWaveform(g, deck2, bounds, 1, false, renderPos2);
        dividerY = halfH;

        g.setColour(juce::Colour::fromRGB(36, 40, 52));
        g.drawHorizontalLine(static_cast<int>(dividerY), 0.0f, static_cast<float>(getWidth()));
    }

    // Aguja fija al centro (fina y nítida sobre la onda y los ticks de beat)
    const float centerX = std::floor(static_cast<float>(getWidth()) * 0.5f);
    const float totalH = static_cast<float>(getHeight());
    g.setColour(juce::Colours::white.withAlpha(0.18f));
    g.drawLine(centerX, 0.0f, centerX, totalH, 3.5f);
    g.setColour(juce::Colours::white.withAlpha(0.92f));
    g.drawLine(centerX, 0.0f, centerX, totalH, 1.3f);

    // Badges de deck en el borde izquierdo de cada lane
    juce::Colour o1, b1, k1, o2, b2, k2;
    resolveMirrorWaveColours(0, centeredMirrorMode, o1, b1, k1);
    resolveMirrorWaveColours(1, centeredMirrorMode, o2, b2, k2);
    g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
    g.setColour(b1.brighter(0.20f));
    g.drawText("1", 6, 4, 20, 14, juce::Justification::centredLeft, false);
    g.setColour(b2.brighter(0.20f));
    g.drawText("2", 6, static_cast<int>(dividerY) + (centeredMirrorMode ? 14 : 4), 20, 14, juce::Justification::centredLeft, false);

    drawPhaseIndicator(g, getLocalBounds().toFloat());
}
