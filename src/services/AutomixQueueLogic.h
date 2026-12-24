#pragma once

#include <juce_core/juce_core.h>
#include "AutomixBpmScorer.h"
#include "../audio/AutomixTransitionEngine.h"
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>

// Lógica pura y determinista de la cola en modo Automix IA:
//  - Identifica cada entrada de forma única por queueEntryId (soporta duplicados del mismo archivo).
//  - Retira únicamente la entrada saliente al completarse finishTransition() (o la última al finalizar).
//  - Purga pistas marcadas alreadyPlayed sin tocar nunca Deck 1 / Deck 2.
//  - Al agregar pistas nuevas, preserva anclados [ON AIR, NEXT] sin mutarlos y reordena solo
//    [Pendientes] tomando NEXT (si está cargado) u ON AIR como semilla.
namespace AutomixQueueLogic
{
struct AutomixQueueSeed
{
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::String folder;
};

struct AutomixQueueNode
{
    juce::uint64 queueEntryId { 0 };
    size_t originalIndex { 0 };
    juce::File file;
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::String folder;
    double duration { 0.0 };
    int rating { 0 };
    juce::String introType;
    double mixInSeconds { 0.0 };
    double mixOutSeconds { 0.0 };
    float meanEnergy { 0.5f };
    AutomixTransitionRecipe recipe;
    bool alreadyPlayed { false };
    bool pendingInitialAnalysisReeval { false };
};

struct AutomixQueueDeckState
{
    juce::uint64 onAirEntryId { 0 };
    juce::uint64 nextEntryId { 0 };
    juce::File onAirDeckFile;
    juce::File nextDeckFile;
    AutomixQueueSeed onAirSeed;
    AutomixQueueSeed nextSeed;
    bool hasOnAirSeed { false };
    bool hasNextSeed { false };
};

struct AutomixReorderOutcome
{
    int onAirIndex { -1 };
    int nextIndex { -1 };
    bool reorderedPending { false };
};

struct PlayedHistoryEntry
{
    juce::uint64 entryId { 0 };
    juce::File file;
    juce::String normalizedPathKey;
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::int64 playedTimestampMs { 0 };
};

using CustomChainSorterFn = std::function<std::vector<size_t>(
    const AutomixQueueSeed& seed,
    const std::vector<AutomixQueueNode>& pendingNodes,
    double pitchRangePct)>;

inline juce::String normalizePathKey(const juce::File& file)
{
    const juce::String raw = file.getFullPathName();
    if (raw.isEmpty())
        return {};
   #if JUCE_WINDOWS
    return raw.toLowerCase();
   #else
    return raw;
   #endif
}

inline int findEntryIndex(const std::vector<AutomixQueueNode>& nodes,
                          juce::uint64 preferredEntryId,
                          const juce::File& fallbackFile,
                          int excludeIdx = -1,
                          bool allowPathFallbackWhenIdMissing = true)
{
    if (preferredEntryId != 0)
    {
        for (size_t i = 0; i < nodes.size(); ++i)
        {
            if (static_cast<int>(i) == excludeIdx)
                continue;
            if (nodes[i].queueEntryId == preferredEntryId)
                return static_cast<int>(i);
        }
        if (!allowPathFallbackWhenIdMissing)
            return -1;
    }

    const juce::String targetKey = normalizePathKey(fallbackFile);
    if (targetKey.isEmpty())
        return -1;

    for (size_t i = 0; i < nodes.size(); ++i)
    {
        if (static_cast<int>(i) == excludeIdx)
            continue;
        if (normalizePathKey(nodes[i].file) == targetKey)
            return static_cast<int>(i);
    }
    return -1;
}

inline void appendPlayedHistoryEntry(std::vector<PlayedHistoryEntry>& playedHistory,
                                      const AutomixQueueNode& src,
                                      juce::int64 timestampMs = 0)
{
    const juce::String pathKey = normalizePathKey(src.file);
    if (src.queueEntryId == 0 && pathKey.isEmpty())
        return;

    if (src.queueEntryId != 0)
    {
        for (const auto& existing : playedHistory)
        {
            if (existing.entryId == src.queueEntryId)
                return;
        }
    }

    PlayedHistoryEntry entry;
    entry.entryId = src.queueEntryId;
    entry.file = src.file;
    entry.normalizedPathKey = pathKey;
    entry.title = src.title;
    entry.artist = src.artist;
    entry.bpm = src.bpm;
    entry.key = src.key;
    entry.playedTimestampMs = (timestampMs > 0) ? timestampMs : juce::Time::currentTimeMillis();
    playedHistory.push_back(std::move(entry));
}

inline bool removeOutgoingPlayedEntry(std::vector<AutomixQueueNode>& nodes,
                                      juce::uint64 onAirEntryId,
                                      const juce::File& outDeckFile)
{
    // Con queueEntryId válido, nunca borrar otra copia duplicada por ruta si el ID ya no existe.
    const int idx = (onAirEntryId != 0)
        ? findEntryIndex(nodes, onAirEntryId, {}, -1, false)
        : findEntryIndex(nodes, 0, outDeckFile, -1, true);
    if (idx < 0 || idx >= static_cast<int>(nodes.size()))
        return false;

    nodes.erase(nodes.begin() + idx);
    return true;
}

inline bool archivePlayedEntry(std::vector<AutomixQueueNode>& nodes,
                               std::vector<PlayedHistoryEntry>& playedHistory,
                               juce::uint64 outEntryId,
                               const juce::File& outDeckFile,
                               juce::uint64 protectedEntryId = 0,
                               const juce::File& protectedDeckFile = {},
                               const AutomixQueueNode* fallbackDeckMeta = nullptr,
                               juce::int64 playedTimestampMs = 0)
{
    const juce::int64 ts = (playedTimestampMs > 0) ? playedTimestampMs : juce::Time::currentTimeMillis();
    const int protectedIdx = findEntryIndex(nodes, protectedEntryId, protectedDeckFile, -1, true);

    if (outEntryId != 0 && protectedEntryId != 0 && outEntryId == protectedEntryId)
        return false;

    const int idx = (outEntryId != 0)
        ? findEntryIndex(nodes, outEntryId, {}, protectedIdx, false)
        : findEntryIndex(nodes, 0, outDeckFile, protectedIdx, true);

    if (idx >= 0 && idx < static_cast<int>(nodes.size()))
    {
        if (protectedIdx >= 0 && idx == protectedIdx)
            return false;

        appendPlayedHistoryEntry(playedHistory, nodes[static_cast<size_t>(idx)], ts);
        nodes.erase(nodes.begin() + idx);
        return true;
    }

    // Si la pista sonaba directamente desde el plato (sin fila activa correspondiente en cola),
    // registrar su ruta en playedHistory para evitar repetirla en Recomendados (sin tocar copias pendientes).
    if (outEntryId == 0 && fallbackDeckMeta != nullptr && fallbackDeckMeta->file.existsAsFile())
    {
        const auto protKey = normalizePathKey(protectedDeckFile);
        const auto outKey = normalizePathKey(fallbackDeckMeta->file);
        if (outKey.isNotEmpty() && outKey != protKey)
            appendPlayedHistoryEntry(playedHistory, *fallbackDeckMeta, ts);
    }
    return false;
}

inline int purgePlayedBeforeOnAirToHistory(std::vector<AutomixQueueNode>& nodes,
                                           std::vector<PlayedHistoryEntry>& playedHistory,
                                           juce::uint64 onAirEntryId,
                                           juce::uint64 nextEntryId,
                                           const juce::File& onAirDeckFile,
                                           const juce::File& nextDeckFile,
                                           juce::int64 playedTimestampMs = 0)
{
    const juce::int64 ts = (playedTimestampMs > 0) ? playedTimestampMs : juce::Time::currentTimeMillis();
    const int claimOnAir = findEntryIndex(nodes, onAirEntryId, onAirDeckFile, -1, true);
    const int claimNext = findEntryIndex(nodes, nextEntryId, nextDeckFile, claimOnAir, true);

    std::vector<AutomixQueueNode> kept;
    kept.reserve(nodes.size());
    int removed = 0;
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const int idx = static_cast<int>(i);
        const bool protectedSlot = (idx == claimOnAir || idx == claimNext);
        const bool beforeOnAir = (claimOnAir > 0 && idx < claimOnAir);
        if (!protectedSlot && (nodes[i].alreadyPlayed || beforeOnAir))
        {
            appendPlayedHistoryEntry(playedHistory, nodes[i], ts);
            ++removed;
            continue;
        }
        kept.push_back(std::move(nodes[i]));
    }
    if (removed > 0)
        nodes = std::move(kept);
    return removed;
}

inline int purgePlayedBeforeOnAir(std::vector<AutomixQueueNode>& nodes,
                                  juce::uint64 onAirEntryId,
                                  juce::uint64 nextEntryId,
                                  const juce::File& onAirDeckFile,
                                  const juce::File& nextDeckFile)
{
    std::vector<PlayedHistoryEntry> scratch;
    return purgePlayedBeforeOnAirToHistory(nodes, scratch, onAirEntryId, nextEntryId,
                                           onAirDeckFile, nextDeckFile);
}

inline int parseCamelotWheelDistance(const juce::String& a, const juce::String& b)
{
    auto parseCode = [](const juce::String& s, int& num, juce::String& letter) -> bool {
        const auto token = s.upToFirstOccurrenceOf("/", false, false).trim().toUpperCase();
        if (token.length() < 2)
            return false;
        const juce::juce_wchar last = token.getLastCharacter();
        if (last != 'A' && last != 'B')
            return false;
        const int n = token.dropLastCharacters(1).getIntValue();
        if (n < 1 || n > 12)
            return false;
        num = n;
        letter = juce::String::charToString(last);
        return true;
    };

    int n1 = 0, n2 = 0;
    juce::String l1, l2;
    if (!parseCode(a, n1, l1) || !parseCode(b, n2, l2))
        return 6;
    if (n1 == n2 && l1 == l2)
        return 0;
    const int diff = std::abs(n1 - n2);
    const int circ = std::min(diff, 12 - diff);
    if (circ == 1 && l1 == l2)
        return 1;
    if (n1 == n2 && l1 != l2)
        return 1;
    return circ + (l1 == l2 ? 0 : 1);
}

inline juce::String normalizeQueueArtist(const juce::String& artist)
{
    const juce::String clean = artist.trim().toLowerCase();
    if (clean.isEmpty()
        || clean == "artista local"
        || clean == "local artist"
        || clean == "unknown artist"
        || clean == "artista desconocido"
        || clean == "varios artistas"
        || clean == "various artists"
        || clean == "v.a."
        || clean == "va")
    {
        return {};
    }
    return clean;
}

inline double computeChainStepCost(double refBpm,
                                   const juce::String& refKey,
                                   const juce::String& refArtistNorm,
                                   int prevDirSign,
                                   const AutomixQueueNode& cand,
                                   double pitchRangePct,
                                   int& outNewDirSign)
{
    const AutomixBpmMatch bpmMatch = (refBpm >= 20.0 && cand.bpm >= 20.0)
        ? classifyAutomixBpmMatch(cand.bpm, refBpm, pitchRangePct)
        : AutomixBpmMatch{};

    double cost = 0.0;
    switch (bpmMatch.tier)
    {
        case AutomixBpmTier::DirectX1Preferred: cost = 0.0; break;
        case AutomixBpmTier::DirectX1Wide:      cost = 140.0; break;
        case AutomixBpmTier::HalfDoubleX2:      cost = 280.0; break;
        case AutomixBpmTier::FallbackIncompatible:
        default:
            cost = bpmMatch.isQuadrupleMultiple ? 50000.0 : 1200.0;
            break;
    }

    const double pct100 = bpmMatch.absDeltaPct * 100.0;
    cost += pct100 * 3.0 + pct100 * pct100 * 6.0;

    int candDir = 0;
    if (bpmMatch.signedDeltaPct > 0.0025)
        candDir = 1;
    else if (bpmMatch.signedDeltaPct < -0.0025)
        candDir = -1;

    outNewDirSign = (candDir != 0) ? candDir : prevDirSign;
    if (prevDirSign != 0 && candDir != 0 && candDir != prevDirSign)
        cost += 22.0;

    const int kDist = parseCamelotWheelDistance(refKey, cand.key);
    if (kDist == 0)
        cost -= 14.0;
    else if (kDist == 1)
        cost -= 10.0;
    else if (kDist == 2)
        cost -= 2.5;

    const juce::String candArtistNorm = normalizeQueueArtist(cand.artist);
    if (refArtistNorm.isNotEmpty() && candArtistNorm.isNotEmpty() && candArtistNorm == refArtistNorm)
        cost += 5.0;

    cost -= static_cast<double>(juce::jlimit(0, 5, cand.rating)) * 0.4;
    return cost;
}

inline std::vector<size_t> sortPendingQueue(
    const AutomixQueueSeed& anchorTrack,
    const std::vector<AutomixQueueNode>& pendingTracks,
    double pitchRangePct = 10.0)
{
    std::vector<size_t> order;
    if (pendingTracks.empty())
        return order;

    order.reserve(pendingTracks.size());

    std::vector<size_t> validIndices;
    std::vector<size_t> unknownBpmIndices;
    validIndices.reserve(pendingTracks.size());
    unknownBpmIndices.reserve(pendingTracks.size());

    for (size_t i = 0; i < pendingTracks.size(); ++i)
    {
        if (std::isfinite(pendingTracks[i].bpm) && pendingTracks[i].bpm >= 20.0)
            validIndices.push_back(i);
        else
            unknownBpmIndices.push_back(i);
    }

    if (!validIndices.empty())
    {
        std::vector<size_t> validChain;
        validChain.reserve(validIndices.size());
        std::vector<bool> usedValid(validIndices.size(), false);

        double refBpm = anchorTrack.bpm;
        juce::String refKey = anchorTrack.key;
        juce::String refArtistNorm = normalizeQueueArtist(anchorTrack.artist);
        int prevDirSign = 0;
        const bool anchorHasBpm = (std::isfinite(anchorTrack.bpm) && anchorTrack.bpm >= 20.0);

        // Si no hay ningún deck cargado con BPM válido, comenzar cerca del percentil ~27.5%
        // para favorecer una progresión natural hacia arriba.
        if (!anchorHasBpm)
        {
            std::vector<double> bpms;
            bpms.reserve(validIndices.size());
            for (size_t vIdx : validIndices)
                bpms.push_back(pendingTracks[vIdx].bpm);
            std::sort(bpms.begin(), bpms.end());

            const size_t pctPos = static_cast<size_t>(std::llround(0.275 * static_cast<double>(bpms.size() - 1)));
            const double targetBpm = bpms[std::min(pctPos, bpms.size() - 1)];

            size_t bestPos = 0;
            double bestDist = 1e18;
            for (size_t j = 0; j < validIndices.size(); ++j)
            {
                const auto& node = pendingTracks[validIndices[j]];
                double d = std::abs(node.bpm - targetBpm);
                if (node.key.isNotEmpty() && node.key != "--")
                    d -= 0.05;
                d -= static_cast<double>(juce::jlimit(0, 5, node.rating)) * 0.01;
                if (d < bestDist - 1e-9)
                {
                    bestDist = d;
                    bestPos = j;
                }
            }

            usedValid[bestPos] = true;
            const size_t startNodeIdx = validIndices[bestPos];
            validChain.push_back(startNodeIdx);
            const auto& starter = pendingTracks[startNodeIdx];
            refBpm = starter.bpm;
            if (starter.key.isNotEmpty() && starter.key != "--")
                refKey = starter.key;
            refArtistNorm = normalizeQueueArtist(starter.artist);
            prevDirSign = 1; // favorecer progresión natural ascendente desde el percentil ~27%
        }

        while (validChain.size() < validIndices.size())
        {
            size_t bestPos = validIndices.size();
            double bestCost = 1e18;
            int bestNextDir = prevDirSign;

            for (size_t j = 0; j < validIndices.size(); ++j)
            {
                if (usedValid[j])
                    continue;
                int candNextDir = prevDirSign;
                const double cost = computeChainStepCost(
                    refBpm, refKey, refArtistNorm, prevDirSign,
                    pendingTracks[validIndices[j]], pitchRangePct, candNextDir);
                if (bestPos == validIndices.size() || cost < bestCost - 1e-9)
                {
                    bestCost = cost;
                    bestPos = j;
                    bestNextDir = candNextDir;
                }
            }

            if (bestPos >= validIndices.size())
                break;

            usedValid[bestPos] = true;
            const size_t pickedIdx = validIndices[bestPos];
            validChain.push_back(pickedIdx);
            const auto& picked = pendingTracks[pickedIdx];
            refBpm = picked.bpm;
            if (picked.key.isNotEmpty() && picked.key != "--")
                refKey = picked.key;
            refArtistNorm = normalizeQueueArtist(picked.artist);
            prevDirSign = bestNextDir;
        }

        // Mejora local 2-opt rápida (<= 100 pistas) para eliminar cualquier zigzag residual
        if (validChain.size() >= 4 && validChain.size() <= 100)
        {
            auto evalSequenceCost = [&](const std::vector<size_t>& seq) -> double {
                double cBpm = anchorHasBpm ? anchorTrack.bpm : pendingTracks[seq[0]].bpm;
                juce::String cKey = anchorHasBpm ? anchorTrack.key : pendingTracks[seq[0]].key;
                juce::String cArtist = anchorHasBpm
                    ? normalizeQueueArtist(anchorTrack.artist)
                    : normalizeQueueArtist(pendingTracks[seq[0]].artist);
                int cDir = anchorHasBpm ? 0 : 1;
                double total = 0.0;
                const size_t startAt = anchorHasBpm ? 0 : 1;
                for (size_t k = startAt; k < seq.size(); ++k)
                {
                    int nextDir = cDir;
                    const auto& n = pendingTracks[seq[k]];
                    total += computeChainStepCost(cBpm, cKey, cArtist, cDir, n, pitchRangePct, nextDir);
                    cBpm = n.bpm;
                    if (n.key.isNotEmpty() && n.key != "--")
                        cKey = n.key;
                    cArtist = normalizeQueueArtist(n.artist);
                    cDir = nextDir;
                }
                return total;
            };

            double bestSeqCost = evalSequenceCost(validChain);
            std::vector<size_t> trial = validChain;
            const size_t minSwapIdx = anchorHasBpm ? 0 : 1;
            for (int pass = 0; pass < 4; ++pass)
            {
                bool improved = false;
                for (size_t i = minSwapIdx; i + 1 < validChain.size(); ++i)
                {
                    for (size_t j = i + 1; j < validChain.size(); ++j)
                    {
                        trial = validChain;
                        std::reverse(trial.begin() + static_cast<std::ptrdiff_t>(i),
                                     trial.begin() + static_cast<std::ptrdiff_t>(j + 1));
                        const double candCost = evalSequenceCost(trial);
                        if (candCost < bestSeqCost - 1e-6)
                        {
                            bestSeqCost = candCost;
                            validChain = std::move(trial);
                            improved = true;
                        }
                    }
                }
                if (!improved)
                    break;
            }
        }

        for (size_t idx : validChain)
            order.push_back(idx);
    }

    // Pistas sin BPM (<= 0): siempre al final en su orden relativo original
    for (size_t idx : unknownBpmIndices)
        order.push_back(idx);

    return order;
}

inline std::vector<size_t> orderPendingWithBpmScorerChain(
    const AutomixQueueSeed& initialSeed,
    const std::vector<AutomixQueueNode>& pendingNodes,
    double pitchRangePct = 10.0)
{
    return sortPendingQueue(initialSeed, pendingNodes, pitchRangePct);
}

inline AutomixReorderOutcome reorderPendingInAutomixAiMode(
    std::vector<AutomixQueueNode>& nodes,
    const AutomixQueueDeckState& state,
    const CustomChainSorterFn& customSorter = {},
    double pitchRangePct = 10.0)
{
    AutomixReorderOutcome outcome;
    if (nodes.empty())
        return outcome;

    const int onAirIdx = findEntryIndex(nodes, state.onAirEntryId, state.onAirDeckFile, -1, true);
    const int nextIdx = findEntryIndex(nodes, state.nextEntryId, state.nextDeckFile, onAirIdx, true);

    std::vector<AutomixQueueNode> anchored;
    anchored.reserve(2);
    if (onAirIdx >= 0)
    {
        outcome.onAirIndex = static_cast<int>(anchored.size());
        anchored.push_back(nodes[static_cast<size_t>(onAirIdx)]);
    }
    if (nextIdx >= 0)
    {
        outcome.nextIndex = static_cast<int>(anchored.size());
        anchored.push_back(nodes[static_cast<size_t>(nextIdx)]);
    }

    std::vector<AutomixQueueNode> pending;
    pending.reserve(nodes.size() - anchored.size());
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const int idx = static_cast<int>(i);
        if (idx == onAirIdx || idx == nextIdx)
            continue;
        pending.push_back(std::move(nodes[i]));
    }

    if (pending.size() > 1)
    {
        auto seedFromNode = [](const AutomixQueueNode& n) -> AutomixQueueSeed {
            return { n.title, n.artist, n.bpm, n.key, n.folder };
        };

        AutomixQueueSeed seed;
        if (state.hasNextSeed)
            seed = state.nextSeed;
        else if (nextIdx >= 0)
            seed = seedFromNode(anchored[static_cast<size_t>(outcome.nextIndex)]);
        else if (state.hasOnAirSeed)
            seed = state.onAirSeed;
        else if (onAirIdx >= 0)
            seed = seedFromNode(anchored[static_cast<size_t>(outcome.onAirIndex)]);

        const std::vector<size_t> orderedIdx = customSorter
            ? customSorter(seed, pending, pitchRangePct)
            : orderPendingWithBpmScorerChain(seed, pending, pitchRangePct);

        std::vector<bool> placed(pending.size(), false);
        std::vector<AutomixQueueNode> reorderedPending;
        reorderedPending.reserve(pending.size());

        for (size_t pIdx : orderedIdx)
        {
            if (pIdx < pending.size() && !placed[pIdx])
            {
                placed[pIdx] = true;
                reorderedPending.push_back(std::move(pending[pIdx]));
            }
        }
        // Garantizar integridad total ante duplicados omitidos o pistas aún sin BPM/Key
        for (size_t i = 0; i < pending.size(); ++i)
        {
            if (!placed[i])
                reorderedPending.push_back(std::move(pending[i]));
        }
        pending = std::move(reorderedPending);
        outcome.reorderedPending = true;
    }

    nodes.clear();
    nodes.reserve(anchored.size() + pending.size());
    for (auto& a : anchored)
        nodes.push_back(std::move(a));
    for (auto& p : pending)
        nodes.push_back(std::move(p));

    return outcome;
}
} // namespace AutomixQueueLogic
