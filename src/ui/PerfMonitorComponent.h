#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DjButton.h"
#include "../services/LanguageManager.h"
#include "../services/PerfMonitor.h"
#include "../services/StemSeparationService.h"
#include "../audio/DeckPlayer.h"

class AudioEngine;
class LibraryComponent;

/**
 * Ventana flotante no modal del Monitor de Rendimiento en vivo (~2 Hz).
 * Activa PerfMonitor en tiempo real al abrirse y lo apaga al cerrarse
 * para mantener costo cero cuando está cerrada.
 */
class PerfMonitorComponent : public juce::Component,
                             private juce::Timer,
                             private LanguageManager::Listener
{
public:
    PerfMonitorComponent(AudioEngine& audioEngine, LibraryComponent& library);
    ~PerfMonitorComponent() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void languageChanged() override;
    juce::String buildClipboardReport() const;
    void refreshTelemetry();

private:
    class MetricsTableBody;

    enum class AlertLevel : int
    {
        Idle = 0,
        Normal,
        Amber,
        Red
    };

    struct RowDisplayData
    {
        PerfMetricSnapshot snapshot;
        AlertLevel alert { AlertLevel::Idle };
        juce::String statusText;
    };

    void refreshLanguage();
    AlertLevel evaluateAlert(const PerfMetricSnapshot& s, juce::String& outStatus) const;

    AudioEngine& audioEngine;
    LibraryComponent& library;

    PerfSystemSnapshot currentSnapshot;
    double currentAudioCpuPct { 0.0 };
    double currentBufferBudgetUs { 11609.98 };
    double currentStems4MB { 0.0 };
    DeckPlayer::ActiveStemStage currentDeck1Stage { DeckPlayer::ActiveStemStage::Off };
    DeckPlayer::ActiveStemStage currentDeck2Stage { DeckPlayer::ActiveStemStage::Off };
    int currentDeck1Prog4Done { 0 }, currentDeck1Prog4Total { 0 };
    int currentDeck2Prog4Done { 0 }, currentDeck2Prog4Total { 0 };
    int currentScannerQueue { 0 };
    std::array<DeckPlayer::StemDiagSnapshot, 2> currentDeckDiag {};
    StemSeparationService::TelemetrySnapshot currentSpleeterTelemetry;
    std::vector<RowDisplayData> rows;

    std::unique_ptr<MetricsTableBody> tableBody;
    juce::Viewport tableViewport;

    DjButton resetPeaksBtn;
    DjButton copyReportBtn;
    int copyFeedbackTicks { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PerfMonitorComponent)
};
