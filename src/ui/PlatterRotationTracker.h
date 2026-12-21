#pragma once

#include "../audio/DeckPlayer.h"
#include <cmath>

// Suaviza y alinea en fase la rotación visual del plato (33 1/3 RPM) a 60 Hz,
// absorbiendo la cuantización por bloques del cursor de audio sin acumular deriva.
struct PlatterRotationTracker
{
    static constexpr float kTwoPi = juce::MathConstants<float>::twoPi;
    static constexpr float kPi = juce::MathConstants<float>::pi;
    static constexpr double kRevsPerSec = 33.3333 / 60.0;

    static float wrapTwoPi(float angle) noexcept
    {
        float r = std::fmod(angle, kTwoPi);
        if (r < 0.0f)
            r += kTwoPi;
        return r;
    }

    static float wrapPi(float diff) noexcept
    {
        float r = std::fmod(diff + kPi, kTwoPi);
        if (r < 0.0f)
            r += kTwoPi;
        return r - kPi;
    }

    void reset(float angleRad = 0.0f) noexcept
    {
        currentAngleRadians = wrapTwoPi(angleRad);
        lastTickMs = juce::Time::getMillisecondCounterHiRes();
        initialized = false;
    }

    void setManualAngle(float angleRad) noexcept
    {
        currentAngleRadians = wrapTwoPi(angleRad);
        lastTickMs = juce::Time::getMillisecondCounterHiRes();
        initialized = true;
    }

    bool step(const DeckPlayer& deck) noexcept
    {
        const double nowMs = juce::Time::getMillisecondCounterHiRes();
        if (!deck.isLoaded())
        {
            const bool changed = std::abs(currentAngleRadians) > 0.0005f;
            currentAngleRadians = 0.0f;
            lastTickMs = nowMs;
            initialized = false;
            return changed;
        }

        const double revs = deck.getPosition() * kRevsPerSec;
        const float targetAngle = wrapTwoPi(static_cast<float>(revs * static_cast<double>(kTwoPi)));

        if (!initialized)
        {
            const bool changed = std::abs(wrapPi(targetAngle - currentAngleRadians)) > 0.0002f;
            currentAngleRadians = targetAngle;
            lastTickMs = nowMs;
            initialized = true;
            return changed;
        }

        const double dt = juce::jlimit(0.0, 0.1, (nowMs - lastTickMs) * 0.001);
        lastTickMs = nowMs;
        const float prevAngle = currentAngleRadians;

        if (deck.isPlaying() && !deck.isScratching())
        {
            const double speed = juce::jlimit(
                0.05, 4.0,
                1.0 + static_cast<double>(deck.getPitchPercent()) * 0.01
                    + static_cast<double>(deck.getPitchBend()));
            currentAngleRadians = wrapTwoPi(
                currentAngleRadians + static_cast<float>(dt * kRevsPerSec * static_cast<double>(kTwoPi) * speed));

            const float err = wrapPi(targetAngle - currentAngleRadians);
            if (std::abs(err) > 0.25f)
            {
                currentAngleRadians = targetAngle;
            }
            else if (dt > 0.0)
            {
                const float alpha = 1.0f - std::exp(-static_cast<float>(dt) * 12.0f);
                currentAngleRadians = wrapTwoPi(currentAngleRadians + err * alpha);
            }
            return std::abs(wrapPi(currentAngleRadians - prevAngle)) > 0.00015f;
        }

        if (std::abs(wrapPi(targetAngle - currentAngleRadians)) > 0.0005f)
        {
            currentAngleRadians = targetAngle;
            return true;
        }

        return false;
    }

    float getAngleRadians() const noexcept { return currentAngleRadians; }

private:
    float currentAngleRadians { 0.0f };
    double lastTickMs { 0.0 };
    bool initialized { false };
};
