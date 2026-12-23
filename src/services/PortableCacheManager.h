#pragma once

#pragma once

#include "CachedTrackMetadata.h"
#include <juce_core/juce_core.h>
#include <atomic>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

/**
 * Caché portable multiplataforma en la raíz de volúmenes externos/USB:
 *   <RAIZ_DEL_VOLUMEN>/.DiscNativePro/analysis_cache.json
 *
 * Usa rutas relativas normalizadas ('/'), tolerancia modTime ±2 s (FAT32/exFAT),
 * validación defensiva en deserialización y escritura atómica por lotes con
 * juce::TemporaryFile.
 */
class PortableCacheManager
{
public:
    static constexpr int schemaVersion = 1;
    static constexpr const char* kCacheDirName = ".DiscNativePro";
    static constexpr const char* kCacheFileName = "analysis_cache.json";
    static constexpr juce::int64 kModTimeToleranceSeconds = 2;
    static constexpr int kBatchFlushThreshold = 10;

    static PortableCacheManager& getInstance();

    // Resuelve la raíz del volumen externo para un archivo o carpeta.
    // Devuelve File() si pertenece al volumen del sistema/interno o no es resoluble,
    // salvo que una raíz explícita haya sido registrada (p. ej. carpetas USB manuales o tests).
    juce::File resolveExternalVolumeRoot(const juce::File& fileOrFolder);

    // Registra una raíz explícita como volumen portable (útil para carpetas abiertas
    // manualmente en UsbLibraryView y pruebas deterministas en directorios temporales).
    void registerPortableRoot(const juce::File& rootFolder);
    void unregisterPortableRoot(const juce::File& rootFolder);

    // Verifica (con caché por volumen) si el volumen admite escritura.
    bool isVolumeWritable(const juce::File& volumeRoot);

    // Ruta al JSON portable para una raíz de volumen dada.
    static juce::File getCacheFileForRoot(const juce::File& volumeRoot);

    // Convierte un archivo a clave relativa normalizada ('/') respecto a volumeRoot.
    static juce::String toRelativeKey(const juce::File& volumeRoot, const juce::File& audioFile);

    // Precarga el caché de un volumen (si existe en disco).
    void preloadVolume(const juce::File& volumeRoot);

    // Consulta / almacenamiento con detección automática de volumen externo.
    // Si rootOverride es válido, se usa en lugar de resolver automáticamente.
    bool getTrack(const juce::File& audioFile, CachedTrackMetadata& outMeta,
                  const juce::File& rootOverride = {});
    bool storeTrack(const juce::File& audioFile, const CachedTrackMetadata& meta,
                    bool immediateFlush = false, const juce::File& rootOverride = {});
    bool updateBeatAnalysis(const juce::File& audioFile, double bpm, double firstBeatOffset,
                            int beatDetectorVer, double duration = 0.0,
                            const juce::File& rootOverride = {});
    bool updateGrid(const juce::File& audioFile, double gridBpm, double gridFirstBeatOffset,
                    const juce::File& rootOverride = {});
    bool updateTrackStructure(const juce::File& audioFile, const TrackStructureResult& structure,
                              double duration = 0.0, const juce::File& rootOverride = {});
    bool updateManualMixOut(const juce::File& audioFile, bool isManualOverride,
                            double manualMixOutSeconds, double duration = 0.0,
                            const juce::File& rootOverride = {});

    // Persiste de inmediato los volúmenes sucios (all o uno específico).
    void flushVolume(const juce::File& volumeRoot);
    void flushAll();

    // Instantánea en memoria de los volúmenes cargados sin escanear carpetas ni leer audio.
    std::vector<std::pair<juce::File, CachedTrackMetadata>> getLoadedCachedEntries();

    // Limpia el estado en memoria (útil entre tests o al desmontar).
    void clearMemory();

private:
    PortableCacheManager();
    ~PortableCacheManager();

    struct VolumeCacheState
    {
        juce::File root;
        bool loaded { false };
        bool writableChecked { false };
        bool writable { false };
        bool dirty { false };
        int pendingBatchCount { 0 };
        std::unordered_map<juce::String, CachedTrackMetadata> tracks; // Key: relative '/' path
    };

    class SaveWorker final : public juce::Thread
    {
    public:
        explicit SaveWorker(PortableCacheManager& ownerRef)
            : juce::Thread("PortableCacheSave"), owner(ownerRef) {}

        void request(bool urgent = false)
        {
            if (urgent)
                urgentPending.store(true, std::memory_order_release);
            pending.store(true, std::memory_order_release);
            notify();
        }

        void run() override;

    private:
        PortableCacheManager& owner;
        std::atomic<bool> pending { false };
        std::atomic<bool> urgentPending { false };
        juce::uint32 lastSaveMs { 0 };
        static constexpr int debounceMs = 3000;
        static constexpr int pollMs = 250;
    };

    VolumeCacheState& getOrLoadVolumeLocked(const juce::File& volumeRoot);
    void loadVolumeFromDiskLocked(VolumeCacheState& state);
    bool writeVolumeSnapshot(const juce::File& volumeRoot,
                             const std::unordered_map<juce::String, CachedTrackMetadata>& tracks);
    void flushDirtyVolumes(bool forceEvenIfSmallBatch);

    std::mutex mutex;
    std::mutex diskWriteMutex;
    std::unordered_map<juce::String, VolumeCacheState> volumes; // Key: canonical volume root path
    std::vector<juce::File> explicitPortableRoots;
    std::unique_ptr<SaveWorker> saveWorker;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PortableCacheManager)
};
