#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace disc::stems
{

/** Filtro pasa-bajos Butterworth de 2.º orden (TDF-II) a 220 Hz para división complementaria de drums. */
class ComplementaryDrumCrossover
{
public:
    static constexpr double kDefaultCutoffHz = 220.0;

    void prepare(double sampleRate, double cutoffHz = kDefaultCutoffHz) noexcept
    {
        const double sr = sampleRate > 1000.0 ? sampleRate : 44100.0;
        const double fc = std::clamp(cutoffHz, 20.0, sr * 0.45);
        const double w0 = 2.0 * juce::MathConstants<double>::pi * fc / sr;
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        constexpr double kButterworthQ = 0.70710678118654752440;
        const double alpha = sinw0 / (2.0 * kButterworthQ);
        const double a0 = 1.0 + alpha;

        b0 = static_cast<float>(((1.0 - cosw0) * 0.5) / a0);
        b1 = static_cast<float>((1.0 - cosw0) / a0);
        b2 = b0;
        a1 = static_cast<float>((-2.0 * cosw0) / a0);
        a2 = static_cast<float>((1.0 - alpha) / a0);
        reset();
    }

    void reset() noexcept
    {
        state[0] = {};
        state[1] = {};
    }

    /** Devuelve {drumsLow, drumsHigh} tal que drumsLow + drumsHigh == input. */
    inline void splitSample(int channel, float input, float& outLow, float& outHigh) noexcept
    {
        auto& s = state[static_cast<size_t>(channel & 1)];
        const float low = b0 * input + s.z1;
        s.z1 = b1 * input - a1 * low + s.z2;
        s.z2 = b2 * input - a2 * low;
        outLow = low;
        outHigh = input - low;
    }

private:
    struct ChannelState
    {
        float z1 = 0.0f;
        float z2 = 0.0f;
    };

    float b0 = 1.0f;
    float b1 = 0.0f;
    float b2 = 0.0f;
    float a1 = 0.0f;
    float a2 = 0.0f;
    std::array<ChannelState, 2> state {};
};

struct VocalBalanceMultipliers
{
    float vocals = 1.0f;
    float music = 1.0f;
};

/** Mapea el control bipolar VOCALS [-1..+1] a multiplicadores de voz e instrumental/resto. */
inline VocalBalanceMultipliers computeVocalBalance(float balance) noexcept
{
    const float v = std::clamp(balance, -1.0f, 1.0f);
    if (v < 0.0f)
        return { 1.0f + v, 1.0f };
    if (v > 0.0f)
        return { 1.0f, 1.0f - v };
    return { 1.0f, 1.0f };
}

/** Convierte una perilla [0..1] (centro 0.5) a ganancia continua de stem [0.0 .. 1.5]. */
inline float stemEqKnobToGain(float knobValue) noexcept
{
    const float v = std::clamp(knobValue, 0.0f, 1.0f);
    return (v <= 0.5f) ? (v * 2.0f) : (1.0f + (v - 0.5f));
}

} // namespace disc::stems
