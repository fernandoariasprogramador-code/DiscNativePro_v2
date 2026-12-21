#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include "../audio/DeckPlayer.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"

class OverviewWaveform : public juce::Component,
                         private LanguageManager::Listener
{
public:
    OverviewWaveform(DeckPlayer& player, juce::Colour deckAccent, int deckIndex);
    ~OverviewWaveform() override;

    void setAccentColour(juce::Colour c) { accent = c; repaint(); }
    void setVerticalMode(bool vertical) { verticalMode = vertical; resized(); repaint(); }

    // Zoom de la vista lateral sin recalcular picos (1x / 2x / 4x).
    void setZoomFactor(int factor);
    int getZoomFactor() const { return zoomFactor; }
    void cycleZoom();

    // Progreso de video YouTube (reloj virtual de DeckComponent).
    // dur <= 0 desactiva el modo video.
    void setVideoProgress(double posSeconds, double durSeconds)
    {
        videoPos = posSeconds;
        videoDur = durSeconds;
    }

    void setVideoMode(bool active)
    {
        videoModeActive = active;
    }

    std::function<void(double seconds)> onVideoSeek;
    std::function<void()> onMixOutEdited;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseMove(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;

    void updateWaveform();

private:
    void languageChanged() override;
    void updateZoomButtonUi();
    void getVisibleRange(double dur, double curPos, double& outStart, double& outEnd) const;
    float timeToCoord(double sec, double visStart, double visSpan, float pxSpan) const;
    double coordToTime(float coord, double visStart, double visSpan, float pxSpan) const;
    bool isOverMixOutHandle(juce::Point<float> pos) const;
    void resetMixOutToAuto();
    void seekToMouse(juce::Point<float> pos);
    bool isVideoProgressActive() const { return videoModeActive && videoDur > 0.0; }

    DeckPlayer& deck;
    juce::Colour accent;
    int deckIdx { 0 }; // 0 = Deck 1, 1 = Deck 2 (tema de waveform propio)
    bool verticalMode { false };

    DjButton zoomBtn { "1x" };
    int zoomFactor { 1 };

    // Interacción del marcador arrastrable AI MIX
    juce::Rectangle<float> mixOutHandleBounds;
    float mixOutLineCoord { -100.0f };
    bool mixOutMarkerVisible { false };
    bool isDraggingMixOut { false };
    double dragPreviewMixOutSec { 0.0 };

    // Tope de 30 FPS / dirty-check para evitar repintados redundantes
    juce::uint32 lastRepaintMs { 0 };
    double lastPos { -1.0 };
    double lastVideoPos { -1.0 };
    size_t lastPeaksCount { 0 };
    juce::uint32 lastSectionRev { 0 };
    juce::uint32 lastStructureRev { 0 };
    bool lastLoopActive { false };
    double lastLoopStart { 0.0 };
    double lastLoopLen { 0.0 };
    int lastZoomDrawn { 1 };

    double videoPos { 0.0 };
    double videoDur { 0.0 };
    bool videoModeActive { false };

    // Caché HiDPI de la envolvente de picos (en 1x se renderiza 1 sola vez por pista/tamaño)
    juce::Image waveCache;
    int cachedW { 0 };
    int cachedH { 0 };
    float cachedScale { 0.0f };
    bool cachedVertical { false };
    double cachedDur { 0.0 };
    double cachedVisStart { -1.0 };
    double cachedVisEnd { -1.0 };
    uint64_t cachedPeaksSig { 0 };
    uint64_t cachedThemeSig { 0 };
    juce::RectangleList<float> lowRects;
    juce::RectangleList<float> midRects;
    juce::RectangleList<float> coreRects;
    juce::RectangleList<float> highRects;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OverviewWaveform)
};
