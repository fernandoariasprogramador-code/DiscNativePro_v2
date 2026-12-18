#include "FolderCacheStore.h"
#include "../audio/SectionAnalyzer.h"
#if JUCE_WINDOWS
#include <windows.h>
#endif
#include <mutex>

namespace
{
std::mutex gFolderCacheMutex;

void markFileHiddenIfSupported(const juce::File& file)
{
#if JUCE_WINDOWS
    const auto widePath = file.getFullPathName().toWideCharPointer();
    const DWORD attrs = GetFileAttributesW(widePath);
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_HIDDEN) == 0)
        SetFileAttributesW(widePath, attrs | FILE_ATTRIBUTE_HIDDEN);
#else
    juce::ignoreUnused(file);
#endif
}
} // namespace

juce::File FolderCacheStore::getCacheFileForFolder(const juce::File& folder)
{
    return folder.getChildFile(kCacheFileName);
}

bool FolderCacheStore::readEntry(const juce::File& audioFile, CachedTrackMetadata& outMeta)
{
    if (!audioFile.existsAsFile())
        return false;

    const auto cacheFile = getCacheFileForFolder(audioFile.getParentDirectory());
    if (!cacheFile.existsAsFile())
        return false;

    juce::var root;
    {
        std::lock_guard<std::mutex> lock(gFolderCacheMutex);
        root = juce::JSON::parse(cacheFile);
    }

    if (!root.isObject())
        return false;

    const auto tracksVar = root.getProperty("tracks", {});
    auto* tracksObj = tracksVar.getDynamicObject();
    if (tracksObj == nullptr)
        return false;

    const auto fileName = audioFile.getFileName();
    if (!tracksObj->hasProperty(fileName))
        return false;

    auto entryVar = tracksObj->getProperty(fileName);
    auto* entry = entryVar.getDynamicObject();
    if (entry == nullptr)
        return false;

    const juce::int64 expectedSize = static_cast<juce::int64>(entry->getProperty("fileSize"));
    const juce::int64 expectedMod = static_cast<juce::int64>(entry->getProperty("lastModifiedMs"));
    if (expectedSize != audioFile.getSize()
        || expectedMod != audioFile.getLastModificationTime().toMilliseconds())
    {
        return false;
    }

    outMeta.fileSizeBytes = expectedSize;
    outMeta.lastModifiedTime = expectedMod;
    outMeta.title = entry->getProperty("title").toString();
    outMeta.artist = entry->getProperty("artist").toString();
    outMeta.album = entry->getProperty("album").toString();
    outMeta.duration = static_cast<double>(entry->getProperty("duration"));
    outMeta.bpm = static_cast<double>(entry->getProperty("bpm"));
    const auto beatVerVar = entry->getProperty("beatDetectorVersion");
    outMeta.beatDetectorVersion = (beatVerVar.isInt() || beatVerVar.isInt64())
                                      ? juce::jmax(0, static_cast<int>(beatVerVar))
                                      : 0;
    const auto offsetVar = entry->getProperty("firstBeatOffset");
    if (offsetVar.isInt() || offsetVar.isInt64() || offsetVar.isDouble())
        outMeta.firstBeatOffset = juce::jmax(0.0, static_cast<double>(offsetVar));
    outMeta.sectionsOffset = outMeta.firstBeatOffset >= 0.0 ? outMeta.firstBeatOffset : 0.0;
    outMeta.sectionsBpm = outMeta.bpm;
    outMeta.key = entry->getProperty("key").toString();
    outMeta.structureSignature = entry->getProperty("structureSignature").toString();

    outMeta.sections.clear();
    if (auto* secArr = entry->getProperty("sections").getArray())
    {
        for (const auto& sv : *secArr)
        {
            if (auto* so = sv.getDynamicObject())
            {
                TrackSection sec;
                sec.startSec = static_cast<double>(so->getProperty("startSec"));
                sec.endSec = static_cast<double>(so->getProperty("endSec"));
                sec.type = static_cast<SectionType>(juce::jlimit(0, static_cast<int>(SectionType::Outro),
                                                                 static_cast<int>(so->getProperty("type"))));
                sec.bars = static_cast<int>(so->getProperty("bars"));
                outMeta.sections.push_back(sec);
            }
        }
    }

    if (!outMeta.sections.empty() && validTrackSections(outMeta.sections, outMeta.duration))
        outMeta.sectionsVersion = SectionAnalyzer::version;
    else
        outMeta.sections.clear();

    return true;
}

bool FolderCacheStore::writeEntry(const juce::File& audioFile, const CachedTrackMetadata& meta)
{
    if (!audioFile.existsAsFile())
        return false;

    const auto folder = audioFile.getParentDirectory();
    if (!folder.isDirectory())
        return false;

    const auto cacheFile = getCacheFileForFolder(folder);
    std::lock_guard<std::mutex> lock(gFolderCacheMutex);

    juce::var root;
    if (cacheFile.existsAsFile())
        root = juce::JSON::parse(cacheFile);

    if (!root.isObject())
        root = juce::var(new juce::DynamicObject());

    auto* rootObj = root.getDynamicObject();
    if (rootObj == nullptr)
        return false;

    rootObj->setProperty("version", kCacheVersion);

    juce::var tracksVar = rootObj->getProperty("tracks");
    if (!tracksVar.isObject())
        tracksVar = juce::var(new juce::DynamicObject());
    auto* tracksObj = tracksVar.getDynamicObject();
    if (tracksObj == nullptr)
        return false;

    auto* entryObj = new juce::DynamicObject();
    entryObj->setProperty("fileSize", audioFile.getSize());
    entryObj->setProperty("lastModifiedMs", audioFile.getLastModificationTime().toMilliseconds());
    entryObj->setProperty("title", meta.title);
    entryObj->setProperty("artist", meta.artist);
    entryObj->setProperty("album", meta.album);
    entryObj->setProperty("duration", meta.duration);
    entryObj->setProperty("bpm", meta.bpm);
    entryObj->setProperty("beatDetectorVersion", meta.beatDetectorVersion);
    entryObj->setProperty("firstBeatOffset", meta.firstBeatOffset >= 0.0
                                                 ? meta.firstBeatOffset
                                                 : juce::jmax(0.0, meta.gridFirstBeatOffset));
    entryObj->setProperty("key", meta.key);
    entryObj->setProperty("structureSignature", meta.structureSignature);

    juce::Array<juce::var> secArr;
    for (const auto& s : meta.sections)
    {
        auto* so = new juce::DynamicObject();
        so->setProperty("startSec", s.startSec);
        so->setProperty("endSec", s.endSec);
        so->setProperty("type", static_cast<int>(s.type));
        so->setProperty("bars", s.bars);
        secArr.add(juce::var(so));
    }
    entryObj->setProperty("sections", secArr);

    tracksObj->setProperty(audioFile.getFileName(), juce::var(entryObj));
    rootObj->setProperty("tracks", tracksVar);

    const bool ok = cacheFile.replaceWithText(juce::JSON::toString(root));
    if (ok)
        markFileHiddenIfSupported(cacheFile);
    return ok;
}
