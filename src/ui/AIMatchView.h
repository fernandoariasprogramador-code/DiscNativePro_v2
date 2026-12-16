#pragma once

#include "../services/AIService.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"
#include "LucideIcons.h"
#include <unordered_map>
#include <vector>

class AIMatchView : public juce::Component,
                    public LanguageManager::Listener
{
public:
    AIMatchView();
    ~AIMatchView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void languageChanged() override;
    void refreshLanguage();

    // Updates currently active track context from Deck 1 or Deck 2 or YouTube
    void updateActiveTrack(const CurrentTrackContext& ctx);

    // Provide local library files / full track metadata for hybrid resolution & local mode
    void setLocalLibraryFiles(const std::vector<juce::File>& files);
    void setLocalLibraryTracks(const std::vector<CandidateTrackInfo>& tracks);

    // Callbacks to MainComponent / LibraryComponent
    std::function<void(const juce::File& file, int targetDeck)> onLoadLocalTrack;
    std::function<void(const juce::File& file)> onAddToAutomix;
    std::function<void(const juce::String& query, int targetDeck)> onSearchYouTube;
    std::function<void()> onOpenSettings;
    std::function<std::vector<CandidateTrackInfo>()> onRequestLocalTracks;

    void refreshRecommendations(bool forceRefresh = true);

private:
    struct CachedMatchResult
    {
        std::vector<AIRecommendation> recommendations;
        bool isLocalFallback { false };
        bool resultsUncertain { false };
        juce::String statusBanner;
    };

    CurrentTrackContext currentContext;
    std::vector<CandidateTrackInfo> localTracks;
    std::vector<AIRecommendation> recommendations;
    std::unordered_map<juce::String, CachedMatchResult> recommendationCache;

    AISearchScope selectedScope { AISearchScope::Discover };
    AIEnergyIntent selectedEnergy { AIEnergyIntent::Auto };
    bool resultsUncertain { false }; // known:false -> la IA no reconoce la pista
    bool isLocalFallbackMode { false };
    bool loadedFromCache { false };
    juce::String lastPrefetchedVideoId;
    juce::String activeTrackSignature;

    bool isLoading { false };
    juce::String statusMessage;
    juce::String errorMessage;
    juce::String modeBannerMessage;

    // Header Controls
    juce::ComboBox scopeCombo;
    juce::ComboBox energyCombo;
    DjButton refreshButton { "Generar" };
    DjButton settingsShortcutButton { "Configurar IA" };

    // Scrollable container for recommendation cards
    class CardListContainer;
    std::unique_ptr<CardListContainer> listContainer;
    juce::Viewport viewport;

    juce::String buildTrackSignature(const CurrentTrackContext& ctx) const;
    juce::String buildCacheKey(const CurrentTrackContext& ctx) const;
    std::vector<CandidateTrackInfo> collectLocalCandidates() const;
    bool tryRestoreFromCache();
    void updateActionButtonsText();
    void populateFilterCombos();
    void updateCardList();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AIMatchView)
};
