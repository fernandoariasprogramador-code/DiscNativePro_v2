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
 * Divisor de 3 vías estilo DJ isolator (Linkwitz-Riley 4.º orden / -24 dB/oct +
 * compensación all-pass 2.º orden en la vía Low).
 * Magnitud exacta 0.000 dB en todo el espectro al sumar low + mid + high en neutro (1.0),
 * y atenuación abrupta sin fugas entre KICK (<200 Hz), MELO (200-2600 Hz) y HIHAT (>2600 Hz).
 */
class ComplementaryThreeBandSplitter
{
public:
    static constexpr double kDrumsLowHz  = 200.0;
    static constexpr double kDrumsHighHz = 2600.0;
    static constexpr double kHybLowHz    = 200.0;
    static constexpr double kHybHighHz   = 3000.0;

    void prepare(double sampleRate, double lowCutoffHz = kDrumsLowHz, double highCutoffHz = kDrumsHighHz) noexcept
    {
        const double sr = sampleRate > 1000.0 ? sampleRate : 44100.0;
        const double fcLow = std::clamp(lowCutoffHz, 20.0, sr * 0.45);
        const double fcHigh = std::clamp(highCutoffHz, fcLow + 50.0, sr * 0.45);
        lpLow1.prepareButterworthLowpass(sr, fcLow);
        lpLow2.prepareButterworthLowpass(sr, fcLow);
        hpLow1.prepareButterworthHighpass(sr, fcLow);
        hpLow2.prepareButterworthHighpass(sr, fcLow);
        lpHigh1.prepareButterworthLowpass(sr, fcHigh);
        lpHigh2.prepareButterworthLowpass(sr, fcHigh);
        hpHigh1.prepareButterworthHighpass(sr, fcHigh);
        hpHigh2.prepareButterworthHighpass(sr, fcHigh);
        apLowComp.prepareAllpass2(sr, fcHigh);
        apRefLow.prepareAllpass2(sr, fcLow);
        apRefHigh.prepareAllpass2(sr, fcHigh);
        reset();
    }

    void reset() noexcept
    {
        lpLow1.reset();
        lpLow2.reset();
        hpLow1.reset();
        hpLow2.reset();
        lpHigh1.reset();
        lpHigh2.reset();
        hpHigh1.reset();
        hpHigh2.reset();
        apLowComp.reset();
        apRefLow.reset();
        apRefHigh.reset();
    }

    inline void splitSample(int channel, float input,
                            float& outLow, float& outMid, float& outHigh) noexcept
    {
        const float lowRaw = lpLow2.processSample(channel, lpLow1.processSample(channel, input));
        const float midHigh = hpLow2.processSample(channel, hpLow1.processSample(channel, input));
        outLow = apLowComp.processSample(channel, lowRaw);
        outMid = lpHigh2.processSample(channel, lpHigh1.processSample(channel, midHigh));
        outHigh = hpHigh2.processSample(channel, hpHigh1.processSample(channel, midHigh));
    }

    /** Referencia analítica exacta AP2(fcHigh, AP2(fcLow, input)) == low + mid + high. */
    inline float processAllpassRef(int channel, float input) noexcept
    {
        return apRefHigh.processSample(channel, apRefLow.processSample(channel, input));
    }

private:
    struct Biquad
    {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        std::array<double, 2> z1 {};
        std::array<double, 2> z2 {};

        void prepareButterworthLowpass(double sr, double cutoffHz) noexcept
        {
            const double k = std::tan(juce::MathConstants<double>::pi * cutoffHz / sr);
            const double k2 = k * k;
            const double sqrt2 = 1.4142135623730950488;
            const double norm = 1.0 / (1.0 + sqrt2 * k + k2);
            b0 = k2 * norm;
            b1 = 2.0 * k2 * norm;
            b2 = b0;
            a1 = 2.0 * (k2 - 1.0) * norm;
            a2 = (1.0 - sqrt2 * k + k2) * norm;
            reset();
        }

        void prepareButterworthHighpass(double sr, double cutoffHz) noexcept
        {
            const double k = std::tan(juce::MathConstants<double>::pi * cutoffHz / sr);
            const double k2 = k * k;
            const double sqrt2 = 1.4142135623730950488;
            const double norm = 1.0 / (1.0 + sqrt2 * k + k2);
            b0 = norm;
            b1 = -2.0 * norm;
            b2 = b0;
            a1 = 2.0 * (k2 - 1.0) * norm;
            a2 = (1.0 - sqrt2 * k + k2) * norm;
            reset();
        }

        void prepareAllpass2(double sr, double cutoffHz) noexcept
        {
            const double k = std::tan(juce::MathConstants<double>::pi * cutoffHz / sr);
            const double k2 = k * k;
            const double sqrt2 = 1.4142135623730950488;
            const double norm = 1.0 / (1.0 + sqrt2 * k + k2);
            b0 = (1.0 - sqrt2 * k + k2) * norm;
            b1 = 2.0 * (k2 - 1.0) * norm;
            b2 = 1.0;
            a1 = b1;
            a2 = b0;
            reset();
        }

        void reset() noexcept
        {
            z1[0] = z1[1] = 0.0;
            z2[0] = z2[1] = 0.0;
        }

        inline float processSample(int ch, float x) noexcept
        {
            const size_t idx = static_cast<size_t>(ch & 1);
            const double xd = static_cast<double>(x);
            const double y = b0 * xd + z1[idx];
            z1[idx] = b1 * xd - a1 * y + z2[idx];
            z2[idx] = b2 * xd - a2 * y;
            return static_cast<float>(y);
        }
    };

    Biquad lpLow1, lpLow2, hpLow1, hpLow2;
    Biquad lpHigh1, lpHigh2, hpHigh1, hpHigh2;
    Biquad apLowComp;
    Biquad apRefLow, apRefHigh;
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
