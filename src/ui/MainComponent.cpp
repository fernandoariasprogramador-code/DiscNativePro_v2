#include "MainComponent.h"
#include "../audio/SamplerBank.h"
#include "MidiModalComponent.h"
#include "SettingsModalComponent.h"
#include "PerfMonitorComponent.h"
#include "GridEditorComponent.h"
#include "RecommendedTracksDialog.h"
#include "WelcomeModalComponent.h"
#include "CoverArtGenerator.h"
#include "../services/LanguageManager.h"
#include "../services/WaveformTheme.h"
#include "../services/AIService.h"
#include "../services/AutomixRecommendedService.h"
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include "../services/UsbDriveScanner.h"
#include "../services/YouTubeService.h"
#include "../services/YouTubeAudioDownloader.h"
#include "../services/PlaylistStore.h"
#include "../services/StemSeparationService.h"
#include "QrCodeDjNotificationComponent.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include <algorithm>
#include <cmath>
#include "UiPalette.h"
#include "UiTypeScale.h"
#include "AppFonts.h"

class UpdateNotificationComponent final : public juce::Component,
                                          private LanguageManager::Listener
{
public:
    UpdateNotificationComponent()
    {
        setVisible(false);
        setInterceptsMouseClicks(true, true);
        setMouseClickGrabsKeyboardFocus(false);
        titleLabel.setFont(juce::Font(juce::FontOptions(AppFonts::sansBold()).withHeight(UiType::heading)));
        versionLabel.setFont(juce::Font(juce::FontOptions(AppFonts::sansRegular()).withHeight(UiType::body)));
        statusLabel.setFont(juce::Font(juce::FontOptions(AppFonts::sansRegular()).withHeight(UiType::caption)));
        for (auto* label : { &titleLabel, &versionLabel, &statusLabel })
        {
            label->setBorderSize(juce::BorderSize<int>(0));
            label->setColour(juce::Label::textColourId, juce::Colour::fromRGB(200, 205, 215));
            addAndMakeVisible(*label);
        }
        titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
        statusLabel.setColour(juce::Label::textColourId, UiPalette::accentBright);

        for (auto* button : { &downloadButton, &laterButton, &closeButton })
        {
            button->setCornerRadius(6.0f);
            button->setFontSize(UiType::caption);
            button->setWantsKeyboardFocus(true);
            button->setCustomColours(juce::Colour::fromRGB(24, 26, 34),
                                     juce::Colour::fromRGB(200, 205, 215),
                                     UiPalette::accentBright,
                                     juce::Colour::fromRGB(24, 26, 34));
            addAndMakeVisible(*button);
        }
        downloadButton.setCustomColours(UiPalette::accentDim, juce::Colours::white,
                                        UiPalette::accentBright, UiPalette::accentDim);
        closeButton.setText(juce::String::fromUTF8("×"));
        closeButton.setFontSize(20.0f);
        downloadButton.setExplicitFocusOrder(1);
        laterButton.setExplicitFocusOrder(2);
        closeButton.setExplicitFocusOrder(3);
        downloadButton.onClick = [this] { startDownload(); };
        laterButton.onClick = [this] { dismiss(); };
        closeButton.onClick = [this] { dismiss(); };
        LanguageManager::getInstance().addListener(this);
        languageChanged();
    }

    ~UpdateNotificationComponent() override
    {
        LanguageManager::getInstance().removeListener(this);
    }

    void presentUpdate(const UpdateInfo& info)
    {
        if (dismissed || downloading)
            return;

        const bool newer = info.latestVersion.isNotEmpty()
            && UpdateService::isNewerVersion(info.latestVersion, UpdateService::getCurrentVersion());
        setVisible(newer);
        if (!newer)
            return;

        release = info;
        downloadFailed = false;
        languageChanged();
        toFront(false);
    }

    void clearAvailability()
    {
        if (!downloading)
            setVisible(false);
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(0.5f);
        g.setColour(juce::Colour::fromRGB(24, 26, 34));
        g.fillRoundedRectangle(bounds, 10.0f);
        g.setColour(UiPalette::accent.withAlpha(0.55f));
        g.drawRoundedRectangle(bounds, 10.0f, 1.0f);
    }

    void resized() override
    {
        titleLabel.setBounds(18, 16, getWidth() - 64, 20);
        closeButton.setBounds(getWidth() - 40, 10, 30, 30);
        versionLabel.setBounds(18, 42, getWidth() - 36, 20);
        statusLabel.setBounds(18, 66, getWidth() - 36, 24);
        auto actions = getLocalBounds().reduced(16).removeFromBottom(32);
        downloadButton.setBounds(actions.removeFromLeft(104));
        actions.removeFromLeft(8);
        laterButton.setBounds(actions);
    }

    bool keyPressed(const juce::KeyPress& key) override
    {
        if (key != juce::KeyPress::escapeKey)
            return false;
        dismiss();
        return true;
    }

private:
    class ActionButton final : public DjButton
    {
        void paintButton(juce::Graphics& g, bool highlighted, bool down) override
        {
            DjButton::paintButton(g, highlighted, down);
            if (hasKeyboardFocus(false))
            {
                g.setColour(UiPalette::accentBright);
                g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 5.0f, 1.5f);
            }
        }
    };

    void dismiss()
    {
        dismissed = true;
        setVisible(false);
    }

    void languageChanged() override
    {
        const auto title = LanguageManager::trUtf8("Nueva versión disponible", "New version available");
        titleLabel.setText(title, juce::dontSendNotification);
        setTitle(title);
        versionLabel.setText("DiscNativePro " + release.latestVersion, juce::dontSendNotification);
        const auto download = downloadFailed ? LanguageManager::trUtf8("Reintentar", "Retry")
                                             : LanguageManager::trUtf8("Descargar", "Download");
        const auto later = LanguageManager::trUtf8("Recordar más tarde", "Remind me later");
        downloadButton.setText(download);
        downloadButton.setTitle(download);
        laterButton.setText(later);
        laterButton.setTitle(later);
        closeButton.setTitle(LanguageManager::trUtf8("Cerrar y recordar más tarde", "Close and remind me later"));
        closeButton.setTooltip(closeButton.getTitle());
        const bool hasLink = release.downloadUrl.isNotEmpty() || release.pageUrl.isNotEmpty();
        downloadButton.setEnabled(!downloading && hasLink);
        juce::String status;
        if (downloading)
        {
            status = LanguageManager::trUtf8("Descargando…", "Downloading…");
            if (progress >= 0.0f)
                status += " " + juce::String(juce::roundToInt(progress * 100.0f)) + "%";
        }
        else if (downloadFailed)
            status = LanguageManager::trUtf8("No se pudo descargar. Podés reintentar.", "Download failed. Please try again.");
        else if (!hasLink)
            status = LanguageManager::trUtf8("Descarga no disponible.", "Download unavailable.");
        statusLabel.setText(status, juce::dontSendNotification);
    }

    void startDownload()
    {
        if (downloading || dismissed || !downloadButton.isEnabled())
            return;
        downloading = true;
        downloadFailed = false;
        progress = -1.0f;
        statusLabel.setTooltip({});
        languageChanged();
        juce::Component::SafePointer<UpdateNotificationComponent> safeThis(this);
        UpdateService::downloadAndOpenReleaseAsset(
            release.downloadUrl.isNotEmpty() ? release.downloadUrl : release.pageUrl,
            release.assetName,
            [safeThis](float value, const juce::String&)
            {
                if (safeThis == nullptr)
                    return;
                safeThis->progress = value;
                safeThis->languageChanged();
            },
            [safeThis](bool success, const juce::String& error, const juce::File& file)
            {
#if JUCE_WINDOWS
                if (success && file != juce::File()
                    && UpdateService::getInstallContext() == InstallContext::Kind::WinSetup)
                    UpdateService::setPendingInstallOnQuit(file.getFullPathName());
#else
                juce::ignoreUnused(file);
#endif
                if (safeThis == nullptr)
                    return;
                safeThis->downloading = false;
                if (success)
                {
                    safeThis->dismiss();
                    return;
                }
                safeThis->downloadFailed = true;
                safeThis->statusLabel.setTooltip(error);
                safeThis->languageChanged();
            });
    }

    juce::Label titleLabel, versionLabel, statusLabel;
    ActionButton downloadButton, laterButton, closeButton;
    UpdateInfo release;
    bool dismissed { false };
    bool downloading { false };
    bool downloadFailed { false };
    float progress { -1.0f };
};

namespace
{
// F12: alto de la fila decks+mixer en modo ONDA. Una sola constante porque
// libHeight y el recorte de la franja deben usar la misma base: si divergen,
// la fila KEY/BEAT GRID se come el déficit.
constexpr int kWaveDeckRowHeight = 300;

// P82: normaliza nombres para emparejar controladora MIDI ↔ dispositivo de audio
// sin depender de mayúsculas, espacios ni guiones ("DDJ-SB2" -> "ddjsb2").
juce::String normalizeDeviceToken(const juce::String& name)
{
    return name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789");
}
}

MainComponent::MainComponent()
    : midiManager(audioEngine),
      fxPanel(audioEngine.getMixer()),
      samplerPanel(audioEngine.getSampler(), audioEngine.getFormatManager(),
                   [this]() { return audioEngine.getSampleRate(); }),
      deck1(0, audioEngine.getDeck(0), audioEngine, UiPalette::deck1),
      deck2(1, audioEngine.getDeck(1), audioEngine, UiPalette::deck2),
      mixer(audioEngine),
      library(audioEngine.getFormatManager()),
      precisionWaves(audioEngine.getDeck(0), audioEngine.getDeck(1)),
      ddj200Console(audioEngine, midiManager)
{
    automixEngine = std::make_unique<AutomixTransitionEngine>(audioEngine);
    automixEngine->onTransitionComplete = [this](int newActiveDeckIdx) {
        onAutomixTransitionDone(newActiveDeckIdx);
    };
    automixEngine->onManualCrossfaderOverride = [this]() {
        // Ceder el control de ese fade puntual sin apagar la sesión global de Automix ni vaciar la cola
        if (automixActive)
        {
            library.setQueueMessage(LanguageManager::trUtf8(
                "Crossfader manual (Automix sigue activo)",
                "Manual crossfader (Automix remains active)"));
        }
    };
    tooltipWindow = std::make_unique<juce::TooltipWindow>(this, 700);
    // Inicialización pesada diferida a un tick del message loop: la ventana ya
    // está pintada cuando arranca el audio, así un dispositivo que tarde o se
    // cuelgue no deja la app sin ventana visible.
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Timer::callAfterDelay(0, [safeThis]() {
        if (safeThis == nullptr)
            return;

        // Start CoreAudio low-latency engine
        safeThis->audioEngine.initialise();

        // Start USB MIDI Manager
        safeThis->midiManager.initialise();

        // P82: aplicar también si ya había una controladora conectada al arrancar.
        safeThis->updateAudioOutputForController();

        // Migrar credenciales legacy (settings.json en claro) al almacén seguro del sistema
        AIService::migrateLegacySecrets();
        YouTubeService::migrateLegacySecret();
    });

    // Recording action (WAV export in ~/Music/DiscPro_Recordings/)
    topBar.onRecClicked = [this]() {
        juce::String outPath;
        bool isRec = audioEngine.toggleRecording(outPath);
        if (isRec)
        {
            topBar.setRecordingState(true, 0.0);
        }
        else
        {
            topBar.setRecordingState(false, 0.0);
            if (outPath.isNotEmpty())
            {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::InfoIcon,
                    LanguageManager::trUtf8("Grabación Guardada", "Recording Saved"),
                    LanguageManager::trUtf8("Sesión de mezcla guardada con éxito en:\n\n", "Mix session successfully saved to:\n\n") + outPath
                    + LanguageManager::trUtf8("\n\nPuedes abrir la carpeta desde Preferencias > General.", "\n\nYou can open the folder from Preferences > General."));
            }
        }
    };

    // FX Panel toggle (transición suave 165 ms ease-out)
    topBar.onFxClicked = [this]() {
        isFxPanelVisible = !isFxPanelVisible;
        topBar.setFxActive(isFxPanelVisible);
        if (isFxPanelVisible)
        {
            fxPanel.setVisible(true);
            fxHeightAnim.animateTo(static_cast<float>(fxPanel.getPreferredHeight()), 165);
        }
        else
        {
            fxHeightAnim.animateTo(0.0f, 165);
        }
        startUiAnimIfNeeded();
    };

    // Sampler Panel toggle (8 pads one-shot)
    topBar.onSmpClicked = [this]() { toggleSamplerPanel(); };

    // P48: vista de ondas de precision full-width + Pioneer DDJ-200
    topBar.onWavesClicked = [this]() {
        setLayoutMode(isWavesViewVisible ? TopBarComponent::LayoutMode::TwoDecks
                                         : TopBarComponent::LayoutMode::Waves);
    };
    topBar.onLayoutModeChanged = [this](TopBarComponent::LayoutMode mode) {
        setLayoutMode(mode);
    };
    topBar.onUiScaleChanged = [this](int) {
        applyUiScaleFromSettings();
    };

    // Fullscreen toggle: mismo comportamiento que F11 (modo kiosco, que es el
    // que tapa la barra de tareas). Antes el boton usaba DocumentWindow::
    // setFullScreen() y por eso no se comportaba igual que la tecla.
    topBar.onFullscreenClicked = [this]() { toggleFullScreenMode(); };

    // Preferences modal
    topBar.onSettingsClicked = [this]() {
        openSettings(0);
    };

    // Performance monitor (non-modal)
    topBar.onPerfClicked = [this]() {
        openPerfMonitor();
    };

    addChildComponent(fxPanel);
    fxPanel.setVisible(isFxPanelVisible);
    fxHeightAnim.snap(isFxPanelVisible ? static_cast<float>(fxPanel.getPreferredHeight()) : 0.0f);
    fxPanel.onExpandedChanged = [this]() {
        if (isFxPanelVisible)
            fxHeightAnim.animateTo(static_cast<float>(fxPanel.getPreferredHeight()), 165);
        startUiAnimIfNeeded();
    };
    topBar.setFxActive(isFxPanelVisible);
    addChildComponent(samplerPanel);
    samplerPanel.setVisible(isSamplerPanelVisible);
    topBar.setSmpActive(isSamplerPanelVisible);
    addChildComponent(precisionWaves);
    precisionWaves.setVisible(isWavesViewVisible);
    addChildComponent(ddj200Console);
    ddj200Console.setVisible(false);
    addChildComponent(ddj200Splitter);
    ddj200Splitter.setVisible(false);
    ddj200Splitter.onMouseDown = [this](const juce::MouseEvent& e) {
        ddj200DragStartRatio = ddj200SplitRatio;
        ddj200DragStartY = e.getScreenY();
    };
    ddj200Splitter.onMouseDrag = [this](const juce::MouseEvent& e) {
        const int bottomExtras = (isFxPanelVisible ? 54 : 0) + (isSamplerPanelVisible ? 76 : 0);
        const float avail = static_cast<float>(juce::jmax(300, getHeight() - 40 - bottomExtras - 8));
        const float delta = static_cast<float>(e.getScreenY() - ddj200DragStartY) / avail;
        ddj200SplitRatio = juce::jlimit(0.32f, 0.72f, ddj200DragStartRatio + delta);
        resized();
    };
    ddj200Splitter.onMouseUp = [this](const juce::MouseEvent&) {
        saveDdj200SplitRatio();
    };
    ddj200Splitter.onReset = [this]() {
        ddj200SplitRatio = 0.45f;
        saveDdj200SplitRatio();
        resized();
    };
    topBar.setLayoutMode(currentLayoutMode);
    addAndMakeVisible(topBar);
    addAndMakeVisible(deck1);
    addAndMakeVisible(mixer);
    addAndMakeVisible(deck2);

    ddj200Console.onLoadAudioFile = [this](int deckIdx, const juce::File& file) {
        if (deckIdx == 0) deck1.loadAudioFile(file);
        else              deck2.loadAudioFile(file);
    };
    ddj200Console.onLoadYouTubeVideo = [this](int deckIdx, const YouTubeSearchResult& video) {
        if (deckIdx == 0) deck1.loadYouTubeVideo(video);
        else              deck2.loadYouTubeVideo(video);
    };
    ddj200Console.onTogglePlayPause = [this](int deckIdx) {
        if (deckIdx == 0) deck1.togglePlayPause();
        else              deck2.togglePlayPause();
    };
    ddj200Console.onTriggerCue = [this](int deckIdx) {
        if (deckIdx == 0) deck1.triggerCue();
        else              deck2.triggerCue();
    };
    ddj200Console.onEditGrid = [this](int deckIdx) {
        openGridEditor(deckIdx);
    };

    // Connect Library load to Decks
    library.resolveIdleDeck = [this]() {
        return resolveIdleDeckIndex();
    };
    library.onLoadTrack = [this](int deckIndex, const juce::File& file) {
        if (deckIndex == 0)
            deck1.loadAudioFile(file);
        else
            deck2.loadAudioFile(file);
    };

    // Synchronize detected Deck BPM/Key back to Library and Automix queue
    deck1.onFileLoaded = [this](const juce::File& file, double detectedBpm) {
        library.updateTrackBpm(file, detectedBpm);
        library.updateTrackKey(file, deck1.getTrackKey());
        if (automixActive && !suppressAutomixLoadHook)
            handleManualDeckLoaded(0, file);
    };
    deck2.onFileLoaded = [this](const juce::File& file, double detectedBpm) {
        library.updateTrackBpm(file, detectedBpm);
        library.updateTrackKey(file, deck2.getTrackKey());
        if (automixActive && !suppressAutomixLoadHook)
            handleManualDeckLoaded(1, file);
    };

    // P16: editor de beat grid por deck
    deck1.onEditGrid = [this](int deckIndex) { openGridEditor(deckIndex); };
    deck2.onEditGrid = [this](int deckIndex) { openGridEditor(deckIndex); };

    auto notifyMixStructureChange = [this]() {
        if (automixEngine != nullptr)
            automixEngine->notifyMixWindowOrOverrideChanged();
        deck1.repaint();
        deck2.repaint();
    };
    deck1.onMixOutEdited = notifyMixStructureChange;
    deck2.onMixOutEdited = notifyMixStructureChange;
    ddj200Console.onMixOutEdited = notifyMixStructureChange;

    auto wireAiMixPanel = [this, notifyMixStructureChange](AiMixControlPanel& panel) {
        panel.onMixWindowChanged = notifyMixStructureChange;
        panel.onTransitionDurationChanged = notifyMixStructureChange;
        panel.onMixNowClicked = [this]() { triggerAiMixNow(); };
    };
    wireAiMixPanel(mixer.getAiMixPanel());
    wireAiMixPanel(ddj200Console.getAiMixPanel());

    // P45 (Notion #21): clic derecho en biblioteca → editar BPM/beat grid
    // sin pasar por la bandeja (deck de previsualización del motor).
    library.onEditTrackGrid = [this](const juce::File& file) {
        // Ya cargada en una bandeja: editor de esa bandeja, sin recargar.
        if (deck1.getCurrentFile() == file)
        {
            openGridEditor(0);
            return;
        }
        if (deck2.getCurrentFile() == file)
        {
            openGridEditor(1);
            return;
        }
        // Sin cargar: deck de previsualización (no toca bandejas visibles).
        auto& pv = audioEngine.getPreviewDeck();
        if (!pv.loadFile(file))
            return; // loadFile ya reporta su propio error de formato/lectura
        audioEngine.setPreviewActive(true);
        openGridEditorWindow(pv, -1, [this]() {
            audioEngine.getPreviewDeck().stop();
            audioEngine.setPreviewActive(false);
        });
    };

    library.onLoadYouTubeTrack = [this](int deckIndex, const YouTubeSearchResult& video) {
        if (deckIndex == 0)
            deck1.loadYouTubeVideo(video);
        else
            deck2.loadYouTubeVideo(video);
        // P78: re-enfocar el buscador tras cada carga para la siguiente búsqueda.
        library.refocusYouTubeSearch();
    };

    library.onStartAutomix = [this](const std::vector<TrackItem>& tracks) {
        startAutomix(tracks);
    };
    library.onStopAutomix = [this]() {
        stopAutomix(false);
    };
    library.onSmartAutomix = [this]() {
        startSmartAutomix();
    };
    library.onSortAutomixQueue = [this]() {
        sortAutomixQueueManually();
    };
    library.onRecommendedAutomix = [this]() {
        openRecommendedTracksDialog();
    };
    library.onAutomixTracksReady = [this](const std::vector<TrackItem>& analyzedTracks, bool useAI) {
        startSmartAutomixFromBatch(analyzedTracks, useAI);
    };
    library.onAutomixQueueChanged = [this](const std::vector<TrackItem>& newQueue,
                                           LibraryComponent::AutomixQueueChangeReason reason) {
        handleAutomixQueueChanged(newQueue, reason);
    };
    library.onAutomixPendingAnalysisUpdated = [this](const juce::File& file) {
        handleAutomixPendingAnalysisUpdated(file);
    };
    library.onOpenSettings = [this](int targetTab) {
        openSettings(targetTab);
    };

    // Connect MIDI hardware browser and deck loader
    // P82: cada (re)conexión MIDI decide qué salida de audio usar.
    midiManager.onDevicesChanged = [this]() { updateAudioOutputForController(); };
    midiManager.onToggleSampler = [this]() { toggleSamplerPanel(); };
    midiManager.onSamplerPad = [this](int slot) {
        if (slot >= 0 && slot < SamplerBank::numSlots)
            audioEngine.getSampler().trigger(slot);
    };
    midiManager.onBrowseRotate = [this](int delta) {
        library.navigateBrowser(delta);
    };
    midiManager.onBrowseClick = [this]() {
        library.handleBrowseClick();
    };
    midiManager.onLoadTrack = [this](int deckIndex) {
        library.loadSelectedTrack(deckIndex);
    };
    midiManager.onPlayPause = [this](int deckIndex) {
        if (deckIndex == 0)
            deck1.togglePlayPause();
        else
            deck2.togglePlayPause();
    };
    midiManager.onCue = [this](int deckIndex) {
        if (deckIndex == 0)
            deck1.triggerCue();
        else
            deck2.triggerCue();
    };
    // P27: feedback LED — el follower de MidiManager consulta este proveedor.
    midiManager.setLedStateProvider([this](const juce::String& actionId) {
        const int d = actionId.contains("_d2") ? 1 : 0;
        auto& deck = audioEngine.getDeck(d);
        if (actionId.startsWith("deck") && actionId.contains("_play"))
            return deck.isPlaying();
        if (actionId.startsWith("deck") && actionId.contains("_cue"))
            return deck.isLoaded() && !deck.isPlaying();
        if (actionId.startsWith("deck") && actionId.contains("_sync"))
        {
            auto& other = audioEngine.getDeck(d == 0 ? 1 : 0);
            return deck.isLoaded() && other.isLoaded() && deck.getBpm() > 0.0 && other.getBpm() > 0.0
                && std::abs(AudioEngine::normalizeBpmTo(other.getBpm(), deck.getBpm()) - deck.getBpm()) < 0.08;
        }
        if (actionId == "mixer_cue_master")
            return audioEngine.getMixer().getCueMix() >= 0.25f;
        if (actionId == "mixer_transition_fx")
            return audioEngine.getMixer().isTransitionFxEnabled();
        if (actionId.startsWith("mixer_cue"))
            return audioEngine.getMixer().getChannel(d).isCue();
        if (actionId.contains("_range"))
            return deck.isKeylock();
        if (actionId.contains("_slip"))
            return deck.isSlipEnabled();
        if (actionId.contains("_hotcue"))
        {
            const int idx = actionId.fromFirstOccurrenceOf("hotcue", false, false)
                                 .upToFirstOccurrenceOf("_d", false, false).getIntValue() - 1;
            return deck.hasHotCue(juce::jlimit(0, DeckPlayer::numHotCues - 1, idx));
        }
        if (actionId.contains("_stems_active"))
            return deck.isStemsMasterActive();
        return false;
    });

    midiManager.onTransitionFxToggle = [this]() { ddj200Console.toggleTransitionFx(); };
    midiManager.onPhraseSync = [this]() { ddj200Console.triggerPhraseSync(); };
    midiManager.onHeadphoneMasterCueToggle = [this]() { ddj200Console.toggleHeadphoneMasterCue(); };
    midiManager.onPadModeCycle = [this](int deckIdx) { ddj200Console.cyclePadMode(deckIdx); };
    midiManager.onAiHookToggle = [this]() { ddj200Console.toggleAiHook(); };
    midiManager.onShiftChanged = [this](bool held) { ddj200Console.setHardwareShiftHeld(held); };
    midiManager.onPadAction = [this](int deckIdx, int padIdx, bool shifted, bool isNoteOn) {
        if (currentLayoutMode == TopBarComponent::LayoutMode::Ddj200)
        {
            ddj200Console.handleHardwarePad(deckIdx, padIdx, shifted, isNoteOn);
            return;
        }
        if (!isNoteOn || padIdx < 0 || padIdx >= DeckPlayer::numHotCues)
            return;
        auto& d = audioEngine.getDeck(deckIdx);
        if (shifted) d.clearHotCue(padIdx);
        else if (d.hasHotCue(padIdx)) d.jumpToHotCue(padIdx);
        else d.setHotCue(padIdx, d.getPosition());
    };
    // P15: performance (beat jump / loop roll / slip) via los decks de UI,
    // así el MIDI usa el mismo size selector que la pantalla.
    midiManager.onPerformanceAction = [this](int deckIndex, const juce::String& action) {
        auto& dc = (deckIndex == 0) ? deck1 : deck2;
        if (action == "jump_back")          dc.beatJump(-1);
        else if (action == "jump_fwd")      dc.beatJump(1);
        else if (action == "roll_start")    dc.startRoll();
        else if (action == "roll_release")  dc.releaseRoll();
        else if (action == "slip")          dc.toggleSlip();
    };

    addAndMakeVisible(library);
    updateNotification = std::make_unique<UpdateNotificationComponent>();
    addChildComponent(*updateNotification);

    qrNotification = std::make_unique<QrCodeDjNotificationComponent>();
    addChildComponent(*qrNotification);

    QrCodeDjService::getInstance().setListener(
        [safeThis](const QrCodeDjService::Event& ev) {
            if (safeThis != nullptr)
                safeThis->handleQrCodeDjEvent(ev);
        });
    QrCodeDjService::getInstance().start();

    setWantsKeyboardFocus(true);
    loadLayoutModeFromSettings();
    startTimerHz(30); // 30Hz for smooth crossfader and video mixing
    setSize(1360, 860);

    scheduleUpdateCheck();

    // P36: aviso de bienvenida en el primer arranque. Es una ventana propia
    // (no modal bloqueante): la app se puede seguir usando mientras esta abierta.
    juce::Timer::callAfterDelay(900, [safeThis]() {
        if (safeThis == nullptr)
            return;
        if (WelcomeModalComponent::shouldShowOnStartup())
            safeThis->showWelcomeDialog();
    });
}

MainComponent::~MainComponent()
{
    if (perfMonitorWindow != nullptr)
    {
        delete perfMonitorWindow.getComponent();
        perfMonitorWindow = nullptr;
    }
    if (recommendedWindow != nullptr)
    {
        delete recommendedWindow.getComponent();
        recommendedWindow = nullptr;
    }
    QrCodeDjService::getInstance().setListener(nullptr);
    QrCodeDjService::getInstance().stop();
    if (automixEngine != nullptr)
        automixEngine->stop();
    stopTimer();
    audioEngine.shutdown();
    CoverArtGenerator::clearCache();
}

void MainComponent::handleQrCodeDjEvent(const QrCodeDjService::Event& ev)
{
    if (ev.type == QrCodeDjService::Event::Type::TokenRejected)
    {
        qrNotification->showTokenRejected();
        return;
    }

    if (ev.type == QrCodeDjService::Event::Type::StatusChanged)
    {
        if (ev.state == "failed")
        {
            qrNotification->showFailure(ev.title, ev.error);
            return;
        }
        juce::String title;
        if (ev.state == "queued")
            title = LanguageManager::trUtf8("Pedido recibido", "Request received");
        else if (ev.state == "searching")
            title = LanguageManager::trUtf8("Buscando la canción…", "Searching for the song…");
        else if (ev.state == "downloading")
            title = LanguageManager::trUtf8("Descargando…", "Downloading…");
        else if (ev.state == "added")
            title = LanguageManager::trUtf8("Pedido listo", "Request ready");
        else
            return;
        juce::String detail = ev.title;
        if (ev.state == "downloading" && ev.progress >= 0)
            detail += " — " + juce::String(ev.progress) + " %";
        qrNotification->showStatus(title, detail, ev.progress);
        return;
    }

    if (ev.type != QrCodeDjService::Event::Type::DownloadReady)
        return;

    // Integración en el hilo de mensajes: biblioteca → playlist → AutoMix.
    auto item = library.addTrack(ev.file, "Descargas",
                                 YouTubeService::getDownloadsFolder().getFullPathName(), false);
    if (item.file == juce::File())
    {
        for (const auto& t : library.allLocalTrackItems())
            if (t.file == ev.file)
            {
                item = t;
                break;
            }
    }

    bool ok = item.file != juce::File();
    juce::String error;
    if (!ok)
    {
        error = LanguageManager::trUtf8("El archivo no entró en la biblioteca",
                                        "The file could not be added to the library");
    }
    else
    {
        auto& store = PlaylistStore::getInstance();
        juce::String playlistId;
        for (const auto& p : store.getPlaylists())
        {
            if (p.name == "Pedidos QRCodeDj")
            {
                playlistId = p.id;
                break;
            }
        }
        if (playlistId.isEmpty())
        {
            store.createPlaylist("Pedidos QRCodeDj");
            for (const auto& p : store.getPlaylists())
            {
                if (p.name == "Pedidos QRCodeDj")
                {
                    playlistId = p.id;
                    break;
                }
            }
        }
        if (playlistId.isNotEmpty())
        {
            store.addTrack(playlistId, ev.file.getFullPathName());
            library.refreshPlaylists();
        }

        library.addToAutomixQueue({ item });
    }

    QrCodeDjService::getInstance().notifyIntegrationDone(ev.requestId, ok, error);
    if (ok)
        qrNotification->showTrackReady(ev.title, ev.artist);
    else
        qrNotification->showFailure(ev.title, error);
}

void MainComponent::updateAudioOutputForController()
{
    auto& dm = audioEngine.getDeviceManager();

    // Restauración común a los dos caminos (toggle apagado / sin controladora).
    auto restorePreviousDevice = [this, &dm]() {
        if (audioDeviceBeforeController.isEmpty())
            return;

        auto setup = dm.getAudioDeviceSetup();
        setup.outputDeviceName = audioDeviceBeforeController;
        setup.sampleRate = audioRateBeforeController;
        setup.bufferSize = audioBufferBeforeController;
        dm.setAudioDeviceSetup(setup, false);
        juce::Logger::writeToLog("P82: salida de audio restaurada a " + audioDeviceBeforeController);
        audioDeviceBeforeController.clear();
    };

    // Toggle OFF (default): nunca se toma el dispositivo de la controladora.
    if (!YouTubeService::isFollowControllerAudioEnabled())
    {
        restorePreviousDevice();
        return;
    }

    const auto& devices = midiManager.getConnectedDevices();

    // Sin controladora: devolver el dispositivo que había antes.
    if (devices.isEmpty())
    {
        restorePreviousDevice();
        return;
    }

    // Primera conexión: instantánea del dispositivo en uso antes de cambiarlo.
    if (audioDeviceBeforeController.isEmpty())
    {
        const auto current = dm.getAudioDeviceSetup();
        audioDeviceBeforeController = current.outputDeviceName;
        audioRateBeforeController = current.sampleRate;
        audioBufferBeforeController = current.bufferSize;
    }

    // Emparejamiento por nombre normalizado: "DDJ-SB2" -> "ddjsb2" cabe en
    // "DDJ-SB2 Audio" -> "ddjsb2audio".
    for (const auto& midiName : devices)
    {
        const juce::String token = normalizeDeviceToken(midiName);
        if (token.isEmpty())
            continue;

        for (auto* type : dm.getAvailableDeviceTypes())
        {
            for (const auto& audioName : type->getDeviceNames(false))
            {
                if (!normalizeDeviceToken(audioName).contains(token))
                    continue;

                // Ya está activo (p.ej. el arranque vuelve a llamar tras el callback):
                // no reabrir el dispositivo ni perder la instantánea guardada.
                if (dm.getAudioDeviceSetup().outputDeviceName == audioName)
                {
                    juce::Logger::writeToLog("P82: salida de audio ya en " + audioName);
                    return;
                }

                auto setup = dm.getAudioDeviceSetup();
                setup.outputDeviceName = audioName;
                setup.sampleRate = audioRateBeforeController;
                setup.bufferSize = audioBufferBeforeController;
                // outputChannels se conserva del setup actual (p.ej. salidas 3-4 del DDJ).
                dm.setAudioDeviceSetup(setup, false);
                juce::Logger::writeToLog("P82: salida de audio -> " + audioName
                                         + " (MIDI: " + midiName + ")");
                return;
            }
        }
    }

    // Ningún dispositivo de audio coincide: no se aplicó ningún cambio, así que
    // se descarta la instantánea para no restaurar algo innecesario después.
    audioDeviceBeforeController.clear();
}

void MainComponent::timerCallback()
{
    if (audioEngine.isRecording())
    {
        topBar.setRecordingState(true, audioEngine.getRecordingDuration());
    }

    // Video volume mixing: sync channel faders and crossfader to YouTube video players
    if (deck1.isVideoModeActive())
    {
        float ch1Fader = audioEngine.getMixer().getChannel(0).volumeFader.load();
        float xfader = audioEngine.getMixer().getCrossfader();
        float xfaderGain1 = (xfader <= 0.0f) ? 1.0f : (1.0f - xfader);
        float masterVol = audioEngine.getMixer().getMasterVolume();
        deck1.setVideoVolume(juce::jlimit(0.0f, 1.0f, ch1Fader * xfaderGain1 * masterVol));
    }
    if (deck2.isVideoModeActive())
    {
        float ch2Fader = audioEngine.getMixer().getChannel(1).volumeFader.load();
        float xfader = audioEngine.getMixer().getCrossfader();
        float xfaderGain2 = (xfader >= 0.0f) ? 1.0f : (1.0f + xfader);
        float masterVol = audioEngine.getMixer().getMasterVolume();
        deck2.setVideoVolume(juce::jlimit(0.0f, 1.0f, ch2Fader * xfaderGain2 * masterVol));
    }

    // Periodically update active track context for AI Match (~0.5s interval)
    static int aiContextTick = 0;
    if (++aiContextTick >= 15)
    {
        aiContextTick = 0;
        CurrentTrackContext ctx;
        float xfader = audioEngine.getMixer().getCrossfader();
        bool d1Playing = deck1.isPlaying() || deck1.isVideoPlayingActive();
        bool d2Playing = deck2.isPlaying() || deck2.isVideoPlayingActive();

        int activeDeckIdx = 0;
        if (d2Playing && !d1Playing)
            activeDeckIdx = 1;
        else if (d1Playing && !d2Playing)
            activeDeckIdx = 0;
        else
            activeDeckIdx = (xfader > 0.0f) ? 1 : 0;

        auto& activeDeckComp = (activeDeckIdx == 0) ? deck1 : deck2;
        if (activeDeckComp.isLoaded())
        {
            const juce::File playingFile = audioEngine.getDeck(activeDeckIdx).getCurrentFile();
            ctx.activeDeck = activeDeckIdx;
            ctx.title = activeDeckComp.getTrackTitle();
            ctx.artist = activeDeckComp.getTrackArtist();
            ctx.bpm = activeDeckComp.getBpm();
            ctx.key = activeDeckComp.getTrackKey();
            ctx.isVideo = activeDeckComp.isVideoModeActive();
            ctx.videoId = activeDeckComp.getVideoId();
            ctx.energyIntent = AIService::getSessionEnergyIntent();

            if (d1Playing || d2Playing)
                recordSessionTrackIfChanged(ctx.title, ctx.artist, playingFile, ctx.videoId);

            const auto curSig = buildSessionTrackSignature(ctx.title, ctx.artist, playingFile, ctx.videoId);
            ctx.recentTracks = getRecentSessionTrackLabels(curSig);
            library.updateActiveTrackContext(ctx);
        }
    }

    StemSeparationService::setAudioPlaybackActive(
        audioEngine.getDeck(0).isPlaying() || audioEngine.getDeck(1).isPlaying());

    if (!automixActive || automixEngine == nullptr)
        return;

    automixEngine->update();

    // Si solo quedaba 1 pista sonando y alcanzó su fin natural, limpiar saliente en IA y dejar Automix armado en espera.
    const auto& activeDeckPlayer = audioEngine.getDeck(automixActiveDeck);
    const double activeDur = activeDeckPlayer.getLengthInSeconds();
    const bool soloTrackReachedEnd = activeDeckPlayer.isLoaded()
                                     && !activeDeckPlayer.isPlaying()
                                     && activeDur > 0.0
                                     && activeDeckPlayer.getPosition() >= activeDur - 0.15;
    if (automixPreloadedIndex < 0
        && !automixEngine->isTransitioning()
        && soloTrackReachedEnd
        && (automixOnAirEntryId != 0 || automixCurrentIndex >= 0 || !automixEngine->isStandby()))
    {
        const auto outFile = activeDeckPlayer.getCurrentFile();
        AutomixQueueLogic::AutomixQueueNode fallbackMeta;
        fallbackMeta.queueEntryId = automixOnAirEntryId;
        fallbackMeta.file = outFile;
        fallbackMeta.bpm = (activeDeckPlayer.getOriginalBpm() >= 20.0)
                               ? activeDeckPlayer.getOriginalBpm()
                               : activeDeckPlayer.getBpm();
        const auto& outComp = (automixActiveDeck == 0) ? deck1 : deck2;
        fallbackMeta.title = outComp.getTrackTitle();
        fallbackMeta.artist = outComp.getTrackArtist();
        fallbackMeta.key = outComp.getTrackKey();

        automixRecipes.resize(automixPlaylist.size());
        std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
        nodes.reserve(automixPlaylist.size());
        for (size_t i = 0; i < automixPlaylist.size(); ++i)
        {
            AutomixQueueLogic::AutomixQueueNode n;
            n.queueEntryId = automixPlaylist[i].queueEntryId;
            n.originalIndex = i;
            n.file = automixPlaylist[i].file;
            n.title = automixPlaylist[i].title;
            n.artist = automixPlaylist[i].artist;
            n.bpm = automixPlaylist[i].bpm;
            n.key = automixPlaylist[i].key;
            nodes.push_back(std::move(n));
        }

        if (AutomixQueueLogic::archivePlayedEntry(nodes, automixPlayedHistory,
                                                  automixOnAirEntryId, outFile,
                                                  0, {}, &fallbackMeta))
        {
            std::vector<TrackItem> kept;
            std::vector<AutomixTransitionRecipe> keptRecs;
            kept.reserve(nodes.size());
            keptRecs.reserve(nodes.size());
            for (const auto& n : nodes)
            {
                kept.push_back(automixPlaylist[n.originalIndex]);
                if (n.originalIndex < automixRecipes.size())
                    keptRecs.push_back(automixRecipes[n.originalIndex]);
            }
            automixPlaylist = std::move(kept);
            automixRecipes = std::move(keptRecs);
        }

        automixOnAirEntryId = 0;
        automixCurrentIndex = -1;
        automixPreloadedIndex = -1;
        automixNextEntryId = 0;
        automixEngine->setArmedStandby(automixActiveDeck);

        const juce::String standbyMsg = automixPlaylist.empty()
            ? LanguageManager::trUtf8("AutoMix activo · agrega pistas", "AutoMix active · add tracks")
            : automixAiReadyMessage(automixPlaylist.size());
        library.syncAutomixQueueSilently(automixPlaylist, -1, -1, standbyMsg);
    }
}

bool MainComponent::keyPressed(const juce::KeyPress& key)
{
    // Pantalla completa: F11 y el boton de la barra usan el mismo camino.
    if (key.getKeyCode() == juce::KeyPress::F11Key)
    {
        toggleFullScreenMode();
        return true;
    }

    if (key.getKeyCode() == juce::KeyPress::escapeKey)
    {
        if (juce::Desktop::getInstance().getKioskModeComponent() != nullptr)
        {
            juce::Desktop::getInstance().setKioskModeComponent (nullptr);
            return true;
        }
    }
    // Recording toggle shortcut: Cmd+R (macOS) / Ctrl+R (Windows/Linux)
    if (key.getModifiers().isCommandDown() && (key.getKeyCode() == 'r' || key.getKeyCode() == 'R'))
    {
        if (topBar.onRecClicked)
            topBar.onRecClicked();
        return true;
    }

    auto text = key.getTextDescription().toLowerCase();
    char c = (text.length() == 1) ? static_cast<char>(text[0]) : '\0';

    // Deck 1 Shortcuts
    if (c == 'q')
    {
        deck1.togglePlayPause();
        return true;
    }
    if (c == 'w')
    {
        deck1.triggerCue();
        return true;
    }

    // Deck 2 Shortcuts
    if (c == 'p')
    {
        deck2.togglePlayPause();
        return true;
    }
    if (c == 'o')
    {
        deck2.triggerCue();
        return true;
    }

    // Crossfader Shortcuts
    if (c == 'x') { audioEngine.setCrossfader(-1.0f); return true; }
    if (c == 'c') { audioEngine.setCrossfader(0.0f); return true; }
    if (c == 'v') { audioEngine.setCrossfader(1.0f); return true; }

    return false;
}

void MainComponent::paint(juce::Graphics& g)
{
    // DiscPro #0c0d10 dark theme
    g.fillAll(juce::Colour::fromRGB(12, 13, 16));
}

MainComponent::Ddj200SplitterBar::Ddj200SplitterBar()
{
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
}

void MainComponent::Ddj200SplitterBar::paint(juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat();
    g.setColour(juce::Colour::fromRGB(16, 18, 24));
    g.fillRect(b);

    const bool active = hover || isMouseButtonDown();
    g.setColour(active ? UiPalette::accentBright.withAlpha(0.55f) : juce::Colour::fromRGB(40, 45, 58));
    g.drawHorizontalLine(static_cast<int>(b.getCentreY()), b.getX() + 8.0f, b.getRight() - 8.0f);

    // Grip pill central
    const auto pill = juce::Rectangle<float>(b.getCentreX() - 22.0f, b.getCentreY() - 2.0f, 44.0f, 4.0f);
    g.setColour(active ? UiPalette::accentBright : juce::Colour::fromRGB(92, 100, 118));
    g.fillRoundedRectangle(pill, 2.0f);
}

void MainComponent::saveDdj200SplitRatio()
{
    auto file = AudioEngine::getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());
    if (auto* obj = json.getDynamicObject())
        obj->setProperty("ui.ddj200SplitRatio", static_cast<double>(ddj200SplitRatio));
    file.replaceWithText(juce::JSON::toString(json));
}

void MainComponent::setLayoutMode(TopBarComponent::LayoutMode mode, bool persist)
{
    currentLayoutMode = mode;
    isWavesViewVisible = (mode == TopBarComponent::LayoutMode::Waves);
    const bool isDdj200 = (mode == TopBarComponent::LayoutMode::Ddj200);

    topBar.setLayoutMode(mode);
    precisionWaves.setVisible(isWavesViewVisible);
    ddj200Console.setVisible(isDdj200);
    ddj200Splitter.setVisible(isDdj200);

    deck1.setVisible(!isDdj200);
    mixer.setVisible(!isDdj200);
    deck2.setVisible(!isDdj200);

    if (!isDdj200)
    {
        mixer.setOndaMode(isWavesViewVisible);
        deck1.setOndaMode(isWavesViewVisible);
        deck2.setOndaMode(isWavesViewVisible);
    }

    if (persist)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());
        if (auto* obj = json.getDynamicObject())
        {
            juce::String val = "2decks";
            if (mode == TopBarComponent::LayoutMode::Waves)       val = "waves";
            else if (mode == TopBarComponent::LayoutMode::Ddj200) val = "ddj200";
            obj->setProperty("ui.layoutMode", val);
        }
        file.replaceWithText(juce::JSON::toString(json));
    }

    resized();
}

void MainComponent::loadLayoutModeFromSettings()
{
    auto file = AudioEngine::getSettingsFile();
    if (!file.existsAsFile())
        return;
    auto json = juce::JSON::parse(file);
    if (!json.isObject())
        return;
    if (json.hasProperty("ui.ddj200SplitRatio"))
        ddj200SplitRatio = juce::jlimit(0.32f, 0.72f, static_cast<float>(static_cast<double>(json["ui.ddj200SplitRatio"])));
    if (!json.hasProperty("ui.layoutMode"))
        return;
    const juce::String modeStr = json["ui.layoutMode"].toString().toLowerCase();
    if (modeStr == "waves")
        setLayoutMode(TopBarComponent::LayoutMode::Waves, false);
    else if (modeStr == "ddj200")
        setLayoutMode(TopBarComponent::LayoutMode::Ddj200, false);
    else
        setLayoutMode(TopBarComponent::LayoutMode::TwoDecks, false);
}

void MainComponent::startUiAnimIfNeeded()
{
    if (uiAnimTimer == nullptr)
    {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        uiAnimTimer = std::make_unique<AnimTimer>([safeThis]() {
            if (safeThis == nullptr)
                return;
            if (!safeThis->fxHeightAnim.step())
            {
                if (!safeThis->isFxPanelVisible && safeThis->fxHeightAnim.value < 1.0f)
                    safeThis->fxPanel.setVisible(false);
                safeThis->uiAnimTimer->stopTimer();
                safeThis->resized();
                return;
            }
            safeThis->resized();
        });
    }
    if (!uiAnimTimer->isTimerRunning())
        uiAnimTimer->startTimerHz(60);
}

void MainComponent::applyUiScaleFromSettings()
{
    topBar.applyUiScale();
    deck1.applyUiScale();
    deck2.applyUiScale();
    ddj200Console.applyUiScale();
    library.applyUiScale();
    if (settingsWindow != nullptr)
        settingsWindow->repaint();
    resized();
    repaint();
}

void MainComponent::setSnapshotConsoleMode(TopBarComponent::LayoutMode mode, bool openCurvaMix)
{
    setLayoutMode(mode, false);
    if (mode == TopBarComponent::LayoutMode::Ddj200)
        ddj200Console.setAiMixMode(openCurvaMix);
    else
        mixer.setAiMixMode(openCurvaMix);
    if (isFxPanelVisible)
        fxHeightAnim.snap(static_cast<float>(fxPanel.getPreferredHeight()));
    else
        fxHeightAnim.snap(0.0f);
    resized();
    repaint();
}

void MainComponent::resized()
{
    auto area = getLocalBounds();
    const ResponsiveProfile profile = UiScale::resolveProfile(area.getWidth(), area.getHeight());
    const bool profileChanged = (!hasInitializedProfile || profile != currentProfile);
    if (profileChanged)
    {
        currentProfile = profile;
        hasInitializedProfile = true;

        if (profile == ResponsiveProfile::Compact)
        {
            // En netbook (1024x600 - 1280x720) colapsar barra FX por defecto para ganar aire vertical.
            if (isFxPanelVisible)
            {
                isFxPanelVisible = false;
                topBar.setFxActive(false);
                fxPanel.setVisible(false);
                fxHeightAnim.snap(0.0f);
            }
        }
        library.setResponsiveProfile(profile);
    }

    if (!fxHeightAnim.animating)
        fxHeightAnim.snap(isFxPanelVisible ? static_cast<float>(fxPanel.getPreferredHeight()) : 0.0f);

    // 1. Top Bar header (escalado WCAG AA, compacto para respetar ~20% arriba)
    const int topBarH = juce::jlimit(36, 46, UiScale::ipx(38));
    topBar.setBounds(area.removeFromTop(topBarH));

    const float totalRemainingHeight = static_cast<float>(area.getHeight());
    const bool showFx = fxHeightAnim.value > 0.5f;
    fxPanel.setVisible(showFx);
    const int fxH = showFx ? juce::roundToInt(fxHeightAnim.value) : 0;

    int libHeight = 260;
    if (profile == ResponsiveProfile::Compact)
        libHeight = juce::jlimit(180, 260, static_cast<int>(totalRemainingHeight * (showFx ? 0.35f : 0.42f)));
    else if (profile == ResponsiveProfile::Standard)
    {
        const float stdRatio = (currentLayoutMode == TopBarComponent::LayoutMode::TwoDecks)
                                   ? (showFx ? 0.44f : 0.49f)
                                   : (showFx ? 0.49f : 0.54f);
        libHeight = juce::jlimit(230, 420, static_cast<int>(totalRemainingHeight * stdRatio));
    }
    else
        libHeight = juce::jlimit(210, 490, static_cast<int>(totalRemainingHeight * (showFx ? 0.36f : 0.42f)));

    if (currentLayoutMode == TopBarComponent::LayoutMode::Ddj200)
    {
        const int bottomExtras = fxH + (isSamplerPanelVisible ? 76 : 0);
        const int splitterH = 6;
        const int availSplit = juce::jmax(340, area.getHeight() - bottomExtras - splitterH);
        const int minLibH = (profile == ResponsiveProfile::Compact)
                                ? 185
                                : juce::jlimit(250, 380, static_cast<int>(static_cast<float>(getHeight()) * 0.34f));
        const int minConsoleH = juce::jmin(230, availSplit - minLibH);
        const int maxConsoleH = juce::jmax(minConsoleH, availSplit - minLibH);
        const float ratioBase = (ddj200SplitRatio < 0.48f) ? 0.59f : ddj200SplitRatio;
        const float effectiveRatio = (profile == ResponsiveProfile::Standard)
                                         ? juce::jlimit(0.54f, 0.60f, ratioBase)
                                         : juce::jlimit(0.52f, 0.63f, ratioBase);
        const int consoleH = juce::jlimit(minConsoleH, maxConsoleH,
                                          static_cast<int>(static_cast<float>(availSplit) * effectiveRatio));
        libHeight = juce::jmax(minLibH, availSplit - consoleH);
    }
    // P58: en modo ONDA la fila decks+mixer tiene altura fija (~300 px) y
    // todo lo demas va al browser (sin bajar de su minimo de 190 px).
    else if (isWavesViewVisible)
    {
        const int bottomExtras = fxH + (isSamplerPanelVisible ? 76 : 0);
        wavesHeight = juce::jlimit(100, 150, static_cast<int>(area.getHeight()) * 3 / 10);
        libHeight = juce::jmax(190, static_cast<int>(area.getHeight()) - wavesHeight - 6
                                       - kWaveDeckRowHeight - bottomExtras - 8);
    }
    library.setBounds(area.removeFromBottom(libHeight));

    // 3. Optional FX Strip directly below Decks/Mixer and above Library (djay Pro style)
    if (showFx)
    {
        const int cardMarginX = (profile == ResponsiveProfile::Expanded) ? 10 : 6;
        fxPanel.setBounds(area.removeFromBottom(fxH).reduced(cardMarginX, 2));
    }

    // 3b. Optional Sampler Strip (76px) above Library
    if (isSamplerPanelVisible)
    {
        const int cardMarginX = (profile == ResponsiveProfile::Expanded) ? 10 : 6;
        samplerPanel.setBounds(area.removeFromBottom(76).reduced(cardMarginX, 2));
    }

    // 4. Center workspace: DDJ-200 console OR Deck 1 / Center Mixer / Deck 2
    if (currentLayoutMode == TopBarComponent::LayoutMode::Ddj200)
    {
        ddj200Splitter.setBounds(area.removeFromBottom(6));
        ddj200Console.setBounds(area);
    }
    else
    {
        const int outerPadX = (profile == ResponsiveProfile::Expanded) ? 10 : 6;
        const int outerPadY = (profile == ResponsiveProfile::Expanded) ? 6 : 4;
        const int cardGap = (profile == ResponsiveProfile::Expanded) ? 10 : 6;
        area.reduce(outerPadX, outerPadY);

        if (isWavesViewVisible)
        {
            precisionWaves.setBounds(area.removeFromTop(wavesHeight));
            area.removeFromTop(cardGap);
            area = area.removeFromTop(juce::jmin(kWaveDeckRowHeight, area.getHeight()));
        }

        int mixerWidth = isWavesViewVisible
                             ? (profile == ResponsiveProfile::Compact ? 344 : 372)
                             : (profile == ResponsiveProfile::Compact ? 410 : 512);
        const int maxMixerW = juce::jmax(340, area.getWidth() / 2);
        mixerWidth = juce::jmin(mixerWidth, maxMixerW);
        int deckWidth = (area.getWidth() - mixerWidth - cardGap * 2) / 2;

        deck1.setBounds(area.removeFromLeft(deckWidth));
        area.removeFromLeft(cardGap);

        mixer.setBounds(area.removeFromLeft(mixerWidth));
        area.removeFromLeft(cardGap);

        deck2.setBounds(area);
    }

    auto notificationArea = getLocalBounds().reduced(16);
    const int notificationWidth = juce::jmin(340, notificationArea.getWidth());
    updateNotification->setBounds(notificationArea.getRight() - notificationWidth,
                                  notificationArea.getBottom() - 150, notificationWidth, 150);
    qrNotification->setBounds(notificationArea.getRight() - notificationWidth,
                              notificationArea.getBottom() - 150 - 6 - 96,
                              notificationWidth, 96);
}

void MainComponent::toggleSamplerPanel()
{
    isSamplerPanelVisible = !isSamplerPanelVisible;
    topBar.setSmpActive(isSamplerPanelVisible);
    samplerPanel.setVisible(isSamplerPanelVisible);
    resized();
}

bool MainComponent::loadNextValidAutomixTrack(int startIdx, int targetDeckIdx, int& outLoadedIdx)
{
    outLoadedIdx = -1;
    if (automixPlaylist.empty())
        return false;

    auto& targetComp = (targetDeckIdx == 0) ? deck1 : deck2;
    auto& targetPlayer = audioEngine.getDeck(targetDeckIdx);
    const int total = static_cast<int>(automixPlaylist.size());
    const int clampedStart = juce::jlimit(0, total, startIdx);

    auto tryLoadIndex = [&](int idx) -> bool {
        if (idx < 0 || idx >= total)
            return false;
        if (idx == automixCurrentIndex
            || (automixOnAirEntryId != 0 && automixPlaylist[static_cast<size_t>(idx)].queueEntryId == automixOnAirEntryId))
        {
            return false;
        }
        const auto& candidate = automixPlaylist[static_cast<size_t>(idx)];
        if (!candidate.file.existsAsFile()
            || candidate.file.getFileExtension().equalsIgnoreCase(".part")
            || candidate.file.getSize() <= 0)
        {
            juce::Logger::writeToLog("Automix: saltando pista inválida o no descargada (" + candidate.title + ")");
            return false;
        }

        suppressAutomixLoadHook = true;
        targetComp.loadAudioFile(candidate.file, DeckComponent::LoadOrigin::Automix);
        suppressAutomixLoadHook = false;
        if (targetPlayer.isLoaded() && !targetComp.isVideoModeActive())
        {
            outLoadedIdx = idx;
            return true;
        }

        juce::Logger::writeToLog("Automix: error al cargar pista en bandeja, saltando (" + candidate.file.getFileName() + ")");
        return false;
    };

    for (int idx = clampedStart; idx < total; ++idx)
    {
        if (tryLoadIndex(idx))
            return true;
    }
    for (int idx = 0; idx < clampedStart; ++idx)
    {
        if (tryLoadIndex(idx))
            return true;
    }
    return false;
}

void MainComponent::startAutomix(const std::vector<TrackItem>& tracks,
                                 const std::vector<AutomixTransitionRecipe>& recipes,
                                 bool aiMode)
{
    if (tracks.empty())
        return;

    if (automixEngine != nullptr)
        automixEngine->stop();

    automixPlaylist = tracks;
    automixRecipes = recipes;
    automixRecipes.resize(automixPlaylist.size());
    automixPreloadedIndex = -1;
    automixCurrentIndex = -1;
    automixOnAirEntryId = 0;
    automixNextEntryId = 0;
    automixActive = true;
    automixAiMode = aiMode;

    // Regla 4: desactivar Tempo Blend para nunca alterar la velocidad de la pista saliente A
    audioEngine.setTempoBlend(false);

    const bool d1AudioPlaying = audioEngine.getDeck(0).isLoaded() && audioEngine.getDeck(0).isPlaying();
    const bool d2AudioPlaying = audioEngine.getDeck(1).isLoaded() && audioEngine.getDeck(1).isPlaying();

    // Purgar hacia playedHistory cualquier entrada ya marcada alreadyPlayed sin tocar Deck 1 / Deck 2.
    {
        const juce::File d1File = audioEngine.getDeck(0).isLoaded() ? audioEngine.getDeck(0).getCurrentFile() : juce::File();
        const juce::File d2File = audioEngine.getDeck(1).isLoaded() ? audioEngine.getDeck(1).getCurrentFile() : juce::File();
        std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
        nodes.reserve(automixPlaylist.size());
        for (size_t i = 0; i < automixPlaylist.size(); ++i)
        {
            AutomixQueueLogic::AutomixQueueNode n;
            n.queueEntryId = automixPlaylist[i].queueEntryId;
            n.originalIndex = i;
            n.file = automixPlaylist[i].file;
            n.title = automixPlaylist[i].title;
            n.artist = automixPlaylist[i].artist;
            n.bpm = automixPlaylist[i].bpm;
            n.key = automixPlaylist[i].key;
            n.alreadyPlayed = automixPlaylist[i].alreadyPlayed;
            nodes.push_back(std::move(n));
        }
        if (AutomixQueueLogic::purgePlayedBeforeOnAirToHistory(nodes, automixPlayedHistory,
                                                               0, 0, d1File, d2File) > 0)
        {
            std::vector<TrackItem> kept;
            std::vector<AutomixTransitionRecipe> keptRecs;
            kept.reserve(nodes.size());
            keptRecs.reserve(nodes.size());
            for (const auto& n : nodes)
            {
                kept.push_back(automixPlaylist[n.originalIndex]);
                keptRecs.push_back(automixRecipes[n.originalIndex]);
            }
            automixPlaylist = std::move(kept);
            automixRecipes = std::move(keptRecs);
        }
    }

    auto recipeAt = [&](int idx) -> AutomixTransitionRecipe {
        if (idx >= 0 && idx < static_cast<int>(automixRecipes.size()))
            return automixRecipes[static_cast<size_t>(idx)];
        return {};
    };

    if (d1AudioPlaying || d2AudioPlaying)
    {
        int playingDeck = 0;
        if (d2AudioPlaying && !d1AudioPlaying)
            playingDeck = 1;
        else if (d1AudioPlaying && !d2AudioPlaying)
            playingDeck = 0;
        else
            playingDeck = (audioEngine.getMixer().getCrossfader() > 0.0f) ? 1 : 0;

        const int otherDeck = (playingDeck == 0) ? 1 : 0;
        audioEngine.setCrossfader((playingDeck == 0) ? -1.0f : 1.0f);

        int loadedIdx = -1;
        if (!loadNextValidAutomixTrack(0, otherDeck, loadedIdx))
        {
            stopAutomix(false);
            library.setQueueMessage(LanguageManager::trUtf8(
                "No hay pistas válidas para iniciar Automix",
                "No valid tracks to start Automix"));
            return;
        }

        automixActiveDeck = playingDeck;
        automixCurrentIndex = -1;
        automixOnAirEntryId = 0;
        automixPreloadedIndex = loadedIdx;
        automixNextEntryId = (loadedIdx >= 0 && loadedIdx < static_cast<int>(automixPlaylist.size()))
                                 ? automixPlaylist[static_cast<size_t>(loadedIdx)].queueEntryId
                                 : 0;
        library.syncAutomixQueueSilently(automixPlaylist, -1, automixPreloadedIndex,
                                         automixAiMode ? automixAiReadyMessage(automixPlaylist.size()) : juce::String());

        if (automixEngine != nullptr)
            automixEngine->startMonitoring(playingDeck, otherDeck, recipeAt(loadedIdx));
    }
    else
    {
        int firstIdx = -1;
        if (!loadNextValidAutomixTrack(0, 0, firstIdx))
        {
            stopAutomix(false);
            library.setQueueMessage(LanguageManager::trUtf8(
                "No hay pistas válidas para iniciar Automix",
                "No valid tracks to start Automix"));
            return;
        }

        automixActiveDeck = 0;
        automixCurrentIndex = firstIdx;
        automixOnAirEntryId = (firstIdx >= 0 && firstIdx < static_cast<int>(automixPlaylist.size()))
                                  ? automixPlaylist[static_cast<size_t>(firstIdx)].queueEntryId
                                  : 0;
        audioEngine.getDeck(0).play();
        audioEngine.setCrossfader(-1.0f);

        int secondIdx = -1;
        if (loadNextValidAutomixTrack(firstIdx + 1, 1, secondIdx))
        {
            automixPreloadedIndex = secondIdx;
            automixNextEntryId = (secondIdx >= 0 && secondIdx < static_cast<int>(automixPlaylist.size()))
                                     ? automixPlaylist[static_cast<size_t>(secondIdx)].queueEntryId
                                     : 0;
            if (automixEngine != nullptr)
                automixEngine->startMonitoring(0, 1, recipeAt(secondIdx));
        }
        else if (automixEngine != nullptr)
        {
            automixEngine->setArmedStandby(0);
        }

        library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                         automixAiMode ? automixAiReadyMessage(automixPlaylist.size()) : juce::String());
    }

    library.setAutomixRunning(true);
}

void MainComponent::stopAutomix(bool clearQueue)
{
    if (automixEngine != nullptr)
        automixEngine->stop();
    automixActive = false;
    automixAiMode = false;
    automixCurrentIndex = -1;
    automixPreloadedIndex = -1;
    automixOnAirEntryId = 0;
    automixNextEntryId = 0;
    automixPlaylist.clear();
    automixRecipes.clear();

    library.setAutomixRunning(false);
    library.setAutomixPlayingIndex(-1);
    library.setAutomixNextIndex(-1);
    if (clearQueue)
        library.clearAutomixQueue();
}

int MainComponent::resolveIdleDeckIndex()
{
    const bool d1Playing = audioEngine.getDeck(0).isPlaying() || deck1.isPlaying();
    const bool d2Playing = audioEngine.getDeck(1).isPlaying() || deck2.isPlaying();

    if (!d1Playing && d2Playing)
        return 0;

    if (d1Playing && !d2Playing)
        return 1;

    if (!d1Playing && !d2Playing)
    {
        const bool d1Loaded = audioEngine.getDeck(0).isLoaded() || deck1.isLoaded();
        const bool d2Loaded = audioEngine.getDeck(1).isLoaded() || deck2.isLoaded();
        if (d1Loaded && !d2Loaded)
            return 1;
        return 0;
    }

    // Ambos reproduciendo: apunta a Deck 1 para respetar Load Lock.
    return 0;
}

juce::String MainComponent::buildSessionTrackSignature(const juce::String& title,
                                                       const juce::String& artist,
                                                       const juce::File& file,
                                                       const juce::String& videoId) const
{
    if (file.existsAsFile())
        return "file:" + file.getFullPathName();
    if (videoId.isNotEmpty())
        return "yt:" + videoId;
    const auto norm = AIService::normalizeTrackMetadata(title + " " + artist);
    return norm.isNotEmpty() ? ("meta:" + norm) : juce::String();
}

void MainComponent::recordSessionTrackIfChanged(const juce::String& title,
                                                const juce::String& artist,
                                                const juce::File& file,
                                                const juce::String& videoId)
{
    const auto sig = buildSessionTrackSignature(title, artist, file, videoId);
    if (sig.isEmpty() || sig == lastActiveSessionSignature)
        return;

    lastActiveSessionSignature = sig;

    juce::String label = title.trim();
    if (label.isEmpty() && file.existsAsFile())
        label = file.getFileNameWithoutExtension();
    if (artist.isNotEmpty() && artist != "Artista Local" && artist != "Local Artist")
        label += " - " + artist.trim();
    if (label.isEmpty())
        return;

    recentSessionTracks.erase(
        std::remove_if(recentSessionTracks.begin(), recentSessionTracks.end(),
            [&](const SessionTrackEntry& e) { return e.signature == sig; }),
        recentSessionTracks.end());

    recentSessionTracks.push_back({ sig, label });
    constexpr size_t maxSessionHistory = 21;
    if (recentSessionTracks.size() > maxSessionHistory)
        recentSessionTracks.erase(recentSessionTracks.begin(),
                                    recentSessionTracks.begin() + (ptrdiff_t)(recentSessionTracks.size() - maxSessionHistory));
}

juce::StringArray MainComponent::getRecentSessionTrackLabels(const juce::String& excludeSignature) const
{
    juce::StringArray out;
    for (auto it = recentSessionTracks.rbegin(); it != recentSessionTracks.rend(); ++it)
    {
        if (excludeSignature.isNotEmpty() && it->signature == excludeSignature)
            continue;
        out.add(it->displayLabel);
        if (out.size() >= 20)
            break;
    }
    return out;
}

void MainComponent::triggerAiMixNow()
{
    if (automixActive && automixEngine != nullptr)
    {
        if (automixEngine->triggerMixNow())
            return;
    }

    const bool d1Loaded = audioEngine.getDeck(0).isLoaded();
    const bool d2Loaded = audioEngine.getDeck(1).isLoaded();
    if (!d1Loaded || !d2Loaded || automixEngine == nullptr)
        return;

    const bool d1Playing = deck1.isPlaying() || deck1.isVideoPlayingActive() || audioEngine.getDeck(0).isPlaying();
    const bool d2Playing = deck2.isPlaying() || deck2.isVideoPlayingActive() || audioEngine.getDeck(1).isPlaying();
    int outIdx = 0;
    if (d2Playing && !d1Playing)
        outIdx = 1;
    else if (d1Playing && !d2Playing)
        outIdx = 0;
    else
        outIdx = (audioEngine.getMixer().getCrossfader() > 0.0f) ? 1 : 0;

    const int inIdx = (outIdx == 0) ? 1 : 0;
    if (!d1Playing && !d2Playing)
        audioEngine.getDeck(outIdx).play();

    audioEngine.setTempoBlend(false);
    audioEngine.setCrossfader((outIdx == 0) ? -1.0f : 1.0f);

    AutomixTransitionRecipe rec;
    rec.preferredBeats = AudioEngine::getAutomixTransitionBeatsSetting();
    automixPlaylist.clear();
    automixRecipes.clear();
    automixActive = true;
    automixAiMode = false;
    automixActiveDeck = outIdx;
    automixCurrentIndex = -1;
    automixOnAirEntryId = 0;
    automixNextEntryId = 0;
    automixEngine->startMonitoring(outIdx, inIdx, rec);
    automixEngine->triggerMixNow();
    library.setAutomixRunning(true);
}

void MainComponent::startSmartAutomix()
{
    if (smartAutomixBusy)
        return;

    const auto& existingQueue = library.getAutomixQueue();
    if (!existingQueue.empty())
        library.ensureTracksAnalyzedAndRun(existingQueue, true);
    else
        library.startAutomixFromActiveFolder(true);
}

void MainComponent::startSmartAutomixFromBatch(const std::vector<TrackItem>& analyzedTracks, bool useAI)
{
    if (smartAutomixBusy)
        return;

    if (analyzedTracks.empty())
    {
        library.setQueueMessage(LanguageManager::trUtf8("No hay pistas disponibles para iniciar Automix",
                                                        "No tracks available to start Automix"));
        return;
    }

    // Deck activo (si hay reproducción activa): el que suena manda como semilla.
    float xfader = audioEngine.getMixer().getCrossfader();
    bool d1Playing = deck1.isPlaying() || deck1.isVideoPlayingActive();
    bool d2Playing = deck2.isPlaying() || deck2.isVideoPlayingActive();
    int activeDeckIdx = 0;
    if (d2Playing && !d1Playing)
        activeDeckIdx = 1;
    else if (d1Playing && !d2Playing)
        activeDeckIdx = 0;
    else
        activeDeckIdx = (xfader > 0.0f) ? 1 : 0;

    auto& activeDeckComp = (activeDeckIdx == 0) ? deck1 : deck2;
    const bool deckHasPlayingSeed = (d1Playing || d2Playing) && activeDeckComp.isLoaded();
    const juce::File playingFile = deckHasPlayingSeed
        ? audioEngine.getDeck(activeDeckIdx).getCurrentFile()
        : juce::File();

    juce::String currentTitle = deckHasPlayingSeed ? activeDeckComp.getTrackTitle() : juce::String();
    juce::String currentArtist = deckHasPlayingSeed ? activeDeckComp.getTrackArtist() : juce::String();
    double currentBpm = deckHasPlayingSeed ? activeDeckComp.getBpm() : 0.0;
    juce::String currentKey = deckHasPlayingSeed ? activeDeckComp.getTrackKey() : juce::String();
    const auto activeVideoId = deckHasPlayingSeed ? activeDeckComp.getVideoId() : juce::String();

    juce::String currentFolder;
    if (deckHasPlayingSeed && !playingFile.getFullPathName().isEmpty())
    {
        for (const auto& it : analyzedTracks)
        {
            if (it.file == playingFile)
            {
                currentFolder = it.folder;
                if (currentArtist.isEmpty() || currentArtist == "Artista Local")
                    currentArtist = it.artist;
                if (currentTitle.isEmpty())
                    currentTitle = it.title;
                break;
            }
        }
        if (currentFolder.isEmpty())
            currentFolder = playingFile.getParentDirectory().getFileName();
    }

    if (deckHasPlayingSeed)
        recordSessionTrackIfChanged(currentTitle, currentArtist, playingFile, activeVideoId);

    const auto curSig = deckHasPlayingSeed
        ? buildSessionTrackSignature(currentTitle, currentArtist, playingFile, activeVideoId)
        : juce::String();

    std::vector<TrackItem> validItems;
    std::vector<CandidateTrackInfo> validCandidates;
    validItems.reserve(analyzedTracks.size());
    validCandidates.reserve(analyzedTracks.size());

    for (const auto& item : analyzedTracks)
    {
        if (item.isDemo || !item.file.existsAsFile())
            continue;
        if (deckHasPlayingSeed && !playingFile.getFullPathName().isEmpty() && item.file == playingFile)
            continue;
        if (item.duration > 0.0 && item.duration < 3.0)
            continue;

        CandidateTrackInfo c;
        c.index = static_cast<int>(validCandidates.size() + 1);
        c.title = item.title;
        c.artist = item.artist;
        c.bpm = item.bpm;
        c.key = item.key;
        c.folder = item.folder;
        c.duration = item.duration;
        c.file = item.file;
        c.rating = item.rating;
        c.introType = (item.analysisVersion > 0) ? item.introType : juce::String();
        c.mixInSeconds = item.mixInSeconds;
        c.mixOutSeconds = item.mixOutSeconds;

        if (!item.energyProfile.empty())
        {
            double sum = 0.0;
            for (float e : item.energyProfile)
                sum += e;
            c.meanEnergy = static_cast<float>(sum / static_cast<double>(item.energyProfile.size()));
        }

        if (c.introType.isEmpty() || c.rating == 0 || item.energyProfile.empty())
        {
            CachedTrackMetadata cached;
            if (PortableCacheManager::getInstance().getTrack(item.file, cached)
                || LibraryCacheManager::getInstance().getTrack(item.file, cached))
            {
                if (cached.rating > 0 && c.rating == 0)
                    c.rating = cached.rating;
                if (cached.analysisVersion > 0 && c.introType.isEmpty())
                {
                    c.introType = cached.introType;
                    c.mixInSeconds = cached.mixInSeconds;
                    c.mixOutSeconds = cached.mixOutSeconds;
                }
                if (item.energyProfile.empty() && !cached.energyProfile.empty())
                {
                    double sum = 0.0;
                    for (float e : cached.energyProfile)
                        sum += e;
                    c.meanEnergy = static_cast<float>(sum / static_cast<double>(cached.energyProfile.size()));
                }
            }
        }
        validCandidates.push_back(std::move(c));
        validItems.push_back(item);
    }

    if (validItems.empty())
    {
        library.setQueueMessage(LanguageManager::trUtf8("No hay pistas disponibles en la selección para continuar Automix",
                                                        "No available tracks in selection to continue AutoMix"));
        return;
    }

    CurrentTrackContext ctx;
    ctx.activeDeck = activeDeckIdx;
    ctx.title = currentTitle;
    ctx.artist = currentArtist;
    ctx.bpm = currentBpm;
    ctx.key = currentKey;
    ctx.folder = currentFolder;
    ctx.isVideo = deckHasPlayingSeed && activeDeckComp.isVideoModeActive();
    ctx.videoId = activeVideoId;
    ctx.scope = AISearchScope::LocalLibrary;
    ctx.energyIntent = AIService::getSessionEnergyIntent();
    ctx.recentTracks = getRecentSessionTrackLabels(curSig);

    // Paso 4: ordenar pendientes con el helper central anti-zigzag (BPM cuadrático, Camelot, dirección, variedad de artista)
    const double pitchRangePct = static_cast<double>(audioEngine.getPitchRange());
    AutomixQueueLogic::AutomixQueueSeed seedAnchor;
    if (deckHasPlayingSeed)
    {
        seedAnchor.title = currentTitle;
        seedAnchor.artist = currentArtist;
        seedAnchor.bpm = currentBpm;
        seedAnchor.key = currentKey;
        seedAnchor.folder = currentFolder;
    }

    std::vector<AutomixQueueLogic::AutomixQueueNode> queueNodes;
    queueNodes.reserve(validItems.size());
    for (size_t i = 0; i < validItems.size(); ++i)
    {
        const auto& c = validCandidates[i];
        AutomixQueueLogic::AutomixQueueNode n;
        n.originalIndex = i;
        n.file = c.file;
        n.title = c.title;
        n.artist = c.artist;
        n.bpm = c.bpm;
        n.key = c.key;
        n.folder = c.folder;
        n.duration = c.duration;
        n.rating = c.rating;
        n.introType = c.introType;
        n.mixInSeconds = c.mixInSeconds;
        n.mixOutSeconds = c.mixOutSeconds;
        n.meanEnergy = c.meanEnergy;
        queueNodes.push_back(std::move(n));
    }

    const auto sortedIdx = AutomixQueueLogic::sortPendingQueue(seedAnchor, queueNodes, pitchRangePct);
    std::vector<TrackItem> orderedTracks;
    orderedTracks.reserve(std::min<size_t>(100, sortedIdx.size()));
    std::vector<CandidateTrackInfo> orderedCandidates;
    orderedCandidates.reserve(std::min<size_t>(100, sortedIdx.size()));
    for (size_t idx : sortedIdx)
    {
        if (orderedTracks.size() >= 100 || idx >= validItems.size())
            break;
        orderedTracks.push_back(validItems[idx]);
        orderedCandidates.push_back(validCandidates[idx]);
    }

    if (orderedTracks.empty())
        orderedTracks = validItems;

    // Sin IA explícita (botón "Comenzar Automix") o si la IA no está configurada:
    // poblar la cola ordenada, actualizar panel Automix y arrancar de inmediato.
    if (!useAI || !AIService::isEnabled() || !AIService::isConfigured())
    {
        library.setAutomixQueue(orderedTracks);
        library.updateAutomixPanelWidgets();
        const auto& synced = library.getAutomixQueue();
        if (useAI)
        {
            library.setQueueMessage(automixAiReadyMessage(synced.size()));
        }
        else
        {
            library.setQueueMessage(
                LanguageManager::trUtf8("AutoMix: ", "AutoMix: ")
                + juce::String((int) synced.size())
                + LanguageManager::trUtf8(" pistas ordenadas", " tracks ordered"));
        }
        startAutomix(synced, {}, useAI);
        return;
    }

    // Con IA habilitada: enviar hasta 30 candidatos ya analizados (JSON completo) a AIService
    if (!deckHasPlayingSeed && !orderedCandidates.empty())
    {
        ctx.title = orderedCandidates[0].title;
        ctx.artist = orderedCandidates[0].artist;
        ctx.bpm = orderedCandidates[0].bpm;
        ctx.key = orderedCandidates[0].key;
        ctx.folder = orderedCandidates[0].folder;
    }

    const size_t numToPass = std::min((size_t) 30, orderedCandidates.size());
    ctx.libraryCandidates.reserve(numToPass);
    for (size_t i = 0; i < numToPass; ++i)
    {
        auto info = orderedCandidates[i];
        info.index = static_cast<int>(i + 1);
        ctx.libraryCandidates.push_back(std::move(info));
    }

    smartAutomixBusy = true;
    library.setSmartBusy(true);

    juce::Component::SafePointer<MainComponent> safeThis(this);
    AIService::requestRecommendationsAsync(ctx, [safeThis, fallback = std::move(orderedTracks),
                                                 refBpm = ctx.bpm, pitchRangePct](
            const std::vector<AIRecommendation>& recs, const juce::String& errorMsg) {
        if (safeThis == nullptr)
            return;
        safeThis->smartAutomixBusy = false;
        safeThis->library.setSmartBusy(false);

        std::vector<TrackItem> matched;
        std::vector<AutomixTransitionRecipe> matchedRecipes;

        if (errorMsg.isEmpty() && !recs.empty())
        {
            for (const auto& r : recs)
            {
                for (const auto& cand : fallback)
                {
                    if (refBpm >= 20.0 && cand.bpm >= 20.0 && isAutomixQuadrupleMultiple(cand.bpm, refBpm))
                        continue;

                    bool alreadyIn = false;
                    for (const auto& m : matched)
                    {
                        if (m.file == cand.file)
                        {
                            alreadyIn = true;
                            break;
                        }
                    }
                    if (alreadyIn)
                        continue;

                    if (AIService::matchesLocalTrack(cand.title, cand.artist, cand.file, r.title, r.artist))
                    {
                        matched.push_back(cand);
                        matchedRecipes.push_back({ r.transitionType, r.useStems });
                        break;
                    }
                }
            }
        }

        // Garantizar frente al primer enganche desde refBpm que ninguna recomendación x2/÷2
        // pase por delante de candidatas x1 disponibles.
        if (refBpm >= 20.0 && matched.size() > 1)
        {
            auto bestTierIt = matched.begin();
            int bestTier = static_cast<int>(classifyAutomixBpmMatch(matched[0].bpm, refBpm, pitchRangePct).tier);
            size_t bestIdx = 0;
            for (size_t i = 1; i < matched.size(); ++i)
            {
                const int t = static_cast<int>(classifyAutomixBpmMatch(matched[i].bpm, refBpm, pitchRangePct).tier);
                if (t < bestTier)
                {
                    bestTier = t;
                    bestIdx = i;
                    bestTierIt = matched.begin() + static_cast<std::ptrdiff_t>(i);
                }
            }
            if (bestIdx > 0)
            {
                auto topTrack = *bestTierIt;
                auto topRecipe = matchedRecipes[bestIdx];
                matched.erase(bestTierIt);
                matchedRecipes.erase(matchedRecipes.begin() + static_cast<std::ptrdiff_t>(bestIdx));
                matched.insert(matched.begin(), std::move(topTrack));
                matchedRecipes.insert(matchedRecipes.begin(), std::move(topRecipe));
            }
        }

        // Completar con el orden local para respetar todas las pistas seleccionadas
        for (const auto& fb : fallback)
        {
            if (matched.size() >= 100)
                break;
            if (refBpm >= 20.0 && fb.bpm >= 20.0 && isAutomixQuadrupleMultiple(fb.bpm, refBpm))
                continue;
            bool alreadyIn = false;
            for (const auto& m : matched)
            {
                if (m.file == fb.file)
                {
                    alreadyIn = true;
                    break;
                }
            }
            if (!alreadyIn)
            {
                matched.push_back(fb);
                matchedRecipes.push_back({});
            }
        }

        safeThis->library.setAutomixQueue(matched);
        safeThis->library.updateAutomixPanelWidgets();
        const auto& synced = safeThis->library.getAutomixQueue();
        safeThis->library.setQueueMessage(safeThis->automixAiReadyMessage(synced.size()));
        safeThis->startAutomix(synced, matchedRecipes, true);
    });
}

juce::String MainComponent::automixAiReadyMessage(size_t count) const
{
    if (count == 0)
        return LanguageManager::trUtf8("AutoMix activo · agrega pistas",
                                       "AutoMix active · add tracks");
    return LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
         + juce::String((int) count)
         + LanguageManager::trUtf8(count == 1 ? " pista en cola" : " pistas en cola",
                                   count == 1 ? " track in queue" : " tracks in queue");
}

AutomixQueueLogic::AutomixQueueDeckState MainComponent::buildAutomixQueueDeckState()
{
    AutomixQueueLogic::AutomixQueueDeckState state;
    state.onAirEntryId = automixOnAirEntryId;
    state.nextEntryId = automixNextEntryId;

    const int onAirDeckIdx = (automixActiveDeck == 1) ? 1 : 0;
    const int nextDeckIdx = (onAirDeckIdx == 0) ? 1 : 0;
    const auto& onAirPlayer = audioEngine.getDeck(onAirDeckIdx);
    const auto& nextPlayer = audioEngine.getDeck(nextDeckIdx);
    const auto& onAirComp = (onAirDeckIdx == 0) ? deck1 : deck2;
    const auto& nextComp = (nextDeckIdx == 0) ? deck1 : deck2;

    if (onAirPlayer.isLoaded())
    {
        state.onAirDeckFile = onAirPlayer.getCurrentFile();
        state.hasOnAirSeed = true;
        state.onAirSeed.title = onAirComp.getTrackTitle();
        state.onAirSeed.artist = onAirComp.getTrackArtist();
        state.onAirSeed.bpm = (onAirPlayer.getOriginalBpm() >= 20.0) ? onAirPlayer.getOriginalBpm() : onAirPlayer.getBpm();
        state.onAirSeed.key = onAirComp.getTrackKey();
        state.onAirSeed.folder = state.onAirDeckFile.getParentDirectory().getFileName();
    }

    if (nextPlayer.isLoaded())
    {
        state.nextDeckFile = nextPlayer.getCurrentFile();
        state.hasNextSeed = true;
        state.nextSeed.title = nextComp.getTrackTitle();
        state.nextSeed.artist = nextComp.getTrackArtist();
        state.nextSeed.bpm = (nextPlayer.getOriginalBpm() >= 20.0) ? nextPlayer.getOriginalBpm() : nextPlayer.getBpm();
        state.nextSeed.key = nextComp.getTrackKey();
        state.nextSeed.folder = state.nextDeckFile.getParentDirectory().getFileName();
    }

    return state;
}

void MainComponent::reorderPendingForAutomixAi(bool allowPreloadFreeDeckIfEmpty)
{
    if (!automixActive || !automixAiMode || automixPlaylist.empty())
        return;

    automixRecipes.resize(automixPlaylist.size());
    std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
    nodes.reserve(automixPlaylist.size());

    for (size_t i = 0; i < automixPlaylist.size(); ++i)
    {
        const auto& item = automixPlaylist[i];
        AutomixQueueLogic::AutomixQueueNode n;
        n.queueEntryId = item.queueEntryId;
        n.originalIndex = i;
        n.file = item.file;
        n.title = item.title;
        n.artist = item.artist;
        n.bpm = item.bpm;
        n.key = item.key;
        n.folder = item.folder;
        n.duration = item.duration;
        n.rating = item.rating;
        n.introType = (item.analysisVersion > 0) ? item.introType : juce::String();
        n.mixInSeconds = item.mixInSeconds;
        n.mixOutSeconds = item.mixOutSeconds;
        n.alreadyPlayed = item.alreadyPlayed;
        n.pendingInitialAnalysisReeval = item.pendingInitialAnalysisReeval;
        n.recipe = automixRecipes[i];

        if (!item.energyProfile.empty())
        {
            double sum = 0.0;
            for (float e : item.energyProfile)
                sum += e;
            n.meanEnergy = static_cast<float>(sum / static_cast<double>(item.energyProfile.size()));
        }
        nodes.push_back(std::move(n));
    }

    const auto state = buildAutomixQueueDeckState();
    const double pitchRangePct = static_cast<double>(audioEngine.getPitchRange());
    const auto outcome = AutomixQueueLogic::reorderPendingInAutomixAiMode(
        nodes, state, {}, pitchRangePct);

    std::vector<TrackItem> newQueue;
    std::vector<AutomixTransitionRecipe> newRecipes;
    newQueue.reserve(nodes.size());
    newRecipes.reserve(nodes.size());
    for (const auto& n : nodes)
    {
        newQueue.push_back(automixPlaylist[n.originalIndex]);
        newRecipes.push_back(n.recipe);
    }

    automixPlaylist = std::move(newQueue);
    automixRecipes = std::move(newRecipes);
    automixCurrentIndex = outcome.onAirIndex;
    automixPreloadedIndex = outcome.nextIndex;
    automixOnAirEntryId = (outcome.onAirIndex >= 0 && outcome.onAirIndex < static_cast<int>(automixPlaylist.size()))
                              ? automixPlaylist[static_cast<size_t>(outcome.onAirIndex)].queueEntryId
                              : 0;
    automixNextEntryId = (outcome.nextIndex >= 0 && outcome.nextIndex < static_cast<int>(automixPlaylist.size()))
                             ? automixPlaylist[static_cast<size_t>(outcome.nextIndex)].queueEntryId
                             : 0;

    library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                     automixAiReadyMessage(automixPlaylist.size()));

    // Prohibido interrumpir platos: solo precargar o iniciar en standby si NO hay NEXT cargado ni transición activa
    const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
    const auto& activePlayer = audioEngine.getDeck(automixActiveDeck);
    const auto& freePlayer = audioEngine.getDeck(freeDeck);
    const bool transitionRunning = (automixEngine != nullptr && automixEngine->isTransitioning());
    if (allowPreloadFreeDeckIfEmpty && !transitionRunning)
    {
        if (!activePlayer.isLoaded() && !freePlayer.isLoaded())
        {
            int firstIdx = -1;
            if (loadNextValidAutomixTrack(0, automixActiveDeck, firstIdx))
            {
                automixCurrentIndex = firstIdx;
                automixOnAirEntryId = automixPlaylist[static_cast<size_t>(firstIdx)].queueEntryId;
                audioEngine.getDeck(automixActiveDeck).play();
                audioEngine.setCrossfader((automixActiveDeck == 0) ? -1.0f : 1.0f);

                int secondIdx = -1;
                if (loadNextValidAutomixTrack(firstIdx + 1, freeDeck, secondIdx))
                {
                    automixPreloadedIndex = secondIdx;
                    automixNextEntryId = automixPlaylist[static_cast<size_t>(secondIdx)].queueEntryId;
                    AutomixTransitionRecipe rec;
                    if (secondIdx < static_cast<int>(automixRecipes.size()))
                        rec = automixRecipes[static_cast<size_t>(secondIdx)];
                    if (automixEngine != nullptr)
                        automixEngine->startMonitoring(automixActiveDeck, freeDeck, rec);
                }
                else if (automixEngine != nullptr)
                {
                    automixEngine->setArmedStandby(automixActiveDeck);
                }
                library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                                 automixAiReadyMessage(automixPlaylist.size()));
            }
        }
        else if (automixPreloadedIndex < 0
                 && automixNextEntryId == 0
                 && !freePlayer.isLoaded())
        {
            const int searchStart = (automixCurrentIndex >= 0) ? (automixCurrentIndex + 1) : 0;
            int loadedIdx = -1;
            if (loadNextValidAutomixTrack(searchStart, freeDeck, loadedIdx))
            {
                automixPreloadedIndex = loadedIdx;
                automixNextEntryId = automixPlaylist[static_cast<size_t>(loadedIdx)].queueEntryId;
                library.setAutomixNextIndex(automixPreloadedIndex);
                AutomixTransitionRecipe rec;
                if (loadedIdx < static_cast<int>(automixRecipes.size()))
                    rec = automixRecipes[static_cast<size_t>(loadedIdx)];
                if (automixEngine != nullptr)
                    automixEngine->startMonitoring(automixActiveDeck, freeDeck, rec);
            }
        }
    }
}

void MainComponent::sortAutomixQueueManually()
{
    std::vector<TrackItem> sourceList = automixActive ? automixPlaylist : library.getAutomixQueue();
    if (sourceList.size() < 2)
        return;

    std::vector<AutomixTransitionRecipe> sourceRecipes = automixRecipes;
    sourceRecipes.resize(sourceList.size());

    std::vector<juce::File> filesForBackgroundBpmKey;
    std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
    nodes.reserve(sourceList.size());

    for (size_t i = 0; i < sourceList.size(); ++i)
    {
        auto& item = sourceList[i];
        // Hidratar metadatos cacheados en RAM sin decodificar audio ni lanzar Spleeter
        if (item.bpm < 20.0 || item.key.isEmpty() || item.key == "--")
        {
            CachedTrackMetadata cached;
            if (PortableCacheManager::getInstance().getTrack(item.file, cached)
                || LibraryCacheManager::getInstance().getTrack(item.file, cached))
            {
                if (cached.bpm >= 20.0 && item.bpm < 20.0)
                    item.bpm = cached.bpm;
                if (cached.key.isNotEmpty() && cached.key != "--" && (item.key.isEmpty() || item.key == "--"))
                    item.key = cached.key;
                if (cached.rating > 0 && item.rating == 0)
                    item.rating = cached.rating;
            }
        }
        if (item.bpm < 20.0 && item.file.existsAsFile())
            filesForBackgroundBpmKey.push_back(item.file);

        AutomixQueueLogic::AutomixQueueNode n;
        n.queueEntryId = item.queueEntryId;
        n.originalIndex = i;
        n.file = item.file;
        n.title = item.title;
        n.artist = item.artist;
        n.bpm = item.bpm;
        n.key = item.key;
        n.folder = item.folder;
        n.duration = item.duration;
        n.rating = item.rating;
        n.introType = (item.analysisVersion > 0) ? item.introType : juce::String();
        n.mixInSeconds = item.mixInSeconds;
        n.mixOutSeconds = item.mixOutSeconds;
        n.alreadyPlayed = item.alreadyPlayed;
        n.pendingInitialAnalysisReeval = item.pendingInitialAnalysisReeval;
        n.recipe = sourceRecipes[i];

        if (!item.energyProfile.empty())
        {
            double sum = 0.0;
            for (float e : item.energyProfile)
                sum += e;
            n.meanEnergy = static_cast<float>(sum / static_cast<double>(item.energyProfile.size()));
        }
        nodes.push_back(std::move(n));
    }

    if (!filesForBackgroundBpmKey.empty())
        library.queueTracksForBackgroundAnalysis(filesForBackgroundBpmKey);

    AutomixQueueLogic::AutomixQueueDeckState state;
    if (automixActive)
    {
        state = buildAutomixQueueDeckState();
    }
    else
    {
        const bool d1Playing = audioEngine.getDeck(0).isPlaying() || deck1.isPlaying();
        const bool d2Playing = audioEngine.getDeck(1).isPlaying() || deck2.isPlaying();
        int primaryDeck = 0;
        if (d2Playing && !d1Playing)
            primaryDeck = 1;
        else if (!d1Playing && !d2Playing)
        {
            if (audioEngine.getDeck(1).isLoaded() && !audioEngine.getDeck(0).isLoaded())
                primaryDeck = 1;
        }
        else if (d1Playing && d2Playing)
        {
            primaryDeck = (audioEngine.getMixer().getCrossfader() > 0.0f) ? 1 : 0;
        }

        const int secondaryDeck = (primaryDeck == 0) ? 1 : 0;
        const auto& pDeck = audioEngine.getDeck(primaryDeck);
        const auto& sDeck = audioEngine.getDeck(secondaryDeck);
        const auto& pComp = (primaryDeck == 0) ? deck1 : deck2;
        const auto& sComp = (secondaryDeck == 0) ? deck1 : deck2;

        if (pDeck.isLoaded())
        {
            state.onAirDeckFile = pDeck.getCurrentFile();
            state.hasOnAirSeed = true;
            state.onAirSeed.title = pComp.getTrackTitle();
            state.onAirSeed.artist = pComp.getTrackArtist();
            state.onAirSeed.bpm = (pDeck.getOriginalBpm() >= 20.0) ? pDeck.getOriginalBpm() : pDeck.getBpm();
            state.onAirSeed.key = pComp.getTrackKey();
            state.onAirSeed.folder = state.onAirDeckFile.getParentDirectory().getFileName();
        }
        if (sDeck.isLoaded())
        {
            state.nextDeckFile = sDeck.getCurrentFile();
            state.hasNextSeed = true;
            state.nextSeed.title = sComp.getTrackTitle();
            state.nextSeed.artist = sComp.getTrackArtist();
            state.nextSeed.bpm = (sDeck.getOriginalBpm() >= 20.0) ? sDeck.getOriginalBpm() : sDeck.getBpm();
            state.nextSeed.key = sComp.getTrackKey();
            state.nextSeed.folder = state.nextDeckFile.getParentDirectory().getFileName();
        }
    }

    const double pitchRangePct = static_cast<double>(audioEngine.getPitchRange());
    const auto outcome = AutomixQueueLogic::reorderPendingInAutomixAiMode(nodes, state, {}, pitchRangePct);

    std::vector<TrackItem> newQueue;
    std::vector<AutomixTransitionRecipe> newRecipes;
    newQueue.reserve(nodes.size());
    newRecipes.reserve(nodes.size());
    for (const auto& n : nodes)
    {
        newQueue.push_back(sourceList[n.originalIndex]);
        newRecipes.push_back(n.recipe);
    }

    int anchoredCount = 0;
    if (outcome.onAirIndex >= 0) ++anchoredCount;
    if (outcome.nextIndex >= 0) ++anchoredCount;
    const int sortedPendingCount = std::max(0, static_cast<int>(newQueue.size()) - anchoredCount);
    const int msgCount = (sortedPendingCount > 0) ? sortedPendingCount : static_cast<int>(newQueue.size());
    const juce::String sortStatusMsg =
        LanguageManager::trUtf8("Cola ordenada por ritmo y tonalidad (", "Queue sorted by tempo and key (")
        + juce::String(msgCount)
        + LanguageManager::trUtf8(msgCount == 1 ? " pista)" : " pistas)",
                                  msgCount == 1 ? " track)" : " tracks)");

    if (automixActive)
    {
        automixPlaylist = std::move(newQueue);
        automixRecipes = std::move(newRecipes);
        automixCurrentIndex = outcome.onAirIndex;
        automixPreloadedIndex = outcome.nextIndex;
        automixOnAirEntryId = (outcome.onAirIndex >= 0 && outcome.onAirIndex < static_cast<int>(automixPlaylist.size()))
                                  ? automixPlaylist[static_cast<size_t>(outcome.onAirIndex)].queueEntryId
                                  : 0;
        automixNextEntryId = (outcome.nextIndex >= 0 && outcome.nextIndex < static_cast<int>(automixPlaylist.size()))
                                 ? automixPlaylist[static_cast<size_t>(outcome.nextIndex)].queueEntryId
                                 : 0;

        // Solo precargar NEXT si el plato libre está completamente vacío y no hay transición en curso.
        const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
        const auto& freePlayer = audioEngine.getDeck(freeDeck);
        const bool transitionRunning = (automixEngine != nullptr && automixEngine->isTransitioning());
        if (automixPreloadedIndex < 0 && automixNextEntryId == 0 && !freePlayer.isLoaded() && !transitionRunning)
        {
            const int searchStart = (automixCurrentIndex >= 0) ? (automixCurrentIndex + 1) : 0;
            int loadedIdx = -1;
            if (loadNextValidAutomixTrack(searchStart, freeDeck, loadedIdx))
            {
                automixPreloadedIndex = loadedIdx;
                automixNextEntryId = automixPlaylist[static_cast<size_t>(loadedIdx)].queueEntryId;
                AutomixTransitionRecipe rec;
                if (loadedIdx < static_cast<int>(automixRecipes.size()))
                    rec = automixRecipes[static_cast<size_t>(loadedIdx)];
                if (automixEngine != nullptr)
                    automixEngine->startMonitoring(automixActiveDeck, freeDeck, rec);
            }
        }

        library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                         sortStatusMsg, true);
    }
    else
    {
        library.syncAutomixQueueSilently(std::move(newQueue), -1, -1, sortStatusMsg, true);
    }
}

void MainComponent::handleAutomixQueueChanged(const std::vector<TrackItem>& newQueue,
                                              LibraryComponent::AutomixQueueChangeReason reason)
{
    if (!automixActive)
        return;

    // Preservar recetas existentes asociadas por queueEntryId antes de reemplazar automixPlaylist
    std::vector<AutomixTransitionRecipe> alignedRecipes(newQueue.size());
    for (size_t i = 0; i < newQueue.size(); ++i)
    {
        if (newQueue[i].queueEntryId != 0)
        {
            for (size_t oldIdx = 0; oldIdx < automixPlaylist.size() && oldIdx < automixRecipes.size(); ++oldIdx)
            {
                if (automixPlaylist[oldIdx].queueEntryId == newQueue[i].queueEntryId)
                {
                    alignedRecipes[i] = automixRecipes[oldIdx];
                    break;
                }
            }
        }
    }

    automixPlaylist = newQueue;
    automixRecipes = std::move(alignedRecipes);

    if (automixPlaylist.empty())
    {
        // Cola vacía: mantener Automix encendido y armado en espera hasta clic explícito en Detener Automix
        automixCurrentIndex = -1;
        automixPreloadedIndex = -1;
        automixOnAirEntryId = 0;
        automixNextEntryId = 0;
        if (automixEngine != nullptr && !automixEngine->isTransitioning())
            automixEngine->setArmedStandby(automixActiveDeck);
        library.syncAutomixQueueSilently(automixPlaylist, -1, -1,
                                         LanguageManager::trUtf8("AutoMix activo · agrega pistas",
                                                                 "AutoMix active · add tracks"));
        return;
    }

    if (reason == LibraryComponent::AutomixQueueChangeReason::ManualReordered)
    {
        // Respetar el orden manual del usuario: reindexar sin auto-reordenar ni tocar platos
        const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
        const auto state = buildAutomixQueueDeckState();
        std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
        nodes.reserve(automixPlaylist.size());
        for (size_t i = 0; i < automixPlaylist.size(); ++i)
        {
            AutomixQueueLogic::AutomixQueueNode n;
            n.queueEntryId = automixPlaylist[i].queueEntryId;
            n.file = automixPlaylist[i].file;
            nodes.push_back(std::move(n));
        }
        automixCurrentIndex = AutomixQueueLogic::findEntryIndex(nodes, state.onAirEntryId, state.onAirDeckFile, -1, true);
        automixPreloadedIndex = AutomixQueueLogic::findEntryIndex(nodes, state.nextEntryId, state.nextDeckFile, automixCurrentIndex, true);
        juce::ignoreUnused(freeDeck);
        library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                         automixAiMode ? automixAiReadyMessage(automixPlaylist.size()) : juce::String());
        return;
    }

    if (automixAiMode && reason == LibraryComponent::AutomixQueueChangeReason::Added)
    {
        reorderPendingForAutomixAi(true);
        return;
    }

    // Modo manual o eliminación por usuario
    const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
    const auto& freePlayer = audioEngine.getDeck(freeDeck);
    const bool transitionRunning = (automixEngine != nullptr && automixEngine->isTransitioning());

    // Re-anclar índices actuales
    automixCurrentIndex = -1;
    for (size_t i = 0; i < automixPlaylist.size(); ++i)
    {
        if (automixOnAirEntryId != 0 && automixPlaylist[i].queueEntryId == automixOnAirEntryId)
        {
            automixCurrentIndex = static_cast<int>(i);
            break;
        }
    }
    library.setAutomixPlayingIndex(automixCurrentIndex);

    const int searchStart = (automixCurrentIndex >= 0) ? (automixCurrentIndex + 1) : 0;
    if (freePlayer.isLoaded() && automixNextEntryId != 0)
    {
        for (int i = searchStart; i < static_cast<int>(automixPlaylist.size()); ++i)
        {
            if (automixPlaylist[static_cast<size_t>(i)].queueEntryId == automixNextEntryId
                && automixPlaylist[static_cast<size_t>(i)].file == freePlayer.getCurrentFile())
            {
                automixPreloadedIndex = i;
                library.setAutomixNextIndex(automixPreloadedIndex);
                if (automixAiMode)
                    library.setQueueMessage(automixAiReadyMessage(automixPlaylist.size()));
                return;
            }
        }
    }

    if (transitionRunning)
        return;

    int loadedIdx = -1;
    if (searchStart >= 0 && searchStart < static_cast<int>(automixPlaylist.size())
        && loadNextValidAutomixTrack(searchStart, freeDeck, loadedIdx))
    {
        automixPreloadedIndex = loadedIdx;
        automixNextEntryId = automixPlaylist[static_cast<size_t>(loadedIdx)].queueEntryId;
        library.setAutomixNextIndex(automixPreloadedIndex);
        if (automixEngine != nullptr)
        {
            AutomixTransitionRecipe rec;
            if (loadedIdx < static_cast<int>(automixRecipes.size()))
                rec = automixRecipes[static_cast<size_t>(loadedIdx)];
            automixEngine->startMonitoring(automixActiveDeck, freeDeck, rec);
        }
    }
    else
    {
        automixPreloadedIndex = -1;
        automixNextEntryId = 0;
        library.setAutomixNextIndex(-1);
        if (automixEngine != nullptr)
            automixEngine->setArmedStandby(automixActiveDeck);
    }
    if (automixAiMode)
        library.setQueueMessage(automixAiReadyMessage(automixPlaylist.size()));
}

void MainComponent::handleAutomixPendingAnalysisUpdated(const juce::File& file)
{
    if (!automixActive || !automixAiMode || automixEngine == nullptr || automixEngine->isTransitioning())
        return;

    const auto key = AutomixQueueLogic::normalizePathKey(file);
    if (key.isEmpty())
        return;

    // Nunca re-evaluar si el archivo corresponde a un tema ya cargado en Deck 1 o Deck 2
    if ((audioEngine.getDeck(0).isLoaded()
         && AutomixQueueLogic::normalizePathKey(audioEngine.getDeck(0).getCurrentFile()) == key)
        || (audioEngine.getDeck(1).isLoaded()
            && AutomixQueueLogic::normalizePathKey(audioEngine.getDeck(1).getCurrentFile()) == key))
    {
        return;
    }

    automixPlaylist = library.getAutomixQueue();
    reorderPendingForAutomixAi(false);
}

void MainComponent::handleManualDeckLoaded(int deckIdx, const juce::File& file)
{
    if (!automixActive)
        return;

    const auto key = AutomixQueueLogic::normalizePathKey(file);
    int matchedIdx = -1;
    juce::uint64 matchedId = 0;
    if (key.isNotEmpty())
    {
        for (size_t i = 0; i < automixPlaylist.size(); ++i)
        {
            if (AutomixQueueLogic::normalizePathKey(automixPlaylist[i].file) == key)
            {
                matchedIdx = static_cast<int>(i);
                matchedId = automixPlaylist[i].queueEntryId;
                break;
            }
        }
    }

    const int onAirDeck = (automixActiveDeck == 1) ? 1 : 0;
    const int freeDeck = (onAirDeck == 0) ? 1 : 0;

    if (deckIdx == onAirDeck)
    {
        automixCurrentIndex = matchedIdx;
        automixOnAirEntryId = matchedId;
    }
    else
    {
        automixPreloadedIndex = matchedIdx;
        automixNextEntryId = matchedId;
    }

    const bool bothLoaded = audioEngine.getDeck(onAirDeck).isLoaded()
                         && audioEngine.getDeck(freeDeck).isLoaded();
    if (automixEngine != nullptr && !automixEngine->isTransitioning())
    {
        if (bothLoaded)
        {
            AutomixTransitionRecipe rec;
            if (automixPreloadedIndex >= 0 && automixPreloadedIndex < static_cast<int>(automixRecipes.size()))
                rec = automixRecipes[static_cast<size_t>(automixPreloadedIndex)];
            automixEngine->startMonitoring(onAirDeck, freeDeck, rec);
        }
        else
        {
            automixEngine->setArmedStandby(onAirDeck);
        }
    }

    library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex,
                                     automixAiMode ? automixAiReadyMessage(automixPlaylist.size()) : juce::String());
}

void MainComponent::onAutomixTransitionDone(int newActiveDeckIdx)
{
    if (!automixActive)
        return;

    const int prevOutDeck = (newActiveDeckIdx == 0) ? 1 : 0;
    const auto& prevOutPlayer = audioEngine.getDeck(prevOutDeck);
    const juce::File prevOutFile = prevOutPlayer.getCurrentFile();
    const juce::uint64 prevOutEntryId = automixOnAirEntryId;
    const auto& prevOutComp = (prevOutDeck == 0) ? deck1 : deck2;

    AutomixQueueLogic::AutomixQueueNode fallbackOutMeta;
    fallbackOutMeta.queueEntryId = prevOutEntryId;
    fallbackOutMeta.file = prevOutFile;
    fallbackOutMeta.title = prevOutComp.getTrackTitle();
    fallbackOutMeta.artist = prevOutComp.getTrackArtist();
    fallbackOutMeta.bpm = (prevOutPlayer.getOriginalBpm() >= 20.0)
                              ? prevOutPlayer.getOriginalBpm()
                              : prevOutPlayer.getBpm();
    fallbackOutMeta.key = prevOutComp.getTrackKey();

    automixActiveDeck = newActiveDeckIdx;
    const juce::File activeFile = audioEngine.getDeck(automixActiveDeck).getCurrentFile();

    // En AutoMix activo (D1->D2 y D2->D1, sin depender de sub-banderas frágiles):
    // archivar la entrada saliente en playedHistory (oculta) y quitarla de la cola activa visible.
    automixRecipes.resize(automixPlaylist.size());
    std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
    nodes.reserve(automixPlaylist.size());
    for (size_t i = 0; i < automixPlaylist.size(); ++i)
    {
        AutomixQueueLogic::AutomixQueueNode n;
        n.queueEntryId = automixPlaylist[i].queueEntryId;
        n.originalIndex = i;
        n.file = automixPlaylist[i].file;
        n.title = automixPlaylist[i].title;
        n.artist = automixPlaylist[i].artist;
        n.bpm = automixPlaylist[i].bpm;
        n.key = automixPlaylist[i].key;
        n.recipe = automixRecipes[i];
        nodes.push_back(std::move(n));
    }

    AutomixQueueLogic::archivePlayedEntry(nodes, automixPlayedHistory,
                                          prevOutEntryId, prevOutFile,
                                          automixNextEntryId, activeFile, &fallbackOutMeta);

    std::vector<TrackItem> keptQueue;
    std::vector<AutomixTransitionRecipe> keptRecipes;
    keptQueue.reserve(nodes.size());
    keptRecipes.reserve(nodes.size());
    for (const auto& n : nodes)
    {
        keptQueue.push_back(automixPlaylist[n.originalIndex]);
        keptRecipes.push_back(n.recipe);
    }
    automixPlaylist = std::move(keptQueue);
    automixRecipes = std::move(keptRecipes);

    automixOnAirEntryId = automixNextEntryId;
    automixNextEntryId = 0;
    automixPreloadedIndex = -1;

    automixCurrentIndex = -1;
    for (size_t i = 0; i < automixPlaylist.size(); ++i)
    {
        if (automixOnAirEntryId != 0 && automixPlaylist[i].queueEntryId == automixOnAirEntryId)
        {
            automixCurrentIndex = static_cast<int>(i);
            break;
        }
    }
    if (automixCurrentIndex < 0 && !activeFile.getFullPathName().isEmpty())
    {
        const auto activeKey = AutomixQueueLogic::normalizePathKey(activeFile);
        for (size_t i = 0; i < automixPlaylist.size(); ++i)
        {
            if (AutomixQueueLogic::normalizePathKey(automixPlaylist[i].file) == activeKey)
            {
                automixCurrentIndex = static_cast<int>(i);
                automixOnAirEntryId = automixPlaylist[i].queueEntryId;
                break;
            }
        }
    }

    const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
    int nextLoadedIdx = -1;
    const int searchStart = (automixCurrentIndex >= 0) ? (automixCurrentIndex + 1) : 0;
    if (loadNextValidAutomixTrack(searchStart, freeDeck, nextLoadedIdx))
    {
        automixPreloadedIndex = nextLoadedIdx;
        automixNextEntryId = automixPlaylist[static_cast<size_t>(nextLoadedIdx)].queueEntryId;
        AutomixTransitionRecipe nextRecipe;
        if (nextLoadedIdx < static_cast<int>(automixRecipes.size()))
            nextRecipe = automixRecipes[static_cast<size_t>(nextLoadedIdx)];
        if (automixEngine != nullptr)
            automixEngine->startMonitoring(automixActiveDeck, freeDeck, nextRecipe);
    }
    else if (automixEngine != nullptr)
    {
        automixEngine->setArmedStandby(automixActiveDeck);
    }

    const juce::String statusMsg = (automixPreloadedIndex < 0 && automixPlaylist.size() <= 1)
        ? LanguageManager::trUtf8("AutoMix activo · última pista en curso", "AutoMix active · final track playing")
        : automixAiReadyMessage(automixPlaylist.size());
    library.syncAutomixQueueSilently(automixPlaylist, automixCurrentIndex, automixPreloadedIndex, statusMsg);
}

void MainComponent::openSettings(int targetTab)
{
    if (settingsWindow != nullptr)
    {
        if (auto* content = dynamic_cast<SettingsModalComponent*>(settingsWindow->getContentComponent()))
            content->setActiveTab(targetTab);

        settingsWindow->toFront(true);
        return;
    }

    auto* modal = new SettingsModalComponent(audioEngine, midiManager, targetTab);
    juce::DialogWindow::LaunchOptions opt;
    opt.dialogTitle = LanguageManager::trUtf8("Preferencias de DiscNativePro", "DiscNativePro Preferences");
    opt.dialogBackgroundColour = juce::Colour::fromRGB(26, 29, 38);
    opt.content.setOwned(modal);
    opt.resizable = false;
    opt.useNativeTitleBar = true;
    opt.escapeKeyTriggersCloseButton = true;
    settingsWindow = opt.launchAsync();

    modal->onDownloadsFolderChanged = [this]() {
        library.scanDownloadsFolder();
    };

    juce::Component::SafePointer<MainComponent> safeThis(this);
    modal->onUpdateAvailabilityChanged = [safeThis](bool available) {
        if (safeThis != nullptr && !available)
            safeThis->updateNotification->clearAvailability();
    };

    // P36: el aviso de bienvenida se puede reabrir desde Preferencias > General.
    modal->onShowWelcome = [this]() {
        showWelcomeDialog();
    };

    modal->onLayoutModeSelected = [this](TopBarComponent::LayoutMode mode) {
        setLayoutMode(mode);
    };
    modal->onUiScaleChanged = [this](int) {
        applyUiScaleFromSettings();
    };
    modal->onResponsiveProfileChanged = [this](ResponsiveProfile) {
        hasInitializedProfile = false;
        resized();
    };

    modal->onWaveformFpsChanged = [this](int fps) {
        deck1.applyWaveformRefreshRate(fps);
        deck2.applyWaveformRefreshRate(fps);
        precisionWaves.applyRefreshRate(fps);
        mixer.getVerticalWaveform().applyRefreshRate(fps);
        mixer.getCenterColumn().applyRefreshRate(fps);
        ddj200Console.applyWaveformRefreshRate(fps);
    };

    modal->onClose = [this]() {
        if (settingsWindow != nullptr)
        {
            settingsWindow->closeButtonPressed();
        }
    };
}

void MainComponent::openPerfMonitor()
{
    if (perfMonitorWindow != nullptr)
    {
        perfMonitorWindow->toFront(true);
        return;
    }

    auto* modal = new PerfMonitorComponent(audioEngine, library);
    juce::DialogWindow::LaunchOptions opt;
    opt.dialogTitle = LanguageManager::trUtf8("Monitor de Rendimiento en Vivo", "Live Performance Monitor");
    opt.dialogBackgroundColour = juce::Colour::fromRGB(16, 18, 24);
    opt.content.setOwned(modal);
    opt.resizable = true;
    opt.useNativeTitleBar = true;
    opt.escapeKeyTriggersCloseButton = true;
    perfMonitorWindow = opt.launchAsync();
    if (perfMonitorWindow != nullptr)
        perfMonitorWindow->setResizeLimits(560, 400, 1200, 960);
}

void MainComponent::openRecommendedTracksDialog()
{
    if (recommendedWindow != nullptr)
    {
        recommendedWindow->toFront(true);
        return;
    }

    auto makeDeckSnapshot = [this](int deckIdx) -> AutomixRecommended::RecommendedDeckSnapshot {
        AutomixRecommended::RecommendedDeckSnapshot snap;
        const auto& player = audioEngine.getDeck(deckIdx);
        const auto& comp = (deckIdx == 0) ? deck1 : deck2;
        snap.loaded = player.isLoaded() || comp.isVideoModeActive();
        if (!snap.loaded)
            return snap;

        snap.file = player.getCurrentFile();
        snap.title = comp.getTrackTitle();
        snap.artist = comp.getTrackArtist();
        snap.bpm = (player.getOriginalBpm() >= 20.0) ? player.getOriginalBpm() : player.getBpm();
        snap.key = comp.getTrackKey();

        if (snap.file.existsAsFile())
        {
            CachedTrackMetadata meta;
            if (PortableCacheManager::getInstance().getTrack(snap.file, meta)
                || LibraryCacheManager::getInstance().getTrack(snap.file, meta))
            {
                if (snap.bpm < 20.0 && meta.bpm >= 20.0)
                    snap.bpm = meta.bpm;
                if ((snap.key.isEmpty() || snap.key == "--") && meta.key.isNotEmpty())
                    snap.key = meta.key;
                snap.meanEnergy = AutomixRecommended::computeMeanEnergy(meta.energyProfile);
            }
        }
        return snap;
    };

    const auto d1Snap = makeDeckSnapshot(0);
    const auto d2Snap = makeDeckSnapshot(1);

    int onAirDeckIdx = 0;
    if (automixActive)
    {
        onAirDeckIdx = (automixActiveDeck == 1) ? 1 : 0;
    }
    else if (d1Snap.loaded && d2Snap.loaded)
    {
        const bool d1Playing = deck1.isPlaying() || deck1.isVideoPlayingActive() || audioEngine.getDeck(0).isPlaying();
        const bool d2Playing = deck2.isPlaying() || deck2.isVideoPlayingActive() || audioEngine.getDeck(1).isPlaying();
        if (d2Playing && !d1Playing)
            onAirDeckIdx = 1;
        else if (d1Playing && !d2Playing)
            onAirDeckIdx = 0;
        else
            onAirDeckIdx = (audioEngine.getMixer().getCrossfader() > 0.0f) ? 1 : 0;
    }
    else if (d2Snap.loaded)
    {
        onAirDeckIdx = 1;
    }

    const auto& onAirSnap = (onAirDeckIdx == 0) ? d1Snap : d2Snap;
    const auto& nextSnap = (onAirDeckIdx == 0) ? d2Snap : d1Snap;

    const auto& rawQueue = library.getAutomixQueue();
    std::vector<AutomixRecommended::RecommendedQueueEntry> queueEntries;
    queueEntries.reserve(rawQueue.size());
    for (const auto& t : rawQueue)
    {
        AutomixRecommended::RecommendedQueueEntry e;
        e.queueEntryId = t.queueEntryId;
        e.file = t.file;
        e.title = t.title;
        e.artist = t.artist;
        e.bpm = t.bpm;
        e.key = t.key;
        e.meanEnergy = AutomixRecommended::computeMeanEnergy(t.energyProfile);
        queueEntries.push_back(std::move(e));
    }

    AutomixRecommended::RecommendedSeedInfo selectedSeed;
    if (const auto sel = library.getSelectedTrackItemForRecommendation())
    {
        selectedSeed.valid = true;
        selectedSeed.file = sel->file;
        selectedSeed.title = sel->title.isNotEmpty() ? sel->title : sel->file.getFileNameWithoutExtension();
        selectedSeed.artist = sel->artist;
        selectedSeed.bpm = sel->bpm;
        selectedSeed.key = sel->key;
        selectedSeed.meanEnergy = AutomixRecommended::computeMeanEnergy(sel->energyProfile);
        selectedSeed.originTag = LanguageManager::trUtf8("Selección", "Selected");
    }

    const auto seedSet = AutomixRecommended::resolveRecommendedSeeds(
        queueEntries, automixOnAirEntryId, automixNextEntryId, onAirSnap, nextSnap, selectedSeed);

    // Cargar únicamente archivos JSON de caché portable ya existentes en discos conectados (cero escaneo de audio)
    std::vector<UsbDrive> connectedDrives;
    if (seedSet.hasAnyValidSeed())
    {
        connectedDrives = UsbDriveScanner::getConnectedDrives();
        for (const auto& drv : connectedDrives)
        {
            if (drv.root.isDirectory() && PortableCacheManager::getCacheFileForRoot(drv.root).existsAsFile())
                PortableCacheManager::getInstance().preloadVolume(drv.root);
        }
    }

    // Mapa auxiliar de etiquetas de carpeta ya indexadas en UI (sin decodificar nada)
    std::unordered_map<juce::String, juce::String> uiFolderLabels;
    const auto uiItems = library.allLocalTrackItems();
    uiFolderLabels.reserve(uiItems.size());
    for (const auto& it : uiItems)
    {
        const auto k = AutomixQueueLogic::normalizePathKey(it.file);
        if (k.isNotEmpty() && it.folder.isNotEmpty())
            uiFolderLabels[k] = it.folder;
    }

    std::vector<AutomixRecommended::CachedTrackCandidate> cachedPool;
    if (seedSet.hasAnyValidSeed())
    {
        std::unordered_map<juce::String, size_t> pathToPoolIdx;
        auto ingestEntries = [&](const std::vector<std::pair<juce::File, CachedTrackMetadata>>& entries)
        {
            for (const auto& kv : entries)
            {
                const auto& file = kv.first;
                const auto& meta = kv.second;
                const auto key = AutomixQueueLogic::normalizePathKey(file);
                if (key.isEmpty())
                    continue;

                auto existingIt = pathToPoolIdx.find(key);
                if (existingIt != pathToPoolIdx.end())
                {
                    auto& dst = cachedPool[existingIt->second].meta;
                    if (dst.bpm < 20.0 && meta.bpm >= 20.0) dst.bpm = meta.bpm;
                    if ((dst.key.isEmpty() || dst.key == "--") && meta.key.isNotEmpty()) dst.key = meta.key;
                    if (dst.title.isEmpty() && meta.title.isNotEmpty()) dst.title = meta.title;
                    if (dst.artist.isEmpty() && meta.artist.isNotEmpty()) dst.artist = meta.artist;
                    if (dst.duration <= 0.0 && meta.duration > 0.0) dst.duration = meta.duration;
                    if (dst.energyProfile.empty() && !meta.energyProfile.empty()) dst.energyProfile = meta.energyProfile;
                    if (dst.sections.empty() && !meta.sections.empty())
                    {
                        dst.sections = meta.sections;
                        dst.structureSignature = meta.structureSignature;
                    }
                    if (dst.rating == 0 && meta.rating > 0) dst.rating = meta.rating;
                    continue;
                }

                juce::String folderLabel;
                if (auto fit = uiFolderLabels.find(key); fit != uiFolderLabels.end())
                    folderLabel = fit->second;

                const juce::File volRoot = PortableCacheManager::getInstance().resolveExternalVolumeRoot(file);
                juce::String driveDisplay;
                for (const auto& drv : connectedDrives)
                {
                    if (volRoot.isDirectory() && volRoot == drv.root)
                    {
                        driveDisplay = drv.name;
                        break;
                    }
                }

                AutomixRecommended::CachedTrackCandidate cand;
                cand.file = file;
                cand.meta = meta;
                if (folderLabel.isNotEmpty())
                {
                    cand.sourceDiskOrFolder = AutomixRecommended::extractShortDiskOrFolder(file, folderLabel, volRoot);
                }
                else if (driveDisplay.isNotEmpty())
                {
                    const auto parentName = file.getParentDirectory().getFileName();
                    cand.sourceDiskOrFolder = (parentName.isNotEmpty() && file.getParentDirectory() != volRoot)
                        ? (driveDisplay + " / " + parentName)
                        : driveDisplay;
                }
                else
                {
                    cand.sourceDiskOrFolder = AutomixRecommended::extractShortDiskOrFolder(file, {}, volRoot);
                }

                pathToPoolIdx[key] = cachedPool.size();
                cachedPool.push_back(std::move(cand));
            }
        };

        ingestEntries(PortableCacheManager::getInstance().getLoadedCachedEntries());
        ingestEntries(LibraryCacheManager::getInstance().getCachedEntriesSnapshot());
    }

    const double pitchRangePct = static_cast<double>(audioEngine.getPitchRange());
    const juce::File tempYtDir = YouTubeAudioDownloader::getInstance().getCacheFolder();
    auto sharedPool = std::make_shared<std::vector<AutomixRecommended::CachedTrackCandidate>>(std::move(cachedPool));
    const auto playedHistorySnapshot = automixPlayedHistory;

    auto queryFn = [sharedPool, d1Snap, d2Snap, queueEntries, seedSet, pitchRangePct, tempYtDir, playedHistorySnapshot](
                       AutomixRecommended::RecommendedSeedMode mode,
                       AutomixRecommended::RhythmDirection direction) -> AutomixRecommended::RecommendationBatch
    {
        const auto& seed = seedSet.activeSeed(mode);
        const auto excluded = AutomixRecommended::buildExcludedPathSet(d1Snap, d2Snap, queueEntries, seed);
        return AutomixRecommended::recommendTopTracks(*sharedPool, excluded, seed, pitchRangePct, 10, tempYtDir, direction, playedHistorySnapshot);
    };

    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    auto confirmFn = [safeThis](const std::vector<AutomixRecommended::RecommendedTrackResult>& selected)
    {
        if (safeThis == nullptr || selected.empty())
            return;

        std::vector<TrackItem> batch;
        batch.reserve(selected.size());
        for (const auto& rec : selected)
        {
            if (!rec.file.existsAsFile())
                continue;
            TrackItem item;
            item.file = rec.file;
            item.title = rec.title;
            item.artist = rec.artist;
            item.folder = rec.diskOrFolder;
            item.bpm = rec.bpm;
            item.key = rec.key;
            item.duration = rec.duration;
            item.rating = rec.rating;
            item.structureSignature = rec.structureSignature;
            batch.push_back(std::move(item));
        }

        if (!batch.empty())
            safeThis->library.addToAutomixQueue(batch);
    };

    auto cancelFn = [safeThis]()
    {
        if (safeThis != nullptr && safeThis->recommendedWindow != nullptr)
            safeThis->recommendedWindow->closeButtonPressed();
    };

    auto* modal = new RecommendedTracksDialog(seedSet, std::move(queryFn), std::move(confirmFn), std::move(cancelFn));
    juce::DialogWindow::LaunchOptions opt;
    opt.dialogTitle = LanguageManager::trUtf8("Temas recomendados", "Recommended tracks");
    opt.dialogBackgroundColour = juce::Colour::fromRGB(12, 13, 18);
    opt.content.setOwned(modal);
    opt.resizable = true;
    opt.useNativeTitleBar = true;
    opt.escapeKeyTriggersCloseButton = true;
    recommendedWindow = opt.launchAsync();
    if (recommendedWindow != nullptr)
    {
        recommendedWindow->setResizeLimits(660, 420, 980, 820);
        recommendedWindow->repaint();
    }
}

void MainComponent::showWelcomeDialog()
{
    if (welcomeWindow != nullptr)
    {
        welcomeWindow->toFront(true);
        return;
    }

    auto* modal = new WelcomeModalComponent();
    juce::DialogWindow::LaunchOptions opt;
    opt.dialogTitle = LanguageManager::trUtf8("Bienvenido a DiscNativePro", "Welcome to DiscNativePro");
    opt.dialogBackgroundColour = juce::Colour::fromRGB(26, 29, 38);
    opt.content.setOwned(modal);
    opt.resizable = false;
    opt.useNativeTitleBar = true;
    opt.escapeKeyTriggersCloseButton = true;
    welcomeWindow = opt.launchAsync();

    modal->onDismiss = [this]() {
        if (welcomeWindow != nullptr)
            welcomeWindow->closeButtonPressed();
    };
}

void MainComponent::openGridEditor(int deckIndex)
{
    openGridEditorWindow(audioEngine.getDeck(deckIndex), deckIndex, {});
}

// P45 (Notion #21): editor de beat grid sobre cualquier DeckPlayer — bandeja
// real (deckNumber 0/1) o deck de previsualización (deckNumber -1, título sin
// número). extraCleanup libera recursos del preview al cerrar la ventana.
void MainComponent::openGridEditorWindow(DeckPlayer& deck, int deckNumber,
                                         std::function<void()> extraCleanup)
{
    if (gridWindow != nullptr)
    {
        gridWindow->toFront(true);
        return;
    }

    auto* modal = new GridEditorComponent(deck, audioEngine, deckNumber);
    modal->setSize(720, 440);
    juce::DialogWindow::LaunchOptions opt;
    opt.dialogTitle = deckNumber >= 0
        ? LanguageManager::trUtf8("Editor de Beat Grid — Deck ", "Beat Grid Editor — Deck ")
          + juce::String(deckNumber + 1)
        : LanguageManager::trUtf8("Editor de Beat Grid", "Beat Grid Editor");
    opt.dialogBackgroundColour = juce::Colour::fromRGB(20, 22, 30);
    opt.content.setOwned(modal);
    opt.resizable = false;
    opt.useNativeTitleBar = true;
    opt.escapeKeyTriggersCloseButton = true;
    gridWindow = opt.launchAsync();

    modal->onClosed = [this, cleanup = std::move(extraCleanup)]() {
        if (cleanup)
            cleanup();
        if (gridWindow != nullptr)
            gridWindow->closeButtonPressed();
    };
}

void MainComponent::scheduleUpdateCheck()
{
    if (!UpdateService::isInternalUpdaterActive())
        return;

    // Diferido para no competir con el arranque del motor de audio.
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::Timer::callAfterDelay(3000, [safeThis]() {
        if (safeThis == nullptr)
            return;
        UpdateService::checkForUpdatesAsync([safeThis](const UpdateInfo& info) {
            if (safeThis != nullptr)
                safeThis->updateNotification->presentUpdate(info);
        });
    });
}

void MainComponent::toggleFullScreenMode()
{
    // Debounce: F11 con auto-repeticion (o doble clic rapido en el boton)
    // encadenaba entradas/salidas de kiosco y dejaba la ventana en un estado
    // raro, ademas de disparar el tooltip "Cerrar" de Windows al cambiar la
    // ventana bajo el cursor.
    static juce::uint32 lastToggleMs = 0;
    const juce::uint32 now = juce::Time::getMillisecondCounter();
    if (lastToggleMs != 0 && now - lastToggleMs < 500)
        return;
    lastToggleMs = now;

    auto& desktop = juce::Desktop::getInstance();

    if (desktop.getKioskModeComponent() == nullptr)
        desktop.setKioskModeComponent (getTopLevelComponent(), false);
    else
        desktop.setKioskModeComponent (nullptr);
}

void MainComponent::parentHierarchyChanged()
{
    // Sin esto el componente no tomaba el foco de teclado y keyPressed() no
    // recibia nada: ni F11 ni los atajos q/w/p/o/x/c/v.
    if (isShowing())
        grabKeyboardFocus();
}

void MainComponent::runLivePerfDiagnostic(const juce::File& outReportFile, std::function<void()> onDone)
{
    auto diagDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("discnativepro_live_diag");
    diagDir.deleteRecursively();
    diagDir.createDirectory();

    auto writeWav = [](const juce::File& file, double durSec)
    {
        juce::WavAudioFormat wf;
        if (auto out = file.createOutputStream())
        {
            std::unique_ptr<juce::AudioFormatWriter> w(wf.createWriterFor(out.release(), 44100.0, 2, 16, {}, 0));
            if (w != nullptr)
            {
                constexpr int chunk = 44100;
                juce::AudioBuffer<float> buf(2, chunk);
                const int total = (int)(durSec * 44100.0);
                for (int off = 0; off < total; off += chunk)
                {
                    const int n = juce::jmin(chunk, total - off);
                    for (int i = 0; i < n; ++i)
                    {
                        const double t = (double)(off + i) / 44100.0;
                        const double beat = std::fmod(t, 0.5);
                        const float kick = (beat < 0.08) ? (float)(0.5 * std::exp(-beat * 35.0) * std::sin(2.0 * juce::MathConstants<double>::pi * 60.0 * beat)) : 0.0f;
                        const float pad = (float)(0.18 * std::sin(2.0 * juce::MathConstants<double>::pi * 220.0 * t));
                        buf.setSample(0, i, kick + pad);
                        buf.setSample(1, i, kick + pad * 0.9f);
                    }
                    w->writeFromAudioSampleBuffer(buf, 0, n);
                }
            }
        }
    };

    const auto wav1 = diagDir.getChildFile("diag_d1.wav");
    const auto wav2 = diagDir.getChildFile("diag_d2.wav");
    writeWav(wav1, 210.0);
    writeWav(wav2, 210.0);

    setLayoutMode(TopBarComponent::LayoutMode::Waves, false);
    PerfMonitor::getInstance().setEnabled(true);
    openPerfMonitor();

    struct DiagState
    {
        int phase { 0 };
        int ticks { 0 };
        juce::File dir;
        juce::File outFile;
        std::function<void()> finishCb;
        std::unique_ptr<juce::Timer> driver;
    };
    auto state = std::make_shared<DiagState>();
    state->dir = diagDir;
    state->outFile = outReportFile;
    state->finishCb = std::move(onDone);

    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    struct DriverTimer : public juce::Timer
    {
        std::function<void()> fn;
        void timerCallback() override { if (fn) fn(); }
    };
    auto* t = new DriverTimer();
    state->driver.reset(t);

    audioEngine.ensureAudioDeviceRunning();
    auto& d1 = audioEngine.getDeck(0);
    d1.loadFile(wav1);
    d1.setEqStemUiActive(true);
    d1.setPosition(30.0);
    d1.requestStemsSeparation("diag_live_d1", true);

    t->fn = [safeThis, state, wav2]()
    {
        if (safeThis == nullptr)
        {
            state->driver->stopTimer();
            return;
        }
        auto& d1 = safeThis->audioEngine.getDeck(0);
        auto& d2 = safeThis->audioEngine.getDeck(1);
        ++state->ticks;

        if (state->phase == 0)
        {
            if (d1.isStemsReady() || state->ticks > 150)
            {
                d1.play();
                state->phase = 1;
                state->ticks = 0;
            }
            return;
        }

        if (state->phase == 1)
        {
            if (state->ticks == 2)
            {
                d2.loadFile(wav2);
                d2.setEqStemUiActive(true);
                d2.requestStemsSeparation("diag_live_d2", true);
            }
            const auto tel = StemSeparationService::getInstance().getTelemetry();
            if ((state->ticks >= 3 && tel.active && tel.completedSplits >= 1) || state->ticks > 40)
            {
                PerfMonitor::getInstance().resetPeaks();
                state->phase = 2;
                state->ticks = 0;
            }
            return;
        }

        if (state->phase == 2 && state->ticks >= 30)
        {
            state->driver->stopTimer();
            juce::String report;
            if (safeThis->perfMonitorWindow != nullptr)
            {
                if (auto* pm = dynamic_cast<PerfMonitorComponent*>(safeThis->perfMonitorWindow->getContentComponent()))
                    report = pm->buildClipboardReport();
            }
            if (report.isEmpty())
            {
                PerfMonitorComponent pmFallback(safeThis->audioEngine, safeThis->library);
                pmFallback.refreshTelemetry();
                report = pmFallback.buildClipboardReport();
            }
            state->outFile.replaceWithText(report);
            d1.pause();
            d1.unloadFile();
            d2.unloadFile();
            state->dir.deleteRecursively();
            if (state->finishCb)
                state->finishCb();
        }
    };
    t->startTimer(150);
}

void MainComponent::runAutomixVisualSnapshotDiagnostic(const juce::File& outPngFile,
                                                        std::function<void()> onDone,
                                                        bool openCurvaMix)
{
    auto diagDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("discnativepro_automix_snap");
    diagDir.deleteRecursively();
    diagDir.createDirectory();

    auto writeBeatTrack = [](const juce::File& file, double bpm, double durSec, bool bassDominant)
    {
        constexpr double sr = 48000.0;
        const double beatSec = 60.0 / bpm;
        juce::WavAudioFormat wf;
        if (auto out = file.createOutputStream())
        {
            std::unique_ptr<juce::AudioFormatWriter> w(wf.createWriterFor(out.release(), sr, 2, 16, {}, 0));
            if (w != nullptr)
            {
                constexpr int chunk = 48000;
                juce::AudioBuffer<float> buf(2, chunk);
                const int total = static_cast<int>(durSec * sr);
                for (int off = 0; off < total; off += chunk)
                {
                    const int n = juce::jmin(chunk, total - off);
                    for (int i = 0; i < n; ++i)
                    {
                        const double t = static_cast<double>(off + i) / sr;
                        const double bPos = std::fmod(t, beatSec);
                        const float kick = (bPos < 0.09)
                            ? static_cast<float>(0.65 * std::exp(-bPos * 32.0) * std::sin(juce::MathConstants<double>::twoPi * 62.0 * bPos))
                            : 0.0f;
                        const float midTone = static_cast<float>((bassDominant ? 0.20 : 0.35)
                            * std::sin(juce::MathConstants<double>::twoPi * (440.0 + 180.0 * std::sin(0.25 * t)) * t));
                        const float hiHat = ((std::fmod(t, beatSec * 0.5) > beatSec * 0.25) && (std::fmod(t, beatSec * 0.5) < beatSec * 0.29))
                            ? static_cast<float>(0.28 * std::sin(juce::MathConstants<double>::twoPi * 6200.0 * t))
                            : 0.0f;
                        const float s = juce::jlimit(-0.95f, 0.95f, kick + midTone + hiHat);
                        buf.setSample(0, i, s);
                        buf.setSample(1, i, s * 0.95f);
                    }
                    w->writeFromAudioSampleBuffer(buf, 0, n);
                }
            }
        }
    };

    const auto wav1 = diagDir.getChildFile("snap_d1_83bpm.wav");
    const auto wav2 = diagDir.getChildFile("snap_d2_76_9bpm.wav");
    writeBeatTrack(wav1, 83.0, 96.0, true);
    writeBeatTrack(wav2, 76.9, 96.0, false);

    const bool prevRgb1 = WaveformTheme::isRgbBlended(0);
    const bool prevRgb2 = WaveformTheme::isRgbBlended(1);
    WaveformTheme::setRuntimePreviewRgbBlended(0, true);
    WaveformTheme::setRuntimePreviewRgbBlended(1, true);
    setSnapshotConsoleMode(TopBarComponent::LayoutMode::Ddj200, openCurvaMix);
    audioEngine.ensureAudioDeviceRunning();

    // Poblar filas de biblioteca y cola AutoMix de demostración si está vacía
    {
        std::vector<TrackItem> demo;
        struct Row { const char* title; const char* artist; const char* key; double bpm; double dur; };
        const Row rows[] = {
            { "Midnight Groove", "Solomun", "8A", 124.0, 228.0 },
            { "Solar Pulse", "Black Coffee", "9A", 122.5, 245.0 },
            { "Velvet Horizon", "Dixon", "8B", 125.2, 212.0 },
            { "Neon Skyline", "RUFUS DU SOL", "7A", 121.0, 260.0 },
            { "Deep Echoes", "Tale Of Us", "6A", 124.0, 236.0 },
            { "Amber Dawn", "Kiasmos", "9B", 120.0, 250.0 },
            { "Pulse Drive", "Jamie Jones", "10A", 126.0, 218.0 },
            { "Club Mirage", "Stephan Bodzin", "8A", 123.5, 274.0 }
        };
        for (int i = 0; i < 8; ++i)
        {
            TrackItem item;
            item.id = "snap_" + juce::String(i);
            item.title = rows[i].title;
            item.artist = rows[i].artist;
            item.album = "Midnight Sessions";
            item.key = rows[i].key;
            item.bpm = rows[i].bpm;
            item.duration = rows[i].dur;
            item.rating = (i % 4) + 2;
            item.file = diagDir.getChildFile("demo_" + juce::String(i) + ".wav");
            demo.push_back(std::move(item));
        }
        library.setSnapshotDemoData(demo, 6);
    }

    auto& d1 = audioEngine.getDeck(0);
    auto& d2 = audioEngine.getDeck(1);
    d1.loadFile(wav1);
    d2.loadFile(wav2);
    d1.setGridBpm(83.0);
    d1.setFirstBeatOffset(0.0);
    d1.setKeylock(true);
    d2.setGridBpm(76.9);
    d2.setFirstBeatOffset(0.0);
    d2.setKeylock(true);
    d2.setManualMixOutSeconds(8.0, false);
    // Desfase intencional de +2 beats antes del PreAligning para probar alineación 1<->1
    d1.setPosition(2.0 * (60.0 / 83.0), false);
    d2.setPosition(6.2, false);
    audioEngine.setCrossfader(1.0f, true);
    d2.play();

    if (automixEngine != nullptr)
    {
        AutomixTransitionRecipe recipe;
        recipe.preferredBeats = 16;
        automixEngine->startMonitoring(1, 0, recipe);
    }

    struct SnapState
    {
        int ticks { 0 };
        bool captured { false };
        juce::File dir;
        juce::File outPng;
        bool prevRgb1 { false };
        bool prevRgb2 { false };
        std::function<void()> finishCb;
        std::unique_ptr<juce::Timer> driver;
    };
    auto state = std::make_shared<SnapState>();
    state->dir = diagDir;
    state->outPng = outPngFile;
    state->prevRgb1 = prevRgb1;
    state->prevRgb2 = prevRgb2;
    state->finishCb = std::move(onDone);

    auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    struct DriverTimer : public juce::Timer
    {
        std::function<void()> fn;
        void timerCallback() override { if (fn) fn(); }
    };
    auto* t = new DriverTimer();
    state->driver.reset(t);

    t->fn = [safeThis, state]()
    {
        if (safeThis == nullptr)
        {
            state->driver->stopTimer();
            return;
        }
        ++state->ticks;
        auto& d1 = safeThis->audioEngine.getDeck(0);
        auto& d2 = safeThis->audioEngine.getDeck(1);
        d1.setGridBpm(83.0);
        d1.setFirstBeatOffset(0.0);
        d2.setGridBpm(76.9);
        d2.setFirstBeatOffset(0.0);

        const float xf = safeThis->audioEngine.getMixer().getCrossfader();
        const bool inMiddleCrossfade = (safeThis->automixEngine != nullptr
                                        && safeThis->automixEngine->isTransitioning()
                                        && std::abs(xf) < 0.70f);
        if (!state->captured && (inMiddleCrossfade || state->ticks >= 140))
        {
            state->captured = true;
            state->driver->stopTimer();
            safeThis->ddj200Console.repaint();
            auto img = safeThis->createComponentSnapshot(safeThis->getLocalBounds());
            state->outPng.deleteFile();
            if (auto stream = std::unique_ptr<juce::FileOutputStream>(state->outPng.createOutputStream()))
            {
                juce::PNGImageFormat png;
                png.writeImageToStream(img, *stream);
            }
            if (safeThis->automixEngine != nullptr)
                safeThis->automixEngine->stop();
            d1.pause();
            d2.pause();
            d1.unloadFile();
            d2.unloadFile();
            WaveformTheme::setRuntimePreviewRgbBlended(0, state->prevRgb1);
            WaveformTheme::setRuntimePreviewRgbBlended(1, state->prevRgb2);
            state->dir.deleteRecursively();
            if (state->finishCb)
                state->finishCb();
        }
    };
    t->startTimer(60);
}

void MainComponent::runRecommendedDialogSnapshotDiagnostic(const juce::File& outPngFile, std::function<void()> onDone)
{
    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("discnativepro_rec_snap");
    tmpDir.deleteRecursively();
    tmpDir.createDirectory();

    std::vector<AutomixRecommended::CachedTrackCandidate> synthPool;
    auto addMock = [&](const juce::String& folder, const juce::String& name,
                       const juce::String& artist, double bpm, const juce::String& key,
                       const juce::String& sig, float energy)
    {
        const auto dir = tmpDir.getChildFile(folder);
        dir.createDirectory();
        const auto f = dir.getChildFile(name + ".mp3");
        f.replaceWithText("mock_audio");
        CachedTrackMetadata m;
        m.title = name;
        m.artist = artist;
        m.bpm = bpm;
        m.key = key;
        m.duration = 234.0;
        m.structureSignature = sig;
        m.energyProfile = { energy };
        AutomixRecommended::CachedTrackCandidate c;
        c.file = f;
        c.meta = m;
        c.sourceDiskOrFolder = "USB_DJ / " + folder;
        synthPool.push_back(std::move(c));
    };

    addMock("House", "Midnight Groove", "Solomun", 124.0, "8A / Am", "I2-V8-B2-D8-O2", 0.72f);
    addMock("Afro", "Solar Pulse", "Black Coffee", 122.5, "9A / Em", "I2-V8-D8-O2", 0.70f);
    addMock("Indie", "Velvet Horizon", "Dixon", 125.2, "8B / C", "I4-V8-B4-O2", 0.75f);
    addMock("Tech", "Bassline Theory", "Jamie Jones", 126.0, "7A / Dm", "I2-D8-B4-O2", 0.78f);

    AutomixRecommended::RecommendedSeedSet seeds;
    seeds.continueQueueSeed.valid = true;
    seeds.continueQueueSeed.title = "Nightfall Intro";
    seeds.continueQueueSeed.artist = "Keinemusik";
    seeds.continueQueueSeed.bpm = 124.0;
    seeds.continueQueueSeed.key = "8A / Am";
    seeds.continueQueueSeed.originTag = "Cola";
    seeds.mixNowSeed.valid = true;
    seeds.mixNowSeed.title = "Current Club Mix";
    seeds.mixNowSeed.bpm = 125.0;
    seeds.mixNowSeed.key = "8A";
    seeds.mixNowSeed.originTag = "ON AIR";
    seeds.hasSeparateOptions = true;

    RecommendedTracksDialog dlg(
        seeds,
        [synthPool, seeds](AutomixRecommended::RecommendedSeedMode mode,
                           AutomixRecommended::RhythmDirection direction) {
            return AutomixRecommended::recommendTopTracks(synthPool, {}, seeds.activeSeed(mode), 10.0, 10, {}, direction);
        },
        {},
        {});
    dlg.setSize(740, 560);
    dlg.resized();
    auto img = dlg.createComponentSnapshot(dlg.getLocalBounds());
    outPngFile.deleteFile();
    if (auto stream = std::unique_ptr<juce::FileOutputStream>(outPngFile.createOutputStream()))
    {
        juce::PNGImageFormat png;
        png.writeImageToStream(img, *stream);
    }
    tmpDir.deleteRecursively();
    if (onDone)
        onDone();
}
