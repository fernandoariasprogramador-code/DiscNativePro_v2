#include "AudioEngine.h"
#include "AutomixPhaseMath.h"
#include "../services/PerfMonitor.h"
#include "../services/StemSeparationService.h"
#include "ProjectAudioFormats.h"
#if JUCE_MAC
#include <CoreAudio/CoreAudio.h>
#endif
#include <cmath>

namespace
{
#if JUCE_MAC
// JUCE 8.0.6 crea un AudioIODeviceCombiner cuando los device IDs por defecto de
// entrada y salida difieren (caso típico: casco Bluetooth, entrada 16 kHz mono y
// salida 44.1 kHz estéreo). El combinador dimensiona sus temp buffers con el
// bufferSize de un dispositivo, pero el callback del otro entrega más samples y
// escribe más allá del buffer: corrompe el heap y la app aborta después en
// cualquier malloc. Sin canales de entrada JUCE no construye el combinador.
bool defaultInputAndOutputShareDevice()
{
    AudioDeviceID inputId = 0, outputId = 0;
    UInt32 size = sizeof(AudioDeviceID);
    const AudioObjectPropertyAddress inputAddress { kAudioHardwarePropertyDefaultInputDevice,
                                                    kAudioObjectPropertyScopeGlobal,
                                                    kAudioObjectPropertyElementMain };
    const AudioObjectPropertyAddress outputAddress { kAudioHardwarePropertyDefaultOutputDevice,
                                                     kAudioObjectPropertyScopeGlobal,
                                                     kAudioObjectPropertyElementMain };

    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &inputAddress, 0, nullptr, &size, &inputId) != noErr)
        return false;

    size = sizeof(AudioDeviceID);
    if (AudioObjectGetPropertyData(kAudioObjectSystemObject, &outputAddress, 0, nullptr, &size, &outputId) != noErr)
        return false;

    return inputId == outputId;
}
#endif
// P3-ter: umbrales del controlador de fase (delegados a AutomixPhaseMath)
constexpr double phaseDeadbandSec     = AutomixPhaseMath::kManualDeadbandSec;
constexpr double phaseReanchorSec     = AutomixPhaseMath::kManualReanchorSec;
constexpr double phaseMaxNudge        = AutomixPhaseMath::kManualMaxNudge;
constexpr double phaseDriftRearmSec   = AutomixPhaseMath::kManualDriftRearmSec;
constexpr double phaseAbortNudgeTol   = 1e-5;
// Crossfader constante-potencia: a |x|>=0.9 el otro deck esta a ~-22 dB, o sea
// inaudible. Solo ahi se permite un seek de alineacion (ver processPhaseAlign).
constexpr float  phaseSilentXf        = 0.9f;

double deckBeatInterval(const DeckPlayer& deck)
{
    double bpm = deck.getBpm();
    if (bpm <= 0.0) bpm = 120.0;
    const double interval = 60.0 / bpm;
    return interval > 0.0 ? interval : 0.5;
}

double deckMasterPhaseSeconds(const DeckPlayer& masterDeck, double realBeatInterval)
{
    const double origBpm = masterDeck.getOriginalBpm();
    return AutomixPhaseMath::normalizedPhaseInRealInterval(
        masterDeck.getPosition(), masterDeck.getFirstBeatOffset(), origBpm, realBeatInterval);
}

double deckSlavePhaseSeconds(const DeckPlayer& slaveDeck, const DeckPlayer& masterDeck, double realBeatInterval,
                             double& outSlaveFileBeatBpm)
{
    const double mOrig = masterDeck.getOriginalBpm();
    const double sOrig = slaveDeck.getOriginalBpm();
    outSlaveFileBeatBpm = (sOrig > 0.0 && mOrig > 0.0)
                              ? AutomixPhaseMath::normalizeBeatGridBpmToRef(sOrig, mOrig)
                              : sOrig;
    return AutomixPhaseMath::normalizedPhaseInRealInterval(
        slaveDeck.getPosition(), slaveDeck.getFirstBeatOffset(), outSlaveFileBeatBpm, realBeatInterval);
}

double deckMasterBarPhaseSeconds(const DeckPlayer& masterDeck, double realBeatInterval)
{
    const double origBpm = masterDeck.getOriginalBpm();
    return AutomixPhaseMath::normalizedBarPhaseInRealInterval(
        masterDeck.getPosition(), masterDeck.getFirstBeatOffset(), origBpm, realBeatInterval);
}

double deckSlaveBarPhaseSeconds(const DeckPlayer& slaveDeck, const DeckPlayer& masterDeck, double realBeatInterval,
                                double& outSlaveFileBeatBpm)
{
    const double mOrig = masterDeck.getOriginalBpm();
    const double sOrig = slaveDeck.getOriginalBpm();
    outSlaveFileBeatBpm = (sOrig > 0.0 && mOrig > 0.0)
                              ? AutomixPhaseMath::normalizeBeatGridBpmToRef(sOrig, mOrig)
                              : sOrig;
    return AutomixPhaseMath::normalizedBarPhaseInRealInterval(
        slaveDeck.getPosition(), slaveDeck.getFirstBeatOffset(), outSlaveFileBeatBpm, realBeatInterval);
}

float phaseNudgeFor(double errorSec, double interval, bool automixMode)
{
    return AutomixPhaseMath::computePhaseNudge(errorSec, interval, automixMode);
}
} // namespace

namespace
{
    constexpr const char* tempoBlendProperty = "tempoBlend";
    constexpr const char* loadLockProperty = "loadLock";
    constexpr const char* autoplayOnLoadProperty = "autoplayOnLoad";
    constexpr const char* micEnabledProperty = "mic.enabled";
    constexpr const char* micDuckEnabledProperty = "mic.duckEnabled";
    constexpr const char* micGainProperty = "mic.gainDb";
    constexpr const char* micDuckDepthProperty = "mic.duckDepthDb";
    constexpr const char* masterCeilingProperty = "master.ceilingDb";
    constexpr const char* splitMonoProperty = "audio.splitMono";
    constexpr const char* mixWindowMinProperty = "automix.mixWindowMinPct";
    constexpr const char* mixWindowMaxProperty = "automix.mixWindowMaxPct";
    constexpr const char* automixTransBeatsProperty = "automix.transitionBeats";
    constexpr const char* automixCrossfaderCurveProperty = "automix.crossfaderCurve";
    constexpr const char* waveformFpsProperty = "ui.waveformFps";
    constexpr const char* mixerEqStemModeProperty = "mixer.eqStemMode";
    constexpr const char* mixerEqStemMode1Property = "mixer.eqStemMode1";
    constexpr const char* mixerEqStemMode2Property = "mixer.eqStemMode2";
    constexpr const char* mixerFilterVocalModeProperty = "mixer.filterVocalMode";
    constexpr const char* mixerFilterVocalMode1Property = "mixer.filterVocalMode1";
    constexpr const char* mixerFilterVocalMode2Property = "mixer.filterVocalMode2";

    // Merge sobre el settings.json existente: se respetan las demas claves
    // (p. ej. recordingDirectory) y solo se toca la propiedad propia.
    // defaultValue se devuelve cuando el fichero o la clave no existen
    // (tempoBlend/loadLock: false; autoplayOnLoad: true, activado de fabrica).
    bool readBoolSetting(const char* property, bool defaultValue = false)
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return defaultValue;

        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(property))
            return defaultValue;

        return json[property];
    }

    void writeBoolSetting(const char* property, bool value)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());

        if (auto* obj = json.getDynamicObject())
            obj->setProperty(property, value);

        file.replaceWithText(juce::JSON::toString(json));
    }

    float readFloatSetting(const char* property, float defaultValue)
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return defaultValue;

        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(property))
            return defaultValue;

        return (float) (double) json[property];
    }

    void writeFloatSetting(const char* property, float value)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());

        if (auto* obj = json.getDynamicObject())
            obj->setProperty(property, (double) value);

        file.replaceWithText(juce::JSON::toString(json));
    }

    int readIntSetting(const char* property, int defaultValue)
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return defaultValue;
        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(property))
            return defaultValue;
        return static_cast<int>(static_cast<double>(json[property]));
    }

    void writeIntSetting(const char* property, int value)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());
        if (auto* obj = json.getDynamicObject())
            obj->setProperty(property, value);
        file.replaceWithText(juce::JSON::toString(json));
    }

    juce::String readStringSetting(const char* property, const juce::String& defaultValue)
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return defaultValue;
        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(property))
            return defaultValue;
        return json[property].toString();
    }

    void writeStringSetting(const char* property, const juce::String& value)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());
        if (auto* obj = json.getDynamicObject())
            obj->setProperty(property, value);
        file.replaceWithText(juce::JSON::toString(json));
    }
}

AudioEngine::AudioEngine()
    : deck1(formatManager, diskReaderThread),
      deck2(formatManager, diskReaderThread),
      previewDeck(formatManager, diskReaderThread) // P45: preview para GridEditor
{
    // Register audio formats (WAV, AIFF, FLAC, OGG, and CoreAudio/MediaFoundation MP3/AAC/M4A)
    ProjectAudioFormats::registerAll(formatManager);

    // Tempo Blend: desactivado de fabrica (opt-in del DJ). Solo se activa si el
    // usuario lo dejo encendido en los ajustes.
    tempoBlendActive.store(readBoolSetting(tempoBlendProperty, false));

    // Load Lock: con la clave ausente queda desactivado (comportamiento historico).
    loadLockEnabled.store(readBoolSetting(loadLockProperty));

    // Autoplay al cargar: activado de fabrica (default ON) y persistido.
    autoplayOnLoadEnabled.store(readBoolSetting(autoplayOnLoadProperty, true));

    // Microfono: restaurar lo persistido (disabled de fabrica; duck -12 dB).
    micChannel.enabled.store(readBoolSetting(micEnabledProperty, false));
    micChannel.duckEnabled.store(readBoolSetting(micDuckEnabledProperty, true));
    micChannel.gainDb.store(readFloatSetting(micGainProperty, 0.0f));
    micChannel.duckDepthDb.store(juce::jlimit(-60.0f, 0.0f,
                                              readFloatSetting(micDuckDepthProperty, -12.0f)));

    // Limiter master: techo restaurado (default -0.3 dBFS).
    masterLimiter.ceilingDb.store(juce::jlimit(-12.0f, 0.0f,
                                               readFloatSetting(masterCeilingProperty, -0.3f)));

    // Salida Splitter Mono (L = Master, R = Cue) para Pioneer DDJ-200
    splitMonoOutput.store(readBoolSetting(splitMonoProperty, false));

    // Curva de crossfader Automix IA (por defecto Club / Full-Center)
    djMixer.setAutomixCrossfaderCurve(getAutomixCrossfaderCurveSetting());

    deck1.setLiveStemDeckIndex(0);
    deck2.setLiveStemDeckIndex(1);
    previewDeck.setLiveStemDeckIndex(-1);
    deck1.setRenderPerfMetric(PerfMetricId::Deck1Render);
    deck2.setRenderPerfMetric(PerfMetricId::Deck2Render);
    previewDeck.setRenderPerfMetric(PerfMetricId::Count); // no mezclar preview en stats de Deck 1/2
}

AudioEngine::~AudioEngine()
{
    shutdown();
}

juce::String AudioEngine::getAudioOutputDeviceName() const
{
    if (auto* dev = deviceManager.getCurrentAudioDevice())
        return dev->getName();
    return {};
}

juce::String AudioEngine::getSystemDefaultOutputDeviceName() const
{
    if (auto* type = deviceManager.getCurrentDeviceTypeObject())
    {
        const auto outNames = type->getDeviceNames(false);
        const int defIdx = type->getDefaultDeviceIndex(false);
        if (defIdx >= 0 && defIdx < outNames.size())
            return outNames[defIdx];
    }
    return {};
}

bool AudioEngine::openDefaultAudioDevice()
{
    // 2 entradas + 4 salidas (mic + Master Ch 1-2 / Phones Ch 3-4). Si el
    // dispositivo no tiene entradas (o no se pueden activar), caer a solo salida.
    int numInputs = 2;
   #if JUCE_MAC
    if (!defaultInputAndOutputShareDevice())
        numInputs = 0;
   #endif
    auto err = deviceManager.initialiseWithDefaultDevices(numInputs, 4);

    bool hasInputs = false;
    bool outputMismatchedSystemDefault = false;
    const juce::String sysDefaultOut = getSystemDefaultOutputDeviceName();
    if (err.isEmpty())
    {
        if (auto* dev = deviceManager.getCurrentAudioDevice())
        {
            hasInputs = dev->getActiveInputChannels().countNumberOfSetBits() > 0;
            if (numInputs > 0 && sysDefaultOut.isNotEmpty() && dev->getName() != sysDefaultOut)
                outputMismatchedSystemDefault = true;
        }
    }

    if (!err.isEmpty() || !hasInputs || outputMismatchedSystemDefault)
    {
        if (!err.isEmpty())
        {
            DBG("Audio device error (con entradas): " << err);
        }

        deviceManager.closeAudioDevice();
        err = deviceManager.initialiseWithDefaultDevices(0, 4);
        if (!err.isEmpty())
        {
            DBG("Audio device error: " << err);
            micAvailable.store(false);
            return false;
        }
    }

    // Ensure all available physical output channels (up to 4) are activated.
    // treatAsChosenDevice=false mantiene el seguimiento automático del dispositivo
    // predeterminado del sistema cuando el usuario no eligió uno manual en Ajustes.
    auto setup = deviceManager.getAudioDeviceSetup();
    if (auto* currentDev = deviceManager.getCurrentAudioDevice())
    {
        auto outNames = currentDev->getOutputChannelNames();
        int numAvail = outNames.size();
        currentNumOutputChannels.store(numAvail);
        setup.outputChannels.setRange(0, juce::jmin(4, numAvail), true);
        deviceManager.setAudioDeviceSetup(setup, false);

        // Re-verificar tras el cambio de setup (la reconfiguracion puede cerrar entradas).
        hasInputs = currentDev->getActiveInputChannels().countNumberOfSetBits() > 0;
    }
    lastKnownDefaultOutputDevice = getSystemDefaultOutputDeviceName();
    micAvailable.store(hasInputs);
    return true;
}

bool AudioEngine::initialise()
{
    isShuttingDown.store(false);

    // Start background disk streaming thread (priority normal for smooth file prefetching)
    diskReaderThread.startThread(juce::Thread::Priority::normal);

    if (!openDefaultAudioDevice())
        return false;

    deviceManager.addAudioCallback(this);
    deviceManager.addChangeListener(this);
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        stemDiagLogger.startTimer(500);
    return true;
}

void AudioEngine::shutdown()
{
    isShuttingDown.store(true);
    stemDiagLogger.stopTimer();
    cancelPendingUpdate();
    broadcastService.stopBroadcast();
    audioRecorder.stopRecording();
    deviceManager.removeChangeListener(this);
    deviceManager.removeAudioCallback(this);
    deviceManager.closeAudioDevice();
    diskReaderThread.stopThread(2000);
}

void AudioEngine::applyControlEqKnob(int deckIdx, int bandIdx, float normVal) noexcept
{
    if (deckIdx < 0 || deckIdx > 1 || bandIdx < 0 || bandIdx > 2)
        return;

    auto& deck = getDeck(deckIdx);
    auto& strip = djMixer.getChannel(deckIdx);
    const float clamped = juce::jlimit(0.0f, 1.0f, normVal);

    if (deck.isEqStemUiActive())
    {
        if (bandIdx == 0)      strip.eqHigh.store(0.5f, std::memory_order_relaxed);
        else if (bandIdx == 1) strip.eqMid.store(0.5f, std::memory_order_relaxed);
        else                   strip.eqLow.store(0.5f, std::memory_order_relaxed);
        deck.setStemEqGain(bandIdx, disc::stems::stemEqKnobToGain(clamped));
        if (std::abs(clamped - 0.5f) > 0.02f)
            deck.ensureStemEqControlActive("midi_stem_eq");
    }
    else
    {
        if (bandIdx == 0)      strip.eqHigh.store(clamped, std::memory_order_relaxed);
        else if (bandIdx == 1) strip.eqMid.store(clamped, std::memory_order_relaxed);
        else                   strip.eqLow.store(clamped, std::memory_order_relaxed);
    }
}

void AudioEngine::applyControlFilterKnob(int deckIdx, float bipolarVal) noexcept
{
    if (deckIdx < 0 || deckIdx > 1)
        return;

    auto& deck = getDeck(deckIdx);
    auto& strip = djMixer.getChannel(deckIdx);
    const float clamped = juce::jlimit(-1.0f, 1.0f, bipolarVal);

    if (deck.isFilterVocalUiActive())
    {
        strip.filterKnob.store(0.0f, std::memory_order_relaxed);
        deck.applyVocalKnobControl(clamped);
    }
    else
    {
        strip.filterKnob.store(clamped, std::memory_order_relaxed);
    }
}

juce::File AudioEngine::getSettingsFile()
{
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
    auto appData = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("DiscNativePro_HeadlessTest");
    if (!appData.exists())
        appData.createDirectory();
    return appData.getChildFile("settings.json");
#else
    auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                       .getChildFile("DiscNativePro");
    if (!appData.exists())
        appData.createDirectory();
    return appData.getChildFile("settings.json");
#endif
}

void AudioEngine::appendStemDiagLogSnapshot()
{
    if (isShuttingDown.load())
        return;

    juce::String lines;
    const auto ts = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H:%M:%S");
    for (int d = 0; d < 2; ++d)
    {
        const auto s = getDeck(d).getStemDiagSnapshot();
        if (!s.loaded)
            continue;
        if (!s.playing && !s.eqStemMode && !s.filterVocalMode && !s.stemBufferAllocated)
            continue;

        lines << "[" << ts << "] D" << (d + 1)
              << " eqStemMode=" << (s.eqStemMode ? "1" : "0")
              << " filterVocalMode=" << (s.filterVocalMode ? "1" : "0")
              << " knobs=(hihat=" << juce::String(s.hihatGain, 2)
              << ",melo=" << juce::String(s.meloGain, 2)
              << ",kick=" << juce::String(s.kickGain, 2)
              << ",voc=" << juce::String(s.vocalsBalance, 2)
              << ",amVoc=" << juce::String(s.automixVocGain, 3) << ")"
              << " stemBufferAllocated=" << (s.stemBufferAllocated ? "1" : "0")
              << " splits=" << s.splitsDone << "/" << s.splitsTotal
              << " playbackSample=" << s.playbackSample
              << " stemSample44=" << juce::String(s.stemSample44, 1)
              << " splitIdx=" << s.splitIdx
              << " splitIsDone=" << (s.splitIsDone ? "1" : "0")
              << " stemsMixValue=" << juce::String(s.stemsMixValue, 3)
              << " bypassReason=" << DeckPlayer::stemBypassReasonName(s.bypassReason)
              << " rmsOriginal=" << juce::String(s.rmsOriginal, 5)
              << " rmsDeckOut=" << juce::String(s.rmsDeckOut, 5)
              << "\n";
    }

    if (lines.isEmpty())
        return;

    const auto logFile = getSettingsFile().getParentDirectory().getChildFile("stems_diag.log");
    if (logFile.existsAsFile() && logFile.getSize() > 512 * 1024)
    {
        const auto existing = logFile.loadFileAsString();
        const int keepLen = juce::jmin(128 * 1024, existing.length());
        logFile.replaceWithText(existing.substring(existing.length() - keepLen) + lines);
    }
    else
        logFile.appendText(lines);
}

juce::File AudioEngine::getDefaultRecordingDirectory() const
{
    return juce::File::getSpecialLocation(juce::File::userMusicDirectory).getChildFile("DiscPro_Recordings");
}

juce::File AudioEngine::getRecordingDirectory() const
{
    if (customRecordDir.isDirectory())
        return customRecordDir;

    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("recordingDirectory"))
        {
            auto path = json["recordingDirectory"].toString().trim();
            if (path.isNotEmpty())
            {
                juce::File dir(path);
                if (dir.isDirectory() || dir.exists())
                {
                    customRecordDir = dir;
                    return customRecordDir;
                }
            }
        }
    }
    return getDefaultRecordingDirectory();
}

void AudioEngine::setRecordingDirectory(const juce::File& dir)
{
    customRecordDir = dir;
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        if (dir == getDefaultRecordingDirectory() || !dir.exists())
            obj->removeProperty("recordingDirectory");
        else
            obj->setProperty("recordingDirectory", dir.getFullPathName());
    }
    file.replaceWithText(juce::JSON::toString(json));
}

bool AudioEngine::toggleRecording(juce::String& outFilePath)
{
    if (audioRecorder.isRecording())
    {
        outFilePath = audioRecorder.getCurrentFile().getFullPathName();
        audioRecorder.stopRecording();
        return false; // Stopped
    }

    auto recDir = getRecordingDirectory();
    if (!recDir.exists())
        recDir.createDirectory();

    auto timestamp = juce::Time::getCurrentTime().formatted("%Y-%m-%d_%H%M%S");
    auto recFile = recDir.getChildFile("DiscPro_Mix_" + timestamp + ".wav");

    bool success = audioRecorder.startRecording(recFile, currentSampleRate, 2);
    if (success)
    {
        outFilePath = recFile.getFullPathName();
        return true; // Started
    }

    return false;
}

void AudioEngine::audioDeviceAboutToStart(juce::AudioIODevice* device)
{
    if (device == nullptr)
        return;

    currentSampleRate = device->getCurrentSampleRate();
    currentBlockSize = device->getCurrentBufferSizeSamples();
    currentNumOutputChannels.store(device->getActiveOutputChannels().countNumberOfSetBits());
    micAvailable.store(device->getActiveInputChannels().countNumberOfSetBits() > 0);
    micChannel.prepare(currentSampleRate, currentBlockSize);
    masterLimiter.prepare(currentSampleRate, currentBlockSize);

    // Preallocate buffers for zero runtime heap allocation (real-time safe)
    deck1Buffer.setSize(2, currentBlockSize, false, true, true);
    deck2Buffer.setSize(2, currentBlockSize, false, true, true);
    masterBuffer.setSize(2, currentBlockSize, false, true, true);
    cueBuffer.setSize(2, currentBlockSize, false, true, true);
    previewBuffer.setSize(2, currentBlockSize, false, true, true); // P45

    deck1.prepareToPlay(currentBlockSize, currentSampleRate);
    deck2.prepareToPlay(currentBlockSize, currentSampleRate);
    previewDeck.prepareToPlay(currentBlockSize, currentSampleRate); // P45
    djMixer.prepare(currentSampleRate, currentBlockSize);
}

void AudioEngine::audioDeviceStopped()
{
    audioRecorder.stopRecording();
    deck1.releaseResources();
    deck2.releaseResources();
    previewDeck.releaseResources(); // P45
    djMixer.reset();

    // Si el dispositivo se detuvo inesperadamente (ej. WebKit o CoreAudio),
    // programar recuperacion asincrona en el hilo de mensajes
    if (!isShuttingDown.load())
    {
        triggerAsyncUpdate();
    }
}

void AudioEngine::changeListenerCallback(juce::ChangeBroadcaster* source)
{
    if (source == &deviceManager && !isShuttingDown.load())
    {
        ensureAudioDeviceRunning();
    }
}

void AudioEngine::handleAsyncUpdate()
{
    if (!isShuttingDown.load())
    {
        ensureAudioDeviceRunning();
    }
}

bool AudioEngine::ensureAudioDeviceRunning()
{
    if (isShuttingDown.load())
        return false;

    auto* dev = deviceManager.getCurrentAudioDevice();
    if (dev != nullptr && dev->isPlaying())
    {
        // Si Windows/macOS cambió el dispositivo de salida predeterminado y el usuario
        // no fijó un dispositivo explícito en Ajustes (createStateXml() == nullptr),
        // seguir automáticamente la nueva salida activa del sistema.
        const juce::String sysDefaultOut = getSystemDefaultOutputDeviceName();
        const bool defaultChanged = sysDefaultOut.isNotEmpty()
                                 && sysDefaultOut != lastKnownDefaultOutputDevice;
        if (defaultChanged)
        {
            lastKnownDefaultOutputDevice = sysDefaultOut;
            if (deviceManager.createStateXml() == nullptr && dev->getName() != sysDefaultOut)
            {
                bool expected = false;
                if (isRecoveringDevice.compare_exchange_strong(expected, true))
                {
                    auto setup = deviceManager.getAudioDeviceSetup();
                    setup.outputDeviceName = sysDefaultOut;
                    setup.useDefaultOutputChannels = false;
                    setup.outputChannels.clear();
                    setup.outputChannels.setRange(0, 4, true);
                    const auto switchErr = deviceManager.setAudioDeviceSetup(setup, false);
                    if (switchErr.isNotEmpty())
                    {
                        deviceManager.closeAudioDevice();
                        openDefaultAudioDevice();
                    }
                    else if (auto* updated = deviceManager.getCurrentAudioDevice())
                    {
                        const int numAvail = updated->getOutputChannelNames().size();
                        currentNumOutputChannels.store(numAvail);
                    }
                    DBG("[AudioEngine] Switched output to system default: " << sysDefaultOut);
                    isRecoveringDevice.store(false);
                }
            }
        }
        return true;
    }

    bool expected = false;
    if (!isRecoveringDevice.compare_exchange_strong(expected, true))
        return false;

    DBG("[AudioEngine] Audio device is not running (dev=" << (dev != nullptr ? dev->getName() : "null")
        << ", playing=" << (dev != nullptr && dev->isPlaying()) << "). Recovering...");

    // 1. Si hay un dispositivo existente detenido, cerrarlo explicitamente primero
    // para que restartLastAudioDevice no sea un no-op en JUCE.
    deviceManager.closeAudioDevice();
    deviceManager.restartLastAudioDevice();

    dev = deviceManager.getCurrentAudioDevice();
    if (dev != nullptr && dev->isPlaying())
    {
        DBG("[AudioEngine] Restored audio device successfully via restartLastAudioDevice");
        isRecoveringDevice.store(false);
        return true;
    }

    // 2. Si restartLastAudioDevice fallo, re-inicializar con dispositivos predeterminados
    if (!openDefaultAudioDevice())
    {
        DBG("[AudioEngine] Error restoring audio device");
        isRecoveringDevice.store(false);
        return false;
    }

    deviceManager.addAudioCallback(this);
    DBG("[AudioEngine] Restored audio device successfully via initialiseWithDefaultDevices");
    isRecoveringDevice.store(false);
    return true;
}

void AudioEngine::audioDeviceIOCallbackWithContext(const float* const* inputChannelData,
                                                  int numInputChannels,
                                                  float* const* outputChannelData,
                                                  int numOutputChannels,
                                                  int numSamples,
                                                  const juce::AudioIODeviceCallbackContext& /*context*/)
{
    if (outputChannelData == nullptr || numOutputChannels == 0 || numSamples <= 0)
        return;

    PERF_SCOPE(PerfMetricId::AudioCallbackTotal);

    // Los IIR del EQ y el limiter dejan denormales en pasajes silenciosos; en x86
    // eso multiplica el coste de un bloque por 10-100x. Los filtros de color ya
    // hacen snapToZero, pero el resto del camino no.
    const juce::ScopedNoDenormals noDenormals;

    // Ensure our internal buffers match current block samples
    deck1Buffer.clear(0, numSamples);
    deck2Buffer.clear(0, numSamples);
    cueBuffer.clear(0, numSamples);

    // 0. Auto-DJ Slam Cut atómico (mismo bloque: pausa A, arranca B y conmuta crossfader)
    processAtomicSlamCut();

    // 0b. Controlador continuo de BPM + fase (P3-bis) y retorno suave pos-transición
    const double blockDtSec = (currentSampleRate > 0.0)
                                  ? (static_cast<double>(numSamples) / currentSampleRate)
                                  : (512.0 / 44100.0);
    processPhaseAlign(blockDtSec);
    processPitchGlides(blockDtSec);

    const auto samplerTiming = [](const DeckPlayer& deck) {
        SamplerBank::DeckTiming timing;
        const double gridBpm = deck.isLoaded() ? deck.getOriginalBpm() : 0.0;
        const double speed = (double)juce::jlimit(0.2f, 2.0f,
            1.0f + deck.getPitchPercent() / 100.0f + deck.getPitchBend());
        const double keyRate = deck.isKeylock() ? 1.0
            : std::pow(2.0, (double)deck.getKeyShiftSemitones() / 12.0);
        timing.bpm = gridBpm * speed * keyRate;
        timing.beatPosition = (deck.getPosition() - deck.getFirstBeatOffset()) * gridBpm / 60.0;
        timing.playing = deck.isPlaying() && !deck.isScratching();
        timing.seekSerial = deck.getUserSeekSerial();
        timing.loopLengthBeats = deck.isLooping() ? deck.getLoopLength() * gridBpm / 60.0 : 0.0;
        return timing;
    };
    std::array<SamplerBank::DeckTiming, 2> samplerDecks { samplerTiming(deck1), samplerTiming(deck2) };

    // 1. Fetch audio from streaming deck sources
    StemSeparationService::setAudioPlaybackActive(
        deck1.isPlaying() || deck2.isPlaying());
    juce::AudioSourceChannelInfo d1Info(&deck1Buffer, 0, numSamples);
    deck1.getNextAudioBlock(d1Info);

    juce::AudioSourceChannelInfo d2Info(&deck2Buffer, 0, numSamples);
    deck2.getNextAudioBlock(d2Info);

    // F7: relevo. Un deck que se detuvo en su borde de sección arranca al otro
    // si quedó armado (Shift+PLAY); mismos atómicos que usa la UI.
    if (deck1.boundaryStopFired.exchange(false) && deck2.startAtBoundary.exchange(false))
    {
        if (deck2.isLoaded() && ! deck2.isPlaying())
            deck2.play();
    }
    if (deck2.boundaryStopFired.exchange(false) && deck1.startAtBoundary.exchange(false))
    {
        if (deck1.isLoaded() && ! deck1.isPlaying())
            deck1.play();
    }

    for (size_t d = 0; d < samplerDecks.size(); ++d)
    {
        auto& timing = samplerDecks[d];
        const auto end = samplerTiming(d == 0 ? deck1 : deck2);
        const double advance = (double)numSamples * timing.bpm / (60.0 * currentSampleRate);
        const bool sought = timing.seekSerial != samplerSeekSerial[d];
        // Pending seeks are consumed by the deck during rendering, not when requested.
        if (timing.playing && end.playing
            && (sought || std::abs(end.beatPosition - timing.beatPosition - advance) > 0.25))
            timing.beatPosition = end.beatPosition - advance;
        samplerSeekSerial[d] = timing.seekSerial;
    }

    // 2. Process DSP: Channel EQ, Color Filters, Deck FX Chains, Channel Faders, Crossfader, Master Gain, Cue Preescucha & Meters
    djMixer.setDeckBpm(0, static_cast<float>(deck1.getBpm()));
    djMixer.setDeckBpm(1, static_cast<float>(deck2.getBpm()));
    djMixer.setDeckBeatPhase(0, deck1.getBeatPhase());
    djMixer.setDeckBeatPhase(1, deck2.getBeatPhase());
    {
        PERF_SCOPE(PerfMetricId::DjMixerProcess);
        djMixer.process(deck1Buffer, deck2Buffer, masterBuffer, cueBuffer, numSamples);
    }

    // 2b. Sampler al master post-crossfader (entra a la grabación)
    samplerBank.process(masterBuffer, numSamples, currentSampleRate, samplerDecks);

    // 2c. Micrófono (talkover): duck de la música (auto) y suma de la voz al
    //     master post-mezcla, antes de recorder/broadcast para heredar ambos.
    const int numMicInputs = juce::jmin(2, numInputChannels);
    if (numMicInputs > 0 && inputChannelData != nullptr && micChannel.isEnabled())
    {
        const float duck = micChannel.getCurrentDuckGain();
        if (duck < 0.999f)
            masterBuffer.applyGain(0, numSamples, duck);

        micChannel.process(inputChannelData, numMicInputs, numSamples, masterBuffer);
    }

    // 2d. Limiter master (siempre activo): limita salida + grabación + emisión.
    {
        PERF_SCOPE(PerfMetricId::MasterLimiterProcess);
        masterLimiter.process(masterBuffer, numSamples);
    }

    // 3. Push to master recorder + broadcast (lock-free, zero allocation)
    audioRecorder.pushAudioBlock(masterBuffer, numSamples);
    broadcastService.pushAudioBlock(masterBuffer, numSamples);

    // 4. Write to physical audio output (DAC / CoreAudio)
    int masterPair = masterChannelPair.load(); // 0 = Ch 1-2, 1 = Ch 3-4
    int cuePair = cueChannelPair.load();       // 0 = Ch 1-2, 1 = Ch 3-4

    if (splitMonoOutput.load(std::memory_order_relaxed) && numOutputChannels >= 2)
    {
        // Cable Splitter Mono (DDJ-200): L = Master mono, R = Headphones Cue mono
        const auto* mL = masterBuffer.getReadPointer(0);
        const auto* mR = masterBuffer.getNumChannels() > 1 ? masterBuffer.getReadPointer(1) : mL;
        const auto* cL = cueBuffer.getReadPointer(0);
        const auto* cR = cueBuffer.getNumChannels() > 1 ? cueBuffer.getReadPointer(1) : cL;

        auto* outL = outputChannelData[0];
        auto* outR = outputChannelData[1];
        for (int i = 0; i < numSamples; ++i)
        {
            outL[i] = (mL[i] + mR[i]) * 0.5f;
            outR[i] = (cL[i] + cR[i]) * 0.5f;
        }
        for (int ch = 2; ch < numOutputChannels; ++ch)
            std::memset(outputChannelData[ch], 0, sizeof(float) * (size_t)numSamples);
    }
    else if (numOutputChannels >= 4)
    {
        for (int ch = 0; ch < numOutputChannels; ++ch)
        {
            auto* out = outputChannelData[ch];
            if (ch == masterPair * 2)
            {
                std::memcpy(out, masterBuffer.getReadPointer(0), sizeof(float) * (size_t)numSamples);
            }
            else if (ch == masterPair * 2 + 1)
            {
                std::memcpy(out, masterBuffer.getReadPointer(1), sizeof(float) * (size_t)numSamples);
            }
            else if (ch == cuePair * 2)
            {
                std::memcpy(out, cueBuffer.getReadPointer(0), sizeof(float) * (size_t)numSamples);
            }
            else if (ch == cuePair * 2 + 1)
            {
                std::memcpy(out, cueBuffer.getReadPointer(1), sizeof(float) * (size_t)numSamples);
            }
            else
            {
                std::memset(out, 0, sizeof(float) * (size_t)numSamples);
            }
        }
    }
    else
    {
        for (int ch = 0; ch < numOutputChannels; ++ch)
        {
            if (ch < 2)
            {
                auto* out = outputChannelData[ch];
                const auto* src = masterBuffer.getReadPointer(ch);
                std::memcpy(out, src, sizeof(float) * (size_t)numSamples);
            }
            else
            {
                std::memset(outputChannelData[ch], 0, sizeof(float) * (size_t)numSamples);
            }
        }
    }

    // 4b. P45 (Notion #21): deck de previsualización (GridEditor sin bandeja).
    // Monitoreo directo al par master del output físico; no entra al
    // recorder/broadcast ni al crossfader/EQ. RT-safe: buffer preasignado y
    // flag atómico (sin allocs ni locks en el callback).
    if (previewActive.load(std::memory_order_relaxed))
    {
        previewBuffer.clear(0, numSamples);
        juce::AudioSourceChannelInfo pvInfo(&previewBuffer, 0, numSamples);
        previewDeck.getNextAudioBlock(pvInfo);
        if (splitMonoOutput.load(std::memory_order_relaxed) && numOutputChannels >= 1)
        {
            const auto* pL = previewBuffer.getReadPointer(0);
            const auto* pR = previewBuffer.getNumChannels() > 1 ? previewBuffer.getReadPointer(1) : pL;
            auto* outL = outputChannelData[0];
            for (int i = 0; i < numSamples; ++i)
                outL[i] += (pL[i] + pR[i]) * 0.5f;
        }
        else
        {
            for (int ch = 0; ch < 2; ++ch)
            {
                if (masterPair * 2 + ch < numOutputChannels)
                    juce::FloatVectorOperations::add(outputChannelData[masterPair * 2 + ch],
                                                     previewBuffer.getReadPointer(ch),
                                                     numSamples);
            }
        }
    }
}

void AudioEngine::setTempoBlend(bool active)
{
    tempoBlendActive.store(active);
    writeBoolSetting(tempoBlendProperty, active);

    if (active)
    {
        phaseUserOverride.store(false); // reactivar el blend devuelve el mando
        applyTempoBlend(currentCrossfaderVal.load());
    }
}

void AudioEngine::setLoadLockEnabled(bool enabled)
{
    loadLockEnabled.store(enabled);
    writeBoolSetting(loadLockProperty, enabled);
}

void AudioEngine::setAutoplayOnLoadEnabled(bool enabled)
{
    autoplayOnLoadEnabled.store(enabled);
    writeBoolSetting(autoplayOnLoadProperty, enabled);
}

void AudioEngine::setMicEnabled(bool on)
{
    micChannel.enabled.store(on);
    writeBoolSetting(micEnabledProperty, on);
}

void AudioEngine::setMicDuckEnabled(bool on)
{
    micChannel.duckEnabled.store(on);
    writeBoolSetting(micDuckEnabledProperty, on);
}

void AudioEngine::setMicGainDb(float db)
{
    micChannel.gainDb.store(juce::jlimit(-60.0f, 24.0f, db));
    writeFloatSetting(micGainProperty, micChannel.gainDb.load());
}

void AudioEngine::setMicDuckDepthDb(float db)
{
    micChannel.duckDepthDb.store(juce::jlimit(-60.0f, 0.0f, db));
    writeFloatSetting(micDuckDepthProperty, micChannel.duckDepthDb.load());
}

void AudioEngine::setMasterCeilingDb(float db)
{
    masterLimiter.ceilingDb.store(juce::jlimit(-12.0f, 0.0f, db));
    writeFloatSetting(masterCeilingProperty, masterLimiter.ceilingDb.load());
}

void AudioEngine::setSplitMonoOutput(bool enabled)
{
    splitMonoOutput.store(enabled);
    writeBoolSetting(splitMonoProperty, enabled);
}

double AudioEngine::normalizeBpmTo(double bpm, double referenceBpm)
{
    if (bpm <= 0.0 || referenceBpm <= 0.0)
        return bpm;

    // Priorizar x1 dentro de rango DJ razonable (±12 %) antes de considerar x2 / ÷2 (nunca x4 / ÷4)
    if (std::abs((bpm - referenceBpm) / referenceBpm) <= 0.12)
        return bpm;

    double best = bpm;
    double bestDiff = std::abs(best - referenceBpm);
    for (double factor : { 2.0, 0.5 })
    {
        const double cand = bpm * factor;
        if (cand < 30.0 || cand > 300.0)
            continue;
        const double diff = std::abs(cand - referenceBpm);
        if (diff < bestDiff - 1e-9)
        {
            bestDiff = diff;
            best = cand;
        }
    }
    return best;
}

bool AudioEngine::syncDeckTo(int deckIndex)
{
    auto& self  = getDeck(deckIndex);
    auto& other = getDeck(deckIndex == 0 ? 1 : 0);

    if (!other.isLoaded() || other.getBpm() <= 0.0 || self.getOriginalBpm() <= 0.0)
        return false;

    double otherBpm = normalizeBpmTo(other.getBpm(), self.getOriginalBpm());
    self.setPitchPercent((float)(((otherBpm / self.getOriginalBpm()) - 1.0) * 100.0));
    return true;
}

bool AudioEngine::phraseSyncDeckTo(int deckIndex)
{
    const int otherIndex = (deckIndex == 0) ? 1 : 0;
    auto& self  = getDeck(deckIndex);
    auto& other = getDeck(otherIndex);

    if (!self.isLoaded() || !other.isLoaded())
        return false;

    const bool synced = syncDeckTo(deckIndex);
    armPhaseAlign(otherIndex);

    const double selfInterval = self.getBeatIntervalSeconds();
    const double otherInterval = other.getBeatIntervalSeconds();
    if (selfInterval > 0.0 && otherInterval > 0.0)
    {
        // Alinear a la barra de 4 tiempos de la sección actual del deck maestro
        double otherPhraseOrigin = other.getFirstBeatOffset();
        if (const auto* otherSec = other.getCurrentSection())
            otherPhraseOrigin = otherSec->startSec;

        const double otherBeatsInPhrase = juce::jmax(0.0, (other.getPosition() - otherPhraseOrigin) / otherInterval);
        const double barOffsetBeats = std::fmod(otherBeatsInPhrase, 4.0);

        double selfPhraseOrigin = self.getFirstBeatOffset();
        if (const auto* selfSec = self.getCurrentSection())
            selfPhraseOrigin = selfSec->startSec;
        else if (self.hasSections() && !self.getSections().empty())
            selfPhraseOrigin = self.getSections().front().startSec;

        const double curBeats = juce::jmax(0.0, (self.getPosition() - selfPhraseOrigin) / selfInterval);
        const double currentBarStart = std::floor(curBeats / 4.0) * 4.0;
        const double targetSec = juce::jlimit(0.0, juce::jmax(0.0, self.getLengthInSeconds() - 0.1),
                                              selfPhraseOrigin + (currentBarStart + barOffsetBeats) * selfInterval);

        if (std::abs(targetSec - self.getPosition()) > 0.05)
            self.setPosition(targetSec, false);
    }

    return synced;
}

bool AudioEngine::engageAiBaseLoop(int incomingDeckIndex)
{
    if (incomingDeckIndex < 0 || incomingDeckIndex > 1)
        return false;

    auto& deck = getDeck(incomingDeckIndex);
    if (!deck.isLoaded())
        return false;

    const double dur = deck.getLengthInSeconds();
    const double interval = deck.getBeatIntervalSeconds();
    const double loopLen = 4.0 * interval;
    if (dur <= loopLen || interval <= 0.0)
        return false;

    const double firstBeat = deck.getFirstBeatOffset();
    const auto& sections = deck.getSections();
    const auto& vocal = deck.getVocalActivity();

    auto meanVocalInRange = [&](double startSec, double endSec) -> float
    {
        if (vocal.empty() || dur <= 0.0)
            return 0.0f;
        const int n = static_cast<int>(vocal.size());
        const int i0 = juce::jlimit(0, n - 1, static_cast<int>((startSec / dur) * n));
        const int i1 = juce::jlimit(i0, n - 1, static_cast<int>((endSec / dur) * n));
        float sum = 0.0f;
        int count = 0;
        for (int i = i0; i <= i1; ++i)
        {
            sum += vocal[static_cast<size_t>(i)];
            ++count;
        }
        return count > 0 ? (sum / static_cast<float>(count)) : 0.0f;
    };

    double bestStart = juce::jlimit(0.0, dur - loopLen,
                                    firstBeat + juce::jmax(0.0, std::round((deck.getPosition() - firstBeat) / interval)) * interval);

    // Prioridad 1: usar bestBassLoopSeconds del análisis DSP (bloque de 4 beats con máx graves y mín voz)
    const double dspBassLoop = deck.getBestBassLoopSeconds();
    if (deck.hasTrackStructure() && dspBassLoop > 0.0 && dspBassLoop + loopLen <= dur + 0.05)
    {
        bestStart = TrackStructureAnalyzer::quantizeTimeToBeatgrid(
            juce::jlimit(0.0, dur - loopLen, dspBassLoop), dur, deck.getOriginalBpm(), firstBeat);
        bestStart = juce::jlimit(0.0, dur - loopLen, bestStart);
    }
    else if (!sections.empty())
    {
        double bestScore = -1e9;
        for (const auto& sec : sections)
        {
            if (sec.endSec - sec.startSec < loopLen)
                continue;

            // Priorizar bases rítmicas/instrumentales para enganche limpio
            double typeScore = 0.0;
            switch (sec.type)
            {
                case SectionType::Groove:  typeScore = 4.0; break;
                case SectionType::Intro:   typeScore = 3.8; break;
                case SectionType::Drop:    typeScore = 3.2; break;
                case SectionType::Outro:   typeScore = 2.6; break;
                case SectionType::Bridge:  typeScore = 2.2; break;
                case SectionType::Buildup: typeScore = 1.6; break;
                case SectionType::Verse:   typeScore = 0.8; break;
                case SectionType::Chorus:  typeScore = 0.5; break;
            }

            // Buscar ventana de 4 beats dentro de la sección con menor actividad vocal
            const double secEndLimit = juce::jmin(sec.endSec - loopLen, dur - loopLen);
            const double step = 4.0 * interval;
            for (double t = sec.startSec; t <= secEndLimit + 1e-4; t += step)
            {
                const double snapped = juce::jlimit(0.0, dur - loopLen,
                    firstBeat + std::round((t - firstBeat) / interval) * interval);
                const float vocalEnergy = meanVocalInRange(snapped, snapped + loopLen);
                // Ligera preferencia por zonas iniciales/medias (no muy al final del tema)
                const double earlyBonus = (sec.type == SectionType::Outro) ? 0.0 : (1.0 - snapped / dur) * 0.5;
                const double score = typeScore - static_cast<double>(vocalEnergy) * 3.5 + earlyBonus;
                if (score > bestScore)
                {
                    bestScore = score;
                    bestStart = snapped;
                }
            }
        }
    }
    else if (!vocal.empty())
    {
        // Sin secciones detectadas, escanear en bloques de 4 beats buscando baja energía vocal
        float minVocal = 1e9f;
        const double step = 4.0 * interval;
        for (double t = firstBeat; t <= dur - loopLen; t += step)
        {
            const float v = meanVocalInRange(t, t + loopLen);
            if (v < minVocal)
            {
                minVocal = v;
                bestStart = t;
            }
        }
    }

    deck.setKeylock(true);
    syncDeckTo(incomingDeckIndex);

    deck.setLoop(bestStart, loopLen, true);
    const double curPos = deck.getPosition();
    if (curPos < bestStart || curPos >= bestStart + loopLen)
        deck.setPosition(bestStart, false);

    if (!deck.isPlaying())
        deck.play();

    aiHookActive[static_cast<size_t>(incomingDeckIndex)].store(true);
    return true;
}

void AudioEngine::releaseAiBaseLoop(int incomingDeckIndex)
{
    if (incomingDeckIndex < 0 || incomingDeckIndex > 1)
        return;

    aiHookActive[static_cast<size_t>(incomingDeckIndex)].store(false);
    getDeck(incomingDeckIndex).exitLoop();
}

bool AudioEngine::isAiBaseLoopEngaged(int deckIndex) const
{
    if (deckIndex < 0 || deckIndex > 1)
        return false;
    return aiHookActive[static_cast<size_t>(deckIndex)].load() && (deckIndex == 0 ? deck1.isLooping() : deck2.isLooping());
}

int AudioEngine::determineWaitingDeckIndex() const
{
    const bool d1Loaded = deck1.isLoaded();
    const bool d2Loaded = deck2.isLoaded();
    if (!d1Loaded && !d2Loaded)
        return -1;
    if (d1Loaded && !d2Loaded)
        return 0;
    if (d2Loaded && !d1Loaded)
        return 1;
    if (deck1.isPlaying() && !deck2.isPlaying())
        return 1;
    if (deck2.isPlaying() && !deck1.isPlaying())
        return 0;
    return (djMixer.getCrossfader() <= 0.0f) ? 1 : 0;
}

void AudioEngine::getMixWindowPctSetting(int& outMinPct, int& outMaxPct)
{
    int lo = readIntSetting(mixWindowMinProperty, 45);
    int hi = readIntSetting(mixWindowMaxProperty, 65);
    lo = juce::jlimit(20, 95, lo);
    hi = juce::jlimit(lo, 95, hi);
    outMinPct = lo;
    outMaxPct = hi;
}

void AudioEngine::setMixWindowPctSetting(int minPct, int maxPct)
{
    const int lo = juce::jlimit(20, 95, minPct);
    const int hi = juce::jlimit(lo, 95, maxPct);
    writeIntSetting(mixWindowMinProperty, lo);
    writeIntSetting(mixWindowMaxProperty, hi);
}

int AudioEngine::getAutomixTransitionBeatsSetting()
{
    const int b = readIntSetting(automixTransBeatsProperty, 16);
    if (b == 0 || b == 8 || b == 16 || b == 32)
        return b;
    return 16;
}

void AudioEngine::setAutomixTransitionBeatsSetting(int beats)
{
    const int sanitized = (beats == 0 || beats == 8 || beats == 16 || beats == 32) ? beats : 16;
    writeIntSetting(automixTransBeatsProperty, sanitized);
}

AutomixCrossfaderCurve AudioEngine::getAutomixCrossfaderCurveSetting()
{
    const auto v = readStringSetting(automixCrossfaderCurveProperty, "club").toLowerCase().trim();
    if (v == "smooth")
        return AutomixCrossfaderCurve::Smooth;
    if (v == "cut")
        return AutomixCrossfaderCurve::Cut;
    return AutomixCrossfaderCurve::Club;
}

void AudioEngine::setAutomixCrossfaderCurveSetting(AutomixCrossfaderCurve curve)
{
    juce::String name = "club";
    if (curve == AutomixCrossfaderCurve::Smooth)
        name = "smooth";
    else if (curve == AutomixCrossfaderCurve::Cut)
        name = "cut";
    writeStringSetting(automixCrossfaderCurveProperty, name);
}

int AudioEngine::getWaveformFpsSetting()
{
    const int fps = readIntSetting(waveformFpsProperty, 30);
    return (fps == 60) ? 60 : 30;
}

void AudioEngine::setWaveformFpsSetting(int fps)
{
    writeIntSetting(waveformFpsProperty, fps >= 45 ? 60 : 30);
}

namespace
{
std::atomic<bool> gMixerEqStemCachedLoaded[2] { false, false };
std::atomic<bool> gMixerEqStemCached[2] { false, false };
std::atomic<bool> gMixerFilterVocCachedLoaded[2] { false, false };
std::atomic<bool> gMixerFilterVocCached[2] { false, false };
} // namespace

bool AudioEngine::getMixerEqStemModeSetting(int channelIdx)
{
    const int idx = (channelIdx == 1) ? 1 : 0;
    if (gMixerEqStemCachedLoaded[idx].load(std::memory_order_acquire))
        return gMixerEqStemCached[idx].load(std::memory_order_relaxed);

    const char* key = (idx == 1) ? mixerEqStemMode2Property : mixerEqStemMode1Property;
    bool val = false;
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject())
        {
            if (json.hasProperty(key))
                val = static_cast<bool>(json.getProperty(key, false));
            else if (json.hasProperty(mixerEqStemModeProperty))
                val = static_cast<bool>(json.getProperty(mixerEqStemModeProperty, false));
        }
    }
    gMixerEqStemCached[idx].store(val, std::memory_order_relaxed);
    gMixerEqStemCachedLoaded[idx].store(true, std::memory_order_release);
    return val;
}

void AudioEngine::setMixerEqStemModeSetting(int channelIdx, bool enabled)
{
    const int idx = (channelIdx == 1) ? 1 : 0;
    const char* key = (idx == 1) ? mixerEqStemMode2Property : mixerEqStemMode1Property;
    gMixerEqStemCached[idx].store(enabled, std::memory_order_relaxed);
    gMixerEqStemCachedLoaded[idx].store(true, std::memory_order_release);
    writeBoolSetting(key, enabled);
}

bool AudioEngine::getMixerFilterVocalModeSetting(int channelIdx)
{
    const int idx = (channelIdx == 1) ? 1 : 0;
    if (gMixerFilterVocCachedLoaded[idx].load(std::memory_order_acquire))
        return gMixerFilterVocCached[idx].load(std::memory_order_relaxed);

    const char* key = (idx == 1) ? mixerFilterVocalMode2Property : mixerFilterVocalMode1Property;
    bool val = false;
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject())
        {
            if (json.hasProperty(key))
                val = static_cast<bool>(json.getProperty(key, false));
            else if (json.hasProperty(mixerFilterVocalModeProperty))
                val = static_cast<bool>(json.getProperty(mixerFilterVocalModeProperty, false));
        }
    }
    gMixerFilterVocCached[idx].store(val, std::memory_order_relaxed);
    gMixerFilterVocCachedLoaded[idx].store(true, std::memory_order_release);
    return val;
}

void AudioEngine::setMixerFilterVocalModeSetting(int channelIdx, bool enabled)
{
    const int idx = (channelIdx == 1) ? 1 : 0;
    const char* key = (idx == 1) ? mixerFilterVocalMode2Property : mixerFilterVocalMode1Property;
    gMixerFilterVocCached[idx].store(enabled, std::memory_order_relaxed);
    gMixerFilterVocCachedLoaded[idx].store(true, std::memory_order_release);
    writeBoolSetting(key, enabled);
}

void AudioEngine::setCrossfader(float val, bool fromAutomix)
{
    val = juce::jlimit(-1.0f, 1.0f, val);
    const float prevVal = currentCrossfaderVal.exchange(val);
    djMixer.setCrossfader(val);

    if (!fromAutomix
        && (automixTransitionActive.load(std::memory_order_acquire) || djMixer.isAutomixOrganicCurveActive())
        && std::abs(val - prevVal) > 0.004f)
    {
        // Prioridad manual inmediata: ceder sin pelear contra el mouse/MIDI
        djMixer.setAutomixOrganicCurve(false, 0);
        automixTransitionActive.store(false, std::memory_order_release);
        automixManualXfOverride.store(true, std::memory_order_release);
    }

    if (tempoBlendActive.load()
        && !automixPhaseLockActive.load(std::memory_order_acquire)
        && !automixTransitionActive.load(std::memory_order_acquire)
        && !automixSessionActive.load(std::memory_order_acquire)
        && deck1.isLoaded() && deck2.isLoaded())
    {
        CrossfaderZone currentZone = (val <= -0.75f) ? CrossfaderZone::Deck1
                                   : (val >=  0.75f) ? CrossfaderZone::Deck2
                                                     : CrossfaderZone::Center;

        // Check for zone transition into center to align beat phase cleanly
        int masterToAlign = -1;
        if (lastCrossfaderZone == CrossfaderZone::Deck1 && currentZone == CrossfaderZone::Center
            && deck1.isPlaying() && deck2.isPlaying())
        {
            masterToAlign = 0;
        }
        else if (lastCrossfaderZone == CrossfaderZone::Deck2 && currentZone == CrossfaderZone::Center
                 && deck1.isPlaying() && deck2.isPlaying())
        {
            masterToAlign = 1;
        }
        lastCrossfaderZone = currentZone;

        // El blend primero: deja asentado el pitchPercent que sirve de referencia al
        // controlador para detectar una intervencion manual del pitch.
        applyTempoBlend(val);

        if (masterToAlign >= 0)
        {
            // P3-ter: el cruce de zona SOLO arma (armPhaseAlign).
            armPhaseAlign(masterToAlign);
        }
    }
}

void AudioEngine::applyTempoBlend(float val)
{
    if (!tempoBlendActive.load()
        || automixPhaseLockActive.load(std::memory_order_acquire)
        || automixTransitionActive.load(std::memory_order_acquire)
        || automixSessionActive.load(std::memory_order_acquire))
        return;
    if (!deck1.isLoaded() || !deck2.isLoaded()) return;

    double b1 = deck1.getOriginalBpm();
    double b2 = deck2.getOriginalBpm();
    if (b1 <= 0.0 || b2 <= 0.0)
        return;

    // Normalize to avoid half/double-time jumps
    double b1n = normalizeBpmTo(b1, b2);
    double b2n = normalizeBpmTo(b2, b1n);
    b1 = b1n;
    b2 = b2n;

    // Normalized crossfader: 0.0 (Deck 1) to 1.0 (Deck 2)
    double t = juce::jlimit(0.0, 1.0, (val + 1.0) / 2.0);

    // Interpolated target BPM for the entire mix
    double targetBpm = b1 * (1.0 - t) + b2 * t;

    // Calculate required pitch percent offsets
    double pitchPercent1 = ((targetBpm / b1) - 1.0) * 100.0;
    double pitchPercent2 = ((targetBpm / b2) - 1.0) * 100.0;

    deck1.setPitchPercent((float)pitchPercent1);
    deck2.setPitchPercent((float)pitchPercent2);
}

// Helpers puros y testeables (P3-bis)
double AudioEngine::wrappedPhaseError(double masterPhaseSec, double slavePhaseSec, double interval)
{
    return AutomixPhaseMath::wrappedPhaseError(masterPhaseSec, slavePhaseSec, interval);
}

double AudioEngine::quantizedSeekDelta(double errorSec, double interval)
{
    return AutomixPhaseMath::quantizedSeekDelta(errorSec, interval);
}

double AudioEngine::getCurrentPhaseErrorSeconds(int masterDeckIndex, int slaveDeckIndex) const
{
    const auto& masterDeck = (masterDeckIndex == 0) ? deck1 : deck2;
    const auto& slaveDeck = (slaveDeckIndex == 0) ? deck1 : deck2;
    if (!masterDeck.isLoaded() || !slaveDeck.isLoaded()
        || masterDeck.getBpm() <= 0.0 || slaveDeck.getBpm() <= 0.0)
    {
        return 0.0;
    }

    const double beatInterval = deckBeatInterval(masterDeck);
    if (automixPhaseLockActive.load(std::memory_order_acquire))
    {
        const float xf = currentCrossfaderVal.load(std::memory_order_acquire);
        const bool slaveInaudible = (slaveDeckIndex == 0) ? (xf >= phaseSilentXf) : (xf <= -phaseSilentXf);
        if (slaveInaudible)
        {
            const double barInterval = 4.0 * beatInterval;
            const double masterBarPhase = deckMasterBarPhaseSeconds(masterDeck, beatInterval);
            double slaveFileBpm = 0.0;
            const double slaveBarPhase = deckSlaveBarPhaseSeconds(slaveDeck, masterDeck, beatInterval, slaveFileBpm);
            return wrappedPhaseError(masterBarPhase, slaveBarPhase, barInterval);
        }
    }
    const double masterPhase = deckMasterPhaseSeconds(masterDeck, beatInterval);
    double slaveFileBpm = 0.0;
    const double slavePhase = deckSlavePhaseSeconds(slaveDeck, masterDeck, beatInterval, slaveFileBpm);
    return wrappedPhaseError(masterPhase, slavePhase, beatInterval);
}

void AudioEngine::armAutomixPhaseLock(int masterDeckIndex, int slaveDeckIndex)
{
    const int safeMaster = (masterDeckIndex == 0) ? 0 : 1;
    const int safeSlave = (slaveDeckIndex == safeMaster) ? (safeMaster == 0 ? 1 : 0)
                                                         : (slaveDeckIndex == 0 ? 0 : 1);
    cancelPitchGlide(0);
    cancelPitchGlide(1);
    automixAppliedNudgeVal = 0.0f;
    automixSilentSeekCount = 0;
    automixSilentSeekSettleBlocks = 0;
    automixPhasePi.reset();
    automixMasterDeck.store(safeMaster, std::memory_order_release);
    automixSlaveDeck.store(safeSlave, std::memory_order_release);
    automixPhaseLockActive.store(true, std::memory_order_release);
}

void AudioEngine::disarmAutomixPhaseLock()
{
    automixPhaseLockActive.store(false, std::memory_order_release);
    const int slaveIdx = automixSlaveDeck.exchange(-1, std::memory_order_acq_rel);
    automixMasterDeck.store(-1, std::memory_order_release);
    automixAppliedNudgeVal = 0.0f;
    automixSilentSeekCount = 0;
    automixSilentSeekSettleBlocks = 0;
    automixPhasePi.reset();
    // Solo liberar pitchBend en el entrante; nunca tocar el saliente
    if (slaveIdx == 0 || slaveIdx == 1)
        getDeck(slaveIdx).setPitchBend(0.0f);
}

void AudioEngine::startPitchGlideToZero(int deckIndex, float ratePercentPerSec)
{
    if (deckIndex != 0 && deckIndex != 1)
        return;
    // PROHIBIDO iniciar retorno mientras siga activo el lock o una transición Automix
    if (automixPhaseLockActive.load(std::memory_order_acquire)
        || automixTransitionActive.load(std::memory_order_acquire))
        return;

    const size_t idx = static_cast<size_t>(deckIndex);
    auto& deck = getDeck(deckIndex);
    if (!deck.isLoaded() || std::abs(deck.getPitchPercent()) <= 0.005f)
    {
        pitchGlideToZeroActive[idx].store(false, std::memory_order_release);
        return;
    }

    pitchGlideRatePerSec[idx].store(juce::jlimit(0.1f, 5.0f, ratePercentPerSec), std::memory_order_relaxed);
    pitchGlideToZeroActive[idx].store(true, std::memory_order_release);
}

void AudioEngine::cancelPitchGlide(int deckIndex)
{
    if (deckIndex != 0 && deckIndex != 1)
        return;
    pitchGlideToZeroActive[static_cast<size_t>(deckIndex)].store(false, std::memory_order_release);
}

bool AudioEngine::isPitchGlideActive(int deckIndex) const
{
    if (deckIndex != 0 && deckIndex != 1)
        return false;
    return pitchGlideToZeroActive[static_cast<size_t>(deckIndex)].load(std::memory_order_acquire);
}

void AudioEngine::armPhaseAlign(int masterDeckIndex, bool automixWithoutTempoBlend)
{
    if (automixWithoutTempoBlend)
    {
        const int safeMaster = (masterDeckIndex == 0) ? 0 : 1;
        armAutomixPhaseLock(safeMaster, safeMaster == 0 ? 1 : 0);
        return;
    }

    phaseAlignMasterIndexVal = masterDeckIndex == 0 ? 0 : 1;
    phaseAlignState = PhaseAlignState::Settle;
    phaseAlignSettleBlocks = 0;
    phaseAlignSeekCount = 0;
    phaseAlignArmedFlag = true;
    phaseNudgeActiveFlag = false;
    phaseAppliedNudgeVal = 0.0f;
    lastUserSeek1 = deck1.getUserSeekSerial();
    lastUserSeek2 = deck2.getUserSeekSerial();
    phaseUserOverride.store(false); // el cruce al centro vuelve a ceder el mando
}

void AudioEngine::disarmPhaseAlign()
{
    disarmAutomixPhaseLock();
    phaseAlignArmedFlag = false;
    phaseAlignState = PhaseAlignState::Idle;
    phaseNudgeActiveFlag = false;
    phaseAppliedNudgeVal = 0.0f;
    deck1.setPitchBend(0.0f);
    deck2.setPitchBend(0.0f);
}

void AudioEngine::armAtomicSlamCut(int outDeckIndex, int inDeckIndex,
                                   double triggerAtOutSec, double inStartSec,
                                   float targetCrossfader)
{
    slamCutArmed.store(false, std::memory_order_release);
    slamCutCompleted.store(false, std::memory_order_release);
    slamCutOutDeck.store(juce::jlimit(0, 1, outDeckIndex), std::memory_order_relaxed);
    slamCutInDeck.store(juce::jlimit(0, 1, inDeckIndex), std::memory_order_relaxed);
    slamCutTriggerSec.store(triggerAtOutSec, std::memory_order_relaxed);
    slamCutInStartSec.store(inStartSec, std::memory_order_relaxed);
    slamCutTargetXf.store(juce::jlimit(-1.0f, 1.0f, targetCrossfader), std::memory_order_relaxed);
    slamCutArmed.store(true, std::memory_order_release);
}

void AudioEngine::cancelAtomicSlamCut()
{
    slamCutArmed.store(false, std::memory_order_release);
    slamCutCompleted.store(false, std::memory_order_release);
}

bool AudioEngine::consumeAtomicSlamCutCompleted()
{
    return slamCutCompleted.exchange(false, std::memory_order_acq_rel);
}

void AudioEngine::processAtomicSlamCut()
{
    if (!slamCutArmed.load(std::memory_order_acquire))
        return;

    const int outIdx = slamCutOutDeck.load(std::memory_order_relaxed);
    const int inIdx = slamCutInDeck.load(std::memory_order_relaxed);
    if (outIdx == inIdx)
    {
        slamCutArmed.store(false, std::memory_order_release);
        return;
    }

    auto& outDeck = getDeck(outIdx);
    auto& inDeck = getDeck(inIdx);
    const double triggerSec = slamCutTriggerSec.load(std::memory_order_relaxed);
    const double outPos = outDeck.getPosition();
    const bool outEnded = outDeck.isLoaded() && !outDeck.isPlaying()
                          && outPos >= juce::jmax(0.0, outDeck.getLengthInSeconds() - 0.15);
    const bool reached = (outDeck.isLoaded() && outDeck.isPlaying() && outPos >= triggerSec - 0.005)
                         || outEnded;

    if (!reached)
        return;

    slamCutArmed.store(false, std::memory_order_release);
    outDeck.pause();

    const double inStart = slamCutInStartSec.load(std::memory_order_relaxed);
    if (inDeck.isLoaded())
    {
        if (inStart >= 0.0 && std::abs(inDeck.getPosition() - inStart) > 0.02)
            inDeck.setPosition(inStart, false);
        inDeck.play();
    }

    const float xf = slamCutTargetXf.load(std::memory_order_relaxed);
    djMixer.setCrossfader(xf);
    currentCrossfaderVal.store(xf, std::memory_order_release);
    slamCutCompleted.store(true, std::memory_order_release);
}

void AudioEngine::processPitchGlides(double blockDtSec)
{
    if (automixPhaseLockActive.load(std::memory_order_acquire)
        || automixTransitionActive.load(std::memory_order_acquire))
        return;

    for (int d = 0; d < 2; ++d)
    {
        const size_t idx = static_cast<size_t>(d);
        if (!pitchGlideToZeroActive[idx].load(std::memory_order_acquire))
            continue;

        auto& deck = getDeck(d);
        if (!deck.isLoaded())
        {
            pitchGlideToZeroActive[idx].store(false, std::memory_order_release);
            continue;
        }
        if (!deck.isPlaying())
            continue;

        if (!deck.isKeylock())
            deck.setKeylock(true);

        const float curPct = deck.getPitchPercent();
        const float rate = pitchGlideRatePerSec[idx].load(std::memory_order_relaxed);
        const float nextPct = AutomixPhaseMath::stepPitchGlideTowardsZero(curPct, blockDtSec, rate);
        deck.setPitchPercent(nextPct);
        if (std::abs(nextPct) <= 0.002f)
        {
            deck.setPitchPercent(0.0f);
            pitchGlideToZeroActive[idx].store(false, std::memory_order_release);
        }
    }
}

void AudioEngine::processPhaseAlign(double blockDtSec)
{
    PERF_SCOPE(PerfMetricId::PhaseAlignProcess);

    // --- Reglas 1-3 exclusivas de Automix IA: arranque t=0, Master/Slave fijo e inmutable,
    //     seguimiento continuo de BPM en slave sin tocar master ni retornar hasta !master.isPlaying(). ---
    if (automixPhaseLockActive.load(std::memory_order_acquire))
    {
        const int masterIdx = automixMasterDeck.load(std::memory_order_acquire);
        const int slaveIdx  = automixSlaveDeck.load(std::memory_order_acquire);
        if ((masterIdx != 0 && masterIdx != 1) || (slaveIdx != 0 && slaveIdx != 1) || masterIdx == slaveIdx)
        {
            disarmAutomixPhaseLock();
            return;
        }

        auto& masterDeck = getDeck(masterIdx);
        auto& slaveDeck  = getDeck(slaveIdx);

        // Regla 3: al detenerse el plato saliente (!isPlaying), liberar pitchBend del entrante y limpiar
        if (!masterDeck.isLoaded() || !masterDeck.isPlaying())
        {
            automixPhaseLockActive.store(false, std::memory_order_release);
            automixMasterDeck.store(-1, std::memory_order_release);
            automixSlaveDeck.store(-1, std::memory_order_release);
            automixAppliedNudgeVal = 0.0f;
            automixSilentSeekCount = 0;
            automixSilentSeekSettleBlocks = 0;
            automixPhasePi.reset();
            slaveDeck.setPitchBend(0.0f);
            return;
        }

        if (!slaveDeck.isLoaded() || !slaveDeck.isPlaying())
            return;

        // Nunca deslizar a 0 % mientras siga activo el solapamiento Automix
        cancelPitchGlide(masterIdx);
        cancelPitchGlide(slaveIdx);

        if (masterDeck.isScratching() || slaveDeck.isScratching())
            return;

        // Seguimiento continuo de BPM en B respecto al BPM efectivo actual de A (sin tocar jamás A)
        const double masterBpmNow = masterDeck.getBpm();
        const double slaveOrigNow = slaveDeck.getOriginalBpm();
        if (masterBpmNow > 0.0 && slaveOrigNow > 0.0)
        {
            const float targetPitchPct = AutomixPhaseMath::computeTargetPitchPercent(
                masterBpmNow, slaveOrigNow, slaveDeck.getPitchRange());
            if (std::abs(targetPitchPct - slaveDeck.getPitchPercent()) > 0.001f)
                slaveDeck.setPitchPercent(targetPitchPct);
        }

        // Excepción: pitch clampeado fuera de alcance real (> 2 BPM) o BPM faltante -> liberar bend sin tocar saliente
        const double normMasterBpm = AutomixPhaseMath::normalizeMasterBpmForSlave(
            masterBpmNow, slaveOrigNow, slaveDeck.getPitchRange());
        const bool outOfReachClamp = slaveDeck.isPitchClamped()
                                  && std::abs(slaveDeck.getBpm() - normMasterBpm) > 2.0;
        if (outOfReachClamp || masterDeck.getBpm() <= 0.0 || slaveDeck.getBpm() <= 0.0)
        {
            if (std::abs(automixAppliedNudgeVal) > 1e-6f || std::abs(slaveDeck.getPitchBend()) > 1e-6f)
            {
                slaveDeck.setPitchBend(0.0f);
                automixAppliedNudgeVal = 0.0f;
            }
            automixPhasePi.reset();
            return;
        }

        // Esperar este único bloque si aún hay un seek pendiente (applyPendingSeek corre en getNextAudioBlock)
        if (masterDeck.isSeekPending() || slaveDeck.isSeekPending())
            return;

        const double beatInterval = deckBeatInterval(masterDeck);
        const double masterPhase  = deckMasterPhaseSeconds(masterDeck, beatInterval);
        double slaveFileBpm = 0.0;
        const double slavePhase   = deckSlavePhaseSeconds(slaveDeck, masterDeck, beatInterval, slaveFileBpm);
        const double error        = wrappedPhaseError(masterPhase, slavePhase, beatInterval);

        // Seek silencioso exacto mientras slaveDeck siga inaudible en el lado del master (PreAligning):
        // Alinea downbeat↔downbeat en compás de 4 tiempos (1↔1) antes de abrir el crossfader.
        const float xf = currentCrossfaderVal.load(std::memory_order_acquire);
        const bool slaveInaudible = (slaveIdx == 0) ? (xf >= phaseSilentXf) : (xf <= -phaseSilentXf);
        if (slaveInaudible && automixSilentSeekSettleBlocks > 0)
        {
            --automixSilentSeekSettleBlocks;
            return;
        }
        if (slaveInaudible && automixSilentSeekCount < 6)
        {
            const double barInterval    = 4.0 * beatInterval;
            const double masterBarPhase = deckMasterBarPhaseSeconds(masterDeck, beatInterval);
            double barSlaveFileBpm = 0.0;
            const double slaveBarPhase  = deckSlaveBarPhaseSeconds(slaveDeck, masterDeck, beatInterval, barSlaveFileBpm);
            const double barError       = wrappedPhaseError(masterBarPhase, slaveBarPhase, barInterval);
            const double barErrorAbs    = std::abs(barError);

            double deltaReal = 0.0;
            if (barErrorAbs > AutomixPhaseMath::kAutomixBarReanchorSec)
            {
                deltaReal = quantizedSeekDelta(barError, barInterval);
            }
            else if (barError > AutomixPhaseMath::kAutomixSilentReanchorSec)
            {
                // Mismo tiempo del compás (2..15 ms atrás): micro-salto hacia adelante sin avanzar 1 compás entero
                deltaReal = quantizedSeekDelta(barError, beatInterval);
            }

            if (deltaReal > 0.0)
            {
                if (std::abs(automixAppliedNudgeVal) > 1e-7f)
                {
                    slaveDeck.setPitchBend(0.0f);
                    automixAppliedNudgeVal = 0.0f;
                }
                const double refFileBpm = (barSlaveFileBpm > 0.0) ? barSlaveFileBpm : slaveFileBpm;
                const double scaleToFile = (refFileBpm > 0.0 && beatInterval > 0.0)
                                               ? ((60.0 / refFileBpm) / beatInterval)
                                               : 1.0;
                slaveDeck.seekRelative(deltaReal * scaleToFile, false);
                automixSilentSeekSettleBlocks = 2;
                automixPhasePi.reset();
                ++automixSilentSeekCount;
                return;
            }
        }

        // Lazo PI continuo bloque a bloque hasta !masterDeck.isPlaying(), sin Idle ni inversión Master/Slave,
        // con zona muerta fina (<= 1.2 ms) para mantener empate sin vibrar.
        const float nudge = AutomixPhaseMath::computePhaseNudgePI(error, beatInterval, blockDtSec, automixPhasePi);
        if (std::abs(static_cast<double>(nudge) - static_cast<double>(automixAppliedNudgeVal)) > 1e-7
            || std::abs(static_cast<double>(slaveDeck.getPitchBend()) - static_cast<double>(nudge)) > 1e-6)
        {
            slaveDeck.setPitchBend(nudge);
            automixAppliedNudgeVal = nudge;
        }
        return;
    }

    // --- Modo manual (Tempo Blend) intacto ---
    if (!tempoBlendActive.load()) return;
    if (!deck1.isLoaded() || !deck2.isLoaded()) return;

    if (deck1.getBpm() <= 0.0 || deck2.getBpm() <= 0.0) return;

    if (phaseAlignState == PhaseAlignState::Idle && phaseAlignArmedFlag)
    {
        phaseAlignState = PhaseAlignState::Settle;
        phaseAlignSettleBlocks = 0;
        phaseAlignSeekCount = 0;
    }

    const float xf = currentCrossfaderVal.load();
    const int masterIdx = (std::abs(xf) >= phaseSilentXf)
                              ? ((xf < 0.0f) ? 0 : 1)
                              : phaseAlignMasterIndexVal;
    const int slaveIdx = (masterIdx == 0) ? 1 : 0;
    auto& masterDeck = getDeck(masterIdx);
    auto& slaveDeck  = getDeck(slaveIdx);

    const bool slaveInaudible = (slaveIdx == 0) ? (xf >= phaseSilentXf) : (xf <= -phaseSilentXf);

    const juce::uint32 s1 = deck1.getUserSeekSerial();
    const juce::uint32 s2 = deck2.getUserSeekSerial();
    if (s1 != lastUserSeek1 || s2 != lastUserSeek2)
    {
        lastUserSeek1 = s1;
        lastUserSeek2 = s2;
        if (phaseNudgeActiveFlag || std::abs(slaveDeck.getPitchBend()) > 1e-6f)
        {
            slaveDeck.setPitchBend(0.0f);
            phaseAppliedNudgeVal = 0.0f;
            phaseNudgeActiveFlag = false;
        }
        phaseAlignState = PhaseAlignState::Idle;
        phaseAlignArmedFlag = false;
        phaseAlignSeekCount = 0;
        phaseUserOverride.store(true);
        return;
    }

    if (!masterDeck.isPlaying() || !slaveDeck.isPlaying()) return;
    if (masterDeck.isScratching() || slaveDeck.isScratching()) return;
    if (masterDeck.isSeekPending() || slaveDeck.isSeekPending()) return;

    if (phaseNudgeActiveFlag)
    {
        const float pb = slaveDeck.getPitchBend();
        if (std::abs(pb - phaseAppliedNudgeVal) > phaseAbortNudgeTol)
        {
            slaveDeck.setPitchBend(0.0f);
            phaseAppliedNudgeVal = 0.0f;
            phaseNudgeActiveFlag = false;
            phaseAlignState = PhaseAlignState::Idle;
            phaseAlignArmedFlag = false;
            phaseAlignSeekCount = 0;
            return;
        }
    }

    const double beatInterval = deckBeatInterval(masterDeck);
    const double masterPhase  = deckMasterPhaseSeconds(masterDeck, beatInterval);
    double slaveFileBpm = 0.0;
    const double slavePhase   = deckSlavePhaseSeconds(slaveDeck, masterDeck, beatInterval, slaveFileBpm);
    const double error        = wrappedPhaseError(masterPhase, slavePhase, beatInterval);
    const double errorAbs     = std::abs(error);

    if (phaseAlignState == PhaseAlignState::Idle && phaseAlignArmedFlag == false
        && !phaseUserOverride.load())
    {
        if (errorAbs > phaseDriftRearmSec
            && !masterDeck.isPitchClamped() && !slaveDeck.isPitchClamped())
        {
            phaseAlignArmedFlag = true;
            phaseAlignState = PhaseAlignState::Settle;
            phaseAlignSettleBlocks = 0;
            phaseAlignSeekCount = 0;
        }
        else
        {
            return;
        }
    }

    if (phaseAlignState == PhaseAlignState::Settle)
    {
        if (phaseNudgeActiveFlag)
        {
            slaveDeck.setPitchBend(0.0f);
            phaseAppliedNudgeVal = 0.0f;
            phaseNudgeActiveFlag = false;
        }
        ++phaseAlignSettleBlocks;
        if (phaseAlignSettleBlocks >= phaseAlignSettleBlocksCount)
            phaseAlignState = PhaseAlignState::Measure;
        return;
    }

    if (phaseAlignState == PhaseAlignState::Measure)
    {
        if (errorAbs < phaseDeadbandSec)
        {
            if (phaseNudgeActiveFlag || std::abs(slaveDeck.getPitchBend()) > 1e-6f)
            {
                slaveDeck.setPitchBend(0.0f);
                phaseAppliedNudgeVal = 0.0f;
                phaseNudgeActiveFlag = false;
            }
            phaseAlignState = PhaseAlignState::Idle;
            phaseAlignArmedFlag = false;
            phaseAlignSeekCount = 0;
            return;
        }

        if (errorAbs > phaseReanchorSec && slaveInaudible
            && !masterDeck.isPitchClamped() && !slaveDeck.isPitchClamped())
        {
            if (phaseAlignSeekCount >= phaseAlignMaxSeeks)
            {
                if (phaseNudgeActiveFlag)
                {
                    slaveDeck.setPitchBend(0.0f);
                    phaseAppliedNudgeVal = 0.0f;
                    phaseNudgeActiveFlag = false;
                }
                phaseAlignState = PhaseAlignState::Idle;
                phaseAlignArmedFlag = false;
                phaseAlignSeekCount = 0;
                return;
            }
            if (phaseNudgeActiveFlag)
            {
                slaveDeck.setPitchBend(0.0f);
                phaseAppliedNudgeVal = 0.0f;
                phaseNudgeActiveFlag = false;
            }
            const double deltaReal = quantizedSeekDelta(error, beatInterval);
            if (deltaReal > 0.0)
            {
                const double scaleToFile = (slaveFileBpm > 0.0 && beatInterval > 0.0)
                                               ? ((60.0 / slaveFileBpm) / beatInterval)
                                               : 1.0;
                slaveDeck.seekRelative(deltaReal * scaleToFile, false);
            }
            ++phaseAlignSeekCount;
            phaseAlignState = PhaseAlignState::Settle;
            phaseAlignSettleBlocks = 0;
            return;
        }

        const float nudge = phaseNudgeFor(error, beatInterval, false);
        if (std::abs((double)nudge - (double)phaseAppliedNudgeVal) > 1e-7)
        {
            slaveDeck.setPitchBend(nudge);
            phaseAppliedNudgeVal = nudge;
        }
        phaseNudgeActiveFlag = std::abs((double)nudge) > 1e-7;
        return;
    }
}
