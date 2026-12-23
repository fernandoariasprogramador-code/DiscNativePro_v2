#include "PerfMonitorComponent.h"
#include "AppFonts.h"
#include "UiPalette.h"
#include "LucideIcons.h"
#include "LibraryComponent.h"
#include "../audio/AudioEngine.h"
#include "../services/StemSeparationService.h"
#include <vector>

namespace
{
constexpr int kCategoryHeaderHeight = 24;
constexpr int kMetricRowHeight = 22;

const juce::Colour kBgPanel       = juce::Colour::fromRGB(16, 18, 24);
const juce::Colour kBgDark        = juce::Colour::fromRGB(12, 14, 19);
const juce::Colour kBgElevated    = juce::Colour::fromRGB(24, 27, 36);
const juce::Colour kBgBadgeIdle   = juce::Colour::fromRGB(32, 36, 48);
const juce::Colour kBorderSubtle  = juce::Colour::fromRGB(37, 40, 51);
const juce::Colour kBorderStrong  = juce::Colour::fromRGB(52, 58, 74);
const juce::Colour kTextPrimary   = juce::Colour::fromRGB(238, 241, 246);
const juce::Colour kTextSecondary = juce::Colour::fromRGB(160, 168, 184);
const juce::Colour kTextMuted     = juce::Colour::fromRGB(108, 116, 134);
const juce::Colour kGreenOk       = juce::Colour::fromRGB(74, 222, 128);
const juce::Colour kAmberWarn     = juce::Colour::fromRGB(245, 158, 11);
const juce::Colour kRedAlert      = juce::Colour::fromRGB(239, 68, 68);

juce::Font makeUiFont(juce::Typeface::Ptr typeface, float height, int styleFlags = juce::Font::plain)
{
    if (typeface != nullptr)
        return juce::Font(juce::FontOptions(typeface).withHeight(height));
    return juce::Font(juce::FontOptions(height, styleFlags));
}

juce::String categoryTitle(PerfCategory cat)
{
    switch (cat)
    {
        case PerfCategory::AudioRT:
            return LanguageManager::trUtf8("Audio RT (Hilo en Tiempo Real)", "Audio RT (Real-Time Thread)");
        case PerfCategory::UiGraphics:
            return LanguageManager::trUtf8("UI / Gráficos (Message Thread)", "UI / Graphics (Message Thread)");
        case PerfCategory::WorkersAi:
        default:
            return LanguageManager::trUtf8("Workers de Fondo e IA", "Background Workers & AI");
    }
}

juce::String formatMsValue(double ms)
{
    if (ms <= 0.0)
        return "0.00";
    if (ms >= 100.0)
        return juce::String(ms, 1);
    return juce::String(ms, 2);
}

juce::String formatRateHz(double hz)
{
    if (hz <= 0.05)
        return "0.0";
    if (hz >= 100.0)
        return juce::String(juce::roundToInt(hz));
    return juce::String(hz, 1);
}
} // namespace

class PerfMonitorComponent::MetricsTableBody final : public juce::Component
{
public:
    struct VisualRow
    {
        bool isCategoryHeader { false };
        PerfCategory category { PerfCategory::AudioRT };
        RowDisplayData metric;
    };

    void setRows(const std::vector<RowDisplayData>& metricsIn, int viewportWidth)
    {
        visualRows.clear();
        const PerfCategory categories[] = {
            PerfCategory::AudioRT,
            PerfCategory::UiGraphics,
            PerfCategory::WorkersAi
        };

        for (auto cat : categories)
        {
            VisualRow hdr;
            hdr.isCategoryHeader = true;
            hdr.category = cat;
            visualRows.push_back(hdr);

            for (const auto& item : metricsIn)
            {
                if (item.snapshot.category == cat)
                {
                    VisualRow r;
                    r.isCategoryHeader = false;
                    r.metric = item;
                    visualRows.push_back(r);
                }
            }
        }

        int totalH = 4;
        for (const auto& vr : visualRows)
            totalH += vr.isCategoryHeader ? kCategoryHeaderHeight : kMetricRowHeight;

        setSize(juce::jmax(100, viewportWidth), totalH);
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        const int w = getWidth();
        const int colCallsW = 78;
        const int colAvgW = 84;
        const int colPeakW = 84;
        const int colStatusW = 176;
        const int colNameW = juce::jmax(120, w - (colCallsW + colAvgW + colPeakW + colStatusW + 16));

        const int xName = 8;
        const int xCalls = xName + colNameW;
        const int xAvg = xCalls + colCallsW;
        const int xPeak = xAvg + colAvgW;
        const int xStatus = xPeak + colPeakW;

        const juce::Font sansBold = makeUiFont(AppFonts::sansBold(), 11.0f, juce::Font::bold);
        const juce::Font sansReg  = makeUiFont(AppFonts::sansRegular(), 11.5f, juce::Font::plain);
        const juce::Font monoReg  = makeUiFont(AppFonts::monoRegular(), 11.5f, juce::Font::plain);
        const juce::Font monoBold = makeUiFont(AppFonts::monoBold(), 11.0f, juce::Font::bold);

        int y = 2;
        int stripeIndex = 0;

        for (const auto& vr : visualRows)
        {
            if (vr.isCategoryHeader)
            {
                stripeIndex = 0;
                juce::Rectangle<int> hdrRect(4, y + 2, w - 8, kCategoryHeaderHeight - 4);
                g.setColour(kBgElevated.withAlpha(0.85f));
                g.fillRoundedRectangle(hdrRect.toFloat(), 4.0f);
                g.setColour(UiPalette::accentBright);
                g.setFont(sansBold);
                g.drawText(categoryTitle(vr.category), hdrRect.reduced(8, 0),
                           juce::Justification::centredLeft, true);
                y += kCategoryHeaderHeight;
                continue;
            }

            const juce::Rectangle<int> rowRect(4, y, w - 8, kMetricRowHeight);
            if ((stripeIndex % 2) == 1)
            {
                g.setColour(kBgDark.withAlpha(0.55f));
                g.fillRect(rowRect);
            }
            ++stripeIndex;

            const auto& s = vr.metric.snapshot;
            const auto alert = vr.metric.alert;

            if (alert == AlertLevel::Red)
            {
                g.setColour(kRedAlert.withAlpha(0.14f));
                g.fillRoundedRectangle(rowRect.toFloat(), 3.0f);
            }
            else if (alert == AlertLevel::Amber)
            {
                g.setColour(kAmberWarn.withAlpha(0.12f));
                g.fillRoundedRectangle(rowRect.toFloat(), 3.0f);
            }

            const juce::String displayName = LanguageManager::getInstance().isSpanish()
                ? juce::String::fromUTF8(s.nameEs)
                : juce::String::fromUTF8(s.nameEn);

            g.setFont(sansReg);
            g.setColour(kTextPrimary);
            g.drawText(displayName, xName + 6, y, colNameW - 10, kMetricRowHeight,
                       juce::Justification::centredLeft, true);

            g.setFont(monoReg);
            g.setColour(s.callsPerSec > 0.05 ? kTextPrimary : kTextMuted);
            g.drawText(formatRateHz(s.callsPerSec), xCalls, y, colCallsW - 6, kMetricRowHeight,
                       juce::Justification::centredRight, false);

            juce::Colour avgCol = kTextSecondary;
            if (alert == AlertLevel::Red)
                avgCol = kRedAlert;
            else if (alert == AlertLevel::Amber)
                avgCol = kAmberWarn;
            g.setColour(avgCol);
            g.drawText(formatMsValue(s.emaMs), xAvg, y, colAvgW - 6, kMetricRowHeight,
                       juce::Justification::centredRight, false);

            juce::Colour peakCol = kTextSecondary;
            if (s.category == PerfCategory::UiGraphics && s.peakMs > 16.0)
                peakCol = kRedAlert;
            else if (s.category == PerfCategory::UiGraphics && s.peakMs > 8.0)
                peakCol = kAmberWarn;
            g.setColour(peakCol);
            g.drawText(formatMsValue(s.peakMs), xPeak, y, colPeakW - 6, kMetricRowHeight,
                       juce::Justification::centredRight, false);

            juce::Colour badgeBg = kBgBadgeIdle;
            juce::Colour badgeFg = kTextMuted;
            switch (alert)
            {
                case AlertLevel::Red:
                    badgeBg = kRedAlert.withAlpha(0.22f);
                    badgeFg = kRedAlert;
                    break;
                case AlertLevel::Amber:
                    badgeBg = kAmberWarn.withAlpha(0.22f);
                    badgeFg = kAmberWarn;
                    break;
                case AlertLevel::Normal:
                    badgeBg = kGreenOk.withAlpha(0.16f);
                    badgeFg = kGreenOk;
                    break;
                case AlertLevel::Idle:
                default:
                    badgeBg = kBgBadgeIdle.withAlpha(0.6f);
                    badgeFg = kTextMuted;
                    break;
            }

            const juce::Rectangle<float> badgeRect(static_cast<float>(xStatus + 8),
                                                   static_cast<float>(y + 3),
                                                   static_cast<float>(colStatusW - 18),
                                                   static_cast<float>(kMetricRowHeight - 6));
            g.setColour(badgeBg);
            g.fillRoundedRectangle(badgeRect, 3.0f);
            g.setFont(monoBold);
            g.setColour(badgeFg);
            g.drawText(vr.metric.statusText, badgeRect.toNearestInt(),
                       juce::Justification::centred, true);

            y += kMetricRowHeight;
        }
    }

private:
    std::vector<VisualRow> visualRows;
};

PerfMonitorComponent::PerfMonitorComponent(AudioEngine& engine, LibraryComponent& lib)
    : audioEngine(engine),
      library(lib)
{
    tableBody = std::make_unique<MetricsTableBody>();
    tableViewport.setViewedComponent(tableBody.get(), false);
    tableViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(tableViewport);

    resetPeaksBtn.setCustomColours(kBgElevated,
                                   kTextPrimary,
                                   kTextSecondary,
                                   kBorderStrong);
    resetPeaksBtn.setCornerRadius(5.0f);
    resetPeaksBtn.setFontSize(11.5f);
    resetPeaksBtn.onClick = [this]() {
        PerfMonitor::getInstance().resetPeaks();
        refreshTelemetry();
    };
    addAndMakeVisible(resetPeaksBtn);

    copyReportBtn.setCustomColours(UiPalette::accent.withAlpha(0.24f),
                                   UiPalette::accentBright,
                                   UiPalette::accentBright,
                                   UiPalette::accent.withAlpha(0.65f));
    copyReportBtn.setCornerRadius(5.0f);
    copyReportBtn.setFontSize(11.5f);
    copyReportBtn.onClick = [this]() {
        juce::SystemClipboard::copyTextToClipboard(buildClipboardReport());
        copyFeedbackTicks = 3; // ~1.5 s a 2 Hz
        refreshLanguage();
    };
    addAndMakeVisible(copyReportBtn);

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();

    // Activar telemetría lock-free al abrir la ventana y tomar muestra base
    PerfMonitor::getInstance().setEnabled(true);
    refreshTelemetry();

    setSize(660, 540);
    startTimer(500); // 2 Hz
}

PerfMonitorComponent::~PerfMonitorComponent()
{
    stopTimer();
    PerfMonitor::getInstance().setEnabled(false);
    LanguageManager::getInstance().removeListener(this);
}

void PerfMonitorComponent::languageChanged()
{
    refreshLanguage();
    refreshTelemetry();
}

void PerfMonitorComponent::refreshLanguage()
{
    resetPeaksBtn.setText(LanguageManager::trUtf8("Reiniciar picos", "Reset peaks"));
    resetPeaksBtn.setTooltip(LanguageManager::trUtf8(
        "Pone en cero todos los picos acumulados para medir desde ahora",
        "Reset all accumulated peak timings to zero"));

    if (copyFeedbackTicks > 0)
    {
        copyReportBtn.setText(LanguageManager::trUtf8("¡Copiado!", "Copied!"));
        copyReportBtn.setCustomColours(kGreenOk.withAlpha(0.22f),
                                       kGreenOk,
                                       kGreenOk,
                                       kGreenOk.withAlpha(0.75f));
    }
    else
    {
        copyReportBtn.setText(LanguageManager::trUtf8("Copiar reporte", "Copy report"));
        copyReportBtn.setCustomColours(UiPalette::accent.withAlpha(0.24f),
                                       UiPalette::accentBright,
                                       UiPalette::accentBright,
                                       UiPalette::accent.withAlpha(0.65f));
    }
    copyReportBtn.setTooltip(LanguageManager::trUtf8(
        "Copia al portapapeles un resumen completo en Markdown con CPU, RAM, FPS y tiempos",
        "Copy a full Markdown summary with CPU, RAM, FPS and timings to clipboard"));

    repaint();
}

void PerfMonitorComponent::timerCallback()
{
    if (copyFeedbackTicks > 0)
    {
        --copyFeedbackTicks;
        if (copyFeedbackTicks == 0)
            refreshLanguage();
    }

    refreshTelemetry();
}

PerfMonitorComponent::AlertLevel PerfMonitorComponent::evaluateAlert(const PerfMetricSnapshot& s,
                                                                     juce::String& outStatus) const
{
    if (s.category == PerfCategory::AudioRT)
    {
        if (s.totalCalls == 0 && s.callsPerSec < 0.05)
        {
            outStatus = LanguageManager::trUtf8("Inactivo", "Idle");
            return AlertLevel::Idle;
        }
        const double budgetMs = juce::jmax(0.5, currentBufferBudgetUs / 1000.0);
        const double loadPct = (s.emaMs / budgetMs) * 100.0;
        const juce::String pctStr = juce::String(loadPct, 1) + "%";
        if (loadPct > 85.0)
        {
            outStatus = LanguageManager::trUtf8("CRÍTICO ", "CRITICAL ") + pctStr;
            return AlertLevel::Red;
        }
        if (loadPct > 50.0)
        {
            outStatus = LanguageManager::trUtf8("ALTO ", "HIGH ") + pctStr;
            return AlertLevel::Amber;
        }
        outStatus = "OK " + pctStr;
        return AlertLevel::Normal;
    }

    if (s.category == PerfCategory::UiGraphics)
    {
        if (s.totalCalls == 0 && s.callsPerSec < 0.05)
        {
            outStatus = LanguageManager::trUtf8("Inactivo", "Idle");
            return AlertLevel::Idle;
        }
        if (s.emaMs > 16.0)
        {
            outStatus = ">16 ms";
            return AlertLevel::Red;
        }
        if (s.emaMs > 8.0)
        {
            outStatus = ">8 ms";
            return AlertLevel::Amber;
        }
        outStatus = "OK";
        return AlertLevel::Normal;
    }

    // WorkersAi
    if (s.activeWorkers > 0)
    {
        outStatus = LanguageManager::trUtf8("ACTIVO (", "ACTIVE (")
                  + juce::String(s.activeWorkers) + ")";
        return AlertLevel::Amber;
    }
    if (s.totalCalls > 0)
    {
        outStatus = LanguageManager::trUtf8("LISTO (", "DONE (")
                  + juce::String(static_cast<juce::int64>(s.totalCalls)) + ")";
        return AlertLevel::Normal;
    }

    outStatus = LanguageManager::trUtf8("En espera", "Standby");
    return AlertLevel::Idle;
}

void PerfMonitorComponent::refreshTelemetry()
{
    currentSnapshot = PerfMonitor::getInstance().captureSnapshot();
    currentAudioCpuPct = audioEngine.getAudioCpuPercent();
    currentBufferBudgetUs = audioEngine.getBufferBudgetUs();
    double unused2S = 0.0;
    audioEngine.getStemsRamBreakdownMB(currentStems4MB, unused2S);

    auto& stemSvc = StemSeparationService::getInstance();
    currentScannerQueue = library.getBackgroundQueueCount();
    currentSpleeterTelemetry = stemSvc.getTelemetry();
    currentDeck1Stage = audioEngine.getDeck(0).getActiveStemStage();
    currentDeck2Stage = audioEngine.getDeck(1).getActiveStemStage();
    audioEngine.getDeck(0).getFourStemStreamProgress(currentDeck1Prog4Done, currentDeck1Prog4Total);
    audioEngine.getDeck(1).getFourStemStreamProgress(currentDeck2Prog4Done, currentDeck2Prog4Total);
    currentDeckDiag[0] = audioEngine.getDeck(0).getStemDiagSnapshot();
    currentDeckDiag[1] = audioEngine.getDeck(1).getStemDiagSnapshot();

    rows.clear();
    rows.reserve(PerfMonitor::kMetricCount);
    for (const auto& s : currentSnapshot.metrics)
    {
        RowDisplayData r;
        r.snapshot = s;
        r.alert = evaluateAlert(s, r.statusText);

        if (s.id == PerfMetricId::SpleeterWorker)
        {
            if (currentSpleeterTelemetry.active)
            {
                r.statusText = currentSpleeterTelemetry.statusText;
                r.alert = AlertLevel::Amber;
            }
            else if (currentSpleeterTelemetry.lastError.isNotEmpty())
            {
                r.statusText = "ERR: " + currentSpleeterTelemetry.lastError.substring(0, 22);
                r.alert = AlertLevel::Red;
            }
            else if (!currentSpleeterTelemetry.modelFound)
            {
                r.statusText = LanguageManager::trUtf8("Sin modelo", "No model");
                r.alert = AlertLevel::Idle;
            }
            else
            {
                r.statusText = currentSpleeterTelemetry.statusText;
                r.alert = currentSpleeterTelemetry.sessionLoaded ? AlertLevel::Normal : AlertLevel::Idle;
            }
        }

        rows.push_back(std::move(r));
    }

    if (tableBody != nullptr)
        tableBody->setRows(rows, tableViewport.getMaximumVisibleWidth());

    repaint();
}

juce::String PerfMonitorComponent::buildClipboardReport() const
{
    juce::String r;
    r << "## DiscNativePro — Performance Monitor Report\n";
    r << "- Process CPU: " << juce::String(currentSnapshot.processCpuPercent, 1) << " %\n";
    r << "- Audio DSP CPU: " << juce::String(currentAudioCpuPct, 1) << " %\n";
    r << "- Audio Config: " << juce::String(audioEngine.getSampleRate(), 0) << " Hz / "
      << juce::String(audioEngine.getBlockSize()) << " samples (budget "
      << juce::String(currentBufferBudgetUs / 1000.0, 2) << " ms)\n";
    auto outDevName = audioEngine.getAudioOutputDeviceName();
    if (outDevName.isEmpty())
        outDevName = "None";
    const auto& mx = audioEngine.getMixer();
    r << "- Audio Output: " << outDevName
      << " (ch=" << juce::String(audioEngine.getNumActiveOutputChannels())
      << ", pair=" << juce::String(audioEngine.getMasterChannelPair())
      << ", splitMono=" << (audioEngine.isSplitMonoOutput() ? "1" : "0")
      << ", masterVol=" << juce::String(mx.getMasterVolume(), 2)
      << ", xf=" << juce::String(mx.getCrossfader(), 2)
      << ", fader1=" << juce::String(const_cast<DjMixer&>(mx).getChannel(0).volumeFader.load(), 2)
      << ", fader2=" << juce::String(const_cast<DjMixer&>(mx).getChannel(1).volumeFader.load(), 2)
      << ", peak=(" << juce::String(mx.getMasterPeakLeft(), 3) << "," << juce::String(mx.getMasterPeakRight(), 3) << "))\n";
    r << "- Process RAM (RSS): " << juce::String(currentSnapshot.processRamMB, 1) << " MB"
      << " (RAM Stems 4S: " << juce::String(currentStems4MB, 1) << " MB)\n";
    r << "- Queues: Stems=" << juce::String(currentSpleeterTelemetry.active ? 1 : 0)
      << ", Scanner=" << juce::String(currentScannerQueue) << "\n\n";

    r << "| Category | Module | Calls/s (Hz) | Avg (ms) | Peak (ms) | Status |\n";
    r << "|---|---|---:|---:|---:|---|\n";

    for (const auto& row : rows)
    {
        const auto& s = row.snapshot;
        const juce::String catName = categoryTitle(s.category);
        const juce::String modName = LanguageManager::getInstance().isSpanish()
            ? juce::String::fromUTF8(s.nameEs)
            : juce::String::fromUTF8(s.nameEn);
        r << "| " << catName << " | " << modName << " | "
          << formatRateHz(s.callsPerSec) << " | "
          << formatMsValue(s.emaMs) << " | "
          << formatMsValue(s.peakMs) << " | "
          << row.statusText << " |\n";
    }

    auto stageLabel = [](DeckPlayer::ActiveStemStage st, int d, int tot) -> juce::String
    {
        switch (st)
        {
            case DeckPlayer::ActiveStemStage::Separating:
            {
                const int pct = (tot > 0) ? juce::jlimit(12, 99, (int)std::round(100.0 * d / tot)) : 12;
                return juce::String(pct) + "% (" + juce::String(d) + "/" + juce::String(tot) + ")";
            }
            case DeckPlayer::ActiveStemStage::Ready:
                return "4S";
            case DeckPlayer::ActiveStemStage::Error:
                return "ERR";
            case DeckPlayer::ActiveStemStage::Off:
            default:
                return "OFF";
        }
    };

    r << "\n### Stems Diagnostics (Spleeter 4S RAM)\n";
    r << "- Deck Stages: D1=" << stageLabel(currentDeck1Stage, currentDeck1Prog4Done, currentDeck1Prog4Total)
      << ", D2=" << stageLabel(currentDeck2Stage, currentDeck2Prog4Done, currentDeck2Prog4Total) << "\n";
    r << "- Worker Spleeter 4S: modelFound=" << (currentSpleeterTelemetry.modelFound ? "true" : "false")
      << ", sessionLoaded=" << (currentSpleeterTelemetry.sessionLoaded ? "true" : "false")
      << ", threads=" << juce::String(currentSpleeterTelemetry.threadCount)
      << ", active=" << (currentSpleeterTelemetry.active ? "true" : "false")
      << ", split=" << juce::String(currentSpleeterTelemetry.completedSplits) << "/" << juce::String(currentSpleeterTelemetry.totalSplits)
      << ", speed=" << juce::String(currentSpleeterTelemetry.xRealtime, 2) << "x"
      << ", status=" << currentSpleeterTelemetry.statusText;
    if (currentSpleeterTelemetry.lastError.isNotEmpty())
        r << ", lastError=" << currentSpleeterTelemetry.lastError;
    r << "\n";
    for (int d = 0; d < 2; ++d)
    {
        const auto& s = currentDeckDiag[(size_t) d];
        r << "- Deck " << juce::String(d + 1)
          << " RT: eqStemMode=" << (s.eqStemMode ? "1" : "0")
          << ", filterVocalMode=" << (s.filterVocalMode ? "1" : "0")
          << ", knobs=(" << juce::String(s.hihatGain, 2) << "," << juce::String(s.meloGain, 2)
          << "," << juce::String(s.kickGain, 2) << "," << juce::String(s.vocalsBalance, 2) << ")"
          << ", automixVoc=" << juce::String(s.automixVocGain, 3)
          << ", stemBufAlloc=" << (s.stemBufferAllocated ? "1" : "0")
          << ", splits=" << juce::String(s.splitsDone) << "/" << juce::String(s.splitsTotal)
          << ", playSample=" << juce::String(s.playbackSample)
          << ", stemSample44=" << juce::String(s.stemSample44, 1)
          << ", splitIdx=" << juce::String(s.splitIdx)
          << ", splitIsDone=" << (s.splitIsDone ? "1" : "0")
          << ", stemsMix=" << juce::String(s.stemsMixValue, 3)
          << ", bypassReason=" << DeckPlayer::stemBypassReasonName(s.bypassReason)
          << ", rmsOrig=" << juce::String(s.rmsOriginal, 5)
          << ", rmsOut=" << juce::String(s.rmsDeckOut, 5) << "\n";
    }

    return r;
}

void PerfMonitorComponent::paint(juce::Graphics& g)
{
    g.fillAll(kBgPanel);

    const auto bounds = getLocalBounds();
    auto area = bounds.reduced(12, 10);

    // 1. Cabecera resumen (4 KPI cards)
    auto headerArea = area.removeFromTop(64);
    const int cardGap = 8;
    const int cardW = (headerArea.getWidth() - cardGap * 3) / 4;

    const juce::Font labelFont = makeUiFont(AppFonts::sansBold(), 10.0f, juce::Font::bold);
    const juce::Font valFont   = makeUiFont(AppFonts::monoBold(), 16.0f, juce::Font::bold);
    const juce::Font subFont   = makeUiFont(AppFonts::monoRegular(), 10.0f, juce::Font::plain);

    auto drawCard = [&](int idx, const juce::String& title, const juce::String& value,
                        const juce::String& sub, juce::Colour accentCol)
    {
        juce::Rectangle<int> card(headerArea.getX() + idx * (cardW + cardGap),
                                  headerArea.getY(), cardW, headerArea.getHeight());
        g.setColour(kBgElevated);
        g.fillRoundedRectangle(card.toFloat(), 6.0f);
        g.setColour(kBorderStrong);
        g.drawRoundedRectangle(card.toFloat(), 6.0f, 1.0f);

        auto inner = card.reduced(10, 6);
        g.setFont(labelFont);
        g.setColour(kTextMuted);
        g.drawText(title, inner.removeFromTop(14), juce::Justification::centredLeft, true);

        g.setFont(valFont);
        g.setColour(accentCol);
        g.drawText(value, inner.removeFromTop(24), juce::Justification::centredLeft, true);

        g.setFont(subFont);
        g.setColour(kTextSecondary);
        g.drawText(sub, inner, juce::Justification::centredLeft, true);
    };

    const juce::Colour cpuCol = currentSnapshot.processCpuPercent > 80.0 ? kRedAlert
                              : (currentSnapshot.processCpuPercent > 50.0 ? kAmberWarn
                                                                          : UiPalette::accentBright);
    const juce::Colour dspCol = currentAudioCpuPct > 85.0 ? kRedAlert
                              : (currentAudioCpuPct > 50.0 ? kAmberWarn
                                                           : kGreenOk);

    drawCard(0,
             LanguageManager::trUtf8("CPU PROCESO", "PROCESS CPU"),
             juce::String(currentSnapshot.processCpuPercent, 1) + " %",
             LanguageManager::trUtf8("Total app", "App total"),
             cpuCol);

    drawCard(1,
             LanguageManager::trUtf8("AUDIO DSP", "AUDIO DSP"),
             juce::String(currentAudioCpuPct, 1) + " %",
             juce::String(audioEngine.getBlockSize()) + " spl / "
                 + juce::String(currentBufferBudgetUs / 1000.0, 1) + " ms",
             dspCol);

    drawCard(2,
             "RAM RSS",
             juce::String(juce::roundToInt(currentSnapshot.processRamMB)) + " MB",
             "RAM Stems 4S: " + juce::String(currentStems4MB, 1) + " MB",
             kTextPrimary);

    auto miniStage = [](DeckPlayer::ActiveStemStage st, int d, int tot) -> juce::String
    {
        switch (st)
        {
            case DeckPlayer::ActiveStemStage::Separating:
                return juce::String((tot > 0) ? juce::jlimit(12, 99, (int)std::round(100.0 * d / tot)) : 12) + "%";
            case DeckPlayer::ActiveStemStage::Ready:
                return "4S";
            case DeckPlayer::ActiveStemStage::Error:
                return "ERR";
            case DeckPlayer::ActiveStemStage::Off:
            default:
                return "OFF";
        }
    };
    drawCard(3,
             LanguageManager::trUtf8("STEMS EN RAM", "STEMS IN RAM"),
             "D1:" + miniStage(currentDeck1Stage, currentDeck1Prog4Done, currentDeck1Prog4Total)
                 + " D2:" + miniStage(currentDeck2Stage, currentDeck2Prog4Done, currentDeck2Prog4Total),
             currentSpleeterTelemetry.active
                 ? currentSpleeterTelemetry.statusText
                 : (LanguageManager::trUtf8("0 MB en disco | Q:", "0 MB on disk | Q:") + juce::String(currentScannerQueue)),
             (currentSpleeterTelemetry.active || currentScannerQueue > 0) ? kAmberWarn : kTextSecondary);

    area.removeFromTop(10);

    // 2. Cabecera de columnas de tabla
    auto colHeader = area.removeFromTop(24);
    g.setColour(kBgDark);
    g.fillRoundedRectangle(colHeader.toFloat(), 4.0f);

    const int w = colHeader.getWidth();
    const int colCallsW = 78;
    const int colAvgW = 84;
    const int colPeakW = 84;
    const int colStatusW = 176;
    const int colNameW = juce::jmax(120, w - (colCallsW + colAvgW + colPeakW + colStatusW + 16));
    const int xName = colHeader.getX() + 8;
    const int xCalls = xName + colNameW;
    const int xAvg = xCalls + colCallsW;
    const int xPeak = xAvg + colAvgW;
    const int xStatus = xPeak + colPeakW;

    g.setFont(labelFont);
    g.setColour(kTextSecondary);
    g.drawText(LanguageManager::trUtf8("MÓDULO", "MODULE"), xName + 6, colHeader.getY(), colNameW - 10, 24,
               juce::Justification::centredLeft, false);
    g.drawText("CALLS/S", xCalls, colHeader.getY(), colCallsW - 6, 24,
               juce::Justification::centredRight, false);
    g.drawText(LanguageManager::trUtf8("PROM (ms)", "AVG (ms)"), xAvg, colHeader.getY(), colAvgW - 6, 24,
               juce::Justification::centredRight, false);
    g.drawText(LanguageManager::trUtf8("PICO (ms)", "PEAK (ms)"), xPeak, colHeader.getY(), colPeakW - 6, 24,
               juce::Justification::centredRight, false);
    g.drawText(LanguageManager::trUtf8("ESTADO / CARGA", "STATUS / LOAD"), xStatus + 8, colHeader.getY(), colStatusW - 18, 24,
               juce::Justification::centred, false);

    // Marco alrededor del viewport
    auto bodyArea = area;
    bodyArea.removeFromBottom(44);
    bodyArea.removeFromTop(2);
    g.setColour(kBorderSubtle);
    g.drawRoundedRectangle(bodyArea.toFloat(), 4.0f, 1.0f);
}

void PerfMonitorComponent::resized()
{
    auto area = getLocalBounds().reduced(12, 10);
    area.removeFromTop(64 + 10 + 24 + 2); // KPI cards + gap + col header

    auto bottomBar = area.removeFromBottom(36);
    area.removeFromBottom(8);

    tableViewport.setBounds(area.reduced(1, 1));
    if (tableBody != nullptr)
        tableBody->setRows(rows, tableViewport.getMaximumVisibleWidth());

    copyReportBtn.setBounds(bottomBar.removeFromRight(146).reduced(0, 2));
    bottomBar.removeFromRight(8);
    resetPeaksBtn.setBounds(bottomBar.removeFromRight(140).reduced(0, 2));
}
