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
    inline constexpr double kAutomixBarReanchorSec   = 0.015;  // 15 ms -> salto silencioso de compás (módulo 4 beats = 1<->1)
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

    // Normaliza una posición de archivo (segundos) según su propio BPM de archivo hacia el
    // compás real de 4 tiempos [0, 4 * realBeatIntervalSec) del deck maestro (alineación 1<->1).
    inline double normalizedBarPhaseInRealInterval(double posSec,
                                                   double firstBeatOffsetSec,
                                                   double fileBeatBpm,
                                                   double realBeatIntervalSec) noexcept
    {
        const double barIntervalSec = 4.0 * realBeatIntervalSec;
        if (barIntervalSec <= 0.0)
            return 0.0;
        if (fileBeatBpm <= 0.0)
        {
            double phase = std::fmod(posSec - firstBeatOffsetSec, barIntervalSec);
            if (phase < 0.0)
                phase += barIntervalSec;
            return phase;
        }
        const double beats = (posSec - firstBeatOffsetSec) * (fileBeatBpm / 60.0);
        double barBeats = std::fmod(beats, 4.0);
        if (barBeats < 0.0)
            barBeats += 4.0;
        return barBeats * realBeatIntervalSec;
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

    inline double normalizeMasterBpmForSlave(double masterPlayingBpm,
                                             double slaveOriginalBpm,
                                             float slavePitchRangePct = 10.0f) noexcept
    {
        if (masterPlayingBpm <= 0.0 || slaveOriginalBpm <= 0.0)
            return masterPlayingBpm;

        // Prioridad estricta x1 dentro del rango compatible antes de considerar x2 / ÷2 (nunca x4 / ÷4)
        const double x1RangeLimit = std::max(10.0, static_cast<double>(slavePitchRangePct)) + 1e-6;
        const double x1PitchPct = std::abs(((masterPlayingBpm / slaveOriginalBpm) - 1.0) * 100.0);
        if (x1PitchPct <= x1RangeLimit)
            return masterPlayingBpm;

        double best = masterPlayingBpm;
        double bestPct = x1PitchPct;
        for (double factor : { 2.0, 0.5 })
        {
            const double cand = masterPlayingBpm * factor;
            if (cand < 30.0 || cand > 300.0)
                continue;
            const double pct = std::abs(((cand / slaveOriginalBpm) - 1.0) * 100.0);
            if (pct < bestPct - 1e-9)
            {
                bestPct = pct;
                best = cand;
            }
        }
        return best;
    }

    inline float computeTargetPitchPercent(double masterPlayingBpm,
                                           double slaveOriginalBpm,
                                           float slavePitchRangePct) noexcept
    {
        if (masterPlayingBpm <= 0.0 || slaveOriginalBpm <= 0.0)
            return 0.0f;
        const double targetBpm = normalizeMasterBpmForSlave(masterPlayingBpm, slaveOriginalBpm, slavePitchRangePct);
        const double reqPct = ((targetBpm / slaveOriginalBpm) - 1.0) * 100.0;
        const double safeRange = std::max(1.0, static_cast<double>(slavePitchRangePct));
        return static_cast<float>(std::clamp(reqPct, -safeRange, safeRange));
    }

    struct AutomixPhasePiState
    {
        double integralSec { 0.0 };
        void reset() noexcept { integralSec = 0.0; }
    };

    inline constexpr double kAutomixIntegralGain   = 0.65;   // Hz^-1 -> +/-1.5 % máx de trim integral
    inline constexpr double kAutomixMaxIntegralAdd = 0.015;  // +/-1.5 % autoridad integral anti-windup

    inline float computePhaseNudgePI(double errorSec,
                                     double interval,
                                     double dtSec,
                                     AutomixPhasePiState& piState) noexcept
    {
        if (!std::isfinite(errorSec) || interval <= 0.0)
            return 0.0f;

        const double absErr = std::abs(errorSec);
        if (absErr <= kAutomixDeadbandSec)
        {
            // Decaimiento suave del integrador dentro de zona muerta (<= 1.2 ms) sin vibración +/-
            piState.integralSec *= 0.90;
            if (std::abs(piState.integralSec) < 1e-6)
                piState.integralSec = 0.0;
            return 0.0f;
        }

        const double pTerm = errorSec / kAutomixConvergenceTauSec;
        const double safeDt = (std::isfinite(dtSec) && dtSec > 0.0 && dtSec < 0.25) ? dtSec : 0.01;
        // Anti-windup: solo integrar cuando el lazo proporcional no está saturado en +/-5 %
        if (std::abs(pTerm) < kAutomixMaxNudge - 1e-4)
        {
            const double maxIntSec = kAutomixMaxIntegralAdd / kAutomixIntegralGain;
            piState.integralSec = std::clamp(piState.integralSec + errorSec * safeDt, -maxIntSec, maxIntSec);
        }
        const double iTerm = std::clamp(piState.integralSec * kAutomixIntegralGain,
                                        -kAutomixMaxIntegralAdd, kAutomixMaxIntegralAdd);
        return static_cast<float>(std::clamp(pTerm + iTerm, -kAutomixMaxNudge, kAutomixMaxNudge));
    }

    inline float stepPitchGlideTowardsZero(float currentPitchPercent,
                                           double dtSec,
                                           float ratePercentPerSec = 0.75f) noexcept
    {
        if (!std::isfinite(currentPitchPercent) || std::abs(currentPitchPercent) <= 0.002f)
            return 0.0f;
        const double safeDt = (std::isfinite(dtSec) && dtSec > 0.0 && dtSec < 0.5) ? dtSec : 0.01;
        const double step = static_cast<double>(std::max(0.05f, ratePercentPerSec)) * safeDt;
        const double cur = static_cast<double>(currentPitchPercent);
        if (std::abs(cur) <= step + 0.002)
            return 0.0f;
        return static_cast<float>(cur > 0.0 ? (cur - step) : (cur + step));
    }
} // namespace AutomixPhaseMath
