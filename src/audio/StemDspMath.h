#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace disc::stems
{

/**
 * Divisor complementario de 3 vías por cascada de pasa-bajos 1.º orden (TDF-II).
 * Reconstrucción exacta: low + mid + high == input en posición neutra (1.0).
 * Reutilizado tanto en drums 4-stem (180 Hz / 3.5 kHz) como en instrumental híbrido (200 Hz / 3 kHz).
 */
class ComplementaryThreeBandSplitter
{
public:
    static constexpr double kDrumsLowHz  = 180.0;
    static constexpr double kDrumsHighHz = 3500.0;
    static constexpr double kHybLowHz    = 200.0;
    static constexpr double kHybHighHz   = 3000.0;

    void prepare(double sampleRate, double lowCutoffHz = kDrumsLowHz, double highCutoffHz = kDrumsHighHz) noexcept
    {
        const double sr = sampleRate > 1000.0 ? sampleRate : 44100.0;
        const double fcLow = std::clamp(lowCutoffHz, 20.0, sr * 0.45);
        const double fcHigh = std::clamp(highCutoffHz, fcLow + 50.0, sr * 0.45);
        lpfLow.prepare(sr, fcLow);
        lpfHigh.prepare(sr, fcHigh);
        reset();
    }

    void reset() noexcept
    {
        lpfLow.reset();
        lpfHigh.reset();
    }

    inline void splitSample(int channel, float input,
                            float& outLow, float& outMid, float& outHigh) noexcept
    {
        const float lowPlusMid = lpfHigh.processSample(channel, input);
        outHigh = input - lowPlusMid;
        outLow = lpfLow.processSample(channel, lowPlusMid);
        outMid = lowPlusMid - outLow;
    }

private:
    struct OnePoleLpf
    {
        float b0 = 1.0f;
        float b1 = 0.0f;
        float a1 = 0.0f;
        std::array<float, 2> z1 {};

        void prepare(double sr, double cutoffHz) noexcept
        {
            const double wc = std::tan(juce::MathConstants<double>::pi * cutoffHz / sr);
            const double k = 1.0 / (1.0 + wc);
            b0 = static_cast<float>(wc * k);
            b1 = b0;
            a1 = static_cast<float>((wc - 1.0) * k);
            reset();
        }

        void reset() noexcept
        {
            z1[0] = 0.0f;
            z1[1] = 0.0f;
        }

        inline float processSample(int ch, float x) noexcept
        {
            const size_t idx = static_cast<size_t>(ch & 1);
            const float y = b0 * x + z1[idx];
            z1[idx] = b1 * x - a1 * y;
            return y;
        }
    };

    OnePoleLpf lpfLow;
    OnePoleLpf lpfHigh;
};

using ComplementaryDrumCrossover = ComplementaryThreeBandSplitter;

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

// B1: almacenamiento PCM 16-bit en RAM (50 % respecto a float32)
// con lectura interpolada directa a float en el callback RT.
struct Int16StereoStem
{
    std::array<std::vector<int16_t>, 2> ch;
    int numSamples { 0 };

    void allocate(int samples)
    {
        numSamples = std::max(0, samples);
        ch[0].assign((size_t) numSamples, 0);
        ch[1].assign((size_t) numSamples, 0);
    }

    void clear() noexcept
    {
        ch[0].clear();
        ch[0].shrink_to_fit();
        ch[1].clear();
        ch[1].shrink_to_fit();
        numSamples = 0;
    }

    size_t bytesAllocated() const noexcept
    {
        return (ch[0].size() + ch[1].size()) * sizeof(int16_t);
    }

    void copyFloatChunk(const float* srcL, const float* srcR, int dstStart, int count) noexcept
    {
        if (dstStart < 0 || count <= 0 || dstStart + count > numSamples)
            return;
        auto toInt16 = [](float s) noexcept -> int16_t
        {
            const float clamped = std::max(-1.0f, std::min(1.0f, s));
            const long v = std::lrintf(clamped * 32768.0f);
            return static_cast<int16_t>(std::max(-32768L, std::min(32767L, v)));
        };
        const float* rPtr = (srcR != nullptr) ? srcR : srcL;
        for (int i = 0; i < count; ++i)
        {
            ch[0][(size_t) (dstStart + i)] = toInt16(srcL[i]);
            ch[1][(size_t) (dstStart + i)] = toInt16(rPtr[i]);
        }
    }
};

inline float readInt16StemInterp(const int16_t* data, int length, double pos) noexcept
{
    if (data == nullptr || pos < 0.0 || pos >= (double) (length - 1))
        return 0.0f;
    const int i0 = static_cast<int>(pos);
    const float f = static_cast<float>(pos - static_cast<double>(i0));
    constexpr float kInv32768 = 1.0f / 32768.0f;
    return (static_cast<float>(data[i0]) * (1.0f - f)
          + static_cast<float>(data[i0 + 1]) * f) * kInv32768;
}

} // namespace disc::stems
