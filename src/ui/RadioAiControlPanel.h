#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/AudioEngine.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"
#include <functional>

/**
 * Panel dedicado RADIO IA / YOUTUBE intercambiable con la onda vertical y AI MIX.
 * Permite pedidos en vivo, cambio de fuente en caliente (Local/YouTube), tamaño de lote,
 * acción al finalizar y auto-guardado opcional por género.
 */
class RadioAiControlPanel : public juce::Component,
                            public LanguageManager::Listener
{
public:
    explicit RadioAiControlPanel(AudioEngine& engine);
    ~RadioAiControlPanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void languageChanged() override;

    // Sincroniza estado visual desde settings.json / motor (sin feedback loop)
    void syncFromEngine();

    // Micro-indicador de progreso de lote YouTube (ej. "YT: 2 / 5" o estado)
    void setYoutubeStatus(int playedCount, int totalCount, bool active, const juce::String& statusText = {});
    juce::String getLiveRequestText() const;

    std::function<void(const juce::String& requestText)> onGenerateYoutubeRadio;
    std::function<void(AutomixSourceMode source)> onAutomixSourceChanged;
    std::function<void(int count)> onYoutubeCountChanged;
    std::function<void(AutomixAfterYoutubeAction action)> onAfterYoutubeBatchChanged;
    std::function<void(bool autoSave)> onAutoSaveYoutubeChanged;

private:
    void refreshLanguage();
    void updateSourceButtons(AutomixSourceMode source);
    void updateYtCountButtons(int count);
    void updateAfterYtButtons(AutomixAfterYoutubeAction action);
    void updateAutoSaveButton(bool enabled);

    AudioEngine& audioEngine;

    juce::Label titleLabel;
    juce::Label ytProgressLabel;

    juce::TextEditor requestEditor;
    DjButton generateBtn { "Generar" };
    DjButton clearRequestBtn { "✕" };

    juce::Label sourceLabel;
    DjButton sourceLocalBtn { "Local" };
    DjButton sourceYoutubeBtn { "YouTube" };

    juce::Label ytCountLabel;
    DjButton ytCount3Btn { "3" };
    DjButton ytCount5Btn { "5" };
    DjButton ytCount10Btn { "10" };
    DjButton ytCount20Btn { "20" };
    DjButton ytCountInfBtn { "∞" };

    juce::Label afterYtLabel;
    DjButton afterResumeLocalBtn { "Volver a Local" };
    DjButton afterKeepYtBtn { "Seguir en YT" };

    DjButton autoSaveToggleBtn { "Auto-guardar todos" };

    int lastSourceShown { -1 };
    int lastYtCountShown { -1 };
    int lastAfterYtShown { -1 };
    int lastAutoSaveShown { -1 };
    juce::String lastRequestSynced;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RadioAiControlPanel)
};
