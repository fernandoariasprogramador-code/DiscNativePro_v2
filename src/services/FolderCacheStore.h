#pragma once

#include <juce_core/juce_core.h>
#include "LibraryCacheManager.h"

/**
 * Gestiona el archivo oculto `.discnative_cache.json` dentro de cada subcarpeta
 * de música para guardar y recuperar instantáneamente BPM, ritmo/offset,
 * tonalidad y secciones de todas las pistas de esa subcarpeta.
 */
class FolderCacheStore
{
public:
    static constexpr const char* kCacheFileName = ".discnative_cache.json";
    static constexpr int kCacheVersion = 1;

    static juce::File getCacheFileForFolder(const juce::File& folder);
    static bool readEntry(const juce::File& audioFile, CachedTrackMetadata& outMeta);
    static bool writeEntry(const juce::File& audioFile, const CachedTrackMetadata& meta);
};
