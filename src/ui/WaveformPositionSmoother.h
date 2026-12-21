#pragma once

#include "../audio/DeckPlayer.h"
#include <cmath>

// Interpola suavemente la posición visual del transporte entre bloques de audio
// con reloj HiRes para eliminar escalones en las ondas, haciendo snap instantáneo
// ante seeks, cues, loops o scratch.
struct WaveformPositionSmoother
{
    void reset(double posSec = 0.0) noexcept
    {
        smoothedPos = posSec;
        lastTickMs = juce::Time::getMillisecondCounterHiRes();
        initialized = false;
    }

    double step(const DeckPlayer& deck, double jumpThresholdSec = 0.09) noexcept
    {
        const double enginePos = deck.getPosition();
        const double nowMs = juce::Time::getMillisecondCounterHiRes();

        if (!deck.isLoaded())
        {
            smoothedPos = 0.0;
            lastTickMs = nowMs;
            initialized = false;
            return 0.0;
        }

        if (!initialized)
        {
            smoothedPos = enginePos;
            lastTickMs = nowMs;
            initialized = true;
            return smoothedPos;
        }

        const double dt = juce::jlimit(0.0, 0.1, (nowMs - lastTickMs) * 0.001);
        lastTickMs = nowMs;

        if (deck.isPlaying() && !deck.isScratching())
        {
            const double speed = juce::jlimit(
                0.05, 4.0,
                1.0 + static_cast<double>(deck.getPitchPercent()) * 0.01
                    + static_cast<double>(deck.getPitchBend()));
            smoothedPos += dt * speed;

            const double err = enginePos - smoothedPos;
            if (std::abs(err) > jumpThresholdSec)
            {
                smoothedPos = enginePos;
            }
            else if (dt > 0.0)
            {
                const double alpha = 1.0 - std::exp(-dt * 14.0);
                smoothedPos += err * alpha;
            }
        }
        else
        {
            smoothedPos = enginePos;
        }

        const double dur = deck.getLengthInSeconds();
        if (dur > 0.0)
            smoothedPos = juce::jlimit(0.0, dur, smoothedPos);
        else
            smoothedPos = juce::jmax(0.0, smoothedPos);

        return smoothedPos;
    }

    double current() const noexcept { return smoothedPos; }

private:
    double smoothedPos { 0.0 };
    double lastTickMs { 0.0 };
    bool initialized { false };
};
