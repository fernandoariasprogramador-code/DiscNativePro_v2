#include "DjMixer.h"
#include "AutomixCrossfadeMath.h"
#include <cmath>

void ChannelStrip::prepare(double sampleRate, int blockSize)
{
    reset();

    // Persistent EQ coefficient objects: allocated ONCE here (prepare is not the
    // audio thread). From now on process() only overwrites their values in place.
    lowEqCoeffs  = new juce::dsp::IIR::Coefficients<float>();
    midEqCoeffs  = new juce::dsp::IIR::Coefficients<float>();
    highEqCoeffs = new juce::dsp::IIR::Coefficients<float>();

    // Neutral (unity gain) coefficients, assigned in place. This also reserves the
    // coefficient storage so later in-place updates never grow the array.
    *lowEqCoeffs  = juce::dsp::IIR::ArrayCoefficients<float>::makeLowShelf(sampleRate, 250.0f, 0.707f, 1.0f);
    *midEqCoeffs  = juce::dsp::IIR::ArrayCoefficients<float>::makePeakFilter(sampleRate, 1000.0f, 0.8f, 1.0f);
    *highEqCoeffs = juce::dsp::IIR::ArrayCoefficients<float>::makeHighShelf(sampleRate, 2500.0f, 0.707f, 1.0f);

    lastAppliedLowGain  = 1.0f;
    lastAppliedMidGain  = 1.0f;
    lastAppliedHighGain = 1.0f;

    const juce::dsp::ProcessSpec spec { sampleRate,
                                        static_cast<juce::uint32>(juce::jmax(1, blockSize)),
                                        static_cast<juce::uint32>(2) };

    for (int ch = 0; ch < 2; ++ch)
    {
        lowFilter[ch].coefficients  = lowEqCoeffs;
        midFilter[ch].coefficients  = midEqCoeffs;
        highFilter[ch].coefficients = highEqCoeffs;

        colorLowFilter[ch].prepare(spec);
        colorLowFilter[ch].setType(juce::dsp::StateVariableTPTFilterType::lowpass);
        colorLowFilter[ch].setResonance(0.707f);
        colorLowFilter[ch].setCutoffFrequency(juce::jmin(20000.0f, static_cast<float>(sampleRate) * 0.45f));

        colorHighFilter[ch].prepare(spec);
        colorHighFilter[ch].setType(juce::dsp::StateVariableTPTFilterType::highpass);
        colorHighFilter[ch].setResonance(0.707f);
        colorHighFilter[ch].setCutoffFrequency(juce::jmin(20.0f, static_cast<float>(sampleRate) * 0.45f));
    }

    // ~25 ms smoothing ramps, seeded with the current knob values (no jump on start).
    colorSmooth.reset(sampleRate, 0.025);
    eqLowSmooth.reset(sampleRate, 0.025);
    eqMidSmooth.reset(sampleRate, 0.025);
    eqHighSmooth.reset(sampleRate, 0.025);

    colorSmooth.setCurrentAndTargetValue(juce::jlimit(-1.0f, 1.0f, filterKnob.load()));
    eqLowSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, eqLow.load()));
    eqMidSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, eqMid.load()));
    eqHighSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, eqHigh.load()));

    // Rampas de 20 ms para trim y fader de canal (sin escalones por bloque).
    gainSmooth.reset(sampleRate, 0.02);
    volumeSmooth.reset(sampleRate, 0.02);
    gainSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 4.0f, gain.load()));
    volumeSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 1.0f, volumeFader.load()));
}

void ChannelStrip::reset()
{
    for (int ch = 0; ch < 2; ++ch)
    {
        lowFilter[ch].reset();
        midFilter[ch].reset();
        highFilter[ch].reset();
        colorLowFilter[ch].reset();
        colorHighFilter[ch].reset();
    }

    // Snap every smoother to its last target so a seek never replays a stale ramp.
    colorSmooth.setCurrentAndTargetValue(colorSmooth.getTargetValue());
    eqLowSmooth.setCurrentAndTargetValue(eqLowSmooth.getTargetValue());
    eqMidSmooth.setCurrentAndTargetValue(eqMidSmooth.getTargetValue());
    eqHighSmooth.setCurrentAndTargetValue(eqHighSmooth.getTargetValue());
    gainSmooth.setCurrentAndTargetValue(gainSmooth.getTargetValue());
    volumeSmooth.setCurrentAndTargetValue(volumeSmooth.getTargetValue());

    meterPeakLeft.store(0.0f);
    meterPeakRight.store(0.0f);
}

void ChannelStrip::process(juce::AudioBuffer<float>& buffer, int numSamples, double sampleRate)
{
    juce::AudioBuffer<float> dummy;
    process(buffer, dummy, numSamples, sampleRate);
}

void ChannelStrip::process(juce::AudioBuffer<float>& buffer, juce::AudioBuffer<float>& pflBuffer, int numSamples, double sampleRate)
{
    if (numSamples <= 0 || sampleRate <= 0.0)
        return;

    // The coefficient objects are created in prepare(); without them the strip is silent.
    if (lowEqCoeffs == nullptr || midEqCoeffs == nullptr || highEqCoeffs == nullptr)
        return;

    // Filtros IIR en pasajes silenciosos: sin esto aparecen denormales en x86.
    const juce::ScopedNoDenormals noDenormals;

    // 1. One smoothed value per block (~25 ms ramp): continuous across blocks, no zipper.
    eqLowSmooth.setTargetValue(juce::jlimit(0.0f, 1.0f, eqLow.load()));
    eqMidSmooth.setTargetValue(juce::jlimit(0.0f, 1.0f, eqMid.load()));
    eqHighSmooth.setTargetValue(juce::jlimit(0.0f, 1.0f, eqHigh.load()));
    colorSmooth.setTargetValue(juce::jlimit(-1.0f, 1.0f, filterKnob.load()));

    const float lowKnob  = eqLowSmooth.skip(numSamples);
    const float midKnob  = eqMidSmooth.skip(numSamples);
    const float highKnob = eqHighSmooth.skip(numSamples);
    const float colKnob  = colorSmooth.skip(numSamples);

    // Continuous taper: -80 dB kill at 0.0 -> 0 dB at 0.5 -> +6 dB at 1.0 (no jump).
    const auto gainForKnob = [](float knob) -> float
    {
        if (knob < 0.5f)
            return juce::Decibels::decibelsToGain(juce::jmap(knob, 0.0f, 0.5f, -80.0f, 0.0f));

        return juce::Decibels::decibelsToGain(juce::jmap(knob, 0.5f, 1.0f, 0.0f, 6.0f));
    };

    // 2. EQ coefficients assigned in place on the persistent objects (no allocation),
    //    only when the smoothed gain actually changed.
    const float lowGain  = gainForKnob(lowKnob);
    const float midGain  = gainForKnob(midKnob);
    const float highGain = gainForKnob(highKnob);

    if (std::abs(lowGain - lastAppliedLowGain) > 1e-4f)
    {
        *lowEqCoeffs = juce::dsp::IIR::ArrayCoefficients<float>::makeLowShelf(sampleRate, 250.0f, 0.707f, lowGain);
        lastAppliedLowGain = lowGain;
    }

    if (std::abs(midGain - lastAppliedMidGain) > 1e-4f)
    {
        *midEqCoeffs = juce::dsp::IIR::ArrayCoefficients<float>::makePeakFilter(sampleRate, 1000.0f, 0.8f, midGain);
        lastAppliedMidGain = midGain;
    }

    if (std::abs(highGain - lastAppliedHighGain) > 1e-4f)
    {
        *highEqCoeffs = juce::dsp::IIR::ArrayCoefficients<float>::makeHighShelf(sampleRate, 2500.0f, 0.707f, highGain);
        lastAppliedHighGain = highGain;
    }

    // 3. Color filter: dual SVF (LPF/HPF) with smoothstep crossfade at centre
    //    to avoid cutoff jumps when crossing zero.
    const float lpCutoffTarget = colKnob <= 0.0f
        ? 20000.0f * std::pow(0.006f, -colKnob)
        : 20000.0f;
    const float hpCutoffTarget = colKnob >= 0.0f
        ? 20.0f * std::pow(400.0f, colKnob)
        : 20.0f;

    const float lpCutoff = juce::jlimit(120.0f, 20000.0f, juce::jmin(lpCutoffTarget, static_cast<float>(sampleRate) * 0.45f));
    const float hpCutoff = juce::jlimit(20.0f, 8000.0f, juce::jmin(hpCutoffTarget, static_cast<float>(sampleRate) * 0.45f));

    for (int ch = 0; ch < 2; ++ch)
    {
        colorLowFilter[ch].setCutoffFrequency(lpCutoff);
        colorHighFilter[ch].setCutoffFrequency(hpCutoff);
    }

    // smoothstep in |knob| < 0.06
    float w = 0.0f;
    if (colKnob >= 0.0f)
    {
        const float t = juce::jlimit(0.0f, 1.0f, colKnob / 0.06f);
        w = t * t * (3.0f - 2.0f * t); // smoothstep
    }
    else
    {
        w = 0.0f;
    }
    const float wLow = 1.0f - w;

    int numChannels = juce::jmin(2, buffer.getNumChannels());
    for (int ch = 0; ch < numChannels; ++ch)
    {
        lowFilter[ch].coefficients  = lowEqCoeffs;
        midFilter[ch].coefficients  = midEqCoeffs;
        highFilter[ch].coefficients = highEqCoeffs;

        auto* channelData = buffer.getWritePointer(ch);

        for (int i = 0; i < numSamples; ++i)
        {
            float s = channelData[i];
            s = lowFilter[ch].processSample(s);
            s = midFilter[ch].processSample(s);
            s = highFilter[ch].processSample(s);
            float yLow = colorLowFilter[ch].processSample(ch, s);
            float yHigh = colorHighFilter[ch].processSample(ch, s);
            s = wLow * yLow + w * yHigh;
            channelData[i] = s;
        }

        colorLowFilter[ch].snapToZero();
        colorHighFilter[ch].snapToZero();
    }

    // 4. Apply Trim / Gain, then Channel Volume Fader (P68: CUE post-fader)
    // Ambos con rampa de 20 ms (PR #5): sin escalones por bloque. El fader se
    // aplica ANTES del tap PFL para que los faders tambien afecten lo que se
    // escucha por auriculares con CUE activo (P68). En el master el resultado
    // es identico (se aplica una sola vez, in-place).
    gainSmooth.setTargetValue(juce::jlimit(0.0f, 4.0f, gain.load()));
    {
        const float trimStart = gainSmooth.getCurrentValue();
        const float trimEnd   = gainSmooth.skip(numSamples);
        buffer.applyGainRamp(0, numSamples, trimStart, trimEnd);
    }
    volumeSmooth.setTargetValue(juce::jlimit(0.0f, 1.0f, volumeFader.load()));
    {
        const float fadeStart = volumeSmooth.getCurrentValue();
        const float fadeEnd   = volumeSmooth.skip(numSamples);
        buffer.applyGainRamp(0, numSamples, fadeStart, fadeEnd);
    }

    // 5. Update VU Meters (now post-fader, so the UI reflects fader moves)
    float peakL = buffer.getMagnitude(0, 0, numSamples);
    float peakR = numChannels > 1 ? buffer.getMagnitude(1, 0, numSamples) : peakL;

    float prevL = meterPeakLeft.load();
    float prevR = meterPeakRight.load();
    meterPeakLeft.store(peakL > prevL ? peakL : (prevL * 0.92f));
    meterPeakRight.store(peakR > prevR ? peakR : (prevR * 0.92f));

    // 6. If CUE is enabled, accumulate post-fader signal into cue output buffer
    if (cueActive.load() && pflBuffer.getNumChannels() > 0)
    {
        int numPflCh = juce::jmin(buffer.getNumChannels(), pflBuffer.getNumChannels());
        for (int ch = 0; ch < numPflCh; ++ch)
        {
            pflBuffer.addFrom(ch, 0, buffer, ch, 0, numSamples);
        }
    }
}

DjMixer::DjMixer()
{
    delayBufferL.assign(maxDelaySamples, 0.0f);
    delayBufferR.assign(maxDelaySamples, 0.0f);
    for (int d = 0; d < 2; ++d)
    {
        transDelayL[d].assign(maxDelaySamples, 0.0f);
        transDelayR[d].assign(maxDelaySamples, 0.0f);
    }
}

DjMixer::~DjMixer()
{
}

void DjMixer::prepare(double sampleRate, int blockSize)
{
    currentSampleRate = sampleRate;
    prepared = true;
    ch1.prepare(sampleRate, blockSize);
    ch2.prepare(sampleRate, blockSize);
    fxChain1.prepare(sampleRate, blockSize);
    fxChain2.prepare(sampleRate, blockSize);

    delayBufferL.assign(maxDelaySamples, 0.0f);
    delayBufferR.assign(maxDelaySamples, 0.0f);
    delayWritePos = 0;

    reverb.setSampleRate(sampleRate);

    juce::dsp::ProcessSpec monoSpec;
    monoSpec.sampleRate = sampleRate;
    monoSpec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, blockSize));
    monoSpec.numChannels = 1;

    for (int d = 0; d < 2; ++d)
    {
        for (int ch = 0; ch < 2; ++ch)
        {
            transHpf[d][ch].prepare(monoSpec);
            transHpf[d][ch].setType(juce::dsp::StateVariableTPTFilterType::highpass);
            transHpf[d][ch].setCutoffFrequency(20.0f);
            transHpf[d][ch].setResonance(0.707f);
            transHpf[d][ch].reset();
        }
        transDepthSmooth[d].reset(sampleRate, 0.025);
        transDepthSmooth[d].setCurrentAndTargetValue(0.0f);
        transDelayL[d].assign(maxDelaySamples, 0.0f);
        transDelayR[d].assign(maxDelaySamples, 0.0f);
        transDelayWritePos[d] = 0;
        transBrakePhase[d] = 0.0;
        transGateEnv[d] = 1.0f;
        transReverb[d].setSampleRate(sampleRate);
        transReverb[d].reset();
    }

    // Master y auriculares con rampa de 20 ms; y las ganancias del crossfader
    // arrancan en la posicion actual (sin salto en el primer bloque).
    masterVolSmooth.reset(sampleRate, 0.02);
    masterVolSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 2.0f, masterVolume.load()));
    phonesVolSmooth.reset(sampleRate, 0.02);
    phonesVolSmooth.setCurrentAndTargetValue(juce::jlimit(0.0f, 2.0f, phonesVolume.load()));

    const float norm = (crossfader.load() + 1.0f) * 0.5f;
    lastGain1 = std::cos(norm * juce::MathConstants<float>::halfPi);
    lastGain2 = std::sin(norm * juce::MathConstants<float>::halfPi);
}

void DjMixer::reset()
{
    ch1.reset();
    ch2.reset();
    fxChain1.reset();
    fxChain2.reset();
    masterPeakLeft.store(0.0f);
    masterPeakRight.store(0.0f);
    cuePeakLeft.store(0.0f);
    cuePeakRight.store(0.0f);

    std::fill(delayBufferL.begin(), delayBufferL.end(), 0.0f);
    std::fill(delayBufferR.begin(), delayBufferR.end(), 0.0f);
    delayWritePos = 0;
    reverb.reset();

    for (int d = 0; d < 2; ++d)
    {
        for (int ch = 0; ch < 2; ++ch)
            transHpf[d][ch].reset();
        transDepthSmooth[d].setCurrentAndTargetValue(0.0f);
        std::fill(transDelayL[d].begin(), transDelayL[d].end(), 0.0f);
        std::fill(transDelayR[d].begin(), transDelayR[d].end(), 0.0f);
        transDelayWritePos[d] = 0;
        transBrakePhase[d] = 0.0;
        transGateEnv[d] = 1.0f;
        transReverb[d].reset();
    }

    // Tras reiniciar el dispositivo, el primer bloque no debe interpolar desde
    // las ganancias del anterior: se re-anclan a la posicion actual del fader.
    masterVolSmooth.setCurrentAndTargetValue(masterVolSmooth.getTargetValue());
    phonesVolSmooth.setCurrentAndTargetValue(phonesVolSmooth.getTargetValue());
    {
        const float norm = (crossfader.load() + 1.0f) * 0.5f;
        lastGain1 = std::cos(norm * juce::MathConstants<float>::halfPi);
        lastGain2 = std::sin(norm * juce::MathConstants<float>::halfPi);
    }
}

void DjMixer::process(juce::AudioBuffer<float>& deck1Buffer,
                      juce::AudioBuffer<float>& deck2Buffer,
                      juce::AudioBuffer<float>& masterOutBuffer,
                      int numSamples)
{
    juce::AudioBuffer<float> dummyCue;
    process(deck1Buffer, deck2Buffer, masterOutBuffer, dummyCue, numSamples);
}

void DjMixer::process(juce::AudioBuffer<float>& deck1Buffer,
                      juce::AudioBuffer<float>& deck2Buffer,
                      juce::AudioBuffer<float>& masterOutBuffer,
                      juce::AudioBuffer<float>& cueOutBuffer,
                      int numSamples)
{
    if (! prepared || currentSampleRate <= 0.0)
    {
        // Antes de prepare() no hay coeficientes de filtro: silencio en vez de crash.
        masterOutBuffer.clear();
        if (cueOutBuffer.getNumChannels() > 0)
            cueOutBuffer.clear (0, numSamples);
        return;
    }

    if (cueOutBuffer.getNumChannels() > 0)
        cueOutBuffer.clear(0, numSamples);

    // Process individual channel strips (accumulates into cueOutBuffer if PFL CUE is active)
    ch1.process(deck1Buffer, cueOutBuffer, numSamples, currentSampleRate);
    ch2.process(deck2Buffer, cueOutBuffer, numSamples, currentSampleRate);

    // Process Deck multi-FX chains before crossfader (P21: publica la fase de beat en los slots)
    const double phase1 = deck1BeatPhase.load();
    const double phase2 = deck2BeatPhase.load();
    // F9: el filtro del canal alimenta el macro de los slots como fuente -1..+1.
    const float macro1 = ch1.filterKnob.load();
    const float macro2 = ch2.filterKnob.load();
    for (int i = 0; i < DeckFxChain::numSlots; ++i)
    {
        fxChain1.getSlot(i).beatPhase.store(phase1);
        fxChain2.getSlot(i).beatPhase.store(phase2);
        fxChain1.getSlot(i).macroFilter.store(macro1);
        fxChain2.getSlot(i).macroFilter.store(macro2);
    }
    fxChain1.process(deck1Buffer, numSamples, deck1Bpm.load());
    fxChain2.process(deck2Buffer, numSamples, deck2Bpm.load());

    // Pioneer DDJ-200 Transition FX: aplica barrido/echo/wash al deck saliente según crossfader.
    const float xf = crossfader.load(); // -1.0 to 1.0
    const bool tFxOn = transitionFxEnabled.load();
    const float tDepth0 = (tFxOn && xf > 0.02f) ? juce::jlimit(0.0f, 1.0f, (xf - 0.02f) / 0.85f) : 0.0f;
    const float tDepth1 = (tFxOn && xf < -0.02f) ? juce::jlimit(0.0f, 1.0f, (-xf - 0.02f) / 0.85f) : 0.0f;
    processTransitionFxDeck(0, deck1Buffer, numSamples, tDepth0, deck1Bpm.load());
    processTransitionFxDeck(1, deck2Buffer, numSamples, tDepth1, deck2Bpm.load());

    // Crossfader calculation: durante transición Automix IA usa curva Club/Full-Center
    // con compensación de headroom en el centro; en modo manual conserva potencia constante intacta.
    float gain1Target = 1.0f;
    float gain2Target = 0.0f;
    if (automixOrganicActive.load(std::memory_order_acquire))
    {
        const int outIdx = automixOutgoingDeck.load(std::memory_order_acquire);
        const float u = (outIdx == 0)
                            ? juce::jlimit(0.0f, 1.0f, (xf + 1.0f) * 0.5f)
                            : juce::jlimit(0.0f, 1.0f, (1.0f - xf) * 0.5f);
        float gOut = 1.0f;
        float gIn  = 0.0f;
        AutomixCrossfadeMath::computeOrganicCrossfadeGains(u, getAutomixCrossfaderCurve(), gOut, gIn);
        gain1Target = (outIdx == 0) ? gOut : gIn;
        gain2Target = (outIdx == 0) ? gIn  : gOut;
    }
    else
    {
        const float norm = (xf + 1.0f) * 0.5f; // 0.0 to 1.0
        gain1Target = std::cos(norm * juce::MathConstants<float>::halfPi);
        gain2Target = std::sin(norm * juce::MathConstants<float>::halfPi);
    }
    const float gain1Start = lastGain1;
    const float gain2Start = lastGain2;

    masterOutBuffer.clear();

    int numChannels = juce::jmin(2, masterOutBuffer.getNumChannels());
    const float invN = (numSamples > 1) ? 1.0f / static_cast<float>(numSamples - 1) : 1.0f;
    for (int ch = 0; ch < numChannels; ++ch)
    {
        auto* masterData = masterOutBuffer.getWritePointer(ch);
        const auto* d1Data = deck1Buffer.getReadPointer(ch);
        const auto* d2Data = deck2Buffer.getReadPointer(ch);

        for (int i = 0; i < numSamples; ++i)
        {
            const float t = static_cast<float>(i) * invN;
            const float g1 = gain1Start + (gain1Target - gain1Start) * t;
            const float g2 = gain2Start + (gain2Target - gain2Start) * t;
            masterData[i] = (d1Data[i] * g1) + (d2Data[i] * g2);
        }
    }

    lastGain1 = gain1Target;
    lastGain2 = gain2Target;

    // Apply master volume (rampa de 20 ms)
    masterVolSmooth.setTargetValue(juce::jlimit(0.0f, 2.0f, masterVolume.load()));
    {
        const float mvStart = masterVolSmooth.getCurrentValue();
        const float mvEnd   = masterVolSmooth.skip(numSamples);
        masterOutBuffer.applyGainRamp(0, numSamples, mvStart, mvEnd);
    }

    // Master FX Processing: Delay
    if (fxEnabled.load() && fxMix.load() > 0.001f)
    {
        float mix = fxMix.load();
        float fb = fxFeedback.load();
        int delaySamples = juce::jlimit(1, maxDelaySamples - 1, (int)(fxDelayTime.load() * currentSampleRate));
        auto* l = masterOutBuffer.getWritePointer(0);
        auto* r = numChannels > 1 ? masterOutBuffer.getWritePointer(1) : l;

        for (int i = 0; i < numSamples; ++i)
        {
            float dryL = l[i];
            float dryR = r[i];
            int readPos = (delayWritePos - delaySamples + maxDelaySamples) % maxDelaySamples;
            float delayedL = delayBufferL[static_cast<size_t>(readPos)];
            float delayedR = delayBufferR[static_cast<size_t>(readPos)];

            delayBufferL[static_cast<size_t>(delayWritePos)] = dryL + delayedL * fb;
            delayBufferR[static_cast<size_t>(delayWritePos)] = dryR + delayedR * fb;
            delayWritePos = (delayWritePos + 1) % maxDelaySamples;

            l[i] = dryL * (1.0f - mix) + delayedL * mix;
            r[i] = dryR * (1.0f - mix) + delayedR * mix;
        }
    }

    // Master FX Processing: Reverb
    if (reverbEnabled.load() && reverbMix.load() > 0.001f)
    {
        float rMix = reverbMix.load();
        auto* l = masterOutBuffer.getWritePointer(0);
        auto* r = numChannels > 1 ? masterOutBuffer.getWritePointer(1) : l;

        juce::Reverb::Parameters p;
        p.roomSize = 0.65f;
        p.damping = 0.35f;
        p.wetLevel = rMix;
        p.dryLevel = 1.0f - (rMix * 0.4f);
        p.width = 1.0f;
        reverb.setParameters(p);
        reverb.processStereo(l, r, numSamples);
    }

    // Update master meters
    float peakL = masterOutBuffer.getMagnitude(0, 0, numSamples);
    float peakR = numChannels > 1 ? masterOutBuffer.getMagnitude(1, 0, numSamples) : peakL;

    float prevL = masterPeakLeft.load();
    float prevR = masterPeakRight.load();
    masterPeakLeft.store(peakL > prevL ? peakL : (prevL * 0.92f));
    masterPeakRight.store(peakR > prevR ? peakR : (prevR * 0.92f));

    // Process CUE Output (Headphones / Preescucha)
    if (cueOutBuffer.getNumChannels() > 0)
    {
        float mixVal = cueMix.load(); // 0.0 = Pure Cue, 1.0 = Pure Master
        if (mixVal > 0.001f)
        {
            int cueChannels = juce::jmin(cueOutBuffer.getNumChannels(), masterOutBuffer.getNumChannels());
            for (int ch = 0; ch < cueChannels; ++ch)
            {
                auto* cueData = cueOutBuffer.getWritePointer(ch);
                const auto* mData = masterOutBuffer.getReadPointer(ch);
                for (int i = 0; i < numSamples; ++i)
                {
                    cueData[i] = (cueData[i] * (1.0f - mixVal)) + (mData[i] * mixVal);
                }
            }
        }

        // Apply Headphone Volume (rampa de 20 ms)
        phonesVolSmooth.setTargetValue(juce::jlimit(0.0f, 2.0f, phonesVolume.load()));
        {
            const float pvStart = phonesVolSmooth.getCurrentValue();
            const float pvEnd   = phonesVolSmooth.skip(numSamples);
            cueOutBuffer.applyGainRamp(0, numSamples, pvStart, pvEnd);
        }

        // Update CUE meters
        float cPeakL = cueOutBuffer.getMagnitude(0, 0, numSamples);
        float cPeakR = cueOutBuffer.getNumChannels() > 1 ? cueOutBuffer.getMagnitude(1, 0, numSamples) : cPeakL;
        float prevCL = cuePeakLeft.load();
        float prevCR = cuePeakRight.load();
        cuePeakLeft.store(cPeakL > prevCL ? cPeakL : (prevCL * 0.92f));
        cuePeakRight.store(cPeakR > prevCR ? cPeakR : (prevCR * 0.92f));
    }
}

void DjMixer::processTransitionFxDeck(int deckIndex, juce::AudioBuffer<float>& buffer,
                                      int numSamples, float targetDepth, float bpm)
{
    if (deckIndex < 0 || deckIndex > 1 || numSamples <= 0 || currentSampleRate <= 0.0)
        return;

    auto& smooth = transDepthSmooth[deckIndex];
    smooth.setTargetValue(juce::jlimit(0.0f, 1.0f, targetDepth));

    if (targetDepth <= 0.0005f && smooth.getCurrentValue() <= 0.0005f)
    {
        smooth.setCurrentAndTargetValue(0.0f);
        // Mantener el buffer circular limpio suavemente sin clicks cuando está en bypass
        if (!transDelayL[deckIndex].empty())
        {
            int wp = transDelayWritePos[deckIndex];
            for (int i = 0; i < numSamples; ++i)
            {
                transDelayL[deckIndex][static_cast<size_t>(wp)] *= 0.995f;
                transDelayR[deckIndex][static_cast<size_t>(wp)] *= 0.995f;
                wp = (wp + 1) % maxDelaySamples;
            }
            transDelayWritePos[deckIndex] = wp;
        }
        return;
    }

    const int type = transitionFxType.load();
    const float safeBpm = (bpm > 40.0f && bpm < 250.0f) ? bpm : 120.0f;
    const double beatSec = 60.0 / static_cast<double>(safeBpm);

    const int numCh = juce::jmin(2, buffer.getNumChannels());
    auto* l = buffer.getWritePointer(0);
    auto* r = (numCh > 1) ? buffer.getWritePointer(1) : l;

    if (type == static_cast<int>(TransitionFxType::FilterEcho))
    {
        const int delaySamples = juce::jlimit(1, maxDelaySamples - 1,
                                              static_cast<int>(beatSec * 0.5 * currentSampleRate));
        int wp = transDelayWritePos[deckIndex];

        for (int i = 0; i < numSamples; ++i)
        {
            const float d = smooth.getNextValue();
            const float cutoff = 25.0f + std::pow(d, 1.4f) * 3200.0f;
            transHpf[deckIndex][0].setCutoffFrequency(cutoff);
            transHpf[deckIndex][0].setResonance(0.707f + d * 0.6f);
            transHpf[deckIndex][1].setCutoffFrequency(cutoff);
            transHpf[deckIndex][1].setResonance(0.707f + d * 0.6f);

            const float dryL = transHpf[deckIndex][0].processSample(0, l[i]);
            const float dryR = (numCh > 1) ? transHpf[deckIndex][1].processSample(0, r[i]) : dryL;

            const int rp = (wp - delaySamples + maxDelaySamples) % maxDelaySamples;
            const float delL = transDelayL[deckIndex][static_cast<size_t>(rp)];
            const float delR = transDelayR[deckIndex][static_cast<size_t>(rp)];
            const float fb = 0.35f + d * 0.35f;

            transDelayL[deckIndex][static_cast<size_t>(wp)] = dryL * d + delL * fb;
            transDelayR[deckIndex][static_cast<size_t>(wp)] = dryR * d + delR * fb;
            wp = (wp + 1) % maxDelaySamples;

            const float wet = d * 0.55f;
            l[i] = dryL + delL * wet;
            if (numCh > 1) r[i] = dryR + delR * wet;
        }
        transDelayWritePos[deckIndex] = wp;
        transHpf[deckIndex][0].snapToZero();
        transHpf[deckIndex][1].snapToZero();
    }
    else if (type == static_cast<int>(TransitionFxType::EchoWash))
    {
        const int delaySamples = juce::jlimit(1, maxDelaySamples - 1,
                                              static_cast<int>(beatSec * 0.75 * currentSampleRate));
        int wp = transDelayWritePos[deckIndex];
        float dAvg = 0.0f;

        for (int i = 0; i < numSamples; ++i)
        {
            const float d = smooth.getNextValue();
            dAvg = d;
            const float cutoff = 25.0f + d * 1200.0f;
            transHpf[deckIndex][0].setCutoffFrequency(cutoff);
            transHpf[deckIndex][1].setCutoffFrequency(cutoff);

            const float inL = transHpf[deckIndex][0].processSample(0, l[i]);
            const float inR = (numCh > 1) ? transHpf[deckIndex][1].processSample(0, r[i]) : inL;

            const int rp = (wp - delaySamples + maxDelaySamples) % maxDelaySamples;
            const float delL = transDelayL[deckIndex][static_cast<size_t>(rp)];
            const float delR = transDelayR[deckIndex][static_cast<size_t>(rp)];
            const float fb = 0.45f + d * 0.32f;

            transDelayL[deckIndex][static_cast<size_t>(wp)] = inL * d + delL * fb;
            transDelayR[deckIndex][static_cast<size_t>(wp)] = inR * d + delR * fb;
            wp = (wp + 1) % maxDelaySamples;

            const float wet = d * 0.65f;
            l[i] = inL + delL * wet;
            if (numCh > 1) r[i] = inR + delR * wet;
        }
        transDelayWritePos[deckIndex] = wp;
        transHpf[deckIndex][0].snapToZero();
        transHpf[deckIndex][1].snapToZero();

        juce::Reverb::Parameters rp;
        rp.roomSize = 0.78f;
        rp.damping = 0.35f;
        rp.wetLevel = dAvg * 0.55f;
        rp.dryLevel = 1.0f - dAvg * 0.25f;
        rp.width = 1.0f;
        transReverb[deckIndex].setParameters(rp);
        if (numCh > 1)
            transReverb[deckIndex].processStereo(l, r, numSamples);
        else
            transReverb[deckIndex].processMono(l, numSamples);
    }
    else if (type == static_cast<int>(TransitionFxType::HpfSweep))
    {
        for (int i = 0; i < numSamples; ++i)
        {
            const float d = smooth.getNextValue();
            const float cutoff = 25.0f + std::pow(d, 1.5f) * 5500.0f;
            const float res = 0.707f + d * 1.4f;
            transHpf[deckIndex][0].setCutoffFrequency(cutoff);
            transHpf[deckIndex][0].setResonance(res);
            transHpf[deckIndex][1].setCutoffFrequency(cutoff);
            transHpf[deckIndex][1].setResonance(res);

            l[i] = transHpf[deckIndex][0].processSample(0, l[i]);
            if (numCh > 1)
                r[i] = transHpf[deckIndex][1].processSample(0, r[i]);
        }
        transHpf[deckIndex][0].snapToZero();
        transHpf[deckIndex][1].snapToZero();
    }
    else // BrakeCut: gate rítmico + atenuación de agudos suave
    {
        const double cyclesPerSample = (safeBpm / 60.0) * 2.0 / currentSampleRate; // 1/2 beat chop
        for (int i = 0; i < numSamples; ++i)
        {
            const float d = smooth.getNextValue();
            transBrakePhase[deckIndex] += cyclesPerSample;
            if (transBrakePhase[deckIndex] >= 1.0)
                transBrakePhase[deckIndex] -= 1.0;

            const float duty = 0.5f - d * 0.25f;
            const float targetGate = (transBrakePhase[deckIndex] < duty || d < 0.12f) ? 1.0f : (1.0f - d * 0.88f);
            transGateEnv[deckIndex] += (targetGate - transGateEnv[deckIndex]) * 0.015f;

            const float gain = transGateEnv[deckIndex] * (1.0f - d * 0.25f);
            l[i] *= gain;
            if (numCh > 1)
                r[i] *= gain;
        }
    }
}
