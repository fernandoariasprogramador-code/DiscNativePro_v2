#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

/**
 * Motor Spleeter 4-Stems sobre ONNX Runtime (CPU puro, 0 escritura a disco).
 * Ejecuta las 4 U-Net independientes (vocals, drums, bass, other) usando
 * el contrato exacto STFT (N_FFT=4096, HOP=1024, Hann periódica, PAD=3072) ->
 * máscara ratio suave con extensión de banda average -> iSTFT a 44100 Hz.
 */
class SpleeterStemEngine
{
public:
    enum class Variant
    {
        Auto = 0,     // elige la variante recomendada presente en disco
        WideFp16,     // *.wide.fp16.onnx (~78.7 MB total, F=1536)
        WideFp32      // *.wide.onnx (~157.3 MB total, F=1536)
    };

    static constexpr int kSampleRate = 44100;
    static constexpr int kNfft       = 4096;
    static constexpr int kHop        = 1024;
    static constexpr int kBins       = kNfft / 2 + 1; // 2049
    static constexpr int kPad        = kNfft - kHop;  // 3072
    static constexpr int kSplitFrames = 512;
    static constexpr int kSplitSamples = kSplitFrames * kHop; // 524288 (~11.89 s)
    static constexpr int kDefaultModelBins = 1536;

    static constexpr const char* stemName(int index) noexcept
    {
        switch (index)
        {
            case 0: return "vocals";
            case 1: return "drums";
            case 2: return "bass";
            case 3: return "other";
            default: return "";
        }
    }

    static juce::File modelsRootDir();
    static juce::File modelFileForStem(int stemIndex, Variant variant = Variant::Auto);
    static bool isModelSetAvailable(Variant variant = Variant::Auto);

    struct SplitResult
    {
        int splitIndex { 0 };
        int totalSplits { 0 };
        int totalSamples44 { 0 }; // muestras totales de la pista a 44.1 kHz
        int validStart { 0 };     // inicio del tramo actualizado [validStart, validEnd)
        int validEnd { 0 };       // fin exclusivo del tramo actualizado
        double inferenceMs { 0.0 };
        // Buffers enteros por stem [0=vocals, 1=drums, 2=bass, 3=other][ch 0..1]
        // con al menos [validStart, validEnd) ya escrito cuando el invocador es owner.
        const std::array<std::array<std::vector<float>, 2>, 4>* stemsFloat { nullptr };
    };

    struct SeparationStats
    {
        bool ok { false };
        Variant usedVariant { Variant::WideFp16 };
        double initMs { 0.0 };
        double decodeResampleMs { 0.0 };
        double inferenceMs { 0.0 };
        double totalMs { 0.0 };
        double durationSeconds { 0.0 };
        double xRealtime { 0.0 };
        double sumInvariantDb { 0.0 };
        double peakRamMB { 0.0 };
        int numSplits { 0 };
        std::array<double, 4> stemRms {};
        std::vector<double> splitTimesMs;
        juce::String error;
    };

    SpleeterStemEngine();
    ~SpleeterStemEngine();

    bool init(Variant variant = Variant::Auto, juce::String* errorOut = nullptr, int maxThreadsOverride = 0);
    bool isInitialised() const noexcept;
    void releaseSessions() noexcept;
    void shutdown() noexcept;

    Variant getActiveVariant() const noexcept;
    int getModelBins() const noexcept;
    int getThreadCount() const noexcept;
    juce::String getLastError() const;

    /**
     * Invariante STFT -> máscara trivial uniforme -> iSTFT en float32 sobre una
     * señal de prueba arbitraria. Debe arrojar < -110 dB sin sesiones ONNX.
     */
    static double measureRoundTripInvariantDb(const float* srcL, const float* srcR, int numSamples);

    using CancelFn = std::function<bool()>;
    using SplitCallback = std::function<void(int splitIndex, int totalSplits,
                                             int startSample, int endSample,
                                             const std::array<const float*, 4>& stemL,
                                             const std::array<const float*, 4>& stemR,
                                             int blockLen,
                                             double splitMs)>;

    /**
     * Separa la pista en RAM empezando por el split del cursor y publica bloques
     * exactos [blockStart .. blockEnd) sin escribir en disco.
     */
    SeparationStats separateTrackInMemory(
        const juce::File& audioFile,
        double cursorSeconds,
        const CancelFn& shouldCancel,
        const SplitCallback& onBlockReady,
        bool computeFullFloatOutputsForStats = false,
        std::array<std::array<std::vector<float>, 2>, 4>* optionalFullFloatOut = nullptr,
        const std::function<bool()>& shouldYieldDuringPlayback = {});

private:
    struct Impl;
    std::unique_ptr<Impl> impl;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SpleeterStemEngine)
};
