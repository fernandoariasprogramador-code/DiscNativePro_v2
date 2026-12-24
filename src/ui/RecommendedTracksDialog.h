#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../services/AutomixRecommendedService.h"
#include "../services/LanguageManager.h"
#include "DjButton.h"
#include <functional>
#include <memory>
#include <unordered_map>
#include <vector>

class RecommendedTracksDialog : public juce::Component,
                                public LanguageManager::Listener
{
public:
    using QueryFn = std::function<AutomixRecommended::RecommendationBatch(
        AutomixRecommended::RecommendedSeedMode,
        AutomixRecommended::RhythmDirection)>;
    using ConfirmFn = std::function<void(const std::vector<AutomixRecommended::RecommendedTrackResult>&)>;

    RecommendedTracksDialog(AutomixRecommended::RecommendedSeedSet seeds,
                            QueryFn onQueryRecommendations,
                            ConfirmFn onAddSelected,
                            std::function<void()> onCancel);
    ~RecommendedTracksDialog() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void parentHierarchyChanged() override;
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
    void updateDirectionButtons();
    void refreshTexts();
    int totalSelectedCount() const;
    int visibleSelectedCount() const;

    AutomixRecommended::RecommendedSeedSet seedSet;
    AutomixRecommended::RecommendedSeedMode activeMode { AutomixRecommended::RecommendedSeedMode::ContinueQueue };
    AutomixRecommended::RhythmDirection activeDirection { AutomixRecommended::RhythmDirection::Keep };
    QueryFn queryFn;
    ConfirmFn confirmFn;
    std::function<void()> cancelFn;

    AutomixRecommended::RecommendationBatch currentBatch;
    std::vector<bool> checkedStates;
    std::unordered_map<juce::String, AutomixRecommended::RecommendedTrackResult> selectedByPath;

    DjButton continueQueueBtn;
    DjButton mixNowBtn;
    DjButton dirDownBtn;
    DjButton dirKeepBtn;
    DjButton dirUpBtn;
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
