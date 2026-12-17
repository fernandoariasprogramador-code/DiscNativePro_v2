#pragma once

#include <algorithm>
#include <cmath>

namespace AutomixPhaseMath
{
    inline constexpr double kManualDeadbandSec       = 0.001;  // 1 ms -> nudge liberado
    inline constexpr double kManualReanchorSec       = 0.015;  // 15 ms -> re-anclaje silencioso
    inline constexpr double kManualMaxNudge          = 0.01;   // +/-1 % pitchBend manual
    inline constexpr double kManualDriftRearmSec     = 0.025;  // ~25 ms para auto re-armado

    inline constexpr double kAutomixDeadbandSec      = 0.0012; // ~1.2 ms zona muerta (sin vibración +/- enclavado)
    inline constexpr double kAutomixSilentReanchorSec = 0.002; // 2 ms -> seek silencioso exacto en PreAligning
    inline constexpr double kAutomixMaxNudge         = 0.05;   // +/-5 % pitchBend exclusivo de Automix
    inline constexpr double kAutomixDriftRearmSec    = 0.010;  // 10 ms -> re-arme rápido durante transición
    inline constexpr double kAutomixConvergenceTauSec = 0.050; // ganancia proporcional suave (48 ms -> <1.2 ms en ~0.95 s)

    inline double wrappedPhaseError(double masterPhaseSec, double slavePhaseSec, double interval) noexcept
    {
        if (interval <= 0.0)
            return 0.0;
        double error = masterPhaseSec - slavePhaseSec;
        if (error > interval * 0.5)
            error -= interval;
        if (error < -interval * 0.5)
            error += interval;
        return error;
    }

    inline double quantizedSeekDelta(double errorSec, double interval) noexcept
    {
        if (interval <= 0.0)
            return 0.0;
        double delta = errorSec + (errorSec < 0.0 ? interval : 0.0);
        if (delta < 0.0)
            delta = 0.0;
        return delta;
    }

    // Normaliza una posición de archivo (segundos) según su propio BPM de archivo hacia el
    // intervalo real en segundos del deck maestro (corrige deriva cuando origBpm A != origBpm B).
    inline double normalizedPhaseInRealInterval(double posSec,
                                                double firstBeatOffsetSec,
                                                double fileBeatBpm,
                                                double realBeatIntervalSec) noexcept
    {
        if (realBeatIntervalSec <= 0.0)
            return 0.0;
        if (fileBeatBpm <= 0.0)
        {
            double phase = std::fmod(posSec - firstBeatOffsetSec, realBeatIntervalSec);
            if (phase < 0.0)
                phase += realBeatIntervalSec;
            return phase;
        }
        const double beats = (posSec - firstBeatOffsetSec) * (fileBeatBpm / 60.0);
        double frac = std::fmod(beats, 1.0);
        if (frac < 0.0)
            frac += 1.0;
        return frac * realBeatIntervalSec;
    }

    inline double normalizeBeatGridBpmToRef(double deckOriginalBpm, double refOriginalBpm) noexcept
    {
        if (deckOriginalBpm <= 0.0 || refOriginalBpm <= 0.0)
            return deckOriginalBpm;
        double best = deckOriginalBpm;
        double bestDiff = std::abs(best - refOriginalBpm);
        for (double factor : { 1.0, 2.0, 0.5 })
        {
            const double cand = deckOriginalBpm * factor;
            if (cand < 30.0 || cand > 300.0)
                continue;
            const double diff = std::abs(cand - refOriginalBpm);
            if (diff < bestDiff - 1e-9)
            {
                bestDiff = diff;
                best = cand;
            }
        }
        return best;
    }

    inline float computePhaseNudge(double errorSec, double interval, bool automixMode) noexcept
    {
        if (!std::isfinite(errorSec) || interval <= 0.0)
            return 0.0f;

        if (!automixMode)
        {
            const double half = interval * 0.5;
            if (half <= 0.0)
                return 0.0f;
            const double nudge = (errorSec / half) * kManualMaxNudge;
            return static_cast<float>(std::clamp(nudge, -kManualMaxNudge, kManualMaxNudge));
        }

        const double absErr = std::abs(errorSec);
        if (absErr <= kAutomixDeadbandSec)
            return 0.0f;

        // Zona muerta ~1.2 ms + ganancia proporcional suave hacia cero: converge < 1 s sin vibrar +/-
        const double nudge = errorSec / kAutomixConvergenceTauSec;
        return static_cast<float>(std::clamp(nudge, -kAutomixMaxNudge, kAutomixMaxNudge));
    }
} // namespace AutomixPhaseMath
