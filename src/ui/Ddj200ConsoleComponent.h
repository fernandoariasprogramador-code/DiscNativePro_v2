#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/AudioEngine.h"
#include "../midi/MidiManager.h"
#include "../services/LanguageManager.h"
#include "ScrollingWaveform.h"
#include "OverviewWaveform.h"
#include "AiMixControlPanel.h"
#include "MarqueeLabel.h"
#include "DjButton.h"
#include "VuMeter.h"
#include <array>
#include <functional>
#include <memory>

class Ddj200ConsoleComponent : public juce::Component,
                               public juce::Timer,
                               public juce::FileDragAndDropTarget,
                               public juce::DragAndDropTarget,
                               public LanguageManager::Listener
{
public:
    enum class PadMode : int
    {
        HotCue = 0,
        BeatLoop = 1,
        BeatJump = 2,
        Sampler = 3
    };

    Ddj200ConsoleComponent(AudioEngine& engine, MidiManager& midiMgr);
    ~Ddj200ConsoleComponent() override;

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void visibilityChanged() override;
    void languageChanged() override;
    void refreshLanguage();

    // Drag & Drop (archivos del sistema + tracks de biblioteca)
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    bool isInterestedInDragSource(const SourceDetails& dragSourceDetails) override;
    void itemDragEnter(const SourceDetails& dragSourceDetails) override;
    void itemDragExit(const SourceDetails& dragSourceDetails) override;
    void itemDropped(const SourceDetails& dragSourceDetails) override;

    // Acciones externas (desde MIDI o MainComponent)
    void cyclePadMode(int deckIndex);
    PadMode getPadMode(int deckIndex) const;
    void handleHardwarePad(int deckIndex, int padIndex, bool shifted, bool isNoteOn);
    void toggleTransitionFx();
    void triggerPhraseSync();
    void toggleHeadphoneMasterCue();
    void toggleAiHook();
    void setHardwareShiftHeld(bool held);
    bool isShiftActive() const;
    bool isAiHookActive() const { return aiHookEngaged; }
    void setAiMixMode(bool active);
    bool isAiMixMode() const { return aiMixMode; }
    void applyWaveformRefreshRate(int fps) { dualWaveform.applyRefreshRate(fps); }
    void applyUiScale();
    AiMixControlPanel& getAiMixPanel() { return aiMixPanel; }
    std::function<void()> onMixOutEdited;

    // Callbacks delegados hacia MainComponent / DeckComponent
    std::function<void(int deckIndex, const juce::File& file)> onLoadAudioFile;
    std::function<void(int deckIndex, const struct YouTubeSearchResult& video)> onLoadYouTubeVideo;
    std::function<void(int deckIndex)> onTogglePlayPause;
    std::function<void(int deckIndex)> onTriggerCue;
    std::function<void(int deckIndex)> onEditGrid;
    std::function<void()> onSplitMonoChanged;

    // Sub-componentes hardware expuestos internamente
    class JogWidget;
    class KnobWidget;
    class VerticalFaderWidget;
    class CrossfaderWidget;
    class RoundLedButton;
    class PadButton;

private:
    struct DeckUi
    {
        // Header compacto superior
        MarqueeLabel titleLabel;
        MarqueeLabel artistLabel;
        juce::Label bpmLabel;
        juce::Label keyBadge;
        juce::Label timeLabel;
        DjButton keyLockBtn { "KEY" };
        DjButton gridBtn { "GRID" };
        DjButton rangeBtn { juce::String::fromUTF8("\xC2\xB1" "10%") };

        // Controles hardware DDJ-200
        std::unique_ptr<JogWidget> jog;
        std::unique_ptr<RoundLedButton> shiftBtn;
        std::unique_ptr<RoundLedButton> beatSyncBtn;
        std::unique_ptr<RoundLedButton> cueBtn;
        std::unique_ptr<RoundLedButton> playBtn;
        std::unique_ptr<VerticalFaderWidget> tempoFader;

        // Barra selectora de modo de pads + 8 Performance Pads (2x4)
        std::array<DjButton, 4> modeTabs;
        std::array<std::unique_ptr<PadButton>, 8> pads;
        PadMode activePadMode { PadMode::HotCue };
        std::unique_ptr<OverviewWaveform> sideOverview;
        int lastSideSectionIdx { -2 };
        juce::uint32 lastSideSectionRev { 0 };
        bool lastSideLoaded { false };
        int lastSidePosSec { -1 };
        int lastSideLenSec { -1 };
        float lastTempoPct { -999.0f };

        // Geometría calculada para paint()
        juce::Rectangle<int> headerArea;
        juce::Rectangle<int> deckChassisArea;
        juce::Rectangle<int> tempoScaleArea;
        juce::Rectangle<int> padModeHeaderArea;
        juce::Rectangle<int> padArea;
        juce::Rectangle<int> sideOverviewArea;
    };

    AudioEngine& audioEngine;
    MidiManager& midiManager;

    ScrollingWaveform dualWaveform;
    std::array<DeckUi, 2> decks;

    // Controles Mixer Central
    std::array<std::unique_ptr<KnobWidget>, 3> eqKnobs[2]; // 0=HI/HIHAT, 1=MID/MELO, 2=LOW/KICK
    std::unique_ptr<KnobWidget> cfxKnobs[2];
    std::array<DjButton, 2> eqModeBtns;
    std::array<DjButton, 2> cfxModeBtns;
    std::array<juce::Label, 2> eqSepBadges;
    std::array<bool, 2> eqStemMode { false, false };
    std::array<bool, 2> cfxVocalMode { false, false };
    std::array<juce::File, 2> eqLastTrackFile;
    std::unique_ptr<KnobWidget> masterVolKnob;
    std::unique_ptr<KnobWidget> phonesVolKnob;
    std::unique_ptr<VerticalFaderWidget> channelFaders[2];
    std::array<VuMeter, 2> channelMeters;
    std::unique_ptr<CrossfaderWidget> crossfader;

    DjButton cueMasterBtn { "MASTER" };
    std::array<DjButton, 2> cueDeckBtns { DjButton("PFL 1"), DjButton("PFL 2") };

    std::unique_ptr<RoundLedButton> transitionFxBtn;
    DjButton transitionFxPresetBtn { "Filter+Echo" };
    DjButton aiHookBtn { juce::String::fromUTF8("\xE2\x9C\xA6 Loop IA") };
    DjButton splitMonoBtn { "SPLIT" };
    DjButton aiMixModeBtn { "CURVA MIX" };
    AiMixControlPanel aiMixPanel;

    // Estado compartido
    bool aiMixMode { false };
    bool uiShiftLatched { false };
    bool hwShiftHeld { false };
    bool aiHookEngaged { false };
    int aiHookDeck { -1 };
    int dragHoverDeck { -1 }; // -1 none, 0 deck1, 1 deck2
    juce::Rectangle<int> chassisBounds;
    juce::Rectangle<int> mixerBounds;
    juce::Rectangle<int> btBadgeBounds;
    juce::Rectangle<int> midiLedBounds;

    void setupDeck(int d);
    void setupMixer();
    void updateDeckHeader(int d);
    void updatePadAppearance(int d);
    void updatePadModeButtons(int d);
    void updateRangeLabel(int d);
    void executePadAction(int d, int padIdx, bool shifted, bool isNoteOn);
    void showTransitionPresetMenu();
    void applyEqStemMode(int ch, bool stemMode, bool userAction);
    void applyCfxVocalMode(int ch, bool vocalMode, bool userAction);
    void showEqModeMenu(int ch);
    void showCfxModeMenu(int ch);
    void syncFromEngineToUi();
    int determineIncomingDeckForAi() const;
    int deckAtPoint(juce::Point<int> pt) const;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(Ddj200ConsoleComponent)
};
