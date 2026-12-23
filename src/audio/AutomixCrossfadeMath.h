#pragma once

#include <algorithm>
#include <cmath>

enum class AutomixCrossfaderCurve : int
{
    Smooth = 0, // Mezcla suave progresiva (coseno/potencia constante suavizada)
    Club   = 1, // Club / Full-Center (por defecto): mantiene energía arriba hasta el centro
    Cut    = 2  // Corte rápido: B entra al 100 % en el primer 10-15 %, A cae en el último 10-15 %
};

namespace AutomixCrossfadeMath
{
    inline constexpr float kLowUnityKnob = 0.5f;      // 0 dB en ChannelStrip
    inline constexpr float kLowCutKnob   = 0.40625f;  // exacto -15.0 dB en ChannelStrip (jmap 0..0.5 -> -80..0)

    inline float smoothstep01(float t) noexcept
    {
        const float x = std::clamp(t, 0.0f, 1.0f);
        return x * x * (3.0f - 2.0f * x);
    }

    inline void computeOrganicCrossfadeGains(float progress01,
                                             AutomixCrossfaderCurve curve,
                                             float& outOutgoingGain,
                                             float& outIncomingGain) noexcept
    {
        const float u = std::clamp(progress01, 0.0f, 1.0f);
        constexpr float kHalfPi = 1.57079632679f;

        if (curve == AutomixCrossfaderCurve::Smooth)
        {
            const float s = smoothstep01(u);
            const float angle = s * kHalfPi;
            outOutgoingGain = std::cos(angle);
            outIncomingGain = std::sin(angle);
            return;
        }

        if (curve == AutomixCrossfaderCurve::Cut)
        {
            float gIn = 1.0f;
            if (u < 0.15f)
            {
                const float s = smoothstep01(u / 0.15f);
                gIn = std::sin(s * kHalfPi);
            }

            float gOut = 1.0f;
            if (u > 0.85f)
            {
                const float s = smoothstep01((u - 0.85f) / 0.15f);
                gOut = std::cos(s * kHalfPi);
            }

            const float overlap = std::min(gOut, gIn);
            const float headroomDb = -2.0f * (overlap * overlap);
            const float headroomGain = std::pow(10.0f, headroomDb / 20.0f);
            outOutgoingGain = gOut * headroomGain;
            outIncomingGain = gIn  * headroomGain;
            return;
        }

        // Club / Full-Center (default):
        // - Fase 1 (0.00..0.45): B sube a ~98%, A se sostiene en 100% -> 96%
        // - Fase 2 (0.45..0.55): equilibrio central donde ocurre el Bass-Swap
        // - Fase 3 (0.55..1.00): B queda al 100%, A decae suave a 0% sin corte abrupto
        float gOut = 1.0f;
        float gIn  = 0.0f;

        if (u <= 0.45f)
        {
            const float p = u / 0.45f;
            gIn  = std::sin(p * kHalfPi) * 0.98f;
            gOut = 1.0f - 0.04f * smoothstep01(p);
        }
        else if (u <= 0.55f)
        {
            const float s = smoothstep01((u - 0.45f) / 0.10f);
            gIn  = 0.98f + 0.02f * s;
            gOut = 0.96f - 0.03f * s;
        }
        else
        {
            const float s = smoothstep01((u - 0.55f) / 0.45f);
            gIn  = 1.0f;
            gOut = 0.93f * std::pow(1.0f - s, 1.6f);
        }

        const float overlap = std::min(gOut, gIn);
        const float headroomDb = -1.75f * (overlap * overlap);
        const float headroomGain = std::pow(10.0f, headroomDb / 20.0f);

        outOutgoingGain = gOut * headroomGain;
        outIncomingGain = gIn  * headroomGain;
    }

    inline void computeOrganicCrossfadeGains(float progress01,
                                             float& outOutgoingGain,
                                             float& outIncomingGain) noexcept
    {
        computeOrganicCrossfadeGains(progress01, AutomixCrossfaderCurve::Club,
                                     outOutgoingGain, outIncomingGain);
    }

    inline double computeCentralDownbeatSec(double startOutPosSec,
                                            double firstBeatOffsetSec,
                                            double beatSec,
                                            double transitionBeats) noexcept
    {
        const double effBeat = (std::isfinite(beatSec) && beatSec > 0.05) ? beatSec : 0.5;
        const double effBeats = std::max(4.0, transitionBeats);
        const double durSec = effBeats * effBeat;
        const double midPos = startOutPosSec + 0.5 * durSec;
        const double barSec = 4.0 * effBeat;
        const double offset = std::isfinite(firstBeatOffsetSec) ? firstBeatOffsetSec : 0.0;

        double downbeat = offset + std::round((midPos - offset) / barSec) * barSec;
        const double minBound = startOutPosSec + effBeat;
        const double maxBound = startOutPosSec + std::max(effBeat, durSec - 1.5 * effBeat);
        if (!std::isfinite(downbeat))
            downbeat = midPos;
        return std::clamp(downbeat, minBound, maxBound);
    }

    inline void computeSmartBassSwapLowKnobs(double posOutSec,
                                             double centralDownbeatSec,
                                             double swapWindowSec,
                                             float& outLowOutKnob,
                                             float& outLowInKnob) noexcept
    {
        const double window = std::max(0.05, swapWindowSec);
        const float rawPhase = static_cast<float>((posOutSec - centralDownbeatSec) / window);
        const float s = smoothstep01(rawPhase);

        outLowOutKnob = kLowUnityKnob + (kLowCutKnob - kLowUnityKnob) * s;
        outLowInKnob  = kLowCutKnob   + (kLowUnityKnob - kLowCutKnob) * s;
    }

    /**
     * Curva coseno de Vocal Kill para el tema saliente en Automix IA:
     * p = 0.00 -> 1.00, p = 0.20 -> 0.50, p >= 0.40 -> 0.00 (antes del centro 0.50).
     */
    inline float computeOutgoingVocalKillGain(float progress) noexcept
    {
        const float u = std::clamp(progress / 0.40f, 0.0f, 1.0f);
        return 0.5f * (1.0f + std::cos(3.14159265358979323846f * u));
    }
} // namespace AutomixCrossfadeMath
