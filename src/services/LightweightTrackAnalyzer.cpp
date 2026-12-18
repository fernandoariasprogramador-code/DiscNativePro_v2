#include "LightweightTrackAnalyzer.h"
#include "LibraryCacheManager.h"
#include "PortableCacheManager.h"
#include "FolderCacheStore.h"
#include "../audio/BeatDetector.h"
#include "../audio/KeyDetector.h"
#include "../audio/SectionAnalyzer.h"
#include "../audio/TrackStructureAnalyzer.h"
#include <algorithm>
#include <cmath>

LightweightDspResult runLightweightDspAnalysisForFile(
    juce::AudioFormatManager& fm,
    const juce::File& nextFile,
    bool force,
    const std::function<bool()>& shouldExit,
    bool includeSections)
{
    LightweightDspResult out;
    if (!nextFile.existsAsFile() || (shouldExit && shouldExit()))
        return out;

    std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(nextFile));
    if (reader == nullptr || (shouldExit && shouldExit()))
        return out;

    const double duration = (reader->lengthInSamples > 0 && reader->sampleRate > 0)
                                ? static_cast<double>(reader->lengthInSamples) / reader->sampleRate
                                : 0.0;

    CachedTrackMetadata cachedMeta;
    bool haveCache = PortableCacheManager::getInstance().getTrack(nextFile, cachedMeta);
    CachedTrackMetadata localMeta;
    const bool haveLocal = LibraryCacheManager::getInstance().getTrack(nextFile, localMeta);

    auto mergeMissingFrom = [](CachedTrackMetadata& dst, const CachedTrackMetadata& src)
    {
        if (dst.bpm < 40.0 && src.bpm >= 40.0) dst.bpm = src.bpm;
        if (dst.firstBeatOffset < 0.0 && src.firstBeatOffset >= 0.0) dst.firstBeatOffset = src.firstBeatOffset;
        if (dst.beatDetectorVersion == 0 && src.beatDetectorVersion > 0) dst.beatDetectorVersion = src.beatDetectorVersion;
        if (dst.gridBpm <= 0.0 && src.gridBpm > 0.0) dst.gridBpm = src.gridBpm;
        if (dst.gridFirstBeatOffset < 0.0 && src.gridFirstBeatOffset >= 0.0) dst.gridFirstBeatOffset = src.gridFirstBeatOffset;
        if ((dst.key.isEmpty() || dst.key == "--") && src.key.isNotEmpty() && src.key != "--") dst.key = src.key;
        if (dst.sections.empty() && !src.sections.empty())
        {
            dst.sections = src.sections;
            dst.structureSignature = src.structureSignature;
            dst.sectionsVersion = src.sectionsVersion;
            dst.sectionsBpm = src.sectionsBpm;
            dst.sectionsOffset = src.sectionsOffset;
        }
        if (dst.analysisVersion != TrackStructureAnalyzer::version
            && src.analysisVersion == TrackStructureAnalyzer::version
            && src.mixOutSeconds > 0.0)
        {
            dst.analysisVersion = src.analysisVersion;
            dst.introType = src.introType;
            dst.mixInSeconds = src.mixInSeconds;
            dst.mixOutSeconds = src.mixOutSeconds;
            dst.mixOutMidSeconds = src.mixOutMidSeconds;
            dst.mixOutFullSeconds = src.mixOutFullSeconds;
            dst.bestBassLoopSeconds = src.bestBassLoopSeconds;
            dst.mixOutManualOverride = src.mixOutManualOverride;
            dst.manualMixOutSeconds = src.manualMixOutSeconds;
            dst.vocalInMixWindow = src.vocalInMixWindow;
            dst.noMixZones = src.noMixZones;
            dst.energyProfile = src.energyProfile;
        }
    };

    if (!haveCache)
    {
        if (haveLocal)
        {
            cachedMeta = localMeta;
            haveCache = true;
        }
    }
    else if (haveLocal)
    {
        mergeMissingFrom(cachedMeta, localMeta);
    }

    if (!haveCache || cachedMeta.bpm < 40.0 || cachedMeta.key.isEmpty() || cachedMeta.key == "--"
        || cachedMeta.sections.empty())
    {
        CachedTrackMetadata folderMeta;
        if (FolderCacheStore::readEntry(nextFile, folderMeta))
        {
            if (!haveCache)
            {
                cachedMeta = folderMeta;
                haveCache = true;
            }
            else
            {
                mergeMissingFrom(cachedMeta, folderMeta);
            }
        }
    }

    double detectedBpm = (haveCache && !force && cachedMeta.bpm >= 40.0 && cachedMeta.bpm <= 250.0)
                            ? cachedMeta.bpm : 0.0;
    double detectedOffset = (haveCache && !force && cachedMeta.firstBeatOffset >= 0.0)
                               ? cachedMeta.firstBeatOffset : -1.0;
    int detectedBeatVer = (haveCache && !force) ? cachedMeta.beatDetectorVersion : 0;

    const double prevEffectiveBpm = (cachedMeta.gridBpm > 0.0) ? cachedMeta.gridBpm : detectedBpm;
    const double prevEffectiveOffset = (cachedMeta.gridFirstBeatOffset >= 0.0)
                                           ? cachedMeta.gridFirstBeatOffset
                                           : std::max(0.0, detectedOffset);

    const bool needBeatAnalysis = force
        || (detectedBeatVer != BeatDetector::version)
        || (detectedBpm <= 0.0);

    if (needBeatAnalysis)
    {
        auto beatRes = BeatDetector::analyze(reader.get());
        const double analyzedBpm = (beatRes.bpm >= 40.0 && beatRes.bpm <= 250.0) ? beatRes.bpm : 0.0;
        const double analyzedOffset = (analyzedBpm > 0.0 && beatRes.offset >= 0.0) ? beatRes.offset : -1.0;
        if (analyzedBpm > 0.0)
        {
            detectedBpm = analyzedBpm;
            detectedOffset = analyzedOffset;
        }
        detectedBeatVer = BeatDetector::version;
        LibraryCacheManager::getInstance().updateBeatAnalysis(
            nextFile, detectedBpm, detectedOffset, detectedBeatVer, duration);
        PortableCacheManager::getInstance().updateBeatAnalysis(
            nextFile, detectedBpm, detectedOffset, detectedBeatVer, duration);
    }

    const double effectiveBpm = (cachedMeta.gridBpm > 0.0) ? cachedMeta.gridBpm : detectedBpm;
    const double effectiveOffset = (cachedMeta.gridFirstBeatOffset >= 0.0)
                                       ? cachedMeta.gridFirstBeatOffset
                                       : std::max(0.0, detectedOffset);
    const bool gridShifted = needBeatAnalysis && effectiveBpm > 0.0
        && (std::abs(effectiveBpm - prevEffectiveBpm) > 0.15
            || std::abs(effectiveOffset - prevEffectiveOffset) > 0.010);

    juce::String detectedKey = (haveCache && !force && cachedMeta.key.isNotEmpty() && cachedMeta.key != "--")
                                 ? cachedMeta.key : juce::String();
    if (detectedKey.isEmpty() && (!shouldExit || !shouldExit()))
    {
        auto keyRes = KeyDetector::analyze(reader.get(), 45.0);
        detectedKey = (keyRes.formattedKey.isNotEmpty() && keyRes.formattedKey != "--")
                      ? keyRes.formattedKey
                      : keyRes.camelot;
    }

    juce::String structure;
    std::vector<TrackSection> sections = cachedMeta.sections;
    if (!sections.empty())
        structure = cachedMeta.structureSignature.isNotEmpty()
                        ? cachedMeta.structureSignature
                        : sectionStructureSignature(sections);
    if (includeSections && (!shouldExit || !shouldExit()))
    {
        const bool cachedSections = haveCache && !force && !gridShifted
            && cachedMeta.sectionsVersion == SectionAnalyzer::version
            && validTrackSections(cachedMeta.sections, duration);
        if (!cachedSections && effectiveBpm > 0.0)
        {
            sections = SectionAnalyzer::analyze(reader.get(), effectiveBpm, effectiveOffset,
                                                shouldExit ? shouldExit : [] { return false; });
            if (!sections.empty() && (!shouldExit || !shouldExit()))
            {
                LibraryCacheManager::getInstance().updateSections(
                    nextFile, sections, effectiveBpm, effectiveOffset);
                structure = sectionStructureSignature(sections);
            }
            else
            {
                sections.clear();
            }
        }
    }

    TrackStructureResult structResult;
    if (!shouldExit || !shouldExit())
    {
        const bool cachedStruct = haveCache && !force && !gridShifted
            && cachedMeta.analysisVersion == TrackStructureAnalyzer::version
            && isValidIntroType(cachedMeta.introType)
            && cachedMeta.mixOutSeconds > 0.0;
        if (cachedStruct)
        {
            structResult.analysisVersion = cachedMeta.analysisVersion;
            structResult.introType = cachedMeta.introType;
            structResult.mixInSeconds = cachedMeta.mixInSeconds;
            structResult.mixOutSeconds = cachedMeta.mixOutSeconds;
            structResult.mixOutMidSeconds = cachedMeta.mixOutMidSeconds > 0.0 ? cachedMeta.mixOutMidSeconds : cachedMeta.mixOutSeconds;
            structResult.mixOutFullSeconds = cachedMeta.mixOutFullSeconds > 0.0 ? cachedMeta.mixOutFullSeconds : cachedMeta.mixOutSeconds;
            structResult.bestBassLoopSeconds = cachedMeta.bestBassLoopSeconds;
            structResult.mixOutManualOverride = cachedMeta.mixOutManualOverride;
            structResult.manualMixOutSeconds = cachedMeta.manualMixOutSeconds;
            structResult.vocalInMixWindow = cachedMeta.vocalInMixWindow;
            structResult.noMixZones = cachedMeta.noMixZones;
            structResult.energyProfile = cachedMeta.energyProfile;
            structResult.valid = true;
        }
        else if (effectiveBpm > 0.0)
        {
            structResult = TrackStructureAnalyzer::analyze(reader.get(), effectiveBpm, effectiveOffset,
                                                           shouldExit ? shouldExit : [] { return false; });
            if (structResult.valid && (!shouldExit || !shouldExit()))
            {
                if (cachedMeta.mixOutManualOverride && cachedMeta.manualMixOutSeconds > 0.0)
                {
                    structResult.mixOutManualOverride = true;
                    structResult.manualMixOutSeconds = cachedMeta.manualMixOutSeconds;
                    structResult.mixOutSeconds = cachedMeta.manualMixOutSeconds;
                }
                LibraryCacheManager::getInstance().updateTrackStructureAnalysis(nextFile, structResult, duration);
            }
        }
    }

    if (shouldExit && shouldExit())
        return out;

    LibraryCacheManager::getInstance().updateBpmAndKey(nextFile, detectedBpm, detectedKey, duration);

    CachedTrackMetadata folderMeta = cachedMeta;
    folderMeta.duration = duration;
    folderMeta.lastModifiedTime = nextFile.getLastModificationTime().toMilliseconds();
    folderMeta.fileSizeBytes = nextFile.getSize();
    if (detectedBpm > 0.0) folderMeta.bpm = detectedBpm;
    if (detectedOffset >= 0.0) folderMeta.firstBeatOffset = detectedOffset;
    if (detectedBeatVer > 0) folderMeta.beatDetectorVersion = detectedBeatVer;
    if (detectedKey.isNotEmpty()) folderMeta.key = detectedKey;
    if (!sections.empty())
    {
        folderMeta.sections = std::move(sections);
        folderMeta.structureSignature = structure;
        folderMeta.sectionsVersion = SectionAnalyzer::version;
        folderMeta.sectionsBpm = effectiveBpm;
        folderMeta.sectionsOffset = effectiveOffset;
    }
    if (structResult.valid)
    {
        folderMeta.analysisVersion = structResult.analysisVersion;
        folderMeta.introType = structResult.introType;
        folderMeta.mixInSeconds = structResult.mixInSeconds;
        folderMeta.mixOutSeconds = structResult.mixOutSeconds;
        folderMeta.mixOutMidSeconds = structResult.mixOutMidSeconds;
        folderMeta.mixOutFullSeconds = structResult.mixOutFullSeconds;
        if (structResult.bestBassLoopSeconds > 0.0)
            folderMeta.bestBassLoopSeconds = structResult.bestBassLoopSeconds;
        if (structResult.mixOutManualOverride)
        {
            folderMeta.mixOutManualOverride = true;
            folderMeta.manualMixOutSeconds = structResult.manualMixOutSeconds;
        }
        folderMeta.vocalInMixWindow = structResult.vocalInMixWindow;
        folderMeta.noMixZones = structResult.noMixZones;
        folderMeta.energyProfile = structResult.energyProfile;
    }
    if (!PortableCacheManager::getInstance().storeTrack(nextFile, folderMeta, false))
        FolderCacheStore::writeEntry(nextFile, folderMeta);

    out.ok = true;
    out.meta = std::move(folderMeta);
    return out;
}
