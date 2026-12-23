#include "SpleeterStemEngine.h"
#include "PerfMonitor.h"
#include "../audio/ProjectAudioFormats.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <onnxruntime_c_api.h>
#include <kiss_fft.h>
#include <kiss_fftr.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace
{
const OrtApi* ortApi()
{
    static const OrtApi* api = []
    {
        for (int v = ORT_API_VERSION; v >= 14; --v)
            if (auto* a = OrtGetApiBase()->GetApi((uint32_t) v))
                return a;
        return static_cast<const OrtApi*>(nullptr);
    }();
    return api;
}

#define SP_ORT_CHECK(call, errOut)                                                 \
    do                                                                             \
    {                                                                              \
        if (auto* st__ = (call))                                                   \
        {                                                                          \
            if ((errOut) != nullptr)                                               \
                *(errOut) = juce::String::fromUTF8(ortApi()->GetErrorMessage(st__)); \
            ortApi()->ReleaseStatus(st__);                                         \
            return false;                                                          \
        }                                                                          \
    } while (false)

juce::File appSupportSpleeterDir()
{
#if JUCE_MAC
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("Application Support/DiscNativePro/models/spleeter4");
#else
    return juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("DiscNativePro/models/spleeter4");
#endif
}

std::vector<float> buildPeriodicHann()
{
    std::vector<float> w(SpleeterStemEngine::kNfft, 0.0f);
    for (int i = 0; i < SpleeterStemEngine::kNfft; ++i)
    {
        w[(size_t) i] = static_cast<float>(
            0.5 * (1.0 - std::cos(2.0 * juce::MathConstants<double>::pi * (double) i
                                  / (double) SpleeterStemEngine::kNfft)));
    }
    return w;
}

juce::File resolveModelInDir(const juce::File& dir, int stemIndex, SpleeterStemEngine::Variant variant)
{
    const juce::String stem = SpleeterStemEngine::stemName(stemIndex);
    if (stem.isEmpty() || !dir.isDirectory())
        return {};

    auto check = [&](const juce::String& suffix) -> juce::File
    {
        const auto f = dir.getChildFile(stem + suffix);
        return f.existsAsFile() ? f : juce::File();
    };

    if (variant == SpleeterStemEngine::Variant::WideFp16)
        return check(".wide.fp16.onnx");
    if (variant == SpleeterStemEngine::Variant::WideFp32)
        return check(".wide.onnx");

    // Auto: preferir FP16 compacta (.wide.fp16.onnx) si están los 4 modelos;
    // si no, FP32 (.wide.onnx).
    if (auto f16 = check(".wide.fp16.onnx"); f16.existsAsFile())
        return f16;
    return check(".wide.onnx");
}

bool dirHasAllFour(const juce::File& dir, SpleeterStemEngine::Variant variant)
{
    if (!dir.isDirectory())
        return false;
    for (int s = 0; s < 4; ++s)
        if (!resolveModelInDir(dir, s, variant).existsAsFile())
            return false;
    return true;
}

#if JUCE_WINDOWS
struct CustomOrtWorkerThread
{
    std::thread thread;
};

OrtCustomThreadHandle ortCreateLowPriorityThread(void* /*options*/,
                                                 OrtThreadWorkerFn workerFn,
                                                 void* workerParam)
{
    auto* handle = new CustomOrtWorkerThread();
    handle->thread = std::thread([workerFn, workerParam]()
    {
        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        if (workerFn != nullptr)
            workerFn(workerParam);
    });
    return reinterpret_cast<OrtCustomThreadHandle>(handle);
}

void ortJoinLowPriorityThread(OrtCustomThreadHandle rawHandle)
{
    auto* handle = const_cast<CustomOrtWorkerThread*>(
        reinterpret_cast<const CustomOrtWorkerThread*>(rawHandle));
    if (handle != nullptr)
    {
        if (handle->thread.joinable())
            handle->thread.join();
        delete handle;
    }
}
#endif

} // namespace

struct SpleeterStemEngine::Impl
{
    OrtEnv* env { nullptr };
    OrtThreadingOptions* threadingOptions { nullptr };
    OrtSessionOptions* options { nullptr };
    std::array<OrtSession*, 4> sessions { nullptr, nullptr, nullptr, nullptr };
    OrtMemoryInfo* memInfo { nullptr };
    std::array<juce::String, 4> inNames { "x", "x", "x", "x" };
    std::array<juce::String, 4> outNames { "y", "y", "y", "y" };

    kiss_fftr_cfg fftCfg { nullptr };
    kiss_fftr_cfg ifftCfg { nullptr };
    std::vector<float> window;

    Variant activeVariant { Variant::WideFp16 };
    int modelBins { kDefaultModelBins };
    int intraThreads { 4 };
    mutable std::mutex telemetryMutex;
    juce::String lastError;

    void setError(const juce::String& e)
    {
        std::lock_guard<std::mutex> lk(telemetryMutex);
        lastError = e;
    }

    ~Impl() = default;
};

SpleeterStemEngine::SpleeterStemEngine() : impl(std::make_unique<Impl>())
{
    impl->window = buildPeriodicHann();
}

SpleeterStemEngine::~SpleeterStemEngine()
{
    shutdown();
}

juce::File SpleeterStemEngine::modelsRootDir()
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    auto bundleDir = exe.getParentDirectory().getParentDirectory().getChildFile("Resources/models/spleeter4");
    if (bundleDir.isDirectory())
        return bundleDir;

    auto exeDir = exe.getParentDirectory().getChildFile("models/spleeter4");
    if (exeDir.isDirectory())
        return exeDir;

   #if JUCE_LINUX
    auto shareDir = exe.getParentDirectory().getParentDirectory().getChildFile("share/DiscNativePro/models/spleeter4");
    if (shareDir.isDirectory())
        return shareDir;
   #endif

    return appSupportSpleeterDir();
}

juce::File SpleeterStemEngine::modelFileForStem(int stemIndex, Variant variant)
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const std::array<juce::File, 4> roots {
        exe.getParentDirectory().getParentDirectory().getChildFile("Resources/models/spleeter4"),
        exe.getParentDirectory().getChildFile("models/spleeter4"),
        exe.getParentDirectory().getParentDirectory().getChildFile("share/DiscNativePro/models/spleeter4"),
        appSupportSpleeterDir()
    };
    for (const auto& r : roots)
        if (auto f = resolveModelInDir(r, stemIndex, variant); f.existsAsFile())
            return f;
    return {};
}

bool SpleeterStemEngine::isModelSetAvailable(Variant variant)
{
    const auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    const std::array<juce::File, 4> roots {
        exe.getParentDirectory().getParentDirectory().getChildFile("Resources/models/spleeter4"),
        exe.getParentDirectory().getChildFile("models/spleeter4"),
        exe.getParentDirectory().getParentDirectory().getChildFile("share/DiscNativePro/models/spleeter4"),
        appSupportSpleeterDir()
    };
    for (const auto& r : roots)
    {
        if (variant == Variant::Auto)
        {
            if (dirHasAllFour(r, Variant::WideFp16) || dirHasAllFour(r, Variant::WideFp32))
                return true;
        }
        else if (dirHasAllFour(r, variant))
        {
            return true;
        }
    }
    return false;
}

bool SpleeterStemEngine::init(Variant variant, juce::String* errorOut, int maxThreadsOverride)
{
    if (isInitialised() && (variant == Variant::Auto || variant == impl->activeVariant)
        && (maxThreadsOverride <= 0 || impl->intraThreads == maxThreadsOverride))
        return true;

    releaseSessions();

    Variant chosen = variant;
    if (chosen == Variant::Auto)
    {
        // Elegir preferentemente FP16 si están los 4 archivos; si no, FP32.
        chosen = Variant::WideFp16;
        bool ok16 = true;
        for (int s = 0; s < 4; ++s)
            if (!modelFileForStem(s, Variant::WideFp16).existsAsFile())
                ok16 = false;
        if (!ok16)
            chosen = Variant::WideFp32;
    }

    std::array<juce::File, 4> files;
    for (int s = 0; s < 4; ++s)
    {
        files[(size_t) s] = modelFileForStem(s, chosen);
        if (!files[(size_t) s].existsAsFile())
        {
            const juce::String msg = "Falta modelo Spleeter (" + juce::String(stemName(s)) + ")";
            impl->setError(msg);
            if (errorOut != nullptr) *errorOut = msg;
            return false;
        }
    }

    auto* api = ortApi();
    if (api == nullptr)
    {
        const juce::String msg = "ONNX Runtime API no disponible";
        impl->setError(msg);
        if (errorOut != nullptr) *errorOut = msg;
        return false;
    }

    if (impl->fftCfg == nullptr)
        impl->fftCfg = kiss_fftr_alloc(kNfft, 0, nullptr, nullptr);
    if (impl->ifftCfg == nullptr)
        impl->ifftCfg = kiss_fftr_alloc(kNfft, 1, nullptr, nullptr);
    if (impl->fftCfg == nullptr || impl->ifftCfg == nullptr)
    {
        const juce::String msg = "No se pudo inicializar KissFFT (N_FFT=4096)";
        impl->setError(msg);
        if (errorOut != nullptr) *errorOut = msg;
        return false;
    }

    const int hw = (int) std::thread::hardware_concurrency();
    const int threads = (maxThreadsOverride > 0)
        ? std::clamp(maxThreadsOverride, 1, 8)
        : std::clamp(hw > 0 ? hw / 2 : 4, 4, 6);

    if (impl->env != nullptr && impl->intraThreads != threads)
    {
        api->ReleaseEnv(impl->env);
        impl->env = nullptr;
    }
    if (impl->threadingOptions != nullptr)
    {
        api->ReleaseThreadingOptions(impl->threadingOptions);
        impl->threadingOptions = nullptr;
    }

    if (impl->env == nullptr)
    {
        SP_ORT_CHECK(api->CreateThreadingOptions(&impl->threadingOptions), errorOut);
        (void) api->SetGlobalIntraOpNumThreads(impl->threadingOptions, threads);
        (void) api->SetGlobalInterOpNumThreads(impl->threadingOptions, 1);
        (void) api->SetGlobalSpinControl(impl->threadingOptions, 0);
        (void) api->SetGlobalDenormalAsZero(impl->threadingOptions);
       #if JUCE_WINDOWS
        (void) api->SetGlobalCustomCreateThreadFn(impl->threadingOptions, &ortCreateLowPriorityThread);
        (void) api->SetGlobalCustomJoinThreadFn(impl->threadingOptions, &ortJoinLowPriorityThread);
       #endif
        SP_ORT_CHECK(api->CreateEnvWithGlobalThreadPools(
            ORT_LOGGING_LEVEL_ERROR, "DiscNativeSpleeter", impl->threadingOptions, &impl->env), errorOut);
    }

    if (impl->options != nullptr)
    {
        api->ReleaseSessionOptions(impl->options);
        impl->options = nullptr;
    }
    SP_ORT_CHECK(api->CreateSessionOptions(&impl->options), errorOut);

    impl->intraThreads = threads;
    (void) api->DisablePerSessionThreads(impl->options);
    (void) api->SetSessionExecutionMode(impl->options, ORT_SEQUENTIAL);
    (void) api->SetIntraOpNumThreads(impl->options, threads);
    (void) api->SetInterOpNumThreads(impl->options, 1);
    (void) api->SetSessionGraphOptimizationLevel(impl->options, ORT_ENABLE_ALL);
    (void) api->DisableCpuMemArena(impl->options);
    (void) api->AddSessionConfigEntry(impl->options, "session.intra_op.allow_spinning", "0");
    (void) api->AddSessionConfigEntry(impl->options, "session.inter_op.allow_spinning", "0");

    if (impl->memInfo == nullptr)
        SP_ORT_CHECK(api->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &impl->memInfo), errorOut);

    OrtAllocator* allocator = nullptr;
    SP_ORT_CHECK(api->GetAllocatorWithDefaultOptions(&allocator), errorOut);

    for (int s = 0; s < 4; ++s)
    {
       #if JUCE_WINDOWS
        const juce::CharPointer_UTF16 wpath(files[(size_t) s].getFullPathName().toUTF16());
        auto* st = api->CreateSession(impl->env, reinterpret_cast<const ORTCHAR_T*>(wpath.getAddress()),
                                      impl->options, &impl->sessions[(size_t) s]);
       #else
        auto* st = api->CreateSession(impl->env,
                                      reinterpret_cast<const ORTCHAR_T*>(files[(size_t) s].getFullPathName().toUTF8().getAddress()),
                                      impl->options, &impl->sessions[(size_t) s]);
       #endif
        if (st != nullptr)
        {
            const auto err = juce::String::fromUTF8(api->GetErrorMessage(st));
            api->ReleaseStatus(st);
            impl->setError(err);
            if (errorOut != nullptr) *errorOut = err;
            releaseSessions();
            return false;
        }

        char* inName = nullptr;
        char* outName = nullptr;
        if (auto* stI = api->SessionGetInputName(impl->sessions[(size_t) s], 0, allocator, &inName))
        {
            api->ReleaseStatus(stI);
        }
        else if (inName != nullptr)
        {
            impl->inNames[(size_t) s] = juce::String::fromUTF8(inName);
            (void) allocator->Free(allocator, inName);
        }
        if (auto* stO = api->SessionGetOutputName(impl->sessions[(size_t) s], 0, allocator, &outName))
        {
            api->ReleaseStatus(stO);
        }
        else if (outName != nullptr)
        {
            impl->outNames[(size_t) s] = juce::String::fromUTF8(outName);
            (void) allocator->Free(allocator, outName);
        }
    }

    // Consultar dimensión F (1536 para .wide, o dinámico -> 1536 por defecto)
    impl->modelBins = kDefaultModelBins;
    OrtTypeInfo* tInfo = nullptr;
    if (api->SessionGetInputTypeInfo(impl->sessions[0], 0, &tInfo) == nullptr && tInfo != nullptr)
    {
        const OrtTensorTypeAndShapeInfo* shapeInfo = nullptr;
        if (api->CastTypeInfoToTensorInfo(tInfo, &shapeInfo) == nullptr && shapeInfo != nullptr)
        {
            size_t dims = 0;
            if (api->GetDimensionsCount(shapeInfo, &dims) == nullptr && dims == 4)
            {
                std::array<int64_t, 4> d {};
                if (api->GetDimensions(shapeInfo, d.data(), 4) == nullptr && d[3] > 0)
                    impl->modelBins = (int) d[3];
            }
        }
        api->ReleaseTypeInfo(tInfo);
    }

    impl->activeVariant = chosen;
    impl->setError({});
    return true;
}

bool SpleeterStemEngine::isInitialised() const noexcept
{
    for (auto* s : impl->sessions)
        if (s == nullptr)
            return false;
    return impl->fftCfg != nullptr && impl->ifftCfg != nullptr;
}

void SpleeterStemEngine::releaseSessions() noexcept
{
    auto* api = ortApi();
    if (api != nullptr)
    {
        for (auto*& s : impl->sessions)
        {
            if (s != nullptr)
            {
                api->ReleaseSession(s);
                s = nullptr;
            }
        }
        if (impl->options != nullptr)
        {
            api->ReleaseSessionOptions(impl->options);
            impl->options = nullptr;
        }
    }
}

void SpleeterStemEngine::shutdown() noexcept
{
    releaseSessions();
    auto* api = ortApi();
    if (api != nullptr)
    {
        if (impl->memInfo != nullptr)
        {
            api->ReleaseMemoryInfo(impl->memInfo);
            impl->memInfo = nullptr;
        }
        if (impl->env != nullptr)
        {
            api->ReleaseEnv(impl->env);
            impl->env = nullptr;
        }
        if (impl->threadingOptions != nullptr)
        {
            api->ReleaseThreadingOptions(impl->threadingOptions);
            impl->threadingOptions = nullptr;
        }
    }
    if (impl->fftCfg != nullptr) { kiss_fft_free(impl->fftCfg); impl->fftCfg = nullptr; }
    if (impl->ifftCfg != nullptr) { kiss_fft_free(impl->ifftCfg); impl->ifftCfg = nullptr; }
}

SpleeterStemEngine::Variant SpleeterStemEngine::getActiveVariant() const noexcept
{
    return impl->activeVariant;
}

int SpleeterStemEngine::getModelBins() const noexcept
{
    return impl->modelBins;
}

int SpleeterStemEngine::getThreadCount() const noexcept
{
    return impl->intraThreads;
}

juce::String SpleeterStemEngine::getLastError() const
{
    std::lock_guard<std::mutex> lk(impl->telemetryMutex);
    return impl->lastError;
}

double SpleeterStemEngine::measureRoundTripInvariantDb(const float* srcL, const float* srcR, int numSamples)
{
    if (srcL == nullptr || srcR == nullptr || numSamples <= 0)
        return 0.0;

    auto fwd = kiss_fftr_alloc(kNfft, 0, nullptr, nullptr);
    auto inv = kiss_fftr_alloc(kNfft, 1, nullptr, nullptr);
    const auto win = buildPeriodicHann();

    const int nFrames = (kPad + numSamples + kHop - 1) / kHop;
    const int paddedLen = (nFrames - 1) * kHop + kNfft;

    std::vector<float> padCh[2];
    padCh[0].assign((size_t) paddedLen, 0.0f);
    padCh[1].assign((size_t) paddedLen, 0.0f);
    std::memcpy(padCh[0].data() + kPad, srcL, sizeof(float) * (size_t) numSamples);
    std::memcpy(padCh[1].data() + kPad, srcR, sizeof(float) * (size_t) numSamples);

    std::vector<float> frameTime(kNfft, 0.0f);
    std::vector<kiss_fft_cpx> spec(kBins);
    std::vector<kiss_fft_cpx> stemSpec(kBins);

    std::vector<float> outStems[4][2];
    for (auto& st : outStems)
        for (auto& c : st)
            c.assign((size_t) paddedLen, 0.0f);
    std::vector<float> wsum((size_t) paddedLen, 0.0f);

    // Simula magnitudes sintéticas arbitrarias por stem para ejercitar exactamente la
    // máscara ratio suave y extensión average antes del iSTFT.
    std::array<float, 4> fakeGain { 0.42f, 0.28f, 0.19f, 0.33f };
    for (int f = 0; f < nFrames; ++f)
    {
        const int base = f * kHop;
        for (int c = 0; c < 2; ++c)
        {
            for (int i = 0; i < kNfft; ++i)
                frameTime[(size_t) i] = padCh[c][(size_t) (base + i)] * win[(size_t) i];
            kiss_fftr(fwd, frameTime.data(), spec.data());

            std::array<std::vector<float>, 4> masks;
            for (int s = 0; s < 4; ++s)
                masks[(size_t) s].assign(kBins, 0.0f);

            std::array<float, 4> avgMask { 0.0f, 0.0f, 0.0f, 0.0f };
            for (int k = 0; k < kDefaultModelBins; ++k)
            {
                const float mag = std::hypot(spec[(size_t) k].r, spec[(size_t) k].i);
                float denom = 1.0e-10f;
                float e2[4];
                for (int s = 0; s < 4; ++s)
                {
                    const float e = mag * fakeGain[(size_t) s];
                    e2[s] = e * e;
                    denom += e2[s];
                }
                const float invD = 1.0f / denom;
                for (int s = 0; s < 4; ++s)
                {
                    const float m = (e2[s] + 0.25e-10f) * invD;
                    masks[(size_t) s][(size_t) k] = m;
                    avgMask[(size_t) s] += m;
                }
            }
            for (int s = 0; s < 4; ++s)
            {
                const float a = avgMask[(size_t) s] / (float) kDefaultModelBins;
                for (int k = kDefaultModelBins; k < kBins; ++k)
                    masks[(size_t) s][(size_t) k] = a;
            }

            constexpr float invNfft = 1.0f / (float) kNfft;
            for (int s = 0; s < 4; ++s)
            {
                for (int k = 0; k < kBins; ++k)
                {
                    const float m = masks[(size_t) s][(size_t) k];
                    stemSpec[(size_t) k].r = spec[(size_t) k].r * m;
                    stemSpec[(size_t) k].i = spec[(size_t) k].i * m;
                }
                kiss_fftri(inv, stemSpec.data(), frameTime.data());
                auto& dst = outStems[s][c];
                for (int i = 0; i < kNfft; ++i)
                    dst[(size_t) (base + i)] += (frameTime[(size_t) i] * invNfft) * win[(size_t) i];
            }
        }
        for (int i = 0; i < kNfft; ++i)
            wsum[(size_t) (base + i)] += win[(size_t) i] * win[(size_t) i];
    }

    double errSum = 0.0;
    double refSum = 0.0;
    for (int n = 0; n < numSamples; ++n)
    {
        const int p = kPad + n;
        const float ws = wsum[(size_t) p];
        const float invW = ws > 1.0e-8f ? 1.0f / ws : 0.0f;
        for (int c = 0; c < 2; ++c)
        {
            const float ref = (c == 0) ? srcL[n] : srcR[n];
            const float sumS = (outStems[0][c][(size_t) p] + outStems[1][c][(size_t) p]
                              + outStems[2][c][(size_t) p] + outStems[3][c][(size_t) p]) * invW;
            const double d = (double) sumS - (double) ref;
            errSum += d * d;
            refSum += (double) ref * (double) ref;
        }
    }

    kiss_fft_free(fwd);
    kiss_fft_free(inv);
    if (refSum <= 1.0e-20)
        return 0.0;
    return 10.0 * std::log10(std::max(1.0e-30, errSum / (2.0 * (double) numSamples))
                              / (refSum / (2.0 * (double) numSamples)));
}

SpleeterStemEngine::SeparationStats SpleeterStemEngine::separateTrackInMemory(
    const juce::File& audioFile,
    double cursorSeconds,
    const CancelFn& shouldCancel,
    const SplitCallback& onBlockReady,
    bool computeFullFloatOutputsForStats,
    std::array<std::array<std::vector<float>, 2>, 4>* optionalFullFloatOut,
    const std::function<bool()>& shouldYieldDuringPlayback)
{
    SeparationStats stats;
    stats.usedVariant = impl->activeVariant;
    const auto tTotal0 = juce::Time::getMillisecondCounterHiRes();

    auto cancelled = [&]() -> bool
    {
        return shouldCancel && shouldCancel();
    };

    if (!isInitialised())
    {
        const auto ti0 = juce::Time::getMillisecondCounterHiRes();
        juce::String err;
        if (!init(Variant::Auto, &err))
        {
            stats.error = err;
            return stats;
        }
        stats.initMs = juce::Time::getMillisecondCounterHiRes() - ti0;
        stats.usedVariant = impl->activeVariant;
    }

    if (cancelled())
    {
        stats.error = "cancelled";
        return stats;
    }

    // 1. Decodificar secuencialmente en bloques y resamplear a 44100 Hz estéreo 100 % en RAM.
    const auto td0 = juce::Time::getMillisecondCounterHiRes();
    juce::AudioFormatManager fmt;
    ProjectAudioFormats::registerAll(fmt);
    std::unique_ptr<juce::AudioFormatReader> reader(fmt.createReaderFor(audioFile));
    if (reader == nullptr)
    {
        stats.error = "reader==nullptr (" + audioFile.getFileName() + ", ext=" + audioFile.getFileExtension()
                    + ", size=" + juce::String(audioFile.getSize()) + ")";
        return stats;
    }

    const juce::String fmtName = reader->getFormatName();
    const double srcRate = reader->sampleRate;
    const unsigned int srcChans = reader->numChannels;
    const juce::int64 rawLen = reader->lengthInSamples;
    if (srcRate <= 0.0 || srcChans == 0 || rawLen <= 0)
    {
        stats.error = "invalid_header (" + audioFile.getFileName() + ", fmt=" + fmtName
                    + ", sr=" + juce::String(srcRate, 1) + ", ch=" + juce::String((int) srcChans)
                    + ", len=" + juce::String(rawLen) + ")";
        return stats;
    }

    const juce::int64 maxSrcCap = (juce::int64) std::llround(srcRate * 900.0) + 8192;
    const juce::int64 srcFrames = std::min(rawLen, maxSrcCap);
    std::vector<float> mixCh[2];
    {
        juce::AudioBuffer<float> src(2, (int) (srcFrames + 16));
        src.clear();

        constexpr int kReadChunk = 4096;
        constexpr int kSubChunk = 512;
        juce::AudioBuffer<float> chunkBuf(2, kReadChunk);
        const bool hasRight = (srcChans > 1);

        juce::int64 actualDecoded = 0;
        juce::int64 firstFailPos = -1;
        int firstFailLen = 0;

        for (juce::int64 pos = 0; pos < srcFrames; pos += kReadChunk)
        {
            if (cancelled())
            {
                stats.error = "cancelled";
                return stats;
            }

            const int toRead = (int) std::min<juce::int64>(kReadChunk, srcFrames - pos);
            chunkBuf.clear(0, toRead);
            if (reader->read(&chunkBuf, 0, toRead, pos, true, hasRight))
            {
                const float* rd0 = chunkBuf.getReadPointer(0);
                const float* rd1 = hasRight ? chunkBuf.getReadPointer(1) : rd0;
                std::memcpy(src.getWritePointer(0, (int) pos), rd0, sizeof(float) * (size_t) toRead);
                std::memcpy(src.getWritePointer(1, (int) pos), rd1, sizeof(float) * (size_t) toRead);
                actualDecoded = pos + toRead;
            }
            else
            {
                // Tolerante en colas VBR MP3 / M4A donde lengthInSamples supera el EOF real:
                // rescatar sub-bloques secuenciales y rellenar el sobrante con silencio.
                for (int subOff = 0; subOff < toRead; subOff += kSubChunk)
                {
                    const int subRead = std::min(kSubChunk, toRead - subOff);
                    const juce::int64 subPos = pos + subOff;
                    chunkBuf.clear(0, subRead);
                    if (reader->read(&chunkBuf, 0, subRead, subPos, true, hasRight))
                    {
                        const float* rd0 = chunkBuf.getReadPointer(0);
                        const float* rd1 = hasRight ? chunkBuf.getReadPointer(1) : rd0;
                        std::memcpy(src.getWritePointer(0, (int) subPos), rd0, sizeof(float) * (size_t) subRead);
                        std::memcpy(src.getWritePointer(1, (int) subPos), rd1, sizeof(float) * (size_t) subRead);
                        actualDecoded = subPos + subRead;
                    }
                    else if (firstFailPos < 0)
                    {
                        firstFailPos = subPos;
                        firstFailLen = subRead;
                    }
                }
            }
        }
        reader.reset();

        if (actualDecoded <= 0)
        {
            stats.error = "read_zero_samples (" + audioFile.getFileName() + ", ext=" + audioFile.getFileExtension()
                        + ", fmt=" + fmtName + ", sr=" + juce::String(srcRate, 1)
                        + ", ch=" + juce::String((int) srcChans) + ", len=" + juce::String(rawLen)
                        + ", failPos=" + juce::String(firstFailPos) + ", failLen=" + juce::String(firstFailLen) + ")";
            return stats;
        }

        const double ratio = srcRate / (double) kSampleRate;
        if (std::abs(ratio - 1.0) < 1.0e-9)
        {
            for (int c = 0; c < 2; ++c)
            {
                const float* rd = src.getReadPointer(c);
                mixCh[c].assign(rd, rd + (size_t) srcFrames);
            }
        }
        else
        {
            const juce::int64 outFrames = (juce::int64) std::ceil((double) srcFrames * (double) kSampleRate / srcRate);
            for (int c = 0; c < 2; ++c)
            {
                juce::LagrangeInterpolator interp;
                mixCh[c].resize((size_t) outFrames, 0.0f);
                interp.process(ratio, src.getReadPointer(c), mixCh[c].data(), (int) outFrames);
            }
        }
    }
    stats.decodeResampleMs = juce::Time::getMillisecondCounterHiRes() - td0;

    const int numSamples = (int) mixCh[0].size();
    if (numSamples <= 0)
    {
        stats.error = "Pista vacía";
        return stats;
    }
    stats.durationSeconds = (double) numSamples / (double) kSampleRate;

    // 2. Padding Spleeter exacto: PAD = 3072, nFrames = ceil((PAD + numSamples) / HOP)
    const int nFrames = (kPad + numSamples + kHop - 1) / kHop;
    const int paddedLen = (nFrames - 1) * kHop + kNfft;
    const int numSplits = (nFrames + kSplitFrames - 1) / kSplitFrames;
    stats.numSplits = numSplits;
    stats.splitTimesMs.assign((size_t) numSplits, 0.0);

    // Orden desde t = 0 (0, 1, 2, ...). Si el cursor ya está en split > 0,
    // procesar ese split primero para cubrir el instante actual y luego completar 0 -> fin.
    const int cursorSample = std::clamp((int) std::llround(std::max(0.0, cursorSeconds) * (double) kSampleRate),
                                        0, std::max(0, numSamples - 1));
    const int cursorSplit = std::clamp(cursorSample / kSplitSamples, 0, std::max(0, numSplits - 1));
    std::vector<int> splitOrder;
    splitOrder.reserve((size_t) numSplits);
    if (numSplits > 0)
    {
        splitOrder.push_back(cursorSplit);
        for (int s = 0; s < numSplits; ++s)
        {
            if (s != cursorSplit)
                splitOrder.push_back(s);
        }
    }

    const int F = impl->modelBins;
    const size_t tensorElems = (size_t) 2 * 1 * (size_t) kSplitFrames * (size_t) F;
    const std::array<int64_t, 4> dims { 2, 1, kSplitFrames, F };
    std::vector<float> xMag(tensorElems, 0.0f);
    std::array<std::vector<float>, 4> yMag;
    for (auto& y : yMag)
        y.resize(tensorElems, 0.0f);

    std::vector<float> frameTime(kNfft, 0.0f);
    std::vector<kiss_fft_cpx> splitStft((size_t) 2 * (size_t) kSplitFrames * (size_t) kBins);
    std::vector<kiss_fft_cpx> maskedSpec(kBins);

    constexpr int splitOutCap = kSplitSamples + kNfft; // (512 - 1)*1024 + 4096 = 527360
    std::array<std::array<std::vector<float>, 2>, 4> splitAccum;
    for (auto& s : splitAccum)
        for (auto& c : s)
            c.assign((size_t) splitOutCap, 0.0f);
    std::vector<float> splitWsum((size_t) splitOutCap, 0.0f);

    // Colas/cabezas sin normalizar de 3072 muestras entre splits adyacentes (96 KB por borde)
    // para garantizar equivalencia exacta (< -110 dB) incluso procesando fuera de orden.
    struct EdgeBuffer
    {
        bool ready { false };
        std::array<std::array<std::vector<float>, 2>, 4> unnorm;
        std::vector<float> wsum;
    };
    std::vector<EdgeBuffer> splitHeads((size_t) numSplits);
    std::vector<EdgeBuffer> splitTails((size_t) numSplits);

    std::array<std::array<std::vector<float>, 2>, 4> localFullFloat;
    auto* fullTarget = optionalFullFloatOut != nullptr ? optionalFullFloatOut
                     : (computeFullFloatOutputsForStats ? &localFullFloat : nullptr);
    if (fullTarget != nullptr)
    {
        for (int s = 0; s < 4; ++s)
            for (int c = 0; c < 2; ++c)
                (*fullTarget)[(size_t) s][(size_t) c].assign((size_t) numSamples, 0.0f);
    }

    auto readPadded = [&](int ch, int padIdx) noexcept -> float
    {
        const int srcIdx = padIdx - kPad;
        if (srcIdx >= 0 && srcIdx < numSamples)
            return mixCh[ch][(size_t) srcIdx];
        return 0.0f;
    };

    auto* api = ortApi();
    double peakRam = PerfMonitor::readProcessMemoryMB();

    std::array<std::vector<float>, 2> blockOut[4];
    for (int s = 0; s < 4; ++s)
        for (int c = 0; c < 2; ++c)
            blockOut[s][c].resize((size_t) kSplitSamples);
    std::vector<float> edgeTmp((size_t) kPad);

    const auto tInf0 = juce::Time::getMillisecondCounterHiRes();

    for (const int sIdx : splitOrder)
    {
        if (cancelled())
        {
            stats.error = "cancelled";
            return stats;
        }

        const auto ts0 = juce::Time::getMillisecondCounterHiRes();
        const int fStart = sIdx * kSplitFrames;
        const int validFrames = std::min(kSplitFrames, nFrames - fStart);

        std::fill(xMag.begin(), xMag.end(), 0.0f);
        for (int c = 0; c < 2; ++c)
        {
            for (int f = 0; f < validFrames; ++f)
            {
                const int base = (fStart + f) * kHop;
                for (int i = 0; i < kNfft; ++i)
                    frameTime[(size_t) i] = readPadded(c, base + i) * impl->window[(size_t) i];

                auto* dstSpec = &splitStft[((size_t) c * (size_t) kSplitFrames + (size_t) f) * (size_t) kBins];
                kiss_fftr(impl->fftCfg, frameTime.data(), dstSpec);

                float* dstMag = &xMag[((size_t) c * (size_t) kSplitFrames + (size_t) f) * (size_t) F];
                for (int k = 0; k < F; ++k)
                    dstMag[k] = std::hypot(dstSpec[k].r, dstSpec[k].i);
            }
        }

        // Ejecutar los 4 U-Nets independientes con num_splits = 1 ([2, 1, 512, F]).
        OrtValue* inVal = nullptr;
        if (auto* stT = api->CreateTensorWithDataAsOrtValue(
                impl->memInfo, xMag.data(), xMag.size() * sizeof(float),
                dims.data(), 4, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &inVal))
        {
            stats.error = juce::String::fromUTF8(api->GetErrorMessage(stT));
            api->ReleaseStatus(stT);
            return stats;
        }

        for (int s = 0; s < 4; ++s)
        {
            if (cancelled())
            {
                api->ReleaseValue(inVal);
                stats.error = "cancelled";
                return stats;
            }
            const char* inArr[]  = { impl->inNames[(size_t) s].toRawUTF8() };
            const char* outArr[] = { impl->outNames[(size_t) s].toRawUTF8() };
            OrtValue* outVal = nullptr;
            if (auto* stR = api->Run(impl->sessions[(size_t) s], nullptr, inArr,
                                     (const OrtValue* const*) &inVal, 1, outArr, 1, &outVal))
            {
                stats.error = juce::String::fromUTF8(api->GetErrorMessage(stR));
                api->ReleaseStatus(stR);
                api->ReleaseValue(inVal);
                return stats;
            }
            float* outPtr = nullptr;
            if (auto* stD = api->GetTensorMutableData(outVal, (void**) &outPtr))
            {
                stats.error = juce::String::fromUTF8(api->GetErrorMessage(stD));
                api->ReleaseStatus(stD);
                api->ReleaseValue(outVal);
                api->ReleaseValue(inVal);
                return stats;
            }
            std::memcpy(yMag[(size_t) s].data(), outPtr, tensorElems * sizeof(float));
            api->ReleaseValue(outVal);
        }
        api->ReleaseValue(inVal);

        // Máscara ratio suave + extensión average (bins F..2048) + iSTFT
        for (int s = 0; s < 4; ++s)
            for (int c = 0; c < 2; ++c)
                std::fill(splitAccum[(size_t) s][(size_t) c].begin(),
                          splitAccum[(size_t) s][(size_t) c].end(), 0.0f);
        std::fill(splitWsum.begin(), splitWsum.end(), 0.0f);

        constexpr float invNfft = 1.0f / (float) kNfft;
        std::vector<float> frameMask(kBins, 0.0f);

        for (int c = 0; c < 2; ++c)
        {
            for (int f = 0; f < validFrames; ++f)
            {
                const size_t magOff = ((size_t) c * (size_t) kSplitFrames + (size_t) f) * (size_t) F;
                const auto* srcSpec = &splitStft[((size_t) c * (size_t) kSplitFrames + (size_t) f) * (size_t) kBins];

                // Precalcular suma de cuadrados + 1e-10 para la máscara ratio suave.
                std::vector<float> denom((size_t) F, 1.0e-10f);
                for (int s = 0; s < 4; ++s)
                {
                    const float* ys = yMag[(size_t) s].data() + magOff;
                    for (int k = 0; k < F; ++k)
                        denom[(size_t) k] += ys[k] * ys[k];
                }

                for (int s = 0; s < 4; ++s)
                {
                    const float* ys = yMag[(size_t) s].data() + magOff;
                    double avgAcc = 0.0;
                    for (int k = 0; k < F; ++k)
                    {
                        const float m = (ys[k] * ys[k] + 0.25e-10f) / denom[(size_t) k];
                        frameMask[(size_t) k] = m;
                        avgAcc += (double) m;
                    }
                    const float avgM = (float) (avgAcc / (double) F);
                    for (int k = F; k < kBins; ++k)
                        frameMask[(size_t) k] = avgM;

                    for (int k = 0; k < kBins; ++k)
                    {
                        const float m = frameMask[(size_t) k];
                        maskedSpec[(size_t) k].r = srcSpec[k].r * m;
                        maskedSpec[(size_t) k].i = srcSpec[k].i * m;
                    }
                    kiss_fftri(impl->ifftCfg, maskedSpec.data(), frameTime.data());
                    auto& dstAcc = splitAccum[(size_t) s][(size_t) c];
                    const int localBase = f * kHop;
                    for (int i = 0; i < kNfft; ++i)
                        dstAcc[(size_t) (localBase + i)] += (frameTime[(size_t) i] * invNfft) * impl->window[(size_t) i];
                }
            }
        }

        for (int f = 0; f < validFrames; ++f)
        {
            const int localBase = f * kHop;
            for (int i = 0; i < kNfft; ++i)
                splitWsum[(size_t) (localBase + i)] += impl->window[(size_t) i] * impl->window[(size_t) i];
        }

        // En el dominio audio-pista (0-based, restando PAD = 3072):
        // - split sIdx escribe en splitAccum desde padLocal = sIdx * 524288
        // - El bloque de audio [sIdx*524288 - 3072 .. sIdx*524288) solapa con sIdx-1
        // - El tramo [sIdx*524288 .. (sIdx+1)*524288 - 3072) es 100% propio de sIdx (wsum=1.5)
        // - El tramo [(sIdx+1)*524288 - 3072 .. (sIdx+1)*524288) solapa con sIdx+1 (cola de sIdx)
        const int blockStart = sIdx * kSplitSamples;
        const int blockEnd   = std::min(numSamples, (sIdx + 1) * kSplitSamples);
        const int blockLen   = std::max(0, blockEnd - blockStart);

        // Guardar cabeza [0 .. 3072) en splitAccum (audio [blockStart - 3072 .. blockStart))
        if (sIdx > 0)
        {
            auto& hb = splitHeads[(size_t) sIdx];
            hb.wsum.assign(splitWsum.begin(), splitWsum.begin() + kPad);
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    hb.unnorm[(size_t) s][(size_t) c].assign(
                        splitAccum[(size_t) s][(size_t) c].begin(),
                        splitAccum[(size_t) s][(size_t) c].begin() + kPad);
            hb.ready = true;
        }

        // Guardar cola [524288 .. 524288 + 3072) en splitAccum (audio [(sIdx+1)*524288 - 3072 .. (sIdx+1)*524288))
        if (sIdx + 1 < numSplits)
        {
            auto& tb = splitTails[(size_t) sIdx];
            tb.wsum.assign(splitWsum.begin() + kSplitSamples,
                           splitWsum.begin() + kSplitSamples + kPad);
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    tb.unnorm[(size_t) s][(size_t) c].assign(
                        splitAccum[(size_t) s][(size_t) c].begin() + kSplitSamples,
                        splitAccum[(size_t) s][(size_t) c].begin() + kSplitSamples + kPad);
            tb.ready = true;
        }

        // Extraer bloque propio [blockStart .. blockEnd)
        for (int n = 0; n < blockLen; ++n)
        {
            const int accIdx = kPad + n;
            const float ws = splitWsum[(size_t) accIdx];
            const float invW = (ws > 1.0e-8f) ? (1.0f / ws) : 0.0f;
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    blockOut[s][c][(size_t) n] = splitAccum[(size_t) s][(size_t) c][(size_t) accIdx] * invW;
        }

        if (fullTarget != nullptr && blockLen > 0)
        {
            for (int s = 0; s < 4; ++s)
                for (int c = 0; c < 2; ++c)
                    std::memcpy((*fullTarget)[(size_t) s][(size_t) c].data() + blockStart,
                                blockOut[s][c].data(), sizeof(float) * (size_t) blockLen);
        }

        const double splitMs = juce::Time::getMillisecondCounterHiRes() - ts0;
        stats.splitTimesMs[(size_t) sIdx] = splitMs;

        if (onBlockReady && blockLen > 0)
        {
            const std::array<const float*, 4> ptrL { blockOut[0][0].data(), blockOut[1][0].data(), blockOut[2][0].data(), blockOut[3][0].data() };
            const std::array<const float*, 4> ptrR { blockOut[0][1].data(), blockOut[1][1].data(), blockOut[2][1].data(), blockOut[3][1].data() };
            onBlockReady(sIdx, numSplits, blockStart, blockEnd, ptrL, ptrR, blockLen, splitMs);
        }

        // Resolver bordes adyacentes completados exactamente (sumando cola del previo + cabeza del siguiente)
        auto commitBoundary = [&](int leftIdx, int rightIdx)
        {
            if (leftIdx < 0 || rightIdx >= numSplits)
                return;
            const auto& tb = splitTails[(size_t) leftIdx];
            const auto& hb = splitHeads[(size_t) rightIdx];
            if (!tb.ready || !hb.ready)
                return;

            const int bStart = rightIdx * kSplitSamples - kPad;
            const int bEnd   = std::min(numSamples, rightIdx * kSplitSamples);
            const int bLen   = std::max(0, bEnd - bStart);
            if (bLen <= 0)
                return;

            for (int s = 0; s < 4; ++s)
            {
                for (int c = 0; c < 2; ++c)
                {
                    for (int n = 0; n < bLen; ++n)
                    {
                        const float ws = tb.wsum[(size_t) n] + hb.wsum[(size_t) n];
                        const float invW = (ws > 1.0e-8f) ? (1.0f / ws) : 0.0f;
                        blockOut[s][c][(size_t) n] = (tb.unnorm[(size_t) s][(size_t) c][(size_t) n]
                                                    + hb.unnorm[(size_t) s][(size_t) c][(size_t) n]) * invW;
                    }
                    if (fullTarget != nullptr)
                        std::memcpy((*fullTarget)[(size_t) s][(size_t) c].data() + bStart,
                                    blockOut[s][c].data(), sizeof(float) * (size_t) bLen);
                }
            }
            if (onBlockReady)
            {
                const std::array<const float*, 4> ptrL { blockOut[0][0].data(), blockOut[1][0].data(), blockOut[2][0].data(), blockOut[3][0].data() };
                const std::array<const float*, 4> ptrR { blockOut[0][1].data(), blockOut[1][1].data(), blockOut[2][1].data(), blockOut[3][1].data() };
                onBlockReady(leftIdx, numSplits, bStart, bEnd, ptrL, ptrR, bLen, 0.0);
            }
        };

        commitBoundary(sIdx - 1, sIdx);
        commitBoundary(sIdx, sIdx + 1);

        peakRam = std::max(peakRam, PerfMonitor::readProcessMemoryMB());

        // Ceder brevemente entre splits mientras un deck reproduce para evitar contención
        // de caché/CPU frente al hilo de audio RT y al Message Thread (UI 30/60 Hz).
        if (shouldYieldDuringPlayback && shouldYieldDuringPlayback() && !cancelled())
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
    }

    stats.inferenceMs = juce::Time::getMillisecondCounterHiRes() - tInf0;
    stats.totalMs = juce::Time::getMillisecondCounterHiRes() - tTotal0;
    stats.xRealtime = (stats.totalMs > 0.0) ? ((stats.durationSeconds * 1000.0) / stats.totalMs) : 0.0;
    stats.peakRamMB = peakRam;

    if (fullTarget != nullptr)
    {
        double errSum = 0.0;
        double refSum = 0.0;
        std::array<double, 4> stSum { 0.0, 0.0, 0.0, 0.0 };
        for (int n = 0; n < numSamples; ++n)
        {
            for (int c = 0; c < 2; ++c)
            {
                const double s0 = (*fullTarget)[0][(size_t) c][(size_t) n];
                const double s1 = (*fullTarget)[1][(size_t) c][(size_t) n];
                const double s2 = (*fullTarget)[2][(size_t) c][(size_t) n];
                const double s3 = (*fullTarget)[3][(size_t) c][(size_t) n];
                stSum[0] += s0 * s0;
                stSum[1] += s1 * s1;
                stSum[2] += s2 * s2;
                stSum[3] += s3 * s3;
                const double mix = mixCh[c][(size_t) n];
                const double d = (s0 + s1 + s2 + s3) - mix;
                errSum += d * d;
                refSum += mix * mix;
            }
        }
        const double denom = 2.0 * (double) numSamples;
        for (int s = 0; s < 4; ++s)
            stats.stemRms[(size_t) s] = std::sqrt(stSum[(size_t) s] / denom);
        if (refSum > 1.0e-20)
        {
            stats.sumInvariantDb = 10.0 * std::log10(std::max(1.0e-30, (errSum / denom) / (refSum / denom)));
        }
    }

    stats.ok = true;
    juce::ignoreUnused(paddedLen, edgeTmp);
    return stats;
}
