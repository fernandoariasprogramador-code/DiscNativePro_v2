#include "OverviewWaveform.h"
#include "../audio/AudioEngine.h"
#include "../audio/TrackStructureAnalyzer.h"
#include "../services/WaveformTheme.h"
#include "../services/PerfMonitor.h"
#include "UiPalette.h"
#include <algorithm>
#include <cmath>

OverviewWaveform::OverviewWaveform(DeckPlayer& player, juce::Colour deckAccent, int deckIndex)
    : deck(player), accent(deckAccent), deckIdx(deckIndex)
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);

    zoomBtn.setFontSize(8.5f);
    zoomBtn.setCornerRadius(3.0f);
    zoomBtn.onClick = [this]() { cycleZoom(); };
    addAndMakeVisible(zoomBtn);

    updateZoomButtonUi();
    LanguageManager::getInstance().addListener(this);
}

OverviewWaveform::~OverviewWaveform()
{
    LanguageManager::getInstance().removeListener(this);
}

void OverviewWaveform::languageChanged()
{
    updateZoomButtonUi();
}

void OverviewWaveform::updateZoomButtonUi()
{
    const bool zoomed = zoomFactor > 1;
    zoomBtn.setText(juce::String(zoomFactor) + "x");
    zoomBtn.setTooltip(LanguageManager::trUtf8(
        "Zoom de onda lateral (1x / 2x / 4x)",
        "Overview waveform zoom (1x / 2x / 4x)"));
    zoomBtn.setCustomColours(
        zoomed ? UiPalette::aiVioletBg
               : UiPalette::bgCard.withAlpha(0.88f),
        zoomed ? UiPalette::aiVioletBright
               : UiPalette::textSecondary,
        UiPalette::textPrimary,
        zoomed ? UiPalette::aiViolet
               : UiPalette::borderSubtle);
}

void OverviewWaveform::setZoomFactor(int factor)
{
    const int next = (factor >= 4) ? 4 : ((factor >= 2) ? 2 : 1);
    if (zoomFactor != next)
    {
        zoomFactor = next;
        updateZoomButtonUi();
        repaint();
    }
}

void OverviewWaveform::cycleZoom()
{
    const int next = (zoomFactor == 1) ? 2 : ((zoomFactor == 2) ? 4 : 1);
    setZoomFactor(next);
}

void OverviewWaveform::resized()
{
    auto b = getLocalBounds();
    if (b.isEmpty())
        return;

    const int btnW = juce::jmin(24, juce::jmax(18, b.getWidth() - 4));
    const int btnH = juce::jmin(13, juce::jmax(11, b.getHeight() - 2));
    zoomBtn.setBounds(b.getRight() - btnW - 2, b.getY() + 2, btnW, btnH);
}

void OverviewWaveform::getVisibleRange(double dur, double curPos, double& outStart, double& outEnd) const
{
    if (dur <= 0.0)
    {
        outStart = 0.0;
        outEnd = 0.0;
        return;
    }
    if (zoomFactor <= 1)
    {
        outStart = 0.0;
        outEnd = dur;
        return;
    }
    const double visDur = dur / static_cast<double>(zoomFactor);
    const double half = visDur * 0.5;
    outStart = juce::jlimit(0.0, std::max(0.0, dur - visDur), curPos - half);
    outEnd = outStart + visDur;
}

float OverviewWaveform::timeToCoord(double sec, double visStart, double visSpan, float pxSpan) const
{
    if (visSpan <= 0.0 || pxSpan <= 0.0f)
        return 0.0f;
    return static_cast<float>((sec - visStart) / visSpan) * pxSpan;
}

double OverviewWaveform::coordToTime(float coord, double visStart, double visSpan, float pxSpan) const
{
    if (visSpan <= 0.0 || pxSpan <= 0.0f)
        return 0.0;
    const float norm = juce::jlimit(0.0f, 1.0f, coord / pxSpan);
    return visStart + static_cast<double>(norm) * visSpan;
}

bool OverviewWaveform::isOverMixOutHandle(juce::Point<float> pos) const
{
    if (!mixOutMarkerVisible)
        return false;
    if (mixOutHandleBounds.expanded(3.0f, 2.0f).contains(pos))
        return true;
    const float coord = verticalMode ? pos.y : pos.x;
    return std::abs(coord - mixOutLineCoord) <= 6.0f;
}

void OverviewWaveform::resetMixOutToAuto()
{
    int minPct = 45, maxPct = 65;
    AudioEngine::getMixWindowPctSetting(minPct, maxPct);
    deck.resetManualMixOutToAuto(minPct, maxPct);
    if (onMixOutEdited)
        onMixOutEdited();
    repaint();
}

void OverviewWaveform::seekToMouse(juce::Point<float> pos)
{
    const float span = verticalMode ? static_cast<float>(getHeight()) : static_cast<float>(getWidth());
    if (span <= 0.0f)
        return;

    const float coord = verticalMode ? pos.y : pos.x;
    if (isVideoProgressActive())
    {
        double visStart = 0.0, visEnd = videoDur;
        getVisibleRange(videoDur, videoPos, visStart, visEnd);
        if (onVideoSeek)
            onVideoSeek(coordToTime(coord, visStart, std::max(0.001, visEnd - visStart), span));
        repaint();
        return;
    }

    const double dur = deck.getLengthInSeconds();
    if (dur > 0.0)
    {
        double visStart = 0.0, visEnd = dur;
        getVisibleRange(dur, deck.getPosition(), visStart, visEnd);
        deck.setPosition(coordToTime(coord, visStart, std::max(0.001, visEnd - visStart), span));
        repaint();
    }
}

void OverviewWaveform::mouseMove(const juce::MouseEvent& e)
{
    if (isOverMixOutHandle(e.position))
    {
        setMouseCursor(verticalMode ? juce::MouseCursor::UpDownResizeCursor
                                    : juce::MouseCursor::LeftRightResizeCursor);
    }
    else
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }
}

void OverviewWaveform::mouseExit(const juce::MouseEvent&)
{
    if (!isDraggingMixOut)
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void OverviewWaveform::mouseDown(const juce::MouseEvent& e)
{
    if (!isVideoProgressActive() && isOverMixOutHandle(e.position))
    {
        if (e.mods.isPopupMenu())
        {
            juce::PopupMenu menu;
            menu.addItem(1, LanguageManager::trUtf8("Restablecer punto MIX automático",
                                                    "Reset auto MIX point"));
            menu.showMenuAsync(juce::PopupMenu::Options(),
                               [safe = juce::Component::SafePointer<OverviewWaveform>(this)](int res) {
                if (safe != nullptr && res == 1)
                    safe->resetMixOutToAuto();
            });
            return;
        }

        if (e.getNumberOfClicks() >= 2)
        {
            resetMixOutToAuto();
            return;
        }

        const double dur = deck.getLengthInSeconds();
        const float span = verticalMode ? static_cast<float>(getHeight()) : static_cast<float>(getWidth());
        double visStart = 0.0, visEnd = dur;
        getVisibleRange(dur, deck.getPosition(), visStart, visEnd);
        isDraggingMixOut = true;
        dragPreviewMixOutSec = coordToTime(verticalMode ? e.position.y : e.position.x,
                                           visStart, std::max(0.001, visEnd - visStart), span);
        dragPreviewMixOutSec = juce::jlimit(std::min(0.5, dur * 0.25), std::max(0.5, dur - 0.5), dragPreviewMixOutSec);
        repaint();
        return;
    }

    seekToMouse(e.position);
}

void OverviewWaveform::mouseDrag(const juce::MouseEvent& e)
{
    if (isDraggingMixOut)
    {
        const double dur = deck.getLengthInSeconds();
        if (dur > 0.5)
        {
            const float span = verticalMode ? static_cast<float>(getHeight()) : static_cast<float>(getWidth());
            double visStart = 0.0, visEnd = dur;
            getVisibleRange(dur, deck.getPosition(), visStart, visEnd);
            dragPreviewMixOutSec = coordToTime(verticalMode ? e.position.y : e.position.x,
                                               visStart, std::max(0.001, visEnd - visStart), span);
            dragPreviewMixOutSec = juce::jlimit(std::min(0.5, dur * 0.25), std::max(0.5, dur - 0.5), dragPreviewMixOutSec);
            repaint();
        }
        return;
    }

    seekToMouse(e.position);
}

void OverviewWaveform::mouseUp(const juce::MouseEvent&)
{
    if (!isDraggingMixOut)
        return;

    isDraggingMixOut = false;
    deck.setManualMixOutSeconds(dragPreviewMixOutSec, true);
    if (onMixOutEdited)
        onMixOutEdited();
    repaint();
}

void OverviewWaveform::updateWaveform()
{
    if (!isVisible())
        return;

    const juce::uint32 nowMs = juce::Time::getMillisecondCounter();
    const int targetFps = juce::jlimit(15, 60, AudioEngine::getWaveformFpsSetting());
    const juce::uint32 minIntervalMs = static_cast<juce::uint32>(std::max(15, (1000 / targetFps) - 2));

    const double pos = deck.getPosition();
    const size_t peaksSz = deck.getPeaksLow().size();
    const juce::uint32 secRev = deck.getSectionRevision();
    const juce::uint32 structRev = deck.getStructureRevision();
    const juce::uint64 themeRev = WaveformTheme::getRevision();
    const bool lpActive = deck.isLooping();
    const double lpStart = deck.getLoopStart();
    const double lpLen = deck.getLoopLength();

    const bool changed = isDraggingMixOut
                      || (std::abs(pos - lastPos) > 1e-3)
                      || (isVideoProgressActive() && std::abs(videoPos - lastVideoPos) > 1e-3)
                      || (peaksSz != lastPeaksCount)
                      || (secRev != lastSectionRev)
                      || (structRev != lastStructureRev)
                      || (themeRev != lastThemeRev)
                      || (lpActive != lastLoopActive)
                      || (lpActive && (std::abs(lpStart - lastLoopStart) > 1e-4 || std::abs(lpLen - lastLoopLen) > 1e-4))
                      || (lastZoomDrawn != zoomFactor);

    if (!changed)
        return;

    // Respetar tope de 30 FPS (o ajuste elegido) cuando la reproducción avanza continuamente
    if (!isDraggingMixOut && peaksSz == lastPeaksCount && structRev == lastStructureRev
        && secRev == lastSectionRev && themeRev == lastThemeRev && (nowMs - lastRepaintMs) < minIntervalMs)
    {
        return;
    }

    lastRepaintMs = nowMs;
    lastPos = pos;
    lastVideoPos = videoPos;
    lastPeaksCount = peaksSz;
    lastSectionRev = secRev;
    lastStructureRev = structRev;
    lastThemeRev = themeRev;
    lastLoopActive = lpActive;
    lastLoopStart = lpStart;
    lastLoopLen = lpLen;
    lastZoomDrawn = zoomFactor;
    repaint();
}

void OverviewWaveform::paint(juce::Graphics& g)
{
    PERF_SCOPE(PerfMetricId::OverviewWaveformPaint);
    g.setOpacity(1.0f);
    auto bounds = getLocalBounds().toFloat();
    const float width = bounds.getWidth();
    const float height = bounds.getHeight();
    const float halfWidth = width * 0.5f;
    const float halfHeight = height * 0.5f;

    mixOutMarkerVisible = false;
    mixOutHandleBounds = {};
    mixOutLineCoord = -100.0f;

    // Background #101115
    g.setColour(UiPalette::bgPanel);
    g.fillRoundedRectangle(bounds, 3.0f);

    g.setColour(UiPalette::borderSubtle);
    g.drawRoundedRectangle(bounds, 3.0f, 1.0f);

    // Subtle center baseline
    g.setColour(UiPalette::borderSubtle.withAlpha(0.55f));
    if (verticalMode)
        g.drawVerticalLine((int) halfWidth, bounds.getY(), bounds.getBottom());
    else
        g.drawHorizontalLine((int) halfHeight, bounds.getX(), bounds.getRight());

    const double dur = deck.getLengthInSeconds();
    if ((!deck.isLoaded() || dur <= 0.0) && !isVideoProgressActive())
        return;

    if (isVideoProgressActive())
    {
        double visStart = 0.0, visEnd = videoDur;
        getVisibleRange(videoDur, videoPos, visStart, visEnd);
        const double visSpan = std::max(0.001, visEnd - visStart);

        if (verticalMode)
        {
            const float playedY = juce::jlimit(0.0f, height, timeToCoord(videoPos, visStart, visSpan, height));
            g.setColour(accent.withAlpha(0.35f));
            g.fillRoundedRectangle(0.0f, 0.0f, width, playedY, 3.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
            g.drawLine(0.0f, playedY, width, playedY, 4.0f);
            g.setColour(juce::Colour::fromRGB(255, 51, 75));
            g.drawLine(0.0f, playedY, width, playedY, 1.5f);
        }
        else
        {
            const float playedX = juce::jlimit(0.0f, width, timeToCoord(videoPos, visStart, visSpan, width));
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
    double visStart = 0.0, visEnd = dur;
    getVisibleRange(dur, position, visStart, visEnd);
    const double visSpan = std::max(0.001, visEnd - visStart);
    const float spanPx = verticalMode ? height : width;

    // Secciones detectadas
    for (const auto& section : deck.getSections())
    {
        if (section.endSec <= visStart || section.startSec >= visEnd)
            continue;
        const bool active = position >= section.startSec && position < section.endSec;
        const float c0 = juce::jlimit(0.0f, spanPx, timeToCoord(section.startSec, visStart, visSpan, spanPx));
        const float c1 = juce::jlimit(0.0f, spanPx, timeToCoord(section.endSec, visStart, visSpan, spanPx));
        if (c1 <= c0)
            continue;

        if (verticalMode)
        {
            g.setColour(sectionColour(section.type).withAlpha(active ? 0.22f : 0.12f));
            g.fillRect(1.0f, c0, width - 2.0f, c1 - c0);
            g.setColour(sectionColour(section.type).withAlpha(0.75f));
            g.fillRect(1.0f, c0, 2.5f, c1 - c0);
        }
        else
        {
            g.setColour(sectionColour(section.type).withAlpha(active ? 0.22f : 0.12f));
            g.fillRect(c0, 1.0f, c1 - c0, height - 2.0f);
            g.setColour(sectionColour(section.type).withAlpha(0.7f));
            g.fillRect(c0, 1.0f, c1 - c0, 2.0f);
        }
    }

    // Picos de audio en RAM pre-renderizados en caché HiDPI con max-pooling y fillRectList
    const auto& low = deck.getPeaksLow();
    const auto& mid = deck.getPeaksMid();
    const auto& high = deck.getPeaksHigh();
    const auto& total = deck.getPeaksTotal();
    if (!low.empty() && spanPx >= 1.0f)
    {
        const float scale = juce::jlimit(1.0f, 4.0f, g.getInternalContext().getPhysicalPixelScaleFactor());
        const int wInt = getWidth();
        const int hInt = getHeight();
        const size_t numPeaks = low.size();
        const bool hasTotal = (total.size() == numPeaks);
        const bool rgbBlended = WaveformTheme::isRgbBlended(deckIdx);

        uint64_t pSig = static_cast<uint64_t>(numPeaks);
        pSig = (pSig * 1315423911ULL) ^ reinterpret_cast<uintptr_t>(low.data());
        pSig ^= deck.getCurrentFileHash();

        uint64_t thSig = WaveformTheme::low(deckIdx).getARGB();
        thSig = (thSig * 16777619ULL) ^ WaveformTheme::mid(deckIdx).getARGB();
        thSig = (thSig * 16777619ULL) ^ WaveformTheme::high(deckIdx).getARGB();
        thSig = (thSig * 16777619ULL) ^ (rgbBlended ? 1ULL : 0ULL);

        const double secPerPx = visSpan / static_cast<double>(spanPx);
        const bool visMoved = (std::abs(visStart - cachedVisStart) > secPerPx * 0.35)
                           || (std::abs(visEnd - cachedVisEnd) > secPerPx * 0.35);

        const bool cacheDirty = !waveCache.isValid()
                             || wInt != cachedW
                             || hInt != cachedH
                             || std::abs(scale - cachedScale) > 0.01f
                             || verticalMode != cachedVertical
                             || std::abs(dur - cachedDur) > 1e-6
                             || pSig != cachedPeaksSig
                             || thSig != cachedThemeSig
                             || visMoved;

        if (cacheDirty && wInt > 0 && hInt > 0)
        {
            const int imgW = std::max(1, juce::roundToInt(static_cast<float>(wInt) * scale));
            const int imgH = std::max(1, juce::roundToInt(static_cast<float>(hInt) * scale));
            waveCache = juce::Image(juce::Image::ARGB, imgW, imgH, true);
            juce::Graphics wg(waveCache);
            wg.addTransform(juce::AffineTransform::scale(scale));

            const int pxCount = static_cast<int>(spanPx);
            lowRects.clear();
            midRects.clear();
            highRects.clear();
            if (!rgbBlended)
            {
                lowRects.ensureStorageAllocated(pxCount + 2);
                midRects.ensureStorageAllocated(pxCount + 2);
                highRects.ensureStorageAllocated(pxCount + 2);
            }

            constexpr float kSilenceThreshold = 0.008f;
            const double invDurPeaks = static_cast<double>(numPeaks) / dur;
            // 12–15% dark breathing margin on left/right in vertical mode so peaks never hit card walls
            const float maxAxis = verticalMode ? (halfWidth * 0.80f) : (halfHeight * 0.86f);

            // First pass: collect normalized musical envelope (RMS + peak blend) for smooth silhouette
            std::vector<float> envArr(static_cast<size_t>(pxCount), 0.0f);
            std::vector<float> coreArr(static_cast<size_t>(pxCount), 0.0f);
            std::vector<float> avgLArr(static_cast<size_t>(pxCount), 0.0f);
            std::vector<float> avgMArr(static_cast<size_t>(pxCount), 0.0f);
            std::vector<float> avgHArr(static_cast<size_t>(pxCount), 0.0f);

            float maxPeakTrack = 0.05f;
            for (int px = 0; px < pxCount; ++px)
            {
                const double t0 = visStart + static_cast<double>(px) * secPerPx;
                const double t1 = t0 + secPerPx;
                const size_t idx0 = std::min(numPeaks - 1, static_cast<size_t>(std::max(0.0, t0 * invDurPeaks)));
                const size_t idx1 = std::min(numPeaks - 1, static_cast<size_t>(std::max(0.0, t1 * invDurPeaks)));

                float lVal = low[idx0];
                float mVal = (idx0 < mid.size()) ? mid[idx0] : 0.0f;
                float hVal = (idx0 < high.size()) ? high[idx0] : 0.0f;
                float tVal = hasTotal ? total[idx0] : std::max({ lVal, mVal, hVal });
                double sumL = lVal, sumM = mVal, sumH = hVal, sumSq = static_cast<double>(tVal) * tVal;
                for (size_t k = idx0 + 1; k <= idx1; ++k)
                {
                    const float lk = low[k];
                    const float mk = (k < mid.size()) ? mid[k] : 0.0f;
                    const float hk = (k < high.size()) ? high[k] : 0.0f;
                    const float tk = hasTotal ? total[k] : std::max({ lk, mk, hk });
                    if (lk > lVal) lVal = lk;
                    if (mk > mVal) mVal = mk;
                    if (hk > hVal) hVal = hk;
                    if (tk > tVal) tVal = tk;
                    sumL += lk;
                    sumM += mk;
                    sumH += hk;
                    sumSq += static_cast<double>(tk) * tk;
                }

                const double invCount = 1.0 / static_cast<double>(idx1 - idx0 + 1);
                const float rms = static_cast<float>(std::sqrt(sumSq * invCount));
                const float musicalEnv = 0.58f * tVal + 0.42f * rms;
                if (musicalEnv > maxPeakTrack)
                    maxPeakTrack = musicalEnv;

                const size_t sPx = static_cast<size_t>(px);
                envArr[sPx] = musicalEnv;
                coreArr[sPx] = 0.52f * rms + 0.25f * static_cast<float>(sumM * invCount);
                avgLArr[sPx] = static_cast<float>(sumL * invCount);
                avgMArr[sPx] = static_cast<float>(sumM * invCount);
                avgHArr[sPx] = static_cast<float>(sumH * invCount);
            }

            // Normalize consistently across both decks (intros/breaks/drops stay proportional)
            const float normGain = (maxPeakTrack > 0.05f) ? juce::jlimit(0.82f, 1.75f, 0.90f / maxPeakTrack) : 1.0f;
            juce::Colour prevRgbCol = WaveformTheme::mid(deckIdx);
            bool hasPrevRgb = false;

            for (int px = 0; px < pxCount; ++px)
            {
                const size_t sPx = static_cast<size_t>(px);
                const float ePrev = (px > 0) ? envArr[sPx - 1] : envArr[sPx];
                const float eNext = (px + 1 < pxCount) ? envArr[sPx + 1] : envArr[sPx];
                const float normEnv = juce::jlimit(0.0f, 1.0f, (0.25f * ePrev + 0.50f * envArr[sPx] + 0.25f * eNext) * normGain);
                if (normEnv < kSilenceThreshold)
                    continue;

                // Curva musical de contraste para silueta con dinámica real (intros/breaks vs drops)
                const float shapedEnv = std::pow(normEnv, 1.32f);
                const float fpx = static_cast<float>(px);
                const float envAmp = shapedEnv * maxAxis;
                const float cPrev = (px > 0) ? coreArr[sPx - 1] : coreArr[sPx];
                const float cNext = (px + 1 < pxCount) ? coreArr[sPx + 1] : coreArr[sPx];
                const float rawCore = juce::jlimit(0.0f, normEnv, (0.25f * cPrev + 0.50f * coreArr[sPx] + 0.25f * cNext) * normGain);
                const float shapedCore = std::min(shapedEnv, std::pow(std::max(rawCore, normEnv * 0.42f), 1.18f) * 0.92f);
                const float coreAmp = std::min(envAmp, shapedCore * maxAxis);
                const float innerBrightAmp = std::min(coreAmp, envAmp * 0.28f);

                if (rgbBlended)
                {
                    const juce::Colour rawCol = WaveformTheme::computeOverviewBlendedRgbColour(
                        avgLArr[sPx], avgMArr[sPx], avgHArr[sPx], normEnv);
                    const juce::Colour baseCol = hasPrevRgb ? prevRgbCol.interpolatedWith(rawCol, 0.48f) : rawCol;
                    prevRgbCol = baseCol;
                    hasPrevRgb = true;

                    // 3 capas RGB reales con contraste oscuro (sin masa verde lima pastel)
                    const juce::Colour outerDarkCol = baseCol.withMultipliedSaturation(1.22f).withMultipliedBrightness(0.44f);
                    const juce::Colour bodyRgbCol   = baseCol.withMultipliedSaturation(1.18f).withMultipliedBrightness(0.76f);
                    const juce::Colour coreRgbCol   = baseCol.withMultipliedSaturation(1.06f).withMultipliedBrightness(0.94f);

                    if (verticalMode)
                    {
                        wg.setColour(outerDarkCol.withAlpha(0.92f));
                        wg.fillRect(halfWidth - envAmp, fpx, envAmp * 2.0f, 1.0f);
                        if (coreAmp >= 1.0f)
                        {
                            wg.setColour(bodyRgbCol.withAlpha(0.96f));
                            wg.fillRect(halfWidth - coreAmp, fpx, coreAmp * 2.0f, 1.0f);
                        }
                        if (innerBrightAmp >= 0.8f)
                        {
                            wg.setColour(coreRgbCol.withAlpha(0.98f));
                            wg.fillRect(halfWidth - innerBrightAmp, fpx, innerBrightAmp * 2.0f, 1.0f);
                        }
                    }
                    else
                    {
                        wg.setColour(outerDarkCol.withAlpha(0.92f));
                        wg.fillRect(fpx, halfHeight - envAmp, 1.0f, envAmp * 2.0f);
                        if (coreAmp >= 1.0f)
                        {
                            wg.setColour(bodyRgbCol.withAlpha(0.96f));
                            wg.fillRect(fpx, halfHeight - coreAmp, 1.0f, coreAmp * 2.0f);
                        }
                        if (innerBrightAmp >= 0.8f)
                        {
                            wg.setColour(coreRgbCol.withAlpha(0.98f));
                            wg.fillRect(fpx, halfHeight - innerBrightAmp, 1.0f, innerBrightAmp * 2.0f);
                        }
                    }
                }
                else if (verticalMode)
                {
                    lowRects.addWithoutMerging({ halfWidth - envAmp, fpx, envAmp * 2.0f, 1.0f });
                    if (coreAmp >= 0.5f)
                        midRects.addWithoutMerging({ halfWidth - coreAmp, fpx, coreAmp * 2.0f, 1.0f });
                    if (innerBrightAmp >= 0.5f)
                        highRects.addWithoutMerging({ halfWidth - innerBrightAmp, fpx, innerBrightAmp * 2.0f, 1.0f });
                }
                else
                {
                    lowRects.addWithoutMerging({ fpx, halfHeight - envAmp, 1.0f, envAmp * 2.0f });
                    if (coreAmp >= 0.5f)
                        midRects.addWithoutMerging({ fpx, halfHeight - coreAmp, 1.0f, coreAmp * 2.0f });
                    if (innerBrightAmp >= 0.5f)
                        highRects.addWithoutMerging({ fpx, halfHeight - innerBrightAmp, 1.0f, innerBrightAmp * 2.0f });
                }
            }

            if (!rgbBlended)
            {
                if (!lowRects.isEmpty())
                {
                    wg.setColour(WaveformTheme::low(deckIdx).withAlpha(0.82f));
                    wg.fillRectList(lowRects);
                }
                if (!midRects.isEmpty())
                {
                    wg.setColour(WaveformTheme::mid(deckIdx).withAlpha(0.94f));
                    wg.fillRectList(midRects);
                }
                if (!highRects.isEmpty())
                {
                    wg.setColour(WaveformTheme::high(deckIdx).brighter(0.18f).withAlpha(0.96f));
                    wg.fillRectList(highRects);
                }
            }

            cachedW = wInt;
            cachedH = hInt;
            cachedScale = scale;
            cachedVertical = verticalMode;
            cachedDur = dur;
            cachedVisStart = visStart;
            cachedVisEnd = visEnd;
            cachedPeaksSig = pSig;
            cachedThemeSig = thSig;
        }

        if (waveCache.isValid() && wInt > 0 && hInt > 0)
        {
            g.setOpacity(1.0f);
            g.drawImage(waveCache,
                        0, 0, wInt, hInt,
                        0, 0, waveCache.getWidth(), waveCache.getHeight());
        }
    }

    // Active Loop Region (azul)
    if (deck.isLooping())
    {
        const double lStart = deck.getLoopStart();
        const double lEnd = lStart + deck.getLoopLength();
        if (lEnd > visStart && lStart < visEnd)
        {
            const float c0 = juce::jlimit(0.0f, spanPx, timeToCoord(lStart, visStart, visSpan, spanPx));
            const float c1 = juce::jlimit(0.0f, spanPx, timeToCoord(lEnd, visStart, visSpan, spanPx));
            if (verticalMode)
            {
                g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(0.35f));
                g.fillRect(0.0f, c0, width, c1 - c0);
                g.setColour(UiPalette::accentBright);
                g.drawRect(0.0f, c0, width, c1 - c0, 1.0f);
            }
            else
            {
                g.setColour(juce::Colour::fromRGB(37, 99, 235).withAlpha(0.35f));
                g.fillRect(c0, 0.0f, c1 - c0, height);
                g.setColour(UiPalette::accentBright);
                g.drawRect(c0, 0.0f, c1 - c0, height, 1.0f);
            }
        }
    }

    // Punto mixIn (marca sutil de inicio de base rítmica utilizable)
    if (deck.hasTrackStructure())
    {
        const double mixInSec = deck.getMixInSeconds();
        if (mixInSec > 0.5 && mixInSec >= visStart && mixInSec <= visEnd)
        {
            const float inCoord = timeToCoord(mixInSec, visStart, visSpan, spanPx);
            g.setColour(juce::Colour::fromRGB(34, 211, 238).withAlpha(0.50f));
            if (verticalMode)
            {
                g.drawLine(0.0f, inCoord, width, inCoord, 1.2f);
                g.setFont(juce::FontOptions(7.5f, juce::Font::bold));
                g.drawText("IN", juce::Rectangle<float>(2.0f, inCoord + 1.0f, 14.0f, 9.0f), juce::Justification::centredLeft);
            }
            else
            {
                g.drawLine(inCoord, 0.0f, inCoord, height, 1.2f);
                g.setFont(juce::FontOptions(7.5f, juce::Font::bold));
                g.drawText("IN", juce::Rectangle<float>(inCoord + 2.0f, height - 10.0f, 14.0f, 9.0f), juce::Justification::centredLeft);
            }
        }
    }

    // Hot Cue Markers (F1)
    for (int i = 0; i < DeckPlayer::numHotCues; ++i)
    {
        if (deck.hasHotCue(i))
        {
            const double hcSec = deck.getHotCue(i);
            if (hcSec < visStart || hcSec > visEnd)
                continue;

            g.setColour(DeckPlayer::hotCueColour(i));
            const float cueCoord = timeToCoord(hcSec, visStart, visSpan, spanPx);
            if (verticalMode)
            {
                g.drawHorizontalLine((int) cueCoord, 0.0f, width);
                juce::Path flag;
                flag.startNewSubPath(0.0f, cueCoord);
                flag.lineTo(0.0f, cueCoord + 8.0f);
                flag.lineTo(7.0f, cueCoord);
                flag.closeSubPath();
                g.fillPath(flag);
            }
            else
            {
                g.drawVerticalLine((int) cueCoord, 0.0f, height);
                juce::Path flag;
                flag.startNewSubPath(cueCoord, 0.0f);
                flag.lineTo(cueCoord + 8.0f, 0.0f);
                flag.lineTo(cueCoord, 7.0f);
                flag.closeSubPath();
                g.fillPath(flag);
            }
        }
    }

    // Marca visual arrastrable MIX (mixOutSeconds + franja de transición violeta/ámbar en el borde)
    if (deck.hasTrackStructure() || isDraggingMixOut)
    {
        const double activeOut = isDraggingMixOut ? dragPreviewMixOutSec : deck.getActiveMixOutSeconds();
        if (activeOut > 0.0)
        {
            const bool isManual = isDraggingMixOut || deck.isMixOutManualOverride();
            const double bpm = deck.getOriginalBpm() >= 40.0 ? deck.getOriginalBpm() : 120.0;
            const int tBeats = AudioEngine::getAutomixTransitionBeatsSetting();
            const double transDurSec = (tBeats > 0 ? static_cast<double>(tBeats) : 2.0) * (60.0 / bpm);
            const double bandEnd = std::min(dur, activeOut + transDurSec);

            const juce::Colour markerCol = isManual
                ? juce::Colour::fromRGB(245, 158, 11)   // Ámbar = punto manual
                : UiPalette::aiVioletBright;            // Violeta = punto automático AutoMix

            if (bandEnd > visStart && activeOut < visEnd)
            {
                const float b0 = juce::jlimit(0.0f, spanPx, timeToCoord(activeOut, visStart, visSpan, spanPx));
                const float b1 = juce::jlimit(0.0f, spanPx, timeToCoord(bandEnd, visStart, visSpan, spanPx));
                if (b1 > b0)
                {
                    g.setColour(markerCol.withAlpha(isManual ? 0.16f : 0.11f));
                    if (verticalMode)
                        g.fillRect(0.0f, b0, width, b1 - b0);
                    else
                        g.fillRect(b0, 0.0f, b1 - b0, height);
                }
            }

            if (activeOut >= visStart && activeOut <= visEnd)
            {
                const float lineC = juce::jlimit(1.0f, spanPx - 1.0f, timeToCoord(activeOut, visStart, visSpan, spanPx));
                mixOutMarkerVisible = true;
                mixOutLineCoord = lineC;

                g.setColour(markerCol.withAlpha(0.90f));
                if (verticalMode)
                {
                    g.drawLine(0.0f, lineC, width, lineC, isManual ? 1.8f : 1.4f);
                    const float hw = 24.0f;
                    const float hy = juce::jlimit(1.0f, std::max(1.0f, height - 11.0f), lineC - 5.0f);
                    // Micro-etiqueta en el borde para no tapar la señal de audio
                    mixOutHandleBounds = { 1.0f, hy, hw, 10.0f };
                }
                else
                {
                    g.drawLine(lineC, 0.0f, lineC, height, isManual ? 1.8f : 1.4f);
                    const float hw = 26.0f;
                    const float hx = juce::jlimit(1.0f, std::max(1.0f, width - hw - 28.0f), lineC - hw * 0.5f);
                    mixOutHandleBounds = { hx, 1.0f, hw, 10.0f };
                }

                g.setColour(UiPalette::bgBase.withAlpha(0.88f));
                g.fillRoundedRectangle(mixOutHandleBounds, 2.0f);
                g.setColour(markerCol.withAlpha(0.90f));
                g.drawRoundedRectangle(mixOutHandleBounds, 2.0f, 0.9f);

                g.setColour(markerCol);
                g.setFont(juce::FontOptions(7.2f, juce::Font::bold));
                g.drawText(isManual ? "MIX*" : "MIX", mixOutHandleBounds, juce::Justification::centred);
            }
        }
    }

    // Playhead Needle
    if (position >= visStart && position <= visEnd)
    {
        const float needleCoord = timeToCoord(position, visStart, visSpan, spanPx);
        if (verticalMode)
        {
            g.setColour(juce::Colours::black.withAlpha(0.25f));
            g.fillRect(0.0f, 0.0f, width, needleCoord);

            g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
            g.drawLine(0.0f, needleCoord, width, needleCoord, 4.0f);

            g.setColour(juce::Colour::fromRGB(255, 51, 75));
            g.drawLine(0.0f, needleCoord, width, needleCoord, 1.5f);
        }
        else
        {
            g.setColour(juce::Colours::black.withAlpha(0.25f));
            g.fillRect(0.0f, 0.0f, needleCoord, height);

            g.setColour(juce::Colour::fromRGB(255, 51, 75).withAlpha(0.4f));
            g.drawLine(needleCoord, 0.0f, needleCoord, height, 4.0f);

            g.setColour(juce::Colour::fromRGB(255, 51, 75));
            g.drawLine(needleCoord, 0.0f, needleCoord, height, 1.5f);
        }
    }
}
