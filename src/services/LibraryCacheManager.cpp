#include "LibraryCacheManager.h"
#include "../audio/SectionAnalyzer.h"
#if !defined(DISCNATIVEPRO_HEADLESS_TEST)
#include "StemSeparationService.h"
#endif
#include <limits>

namespace
{
// La caché guarda la ruta ABSOLUTA del 4-stem, así que al mover la raíz de stems en
// Windows/Linux los caminos persistidos apuntan a una carpeta que ya no está. Se
// reescribe el prefijo solo al leer y solo si la ruta vieja desapareció (si todavía
// existe algo ahí, no se adivina). No se fuerza una re-serialización: el próximo
// saveCache() del worker de A3 la persiste corregida.
juce::String normalizeStemsDir(const juce::String& stored)
{
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
    return stored;
#else
    if (stored.isEmpty())
        return stored;

    const auto legacy = StemSeparationService::legacyStemsRoot().getFullPathName();
    if (!stored.startsWith(legacy))
        return stored;

    if (juce::File(legacy).exists())
        return stored;

    return StemSeparationService::stemsRoot().getFullPathName()
         + stored.substring(legacy.length());
#endif
}
} // namespace

LibraryCacheManager& LibraryCacheManager::getInstance()
{
    static LibraryCacheManager instance;
    return instance;
}

LibraryCacheManager::LibraryCacheManager()
{
    loadCache();
    // A3: el worker nace con el singleton (no de forma perezosa) para que
    // requestSave() no necesite un mutex extra. Se apaga en el destructor.
    saveWorker = std::make_unique<SaveWorker>(*this);
    saveWorker->startThread();
}

LibraryCacheManager::~LibraryCacheManager()
{
    // A3: stopThread(-1) señala la salida, despierta el wait y hace join. Hay que
    // hacerlo explícitamente porque ~Thread primero assertion-ea !isThreadRunning()
    // y el worker no puede sobrevivir al objeto cuyo saveCache() invoca.
    saveWorker->stopThread(-1);
    saveWorker.reset();
    // Flush síncrono de lo pendiente (mismo comportamiento que antes).
    saveCache();
}

void LibraryCacheManager::requestSave()
{
    // A3: encolar, nunca serializar aquí. requestSave() se llama fuera de
    // cacheMutex (saveCache() lo toma y std::mutex no es recursivo).
    saveWorker->request();
}

void LibraryCacheManager::SaveWorker::run()
{
    while (! threadShouldExit())
    {
        // Poll corto como red de seguridad: request() despierta el wait con
        // notify(), así que un update aislado no espera hasta el próximo poll.
        wait((double) pollMs);
        if (threadShouldExit())
            break;

        if (! pending.exchange(false, std::memory_order_acq_rel))
            continue;

        // A3: ventana de debounce. Una ráfaga (scanner + BPM + hot cues + stems)
        // produce un solo guardado por ventana en vez de uno por actualización.
        const juce::uint32 sinceLast = juce::Time::getMillisecondCounter() - lastSaveMs;
        if (sinceLast < (juce::uint32) debounceMs)
        {
            pending.store(true, std::memory_order_release);
            wait((double)(debounceMs - sinceLast));
            continue;
        }

        owner.saveCache();
        lastSaveMs = juce::Time::getMillisecondCounter();
    }
}

juce::File LibraryCacheManager::getCacheFile() const
{
    {
        if (cacheFileOverride != juce::File())
        {
            auto parent = cacheFileOverride.getParentDirectory();
            if (!parent.isDirectory())
                parent.createDirectory();
            return cacheFileOverride;
        }
    }
    auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
        .getChildFile("DiscNativePro");
    if (!appData.isDirectory())
        appData.createDirectory();
    return appData.getChildFile("library_cache.json");
}

void LibraryCacheManager::setCacheFileOverrideForTests(const juce::File& file)
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    cacheFileOverride = file;
    cache.clear();
    isDirty = false;
}

size_t LibraryCacheManager::getCachedCount()
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    return cache.size();
}

std::vector<juce::File> LibraryCacheManager::getCachedTracks()
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    std::vector<juce::File> out;
    out.reserve(cache.size());
    for (const auto& kv : cache)
        out.emplace_back(kv.first);
    return out;
}

void LibraryCacheManager::clear()
{
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        cache.clear();
        isDirty = true;
    }
    // saveCache() vuelve a tomar cacheMutex: llamarlo con el lock ya tomado
    // bloqueaba el hilo para siempre (std::mutex no es recursivo).
    saveCache();
}

bool LibraryCacheManager::getTrack(const juce::File& file, CachedTrackMetadata& outMeta)
{
    auto path = file.getFullPathName();
    auto modTime = file.getLastModificationTime().toMilliseconds();
    auto fileSize = file.getSize();

    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(path);
    if (it != cache.end())
    {
        // Check if file has changed on disk (tolerancia ±2 s para compatibilidad FAT32/exFAT)
        if (std::abs(it->second.lastModifiedTime - modTime) <= 2000 && it->second.fileSizeBytes == fileSize)
        {
            outMeta = it->second;
            return true;
        }
    }
    return false;
}

bool LibraryCacheManager::findTrackByYoutubeVideoId(const juce::String& videoId,
                                                    juce::File& outFile,
                                                    CachedTrackMetadata* outMeta)
{
    if (videoId.isEmpty())
        return false;

    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& [path, meta] : cache)
    {
        if (meta.youtubeVideoId == videoId)
        {
            juce::File candidate(path);
            if (candidate.existsAsFile() && candidate.getSize() > 10000)
            {
                outFile = candidate;
                if (outMeta != nullptr)
                    *outMeta = meta;
                return true;
            }
        }
    }
    return false;
}

void LibraryCacheManager::storeTrack(const juce::File& file, const CachedTrackMetadata& meta, bool autoSave)
{
    auto path = file.getFullPathName();

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto updated = meta;
        const auto existing = cache.find(path);
        if (existing != cache.end() && existing->second.lastModifiedTime == meta.lastModifiedTime
            && existing->second.fileSizeBytes == meta.fileSizeBytes)
        {
            if (updated.beatDetectorVersion == 0 && existing->second.beatDetectorVersion > 0)
            {
                updated.beatDetectorVersion = existing->second.beatDetectorVersion;
                if (updated.firstBeatOffset < 0.0 && existing->second.firstBeatOffset >= 0.0)
                    updated.firstBeatOffset = existing->second.firstBeatOffset;
            }
            if (updated.firstBeatOffset < 0.0 && existing->second.firstBeatOffset >= 0.0)
                updated.firstBeatOffset = existing->second.firstBeatOffset;
            if (updated.gridBpm <= 0.0 && existing->second.gridBpm > 0.0)
                updated.gridBpm = existing->second.gridBpm;
            if (updated.gridFirstBeatOffset < 0.0 && existing->second.gridFirstBeatOffset >= 0.0)
                updated.gridFirstBeatOffset = existing->second.gridFirstBeatOffset;
            if (updated.rating == 0 && existing->second.rating > 0)
                updated.rating = existing->second.rating;
            if (updated.youtubeVideoId.isEmpty() && existing->second.youtubeVideoId.isNotEmpty())
                updated.youtubeVideoId = existing->second.youtubeVideoId;
            for (size_t i = 0; i < updated.hotCues.size(); ++i)
            {
                if (updated.hotCues[i] <= 0.0 && existing->second.hotCues[i] > 0.0)
                    updated.hotCues[i] = existing->second.hotCues[i];
            }
            if (updated.sections.empty())
            {
                updated.sections = existing->second.sections;
                updated.structureSignature = existing->second.structureSignature;
                updated.sectionsBpm = existing->second.sectionsBpm;
                updated.sectionsOffset = existing->second.sectionsOffset;
                updated.sectionsVersion = existing->second.sectionsVersion;
            }
            if (updated.keySections.empty())
            {
                updated.keySections = existing->second.keySections;
                updated.keySectionsVersion = existing->second.keySectionsVersion;
            }
            if (updated.vocalActivity.empty())
            {
                updated.vocalActivity = existing->second.vocalActivity;
                updated.vocalActivityVersion = existing->second.vocalActivityVersion;
            }
            if (updated.autoCuesVersion == 0)
            {
                updated.autoCues = existing->second.autoCues;
                updated.autoCuesVersion = existing->second.autoCuesVersion;
                updated.magicOn = existing->second.magicOn;
            }
            if (updated.analysisVersion == 0)
            {
                updated.analysisVersion = existing->second.analysisVersion;
                updated.introType = existing->second.introType;
                updated.mixInSeconds = existing->second.mixInSeconds;
                updated.mixOutSeconds = existing->second.mixOutSeconds;
                updated.mixOutMidSeconds = existing->second.mixOutMidSeconds;
                updated.mixOutFullSeconds = existing->second.mixOutFullSeconds;
                updated.bestBassLoopSeconds = existing->second.bestBassLoopSeconds;
                updated.mixOutManualOverride = existing->second.mixOutManualOverride;
                updated.manualMixOutSeconds = existing->second.manualMixOutSeconds;
                updated.vocalInMixWindow = existing->second.vocalInMixWindow;
                updated.noMixZones = existing->second.noMixZones;
                updated.energyProfile = existing->second.energyProfile;
            }
            else if (existing->second.mixOutManualOverride && !updated.mixOutManualOverride)
            {
                updated.mixOutManualOverride = true;
                updated.manualMixOutSeconds = existing->second.manualMixOutSeconds;
                if (updated.manualMixOutSeconds > 0.0)
                    updated.mixOutSeconds = updated.manualMixOutSeconds;
            }
        }
        cache[path] = std::move(updated);
        isDirty = true;
    }

    if (autoSave)
        requestSave(); // A3: el debounce y la serialización viven en SaveWorker
}

void LibraryCacheManager::updateBpmAndKey(const juce::File& file, double bpm, const juce::String& key, double duration)
{
    auto path = file.getFullPathName();
    bool updated = false;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Fix duración (#22): antes el análisis de una pista que aún no
            // estaba en cache (p. ej. descargas de YouTube) se DESCARTABA en
            // silencio. Crear la entrada mínima, misma firma de validez
            // (modTime/size) que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.duration = 0.0;
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        if (bpm > 0.0) it->second.bpm = bpm;
        if (key.isNotEmpty() && key != "--") it->second.key = key;
        // Fix duración (#22): persistir la duración medida por el scanner.
        // Antes la entrada quedaba con duration=0 y el cache-hit de addTrack
        // mostraba «--:--» para siempre.
        if (duration > 0.0) it->second.duration = duration;
        isDirty = true;
        updated = true;
    }

    if (updated)
        requestSave(); // A3
}

void LibraryCacheManager::updateBeatAnalysis(const juce::File& file, double bpm, double firstBeatOffset,
                                             int beatDetectorVer, double duration)
{
    auto path = file.getFullPathName();
    bool updated = false;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.duration = 0.0;
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        if (bpm > 0.0)
            it->second.bpm = bpm;
        if (firstBeatOffset >= 0.0)
            it->second.firstBeatOffset = firstBeatOffset;
        if (beatDetectorVer > 0)
            it->second.beatDetectorVersion = beatDetectorVer;
        if (duration > 0.0)
            it->second.duration = duration;
        // Strict manual override protection: never touch gridBpm, gridFirstBeatOffset,
        // rating, hotCues, manualMixOutSeconds, mixOutManualOverride, autoCues, magicOn.
        isDirty = true;
        updated = true;
    }

    if (updated)
        requestSave();
}

void LibraryCacheManager::updateGrid(const juce::File& file, double gridBpm, double gridFirstBeatOffset)
{
    auto path = file.getFullPathName();
    bool updated = false;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Pista nunca escaneada por la biblioteca: entrada mínima con la
            // misma firma de validez (modTime/size) que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.duration = 0.0;
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.gridBpm = gridBpm;
        it->second.gridFirstBeatOffset = gridFirstBeatOffset;
        isDirty = true;
        updated = true;
    }

    if (updated)
        requestSave(); // A3
}

void LibraryCacheManager::updateHotCues(const juce::File& file, const std::array<double, 8>& hotCues)
{
    auto path = file.getFullPathName();
    bool updated = false;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.hotCues = hotCues;
        isDirty = true;
        updated = true;
    }

    if (updated)
        requestSave(); // A3
}

int LibraryCacheManager::getRating(const juce::File& file)
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(file.getFullPathName());
    if (it == cache.end())
        return 0;
    // El rating es dato del usuario: no se valida contra modTime/size (D4).
    return juce::jlimit(0, 5, it->second.rating);
}

void LibraryCacheManager::updateRating(const juce::File& file, int rating)
{
    auto path = file.getFullPathName();

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.rating = juce::jlimit(0, 5, rating);
        isDirty = true;
    }

    // A3: era guardado síncrono (D9, «acción discreta y de baja frecuencia») y
    // serializaba la biblioteca COMPLETA en el hilo de UI en cada clic de
    // estrella. Se encola: el worker persiste fuera de la UI con la misma ventana
    // de debounce que el resto de updates.
    requestSave();
}

void LibraryCacheManager::updateStemsStatus(const juce::File& file, const juce::String& status, const juce::String& dir)
{
    auto path = file.getFullPathName();
    bool updated = false;

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.stemsStatus = status;
        it->second.stemsDir = dir;
        isDirty = true;
        updated = true;
    }

    if (updated)
        requestSave(); // A3
}

juce::String LibraryCacheManager::getStemsStatus(const juce::File& file)
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    auto it = cache.find(file.getFullPathName());
    if (it == cache.end())
        return juce::String();
    return it->second.stemsStatus;
}

bool LibraryCacheManager::hasStemsJobInProgress()
{
    std::lock_guard<std::mutex> lock(cacheMutex);
    for (const auto& [path, meta] : cache)
        if (meta.stemsStatus == "processing")
            return true;
    return false;
}

void LibraryCacheManager::updateSections(const juce::File& file, const std::vector<TrackSection>& sections,
                                         double bpm, double firstBeatOffset)
{
    const auto modTime = file.getLastModificationTime().toMilliseconds();
    const auto size = file.getSize();
    {
        std::lock_guard<std::mutex> guard(cacheMutex);
        auto& meta = cache[file.getFullPathName()];
        if (meta.lastModifiedTime != modTime || meta.fileSizeBytes != size)
        {
            const int rating = meta.rating;
            meta = CachedTrackMetadata{};
            meta.rating = rating;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = modTime;
            meta.fileSizeBytes = size;
        }
        meta.sections = sections;
        meta.sectionsBpm = bpm;
        meta.sectionsOffset = firstBeatOffset;
        meta.sectionsVersion = SectionAnalyzer::version;
        meta.structureSignature = sectionStructureSignature(sections);
        if (!sections.empty()) meta.duration = sections.back().endSec;
        isDirty = true;
    }
    requestSave(); // A3
}

void LibraryCacheManager::updateKeySections(const juce::File& file, const std::vector<KeySectionResult>& keySections)
{
    auto path = file.getFullPathName();

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.keySections = keySections;
        it->second.keySectionsVersion = KeyDetector::keySectionsVersion;
        isDirty = true;
    }

    requestSave(); // A3
}

void LibraryCacheManager::updateVocalActivity(const juce::File& file, const std::vector<float>& activity, int version)
{
    if (activity.empty() || version <= 0)
        return;
    auto path = file.getFullPathName();

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.vocalActivity = activity;
        it->second.vocalActivityVersion = version;
        isDirty = true;
    }

    requestSave(); // A3
}

void LibraryCacheManager::updateAutoCues(const juce::File& file, const std::array<double, 8>& cues,
                                         int version, bool magicOn)
{
    auto path = file.getFullPathName();

    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            // Entrada mínima con la misma firma de validez que usa getTrack().
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        it->second.autoCues = cues;
        it->second.autoCuesVersion = version;
        it->second.magicOn = magicOn;
        isDirty = true;
    }

    requestSave(); // A3
}

void LibraryCacheManager::updateTrackStructureAnalysis(const juce::File& file, const TrackStructureResult& result, double duration)
{
    if (!result.valid || result.analysisVersion <= 0)
        return;

    const auto path = file.getFullPathName();
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.duration = duration;
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        if (duration > 0.0 && it->second.duration <= 0.0)
            it->second.duration = duration;
        it->second.analysisVersion = result.analysisVersion;
        it->second.introType = result.introType;
        it->second.mixInSeconds = result.mixInSeconds;
        it->second.mixOutSeconds = result.mixOutSeconds;
        it->second.mixOutMidSeconds = result.mixOutMidSeconds;
        it->second.mixOutFullSeconds = result.mixOutFullSeconds;
        if (result.bestBassLoopSeconds > 0.0)
            it->second.bestBassLoopSeconds = result.bestBassLoopSeconds;
        if (result.mixOutManualOverride)
        {
            it->second.mixOutManualOverride = true;
            it->second.manualMixOutSeconds = result.manualMixOutSeconds;
        }
        it->second.vocalInMixWindow = result.vocalInMixWindow;
        it->second.noMixZones = result.noMixZones;
        it->second.energyProfile = result.energyProfile;
        isDirty = true;
    }

    requestSave();
}

void LibraryCacheManager::updateManualMixOut(const juce::File& file,
                                             bool isManualOverride,
                                             double manualMixOutSeconds,
                                             double duration)
{
    if (!file.existsAsFile())
        return;

    const auto path = file.getFullPathName();
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        auto it = cache.find(path);
        if (it == cache.end())
        {
            CachedTrackMetadata meta;
            meta.title = file.getFileNameWithoutExtension();
            meta.duration = duration;
            meta.lastModifiedTime = file.getLastModificationTime().toMilliseconds();
            meta.fileSizeBytes = file.getSize();
            it = cache.emplace(path, std::move(meta)).first;
        }
        if (duration > 0.0 && it->second.duration <= 0.0)
            it->second.duration = duration;
        it->second.mixOutManualOverride = isManualOverride;
        it->second.manualMixOutSeconds = (isManualOverride && std::isfinite(manualMixOutSeconds))
                                             ? juce::jmax(0.0, manualMixOutSeconds)
                                             : 0.0;
        if (isManualOverride && it->second.manualMixOutSeconds > 0.0)
            it->second.mixOutSeconds = it->second.manualMixOutSeconds;
        if (it->second.analysisVersion <= 0)
            it->second.analysisVersion = TrackStructureAnalyzer::version;
        isDirty = true;
    }

    // Escritura atómica inmediata para recordar el punto manual entre sesiones.
    saveCache();
}

void LibraryCacheManager::loadCache()
{
    auto file = getCacheFile();
    if (!file.existsAsFile())
        return;

    auto jsonContent = file.loadFileAsString();
    if (jsonContent.isEmpty())
        return;

    auto parsed = juce::JSON::parse(jsonContent);
    if (!parsed.isObject())
        return;

    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return;

    std::lock_guard<std::mutex> lock(cacheMutex);
    cache.clear();

    for (const auto& prop : obj->getProperties())
    {
        auto path = prop.name.toString();
        const auto& val = prop.value;
        if (val.isObject())
        {
            auto* itemObj = val.getDynamicObject();
            if (itemObj != nullptr)
            {
                const auto finiteNumber = [](const juce::var& value)
                {
                    return (value.isInt() || value.isInt64() || value.isDouble())
                        && std::isfinite(static_cast<double>(value));
                };
                CachedTrackMetadata meta;
                meta.title = itemObj->getProperty("title").toString();
                meta.artist = itemObj->getProperty("artist").toString();
                meta.album = itemObj->getProperty("album").toString();
                meta.youtubeVideoId = itemObj->getProperty("youtubeVideoId").toString();
                meta.duration = finiteNumber(itemObj->getProperty("duration")) ? static_cast<double>(itemObj->getProperty("duration")) : 0.0;
                meta.bpm = finiteNumber(itemObj->getProperty("bpm")) ? static_cast<double>(itemObj->getProperty("bpm")) : 0.0;
                const auto& beatVerVar = itemObj->getProperty("beatDetectorVersion");
                meta.beatDetectorVersion = (beatVerVar.isInt() || beatVerVar.isInt64())
                                               ? juce::jmax(0, static_cast<int>(beatVerVar))
                                               : 0;
                const auto& firstBeatVar = itemObj->getProperty("firstBeatOffset");
                meta.firstBeatOffset = finiteNumber(firstBeatVar)
                                           ? static_cast<double>(firstBeatVar)
                                           : -1.0;
                meta.key = itemObj->getProperty("key").toString();
                meta.rating = juce::jlimit(0, 5, static_cast<int>(itemObj->getProperty("rating")));
                meta.lastModifiedTime = static_cast<juce::int64>(itemObj->getProperty("modTime"));
                meta.fileSizeBytes = static_cast<juce::int64>(itemObj->getProperty("size"));
                meta.gridBpm = finiteNumber(itemObj->getProperty("gridBpm")) ? static_cast<double>(itemObj->getProperty("gridBpm")) : 0.0;
                const auto& gridOffsetVar = itemObj->getProperty("gridOffset");
                const double parsedGridOffset = finiteNumber(gridOffsetVar) ? static_cast<double>(gridOffsetVar) : -1.0;
                if (meta.beatDetectorVersion > 0)
                {
                    meta.gridFirstBeatOffset = parsedGridOffset;
                }
                else
                {
                    // Legacy migration: prior scanner versions wrote auto-detected offset into
                    // "gridOffset" with gridBpm == 0. Keep gridBpm > 0 entries as protected manual
                    // overrides, and demote legacy auto-offsets (gridBpm <= 0) into firstBeatOffset.
                    if (meta.gridBpm > 0.0)
                    {
                        meta.gridFirstBeatOffset = parsedGridOffset;
                    }
                    else
                    {
                        if (meta.firstBeatOffset < 0.0 && parsedGridOffset >= 0.0)
                            meta.firstBeatOffset = parsedGridOffset;
                        meta.gridFirstBeatOffset = -1.0;
                    }
                }
                if (auto* hcArr = itemObj->getProperty("hotCues").getArray())
                {
                    // F1: las cachés viejas de 4 cues cargan y completan con 0.
                    for (int i = 0; i < 8 && i < (int)hcArr->size(); ++i)
                    {
                        const double hc = finiteNumber((*hcArr)[i]) ? static_cast<double>((*hcArr)[i]) : 0.0;
                        meta.hotCues[static_cast<size_t>(i)] = hc;
                    }
                }
                meta.stemsStatus = itemObj->getProperty("stemsStatus").toString();
                meta.stemsDir = normalizeStemsDir(itemObj->getProperty("stemsDir").toString());
                const auto& version = itemObj->getProperty("sectionsVersion");
                const auto& sectionsBpm = itemObj->getProperty("sectionsBpm");
                const auto& sectionsOffset = itemObj->getProperty("sectionsOffset");
                if ((version.isInt() || version.isInt64()) && static_cast<juce::int64>(version) == SectionAnalyzer::version
                    && finiteNumber(sectionsBpm) && finiteNumber(sectionsOffset))
                {
                    meta.sectionsVersion = SectionAnalyzer::version;
                    meta.sectionsBpm = static_cast<double>(sectionsBpm);
                    meta.sectionsOffset = static_cast<double>(sectionsOffset);
                }
                if (auto* arr = itemObj->getProperty("sections").getArray();
                    meta.sectionsVersion == SectionAnalyzer::version && arr != nullptr && arr->size() <= 14)
                {
                    for (const auto& value : *arr)
                    {
                        auto* section = value.getDynamicObject();
                        if (section == nullptr || !finiteNumber(section->getProperty("s"))
                            || !finiteNumber(section->getProperty("e")) || !finiteNumber(section->getProperty("t"))
                            || !finiteNumber(section->getProperty("b")))
                        {
                            meta.sections.clear();
                            break;
                        }
                        const double type = static_cast<double>(section->getProperty("t"));
                        const double bars = static_cast<double>(section->getProperty("b"));
                        if (type < 0.0 || type > static_cast<int>(SectionType::Outro) || type != std::floor(type)
                            || bars < 0.0 || bars > std::numeric_limits<int>::max() || bars != std::floor(bars))
                        {
                            meta.sections.clear();
                            break;
                        }
                        meta.sections.push_back({ static_cast<double>(section->getProperty("s")),
                                                  static_cast<double>(section->getProperty("e")),
                                                  static_cast<SectionType>(static_cast<int>(type)), static_cast<int>(bars) });
                    }
                }
                if (meta.sectionsVersion != SectionAnalyzer::version
                    || !std::isfinite(meta.sectionsBpm) || meta.sectionsBpm < 40.0 || meta.sectionsBpm > 250.0
                    || !std::isfinite(meta.sectionsOffset) || meta.sectionsOffset < 0.0 || meta.sectionsOffset > meta.duration
                    || !validTrackSections(meta.sections, meta.duration))
                    meta.sections.clear();
                meta.structureSignature = sectionStructureSignature(meta.sections);

                const auto& keySectionsVersion = itemObj->getProperty("keySectionsVersion");
                if ((keySectionsVersion.isInt() || keySectionsVersion.isInt64())
                    && static_cast<juce::int64>(keySectionsVersion) == KeyDetector::keySectionsVersion)
                {
                    meta.keySectionsVersion = KeyDetector::keySectionsVersion;
                    if (auto* ksArr = itemObj->getProperty("keySections").getArray())
                    {
                        for (const auto& value : *ksArr)
                        {
                            auto* section = value.getDynamicObject();
                            if (section == nullptr || !finiteNumber(section->getProperty("s"))
                                || !finiteNumber(section->getProperty("e")))
                            {
                                meta.keySections.clear();
                                break;
                            }
                            const auto camelot = section->getProperty("k").toString();
                            const auto formatted = section->getProperty("f").toString();
                            if (camelot.isEmpty() || camelot == "--" || formatted.isEmpty() || formatted == "--")
                            {
                                meta.keySections.clear();
                                break;
                            }
                            KeySectionResult result;
                            result.startSec = static_cast<double>(section->getProperty("s"));
                            result.endSec = static_cast<double>(section->getProperty("e"));
                            result.key.camelot = camelot;
                            result.key.formattedKey = formatted;
                            const int slash = formatted.indexOf(" / ");
                            result.key.musicalKey = (slash >= 0) ? formatted.substring(slash + 3).trim() : juce::String("--");
                            meta.keySections.push_back(std::move(result));
                        }
                    }
                }
                if (meta.keySectionsVersion != KeyDetector::keySectionsVersion
                    || !validKeySections(meta.keySections, meta.duration))
                    meta.keySections.clear();

                // F3: envolvente de voz. La versión la interpreta DeckPlayer;
                // aquí solo se descarta lo que no puede ser una envolvente.
                const auto& vocalVersion = itemObj->getProperty("vocalVersion");
                if ((vocalVersion.isInt() || vocalVersion.isInt64())
                    && static_cast<juce::int64>(vocalVersion) > 0
                    && static_cast<juce::int64>(vocalVersion) < 1000)
                {
                    meta.vocalActivityVersion = static_cast<int>(static_cast<juce::int64>(vocalVersion));
                    if (auto* vocalArr = itemObj->getProperty("vocal").getArray())
                    {
                        if (vocalArr->size() > 0 && vocalArr->size() <= 4096)
                        {
                            meta.vocalActivity.reserve((size_t)vocalArr->size());
                            for (const auto& value : *vocalArr)
                            {
                                const double v = finiteNumber(value) ? static_cast<double>(value) : -1.0;
                                if (v < 0.0 || v > 1.0)
                                {
                                    meta.vocalActivity.clear();
                                    break;
                                }
                                meta.vocalActivity.push_back((float)v);
                            }
                        }
                    }
                }
                if (meta.vocalActivity.empty())
                    meta.vocalActivityVersion = 0;

                // F6: preset Magic Cues. La versión la interpreta DeckPlayer;
                // aquí solo se descarta lo que no puede ser un preset válido.
                const auto& autoVersion = itemObj->getProperty("autoCuesVersion");
                if ((autoVersion.isInt() || autoVersion.isInt64())
                    && static_cast<juce::int64>(autoVersion) > 0
                    && static_cast<juce::int64>(autoVersion) < 1000)
                {
                    if (auto* cuesArr = itemObj->getProperty("autoCues").getArray())
                    {
                        if (cuesArr->size() > 0 && cuesArr->size() <= 8)
                        {
                            bool valid = true;
                            std::array<double, 8> cues {};
                            for (int i = 0; i < (int)cuesArr->size(); ++i)
                            {
                                const auto& value = (*cuesArr)[i];
                                if (!finiteNumber(value) || static_cast<double>(value) < 0.0)
                                {
                                    valid = false;
                                    break;
                                }
                                cues[static_cast<size_t>(i)] = static_cast<double>(value);
                            }
                            if (valid)
                            {
                                meta.autoCues = cues;
                                meta.autoCuesVersion = static_cast<int>(static_cast<juce::int64>(autoVersion));
                            }
                        }
                    }
                }
                const auto& magic = itemObj->getProperty("magicOn");
                if (magic.isBool())
                    meta.magicOn = static_cast<bool>(magic);

                // Auto-DJ: análisis estructural validado defensivamente
                const auto& analysisVer = itemObj->getProperty("analysisVersion");
                if ((analysisVer.isInt() || analysisVer.isInt64())
                    && static_cast<juce::int64>(analysisVer) == TrackStructureAnalyzer::version)
                {
                    const auto introStr = itemObj->getProperty("introType").toString();
                    const auto& mixInVar = itemObj->getProperty("mixInSeconds");
                    const auto& mixOutVar = itemObj->getProperty("mixOutSeconds");
                    if (isValidIntroType(introStr) && finiteNumber(mixInVar) && finiteNumber(mixOutVar))
                    {
                        TrackStructureResult st;
                        st.analysisVersion = TrackStructureAnalyzer::version;
                        st.introType = introStr;
                        st.mixInSeconds = static_cast<double>(mixInVar);
                        st.mixOutSeconds = static_cast<double>(mixOutVar);
                        const auto& mixOutMidVar = itemObj->getProperty("mixOutMidSeconds");
                        const auto& mixOutFullVar = itemObj->getProperty("mixOutFullSeconds");
                        st.mixOutMidSeconds = finiteNumber(mixOutMidVar) ? static_cast<double>(mixOutMidVar) : st.mixOutSeconds;
                        st.mixOutFullSeconds = finiteNumber(mixOutFullVar) ? static_cast<double>(mixOutFullVar) : st.mixOutSeconds;
                        const auto& bassLoopVar = itemObj->getProperty("bestBassLoopSeconds");
                        st.bestBassLoopSeconds = finiteNumber(bassLoopVar) ? std::max(0.0, static_cast<double>(bassLoopVar)) : 0.0;
                        const auto& manFlagVar = itemObj->getProperty("mixOutManualOverride");
                        const auto& manSecVar = itemObj->getProperty("manualMixOutSeconds");
                        st.mixOutManualOverride = manFlagVar.isBool() && static_cast<bool>(manFlagVar);
                        st.manualMixOutSeconds = (st.mixOutManualOverride && finiteNumber(manSecVar))
                                                     ? juce::jlimit(0.0, meta.duration, static_cast<double>(manSecVar))
                                                     : 0.0;
                        if (st.mixOutManualOverride && st.manualMixOutSeconds > 0.0)
                            st.mixOutSeconds = st.manualMixOutSeconds;
                        const auto& vocMixVar = itemObj->getProperty("vocalInMixWindow");
                        st.vocalInMixWindow = vocMixVar.isBool() && static_cast<bool>(vocMixVar);

                        bool zonesOk = true;
                        if (auto* nmArr = itemObj->getProperty("noMixZones").getArray())
                        {
                            for (const auto& zv : *nmArr)
                            {
                                auto* zo = zv.getDynamicObject();
                                if (zo == nullptr || !finiteNumber(zo->getProperty("start")) || !finiteNumber(zo->getProperty("end")))
                                {
                                    zonesOk = false;
                                    break;
                                }
                                NoMixZone z { static_cast<double>(zo->getProperty("start")),
                                              static_cast<double>(zo->getProperty("end")) };
                                if (z.start < 0.0 || z.start >= z.end)
                                {
                                    zonesOk = false;
                                    break;
                                }
                                st.noMixZones.push_back(z);
                            }
                        }

                        bool energyOk = true;
                        if (auto* epArr = itemObj->getProperty("energyProfile").getArray())
                        {
                            if (epArr->size() <= 4096)
                            {
                                st.energyProfile.reserve(static_cast<size_t>(epArr->size()));
                                for (const auto& ev : *epArr)
                                {
                                    if (!finiteNumber(ev))
                                    {
                                        energyOk = false;
                                        break;
                                    }
                                    const double eVal = static_cast<double>(ev);
                                    if (eVal < 0.0 || eVal > 1.0)
                                    {
                                        energyOk = false;
                                        break;
                                    }
                                    st.energyProfile.push_back(static_cast<float>(eVal));
                                }
                            }
                        }

                        st.valid = zonesOk && energyOk;
                        if (isValidTrackStructure(st, meta.duration))
                        {
                            meta.analysisVersion = st.analysisVersion;
                            meta.introType = st.introType;
                            meta.mixInSeconds = st.mixInSeconds;
                            meta.mixOutSeconds = st.mixOutSeconds;
                            meta.mixOutMidSeconds = st.mixOutMidSeconds;
                            meta.mixOutFullSeconds = st.mixOutFullSeconds;
                            meta.bestBassLoopSeconds = st.bestBassLoopSeconds;
                            meta.mixOutManualOverride = st.mixOutManualOverride;
                            meta.manualMixOutSeconds = st.manualMixOutSeconds;
                            meta.vocalInMixWindow = st.vocalInMixWindow;
                            meta.noMixZones = std::move(st.noMixZones);
                            meta.energyProfile = std::move(st.energyProfile);
                        }
                    }
                }

                cache[path] = meta;
            }
        }
    }
    isDirty = false;
}

void LibraryCacheManager::saveCache()
{
    std::unordered_map<juce::String, CachedTrackMetadata> snapshot;
    {
        std::lock_guard<std::mutex> lock(cacheMutex);
        if (!isDirty && getCacheFile().existsAsFile())
            return;
        snapshot = cache;
        isDirty = false;
        // A3: el debounce lo mide SaveWorker::lastSaveMs (su propio hilo), no un
        // member compartido: lastSaveTick se leía fuera del lock y era un race.
    }

    auto rootObj = std::make_unique<juce::DynamicObject>();
    for (const auto& [path, meta] : snapshot)
    {
        auto itemObj = std::make_unique<juce::DynamicObject>();
        itemObj->setProperty("title", meta.title);
        itemObj->setProperty("artist", meta.artist);
        itemObj->setProperty("album", meta.album);
        if (meta.youtubeVideoId.isNotEmpty())
            itemObj->setProperty("youtubeVideoId", meta.youtubeVideoId);
        itemObj->setProperty("duration", meta.duration);
        itemObj->setProperty("bpm", meta.bpm);
        itemObj->setProperty("beatDetectorVersion", meta.beatDetectorVersion);
        itemObj->setProperty("firstBeatOffset", meta.firstBeatOffset);
        itemObj->setProperty("key", meta.key);
        itemObj->setProperty("rating", meta.rating);
        itemObj->setProperty("modTime", meta.lastModifiedTime);
        itemObj->setProperty("size", meta.fileSizeBytes);
        itemObj->setProperty("gridBpm", meta.gridBpm);
        itemObj->setProperty("gridOffset", meta.gridFirstBeatOffset);
        juce::Array<juce::var> hcArr;
        for (const auto hc : meta.hotCues)
            hcArr.add(hc);
        itemObj->setProperty("hotCues", hcArr);
        itemObj->setProperty("stemsStatus", meta.stemsStatus);
        itemObj->setProperty("stemsDir", meta.stemsDir);
        juce::Array<juce::var> sections;
        for (const auto& section : meta.sections)
        {
            auto object = std::make_unique<juce::DynamicObject>();
            object->setProperty("s", section.startSec);
            object->setProperty("e", section.endSec);
            object->setProperty("t", static_cast<int>(section.type));
            object->setProperty("b", section.bars);
            sections.add(juce::var(object.release()));
        }
        itemObj->setProperty("sections", sections);
        itemObj->setProperty("structure", meta.structureSignature);
        itemObj->setProperty("sectionsBpm", meta.sectionsBpm);
        itemObj->setProperty("sectionsOffset", meta.sectionsOffset);
        itemObj->setProperty("sectionsVersion", meta.sectionsVersion);
        juce::Array<juce::var> keySectionsArr;
        for (const auto& section : meta.keySections)
        {
            auto object = std::make_unique<juce::DynamicObject>();
            object->setProperty("s", section.startSec);
            object->setProperty("e", section.endSec);
            object->setProperty("k", section.key.camelot);
            object->setProperty("f", section.key.formattedKey);
            keySectionsArr.add(juce::var(object.release()));
        }
        itemObj->setProperty("keySections", keySectionsArr);
        itemObj->setProperty("keySectionsVersion", meta.keySectionsVersion);
        if (!meta.vocalActivity.empty())
        {
            juce::Array<juce::var> vocalArr;
            for (const float v : meta.vocalActivity)
                vocalArr.add(v);
            itemObj->setProperty("vocal", vocalArr);
            itemObj->setProperty("vocalVersion", meta.vocalActivityVersion);
        }
        if (meta.autoCuesVersion > 0)
        {
            juce::Array<juce::var> autoCuesArr;
            for (const double cue : meta.autoCues)
                autoCuesArr.add(cue);
            itemObj->setProperty("autoCues", autoCuesArr);
            itemObj->setProperty("autoCuesVersion", meta.autoCuesVersion);
        }
        itemObj->setProperty("magicOn", meta.magicOn);

        if (meta.analysisVersion > 0)
        {
            itemObj->setProperty("analysisVersion", meta.analysisVersion);
            itemObj->setProperty("introType", meta.introType);
            itemObj->setProperty("mixInSeconds", meta.mixInSeconds);
            itemObj->setProperty("mixOutSeconds", meta.mixOutSeconds);
            itemObj->setProperty("mixOutMidSeconds", meta.mixOutMidSeconds);
            itemObj->setProperty("mixOutFullSeconds", meta.mixOutFullSeconds);
            itemObj->setProperty("bestBassLoopSeconds", meta.bestBassLoopSeconds);
            itemObj->setProperty("mixOutManualOverride", meta.mixOutManualOverride);
            itemObj->setProperty("manualMixOutSeconds", meta.manualMixOutSeconds);
            itemObj->setProperty("vocalInMixWindow", meta.vocalInMixWindow);

            juce::Array<juce::var> nmArr;
            for (const auto& z : meta.noMixZones)
            {
                auto zo = std::make_unique<juce::DynamicObject>();
                zo->setProperty("start", z.start);
                zo->setProperty("end", z.end);
                nmArr.add(juce::var(zo.release()));
            }
            itemObj->setProperty("noMixZones", nmArr);

            juce::Array<juce::var> epArr;
            for (float e : meta.energyProfile)
                epArr.add(e);
            itemObj->setProperty("energyProfile", epArr);
        }

        rootObj->setProperty(path, juce::var(itemObj.release()));
    }

    auto jsonString = juce::JSON::toString(juce::var(rootObj.release()), true);
    auto file = getCacheFile();
    juce::TemporaryFile tempFile(file);
    if (tempFile.getFile().replaceWithText(jsonString))
    {
        tempFile.overwriteTargetFileWithTemporary();
    }
}
