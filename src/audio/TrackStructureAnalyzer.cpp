#include "TrackStructureAnalyzer.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace
{
struct BiquadFilter
{
    double b0 { 1.0 }, b1 { 0.0 }, b2 { 0.0 };
    double a1 { 0.0 }, a2 { 0.0 };
    double z1 { 0.0 }, z2 { 0.0 };

    void setLowPass(double sampleRate, double cutoffHz, double q = 0.70710678)
    {
        const double w0 = juce::MathConstants<double>::twoPi * cutoffHz / sampleRate;
        const double cosW0 = std::cos(w0);
        const double sinW0 = std::sin(w0);
        const double alpha = sinW0 / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 - cosW0) * 0.5) / a0;
        b1 = (1.0 - cosW0) / a0;
        b2 = b0;
        a1 = (-2.0 * cosW0) / a0;
        a2 = (1.0 - alpha) / a0;
        reset();
    }

    void setHighPass(double sampleRate, double cutoffHz, double q = 0.70710678)
    {
        const double w0 = juce::MathConstants<double>::twoPi * cutoffHz / sampleRate;
        const double cosW0 = std::cos(w0);
        const double sinW0 = std::sin(w0);
        const double alpha = sinW0 / (2.0 * q);
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 + cosW0) * 0.5) / a0;
        b1 = -(1.0 + cosW0) / a0;
        b2 = b0;
        a1 = (-2.0 * cosW0) / a0;
        a2 = (1.0 - alpha) / a0;
        reset();
    }

    void reset()
    {
        z1 = 0.0;
        z2 = 0.0;
    }

    inline double process(double x) noexcept
    {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

struct BarMetrics
{
    double rms { 0.0 };
    double bassRms { 0.0 };
    double vocalRms { 0.0 };
    double bassFlux { 0.0 };
    double vocalFlux { 0.0 };
};

double computeMedian(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const size_t mid = values.size() / 2;
    std::nth_element(values.begin(), values.begin() + static_cast<ptrdiff_t>(mid), values.end());
    double m = values[mid];
    if ((values.size() % 2) == 0 && mid > 0)
    {
        const auto it = std::max_element(values.begin(), values.begin() + static_cast<ptrdiff_t>(mid));
        m = 0.5 * (*it + m);
    }
    return m;
}

double computePercentile95(std::vector<double> values)
{
    if (values.empty())
        return 0.0;
    const size_t idx = static_cast<size_t>(std::floor(0.95 * static_cast<double>(values.size() - 1)));
    std::nth_element(values.begin(), values.begin() + static_cast<ptrdiff_t>(idx), values.end());
    return values[idx];
}

double quantizeForwardToBar(double timeSec, double firstBeatOffset, double barSec)
{
    if (barSec <= 0.0)
        return timeSec;
    if (timeSec <= firstBeatOffset)
        return firstBeatOffset;
    const double k = std::ceil((timeSec - firstBeatOffset) / barSec - 1e-6);
    return firstBeatOffset + std::max(0.0, k) * barSec;
}
} // namespace

double TrackStructureAnalyzer::adjustMixOutForNoMixZones(double candidateMixOut,
                                                         double duration,
                                                         double beatInterval,
                                                         double firstBeatOffset,
                                                         const std::vector<NoMixZone>& zones)
{
    if (!std::isfinite(candidateMixOut) || !std::isfinite(duration) || duration <= 0.0)
        return 0.0;

    double result = juce::jlimit(0.5, duration, candidateMixOut);
    const double barSec = (beatInterval > 0.0) ? (4.0 * beatInterval) : 2.0;
    const double offset = (std::isfinite(firstBeatOffset) && firstBeatOffset >= 0.0 && firstBeatOffset < duration)
                              ? firstBeatOffset
                              : 0.0;

    for (const auto& zone : zones)
    {
        if (zone.start < zone.end && result >= zone.start - 0.05 && result < zone.end)
        {
            // Empujar hacia adelante hasta el primer downbeat de 4 beats donde el
            // ritmo haya regresado tras el tramo de caída.
            double pushed = quantizeForwardToBar(zone.end, offset, barSec);
            if (pushed < zone.end)
                pushed += barSec;
            if (pushed < duration - 0.5)
                result = pushed;
            else
                result = std::min(zone.end, std::max(0.5, duration - 1.0));
        }
    }

    return juce::jlimit(0.5, std::max(0.5, duration - 0.25), result);
}

double TrackStructureAnalyzer::quantizeTimeToBeatgrid(double targetSec,
                                                      double duration,
                                                      double bpm,
                                                      double firstBeatOffset)
{
    if (!std::isfinite(duration) || duration <= 0.0)
        return 0.0;
    const double minBound = std::min(0.5, duration * 0.25);
    const double maxBound = std::max(minBound, duration - 0.5);
    const double clamped = juce::jlimit(minBound, maxBound, std::isfinite(targetSec) ? targetSec : duration * 0.5);

    if (!std::isfinite(bpm) || bpm < 40.0 || bpm > 250.0)
        return clamped;

    const double beatSec = 60.0 / bpm;
    const double offset = (std::isfinite(firstBeatOffset) && firstBeatOffset >= 0.0 && firstBeatOffset < duration)
                              ? firstBeatOffset
                              : 0.0;
    const double snapped = offset + std::round((clamped - offset) / beatSec) * beatSec;
    return juce::jlimit(minBound, maxBound, snapped);
}

double TrackStructureAnalyzer::computeMixOutForPercentWindow(const TrackStructureResult& result,
                                                            double duration,
                                                            double bpm,
                                                            double firstBeatOffset,
                                                            int minPct,
                                                            int maxPct)
{
    if (!std::isfinite(duration) || duration <= 0.5)
        return 0.0;

    const int loPct = juce::jlimit(20, 95, minPct);
    const int hiPct = juce::jlimit(loPct, 95, maxPct);
    const double minSec = juce::jlimit(0.5, std::max(0.5, duration - 1.5), duration * (static_cast<double>(loPct) / 100.0));
    const double maxSec = juce::jlimit(minSec, std::max(minSec, duration - 1.0), duration * (static_cast<double>(hiPct) / 100.0));

    const double effBpm = (std::isfinite(bpm) && bpm >= 40.0 && bpm <= 250.0) ? bpm : 120.0;
    const double beatSec = 60.0 / effBpm;
    const double barSec = 4.0 * beatSec;
    const double offset = (std::isfinite(firstBeatOffset) && firstBeatOffset >= 0.0 && firstBeatOffset < duration)
                              ? firstBeatOffset
                              : 0.0;

    double candidate = 0.5 * (minSec + maxSec);
    if (!result.energyProfile.empty())
    {
        const int numBars = static_cast<int>(result.energyProfile.size());
        const int bStart = juce::jlimit(0, numBars - 1, static_cast<int>(std::floor((minSec - offset) / barSec)));
        const int bEnd = juce::jlimit(bStart, numBars - 1, static_cast<int>(std::ceil((maxSec - offset) / barSec)));

        double peakE = -1.0;
        int peakBar = bStart;
        for (int b = bStart; b <= bEnd; ++b)
        {
            const float prev = (b > 0) ? result.energyProfile[static_cast<size_t>(b - 1)] : result.energyProfile[static_cast<size_t>(b)];
            const double smooth = 0.5 * (static_cast<double>(prev) + static_cast<double>(result.energyProfile[static_cast<size_t>(b)]));
            if (smooth > peakE)
            {
                peakE = smooth;
                peakBar = b;
            }
        }

        int dropBar = peakBar;
        if (peakE > 0.05)
        {
            const int dropSearchEnd = std::min(numBars - 1, std::max(bEnd, peakBar + 2));
            const double dropCutoff = peakE * 0.80;
            bool inHigh = true;
            for (int b = peakBar + 1; b <= dropSearchEnd; ++b)
            {
                const double e = static_cast<double>(result.energyProfile[static_cast<size_t>(b)]);
                if (inHigh && e <= dropCutoff)
                {
                    dropBar = b;
                    break;
                }
                if (b == dropSearchEnd)
                    dropBar = std::min(bEnd, peakBar + 1);
            }
        }

        const int phraseBar = ((dropBar + 3) / 4) * 4;
        const double phraseSec = offset + static_cast<double>(phraseBar) * barSec;
        if (phraseSec >= minSec && phraseSec <= maxSec)
            candidate = phraseSec;
        else
            candidate = juce::jlimit(minSec, maxSec, offset + static_cast<double>(dropBar) * barSec);
    }

    candidate = quantizeTimeToBeatgrid(candidate, duration, effBpm, offset);
    return adjustMixOutForNoMixZones(candidate, duration, beatSec, offset, result.noMixZones);
}

TrackStructureResult TrackStructureAnalyzer::analyze(juce::AudioFormatReader* reader,
                                                     double bpm,
                                                     double firstBeatOffset,
                                                     const std::function<bool()>& shouldCancel)
{
    TrackStructureResult result;
    if (reader == nullptr || !std::isfinite(reader->sampleRate) || reader->sampleRate <= 1000.0
        || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        return result;

    const double sr = reader->sampleRate;
    const double duration = static_cast<double>(reader->lengthInSamples) / sr;
    if (!std::isfinite(duration) || duration <= 1.0)
        return result;

    const double effectiveBpm = (std::isfinite(bpm) && bpm >= 40.0 && bpm <= 250.0) ? bpm : 120.0;
    const double beatSec = 60.0 / effectiveBpm;
    const double barSec = 4.0 * beatSec;
    const double effectiveOffset = (std::isfinite(firstBeatOffset) && firstBeatOffset >= 0.0
                                    && firstBeatOffset < std::min(duration * 0.5, 30.0))
                                       ? firstBeatOffset
                                       : 0.0;

    const int numBars = juce::jlimit(1, 2048,
                                     static_cast<int>(std::ceil(std::max(0.0, duration - effectiveOffset) / barSec)));

    std::vector<double> barRmsSqSum(static_cast<size_t>(numBars), 0.0);
    std::vector<double> barBassSqSum(static_cast<size_t>(numBars), 0.0);
    std::vector<double> barVocalSqSum(static_cast<size_t>(numBars), 0.0);
    std::vector<juce::int64> barSampleCount(static_cast<size_t>(numBars), 0);
    std::vector<double> barBassFluxSum(static_cast<size_t>(numBars), 0.0);
    std::vector<double> barVocalFluxSum(static_cast<size_t>(numBars), 0.0);
    std::vector<int> barFrameCount(static_cast<size_t>(numBars), 0);

    // Diezmado ligero a ~11-12 kHz (el filtro más alto es 3000 Hz, muy por debajo de Nyquist)
    // y lectura en bloques grandes para reducir 4x-8x el costo CPU/I/O sin perder precisión en bars/25ms.
    const int decimFactor = (sr >= 40000.0) ? std::max(1, static_cast<int>(std::floor(sr / 11025.0))) : 1;
    const double effSr = sr / static_cast<double>(decimFactor);

    // Filtros IIR de 2.º orden (mono): graves 40-150 Hz, medios/vocales 300-3000 Hz
    BiquadFilter bassHp, bassLp, vocalHp, vocalLp;
    const bool useBassHp = effSr > 160.0;
    const bool useBassLp = effSr > 400.0;
    const bool useVocalHp = effSr > 800.0;
    const double vocalLpCutoff = std::min(3000.0, effSr * 0.42);
    const bool useVocalLp = vocalLpCutoff > 400.0;

    if (useBassHp)  bassHp.setHighPass(effSr, 40.0);
    if (useBassLp)  bassLp.setLowPass(effSr, 150.0);
    if (useVocalHp) vocalHp.setHighPass(effSr, 300.0);
    if (useVocalLp) vocalLp.setLowPass(effSr, vocalLpCutoff);

    const int chunkSize = 32768;
    const int channels = static_cast<int>(std::min(2u, reader->numChannels));
    juce::AudioBuffer<float> buffer(channels, chunkSize);

    const int frameSamples = std::max(16, static_cast<int>(std::llround(0.025 * effSr)));
    double frameBassSqSum = 0.0;
    double frameVocalSqSum = 0.0;
    int frameSampleCounter = 0;
    double prevFrameBassRms = 0.0;
    double prevFrameVocalRms = 0.0;
    bool hasPrevFrame = false;

    const auto cancelled = [&shouldCancel] { return shouldCancel && shouldCancel(); };

    juce::int64 pos = 0;
    while (pos < reader->lengthInSamples)
    {
        if (cancelled())
            return {};

        const int toRead = static_cast<int>(std::min<juce::int64>(chunkSize, reader->lengthInSamples - pos));
        if (!reader->read(&buffer, 0, toRead, pos, true, channels > 1))
            return {};

        const float* ch0 = buffer.getReadPointer(0);
        const float* ch1 = (channels > 1) ? buffer.getReadPointer(1) : nullptr;

        for (int i = 0; i < toRead; i += decimFactor)
        {
            const int endStep = std::min(i + decimFactor, toRead);
            double monoSum = 0.0;
            for (int k = i; k < endStep; ++k)
            {
                double m = static_cast<double>(ch0[k]);
                if (ch1 != nullptr)
                    m = 0.5 * (m + static_cast<double>(ch1[k]));
                if (std::isfinite(m))
                    monoSum += m;
            }
            const double mono = monoSum / static_cast<double>(endStep - i);

            double bassSample = mono;
            if (useBassHp) bassSample = bassHp.process(bassSample);
            if (useBassLp) bassSample = bassLp.process(bassSample);

            double vocalSample = mono;
            if (useVocalHp) vocalSample = vocalHp.process(vocalSample);
            if (useVocalLp) vocalSample = vocalLp.process(vocalSample);

            const double tSec = static_cast<double>(pos + i) / sr;
            int barIdx = 0;
            if (tSec > effectiveOffset)
                barIdx = juce::jlimit(0, numBars - 1,
                                      static_cast<int>((tSec - effectiveOffset) / barSec));

            const double bSq = bassSample * bassSample;
            const double vSq = vocalSample * vocalSample;
            barRmsSqSum[static_cast<size_t>(barIdx)] += mono * mono;
            barBassSqSum[static_cast<size_t>(barIdx)] += bSq;
            barVocalSqSum[static_cast<size_t>(barIdx)] += vSq;
            barSampleCount[static_cast<size_t>(barIdx)] += 1;

            frameBassSqSum += bSq;
            frameVocalSqSum += vSq;
            ++frameSampleCounter;
            if (frameSampleCounter >= frameSamples)
            {
                const double frameBassRms = std::sqrt(frameBassSqSum / static_cast<double>(frameSampleCounter));
                const double frameVocalRms = std::sqrt(frameVocalSqSum / static_cast<double>(frameSampleCounter));
                if (hasPrevFrame)
                {
                    const double bDiff = frameBassRms - prevFrameBassRms;
                    if (bDiff > 0.0)
                        barBassFluxSum[static_cast<size_t>(barIdx)] += bDiff;
                    const double vDiff = frameVocalRms - prevFrameVocalRms;
                    if (vDiff > 0.0)
                        barVocalFluxSum[static_cast<size_t>(barIdx)] += vDiff;
                    barFrameCount[static_cast<size_t>(barIdx)] += 1;
                }
                prevFrameBassRms = frameBassRms;
                prevFrameVocalRms = frameVocalRms;
                hasPrevFrame = true;
                frameBassSqSum = 0.0;
                frameVocalSqSum = 0.0;
                frameSampleCounter = 0;
            }
        }

        pos += toRead;
    }

    if (cancelled())
        return {};

    std::vector<BarMetrics> bars(static_cast<size_t>(numBars));
    std::vector<double> activeRms, activeBass, activeVocal, activeFlux;
    activeRms.reserve(static_cast<size_t>(numBars));
    activeBass.reserve(static_cast<size_t>(numBars));
    activeVocal.reserve(static_cast<size_t>(numBars));
    activeFlux.reserve(static_cast<size_t>(numBars));

    double maxBarRms = 0.0;
    for (int b = 0; b < numBars; ++b)
    {
        const auto idx = static_cast<size_t>(b);
        const double n = static_cast<double>(std::max<juce::int64>(1, barSampleCount[idx]));
        bars[idx].rms = std::sqrt(barRmsSqSum[idx] / n);
        bars[idx].bassRms = std::sqrt(barBassSqSum[idx] / n);
        bars[idx].vocalRms = std::sqrt(barVocalSqSum[idx] / n);
        bars[idx].bassFlux = (barFrameCount[idx] > 0)
                                 ? (barBassFluxSum[idx] / static_cast<double>(barFrameCount[idx]))
                                 : 0.0;
        bars[idx].vocalFlux = (barFrameCount[idx] > 0)
                                  ? (barVocalFluxSum[idx] / static_cast<double>(barFrameCount[idx]))
                                  : 0.0;
        maxBarRms = std::max(maxBarRms, bars[idx].rms);
    }

    if (maxBarRms <= 1e-7)
    {
        // Pista completamente silenciosa: valores seguros por defecto.
        result.analysisVersion = version;
        result.introType = "beat";
        result.mixInSeconds = effectiveOffset;
        result.mixOutMidSeconds = juce::jmax(0.5, duration * 0.45);
        result.mixOutFullSeconds = juce::jmax(0.5, duration * 0.78);
        result.mixOutSeconds = result.mixOutMidSeconds;
        result.energyProfile.assign(static_cast<size_t>(numBars), 0.0f);
        result.valid = true;
        return result;
    }

    for (int b = 0; b < numBars; ++b)
    {
        const auto& m = bars[static_cast<size_t>(b)];
        if (m.rms > maxBarRms * 0.08)
        {
            activeRms.push_back(m.rms);
            activeBass.push_back(m.bassRms);
            activeVocal.push_back(m.vocalRms);
            activeFlux.push_back(m.bassFlux);
        }
    }

    const double medianRms = activeRms.empty() ? maxBarRms : computeMedian(activeRms);
    const double medianBass = activeBass.empty() ? 0.0 : computeMedian(activeBass);
    const double medianVocal = activeVocal.empty() ? 0.0 : computeMedian(activeVocal);
    const double medianFlux = activeFlux.empty() ? 0.0 : computeMedian(activeFlux);

    // Construir energyProfile normalizado [0..1] por bloques de 4 beats
    std::vector<double> allRms;
    allRms.reserve(static_cast<size_t>(numBars));
    for (const auto& m : bars)
        allRms.push_back(m.rms);
    const double normRef = std::max(1e-7, computePercentile95(allRms));

    result.energyProfile.resize(static_cast<size_t>(numBars));
    for (int b = 0; b < numBars; ++b)
    {
        const float norm = static_cast<float>(juce::jlimit(0.0, 1.0, bars[static_cast<size_t>(b)].rms / normRef));
        result.energyProfile[static_cast<size_t>(b)] = norm;
    }

    // --- Regla 1: Detección de entrada de base rítmica (mixInSeconds) ---
    int mixInBar = 0;
    const int minStableBars = (numBars >= 6) ? 2 : 1; // 8 beats estables (4 beats si pista muy corta)
    const double bassThreshold = medianBass * 0.48;
    const double fluxThreshold = medianFlux * 0.25;

    auto barHasBeat = [&](int b) -> bool
    {
        const auto& m = bars[static_cast<size_t>(b)];
        if (medianBass <= 1e-8)
            return m.rms >= medianRms * 0.48;
        const bool strongBass = (m.bassRms >= bassThreshold);
        if (!strongBass)
            return false;
        if (medianFlux <= 1e-8)
            return true;
        return (m.bassFlux >= fluxThreshold) || (m.bassRms >= medianBass * 0.65);
    };

    bool foundBeatEntry = false;
    for (int b = 0; b + minStableBars <= numBars; ++b)
    {
        bool stable = true;
        for (int k = 0; k < minStableBars; ++k)
        {
            if (!barHasBeat(b + k))
            {
                stable = false;
                break;
            }
        }
        if (stable)
        {
            mixInBar = b;
            foundBeatEntry = true;
            break;
        }
    }

    if (!foundBeatEntry)
        mixInBar = 0;

    // --- Regla 2: Detección de entrada vocal sin graves (introType == "vocal") ---
    const int introBarsToCheck = std::min(2, numBars); // primeros 4-8 beats
    double introBassMean = 0.0;
    double introVocalMean = 0.0;
    double introVocalFluxMean = 0.0;
    double introRmsMean = 0.0;
    for (int b = 0; b < introBarsToCheck; ++b)
    {
        const auto& m = bars[static_cast<size_t>(b)];
        introBassMean += m.bassRms;
        introVocalMean += m.vocalRms;
        introVocalFluxMean += m.vocalFlux;
        introRmsMean += m.rms;
    }
    introBassMean /= static_cast<double>(introBarsToCheck);
    introVocalMean /= static_cast<double>(introBarsToCheck);
    introVocalFluxMean /= static_cast<double>(introBarsToCheck);
    introRmsMean /= static_cast<double>(introBarsToCheck);

    const double vocalModRatio = (introVocalMean > 1e-7) ? (introVocalFluxMean / introVocalMean) : 0.0;
    const bool lowBassIntro = (medianBass <= 1e-8) || (introBassMean < medianBass * 0.35);
    const bool strongVocalIntro = (introVocalMean >= std::max(1e-7, medianVocal * 0.55))
                               && (introVocalMean > introBassMean * 1.45)
                               && (introRmsMean >= medianRms * 0.15)
                               && (vocalModRatio >= 0.05);

    result.mixInSeconds = juce::jlimit(0.0, std::max(0.0, duration - 0.5),
                                       effectiveOffset + static_cast<double>(mixInBar) * barSec);

    if (lowBassIntro && strongVocalIntro)
        result.introType = "vocal";
    else if (mixInBar >= 2)
        result.introType = "melodic_long";
    else
        result.introType = "beat";

    // --- Regla 3: Zonas prohibidas intermedias por caída de ritmo/graves (noMixZones) ---
    const int interiorStartBar = std::max(mixInBar + 2, 2);
    const int interiorEndBar = std::max(interiorStartBar, numBars - 3);
    if (interiorEndBar > interiorStartBar + 1 && (medianBass > 1e-8 || medianFlux > 1e-8))
    {
        auto isDropBar = [&](int b) -> bool
        {
            const auto& m = bars[static_cast<size_t>(b)];
            const bool bassDrop = (medianBass > 1e-8) && (m.bassRms < medianBass * 0.30);
            const bool fluxDrop = (medianFlux > 1e-8) && (m.bassFlux < medianFlux * 0.25)
                               && (m.rms < medianRms * 0.75);
            return bassDrop || fluxDrop;
        };

        int runStart = -1;
        for (int b = interiorStartBar; b <= interiorEndBar; ++b)
        {
            const bool drop = (b < interiorEndBar) && isDropBar(b);
            if (drop)
            {
                if (runStart < 0)
                    runStart = b;
            }
            else if (runStart >= 0)
            {
                const int runLen = b - runStart;
                if (runLen >= 2) // mínimo 8 beats para considerar caída real
                {
                    const double s = juce::jlimit(0.0, duration, effectiveOffset + static_cast<double>(runStart) * barSec);
                    const double e = juce::jlimit(0.0, duration, effectiveOffset + static_cast<double>(b) * barSec);
                    if (e - s >= beatSec * 4.0)
                    {
                        if (!result.noMixZones.empty()
                            && s - result.noMixZones.back().end <= barSec * 1.05)
                        {
                            result.noMixZones.back().end = e;
                        }
                        else
                        {
                            result.noMixZones.push_back({ s, e });
                        }
                    }
                }
                runStart = -1;
            }
        }
    }

    // --- Regla 5 (v2): Dos puntos de salida post-coro (mixOutMidSeconds ~40-60% y mixOutFullSeconds ~65-85%) ---
    std::vector<double> smoothEnergy(static_cast<size_t>(numBars), 0.0);
    double globalEnergySum = 0.0;
    for (int b = 0; b < numBars; ++b)
    {
        double sum = result.energyProfile[static_cast<size_t>(b)];
        int cnt = 1;
        if (b > 0) { sum += result.energyProfile[static_cast<size_t>(b - 1)]; ++cnt; }
        smoothEnergy[static_cast<size_t>(b)] = sum / static_cast<double>(cnt);
        globalEnergySum += result.energyProfile[static_cast<size_t>(b)];
    }
    const double globalMeanEnergy = globalEnergySum / static_cast<double>(std::max(1, numBars));

    auto quantizePhraseForward = [&](int targetBar) -> int
    {
        int phraseBar = ((targetBar + 3) / 4) * 4;
        if ((phraseBar % 8) != 0 && (phraseBar + 4) * barSec < duration - 2.0 * barSec
            && std::abs((targetBar + 4) - phraseBar) <= 1)
        {
            phraseBar += 4;
        }
        return phraseBar;
    };

    auto quantizePhraseNearest = [&](double targetSec) -> double
    {
        const double phraseSec = (duration >= 24.0 * barSec) ? (4.0 * barSec) : barSec;
        const double k = std::round((targetSec - effectiveOffset) / phraseSec);
        return juce::jlimit(std::min(duration * 0.35, result.mixInSeconds + barSec),
                            std::max(0.5, duration - 1.5),
                            effectiveOffset + std::max(1.0, k) * phraseSec);
    };

    // A) mixOutMidSeconds: primer descenso sostenido tras primer coro en [35%, 60%] (fallback ~45%)
    {
        const int midStartBar = juce::jlimit(
            std::min(numBars - 1, mixInBar + 1), numBars - 1,
            static_cast<int>(std::floor((0.35 * duration - effectiveOffset) / barSec)));
        const int midEndBar = juce::jlimit(
            midStartBar, numBars - 1,
            static_cast<int>(std::ceil((0.60 * duration - effectiveOffset) / barSec)));
        const int midDropLimitBar = juce::jlimit(
            midStartBar, numBars - 1,
            static_cast<int>(std::ceil((0.66 * duration - effectiveOffset) / barSec)));

        double peakMid = 0.0;
        for (int b = midStartBar; b <= midEndBar; ++b)
            peakMid = std::max(peakMid, smoothEnergy[static_cast<size_t>(b)]);

        const bool hasClearMidChorus = (peakMid >= 0.55) && (peakMid >= globalMeanEnergy * 1.12);
        double rawMidOut = quantizePhraseNearest(duration * 0.45);

        if (hasClearMidChorus)
        {
            const double chorusThresh = peakMid * 0.78;
            int firstChorusStart = -1;
            int firstChorusEnd = -1;
            for (int b = midStartBar; b <= midEndBar; ++b)
            {
                if (smoothEnergy[static_cast<size_t>(b)] >= chorusThresh)
                {
                    if (firstChorusStart < 0)
                        firstChorusStart = b;
                    firstChorusEnd = b;
                }
                else if (firstChorusStart >= 0 && (firstChorusEnd - firstChorusStart + 1) >= 2)
                {
                    break; // Primer bloque sostenido de coro terminado
                }
                else
                {
                    firstChorusStart = -1;
                    firstChorusEnd = -1;
                }
            }

            if (firstChorusEnd >= midStartBar)
            {
                int dropBar = std::min(numBars - 1, firstChorusEnd + 1);
                const double dropCutoff = peakMid * 0.80;
                for (int b = firstChorusEnd + 1; b <= midDropLimitBar; ++b)
                {
                    if (result.energyProfile[static_cast<size_t>(b)] <= dropCutoff
                        || bars[static_cast<size_t>(b)].rms <= medianRms * 0.88)
                    {
                        dropBar = b;
                        break;
                    }
                }
                const int phraseBar = quantizePhraseForward(dropBar);
                const double cand = effectiveOffset + static_cast<double>(phraseBar) * barSec;
                if (cand >= 0.35 * duration && cand <= 0.65 * duration && cand < duration - 1.5)
                    rawMidOut = cand;
                else
                    rawMidOut = juce::jlimit(0.35 * duration, std::min(0.62 * duration, std::max(0.5, duration - 1.5)),
                                             effectiveOffset + static_cast<double>(dropBar) * barSec);
            }
        }

        result.mixOutMidSeconds = adjustMixOutForNoMixZones(
            rawMidOut, duration, beatSec, effectiveOffset, result.noMixZones);
    }

    // B) mixOutFullSeconds: último pico post-coro tradicional en [65%, 85%]
    {
        const int searchStartBar = juce::jlimit(0, numBars - 1,
                                                static_cast<int>(std::floor((0.65 * duration - effectiveOffset) / barSec)));
        const int searchEndBar = juce::jlimit(searchStartBar, numBars - 1,
                                              static_cast<int>(std::ceil((0.85 * duration - effectiveOffset) / barSec)));

        double peakWindowEnergy = 0.0;
        for (int b = searchStartBar; b <= searchEndBar; ++b)
            peakWindowEnergy = std::max(peakWindowEnergy, smoothEnergy[static_cast<size_t>(b)]);

        int chorusEndBar = searchEndBar;
        if (peakWindowEnergy > 0.05)
        {
            const double chorusThresh = peakWindowEnergy * 0.72;
            int lastHigh = -1;
            for (int b = searchStartBar; b <= searchEndBar; ++b)
            {
                if (smoothEnergy[static_cast<size_t>(b)] >= chorusThresh)
                    lastHigh = b;
            }
            if (lastHigh >= 0)
                chorusEndBar = lastHigh;
        }

        const int dropLimitBar = juce::jlimit(chorusEndBar, numBars - 1,
                                              static_cast<int>(std::ceil((0.93 * duration - effectiveOffset) / barSec)));
        int postChorusDropBar = std::min(numBars - 1, chorusEndBar + 1);
        const double dropCutoff = peakWindowEnergy * 0.78;
        for (int b = chorusEndBar + 1; b <= dropLimitBar; ++b)
        {
            if (result.energyProfile[static_cast<size_t>(b)] <= dropCutoff
                || bars[static_cast<size_t>(b)].rms <= medianRms * 0.85)
            {
                postChorusDropBar = b;
                break;
            }
        }

        const int phraseBar = quantizePhraseForward(postChorusDropBar);
        double rawFullOut = effectiveOffset + static_cast<double>(phraseBar) * barSec;
        if (rawFullOut > duration - 1.5)
            rawFullOut = effectiveOffset + static_cast<double>(postChorusDropBar) * barSec;
        if (rawFullOut <= 0.5 || rawFullOut >= duration)
            rawFullOut = duration * 0.80;

        result.mixOutFullSeconds = adjustMixOutForNoMixZones(
            rawFullOut, duration, beatSec, effectiveOffset, result.noMixZones);
    }

    auto hasVocalNear = [&](double anchorSec) -> bool
    {
        if (medianVocal <= 1e-8 || anchorSec <= 0.0 || numBars <= 0)
            return false;
        const int wStart = juce::jlimit(0, numBars - 1,
            static_cast<int>(std::floor((anchorSec - 4.0 - effectiveOffset) / barSec)));
        const int wEnd = juce::jlimit(wStart, numBars - 1,
            static_cast<int>(std::ceil((anchorSec + 12.0 - effectiveOffset) / barSec)));
        int vocalBars = 0;
        for (int b = wStart; b <= wEnd; ++b)
        {
            const auto& m = bars[static_cast<size_t>(b)];
            const double vMod = (m.vocalRms > 1e-7) ? (m.vocalFlux / m.vocalRms) : 0.0;
            if (m.vocalRms >= std::max(1e-7, medianVocal * 0.60) && vMod >= 0.04)
                ++vocalBars;
        }
        return vocalBars >= 2;
    };
    result.vocalInMixWindow = hasVocalNear(result.mixOutMidSeconds) || hasVocalNear(result.mixOutFullSeconds);

    // Calcular bestBassLoopSeconds: bloque de 4 beats con máxima energía grave (40-150 Hz)
    // y menor presencia vocal (300 Hz - 3 kHz), fuera de noMixZones si es posible.
    {
        double maxBassVal = 1e-7;
        double maxVocVal = 1e-7;
        double maxFluxVal = 1e-7;
        for (const auto& m : bars)
        {
            maxBassVal = std::max(maxBassVal, m.bassRms);
            maxVocVal = std::max(maxVocVal, m.vocalRms);
            maxFluxVal = std::max(maxFluxVal, m.bassFlux);
        }

        const int loopStartMinBar = juce::jlimit(0, std::max(0, numBars - 1), mixInBar);
        const int loopEndMaxBar = std::max(loopStartMinBar, numBars - 2);
        double bestBassScore = -1e9;
        double bestLoopSec = juce::jlimit(0.0, std::max(0.0, duration - barSec), result.mixInSeconds);

        for (int b = loopStartMinBar; b <= loopEndMaxBar; ++b)
        {
            const double sec = effectiveOffset + static_cast<double>(b) * barSec;
            if (sec + barSec > duration)
                break;

            bool inNoMix = false;
            for (const auto& z : result.noMixZones)
            {
                if (sec < z.end && (sec + barSec) > z.start)
                {
                    inNoMix = true;
                    break;
                }
            }

            const auto& m = bars[static_cast<size_t>(b)];
            const double bassNorm = m.bassRms / maxBassVal;
            const double vocNorm = m.vocalRms / maxVocVal;
            const double fluxNorm = m.bassFlux / maxFluxVal;
            double score = bassNorm * 1.4 - vocNorm * 1.2 + fluxNorm * 0.35 - (inNoMix ? 1.5 : 0.0);
            if (score > bestBassScore)
            {
                bestBassScore = score;
                bestLoopSec = sec;
            }
        }
        result.bestBassLoopSeconds = juce::jlimit(0.0, std::max(0.0, duration - barSec), bestLoopSec);
    }

    // Por defecto, mixOutSeconds apunta a mixOutMidSeconds (~40-60%)
    result.mixOutSeconds = result.mixOutMidSeconds;

    result.analysisVersion = version;
    result.valid = true;
    result.valid = isValidTrackStructure(result, duration);
    if (!result.valid)
    {
        result.mixInSeconds = juce::jlimit(0.0, std::max(0.0, duration - 0.5), result.mixInSeconds);
        result.mixOutMidSeconds = juce::jlimit(0.5, duration, result.mixOutMidSeconds > 0.0 ? result.mixOutMidSeconds : duration * 0.45);
        result.mixOutFullSeconds = juce::jlimit(0.5, duration, result.mixOutFullSeconds > 0.0 ? result.mixOutFullSeconds : duration * 0.78);
        result.mixOutSeconds = result.mixOutMidSeconds;
        result.valid = true;
        result.valid = isValidTrackStructure(result, duration);
    }

    return result;
}
