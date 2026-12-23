#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/DeckPlayer.h"
#include "BeatBarKeeper.h"
#include "WaveformPositionSmoother.h"
#include <cmath>
#include <cstdint>
#include <vector>

// P48 (Precision Waves): ondas horizontales full-width estilo VDJ/rekordbox
// para beatmatch manual. Deck 1 arriba, Deck 2 abajo, aguja fija al centro.
// Ambas lanes comparten pixelsPerSecond: esa escala comun es lo que permite
// ver los beats alinearse o derivar entre tracks.
class ScrollingWaveform : public juce::Component,
                          public juce::Timer
{
public:
    ScrollingWaveform(DeckPlayer& deck1Player, DeckPlayer& deck2Player);
    ~ScrollingWaveform() override;

    // Dibuja cada carril con onda simétrica espejada centrada (estilo Serato/rekordbox)
    void setCenteredMirrorMode(bool enabled)
    {
        if (centeredMirrorMode == enabled)
            return;
        centeredMirrorMode = enabled;
        repaint();
    }

    void paint(juce::Graphics& g) override;
    void resized() override;
    void timerCallback() override;
    void visibilityChanged() override;
    void applyRefreshRate(int fps);

    // Mitad superior = Deck 1, inferior = Deck 2. Clic suelto = sin seek
    // absoluto; F5: un tap (sin arrastre) salta al inicio de la sección
    // detectada bajo el cursor. Arrastre horizontal = mover la posición de ese
    // deck de forma relativa; rueda = zoom compartido (espejo de
    // VerticalWaveform, eje X).
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel) override;

    // Factor de escala temporal respecto al tiempo-archivo según pitchPercent:
    // mantiene alineado el ritmo real entre decks con distinta velocidad.
    static double pitchTimeScaleFor(float pitchPercent) noexcept
    {
        const double rate = juce::jlimit(0.2, 2.0, 1.0 + static_cast<double>(pitchPercent) / 100.0);
        return 1.0 / rate;
    }

    static float projectFileTimeToX(double fileTimeSec, double currentPosSec,
                                    float centerX, float pixelsPerSec, float pitchPercent) noexcept
    {
        const double effPps = static_cast<double>(pixelsPerSec) * pitchTimeScaleFor(pitchPercent);
        return centerX + static_cast<float>((fileTimeSec - currentPosSec) * effPps);
    }

private:
    static constexpr int kTileWidthPx = 512;
    static constexpr size_t kMaxCachedTilesPerDeck = 12;

    struct WaveTile
    {
        int tileIndex { 0 };
        juce::uint64 lastUsedTick { 0 };
        juce::Image image;
    };

    struct DeckTileCache
    {
        double duration { 0.0 };
        size_t numPeaks { 0 };
        uint64_t dataSig { 0 };
        uint64_t themeSig { 0 };
        int laneHeight { 0 };
        float scale { 0.0f };
        float pixelsPerSecond { 0.0f };
        bool mirrorMode { false };
        bool invert { false };
        juce::uint64 useCounter { 0 };
        std::vector<WaveTile> tiles;

        void invalidateIfChanged(double dur, size_t peaksCount, uint64_t sig, uint64_t thSig,
                                 int h, float sc, float pps, bool mirror, bool inv);
        const WaveTile* getOrRenderTile(int tileIdx,
                                        const DeckPlayer& player,
                                        int deckIndex);
    };

    void drawDeckWaveform(juce::Graphics& g, DeckPlayer& player,
                          juce::Rectangle<float> area, int deckIndex, bool invert,
                          double renderPos);
    void drawCenterBeatStrip(juce::Graphics& g, juce::Rectangle<float> stripArea,
                             double renderPos1, double renderPos2);
    DeckPlayer& deckForY(float y) const;
    void applyDragPosition(const juce::MouseEvent& e);

    DeckPlayer& deck1;
    DeckPlayer& deck2;

    WaveformPositionSmoother smoother1;
    WaveformPositionSmoother smoother2;
    DeckTileCache tileCaches[2];

    int dragDeck { -1 };            // -1 = sin arrastre, 0 = Deck 1, 1 = Deck 2
    double dragAnchorPos { 0.0 };
    float dragAnchorX { 0.0f };
    float pixelsPerSecond { 90.0f }; // zoom compartido (20..300)
    bool zoomInitialised { false };
    bool centeredMirrorMode { false };
    double lastPos1 { -1.0 };
    double lastPos2 { -1.0 };
    float lastPitch1 { -999.0f }, lastPitch2 { -999.0f };
    double lastBpm1 { -1.0 }, lastBpm2 { -1.0 };
    juce::uint32 lastSections1 { 0 }, lastSections2 { 0 };
    size_t lastPeaks1 { 0 }, lastPeaks2 { 0 };
    size_t lastVocal1 { 0 }, lastVocal2 { 0 };
    juce::uint64 lastThemeRev { 0 };

    // Mismo criterio que VerticalWaveform (P40): repintar al cambiar el loop
    // aunque el transporte este parado.
    struct LoopState
    {
        bool   active { false };
        double start  { -1.0 };
        double length { -1.0 };

        bool differsFrom(const DeckPlayer& d) const
        {
            return active != d.isLooping()
                || std::abs(start  - d.getLoopStart())  > 1e-6
                || std::abs(length - d.getLoopLength()) > 1e-6;
        }
    };

    LoopState lastLoop1;
    LoopState lastLoop2;

    // F7: badges de acciones pre-cargadas con Cmd/Ctrl+clic. Solo espejo de
    // UI: la cola real vive en DeckPlayer y la drena el hilo de audio.
    struct PendingBadge
    {
        int deck { 0 };
        int sectionIndex { -1 };
        double startSec { 0.0 };
        double endSec { 0.0 };
        int order { 0 };
    };
    std::vector<PendingBadge> pendingBadges;
    void prunePendingBadges();
    BeatBarKeeper beatKeeper;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ScrollingWaveform)
};
