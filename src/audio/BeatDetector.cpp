#include "BeatDetector.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <vector>

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kMinBpm = 60.0;
constexpr double kMaxBpm = 200.0;
constexpr double kLogCompressionGamma = 100.0;
constexpr double kRmsWindowSeconds = 0.020; // 20 ms short RMS window
constexpr double kHopSeconds = 0.005;       // 5 ms hop (~200 Hz envelope rate)

struct BiquadCoeffs
{
    double b0 { 1.0 };
    double b1 { 0.0 };
    double b2 { 0.0 };
    double a1 { 0.0 };
    double a2 { 0.0 };
};

BiquadCoeffs makeButterworthHighPass(double sampleRate, double cutoffHz) noexcept
{
    const double clampedFc = juce::jlimit(5.0, sampleRate * 0.45, cutoffHz);
    const double w0 = 2.0 * kPi * clampedFc / sampleRate;
    const double cosW = std::cos(w0);
    const double sinW = std::sin(w0);
    const double q = 0.7071067811865475; // Butterworth 2nd order (1 / sqrt(2))
    const double alpha = sinW / (2.0 * q);
    const double a0 = 1.0 + alpha;

    BiquadCoeffs c;
    c.b0 = ((1.0 + cosW) * 0.5) / a0;
    c.b1 = (-(1.0 + cosW)) / a0;
    c.b2 = ((1.0 + cosW) * 0.5) / a0;
    c.a1 = (-2.0 * cosW) / a0;
    c.a2 = (1.0 - alpha) / a0;
    return c;
}

BiquadCoeffs makeButterworthLowPass(double sampleRate, double cutoffHz) noexcept
{
    const double clampedFc = juce::jlimit(10.0, sampleRate * 0.45, cutoffHz);
    const double w0 = 2.0 * kPi * clampedFc / sampleRate;
    const double cosW = std::cos(w0);
    const double sinW = std::sin(w0);
    const double q = 0.7071067811865475;
    const double alpha = sinW / (2.0 * q);
    const double a0 = 1.0 + alpha;

    BiquadCoeffs c;
    c.b0 = ((1.0 - cosW) * 0.5) / a0;
    c.b1 = (1.0 - cosW) / a0;
    c.b2 = ((1.0 - cosW) * 0.5) / a0;
    c.a1 = (-2.0 * cosW) / a0;
    c.a2 = (1.0 - alpha) / a0;
    return c;
}

void runBiquadForwardInPlace(std::vector<double>& buf, const BiquadCoeffs& c) noexcept
{
    double z1 = 0.0;
    double z2 = 0.0;
    for (size_t i = 0; i < buf.size(); ++i)
    {
        const double x = buf[i];
        const double y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        buf[i] = y;
    }
}

void runBiquadReverseInPlace(std::vector<double>& buf, const BiquadCoeffs& c) noexcept
{
    double z1 = 0.0;
    double z2 = 0.0;
    for (size_t i = buf.size(); i > 0; --i)
    {
        const double x = buf[i - 1];
        const double y = c.b0 * x + z1;
        z1 = c.b1 * x - c.a1 * y + z2;
        z2 = c.b2 * x - c.a2 * y;
        buf[i - 1] = y;
    }
}

// Zero-phase IIR filtering (forward + backward pass with reflected boundary padding)
// to preserve exact kick transient timing (0.0 ms group delay).
void applyZeroPhaseBiquad(std::vector<double>& signal, const BiquadCoeffs& c, double sampleRate)
{
    const size_t n = signal.size();
    if (n < 4)
        return;

    const size_t pad = std::min<size_t>(n - 1, static_cast<size_t>(std::lround(0.25 * sampleRate)));
    std::vector<double> padded(n + 2 * pad, 0.0);

    for (size_t i = 0; i < pad; ++i)
    {
        const size_t src = pad - i;
        padded[i] = 2.0 * signal[0] - signal[src];
    }
    std::copy(signal.begin(), signal.end(), padded.begin() + static_cast<std::ptrdiff_t>(pad));
    for (size_t i = 0; i < pad; ++i)
    {
        const size_t src = n - 2 - i;
        padded[pad + n + i] = 2.0 * signal[n - 1] - signal[src];
    }

    runBiquadForwardInPlace(padded, c);
    runBiquadReverseInPlace(padded, c);

    std::copy(padded.begin() + static_cast<std::ptrdiff_t>(pad),
              padded.begin() + static_cast<std::ptrdiff_t>(pad + n),
              signal.begin());
}

std::vector<double> readMonoSegment(juce::AudioFormatReader* reader, int64_t startSample, int64_t numSamples)
{
    std::vector<double> mono(static_cast<size_t>(numSamples), 0.0);
    const int numChannels = juce::jmax(1, static_cast<int>(reader->numChannels));
    constexpr int chunkSize = 8192;
    juce::AudioBuffer<float> buffer(numChannels, chunkSize);

    int64_t offset = 0;
    while (offset < numSamples)
    {
        const int toRead = static_cast<int>(std::min<int64_t>(chunkSize, numSamples - offset));
        buffer.clear();
        if (!reader->read(&buffer, 0, toRead, startSample + offset, true, true))
            break;

        if (numChannels == 1)
        {
            const float* ch0 = buffer.getReadPointer(0);
            for (int i = 0; i < toRead; ++i)
                mono[static_cast<size_t>(offset + i)] = static_cast<double>(ch0[i]);
        }
        else
        {
            const double invCh = 1.0 / static_cast<double>(numChannels);
            for (int ch = 0; ch < numChannels; ++ch)
            {
                const float* ptr = buffer.getReadPointer(ch);
                for (int i = 0; i < toRead; ++i)
                    mono[static_cast<size_t>(offset + i)] += static_cast<double>(ptr[i]) * invCh;
            }
        }

        offset += toRead;
    }

    return mono;
}

struct BandOnsetData
{
    std::vector<double> bandSignal; // zero-phase bandpass waveform
    std::vector<double> rmsEnv;     // 20 ms centered RMS envelope at hop rate
    std::vector<double> onsetRaw;   // half-wave rectified log flux O[n]
    std::vector<double> onsetClean; // local-baseline-subtracted onset flux
    double peakRms { 0.0 };
    double p95Rms { 0.0 };
    double hopSec { kHopSeconds };
    int hopSamples { 1 };
};

double percentileValue(std::vector<double> values, double q)
{
    if (values.empty())
        return 0.0;
    const size_t idx = std::min(values.size() - 1,
                                static_cast<size_t>(std::floor(q * static_cast<double>(values.size() - 1))));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(idx), values.end());
    return values[idx];
}

BandOnsetData extractBandOnset(const std::vector<double>& mono,
                               double sampleRate,
                               double lowCutHz,
                               double highCutHz)
{
    BandOnsetData out;
    if (mono.size() < 64 || sampleRate <= 0.0)
        return out;

    out.bandSignal = mono;
    applyZeroPhaseBiquad(out.bandSignal, makeButterworthHighPass(sampleRate, lowCutHz), sampleRate);
    applyZeroPhaseBiquad(out.bandSignal, makeButterworthLowPass(sampleRate, highCutHz), sampleRate);

    const size_t n = out.bandSignal.size();
    std::vector<double> prefixSq(n + 1, 0.0);
    for (size_t i = 0; i < n; ++i)
    {
        const double v = out.bandSignal[i];
        prefixSq[i + 1] = prefixSq[i] + v * v;
    }

    const int winSamples = std::max(16, static_cast<int>(std::lround(kRmsWindowSeconds * sampleRate)));
    const int halfWin = winSamples / 2;
    out.hopSamples = std::max(8, static_cast<int>(std::lround(kHopSeconds * sampleRate)));
    out.hopSec = static_cast<double>(out.hopSamples) / sampleRate;

    const size_t numFrames = (n + static_cast<size_t>(out.hopSamples) - 1) / static_cast<size_t>(out.hopSamples);
    if (numFrames < 16)
        return out;

    out.rmsEnv.resize(numFrames, 0.0);
    for (size_t f = 0; f < numFrames; ++f)
    {
        const int64_t center = static_cast<int64_t>(f) * out.hopSamples;
        const size_t lo = static_cast<size_t>(std::max<int64_t>(0, center - halfWin));
        const size_t hi = static_cast<size_t>(std::min<int64_t>(static_cast<int64_t>(n), center + (winSamples - halfWin)));
        const double len = static_cast<double>(std::max<size_t>(1, hi - lo));
        out.rmsEnv[f] = std::sqrt(std::max(0.0, (prefixSq[hi] - prefixSq[lo]) / len));
        out.peakRms = std::max(out.peakRms, out.rmsEnv[f]);
    }

    out.p95Rms = percentileValue(out.rmsEnv, 0.95);
    const double p99Rms = percentileValue(out.rmsEnv, 0.99);
    const double normRef = std::max(p99Rms, out.peakRms * 0.5);

    out.onsetRaw.assign(numFrames, 0.0);
    out.onsetClean.assign(numFrames, 0.0);

    if (out.peakRms < 1.0e-6 || normRef < 1.0e-9)
        return out;

    std::vector<double> logEnv(numFrames, 0.0);
    for (size_t f = 0; f < numFrames; ++f)
    {
        const double eNorm = std::clamp(out.rmsEnv[f] / normRef, 0.0, 2.5);
        logEnv[f] = std::log(1.0 + kLogCompressionGamma * eNorm);
    }

    for (size_t f = 1; f < numFrames; ++f)
        out.onsetRaw[f] = std::max(0.0, logEnv[f] - logEnv[f - 1]);

    // Adaptive local mean subtraction (~160 ms centered window) to reject
    // stationary broadband/filtered noise while preserving sharp transient attacks.
    const int localHalf = std::max(4, static_cast<int>(std::lround(0.080 / out.hopSec)));
    std::vector<double> prefixOnset(numFrames + 1, 0.0);
    for (size_t f = 0; f < numFrames; ++f)
        prefixOnset[f + 1] = prefixOnset[f] + out.onsetRaw[f];

    for (size_t f = 0; f < numFrames; ++f)
    {
        const size_t lo = (f > static_cast<size_t>(localHalf)) ? (f - static_cast<size_t>(localHalf)) : 0;
        const size_t hi = std::min(numFrames, f + static_cast<size_t>(localHalf) + 1);
        const double localMean = (prefixOnset[hi] - prefixOnset[lo]) / static_cast<double>(hi - lo);
        out.onsetClean[f] = std::max(0.0, out.onsetRaw[f] - 1.15 * localMean);
    }

    return out;
}

double sampleLinear(const std::vector<double>& vec, double index) noexcept
{
    if (vec.empty() || index < 0.0)
        return 0.0;
    const size_t i0 = static_cast<size_t>(index);
    if (i0 + 1 >= vec.size())
        return (i0 < vec.size()) ? vec[i0] : 0.0;
    const double frac = index - static_cast<double>(i0);
    return vec[i0] * (1.0 - frac) + vec[i0 + 1] * frac;
}

int countDistinctOnsetPeaks(const std::vector<double>& onset, double hopSec)
{
    if (onset.size() < 8)
        return 0;

    const double sum = std::accumulate(onset.begin(), onset.end(), 0.0);
    const double mean = sum / static_cast<double>(onset.size());
    double var = 0.0;
    for (double v : onset)
    {
        const double d = v - mean;
        var += d * d;
    }
    const double stddev = std::sqrt(var / static_cast<double>(onset.size()));
    const double threshold = mean + 1.25 * stddev;
    if (threshold <= 1.0e-5)
        return 0;

    const int minDist = std::max(1, static_cast<int>(std::lround(0.24 / hopSec)));
    int count = 0;
    int lastPeak = -minDist - 1;
    for (size_t i = 1; i + 1 < onset.size(); ++i)
    {
        if (onset[i] > threshold && onset[i] >= onset[i - 1] && onset[i] > onset[i + 1])
        {
            if (static_cast<int>(i) - lastPeak >= minDist)
            {
                ++count;
                lastPeak = static_cast<int>(i);
            }
        }
    }
    return count;
}

struct CombPhaseScore
{
    double bestScore { 0.0 };
    double meanScore { 0.0 };
    double stdScore { 0.0 };
    double zScore { 0.0 };
    double bestPhaseSec { 0.0 };
};

CombPhaseScore evaluateCombAtBpm(const std::vector<double>& onset,
                                 double hopSec,
                                 double bpm,
                                 double phaseStepSec)
{
    CombPhaseScore res;
    if (onset.size() < 16 || bpm <= 0.0 || hopSec <= 0.0)
        return res;

    const double beatPeriod = 60.0 / bpm;
    const double totalDuration = static_cast<double>(onset.size() - 1) * hopSec;
    const int numPhases = std::max(8, static_cast<int>(std::lround(beatPeriod / phaseStepSec)));
    const double actualStep = beatPeriod / static_cast<double>(numPhases);

    std::vector<double> phaseScores(static_cast<size_t>(numPhases), 0.0);
    double scoreSum = 0.0;
    double bestScore = -1.0;
    double bestPhase = 0.0;

    for (int p = 0; p < numPhases; ++p)
    {
        const double phi = static_cast<double>(p) * actualStep;
        double sum = 0.0;
        int beats = 0;
        for (double t = phi; t <= totalDuration; t += beatPeriod)
        {
            const double frameIdx = t / hopSec;
            // Integrate small +-1 frame neighborhood to stay tolerant to sub-hop phase
            const double val = 0.25 * sampleLinear(onset, frameIdx - 1.0)
                             + 0.50 * sampleLinear(onset, frameIdx)
                             + 0.25 * sampleLinear(onset, frameIdx + 1.0);
            sum += val;
            ++beats;
        }
        const double avg = (beats > 0) ? (sum / static_cast<double>(beats)) : 0.0;
        phaseScores[static_cast<size_t>(p)] = avg;
        scoreSum += avg;
        if (avg > bestScore)
        {
            bestScore = avg;
            bestPhase = phi;
        }
    }

    res.bestScore = std::max(0.0, bestScore);
    res.meanScore = scoreSum / static_cast<double>(numPhases);
    double var = 0.0;
    for (double s : phaseScores)
    {
        const double d = s - res.meanScore;
        var += d * d;
    }
    res.stdScore = std::sqrt(var / static_cast<double>(numPhases));
    res.zScore = (res.stdScore > 1.0e-12) ? ((res.bestScore - res.meanScore) / res.stdScore) : 0.0;
    res.bestPhaseSec = bestPhase;
    return res;
}

double estimateTempoFromOnset(const std::vector<double>& onset, double hopSec, double& outCombSnr)
{
    outCombSnr = 0.0;
    const size_t n = onset.size();
    if (n < 64 || hopSec <= 0.0)
        return 0.0;

    const int peakCount = countDistinctOnsetPeaks(onset, hopSec);
    if (peakCount < 4)
        return 0.0;

    // 1. Normalized autocorrelation over lags covering 0.25s..2.1s (supports 1*lag..4*lag)
    const int maxLag = std::min(static_cast<int>(n / 2), static_cast<int>(std::ceil(2.15 / hopSec)));
    if (maxLag < 40)
        return 0.0;

    // Smooth onset lightly and center around zero mean so stationary noise has ACF ~ 0
    std::vector<double> smoothOnset(n, 0.0);
    double smoothSum = 0.0;
    for (size_t i = 0; i < n; ++i)
    {
        const double prev = (i > 0) ? onset[i - 1] : 0.0;
        const double next = (i + 1 < n) ? onset[i + 1] : 0.0;
        smoothOnset[i] = 0.25 * prev + 0.50 * onset[i] + 0.25 * next;
        smoothSum += smoothOnset[i];
    }
    const double smoothMean = smoothSum / static_cast<double>(n);
    for (double& v : smoothOnset)
        v -= smoothMean;

    std::vector<double> acf(static_cast<size_t>(maxLag + 1), 0.0);
    for (int lag = 0; lag <= maxLag; ++lag)
    {
        double s = 0.0;
        const size_t limit = n - static_cast<size_t>(lag);
        for (size_t i = 0; i < limit; ++i)
            s += smoothOnset[i] * smoothOnset[i + static_cast<size_t>(lag)];
        acf[static_cast<size_t>(lag)] = s / static_cast<double>(std::max<size_t>(1, limit));
    }

    if (acf[0] <= 1.0e-12)
        return 0.0;
    const double acfZero = acf[0];
    for (double& v : acf)
        v /= acfZero;

    auto sampleAcf = [&acf](double lagFrames) -> double
    {
        if (lagFrames < 1.0 || lagFrames >= static_cast<double>(acf.size() - 1))
            return 0.0;
        return sampleLinear(acf, lagFrames);
    };

    // Coarse harmonic/contrast ACF sweep (60..200 BPM in 0.2 BPM steps)
    struct Cand { double bpm; double score; };
    std::vector<Cand> coarse;
    coarse.reserve(705);

    const double minHalfLag = 0.24 / hopSec;
    for (double bpm = kMinBpm; bpm <= kMaxBpm + 1.0e-6; bpm += 0.2)
    {
        const double periodSec = 60.0 / bpm;
        const double lag = periodSec / hopSec;
        const double r1 = sampleAcf(lag);
        const double r2 = sampleAcf(2.0 * lag);
        const double r3 = sampleAcf(3.0 * lag);
        const double r4 = sampleAcf(4.0 * lag);
        const double rHalf = (0.5 * lag >= minHalfLag) ? sampleAcf(0.5 * lag) : 0.0;
        const double rMid1 = sampleAcf(1.5 * lag);

        const double score = 1.15 * r1 + 0.65 * r2 + 0.40 * r3 + 0.25 * r4
                           - 0.85 * rHalf - 0.45 * rMid1;
        coarse.push_back({ bpm, score });
    }

    if (coarse.empty())
        return 0.0;

    // Collect top local maxima (plus octave companions if in range) to refine in time domain
    std::vector<Cand> peaks;
    for (size_t i = 0; i < coarse.size(); ++i)
    {
        const double left = (i > 0) ? coarse[i - 1].score : -1.0e9;
        const double right = (i + 1 < coarse.size()) ? coarse[i + 1].score : -1.0e9;
        if (coarse[i].score >= left && coarse[i].score > right && coarse[i].score > 0.05)
            peaks.push_back(coarse[i]);
    }
    std::sort(peaks.begin(), peaks.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });

    if (peaks.empty())
        return 0.0;

    std::vector<double> seedBpms;
    for (size_t i = 0; i < std::min<size_t>(4, peaks.size()); ++i)
        seedBpms.push_back(peaks[i].bpm);

    // Also include 0.5x / 2x of the top seed if within [60, 200] so time-domain contrast decides cleanly
    const double topSeed = seedBpms.front();
    if (topSeed * 0.5 >= kMinBpm)
        seedBpms.push_back(topSeed * 0.5);
    if (topSeed * 2.0 <= kMaxBpm)
        seedBpms.push_back(topSeed * 2.0);

    // 2. Time-domain 0.1 BPM comb refinement + contrast anti-octave check + parabolic interpolation
    double overallBestBpm = 0.0;
    double overallBestScore = -1.0e9;
    double overallBestSnr = 0.0;
    double overallBestZ = 0.0;

    for (double seed : seedBpms)
    {
        const double loBpm = std::max(kMinBpm, seed - 1.2);
        const double hiBpm = std::min(kMaxBpm, seed + 1.2);
        const int steps = std::max(3, static_cast<int>(std::lround((hiBpm - loBpm) / 0.1)) + 1);

        std::vector<double> bpms(static_cast<size_t>(steps), 0.0);
        std::vector<double> scores(static_cast<size_t>(steps), 0.0);
        std::vector<double> snrs(static_cast<size_t>(steps), 0.0);
        std::vector<double> zScores(static_cast<size_t>(steps), 0.0);

        int localBestIdx = 0;
        for (int s = 0; s < steps; ++s)
        {
            const double b = juce::jlimit(kMinBpm, kMaxBpm, loBpm + static_cast<double>(s) * 0.1);
            bpms[static_cast<size_t>(s)] = b;

            const auto onComb = evaluateCombAtBpm(onset, hopSec, b, 0.005);
            const double snr = (onComb.meanScore > 1.0e-9) ? (onComb.bestScore / onComb.meanScore) : 0.0;

            // Evaluate off-beat at the winning phase + 0.5 * period to avoid half-tempo lock
            const double beatPeriod = 60.0 / b;
            const double totalDur = static_cast<double>(onset.size() - 1) * hopSec;
            double offSum = 0.0;
            int offCount = 0;
            for (double t = onComb.bestPhaseSec + 0.5 * beatPeriod; t <= totalDur; t += beatPeriod)
            {
                const double idx = t / hopSec;
                offSum += 0.25 * sampleLinear(onset, idx - 1.0)
                        + 0.50 * sampleLinear(onset, idx)
                        + 0.25 * sampleLinear(onset, idx + 1.0);
                ++offCount;
            }
            const double offMean = (offCount > 0) ? (offSum / static_cast<double>(offCount)) : 0.0;
            const double contrast = onComb.bestScore - 0.65 * offMean;

            scores[static_cast<size_t>(s)] = contrast;
            snrs[static_cast<size_t>(s)] = snr;
            zScores[static_cast<size_t>(s)] = onComb.zScore;
            if (contrast > scores[static_cast<size_t>(localBestIdx)])
                localBestIdx = s;
        }

        double refinedBpm = bpms[static_cast<size_t>(localBestIdx)];
        double refinedScore = scores[static_cast<size_t>(localBestIdx)];
        const double refinedSnr = snrs[static_cast<size_t>(localBestIdx)];
        const double refinedZ = zScores[static_cast<size_t>(localBestIdx)];

        // Parabolic interpolation over 0.1 BPM grid
        if (localBestIdx > 0 && localBestIdx + 1 < steps)
        {
            const double y0 = scores[static_cast<size_t>(localBestIdx - 1)];
            const double y1 = scores[static_cast<size_t>(localBestIdx)];
            const double y2 = scores[static_cast<size_t>(localBestIdx + 1)];
            const double denom = y0 - 2.0 * y1 + y2;
            if (std::abs(denom) > 1.0e-12)
            {
                const double delta = std::clamp(0.5 * (y0 - y2) / denom, -0.5, 0.5);
                refinedBpm = juce::jlimit(kMinBpm, kMaxBpm, refinedBpm + delta * 0.1);
                refinedScore = y1 - 0.25 * (y0 - y2) * delta;
            }
        }

        // Cross-check ACF at refined lag and 2*lag to ensure real rhythmic periodicity
        const double refinedLag = (60.0 / refinedBpm) / hopSec;
        const double r1 = sampleAcf(refinedLag);
        const double r2 = sampleAcf(2.0 * refinedLag);
        const double acfSupport = std::max(r1, 0.8 * r2);

        const double combinedScore = refinedScore * (0.5 + acfSupport);
        if (combinedScore > overallBestScore && r1 >= 0.18 && (r1 + r2) * 0.5 >= 0.15)
        {
            overallBestScore = combinedScore;
            overallBestBpm = refinedBpm;
            overallBestSnr = refinedSnr;
            overallBestZ = refinedZ;
        }
    }

    outCombSnr = overallBestSnr;
#if defined(DNP_BPM_DEBUG)
    const double dbgLag = (overallBestBpm > 0.0) ? ((60.0 / overallBestBpm) / hopSec) : 0.0;
    std::fprintf(stderr, "  [tempo-dbg] cand=%.2f snr=%.2f z=%.2f r1=%.3f r2=%.3f peaks=%d\n",
                 overallBestBpm, overallBestSnr, overallBestZ,
                 dbgLag > 0.0 ? sampleAcf(dbgLag) : 0.0,
                 dbgLag > 0.0 ? sampleAcf(2.0 * dbgLag) : 0.0,
                 peakCount);
#endif
    // Periodicity gate: white noise / non-pulsed material fails SNR, Z-score or ACF support
    if (overallBestBpm <= 0.0 || overallBestSnr < 2.35 || overallBestZ < 3.2)
        return 0.0;

    return overallBestBpm;
}

double wrapOffset(double offsetSec, double beatPeriod) noexcept
{
    if (beatPeriod <= 0.0)
        return 0.0;
    double wrapped = std::fmod(offsetSec, beatPeriod);
    if (wrapped < 0.0)
        wrapped += beatPeriod;
    return wrapped;
}

double alignFirstBeatOffset(const BandOnsetData& band,
                            double sampleRate,
                            double bpm,
                            double windowStartSec)
{
    const double beatPeriod = 60.0 / bpm;
    if (band.onsetClean.size() < 16 || band.bandSignal.empty() || beatPeriod <= 0.0)
        return 0.0;

    // 1. Fine 2 ms phase sweep maximizing onset flux sum across all beats
    const auto comb = evaluateCombAtBpm(band.onsetClean, band.hopSec, bpm, 0.002);
    const double totalDur = static_cast<double>(band.onsetClean.size() - 1) * band.hopSec;

    // 2. Refine winning peak toward the physical rising edge of the kick in the
    //    zero-phase 40-150 Hz waveform (eliminates RMS window center lag).
    constexpr double kSearchRadiusSec = 0.025;
    constexpr double kFineStepSec = 0.001; // 1 ms grid
    const int profileLen = static_cast<int>(std::lround((2.0 * kSearchRadiusSec) / kFineStepSec)) + 1;
    std::vector<double> foldedAmp(static_cast<size_t>(profileLen), 0.0);
    std::vector<double> foldedFlux(static_cast<size_t>(profileLen), 0.0);

    const int halfMicroWin = std::max(2, static_cast<int>(std::lround(0.002 * sampleRate))); // +-2 ms micro-RMS
    const int sigLen = static_cast<int>(band.bandSignal.size());

    int beatCount = 0;
    for (double tBeat = comb.bestPhaseSec; tBeat <= totalDur; tBeat += beatPeriod)
    {
        ++beatCount;
        for (int idx = 0; idx < profileLen; ++idx)
        {
            const double dt = -kSearchRadiusSec + static_cast<double>(idx) * kFineStepSec;
            const double tSample = tBeat + dt;
            if (tSample < 0.0 || tSample > totalDur)
                continue;

            const int centerSample = static_cast<int>(std::lround(tSample * sampleRate));
            const int lo = std::max(0, centerSample - halfMicroWin);
            const int hi = std::min(sigLen - 1, centerSample + halfMicroWin);
            double sumSq = 0.0;
            for (int s = lo; s <= hi; ++s)
                sumSq += band.bandSignal[static_cast<size_t>(s)] * band.bandSignal[static_cast<size_t>(s)];
            const double microRms = std::sqrt(sumSq / static_cast<double>(std::max(1, hi - lo + 1)));

            foldedAmp[static_cast<size_t>(idx)] += microRms;
            foldedFlux[static_cast<size_t>(idx)] += sampleLinear(band.onsetRaw, tSample / band.hopSec);
        }
    }

    if (beatCount <= 0)
        return wrapOffset(comb.bestPhaseSec + windowStartSec, beatPeriod);

    for (int idx = 0; idx < profileLen; ++idx)
    {
        foldedAmp[static_cast<size_t>(idx)] /= static_cast<double>(beatCount);
        foldedFlux[static_cast<size_t>(idx)] /= static_cast<double>(beatCount);
    }

    // Locate the peak kick energy inside [-10 ms .. +25 ms] around comb.bestPhaseSec
    const int centerIdx = profileLen / 2;
    const int searchLo = std::max(0, centerIdx - 10);
    int peakIdx = centerIdx;
    for (int idx = searchLo; idx < profileLen; ++idx)
    {
        if (foldedAmp[static_cast<size_t>(idx)] > foldedAmp[static_cast<size_t>(peakIdx)])
            peakIdx = idx;
    }

    // Pre-hit floor measured before the kick attack [-25 ms .. -10 ms]
    double preFloor = foldedAmp[0];
    const int floorHi = std::max(1, centerIdx - 10);
    for (int idx = 1; idx <= floorHi; ++idx)
        preFloor = std::min(preFloor, foldedAmp[static_cast<size_t>(idx)]);

    const double peakVal = foldedAmp[static_cast<size_t>(peakIdx)];
    const double rise = peakVal - preFloor;
    double refinedLocalSec = comb.bestPhaseSec;

    if (rise > 1.0e-6)
    {
        // Walk backward from peakIdx to find where the zero-phase kick envelope
        // crosses 25% of its jump above the pre-hit floor (physical attack onset).
        const double onsetThreshold = preFloor + 0.25 * rise;
        int onsetIdx = peakIdx;
        while (onsetIdx > 0 && foldedAmp[static_cast<size_t>(onsetIdx - 1)] >= onsetThreshold)
            --onsetIdx;

        // Sub-millisecond linear interpolation on the rising edge
        double exactIdx = static_cast<double>(onsetIdx);
        if (onsetIdx > 0)
        {
            const double y0 = foldedAmp[static_cast<size_t>(onsetIdx - 1)];
            const double y1 = foldedAmp[static_cast<size_t>(onsetIdx)];
            if (y1 > y0)
                exactIdx = static_cast<double>(onsetIdx - 1) + std::clamp((onsetThreshold - y0) / (y1 - y0), 0.0, 1.0);
        }

        const double dt = -kSearchRadiusSec + exactIdx * kFineStepSec;
        refinedLocalSec = comb.bestPhaseSec + dt;
    }
    else
    {
        // Fallback: walk back to rising edge of foldedFlux
        int fluxPeakIdx = centerIdx;
        for (int idx = 0; idx < profileLen; ++idx)
        {
            if (foldedFlux[static_cast<size_t>(idx)] > foldedFlux[static_cast<size_t>(fluxPeakIdx)])
                fluxPeakIdx = idx;
        }
        const double fluxThresh = 0.35 * foldedFlux[static_cast<size_t>(fluxPeakIdx)];
        int onsetIdx = fluxPeakIdx;
        while (onsetIdx > 0 && foldedFlux[static_cast<size_t>(onsetIdx - 1)] >= fluxThresh)
            --onsetIdx;
        const double dt = -kSearchRadiusSec + static_cast<double>(onsetIdx) * kFineStepSec;
        refinedLocalSec = comb.bestPhaseSec + dt;
    }

    return wrapOffset(refinedLocalSec + windowStartSec, beatPeriod);
}
} // namespace

BeatAnalysisResult BeatDetector::analyze(juce::AudioFormatReader* reader)
{
    BeatAnalysisResult defaultRes;
    if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0)
        return defaultRes;

    const double sampleRate = reader->sampleRate;
    const int64_t totalSamples = static_cast<int64_t>(reader->lengthInSamples);
    const double totalDuration = static_cast<double>(totalSamples) / sampleRate;
    if (totalDuration < 2.0)
        return defaultRes;

    // Representative window: up to 90 s. For longer tracks, evaluate the centered
    // 90 s window (avoids long drumless intros), and if needed cross-check early beats.
    constexpr double kMaxWindowSec = 90.0;
    int64_t windowStartSample = 0;
    int64_t windowNumSamples = totalSamples;
    if (totalDuration > kMaxWindowSec)
    {
        windowNumSamples = static_cast<int64_t>(std::llround(kMaxWindowSec * sampleRate));
        windowStartSample = std::max<int64_t>(0, (totalSamples - windowNumSamples) / 2);
    }
    const double windowStartSec = static_cast<double>(windowStartSample) / sampleRate;

    const std::vector<double> mono = readMonoSegment(reader, windowStartSample, windowNumSamples);
    BandOnsetData lowBand = extractBandOnset(mono, sampleRate, 40.0, 150.0);

    // Check whether primary 40-150 Hz band has valid percussive energy
    double activeSnr = 0.0;
    double bpm = 0.0;
    BandOnsetData* activeBand = &lowBand;
    BandOnsetData hybridBand;

    if (lowBand.peakRms >= 1.0e-5)
        bpm = estimateTempoFromOnset(lowBand.onsetClean, lowBand.hopSec, activeSnr);

    // Acoustic / sub-bass-poor fallback: blend 0.80 * O_low + 0.20 * O_perc (2-5 kHz)
    // only if low-end onset detection found negligible energy or failed to lock.
    if (bpm <= 0.0)
    {
        BandOnsetData percBand = extractBandOnset(mono, sampleRate, 2000.0, 5000.0);
        if (percBand.peakRms >= 1.0e-5)
        {
            const bool lowNearlySilent = (lowBand.peakRms < 1.0e-4);
            const double wLow = lowNearlySilent ? 0.0 : 0.80;
            const double wPerc = lowNearlySilent ? 1.0 : 0.20;

            const size_t len = std::min(lowBand.onsetClean.size(), percBand.onsetClean.size());
            if (len >= 16)
            {
                hybridBand.hopSec = percBand.hopSec;
                hybridBand.hopSamples = percBand.hopSamples;
                hybridBand.bandSignal = lowNearlySilent ? percBand.bandSignal : lowBand.bandSignal;
                hybridBand.onsetRaw.resize(len, 0.0);
                hybridBand.onsetClean.resize(len, 0.0);
                for (size_t i = 0; i < len; ++i)
                {
                    hybridBand.onsetRaw[i] = wLow * lowBand.onsetRaw[i] + wPerc * percBand.onsetRaw[i];
                    hybridBand.onsetClean[i] = wLow * lowBand.onsetClean[i] + wPerc * percBand.onsetClean[i];
                }
                double hybridSnr = 0.0;
                const double hybridBpm = estimateTempoFromOnset(hybridBand.onsetClean, hybridBand.hopSec, hybridSnr);
                if (hybridBpm > 0.0)
                {
                    bpm = hybridBpm;
                    activeSnr = hybridSnr;
                    activeBand = &hybridBand;
                }
            }
        }
    }

    if (bpm <= 0.0)
        return defaultRes;

    double offsetSec = alignFirstBeatOffset(*activeBand, sampleRate, bpm, windowStartSec);

    // For long tracks (>90 s) where BPM came from the centered window, anchor
    // firstBeatOffset directly on the first 45 s if drums are already active there
    // so tiny sub-0.05 BPM estimation tolerances don't project drift back to t = 0.
    if (windowStartSample > 0 && activeBand == &lowBand)
    {
        const int64_t earlySamples = std::min<int64_t>(totalSamples, static_cast<int64_t>(std::llround(45.0 * sampleRate)));
        if (earlySamples > static_cast<int64_t>(4.0 * sampleRate))
        {
            const std::vector<double> earlyMono = readMonoSegment(reader, 0, earlySamples);
            BandOnsetData earlyLow = extractBandOnset(earlyMono, sampleRate, 40.0, 150.0);
            if (earlyLow.peakRms >= lowBand.peakRms * 0.25 && !earlyLow.onsetClean.empty())
            {
                const auto earlyComb = evaluateCombAtBpm(earlyLow.onsetClean, earlyLow.hopSec, bpm, 0.002);
                const double earlySnr = (earlyComb.meanScore > 1.0e-9) ? (earlyComb.bestScore / earlyComb.meanScore) : 0.0;
                if (earlySnr >= 1.8)
                    offsetSec = alignFirstBeatOffset(earlyLow, sampleRate, bpm, 0.0);
            }
        }
    }

#if defined(DNP_BPM_DEBUG)
    std::fprintf(stderr, "  [dbg] bpm=%.2f  offset=%.4f s  snr=%.2f  lowPeak=%.5f\n",
                 bpm, offsetSec, activeSnr, lowBand.peakRms);
#endif

    BeatAnalysisResult result;
    result.bpm = bpm;
    result.beatInterval = 60.0 / bpm;
    result.offset = wrapOffset(offsetSec, result.beatInterval);
    return result;
}
