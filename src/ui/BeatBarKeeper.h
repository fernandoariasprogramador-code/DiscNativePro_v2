#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../audio/DeckPlayer.h"
#include <array>

// Contador compacto de compás de 4 tiempos (2 filas x 4 cápsulas/LEDs):
// fila superior = Deck 1 (azul acero), fila inferior = Deck 2 (terracota).
// Solo dispara repaint() cuando cambia el beat activo o el estado de carga.
class BeatBarKeeper : public juce::Component
{
public:
    BeatBarKeeper();
    ~BeatBarKeeper() override = default;

    void updateFromDecks(const DeckPlayer& deck1, const DeckPlayer& deck2);
    void paint(juce::Graphics& g) override;

private:
    std::array<int, 2> lastBeat { { -1, -1 } };
    std::array<bool, 2> lastReady { { false, false } };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(BeatBarKeeper)
};
