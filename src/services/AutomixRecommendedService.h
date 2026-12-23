#pragma once

#include <juce_core/juce_core.h>
#include "AutomixBpmScorer.h"
#include "AutomixQueueLogic.h"
#include "CachedTrackMetadata.h"
#include "LanguageManager.h"
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace AutomixRecommended
{
enum class RecommendedSeedMode
{
    ContinueQueue,
    MixNow
};

enum class HarmonicAffinity
{
    Exact = 0,
    Adjacent = 1,
    Relative = 2,
    Compatible = 3,
    Distant = 4,
    Unknown = 5
};

struct RecommendedSeedInfo
{
    bool valid { false };
    juce::File file;
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    float meanEnergy { -1.0f };
    juce::String originTag;
};

struct RecommendedDeckSnapshot
{
    bool loaded { false };
    juce::File file;
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    float meanEnergy { -1.0f };
};

struct RecommendedQueueEntry
{
    juce::uint64 queueEntryId { 0 };
    juce::File file;
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    float meanEnergy { -1.0f };
};

struct RecommendedSeedSet
{
    RecommendedSeedInfo continueQueueSeed;
    RecommendedSeedInfo mixNowSeed;
    RecommendedSeedInfo selectedFallbackSeed;
    bool hasSeparateOptions { false };

    const RecommendedSeedInfo& activeSeed(RecommendedSeedMode mode) const
    {
        if (mode == RecommendedSeedMode::MixNow)
        {
            if (mixNowSeed.valid)
                return mixNowSeed;
            if (continueQueueSeed.valid)
                return continueQueueSeed;
            return selectedFallbackSeed;
        }
        if (continueQueueSeed.valid)
            return continueQueueSeed;
        if (mixNowSeed.valid)
            return mixNowSeed;
        return selectedFallbackSeed;
    }

    bool hasAnyValidSeed() const
    {
        return continueQueueSeed.valid || mixNowSeed.valid || selectedFallbackSeed.valid;
    }
};

struct CachedTrackCandidate
{
    juce::File file;
    CachedTrackMetadata meta;
    juce::String sourceDiskOrFolder;
};

struct RecommendedTrackResult
{
    juce::File file;
    juce::String title;
    juce::String artist;
    juce::String diskOrFolder;
    double bpm { 0.0 };
    double duration { 0.0 };
    juce::String key;
    juce::String structureSignature;
    float meanEnergy { -1.0f };
    int rating { 0 };
    AutomixBpmMatch bpmMatch;
    HarmonicAffinity harmonicAffinity { HarmonicAffinity::Unknown };
    int score { 0 };
    juce::String reasonEs;
    juce::String reasonEn;
};

struct RecommendationBatch
{
    std::vector<RecommendedTrackResult> items;
    int eligibleCount { 0 };
    RecommendedSeedInfo usedSeed;
};

inline float computeMeanEnergy(const std::vector<float>& profile)
{
    if (profile.empty())
        return -1.0f;
    double sum = 0.0;
    int count = 0;
    for (float v : profile)
    {
        if (std::isfinite(v))
        {
            sum += juce::jlimit(0.0f, 1.0f, v);
            ++count;
        }
    }
    if (count <= 0)
        return -1.0f;
    return static_cast<float>(sum / static_cast<double>(count));
}

inline juce::String normalizeMetaToken(const juce::String& text)
{
    juce::String s = text.toLowerCase().trim();
    juce::String clean;
    clean.preallocateBytes(static_cast<size_t>(s.length()) + 4);
    bool lastWasSpace = true;
    for (int i = 0; i < s.length(); ++i)
    {
        const auto ch = s[i];
        if (juce::CharacterFunctions::isLetterOrDigit(ch))
        {
            clean += ch;
            lastWasSpace = false;
        }
        else if (!lastWasSpace)
        {
            clean += ' ';
            lastWasSpace = true;
        }
    }
    return clean.trim();
}

inline bool isGenericArtistName(const juce::String& normArtist)
{
    return normArtist.isEmpty()
        || normArtist == "artista local"
        || normArtist == "local artist"
        || normArtist == "unknown"
        || normArtist == "unknown artist"
        || normArtist == "desconocido";
}

inline bool parseCamelotCode(const juce::String& keyText, int& outNum, juce::String& outLetter)
{
    const auto token = keyText.upToFirstOccurrenceOf("/", false, false).trim().toUpperCase();
    if (token.length() < 2)
        return false;
    const auto last = token.getLastCharacter();
    if (last != 'A' && last != 'B')
        return false;
    const int n = token.dropLastCharacters(1).getIntValue();
    if (n < 1 || n > 12)
        return false;
    outNum = n;
    outLetter = juce::String::charToString(last);
    return true;
}

inline HarmonicAffinity evaluateHarmonicAffinity(const juce::String& seedKey, const juce::String& candKey)
{
    int n1 = 0, n2 = 0;
    juce::String l1, l2;
    if (!parseCamelotCode(seedKey, n1, l1) || !parseCamelotCode(candKey, n2, l2))
        return HarmonicAffinity::Unknown;

    if (n1 == n2 && l1 == l2)
        return HarmonicAffinity::Exact;
    if (n1 == n2 && l1 != l2)
        return HarmonicAffinity::Relative;

    const int diff = std::abs(n1 - n2);
    const int circ = std::min(diff, 12 - diff);
    if (circ == 1 && l1 == l2)
        return HarmonicAffinity::Adjacent;
    if ((circ == 2 && l1 == l2) || (circ == 1 && l1 != l2))
        return HarmonicAffinity::Compatible;
    return HarmonicAffinity::Distant;
}

inline int harmonicScoreBonus(HarmonicAffinity affinity)
{
    switch (affinity)
    {
        case HarmonicAffinity::Exact:      return 32;
        case HarmonicAffinity::Relative:   return 26;
        case HarmonicAffinity::Adjacent:   return 25;
        case HarmonicAffinity::Compatible: return 9;
        case HarmonicAffinity::Distant:    return 0;
        case HarmonicAffinity::Unknown:
        default:                           return 0;
    }
}

inline juce::String dedupSignatureKey(const juce::String& title,
                                      const juce::String& artist,
                                      double duration,
                                      const juce::File& file)
{
    const auto normTitle = normalizeMetaToken(title);
    const auto normArtist = normalizeMetaToken(artist);
    if (normTitle.isNotEmpty() && !isGenericArtistName(normArtist))
        return normTitle + "|" + normArtist;
    if (normTitle.isNotEmpty())
        return normTitle + "|" + juce::String(static_cast<int>(std::round(std::max(0.0, duration))));
    return AutomixQueueLogic::normalizePathKey(file);
}

inline juce::String formatBpmDeltaBadge(const AutomixBpmMatch& match, double rawCandBpm = 0.0)
{
    const double pct = match.signedDeltaPct * 100.0;
    const juce::String pctStr = (pct >= 0.0 ? "+" : "") + juce::String(pct, 1) + "%";
    if (match.isHalfOrDouble)
    {
        const bool isDiv2 = (rawCandBpm > 0.0 && match.matchedBpm < rawCandBpm * 0.75);
        const char* mulTag = isDiv2 ? "\xc3\xb7" "2 (" : "\xc3\x97" "2 (";
        return juce::String::fromUTF8(mulTag) + pctStr + ")";
    }
    return pctStr;
}

inline juce::String extractShortDiskOrFolder(const juce::File& file,
                                             const juce::String& explicitFolderLabel,
                                             const juce::File& portableVolumeRoot = {})
{
    if (explicitFolderLabel.isNotEmpty()
        && explicitFolderLabel != "Todas las Pistas"
        && explicitFolderLabel != "All Tracks")
    {
        const int slashPos = explicitFolderLabel.lastIndexOf(" / ");
        if (slashPos >= 0 && slashPos + 3 < explicitFolderLabel.length())
        {
            const auto tail = explicitFolderLabel.substring(slashPos + 3).trim();
            const int prevSlash = explicitFolderLabel.substring(0, slashPos).lastIndexOf(" / ");
            const auto head = (prevSlash >= 0)
                ? explicitFolderLabel.substring(prevSlash + 3, slashPos).trim()
                : explicitFolderLabel.substring(0, slashPos).trim();
            if (head.isNotEmpty() && tail.isNotEmpty())
                return head + " / " + tail;
        }
        return explicitFolderLabel;
    }

    const auto parent = file.getParentDirectory();
    const auto parentName = parent.getFileName().trim();
    if (portableVolumeRoot.isDirectory())
    {
        juce::String volName = portableVolumeRoot.getFileName().trim();
        if (volName.isEmpty())
            volName = portableVolumeRoot.getFullPathName().upToFirstOccurrenceOf("\\", false, false).trim();
        if (volName.isNotEmpty() && parent != portableVolumeRoot && parentName.isNotEmpty())
            return volName + " / " + parentName;
        if (volName.isNotEmpty())
            return volName;
    }
    return parentName;
}

inline RecommendedSeedSet resolveRecommendedSeeds(
    const std::vector<RecommendedQueueEntry>& queue,
    juce::uint64 onAirEntryId,
    juce::uint64 nextEntryId,
    const RecommendedDeckSnapshot& onAirDeck,
    const RecommendedDeckSnapshot& nextDeck,
    const RecommendedSeedInfo& selectedFallback = {})
{
    RecommendedSeedSet out;

    auto seedFromDeck = [](const RecommendedDeckSnapshot& d, const juce::String& tag) -> RecommendedSeedInfo {
        RecommendedSeedInfo info;
        if (!d.loaded)
            return info;
        info.valid = (d.file != juce::File() || d.title.isNotEmpty() || d.bpm >= 20.0);
        info.file = d.file;
        info.title = d.title.isNotEmpty() ? d.title : d.file.getFileNameWithoutExtension();
        info.artist = d.artist;
        info.bpm = d.bpm;
        info.key = d.key;
        info.meanEnergy = d.meanEnergy;
        info.originTag = tag;
        return info;
    };

    if (nextDeck.loaded)
        out.mixNowSeed = seedFromDeck(nextDeck, "NEXT");
    else if (onAirDeck.loaded)
        out.mixNowSeed = seedFromDeck(onAirDeck, "ON AIR");

    // Localizar qué filas de la cola corresponden a ON AIR / NEXT
    std::vector<AutomixQueueLogic::AutomixQueueNode> nodes;
    nodes.reserve(queue.size());
    for (size_t i = 0; i < queue.size(); ++i)
    {
        AutomixQueueLogic::AutomixQueueNode n;
        n.queueEntryId = queue[i].queueEntryId;
        n.file = queue[i].file;
        nodes.push_back(std::move(n));
    }

    const int onAirIdx = (onAirDeck.loaded || onAirEntryId != 0)
        ? AutomixQueueLogic::findEntryIndex(nodes, onAirEntryId, onAirDeck.file, -1, true)
        : -1;
    const int nextIdx = (nextDeck.loaded || nextEntryId != 0)
        ? AutomixQueueLogic::findEntryIndex(nodes, nextEntryId, nextDeck.file, onAirIdx, true)
        : -1;

    int lastPendingIdx = -1;
    int lastPendingWithBpmIdx = -1;
    for (int i = static_cast<int>(queue.size()) - 1; i >= 0; --i)
    {
        if (i == onAirIdx || i == nextIdx)
            continue;
        if (lastPendingIdx < 0)
            lastPendingIdx = i;
        if (queue[static_cast<size_t>(i)].bpm >= 20.0)
        {
            lastPendingWithBpmIdx = i;
            break;
        }
    }

    const int pickedPendingIdx = (lastPendingWithBpmIdx >= 0) ? lastPendingWithBpmIdx : lastPendingIdx;
    bool hasDistinctPending = false;
    if (pickedPendingIdx >= 0)
    {
        const auto& q = queue[static_cast<size_t>(pickedPendingIdx)];
        out.continueQueueSeed.valid = (q.file != juce::File() || q.title.isNotEmpty() || q.bpm >= 20.0);
        out.continueQueueSeed.file = q.file;
        out.continueQueueSeed.title = q.title.isNotEmpty() ? q.title : q.file.getFileNameWithoutExtension();
        out.continueQueueSeed.artist = q.artist;
        out.continueQueueSeed.bpm = q.bpm;
        out.continueQueueSeed.key = q.key;
        out.continueQueueSeed.meanEnergy = q.meanEnergy;
        out.continueQueueSeed.originTag = LanguageManager::trUtf8("Cola", "Queue");
        hasDistinctPending = out.continueQueueSeed.valid;
    }

    if (!out.continueQueueSeed.valid && out.mixNowSeed.valid)
        out.continueQueueSeed = out.mixNowSeed;

    out.selectedFallbackSeed = selectedFallback;

    if (hasDistinctPending && out.mixNowSeed.valid)
    {
        const auto pPending = AutomixQueueLogic::normalizePathKey(out.continueQueueSeed.file);
        const auto pMixNow = AutomixQueueLogic::normalizePathKey(out.mixNowSeed.file);
        out.hasSeparateOptions = pPending.isEmpty() || pMixNow.isEmpty() || (pPending != pMixNow);
    }

    return out;
}

inline std::unordered_set<juce::String> buildExcludedPathSet(
    const RecommendedDeckSnapshot& deck1,
    const RecommendedDeckSnapshot& deck2,
    const std::vector<RecommendedQueueEntry>& queue,
    const RecommendedSeedInfo& seed)
{
    std::unordered_set<juce::String> excluded;
    auto insertFile = [&](const juce::File& f) {
        const auto k = AutomixQueueLogic::normalizePathKey(f);
        if (k.isNotEmpty())
            excluded.insert(k);
    };
    insertFile(deck1.file);
    insertFile(deck2.file);
    insertFile(seed.file);
    for (const auto& q : queue)
        insertFile(q.file);
    return excluded;
}

inline RecommendationBatch recommendTopTracks(
    const std::vector<CachedTrackCandidate>& candidates,
    const std::unordered_set<juce::String>& excludedPaths,
    const RecommendedSeedInfo& seed,
    double pitchRangePct = 10.0,
    int maxResults = 10,
    const juce::File& excludedTempFolder = {})
{
    RecommendationBatch batch;
    batch.usedSeed = seed;
    if (!seed.valid || maxResults <= 0)
        return batch;

    std::unordered_set<juce::String> seenPaths;
    std::unordered_set<juce::String> seenSignatures;
    seenPaths.reserve(candidates.size());
    seenSignatures.reserve(candidates.size());

    // Excluir también la semilla por título+artista aunque provenga de otro disco
    if (seed.title.isNotEmpty())
    {
        seenSignatures.insert(dedupSignatureKey(seed.title, seed.artist, 0.0, seed.file));
    }

    struct ScoredEntry
    {
        RecommendedTrackResult result;
        juce::String normArtist;
        juce::String normFolderKey;
        size_t originalOrder { 0 };
        int tierWeight { 0 };
    };

    std::vector<ScoredEntry> pool;
    pool.reserve(candidates.size());

    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const auto& cand = candidates[i];
        const auto& f = cand.file;
        const auto& meta = cand.meta;

        if (!f.existsAsFile() || f.getSize() <= 0)
            continue;

        if (excludedTempFolder.isDirectory() && f.isAChildOf(excludedTempFolder))
            continue;

        const juce::String pathKey = AutomixQueueLogic::normalizePathKey(f);
        if (pathKey.isEmpty() || excludedPaths.count(pathKey) > 0)
            continue;

        if (!std::isfinite(meta.bpm) || meta.bpm < 20.0)
            continue;

        const juce::String title = meta.title.isNotEmpty()
            ? meta.title
            : f.getFileNameWithoutExtension().replaceCharacter('_', ' ');
        const juce::String artist = meta.artist;
        const juce::String sigKey = dedupSignatureKey(title, artist, meta.duration, f);

        if (seenPaths.count(pathKey) > 0)
            continue;
        if (sigKey.isNotEmpty() && seenSignatures.count(sigKey) > 0)
            continue;

        AutomixBpmMatch bpmMatch;
        if (seed.bpm >= 20.0)
        {
            bpmMatch = classifyAutomixBpmMatch(meta.bpm, seed.bpm, pitchRangePct);
            if (bpmMatch.isQuadrupleMultiple || bpmMatch.tier == AutomixBpmTier::FallbackIncompatible)
                continue;
        }
        else
        {
            bpmMatch.tier = AutomixBpmTier::DirectX1Preferred;
            bpmMatch.matchedBpm = meta.bpm;
            bpmMatch.absDeltaPct = 0.0;
        }

        seenPaths.insert(pathKey);
        if (sigKey.isNotEmpty())
            seenSignatures.insert(sigKey);

        int score = 0;
        int tierWeight = 200;
        if (seed.bpm >= 20.0)
        {
            switch (bpmMatch.tier)
            {
                case AutomixBpmTier::DirectX1Preferred:
                    tierWeight = 220;
                    score += juce::jmax(14, 42 - static_cast<int>(std::round(bpmMatch.absDeltaPct * 260.0)));
                    break;
                case AutomixBpmTier::DirectX1Wide:
                    tierWeight = 150;
                    score += juce::jmax(6, 20 - static_cast<int>(std::round(bpmMatch.absDeltaPct * 110.0)));
                    break;
                case AutomixBpmTier::HalfDoubleX2:
                    tierWeight = 110;
                    score += juce::jmax(4, 16 - static_cast<int>(std::round(bpmMatch.absDeltaPct * 110.0)));
                    break;
                case AutomixBpmTier::FallbackIncompatible:
                default:
                    continue;
            }
        }

        int kNum = 0;
        juce::String kLet;
        const bool candHasValidKey = parseCamelotCode(meta.key, kNum, kLet);
        if (candHasValidKey)
            score += 6;

        const HarmonicAffinity harm = evaluateHarmonicAffinity(seed.key, meta.key);
        score += harmonicScoreBonus(harm);

        const bool hasStructure = (!meta.sections.empty()
                                   || meta.structureSignature.isNotEmpty()
                                   || meta.analysisVersion > 0);
        if (hasStructure)
            score += 4;

        const float candEnergy = computeMeanEnergy(meta.energyProfile);
        if (candEnergy >= 0.0f)
        {
            score += 4;
            if (seed.meanEnergy >= 0.0f)
            {
                const float diffE = std::abs(candEnergy - seed.meanEnergy);
                score += std::max(0, 10 - static_cast<int>(std::round(diffE * 20.0f)));
            }
        }

        score += juce::jlimit(0, 5, meta.rating) * 2;

        // Motivos legibles para tooltip ES / EN
        juce::StringArray reasonsEs, reasonsEn;
        if (seed.bpm >= 20.0)
        {
            const juce::String deltaStr = formatBpmDeltaBadge(bpmMatch, meta.bpm);
            if (bpmMatch.isHalfOrDouble)
            {
                reasonsEs.add("BPM compatible (" + deltaStr + ")");
                reasonsEn.add("Compatible BPM (" + deltaStr + ")");
            }
            else if (bpmMatch.absDeltaPct <= 0.025)
            {
                reasonsEs.add("BPM muy cercano (" + deltaStr + ")");
                reasonsEn.add("Close BPM (" + deltaStr + ")");
            }
            else
            {
                reasonsEs.add("BPM en rango (" + deltaStr + ")");
                reasonsEn.add("BPM in range (" + deltaStr + ")");
            }
        }

        auto cleanCode = [](const juce::String& k) {
            return k.upToFirstOccurrenceOf("/", false, false).trim().toUpperCase();
        };
        const juce::String seedCode = cleanCode(seed.key);
        const juce::String candCode = cleanCode(meta.key);

        if (harm == HarmonicAffinity::Exact && seedCode.isNotEmpty() && candCode.isNotEmpty())
        {
            reasonsEs.add("Misma key (" + candCode + ")");
            reasonsEn.add("Same key (" + candCode + ")");
        }
        else if (harm == HarmonicAffinity::Relative && seedCode.isNotEmpty() && candCode.isNotEmpty())
        {
            reasonsEs.add("Relativa mayor/menor (" + seedCode + " -> " + candCode + ")");
            reasonsEn.add("Relative key (" + seedCode + " -> " + candCode + ")");
        }
        else if (harm == HarmonicAffinity::Adjacent && seedCode.isNotEmpty() && candCode.isNotEmpty())
        {
            reasonsEs.add("Key compatible (" + seedCode + " -> " + candCode + ")");
            reasonsEn.add("Compatible key (" + seedCode + " -> " + candCode + ")");
        }
        else if (harm == HarmonicAffinity::Compatible && seedCode.isNotEmpty() && candCode.isNotEmpty())
        {
            reasonsEs.add(juce::String::fromUTF8("Transición armónica (") + seedCode + " -> " + candCode + ")");
            reasonsEn.add("Harmonic transition (" + seedCode + " -> " + candCode + ")");
        }

        if (candEnergy >= 0.0f && seed.meanEnergy >= 0.0f && std::abs(candEnergy - seed.meanEnergy) <= 0.15f)
        {
            reasonsEs.add(juce::String::fromUTF8("Energía similar"));
            reasonsEn.add("Similar energy");
        }

        RecommendedTrackResult r;
        r.file = f;
        r.title = title;
        r.artist = artist.isNotEmpty() ? artist : "Artista Local";
        r.diskOrFolder = cand.sourceDiskOrFolder.isNotEmpty()
            ? cand.sourceDiskOrFolder
            : extractShortDiskOrFolder(f, {});
        r.bpm = meta.bpm;
        r.duration = meta.duration;
        r.key = meta.key;
        r.structureSignature = meta.structureSignature;
        r.meanEnergy = candEnergy;
        r.rating = meta.rating;
        r.bpmMatch = bpmMatch;
        r.harmonicAffinity = harm;
        r.score = score;
        r.reasonEs = reasonsEs.joinIntoString(juce::String::fromUTF8(" · "));
        r.reasonEn = reasonsEn.joinIntoString(juce::String::fromUTF8(" · "));

        ScoredEntry entry;
        entry.result = std::move(r);
        const auto normArt = normalizeMetaToken(artist);
        entry.normArtist = isGenericArtistName(normArt) ? juce::String() : normArt;
        entry.normFolderKey = AutomixQueueLogic::normalizePathKey(f.getParentDirectory());
        entry.originalOrder = i;
        entry.tierWeight = tierWeight;
        pool.push_back(std::move(entry));
    }

    batch.eligibleCount = static_cast<int>(pool.size());
    if (pool.empty())
        return batch;

    std::stable_sort(pool.begin(), pool.end(), [](const ScoredEntry& a, const ScoredEntry& b) {
        if (a.tierWeight != b.tierWeight)
            return a.tierWeight > b.tierWeight;
        if (a.result.score != b.result.score)
            return a.result.score > b.result.score;
        if (std::abs(a.result.bpmMatch.absDeltaPct - b.result.bpmMatch.absDeltaPct) > 1e-6)
            return a.result.bpmMatch.absDeltaPct < b.result.bpmMatch.absDeltaPct;
        return a.originalOrder < b.originalOrder;
    });

    const int takeCount = juce::jmin(maxResults, static_cast<int>(pool.size()));
    std::vector<bool> picked(pool.size(), false);
    std::unordered_map<juce::String, int> artistCounts;
    std::unordered_map<juce::String, int> folderCounts;

    batch.items.reserve(static_cast<size_t>(takeCount));
    for (int step = 0; step < takeCount; ++step)
    {
        size_t bestIdx = 0;
        int bestAdjusted = -999999;
        bool foundAny = false;

        for (size_t idx = 0; idx < pool.size(); ++idx)
        {
            if (picked[idx])
                continue;

            const auto& e = pool[idx];
            int penalty = 0;
            if (e.normArtist.isNotEmpty())
            {
                const int ac = artistCounts[e.normArtist];
                if (ac == 1)
                    penalty += 12;
                else if (ac >= 2)
                    penalty += ac * 16;
            }
            if (e.normFolderKey.isNotEmpty())
            {
                const int fc = folderCounts[e.normFolderKey];
                if (fc >= 2)
                    penalty += (fc - 1) * 7;
            }

            const int adjusted = e.tierWeight + e.result.score - penalty;
            if (!foundAny || adjusted > bestAdjusted)
            {
                foundAny = true;
                bestAdjusted = adjusted;
                bestIdx = idx;
            }
        }

        if (!foundAny)
            break;

        picked[bestIdx] = true;
        const auto& chosen = pool[bestIdx];
        if (chosen.normArtist.isNotEmpty())
            artistCounts[chosen.normArtist] += 1;
        if (chosen.normFolderKey.isNotEmpty())
            folderCounts[chosen.normFolderKey] += 1;
        batch.items.push_back(chosen.result);
    }

    return batch;
}
} // namespace AutomixRecommended
