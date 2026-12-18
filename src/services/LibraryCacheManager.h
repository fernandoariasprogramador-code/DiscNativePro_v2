#pragma once

#include "CachedTrackMetadata.h"
#include <juce_core/juce_core.h>
#include <array>
#include <unordered_map>
#include <mutex>
#include <vector>
#include <atomic>
#include <memory>

class LibraryCacheManager
{
public:
    static LibraryCacheManager& getInstance();

    bool getTrack(const juce::File& file, CachedTrackMetadata& outMeta);
    bool findTrackByYoutubeVideoId(const juce::String& videoId, juce::File& outFile, CachedTrackMetadata* outMeta = nullptr);
    void storeTrack(const juce::File& file, const CachedTrackMetadata& meta, bool autoSave = false);
    void updateBpmAndKey(const juce::File& file, double bpm, const juce::String& key, double duration = 0.0);
    void updateBeatAnalysis(const juce::File& file, double bpm, double firstBeatOffset,
                            int beatDetectorVer, double duration = 0.0);
    void updateGrid(const juce::File& file, double gridBpm, double gridFirstBeatOffset);
    void updateSections(const juce::File& file, const std::vector<TrackSection>& sections,
                        double bpm, double firstBeatOffset);
    void updateKeySections(const juce::File& file, const std::vector<KeySectionResult>& keySections);
    // F3: la versión la aporta DeckPlayer (este módulo no conoce su constante).
    void updateVocalActivity(const juce::File& file, const std::vector<float>& activity, int version);
    // F6: preset Magic Cues + switch por pista (la versión la aporta DeckPlayer).
    void updateAutoCues(const juce::File& file, const std::array<double, 8>& cues,
                        int version, bool magicOn);
    // Auto-DJ: persistencia de análisis estructural (TrackStructureAnalyzer).
    void updateTrackStructureAnalysis(const juce::File& file, const TrackStructureResult& result, double duration = 0.0);
    // Persistencia inmediata (atómica) del override manual o restablecimiento automático del punto AI MIX.
    void updateManualMixOut(const juce::File& file, bool isManualOverride, double manualMixOutSeconds, double duration = 0.0);
    void updateHotCues(const juce::File& file, const std::array<double, 8>& hotCues);
    // Valoración por canción: 0–5, persistida de inmediato (no se invalida por modTime/size).
    int getRating(const juce::File& file);
    void updateRating(const juce::File& file, int rating);
    void updateStemsStatus(const juce::File& file, const juce::String& status, const juce::String& dir);
    juce::String getStemsStatus(const juce::File& file); // "none"/"processing"/"ready" ("" = sin entrada)
    bool hasStemsJobInProgress(); // algún track con separación en curso

    void loadCache();
    void saveCache();
    void setCacheFileOverrideForTests(const juce::File& file);

    size_t getCachedCount();
    // P26: todas las pistas indexadas (para el precálculo en lote de stems).
    std::vector<juce::File> getCachedTracks();
    void clear();

private:
    LibraryCacheManager();
    ~LibraryCacheManager();

    juce::File getCacheFile() const;

    // A3: encola un guardado diferido. saveCache() recorre TODA la biblioteca y
    // serializa vocalActivity (hasta 4096 floats por pista como juce::var
    // individuales); hacerlo en el hilo de UI colgaba la interfaz en cada clic de
    // estrella o en cada lote del scanner. El worker serializa en su propio hilo
    // y coalesce la ráfaga con una ventana de debounce.
    void requestSave();

    class SaveWorker final : public juce::Thread
    {
    public:
        explicit SaveWorker(LibraryCacheManager& o)
            : juce::Thread("LibCacheSave"), owner(o) {}
        void request() { pending.store(true, std::memory_order_release); notify(); }
        void run() override;

    private:
        LibraryCacheManager& owner;
        std::atomic<bool> pending { false };
        juce::uint32 lastSaveMs { 0 }; // solo lo toca el hilo del worker
        static constexpr int debounceMs = 3000;
        static constexpr int pollMs = 250;
    };

    std::mutex cacheMutex;
    std::unordered_map<juce::String, CachedTrackMetadata> cache; // Key: Canonical Full Path
    juce::File cacheFileOverride;
    bool isDirty { false };
    std::unique_ptr<SaveWorker> saveWorker;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LibraryCacheManager)
};
