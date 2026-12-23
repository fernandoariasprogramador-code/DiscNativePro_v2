#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../services/AutomixRecommendedService.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"
#include <functional>
#include <memory>
#include <vector>

class RecommendedTracksDialog : public juce::Component,
                                public LanguageManager::Listener
{
public:
    using QueryFn = std::function<AutomixRecommended::RecommendationBatch(AutomixRecommended::RecommendedSeedMode)>;
    using ConfirmFn = std::function<void(const std::vector<AutomixRecommended::RecommendedTrackResult>&)>;

    RecommendedTracksDialog(AutomixRecommended::RecommendedSeedSet seeds,
                            QueryFn onQueryRecommendations,
                            ConfirmFn onAddSelected,
                            std::function<void()> onCancel);
    ~RecommendedTracksDialog() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void languageChanged() override;

private:
    class RowCard;
    class ListContent;

    void reloadResults();
    void rebuildRows();
    void updateSelectionSummary();
    void toggleSelectAll();
    void updateModeButtons();
    void refreshTexts();
    int selectedCount() const;

    AutomixRecommended::RecommendedSeedSet seedSet;
    AutomixRecommended::RecommendedSeedMode activeMode { AutomixRecommended::RecommendedSeedMode::ContinueQueue };
    QueryFn queryFn;
    ConfirmFn confirmFn;
    std::function<void()> cancelFn;

    AutomixRecommended::RecommendationBatch currentBatch;
    std::vector<bool> checkedStates;

    DjButton continueQueueBtn;
    DjButton mixNowBtn;
    DjButton selectAllToggleBtn;
    DjButton addSelectedBtn;
    DjButton cancelBtn;

    juce::Label titleLabel;
    juce::Label subtitleLabel;
    juce::Label sectionCountLabel;
    juce::Label footerNoteLabel;
    juce::Label emptyStateLabel;

    juce::Viewport listViewport;
    std::unique_ptr<ListContent> listContent;
    std::vector<std::unique_ptr<RowCard>> rowCards;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(RecommendedTracksDialog)
};
