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

inline int purgePlayedBeforeOnAir(std::vector<AutomixQueueNode>& nodes,
                                  juce::uint64 onAirEntryId,
                                  juce::uint64 nextEntryId,
                                  const juce::File& onAirDeckFile,
                                  const juce::File& nextDeckFile)
{
    const int claimOnAir = findEntryIndex(nodes, onAirEntryId, onAirDeckFile, -1, true);
    const int claimNext = findEntryIndex(nodes, nextEntryId, nextDeckFile, claimOnAir, true);

    std::vector<AutomixQueueNode> kept;
    kept.reserve(nodes.size());
    int removed = 0;
    for (size_t i = 0; i < nodes.size(); ++i)
    {
        const int idx = static_cast<int>(i);
        const bool protectedSlot = (idx == claimOnAir || idx == claimNext);
        if (!protectedSlot && nodes[i].alreadyPlayed)
        {
            ++removed;
            continue;
        }
        kept.push_back(std::move(nodes[i]));
    }
    if (removed > 0)
        nodes = std::move(kept);
    return removed;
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

inline std::vector<size_t> orderPendingWithBpmScorerChain(
    const AutomixQueueSeed& initialSeed,
    const std::vector<AutomixQueueNode>& pendingNodes,
    double pitchRangePct = 10.0)
{
    std::vector<size_t> order;
    if (pendingNodes.empty())
        return order;

    order.reserve(pendingNodes.size());
    std::vector<bool> used(pendingNodes.size(), false);
    double refBpm = initialSeed.bpm;
    juce::String refKey = initialSeed.key;

    struct ScoredSlot
    {
        int score { 0 };
        size_t pendingIdx { 0 };
        AutomixBpmTier bpmTier { AutomixBpmTier::FallbackIncompatible };
        double bpmAbsDeltaPct { 1.0 };
    };

    // Si no hay BPM/Key en la semilla inicial, usar el primer candidato con metadatos válidos sin descartarlo
    while (order.size() < pendingNodes.size())
    {
        std::vector<ScoredSlot> candidates;
        candidates.reserve(pendingNodes.size() - order.size());

        for (size_t i = 0; i < pendingNodes.size(); ++i)
        {
            if (used[i])
                continue;

            const auto& node = pendingNodes[i];
            const AutomixBpmMatch bpmMatch = (refBpm >= 20.0 && node.bpm >= 20.0)
                ? classifyAutomixBpmMatch(node.bpm, refBpm, pitchRangePct)
                : AutomixBpmMatch{};

            int score = 0;
            if (refBpm >= 20.0 && node.bpm >= 20.0 && bpmMatch.tier != AutomixBpmTier::FallbackIncompatible)
            {
                if (bpmMatch.absDeltaPct <= 0.04)
                    score += 25;
                else if (bpmMatch.absDeltaPct <= 0.08)
                    score += 18;
                else if (bpmMatch.absDeltaPct <= 0.15)
                    score += 8;
            }
            else if (node.bpm >= 20.0)
            {
                score += 4;
            }

            const int kDist = parseCamelotWheelDistance(refKey, node.key);
            if (kDist == 0)
                score += 22;
            else if (kDist == 1)
                score += 16;
            else if (kDist == 2)
                score += 5;

            score += juce::jlimit(0, 5, node.rating) * 4;

            candidates.push_back({ score, i, bpmMatch.tier, bpmMatch.absDeltaPct });
        }

        if (candidates.empty())
            break;

        sortAutomixScoredByTierAndScore(candidates);
        const size_t pickedIdx = candidates.front().pendingIdx;
        used[pickedIdx] = true;
        order.push_back(pickedIdx);

        const auto& pickedNode = pendingNodes[pickedIdx];
        if (pickedNode.bpm >= 20.0)
            refBpm = pickedNode.bpm;
        if (pickedNode.key.isNotEmpty() && pickedNode.key != "--")
            refKey = pickedNode.key;
    }

    return order;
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
