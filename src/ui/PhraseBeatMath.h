#pragma once

#include "../audio/TrackSection.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace PhraseBeatMath
{
    inline int computeActiveBeatIndex(bool loaded,
                                      double originalBpm,
                                      double positionSec,
                                      double firstBeatOffsetSec) noexcept
    {
        if (!loaded
            || !std::isfinite(originalBpm) || originalBpm <= 0.0
            || !std::isfinite(positionSec) || !std::isfinite(firstBeatOffsetSec))
        {
            return -1;
        }

        const double beatPeriod = 60.0 / originalBpm;
        const double beatPos = (positionSec - firstBeatOffsetSec) / beatPeriod;
        return ((static_cast<int>(std::floor(beatPos)) % 4) + 4) % 4;
    }

    inline double computePhrasePhase(bool loaded,
                                     double originalBpm,
                                     double positionSec,
                                     double firstBeatOffsetSec,
                                     int phraseBeats) noexcept
    {
        if (!loaded
            || !std::isfinite(originalBpm) || originalBpm <= 0.0
            || !std::isfinite(positionSec) || !std::isfinite(firstBeatOffsetSec)
            || phraseBeats <= 0)
        {
            return -1.0;
        }

        const double beatPeriod = 60.0 / originalBpm;
        const double beatPos = (positionSec - firstBeatOffsetSec) / beatPeriod;
        const double pb = static_cast<double>(phraseBeats);
        double phase = std::fmod(std::fmod(beatPos, pb) + pb, pb) / pb;
        if (!std::isfinite(phase) || phase < 0.0 || phase >= 1.0)
            phase = 0.0;
        return phase;
    }

    inline int quantizePhraseBeats(double rawBeats) noexcept
    {
        if (rawBeats <= 12.0)
            return 8;
        if (rawBeats <= 24.0)
            return 16;
        return 32;
    }

    inline int fallbackPhraseLengthForBpm(double originalBpm, double durationSec) noexcept
    {
        if (!std::isfinite(originalBpm) || originalBpm <= 0.0)
            return 16;

        if (originalBpm < 114.0)
            return 8;

        if (originalBpm > 138.0 || (std::isfinite(durationSec) && durationSec >= 330.0))
            return 32;

        return 16;
    }

    inline int detectDominantPhraseLength(double originalBpm,
                                          double durationSec,
                                          const std::vector<float>& energyProfile,
                                          const std::vector<TrackSection>& sections) noexcept
    {
        const int fallback = fallbackPhraseLengthForBpm(originalBpm, durationSec);
        static constexpr std::array<int, 3> kScales { 8, 16, 32 };

        auto bucketFor = [](int beats) -> int
        {
            const int q = quantizePhraseBeats(static_cast<double>(beats));
            if (q == 8) return 0;
            if (q == 16) return 1;
            return 2;
        };

        // 1. Analizar saltos de energía por compás de 4 tiempos (energyProfile).
        if (energyProfile.size() >= 16)
        {
            const size_t n = energyProfile.size();
            std::vector<float> delta(n, 0.0f);
            double sumDelta = 0.0;
            for (size_t b = 1; b < n; ++b)
            {
                const float d = std::abs(energyProfile[b] - energyProfile[b - 1]);
                delta[b] = d;
                sumDelta += static_cast<double>(d);
            }

            const float meanDelta = static_cast<float>(sumDelta / static_cast<double>(n - 1));
            const float thresh = std::max(0.08f, meanDelta * 1.35f);

            std::vector<size_t> peakBars;
            for (size_t b = 1; b < n; ++b)
            {
                const bool geLeft = delta[b] >= delta[b - 1];
                const bool gtRight = (b + 1 >= n) || (delta[b] > delta[b + 1]);
                if (geLeft && gtRight && delta[b] >= thresh)
                {
                    if (peakBars.empty() || (b - peakBars.back()) >= 2)
                        peakBars.push_back(b);
                }
            }

            if (peakBars.size() >= 4)
            {
                std::array<int, 3> votes { 0, 0, 0 };
                int intervals = 0;
                for (size_t i = 1; i < peakBars.size(); ++i)
                {
                    const int diffBars = static_cast<int>(peakBars[i] - peakBars[i - 1]);
                    if (diffBars < 2 || diffBars > 12)
                        continue;

                    const int beats = diffBars * 4;
                    const int idx = bucketFor(beats);
                    const int exactWeight = (beats == 8 || beats == 16 || beats == 32) ? 2 : 1;
                    votes[static_cast<size_t>(idx)] += exactWeight;
                    ++intervals;
                }

                if (intervals >= 3)
                {
                    int bestIdx = 0;
                    int secondBest = -1;
                    for (int i = 1; i < 3; ++i)
                    {
                        if (votes[static_cast<size_t>(i)] > votes[static_cast<size_t>(bestIdx)])
                        {
                            secondBest = votes[static_cast<size_t>(bestIdx)];
                            bestIdx = i;
                        }
                        else if (votes[static_cast<size_t>(i)] > secondBest)
                        {
                            secondBest = votes[static_cast<size_t>(i)];
                        }
                    }
                    if (secondBest < 0)
                        secondBest = 0;

                    if (votes[static_cast<size_t>(bestIdx)] >= 3 && votes[static_cast<size_t>(bestIdx)] > secondBest)
                        return kScales[static_cast<size_t>(bestIdx)];
                }
            }
        }

        // 2. Complemento por secciones estructurales interiores (2..10 compases = 8..40 tiempos).
        if (sections.size() >= 4)
        {
            std::array<int, 3> votes { 0, 0, 0 };
            int validCount = 0;
            for (size_t i = 1; i + 1 < sections.size(); ++i)
            {
                const int bars = sections[i].bars;
                if (bars < 2 || bars > 10)
                    continue;

                const int beats = bars * 4;
                const int idx = bucketFor(beats);
                votes[static_cast<size_t>(idx)] += 1;
                ++validCount;
            }

            if (validCount >= 3)
            {
                int bestIdx = 0;
                int secondBest = 0;
                for (int i = 1; i < 3; ++i)
                {
                    if (votes[static_cast<size_t>(i)] > votes[static_cast<size_t>(bestIdx)])
                    {
                        secondBest = votes[static_cast<size_t>(bestIdx)];
                        bestIdx = i;
                    }
                    else if (votes[static_cast<size_t>(i)] > secondBest)
                    {
                        secondBest = votes[static_cast<size_t>(i)];
                    }
                }

                if (votes[static_cast<size_t>(bestIdx)] >= 3 && votes[static_cast<size_t>(bestIdx)] > secondBest)
                    return kScales[static_cast<size_t>(bestIdx)];
            }
        }

        return fallback;
    }
} // namespace PhraseBeatMath
