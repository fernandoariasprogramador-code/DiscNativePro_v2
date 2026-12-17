#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

enum class AutomixBpmTier
{
    DirectX1Preferred = 1,    // x1 directo dentro del rango compatible (±8%..±10%)
    DirectX1Wide = 2,         // x1 fallback cercano hasta ±12%
    HalfDoubleX2 = 3,         // último recurso: x2 / ÷2 dentro de ±8%
    FallbackIncompatible = 4  // fuera de rango (nunca x4 / ÷4 en niveles compatibles)
};

struct AutomixBpmMatch
{
    AutomixBpmTier tier { AutomixBpmTier::FallbackIncompatible };
    double matchedBpm { 0.0 };
    double signedDeltaPct { 0.0 }; // (matchedBpm - refBpm) / refBpm
    double absDeltaPct { 1.0 };
    bool isHalfOrDouble { false };
    bool isQuadrupleMultiple { false };
};

inline bool isAutomixQuadrupleMultiple(double candBpm, double refBpm)
{
    if (!std::isfinite(candBpm) || !std::isfinite(refBpm) || candBpm < 20.0 || refBpm < 20.0)
        return false;

    const double errQuadUp = std::abs((candBpm * 4.0 - refBpm) / refBpm);
    const double errQuadDown = std::abs((candBpm * 0.25 - refBpm) / refBpm);
    return (errQuadUp <= 0.12 + 1e-9) || (errQuadDown <= 0.12 + 1e-9);
}

inline AutomixBpmMatch classifyAutomixBpmMatch(double candBpm, double refBpm, double pitchRangePct = 10.0)
{
    AutomixBpmMatch out;
    if (!std::isfinite(candBpm) || !std::isfinite(refBpm) || candBpm < 20.0 || refBpm < 20.0)
    {
        out.matchedBpm = candBpm;
        return out;
    }

    if (isAutomixQuadrupleMultiple(candBpm, refBpm))
    {
        out.tier = AutomixBpmTier::FallbackIncompatible;
        out.matchedBpm = candBpm;
        out.signedDeltaPct = (candBpm - refBpm) / refBpm;
        out.absDeltaPct = std::abs(out.signedDeltaPct);
        out.isQuadrupleMultiple = true;
        return out;
    }

    // Nivel 1: x1 directo dentro del rango compatible (8%..10% según pitchRange del deck)
    const double directLimit = std::clamp(pitchRangePct, 8.0, 10.0) / 100.0;
    constexpr double kWideX1Limit = 0.12;
    constexpr double kHalfDoubleLimit = 0.08;

    const double directSigned = (candBpm - refBpm) / refBpm;
    const double directAbs = std::abs(directSigned);

    if (directAbs <= directLimit + 1e-9)
    {
        out.tier = AutomixBpmTier::DirectX1Preferred;
        out.matchedBpm = candBpm;
        out.signedDeltaPct = directSigned;
        out.absDeltaPct = directAbs;
        return out;
    }

    // Nivel 2: fallback x1 cercano hasta ±12%
    if (directAbs <= kWideX1Limit + 1e-9)
    {
        out.tier = AutomixBpmTier::DirectX1Wide;
        out.matchedBpm = candBpm;
        out.signedDeltaPct = directSigned;
        out.absDeltaPct = directAbs;
        return out;
    }

    // Nivel 3: último recurso x2 / ÷2 dentro de ±8% (nunca x4 / ÷4)
    double bestScaled = candBpm;
    double bestSigned = directSigned;
    double bestAbs = 1e9;
    for (double factor : { 2.0, 0.5 })
    {
        const double scaled = candBpm * factor;
        if (scaled < 30.0 || scaled > 300.0)
            continue;
        const double s = (scaled - refBpm) / refBpm;
        const double a = std::abs(s);
        if (a <= kHalfDoubleLimit + 1e-9 && a < bestAbs)
        {
            bestAbs = a;
            bestSigned = s;
            bestScaled = scaled;
        }
    }

    if (bestAbs <= kHalfDoubleLimit + 1e-9)
    {
        out.tier = AutomixBpmTier::HalfDoubleX2;
        out.matchedBpm = bestScaled;
        out.signedDeltaPct = bestSigned;
        out.absDeltaPct = bestAbs;
        out.isHalfOrDouble = true;
        return out;
    }

    out.tier = AutomixBpmTier::FallbackIncompatible;
    out.matchedBpm = candBpm;
    out.signedDeltaPct = directSigned;
    out.absDeltaPct = directAbs;
    return out;
}

template <typename CandidateT>
inline void sortAutomixScoredByTierAndScore(std::vector<CandidateT>& items)
{
    std::stable_sort(items.begin(), items.end(), [](const CandidateT& a, const CandidateT& b) {
        const int tierA = static_cast<int>(a.bpmTier);
        const int tierB = static_cast<int>(b.bpmTier);
        if (tierA != tierB)
            return tierA < tierB;
        if (a.score != b.score)
            return a.score > b.score;
        return a.bpmAbsDeltaPct < b.bpmAbsDeltaPct;
    });
}
