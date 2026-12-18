#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "DjButton.h"
#include "../services/LanguageManager.h"
#include "../services/PerfMonitor.h"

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

    void refreshTelemetry();
    void refreshLanguage();
    AlertLevel evaluateAlert(const PerfMetricSnapshot& s, juce::String& outStatus) const;
    juce::String buildClipboardReport() const;

    AudioEngine& audioEngine;
    LibraryComponent& library;

    PerfSystemSnapshot currentSnapshot;
    double currentAudioCpuPct { 0.0 };
    double currentBufferBudgetUs { 11609.98 };
    double currentStems4MB { 0.0 };
    double currentStems2MB { 0.0 };
    int currentStemsQueue { 0 };
    int currentScannerQueue { 0 };
    std::vector<RowDisplayData> rows;

    std::unique_ptr<MetricsTableBody> tableBody;
    juce::Viewport tableViewport;

    DjButton resetPeaksBtn;
    DjButton copyReportBtn;
    int copyFeedbackTicks { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PerfMonitorComponent)
};
