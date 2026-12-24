#pragma once

#include "../audio/AudioEngine.h"
#include "../audio/AutomixTransitionEngine.h"
#include "../midi/MidiManager.h"
#include "../services/AutomixQueueLogic.h"
#include "TopBarComponent.h"
#include "DeckComponent.h"
#include "MixerComponent.h"
#include "LibraryComponent.h"
#include "FxPanelComponent.h"
#include "SamplerPanelComponent.h"
#include "ScrollingWaveform.h"
#include "Ddj200ConsoleComponent.h"
#include "UiTypeScale.h"
#include "../services/UpdateService.h"
#include "../services/QrCodeDjService.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>

class WelcomeModalComponent;
class UpdateNotificationComponent;
class QrCodeDjNotificationComponent;

class MainComponent : public juce::Component,
                      public juce::DragAndDropContainer,
                      public juce::Timer
{
public:
    MainComponent();
    ~MainComponent() override;

    void paint(juce::Graphics&) override;
    void resized() override;
    void timerCallback() override;

    // Keyboard DJ shortcuts
    bool keyPressed(const juce::KeyPress& key) override;

    void runLivePerfDiagnostic(const juce::File& outReportFile, std::function<void()> onDone);
    void runAutomixVisualSnapshotDiagnostic(const juce::File& outPngFile,
                                            std::function<void()> onDone,
                                            bool openCurvaMix = false);
    void runRecommendedDialogSnapshotDiagnostic(const juce::File& outPngFile, std::function<void()> onDone);
    void applyUiScaleFromSettings();
    void setSnapshotConsoleMode(TopBarComponent::LayoutMode mode, bool openCurvaMix);

private:
    AudioEngine audioEngine;
    MidiManager midiManager;

    // UI Structure matching DiscPro
    TopBarComponent topBar;
    FxPanelComponent fxPanel;
    SamplerPanelComponent samplerPanel;
    DeckComponent deck1;
    DeckComponent deck2;
    MixerComponent mixer;
    LibraryComponent library;
    ScrollingWaveform precisionWaves; // P48: vista ONDA (oculta por defecto)
    Ddj200ConsoleComponent ddj200Console; // Modo visual y funcional Pioneer DDJ-200
    class Ddj200SplitterBar : public juce::Component
    {
    public:
        Ddj200SplitterBar();
        void paint(juce::Graphics& g) override;
        void mouseEnter(const juce::MouseEvent&) override { hover = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override { hover = false; repaint(); }
        void mouseDown(const juce::MouseEvent& e) override { if (onMouseDown) onMouseDown(e); }
        void mouseDrag(const juce::MouseEvent& e) override { if (onMouseDrag) onMouseDrag(e); }
        void mouseUp(const juce::MouseEvent& e) override { if (onMouseUp) onMouseUp(e); }
        void mouseDoubleClick(const juce::MouseEvent&) override { if (onReset) onReset(); }

        std::function<void(const juce::MouseEvent&)> onMouseDown, onMouseDrag, onMouseUp;
        std::function<void()> onReset;
    private:
        bool hover { false };
    };
    Ddj200SplitterBar ddj200Splitter;
    float ddj200SplitRatio { 0.62f }; // proporción de altura asignada a la consola DDJ-200 (~46% consola / ~31% biblioteca)
    float ddj200DragStartRatio { 0.62f };
    int ddj200DragStartY { 0 };
    void saveDdj200SplitRatio();
    int wavesHeight { 0 }; // P76: alto de la franja ONDA, calculado una vez en resized()

    bool isFxPanelVisible { true };
    bool isSamplerPanelVisible { false };
    bool isWavesViewVisible { false };
    TopBarComponent::LayoutMode currentLayoutMode { TopBarComponent::LayoutMode::TwoDecks };
    ResponsiveProfile currentProfile { ResponsiveProfile::Expanded };
    bool hasInitializedProfile { false };
    EaseOutFloat fxHeightAnim;

    class AnimTimer : public juce::Timer
    {
    public:
        explicit AnimTimer(std::function<void()> cb) : callback(std::move(cb)) {}
        void timerCallback() override { if (callback) callback(); }
    private:
        std::function<void()> callback;
    };
    std::unique_ptr<AnimTimer> uiAnimTimer;
    void startUiAnimIfNeeded();

    void setLayoutMode(TopBarComponent::LayoutMode mode, bool persist = true);
    void loadLayoutModeFromSettings();

    // P82: instantánea del dispositivo de audio antes de seguir a una controladora.
    juce::String audioDeviceBeforeController;
    double audioRateBeforeController { 44100.0 };
    int audioBufferBeforeController { 512 };

    juce::Component::SafePointer<juce::DialogWindow> settingsWindow;
    juce::Component::SafePointer<juce::DialogWindow> gridWindow; // P16: editor de beat grid
    juce::Component::SafePointer<juce::DialogWindow> welcomeWindow; // P36: aviso de bienvenida
    juce::Component::SafePointer<juce::DialogWindow> perfMonitorWindow;
    juce::Component::SafePointer<juce::DialogWindow> recommendedWindow;
    std::unique_ptr<juce::TooltipWindow> tooltipWindow;

    // Automix orchestration state
    std::unique_ptr<AutomixTransitionEngine> automixEngine;
    std::vector<TrackItem> automixPlaylist;
    std::vector<AutomixTransitionRecipe> automixRecipes;
    std::vector<AutomixQueueLogic::PlayedHistoryEntry> automixPlayedHistory;
    int automixCurrentIndex { -1 };
    int automixPreloadedIndex { -1 };
    bool automixActive { false };
    bool automixAiMode { false };
    bool suppressAutomixLoadHook { false };
    juce::uint64 automixOnAirEntryId { 0 };
    juce::uint64 automixNextEntryId { 0 };
    int automixActiveDeck { 0 };
    bool smartAutomixBusy { false };

public:
    bool isAutomixActive() const { return automixActive; }

private:

    // Session playback history (to prevent repeating recently played tracks in AI Match / AutoMix)
    struct SessionTrackEntry
    {
        juce::String signature;
        juce::String displayLabel;
    };
    std::vector<SessionTrackEntry> recentSessionTracks;
    juce::String lastActiveSessionSignature;
    juce::String buildSessionTrackSignature(const juce::String& title,
                                            const juce::String& artist,
                                            const juce::File& file,
                                            const juce::String& videoId) const;
    void recordSessionTrackIfChanged(const juce::String& title,
                                     const juce::String& artist,
                                     const juce::File& file,
                                     const juce::String& videoId);
    juce::StringArray getRecentSessionTrackLabels(const juce::String& excludeSignature = {}) const;

    void toggleSamplerPanel(); // P78: alterna el panel de samplers (top bar + MIDI)
    int resolveIdleDeckIndex();
    void updateAudioOutputForController(); // P82: salida de audio según controladora MIDI conectada
    void startAutomix(const std::vector<TrackItem>& tracks,
                      const std::vector<AutomixTransitionRecipe>& recipes = {},
                      bool aiMode = false);
    bool loadNextValidAutomixTrack(int startIdx, int targetDeckIdx, int& outLoadedIdx);
    void stopAutomix(bool clearQueue = false);
    void onAutomixTransitionDone(int newActiveDeckIdx);
    void startSmartAutomix();
    void sortAutomixQueueManually();
    void startSmartAutomixFromBatch(const std::vector<TrackItem>& analyzedTracks, bool useAI);
    juce::String automixAiReadyMessage(size_t count) const;
    AutomixQueueLogic::AutomixQueueDeckState buildAutomixQueueDeckState();
    void reorderPendingForAutomixAi(bool allowPreloadFreeDeckIfEmpty);
    void handleAutomixQueueChanged(const std::vector<TrackItem>& newQueue,
                                   LibraryComponent::AutomixQueueChangeReason reason);
    void handleAutomixPendingAnalysisUpdated(const juce::File& file);
    void handleManualDeckLoaded(int deckIdx, const juce::File& file);
    void triggerAiMixNow();
    void openSettings(int targetTab = 0);
    void openPerfMonitor();
    void openRecommendedTracksDialog();
    void openGridEditor(int deckIndex);
    // P45 (Notion #21): editor de beat grid sobre cualquier DeckPlayer
    // (bandeja real o deck de previsualización del motor).
    void openGridEditorWindow(DeckPlayer& deck, int deckNumber,
                              std::function<void()> extraCleanup);
    void showWelcomeDialog();

    // Update notification (GitHub Releases, once per launch)
    std::unique_ptr<UpdateNotificationComponent> updateNotification;
    void scheduleUpdateCheck();
    // QRCodeDj: notificación de pedidos + integración biblioteca/playlist/AutoMix.
    std::unique_ptr<QrCodeDjNotificationComponent> qrNotification;
    void handleQrCodeDjEvent(const QrCodeDjService::Event& ev);
    // Pantalla completa por modo kiosco: mismo camino para F11 y para el boton.
    void toggleFullScreenMode();
    void parentHierarchyChanged() override;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
