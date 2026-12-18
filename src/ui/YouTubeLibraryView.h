#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../services/YouTubeService.h"
#include "../services/AIService.h"
#include "../services/ThumbnailCache.h"
#include "DjButton.h"
#include "LucideIcons.h"
#include "../services/LanguageManager.h"
#include <atomic>
#include <memory>
#include <unordered_map>
#include <vector>
#include <functional>

struct TrackItem;

class YouTubeLibraryView : public juce::Component,
                           public juce::TableListBoxModel,
                           public LanguageManager::Listener
{
public:
    YouTubeLibraryView();
    ~YouTubeLibraryView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void languageChanged() override;
    void refreshLanguage();

    // TableListBoxModel overrides
    int getNumRows() override;
    void paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height, bool rowIsSelected) override;
    void paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool rowIsSelected) override;
    juce::Component* refreshComponentForCell(int rowNumber, int columnId, bool isRowSelected, juce::Component* existingComponentToUpdate) override;
    void cellDoubleClicked(int rowNumber, int columnId, const juce::MouseEvent&) override;
    juce::var getDragSourceDescription(const juce::SparseSet<int>& currentlySelectedRows) override;

    void performSearch(const juce::String& query);
    void performRadioAiSearch(const juce::String& requestText);
    void handlePasteUrl();
    void updateApiStatus();
    void updateModeButtons();
    void setActiveTrackContext(const CurrentTrackContext& ctx);

    // P78: flujo sin mouse por controladora.
    void focusSearchBox();      // pone el cursor en el buscador para tipear.
    void runSearchFromBox();    // ejecuta la búsqueda con el texto actual.
    void navigateResults(int delta); // mueve la selección de resultados (rueda).
    void loadSelectedToDeck(int deckIndex); // carga el resaltado en el deck.

    std::function<void(int deckIndex, const YouTubeSearchResult& video)> onLoadTrack;
    // P79: prefetch del audio al navegar resultados con la rueda (caché global por videoId).
    std::function<void(const YouTubeSearchResult&)> onPrefetchResult;
    std::function<void()> onOpenSettings;
    std::function<void(const std::vector<TrackItem>&)> onAddTracksToAutomix;

private:
    void downloadRadioResultsToTempCache(const std::vector<YouTubeSearchResult>& items, uint64_t generation);
    void sendCachedResultsToAutomix();
    juce::String genreForVideo(const juce::String& videoId) const;

    juce::Label headerTitle;
    DjButton audioModeBtn { "Audio" };
    DjButton videoModeBtn { "Video" };
    juce::TextEditor searchBox;
    DjButton searchBtn;
    DjButton pasteUrlBtn;

    // Fila Radio IA (busca con IA + descarga a carpeta temporal de YouTube)
    juce::TextEditor radioPromptBox;
    DjButton radioCountBtn;
    DjButton radioGenerateBtn;
    DjButton addCachedQueueBtn;

    juce::Label apiStatusBadge;
    juce::Label statusLabel;

    juce::TableListBox table;
    std::vector<YouTubeSearchResult> searchResults;
    std::unordered_map<juce::String, juce::String> radioGenresByVideoId;
    CurrentTrackContext activeTrackCtx;
    int radioTrackCount { 5 };
    uint64_t radioGeneration { 0 };
    std::shared_ptr<std::atomic<bool>> radioCancelFlag;
    bool isSearching { false };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(YouTubeLibraryView)
};
