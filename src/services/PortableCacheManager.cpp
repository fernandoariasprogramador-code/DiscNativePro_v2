#include "PortableCacheManager.h"
#include "../audio/SectionAnalyzer.h"
#include <algorithm>
#include <cmath>
#include <limits>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif JUCE_LINUX
#include <sys/statvfs.h>
#endif

namespace
{
juce::String normalizePathKey(const juce::File& dir)
{
    auto p = dir.getFullPathName().replaceCharacter('\\', '/');
    while (p.length() > 1 && p.endsWithChar('/'))
    {
#if JUCE_WINDOWS
        if (p.length() == 3 && p[1] == ':')
            break;
#endif
        p = p.dropLastCharacters(1);
    }
    return p;
}

bool isFiniteJsonNumber(const juce::var& v)
{
    return (v.isInt() || v.isInt64() || v.isDouble()) && std::isfinite(static_cast<double>(v));
}

void markHiddenOnWindows(const juce::File& dir)
{
#if JUCE_WINDOWS
    const auto widePath = dir.getFullPathName().toWideCharPointer();
    const DWORD attrs = GetFileAttributesW(widePath);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) == 0)
        SetFileAttributesW(widePath, attrs | FILE_ATTRIBUTE_HIDDEN);
#else
    juce::ignoreUnused(dir);
#endif
}

juce::File detectSystemExternalVolumeRoot(const juce::File& fileOrFolder)
{
    const juce::String norm = fileOrFolder.getFullPathName().replaceCharacter('\\', '/');

#if JUCE_MAC
    if (norm.startsWith("/Volumes/"))
    {
        const int nextSlash = norm.indexOfChar(9, '/'); // después de "/Volumes/"
        const juce::String volPath = (nextSlash > 0) ? norm.substring(0, nextSlash) : norm;
        const juce::File vol(volPath);
        const auto name = vol.getFileName();
        if (!name.equalsIgnoreCase("Macintosh HD")
            && !name.equalsIgnoreCase("Data")
            && !name.startsWithIgnoreCase("Recovery")
            && vol.isDirectory())
        {
            return vol;
        }
    }
    return {};
#elif JUCE_WINDOWS
    wchar_t volMount[MAX_PATH] = {};
    const auto fullWide = fileOrFolder.getFullPathName().toWideCharPointer();
    juce::String rootPath;
    if (GetVolumePathNameW(fullWide, volMount, MAX_PATH))
        rootPath = juce::String(volMount);
    else if (norm.length() >= 2 && norm[1] == ':')
        rootPath = fileOrFolder.getFullPathName().substring(0, 2) + "\\";

    if (rootPath.isEmpty())
        return {};

    const UINT driveType = GetDriveTypeW(rootPath.toWideCharPointer());
    const bool isRemovable = (driveType == DRIVE_REMOVABLE);
    const bool isSecondary = (driveType == DRIVE_FIXED && !rootPath.startsWithIgnoreCase("C:"));
    if (isRemovable || isSecondary)
        return juce::File(rootPath);
    return {};
#elif JUCE_LINUX
    const juce::StringArray prefixes = { "/media/", "/run/media/", "/mnt/" };
    for (const auto& prefix : prefixes)
    {
        if (!norm.startsWith(prefix))
            continue;
        juce::String rest = norm.substring(prefix.length());
        juce::StringArray parts;
        parts.addTokens(rest, "/", "");
        parts.removeEmptyStrings();
        if (parts.isEmpty())
            return {};
        if (prefix == "/mnt/")
        {
            juce::File cand("/mnt/" + parts[0]);
            if (cand.isDirectory())
                return cand;
        }
        else
        {
            // /media/<user>/<drive> o /media/<drive>
            if (parts.size() >= 2)
            {
                juce::File cand(prefix + parts[0] + "/" + parts[1]);
                if (cand.isDirectory())
                    return cand;
            }
            juce::File cand(prefix + parts[0]);
            if (cand.isDirectory())
                return cand;
        }
    }
    return {};
#else
    return {};
#endif
}
} // namespace

PortableCacheManager& PortableCacheManager::getInstance()
{
    static PortableCacheManager instance;
    return instance;
}

PortableCacheManager::PortableCacheManager()
{
    saveWorker = std::make_unique<SaveWorker>(*this);
    saveWorker->startThread(juce::Thread::Priority::low);
}

PortableCacheManager::~PortableCacheManager()
{
    if (saveWorker != nullptr)
    {
        saveWorker->stopThread(-1);
        saveWorker.reset();
    }
    flushAll();
}

void PortableCacheManager::SaveWorker::run()
{
    while (!threadShouldExit())
    {
        wait(pollMs);
        if (threadShouldExit())
            break;

        if (!pending.exchange(false, std::memory_order_acq_rel))
            continue;

        const bool urgent = urgentPending.exchange(false, std::memory_order_acq_rel);
        const juce::uint32 sinceLast = juce::Time::getMillisecondCounter() - lastSaveMs;
        if (!urgent && sinceLast < static_cast<juce::uint32>(debounceMs))
        {
            pending.store(true, std::memory_order_release);
            wait(static_cast<double>(debounceMs - sinceLast));
            continue;
        }

        owner.flushDirtyVolumes(true);
        lastSaveMs = juce::Time::getMillisecondCounter();
    }
}

void PortableCacheManager::registerPortableRoot(const juce::File& rootFolder)
{
    if (!rootFolder.isDirectory())
        return;

    std::lock_guard<std::mutex> lock(mutex);
    const auto targetKey = normalizePathKey(rootFolder);
    for (const auto& existing : explicitPortableRoots)
    {
        if (normalizePathKey(existing) == targetKey)
            return;
    }
    explicitPortableRoots.push_back(rootFolder);
}

void PortableCacheManager::unregisterPortableRoot(const juce::File& rootFolder)
{
    std::lock_guard<std::mutex> lock(mutex);
    const auto targetKey = normalizePathKey(rootFolder);
    explicitPortableRoots.erase(
        std::remove_if(explicitPortableRoots.begin(), explicitPortableRoots.end(),
                       [&](const juce::File& f) { return normalizePathKey(f) == targetKey; }),
        explicitPortableRoots.end());
}

juce::File PortableCacheManager::resolveExternalVolumeRoot(const juce::File& fileOrFolder)
{
    if (fileOrFolder == juce::File())
        return {};

    // 1. Comprobar raíces registradas explícitamente (carpetas USB manuales / tests)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto normFile = normalizePathKey(fileOrFolder);
        juce::File bestMatch;
        int bestLen = -1;
        for (const auto& r : explicitPortableRoots)
        {
            const auto normRoot = normalizePathKey(r);
            if (normFile == normRoot || normFile.startsWith(normRoot + "/")
                || (normRoot.endsWithChar('/') && normFile.startsWith(normRoot)))
            {
                if (normRoot.length() > bestLen)
                {
                    bestLen = normRoot.length();
                    bestMatch = r;
                }
            }
        }
        if (bestMatch != juce::File())
            return bestMatch;
    }

    // 2. Detección nativa de volumen externo/removible
    return detectSystemExternalVolumeRoot(fileOrFolder);
}

juce::File PortableCacheManager::getCacheFileForRoot(const juce::File& volumeRoot)
{
    return volumeRoot.getChildFile(kCacheDirName).getChildFile(kCacheFileName);
}

juce::String PortableCacheManager::toRelativeKey(const juce::File& volumeRoot, const juce::File& audioFile)
{
    auto rel = audioFile.getRelativePathFrom(volumeRoot).replaceCharacter('\\', '/');
    while (rel.startsWith("./"))
        rel = rel.substring(2);
    if (rel.startsWith("..") || rel.isEmpty())
        return {};
    return rel;
}

bool PortableCacheManager::isVolumeWritable(const juce::File& volumeRoot)
{
    if (!volumeRoot.isDirectory())
        return false;

    std::lock_guard<std::mutex> lock(mutex);
    auto& state = getOrLoadVolumeLocked(volumeRoot);
    if (state.writableChecked)
        return state.writable;

    state.writableChecked = true;
    state.writable = false;

    const auto cacheDir = volumeRoot.getChildFile(kCacheDirName);
    const bool dirExisted = cacheDir.isDirectory();
    if (!dirExisted && !cacheDir.createDirectory())
        return false;

    if (!dirExisted)
        markHiddenOnWindows(cacheDir);

    const auto probe = cacheDir.getNonexistentChildFile(".dnp_write_probe", ".tmp", false);
    if (probe.create())
    {
        state.writable = probe.replaceWithText("ok");
        probe.deleteFile();
    }

    return state.writable;
}

void PortableCacheManager::preloadVolume(const juce::File& volumeRoot)
{
    if (!volumeRoot.isDirectory())
        return;
    std::lock_guard<std::mutex> lock(mutex);
    getOrLoadVolumeLocked(volumeRoot);
}

PortableCacheManager::VolumeCacheState& PortableCacheManager::getOrLoadVolumeLocked(const juce::File& volumeRoot)
{
    const auto key = normalizePathKey(volumeRoot);
    auto& state = volumes[key];
    if (state.root == juce::File())
        state.root = volumeRoot;
    if (!state.loaded)
        loadVolumeFromDiskLocked(state);
    return state;
}

void PortableCacheManager::loadVolumeFromDiskLocked(VolumeCacheState& state)
{
    state.loaded = true;
    state.tracks.clear();

    const auto cacheFile = getCacheFileForRoot(state.root);
    if (!cacheFile.existsAsFile())
        return;

    const auto content = cacheFile.loadFileAsString();
    if (content.isEmpty())
        return;

    const auto parsed = juce::JSON::parse(content);
    auto* rootObj = parsed.getDynamicObject();
    if (rootObj == nullptr)
        return;

    const auto& verVar = rootObj->getProperty("schemaVersion");
    if (!isFiniteJsonNumber(verVar) || static_cast<int>(verVar) != schemaVersion)
        return;

    auto* tracksObj = rootObj->getProperty("tracks").getDynamicObject();
    if (tracksObj == nullptr)
        return;

    for (const auto& prop : tracksObj->getProperties())
    {
        const auto relPath = prop.name.toString().replaceCharacter('\\', '/');
        if (relPath.isEmpty() || relPath.startsWith("/") || relPath.contains(".."))
            continue;

        auto* entry = prop.value.getDynamicObject();
        if (entry == nullptr)
            continue;

        const auto& sizeVar = entry->getProperty("size");
        const auto& modVar = entry->getProperty("modTime");
        const auto& durVar = entry->getProperty("duration");
        const auto& bpmVar = entry->getProperty("bpm");
        const auto& offsetVar = entry->getProperty("firstBeatOffset");
        const auto& gridBpmVar = entry->getProperty("gridBpm");
        const auto& gridOffsetVar = entry->getProperty("gridOffset");

        if (!isFiniteJsonNumber(sizeVar) || !isFiniteJsonNumber(modVar)
            || !isFiniteJsonNumber(durVar) || !isFiniteJsonNumber(bpmVar))
        {
            continue; // Ignorar entrada corrupta
        }

        const juce::int64 fileSize = static_cast<juce::int64>(sizeVar);
        const juce::int64 modSec = static_cast<juce::int64>(modVar);
        const double duration = static_cast<double>(durVar);
        const double bpm = static_cast<double>(bpmVar);

        if (fileSize <= 0 || modSec < 0 || duration <= 0.0 || bpm < 0.0 || bpm > 300.0)
            continue;

        CachedTrackMetadata meta;
        meta.fileSizeBytes = fileSize;
        meta.lastModifiedTime = modSec * 1000;
        meta.duration = duration;
        meta.bpm = bpm;
        meta.key = entry->getProperty("key").toString();
        if (meta.key.isEmpty())
            meta.key = "--";

        meta.title = entry->getProperty("title").toString();
        meta.artist = entry->getProperty("artist").toString();
        meta.album = entry->getProperty("album").toString();

        const auto& beatVerVar = entry->getProperty("beatDetectorVersion");
        if (isFiniteJsonNumber(beatVerVar))
            meta.beatDetectorVersion = juce::jmax(0, static_cast<int>(beatVerVar));

        if (isFiniteJsonNumber(offsetVar))
        {
            const double off = static_cast<double>(offsetVar);
            if (off >= 0.0 && off < duration)
                meta.firstBeatOffset = off;
        }

        if (isFiniteJsonNumber(gridBpmVar))
            meta.gridBpm = juce::jmax(0.0, static_cast<double>(gridBpmVar));
        if (isFiniteJsonNumber(gridOffsetVar))
        {
            const double gOff = static_cast<double>(gridOffsetVar);
            meta.gridFirstBeatOffset = (gOff >= 0.0 && gOff < duration) ? gOff : -1.0;
        }
        else if (meta.gridBpm > 0.0 && meta.firstBeatOffset >= 0.0)
        {
            meta.gridFirstBeatOffset = meta.firstBeatOffset;
        }

        const auto& ratingVar = entry->getProperty("rating");
        if (isFiniteJsonNumber(ratingVar))
            meta.rating = juce::jlimit(0, 5, static_cast<int>(ratingVar));

        if (auto* hcArr = entry->getProperty("hotCues").getArray())
        {
            bool hotCuesOk = true;
            for (int i = 0; i < 8 && i < hcArr->size(); ++i)
            {
                if (!isFiniteJsonNumber((*hcArr)[i]))
                {
                    hotCuesOk = false;
                    break;
                }
                const double hc = static_cast<double>((*hcArr)[i]);
                if (hc < 0.0 || hc > duration)
                {
                    hotCuesOk = false;
                    break;
                }
                meta.hotCues[static_cast<size_t>(i)] = hc;
            }
            if (!hotCuesOk)
                continue;
        }

        // Validación defensiva de estructura Auto-DJ
        const auto& analysisVerVar = entry->getProperty("analysisVersion");
        if (isFiniteJsonNumber(analysisVerVar) && static_cast<int>(analysisVerVar) > 0)
        {
            const auto introStr = entry->getProperty("introType").toString();
            const auto& mixInVar = entry->getProperty("mixInSeconds");
            const auto& mixOutVar = entry->getProperty("mixOutSeconds");

            if (!isValidIntroType(introStr) || !isFiniteJsonNumber(mixInVar) || !isFiniteJsonNumber(mixOutVar))
                continue; // Entrada corrupta

            const double mixIn = static_cast<double>(mixInVar);
            const double mixOut = static_cast<double>(mixOutVar);
            if (mixIn < 0.0 || mixIn >= duration || mixOut <= 0.0 || mixOut > duration)
                continue;

            const auto& mixOutMidVar = entry->getProperty("mixOutMidSeconds");
            const auto& mixOutFullVar = entry->getProperty("mixOutFullSeconds");
            const double mixOutMid = isFiniteJsonNumber(mixOutMidVar) ? static_cast<double>(mixOutMidVar) : mixOut;
            const double mixOutFull = isFiniteJsonNumber(mixOutFullVar) ? static_cast<double>(mixOutFullVar) : mixOut;
            if (mixOutMid < 0.0 || mixOutMid > duration || mixOutFull < 0.0 || mixOutFull > duration)
                continue;

            std::vector<NoMixZone> zones;
            if (auto* nmArr = entry->getProperty("noMixZones").getArray())
            {
                bool zonesOk = true;
                for (const auto& zv : *nmArr)
                {
                    auto* zo = zv.getDynamicObject();
                    if (zo == nullptr || !isFiniteJsonNumber(zo->getProperty("start"))
                        || !isFiniteJsonNumber(zo->getProperty("end")))
                    {
                        zonesOk = false;
                        break;
                    }
                    const double s = static_cast<double>(zo->getProperty("start"));
                    const double e = static_cast<double>(zo->getProperty("end"));
                    if (s < 0.0 || e > duration + 1e-4 || s >= e)
                    {
                        zonesOk = false;
                        break;
                    }
                    zones.push_back({ s, e });
                }
                if (!zonesOk)
                    continue;
            }

            std::vector<float> energy;
            if (auto* epArr = entry->getProperty("energyProfile").getArray())
            {
                if (epArr->size() > 4096)
                    continue;
                bool energyOk = true;
                energy.reserve(static_cast<size_t>(epArr->size()));
                for (const auto& ev : *epArr)
                {
                    if (!isFiniteJsonNumber(ev))
                    {
                        energyOk = false;
                        break;
                    }
                    const double val = static_cast<double>(ev);
                    if (val < 0.0 || val > 1.0)
                    {
                        energyOk = false;
                        break;
                    }
                    energy.push_back(static_cast<float>(val));
                }
                if (!energyOk)
                    continue;
            }

            meta.analysisVersion = static_cast<int>(analysisVerVar);
            meta.introType = introStr;
            meta.mixInSeconds = mixIn;
            meta.mixOutSeconds = mixOut;
            meta.mixOutMidSeconds = mixOutMid;
            meta.mixOutFullSeconds = mixOutFull;
            const auto& bassLoopVar = entry->getProperty("bestBassLoopSeconds");
            meta.bestBassLoopSeconds = isFiniteJsonNumber(bassLoopVar)
                                           ? juce::jlimit(0.0, duration, static_cast<double>(bassLoopVar))
                                           : 0.0;
            const auto& manFlagVar = entry->getProperty("mixOutManualOverride");
            const auto& manSecVar = entry->getProperty("manualMixOutSeconds");
            meta.mixOutManualOverride = manFlagVar.isBool() && static_cast<bool>(manFlagVar);
            meta.manualMixOutSeconds = (meta.mixOutManualOverride && isFiniteJsonNumber(manSecVar))
                                           ? juce::jlimit(0.0, duration, static_cast<double>(manSecVar))
                                           : 0.0;
            if (meta.mixOutManualOverride && meta.manualMixOutSeconds > 0.0)
                meta.mixOutSeconds = meta.manualMixOutSeconds;
            const auto& vocMixVar = entry->getProperty("vocalInMixWindow");
            meta.vocalInMixWindow = vocMixVar.isBool() && static_cast<bool>(vocMixVar);
            meta.noMixZones = std::move(zones);
            meta.energyProfile = std::move(energy);
        }

        // Opcional: secciones UI si estaban presentes y válidas
        if (auto* secArr = entry->getProperty("sections").getArray())
        {
            std::vector<TrackSection> secs;
            for (const auto& sv : *secArr)
            {
                auto* so = sv.getDynamicObject();
                if (so == nullptr || !isFiniteJsonNumber(so->getProperty("s"))
                    || !isFiniteJsonNumber(so->getProperty("e"))
                    || !isFiniteJsonNumber(so->getProperty("t"))
                    || !isFiniteJsonNumber(so->getProperty("b")))
                {
                    secs.clear();
                    break;
                }
                TrackSection sec;
                sec.startSec = static_cast<double>(so->getProperty("s"));
                sec.endSec = static_cast<double>(so->getProperty("e"));
                sec.type = static_cast<SectionType>(juce::jlimit(0, static_cast<int>(SectionType::Outro),
                                                                 static_cast<int>(so->getProperty("t"))));
                sec.bars = static_cast<int>(so->getProperty("b"));
                secs.push_back(sec);
            }
            if (validTrackSections(secs, duration))
            {
                meta.sections = std::move(secs);
                meta.sectionsVersion = SectionAnalyzer::version;
                meta.sectionsBpm = meta.bpm;
                meta.sectionsOffset = (meta.gridFirstBeatOffset >= 0.0)
                                          ? meta.gridFirstBeatOffset
                                          : std::max(0.0, meta.firstBeatOffset);
                meta.structureSignature = sectionStructureSignature(meta.sections);
            }
        }

        state.tracks[relPath] = std::move(meta);
    }
}

bool PortableCacheManager::getTrack(const juce::File& audioFile, CachedTrackMetadata& outMeta,
                                    const juce::File& rootOverride)
{
    if (!audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = (rootOverride.isDirectory()) ? rootOverride : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory())
        return false;

    const juce::String relKey = toRelativeKey(volumeRoot, audioFile);
    if (relKey.isEmpty())
        return false;

    const juce::int64 fileSize = audioFile.getSize();
    const juce::int64 fileModSec = audioFile.getLastModificationTime().toMilliseconds() / 1000;

    std::lock_guard<std::mutex> lock(mutex);
    auto& state = getOrLoadVolumeLocked(volumeRoot);
    const auto it = state.tracks.find(relKey);
    if (it == state.tracks.end())
        return false;

    const juce::int64 cachedModSec = it->second.lastModifiedTime / 1000;
    if (it->second.fileSizeBytes != fileSize
        || std::abs(cachedModSec - fileModSec) > kModTimeToleranceSeconds)
    {
        return false;
    }

    outMeta = it->second;
    return true;
}

bool PortableCacheManager::storeTrack(const juce::File& audioFile, const CachedTrackMetadata& meta,
                                      bool immediateFlush, const juce::File& rootOverride)
{
    if (!audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = (rootOverride.isDirectory()) ? rootOverride : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory() || !isVolumeWritable(volumeRoot))
        return false;

    const juce::String relKey = toRelativeKey(volumeRoot, audioFile);
    if (relKey.isEmpty())
        return false;

    const juce::int64 fileSize = audioFile.getSize();
    const juce::int64 fileModMs = audioFile.getLastModificationTime().toMilliseconds();
    bool triggerBatch = false;

    {
        std::lock_guard<std::mutex> lock(mutex);
        auto& state = getOrLoadVolumeLocked(volumeRoot);
        auto updated = meta;
        if (updated.fileSizeBytes <= 0)
            updated.fileSizeBytes = fileSize;
        if (updated.lastModifiedTime <= 0)
            updated.lastModifiedTime = fileModMs;

        const auto existing = state.tracks.find(relKey);
        if (existing != state.tracks.end())
        {
            const juce::int64 exModSec = existing->second.lastModifiedTime / 1000;
            const juce::int64 newModSec = updated.lastModifiedTime / 1000;
            if (existing->second.fileSizeBytes == updated.fileSizeBytes
                && std::abs(exModSec - newModSec) <= kModTimeToleranceSeconds)
            {
                if (updated.bpm <= 0.0 && existing->second.bpm > 0.0)
                    updated.bpm = existing->second.bpm;
                if (updated.beatDetectorVersion == 0 && existing->second.beatDetectorVersion > 0)
                    updated.beatDetectorVersion = existing->second.beatDetectorVersion;
                if (updated.firstBeatOffset < 0.0 && existing->second.firstBeatOffset >= 0.0)
                    updated.firstBeatOffset = existing->second.firstBeatOffset;
                if (updated.gridBpm <= 0.0 && existing->second.gridBpm > 0.0)
                    updated.gridBpm = existing->second.gridBpm;
                if (updated.gridFirstBeatOffset < 0.0 && existing->second.gridFirstBeatOffset >= 0.0)
                    updated.gridFirstBeatOffset = existing->second.gridFirstBeatOffset;
                if ((updated.key.isEmpty() || updated.key == "--") && existing->second.key.isNotEmpty())
                    updated.key = existing->second.key;
                if (updated.rating == 0 && existing->second.rating > 0)
                    updated.rating = existing->second.rating;
                for (size_t i = 0; i < updated.hotCues.size(); ++i)
                {
                    if (updated.hotCues[i] <= 0.0 && existing->second.hotCues[i] > 0.0)
                        updated.hotCues[i] = existing->second.hotCues[i];
                }
                if (updated.sections.empty() && !existing->second.sections.empty())
                {
                    updated.sections = existing->second.sections;
                    updated.structureSignature = existing->second.structureSignature;
                    updated.sectionsVersion = existing->second.sectionsVersion;
                    updated.sectionsBpm = existing->second.sectionsBpm;
                    updated.sectionsOffset = existing->second.sectionsOffset;
                }
                if (updated.analysisVersion == 0 && existing->second.analysisVersion > 0)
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
        }

        state.tracks[relKey] = std::move(updated);
        state.dirty = true;
        state.pendingBatchCount += 1;
        triggerBatch = (state.pendingBatchCount >= kBatchFlushThreshold);
    }

    if (immediateFlush)
        flushVolume(volumeRoot);
    else if (saveWorker != nullptr)
        saveWorker->request(triggerBatch);

    return true;
}

bool PortableCacheManager::updateBeatAnalysis(const juce::File& audioFile, double bpm, double firstBeatOffset,
                                              int beatDetectorVer, double duration,
                                              const juce::File& rootOverride)
{
    if (!audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = rootOverride.isDirectory()
                                      ? rootOverride
                                      : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory() || !isVolumeWritable(volumeRoot))
        return false;

    CachedTrackMetadata meta;
    if (!getTrack(audioFile, meta, volumeRoot))
    {
        meta.title = audioFile.getFileNameWithoutExtension();
        meta.duration = duration;
        meta.fileSizeBytes = audioFile.getSize();
        meta.lastModifiedTime = audioFile.getLastModificationTime().toMilliseconds();
    }

    if (duration > 0.0 && meta.duration <= 0.0)
        meta.duration = duration;
    if (bpm > 0.0)
        meta.bpm = bpm;
    if (firstBeatOffset >= 0.0)
        meta.firstBeatOffset = firstBeatOffset;
    if (beatDetectorVer > 0)
        meta.beatDetectorVersion = beatDetectorVer;

    // storeTrack preserves gridBpm > 0, gridFirstBeatOffset >= 0, rating, hotCues, manualMixOutSeconds.
    return storeTrack(audioFile, meta, false, volumeRoot);
}

bool PortableCacheManager::updateGrid(const juce::File& audioFile, double gridBpm, double gridFirstBeatOffset,
                                      const juce::File& rootOverride)
{
    if (!audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = rootOverride.isDirectory()
                                      ? rootOverride
                                      : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory() || !isVolumeWritable(volumeRoot))
        return false;

    const juce::String relKey = toRelativeKey(volumeRoot, audioFile);
    if (relKey.isEmpty())
        return false;

    {
        std::lock_guard<std::mutex> lock(mutex);
        auto& state = getOrLoadVolumeLocked(volumeRoot);
        auto it = state.tracks.find(relKey);
        if (it == state.tracks.end())
        {
            CachedTrackMetadata meta;
            meta.title = audioFile.getFileNameWithoutExtension();
            meta.fileSizeBytes = audioFile.getSize();
            meta.lastModifiedTime = audioFile.getLastModificationTime().toMilliseconds();
            it = state.tracks.emplace(relKey, std::move(meta)).first;
        }
        it->second.gridBpm = gridBpm;
        it->second.gridFirstBeatOffset = gridFirstBeatOffset;
        state.dirty = true;
    }

    if (saveWorker != nullptr)
        saveWorker->request(true);
    return true;
}

bool PortableCacheManager::updateTrackStructure(const juce::File& audioFile,
                                                const TrackStructureResult& structure,
                                                double duration,
                                                const juce::File& rootOverride)
{
    if (!structure.valid || structure.analysisVersion <= 0 || !audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = (rootOverride.isDirectory()) ? rootOverride : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory() || !isVolumeWritable(volumeRoot))
        return false;

    CachedTrackMetadata meta;
    if (!getTrack(audioFile, meta, volumeRoot))
    {
        meta.title = audioFile.getFileNameWithoutExtension();
        meta.duration = duration;
        meta.fileSizeBytes = audioFile.getSize();
        meta.lastModifiedTime = audioFile.getLastModificationTime().toMilliseconds();
    }

    if (duration > 0.0 && meta.duration <= 0.0)
        meta.duration = duration;
    meta.analysisVersion = structure.analysisVersion;
    meta.introType = structure.introType;
    meta.mixInSeconds = structure.mixInSeconds;
    meta.mixOutSeconds = structure.mixOutSeconds;
    meta.mixOutMidSeconds = structure.mixOutMidSeconds;
    meta.mixOutFullSeconds = structure.mixOutFullSeconds;
    if (structure.bestBassLoopSeconds > 0.0)
        meta.bestBassLoopSeconds = structure.bestBassLoopSeconds;
    if (structure.mixOutManualOverride)
    {
        meta.mixOutManualOverride = true;
        meta.manualMixOutSeconds = structure.manualMixOutSeconds;
    }
    meta.vocalInMixWindow = structure.vocalInMixWindow;
    meta.noMixZones = structure.noMixZones;
    meta.energyProfile = structure.energyProfile;

    return storeTrack(audioFile, meta, false, volumeRoot);
}

bool PortableCacheManager::updateManualMixOut(const juce::File& audioFile,
                                              bool isManualOverride,
                                              double manualMixOutSeconds,
                                              double duration,
                                              const juce::File& rootOverride)
{
    if (!audioFile.existsAsFile())
        return false;

    const juce::File volumeRoot = rootOverride.isDirectory()
                                      ? rootOverride
                                      : resolveExternalVolumeRoot(audioFile);
    if (!volumeRoot.isDirectory() || !isVolumeWritable(volumeRoot))
        return false;

    CachedTrackMetadata meta;
    if (!getTrack(audioFile, meta, volumeRoot))
    {
        meta.title = audioFile.getFileNameWithoutExtension();
        meta.duration = duration;
        meta.fileSizeBytes = audioFile.getSize();
        meta.lastModifiedTime = audioFile.getLastModificationTime().toMilliseconds();
    }

    if (duration > 0.0 && meta.duration <= 0.0)
        meta.duration = duration;
    meta.mixOutManualOverride = isManualOverride;
    meta.manualMixOutSeconds = (isManualOverride && std::isfinite(manualMixOutSeconds))
                                   ? juce::jmax(0.0, manualMixOutSeconds)
                                   : 0.0;
    if (isManualOverride && meta.manualMixOutSeconds > 0.0)
        meta.mixOutSeconds = meta.manualMixOutSeconds;
    if (meta.analysisVersion <= 0)
        meta.analysisVersion = TrackStructureAnalyzer::version;

    return storeTrack(audioFile, meta, true, volumeRoot);
}

bool PortableCacheManager::writeVolumeSnapshot(const juce::File& volumeRoot,
                                               const std::unordered_map<juce::String, CachedTrackMetadata>& tracks)
{
    const auto cacheFile = getCacheFileForRoot(volumeRoot);
    const auto cacheDir = cacheFile.getParentDirectory();
    if (!cacheDir.isDirectory() && !cacheDir.createDirectory())
        return false;
    markHiddenOnWindows(cacheDir);

    auto rootObj = std::make_unique<juce::DynamicObject>();
    rootObj->setProperty("schemaVersion", schemaVersion);
    rootObj->setProperty("updatedAt", juce::Time::getCurrentTime().toISO8601(true));

    auto tracksObj = std::make_unique<juce::DynamicObject>();
    for (const auto& [relPath, meta] : tracks)
    {
        if (relPath.isEmpty() || meta.duration <= 0.0 || meta.fileSizeBytes <= 0)
            continue;

        auto entry = std::make_unique<juce::DynamicObject>();
        entry->setProperty("size", meta.fileSizeBytes);
        entry->setProperty("modTime", meta.lastModifiedTime / 1000);
        entry->setProperty("duration", meta.duration);
        entry->setProperty("bpm", meta.bpm);
        entry->setProperty("beatDetectorVersion", meta.beatDetectorVersion);
        entry->setProperty("firstBeatOffset", meta.firstBeatOffset >= 0.0
                                                  ? meta.firstBeatOffset
                                                  : std::max(0.0, meta.gridFirstBeatOffset));
        entry->setProperty("key", meta.key.isNotEmpty() ? meta.key : juce::String("--"));
        entry->setProperty("gridBpm", meta.gridBpm);
        entry->setProperty("gridOffset", meta.gridFirstBeatOffset >= 0.0 ? meta.gridFirstBeatOffset : -1.0);
        entry->setProperty("rating", juce::jlimit(0, 5, meta.rating));

        if (meta.title.isNotEmpty())  entry->setProperty("title", meta.title);
        if (meta.artist.isNotEmpty()) entry->setProperty("artist", meta.artist);
        if (meta.album.isNotEmpty())  entry->setProperty("album", meta.album);

        juce::Array<juce::var> hcArr;
        for (double hc : meta.hotCues)
            hcArr.add(hc);
        entry->setProperty("hotCues", hcArr);

        if (meta.analysisVersion > 0 && isValidIntroType(meta.introType))
        {
            entry->setProperty("analysisVersion", meta.analysisVersion);
            entry->setProperty("introType", meta.introType);
            entry->setProperty("mixInSeconds", meta.mixInSeconds);
            entry->setProperty("mixOutSeconds", meta.mixOutSeconds);
            entry->setProperty("mixOutMidSeconds", meta.mixOutMidSeconds);
            entry->setProperty("mixOutFullSeconds", meta.mixOutFullSeconds);
            entry->setProperty("bestBassLoopSeconds", meta.bestBassLoopSeconds);
            entry->setProperty("mixOutManualOverride", meta.mixOutManualOverride);
            entry->setProperty("manualMixOutSeconds", meta.manualMixOutSeconds);
            entry->setProperty("vocalInMixWindow", meta.vocalInMixWindow);

            juce::Array<juce::var> nmArr;
            for (const auto& z : meta.noMixZones)
            {
                auto zo = std::make_unique<juce::DynamicObject>();
                zo->setProperty("start", z.start);
                zo->setProperty("end", z.end);
                nmArr.add(juce::var(zo.release()));
            }
            entry->setProperty("noMixZones", nmArr);

            juce::Array<juce::var> epArr;
            for (float e : meta.energyProfile)
                epArr.add(e);
            entry->setProperty("energyProfile", epArr);
        }

        if (!meta.sections.empty())
        {
            juce::Array<juce::var> secArr;
            for (const auto& s : meta.sections)
            {
                auto so = std::make_unique<juce::DynamicObject>();
                so->setProperty("s", s.startSec);
                so->setProperty("e", s.endSec);
                so->setProperty("t", static_cast<int>(s.type));
                so->setProperty("b", s.bars);
                secArr.add(juce::var(so.release()));
            }
            entry->setProperty("sections", secArr);
        }

        tracksObj->setProperty(relPath, juce::var(entry.release()));
    }

    rootObj->setProperty("tracks", juce::var(tracksObj.release()));
    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj.release()), true);

    juce::TemporaryFile tempFile(cacheFile);
    if (!tempFile.getFile().replaceWithText(jsonText))
        return false;
    return tempFile.overwriteTargetFileWithTemporary();
}

void PortableCacheManager::flushVolume(const juce::File& volumeRoot)
{
    if (!volumeRoot.isDirectory())
        return;

    // Serialize against any in-flight SaveWorker::flushDirtyVolumes() disk write
    // so flushVolume() never returns while the previous snapshot is still being written.
    std::lock_guard<std::mutex> diskLock(diskWriteMutex);

    juce::File targetRoot;
    std::unordered_map<juce::String, CachedTrackMetadata> snapshot;
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto key = normalizePathKey(volumeRoot);
        const auto it = volumes.find(key);
        if (it == volumes.end() || !it->second.dirty || !it->second.writable)
            return;
        targetRoot = it->second.root;
        snapshot = it->second.tracks;
        it->second.dirty = false;
        it->second.pendingBatchCount = 0;
    }

    writeVolumeSnapshot(targetRoot, snapshot);
}

void PortableCacheManager::flushDirtyVolumes(bool forceEvenIfSmallBatch)
{
    struct PendingWrite
    {
        juce::File root;
        std::unordered_map<juce::String, CachedTrackMetadata> snapshot;
    };

    std::lock_guard<std::mutex> diskLock(diskWriteMutex);
    std::vector<PendingWrite> toWrite;
    {
        std::lock_guard<std::mutex> lock(mutex);
        for (auto& [key, state] : volumes)
        {
            juce::ignoreUnused(key);
            if (!state.dirty || !state.writable)
                continue;
            if (!forceEvenIfSmallBatch && state.pendingBatchCount < kBatchFlushThreshold)
                continue;

            toWrite.push_back({ state.root, state.tracks });
            state.dirty = false;
            state.pendingBatchCount = 0;
        }
    }

    for (const auto& item : toWrite)
        writeVolumeSnapshot(item.root, item.snapshot);
}

void PortableCacheManager::flushAll()
{
    flushDirtyVolumes(true);
}

std::vector<std::pair<juce::File, CachedTrackMetadata>> PortableCacheManager::getLoadedCachedEntries()
{
    std::lock_guard<std::mutex> lock(mutex);
    std::vector<std::pair<juce::File, CachedTrackMetadata>> out;
    for (const auto& kv : volumes)
    {
        const auto& state = kv.second;
        if (!state.loaded || !state.root.isDirectory())
            continue;
        for (const auto& tkv : state.tracks)
        {
            if (tkv.first.isEmpty())
                continue;
            out.emplace_back(state.root.getChildFile(tkv.first), tkv.second);
        }
    }
    return out;
}

void PortableCacheManager::clearMemory()
{
    std::lock_guard<std::mutex> lock(mutex);
    volumes.clear();
    explicitPortableRoots.clear();
}
