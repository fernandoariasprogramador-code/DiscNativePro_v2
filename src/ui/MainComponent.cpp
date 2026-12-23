#include "MainComponent.h"
#include "../audio/SamplerBank.h"
#include "MidiModalComponent.h"
#include "SettingsModalComponent.h"
#include "PerfMonitorComponent.h"
#include "GridEditorComponent.h"
#include "WelcomeModalComponent.h"
#include "CoverArtGenerator.h"
#include "../services/LanguageManager.h"
#include "../services/AIService.h"
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include "../services/YouTubeService.h"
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
      deck1(0, audioEngine.getDeck(0), audioEngine, UiPalette::accentBright),
      deck2(1, audioEngine.getDeck(1), audioEngine, juce::Colour::fromRGB(148, 163, 184)),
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
        automixActive = false;
        automixCurrentIndex = -1;
        automixPlaylist.clear();
        automixRecipes.clear();
        library.setAutomixRunning(false);
        library.setAutomixPlayingIndex(-1);
        library.setQueueMessage(LanguageManager::trUtf8(
            "Control manual del crossfader activo",
            "Manual crossfader control active"));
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

    // FX Panel toggle
    topBar.onFxClicked = [this]() {
        isFxPanelVisible = !isFxPanelVisible;
        topBar.setFxActive(isFxPanelVisible);
        fxPanel.setVisible(isFxPanelVisible);
        resized();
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
    };
    deck2.onFileLoaded = [this](const juce::File& file, double detectedBpm) {
        library.updateTrackBpm(file, detectedBpm);
        library.updateTrackKey(file, deck2.getTrackKey());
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
        stopAutomix();
    };
    library.onSmartAutomix = [this]() {
        startSmartAutomix();
    };
    library.onAutomixTracksReady = [this](const std::vector<TrackItem>& analyzedTracks, bool useAI) {
        startSmartAutomixFromBatch(analyzedTracks, useAI);
    };
    library.onAutomixQueueChanged = [this](const std::vector<TrackItem>& newQueue) {
        if (!automixActive)
            return;
        automixPlaylist = newQueue;
        if (automixPlaylist.empty())
        {
            stopAutomix();
            return;
        }
        const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
        const int searchStart = automixCurrentIndex + 1;
        automixRecipes.clear();

        if (searchStart >= 0 && searchStart < static_cast<int>(automixPlaylist.size()))
        {
            const auto& freePlayer = audioEngine.getDeck(freeDeck);
            // Si ya está precargada la misma pista válida en el plato libre, no recargarla en caliente.
            if (automixPreloadedIndex >= searchStart
                && automixPreloadedIndex < static_cast<int>(automixPlaylist.size())
                && freePlayer.isLoaded()
                && freePlayer.getCurrentFile() == automixPlaylist[static_cast<size_t>(automixPreloadedIndex)].file)
            {
                return;
            }

            int loadedIdx = -1;
            if (loadNextValidAutomixTrack(searchStart, freeDeck, loadedIdx))
            {
                automixPreloadedIndex = loadedIdx;
                if (automixEngine != nullptr)
                    automixEngine->startMonitoring(automixActiveDeck, freeDeck);
            }
            else
            {
                automixPreloadedIndex = -1;
            }
        }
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

        // addToAutomixQueue no dispara onAutomixQueueChanged: se replica el
        // preload del deck libre para que la cola siga viva si AutoMix corre.
        if (automixActive)
        {
            automixPlaylist = library.getAutomixQueue();
            const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
            const int nextIndex = automixCurrentIndex + 1;
            if (nextIndex >= 0 && nextIndex < (int)automixPlaylist.size())
            {
                if (freeDeck == 0)
                    deck1.loadAudioFile(automixPlaylist[static_cast<size_t>(nextIndex)].file,
                                        DeckComponent::LoadOrigin::Automix);
                else
                    deck2.loadAudioFile(automixPlaylist[static_cast<size_t>(nextIndex)].file,
                                        DeckComponent::LoadOrigin::Automix);
            }
        }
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

    // Si solo quedaba 1 pista válida en reproducción (sin entrante precargada) y ya terminó, cerrar Automix limpio.
    if (automixPreloadedIndex < 0
        && !automixEngine->isActive()
        && !audioEngine.getDeck(automixActiveDeck).isPlaying())
    {
        stopAutomix();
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

void MainComponent::resized()
{
    auto area = getLocalBounds();

    // 1. Top Bar header (40px)
    topBar.setBounds(area.removeFromTop(40));

    float totalRemainingHeight = static_cast<float>(area.getHeight());
    int libHeight = juce::jlimit(190, 480, static_cast<int>(totalRemainingHeight * (isFxPanelVisible ? 0.35f : 0.41f)));
    if (currentLayoutMode == TopBarComponent::LayoutMode::Ddj200)
    {
        const int bottomExtras = (isFxPanelVisible ? 54 : 0) + (isSamplerPanelVisible ? 76 : 0);
        const int splitterH = 8;
        const int availSplit = juce::jmax(340, area.getHeight() - bottomExtras - splitterH);
        const int minConsoleH = juce::jmin(250, availSplit - 160);
        const int maxConsoleH = juce::jmax(minConsoleH, availSplit - 165);
        const int consoleH = juce::jlimit(minConsoleH, maxConsoleH,
                                          static_cast<int>(static_cast<float>(availSplit) * ddj200SplitRatio));
        libHeight = juce::jmax(165, availSplit - consoleH);
    }
    // P58: en modo ONDA la fila decks+mixer tiene altura fija (~300 px) y
    // todo lo demas va al browser (sin bajar de su minimo de 190 px).
    else if (isWavesViewVisible)
    {
        const int bottomExtras = (isFxPanelVisible ? 54 : 0) + (isSamplerPanelVisible ? 76 : 0);
        // F12: la fila vuelve a 300 px (P75 la habia bajado a 260 para darle
        // 40 px al browser); con 260 el peor caso del deck (secciones + stems)
        // no cabe y la fila KEY/BEAT GRID quedaba en ~4 px.
        // ONDA: la franja de ondas se calcula UNA sola vez sobre el alto total
        // (tras la top bar) y se reutiliza al colocar precisionWaves más abajo.
        // Antes había dos cálculos (wavesH aquí y wavesHeight abajo sobre un
        // area ya reducido) y la diferencia quedaba como hueco ocioso entre
        // el sampler y las bandejas.
        wavesHeight = juce::jlimit(105, 150, static_cast<int>(area.getHeight()) * 3 / 10);
        libHeight = juce::jmax(190, static_cast<int>(area.getHeight()) - wavesHeight - 6
                                       - kWaveDeckRowHeight - bottomExtras - 8); // 8 = area.reduce(6,4)
    }
    library.setBounds(area.removeFromBottom(libHeight));

    // 3. Optional FX Strip (54px) directly below Decks/Mixer and above Library (djay Pro style)
    if (isFxPanelVisible)
    {
        fxPanel.setBounds(area.removeFromBottom(54).reduced(6, 2));
    }

    // 3b. Optional Sampler Strip (76px) above Library
    if (isSamplerPanelVisible)
    {
        samplerPanel.setBounds(area.removeFromBottom(76).reduced(6, 2));
    }

    // 4. Center workspace: DDJ-200 console OR Deck 1 / Center Mixer / Deck 2
    if (currentLayoutMode == TopBarComponent::LayoutMode::Ddj200)
    {
        ddj200Splitter.setBounds(area.removeFromBottom(8));
        ddj200Console.setBounds(area);
    }
    else
    {
        area.reduce(6, 4);

        // P48: franja de ondas full-width arriba del workspace; decks y mixer
        // quedan debajo con el alto restante (proporciones sujetas a iteracion
        // visual con el usuario).
        if (isWavesViewVisible)
        {
            precisionWaves.setBounds(area.removeFromTop(wavesHeight));
            area.removeFromTop(6);
            // F12: la fila decks+mixer usa kWaveDeckRowHeight (300 px), la misma
            // base que libHeight; el browser se queda con el resto.
            area = area.removeFromTop(juce::jmin(kWaveDeckRowHeight, area.getHeight()));
        }

        // P60: en ONDA el centro se comprime (180 px) y las bandejas crecen.
        int mixerWidth = isWavesViewVisible ? 372 : 508; // 96 + centro + 96
        int deckWidth = (area.getWidth() - mixerWidth - 12) / 2;

        deck1.setBounds(area.removeFromLeft(deckWidth));
        area.removeFromLeft(6);

        mixer.setBounds(area.removeFromLeft(mixerWidth));
        area.removeFromLeft(6);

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
    auto& targetComp = (targetDeckIdx == 0) ? deck1 : deck2;
    auto& targetPlayer = audioEngine.getDeck(targetDeckIdx);

    for (int idx = std::max(0, startIdx); idx < static_cast<int>(automixPlaylist.size()); ++idx)
    {
        const auto& candidate = automixPlaylist[static_cast<size_t>(idx)];
        if (!candidate.file.existsAsFile()
            || candidate.file.getFileExtension().equalsIgnoreCase(".part")
            || candidate.file.getSize() <= 0)
        {
            juce::Logger::writeToLog("Automix: saltando pista inválida o no descargada (" + candidate.title + ")");
            continue;
        }

        targetComp.loadAudioFile(candidate.file, DeckComponent::LoadOrigin::Automix);
        if (targetPlayer.isLoaded() && !targetComp.isVideoModeActive())
        {
            outLoadedIdx = idx;
            return true;
        }

        juce::Logger::writeToLog("Automix: error al cargar pista en bandeja, saltando (" + candidate.file.getFileName() + ")");
    }
    return false;
}

void MainComponent::startAutomix(const std::vector<TrackItem>& tracks,
                                 const std::vector<AutomixTransitionRecipe>& recipes)
{
    if (tracks.empty())
        return;

    if (automixEngine != nullptr)
        automixEngine->stop();

    automixPlaylist = tracks;
    automixRecipes = recipes;
    automixPreloadedIndex = -1;
    automixActive = true;

    // Regla 4: desactivar Tempo Blend para nunca alterar la velocidad de la pista saliente A
    audioEngine.setTempoBlend(false);

    const bool d1AudioPlaying = audioEngine.getDeck(0).isLoaded() && audioEngine.getDeck(0).isPlaying();
    const bool d2AudioPlaying = audioEngine.getDeck(1).isLoaded() && audioEngine.getDeck(1).isPlaying();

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
            stopAutomix();
            library.setQueueMessage(LanguageManager::trUtf8(
                "No hay pistas válidas para iniciar Automix",
                "No valid tracks to start Automix"));
            return;
        }

        automixActiveDeck = playingDeck;
        automixCurrentIndex = -1;
        automixPreloadedIndex = loadedIdx;
        library.setAutomixPlayingIndex(-1);

        if (automixEngine != nullptr)
            automixEngine->startMonitoring(playingDeck, otherDeck, recipeAt(loadedIdx));
    }
    else
    {
        int firstIdx = -1;
        if (!loadNextValidAutomixTrack(0, 0, firstIdx))
        {
            stopAutomix();
            library.setQueueMessage(LanguageManager::trUtf8(
                "No hay pistas válidas para iniciar Automix",
                "No valid tracks to start Automix"));
            return;
        }

        automixActiveDeck = 0;
        automixCurrentIndex = firstIdx;
        audioEngine.getDeck(0).play();
        audioEngine.setCrossfader(-1.0f);

        int secondIdx = -1;
        if (loadNextValidAutomixTrack(firstIdx + 1, 1, secondIdx))
        {
            automixPreloadedIndex = secondIdx;
            if (automixEngine != nullptr)
                automixEngine->startMonitoring(0, 1, recipeAt(secondIdx));
        }

        library.setAutomixPlayingIndex(firstIdx);
    }

    library.setAutomixRunning(true);
}

void MainComponent::stopAutomix()
{
    if (automixEngine != nullptr)
        automixEngine->stop();
    automixActive = false;
    automixCurrentIndex = -1;
    automixPreloadedIndex = -1;
    automixPlaylist.clear();
    automixRecipes.clear();

    library.setAutomixRunning(false);
    library.setAutomixPlayingIndex(-1);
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
    automixActiveDeck = outIdx;
    automixCurrentIndex = -1;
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

    // Paso 4: ordenar con niveles BPM (x1 primero, x2/÷2 último recurso), Camelot, energía y rating
    const double pitchRangePct = static_cast<double>(audioEngine.getPitchRange());
    const auto chained = AIService::orderCandidatesChain(ctx, validCandidates, false, pitchRangePct);
    std::vector<TrackItem> orderedTracks;
    orderedTracks.reserve(std::min<size_t>(100, chained.size()));
    std::vector<CandidateTrackInfo> orderedCandidates;
    orderedCandidates.reserve(std::min<size_t>(100, chained.size()));
    for (const auto& sc : chained)
    {
        if (orderedTracks.size() >= 100)
            break;
        orderedTracks.push_back(validItems[static_cast<size_t>(sc.originalIndex)]);
        orderedCandidates.push_back(sc.item);
    }

    if (orderedTracks.empty())
        orderedTracks = validItems;

    // Sin IA explícita (botón "Comenzar Automix") o si la IA no está configurada:
    // poblar la cola ordenada, actualizar panel Automix y arrancar de inmediato.
    if (!useAI || !AIService::isEnabled() || !AIService::isConfigured())
    {
        library.setAutomixQueue(orderedTracks);
        library.updateAutomixPanelWidgets();
        library.setQueueMessage(
            LanguageManager::trUtf8("AutoMix: ", "AutoMix: ")
            + juce::String((int) orderedTracks.size())
            + LanguageManager::trUtf8(" pistas ordenadas", " tracks ordered"));
        startAutomix(orderedTracks);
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
        safeThis->library.setQueueMessage(
            LanguageManager::trUtf8("AutoMix IA: ", "Smart AutoMix: ")
            + juce::String((int) matched.size())
            + LanguageManager::trUtf8(" pistas listas", " tracks ready"));
        safeThis->startAutomix(matched, matchedRecipes);
    });
}

void MainComponent::onAutomixTransitionDone(int newActiveDeckIdx)
{
    if (!automixActive)
        return;

    automixActiveDeck = newActiveDeckIdx;
    automixCurrentIndex = (automixPreloadedIndex >= 0) ? automixPreloadedIndex : (automixCurrentIndex + 1);
    automixPreloadedIndex = -1;
    library.setAutomixPlayingIndex(automixCurrentIndex);

    const int freeDeck = (automixActiveDeck == 0) ? 1 : 0;
    int nextLoadedIdx = -1;
    if (!loadNextValidAutomixTrack(automixCurrentIndex + 1, freeDeck, nextLoadedIdx))
    {
        // Última pista válida sonando: dejarla terminar naturalmente y limpiar la cola
        automixActive = false;
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::Timer::callAfterDelay(1500, [safeThis]() {
            if (safeThis == nullptr)
                return;
            safeThis->library.setAutomixRunning(false);
            safeThis->library.setAutomixPlayingIndex(-1);
            safeThis->library.clearAutomixQueue();
        });
        return;
    }

    automixPreloadedIndex = nextLoadedIdx;
    AutomixTransitionRecipe nextRecipe;
    if (nextLoadedIdx < static_cast<int>(automixRecipes.size()))
        nextRecipe = automixRecipes[static_cast<size_t>(nextLoadedIdx)];

    if (automixEngine != nullptr)
        automixEngine->startMonitoring(automixActiveDeck, freeDeck, nextRecipe);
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
