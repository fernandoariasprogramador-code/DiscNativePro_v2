#include "RecommendedTracksDialog.h"
#include "AppFonts.h"
#include "UiPalette.h"
#include "LucideIcons.h"
#include "../audio/KeyDetector.h"
#include <cmath>

namespace
{
juce::Font makeRecFont(juce::Typeface::Ptr typeface, float height, int styleFlags = juce::Font::plain)
{
    if (typeface != nullptr)
        return juce::Font(juce::FontOptions(typeface).withHeight(height));
    return juce::Font(juce::FontOptions(height, styleFlags));
}

float measureRecTextWidth(const juce::Font& font, const juce::String& text)
{
    if (text.isEmpty())
        return 0.0f;
    juce::GlyphArrangement ga;
    ga.addLineOfText(font, text, 0.0f, 0.0f);
    return std::ceil(ga.getBoundingBox(0, -1, true).getWidth());
}

juce::String formatRecDuration(double seconds)
{
    if (seconds <= 0.0)
        return "--:--";
    const int totalSecs = static_cast<int>(std::round(seconds));
    const int hours = totalSecs / 3600;
    const int mins = (totalSecs % 3600) / 60;
    const int secs = totalSecs % 60;
    if (hours > 0)
        return juce::String::formatted("%d:%02d:%02d", hours, mins, secs);
    return juce::String::formatted("%02d:%02d", mins, secs);
}

juce::String affinityShortLabel(AutomixRecommended::HarmonicAffinity affinity)
{
    using HA = AutomixRecommended::HarmonicAffinity;
    switch (affinity)
    {
        case HA::Exact:      return LanguageManager::trUtf8("Exacta", "Exact");
        case HA::Adjacent:   return juce::String::fromUTF8("±1");
        case HA::Relative:   return "Rel";
        case HA::Compatible: return LanguageManager::trUtf8("Arm.", "Harm");
        case HA::Distant:
        case HA::Unknown:
        default:             return {};
    }
}
} // namespace

class RecommendedTracksDialog::ListContent : public juce::Component
{
public:
    ListContent() = default;

    void layoutCards(const std::vector<std::unique_ptr<RowCard>>& cards, int width);
};

class RecommendedTracksDialog::RowCard : public juce::Component,
                                       public juce::SettableTooltipClient
{
public:
    RowCard(AutomixRecommended::RecommendedTrackResult itemIn,
            bool initiallyChecked,
            std::function<void(bool)> onToggleIn)
        : item(std::move(itemIn)),
          checked(initiallyChecked),
          onToggle(std::move(onToggleIn))
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        refreshTooltip();
    }

    void setChecked(bool shouldBeChecked)
    {
        if (checked == shouldBeChecked)
            return;
        checked = shouldBeChecked;
        repaint();
    }

    bool isChecked() const { return checked; }

    void refreshTooltip()
    {
        const juce::String reason = LanguageManager::getInstance().isSpanish()
            ? item.reasonEs
            : item.reasonEn;
        juce::String tip = item.file.getFullPathName();
        if (reason.isNotEmpty())
            tip = reason + "\n" + tip;
        setTooltip(tip);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovered = false; repaint(); }
    void mouseUp(const juce::MouseEvent& e) override
    {
        if (!e.mods.isPopupMenu() && contains(e.getPosition()))
        {
            checked = !checked;
            repaint();
            if (onToggle)
                onToggle(checked);
        }
    }

    void paint(juce::Graphics& g) override
    {
        const auto bounds = getLocalBounds().toFloat().reduced(1.0f, 1.0f);

        juce::Colour bg = juce::Colour::fromRGB(20, 23, 31);
        if (checked)
            bg = UiPalette::accent.withAlpha(0.16f).overlaidWith(juce::Colour::fromRGB(20, 23, 31));
        else if (hovered)
            bg = juce::Colour::fromRGB(27, 31, 42);

        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 4.0f);

        const juce::Colour borderCol = checked
            ? UiPalette::accent.withAlpha(0.75f)
            : (hovered ? juce::Colour::fromRGB(58, 66, 86) : juce::Colour::fromRGB(33, 38, 50));
        g.setColour(borderCol);
        g.drawRoundedRectangle(bounds, 4.0f, checked ? 1.3f : 1.0f);

        auto content = bounds.reduced(10.0f, 7.0f);

        // Checkbox a la izquierda
        auto checkRect = content.removeFromLeft(18.0f).withSizeKeepingCentre(16.0f, 16.0f);
        g.setColour(checked ? UiPalette::accent : juce::Colour::fromRGB(16, 18, 25));
        g.fillRoundedRectangle(checkRect, 3.0f);
        g.setColour(checked ? UiPalette::accentBright : juce::Colour::fromRGB(72, 80, 98));
        g.drawRoundedRectangle(checkRect, 3.0f, 1.2f);
        if (checked)
            LucideIcons::draw(g, LucideIcons::IconType::Check, checkRect.reduced(2.5f), juce::Colours::white, 2.0f);

        content.removeFromLeft(10.0f);

        // Línea superior: título + artista + disco/carpeta corta
        auto topRow = content.removeFromTop(19.0f);
        const auto badgeFont = makeRecFont(AppFonts::sansBold(), 9.5f, juce::Font::bold);

        if (item.diskOrFolder.isNotEmpty())
        {
            const float desiredDiskW = std::ceil(measureRecTextWidth(badgeFont, item.diskOrFolder)) + 14.0f;
            const float diskW = juce::jlimit(46.0f, 175.0f, desiredDiskW);
            auto diskRect = topRow.removeFromRight(diskW).withSizeKeepingCentre(diskW, 16.0f);
            g.setColour(juce::Colour::fromRGB(28, 33, 45));
            g.fillRoundedRectangle(diskRect, 3.0f);
            g.setColour(juce::Colour::fromRGB(48, 55, 74));
            g.drawRoundedRectangle(diskRect, 3.0f, 1.0f);
            g.setColour(juce::Colour::fromRGB(160, 170, 190));
            g.setFont(badgeFont);
            g.drawText(item.diskOrFolder, diskRect.reduced(5.0f, 0.0f), juce::Justification::centred, true);
            topRow.removeFromRight(8.0f);
        }

        const auto titleFont = makeRecFont(AppFonts::sansBold(), 12.5f, juce::Font::bold);
        const auto artistFont = makeRecFont(AppFonts::sansRegular(), 11.5f);
        const float titleTextW = std::ceil(measureRecTextWidth(titleFont, item.title));
        const bool hasArtist = item.artist.isNotEmpty();
        const float drawTitleW = hasArtist
            ? juce::jmin(titleTextW + 4.0f, topRow.getWidth() * 0.65f)
            : topRow.getWidth();

        g.setColour(juce::Colours::white);
        g.setFont(titleFont);
        auto titlePart = topRow.removeFromLeft(drawTitleW);
        g.drawText(item.title, titlePart, juce::Justification::centredLeft, true);

        if (hasArtist && topRow.getWidth() > 24.0f)
        {
            g.setColour(juce::Colour::fromRGB(142, 149, 165));
            g.setFont(artistFont);
            g.drawText(juce::String::fromUTF8(" — ") + item.artist, topRow, juce::Justification::centredLeft, true);
        }

        content.removeFromTop(4.0f);

        // Línea inferior: badges compactos (BPM, delta, Key Camelot, Duración, Estructura)
        auto badgeRow = content;
        float bx = badgeRow.getX();
        const float maxRight = badgeRow.getRight();

        auto drawBadge = [&](const juce::String& text,
                             juce::Colour bgCol,
                             juce::Colour fgCol,
                             juce::Colour strokeCol,
                             float maxW = 140.0f)
        {
            if (text.isEmpty() || bx >= maxRight - 16.0f)
                return;
            const float w = juce::jlimit(26.0f, maxW, std::ceil(measureRecTextWidth(badgeFont, text)) + 12.0f);
            if (bx + w > maxRight)
                return;
            juce::Rectangle<float> r(bx, badgeRow.getY() + 1.0f, w, 16.0f);
            g.setColour(bgCol);
            g.fillRoundedRectangle(r, 3.0f);
            if (!strokeCol.isTransparent())
            {
                g.setColour(strokeCol);
                g.drawRoundedRectangle(r, 3.0f, 1.0f);
            }
            g.setColour(fgCol);
            g.setFont(badgeFont);
            g.drawText(text, r.reduced(3.0f, 0.0f), juce::Justification::centred, true);
            bx += w + 5.0f;
        };

        // BPM
        drawBadge(juce::String(item.bpm, 1) + " BPM",
                  juce::Colour::fromRGB(27, 35, 49),
                  juce::Colours::white,
                  juce::Colour::fromRGB(48, 59, 80));

        // Diferencia BPM / x2
        const juce::String deltaLabel = AutomixRecommended::formatBpmDeltaBadge(item.bpmMatch, item.bpm);
        juce::Colour deltaBg = juce::Colour::fromRGB(30, 41, 59);
        juce::Colour deltaFg = juce::Colour::fromRGB(165, 180, 203);
        if (item.bpmMatch.isHalfOrDouble)
        {
            deltaBg = juce::Colour::fromRGB(120, 53, 15).withAlpha(0.45f);
            deltaFg = juce::Colour::fromRGB(251, 191, 36);
        }
        else if (item.bpmMatch.absDeltaPct <= 0.03)
        {
            deltaBg = juce::Colour::fromRGB(6, 78, 59).withAlpha(0.45f);
            deltaFg = juce::Colour::fromRGB(52, 211, 153);
        }
        drawBadge(deltaLabel, deltaBg, deltaFg, juce::Colours::transparentBlack);

        // Key Camelot coloreada + indicador de afinidad
        if (item.key.isNotEmpty() && item.key != "--")
        {
            const auto keyCol = KeyDetector::getCamelotColour(item.key);
            const auto formattedKey = KeyDetector::formatKeyString(item.key);
            const auto harmTag = affinityShortLabel(item.harmonicAffinity);
            const juce::String keyBadgeText = harmTag.isNotEmpty()
                ? (formattedKey + " · " + harmTag)
                : formattedKey;
            drawBadge(keyBadgeText,
                      keyCol.withAlpha(0.18f),
                      keyCol.brighter(0.28f),
                      keyCol.withAlpha(0.45f),
                      130.0f);
        }

        // Duración
        if (item.duration > 0.0)
        {
            drawBadge(formatRecDuration(item.duration),
                      juce::Colour::fromRGB(24, 28, 38),
                      juce::Colour::fromRGB(148, 163, 184),
                      juce::Colours::transparentBlack);
        }

        // Estructura (si existe en caché)
        if (item.structureSignature.isNotEmpty())
        {
            drawBadge(item.structureSignature,
                      UiPalette::accent.withAlpha(0.16f),
                      UiPalette::accentBright,
                      UiPalette::accentDim.withAlpha(0.6f),
                      150.0f);
        }
    }

private:
    AutomixRecommended::RecommendedTrackResult item;
    bool checked { false };
    bool hovered { false };
    std::function<void(bool)> onToggle;
};

void RecommendedTracksDialog::ListContent::layoutCards(
    const std::vector<std::unique_ptr<RecommendedTracksDialog::RowCard>>& cards, int width)
{
    const int cardHeight = 56;
    const int gap = 4;
    int y = 0;
    for (const auto& card : cards)
    {
        if (card != nullptr)
        {
            card->setBounds(0, y, width, cardHeight);
            y += cardHeight + gap;
        }
    }
    setSize(width, std::max(y, 10));
}

RecommendedTracksDialog::RecommendedTracksDialog(
    AutomixRecommended::RecommendedSeedSet seeds,
    QueryFn onQueryRecommendations,
    ConfirmFn onAddSelected,
    std::function<void()> onCancel)
    : seedSet(std::move(seeds)),
      queryFn(std::move(onQueryRecommendations)),
      confirmFn(std::move(onAddSelected)),
      cancelFn(std::move(onCancel))
{
    setSize(680, 540);
    setWantsKeyboardFocus(true);

    titleLabel.setFont(makeRecFont(AppFonts::sansBold(), 15.5f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(titleLabel);

    subtitleLabel.setFont(makeRecFont(AppFonts::sansRegular(), 12.0f));
    subtitleLabel.setColour(juce::Label::textColourId, UiPalette::accentBright);
    addAndMakeVisible(subtitleLabel);

    continueQueueBtn.setFontSize(10.5f);
    continueQueueBtn.setCornerRadius(3.0f);
    continueQueueBtn.onClick = [this]() {
        if (activeMode != AutomixRecommended::RecommendedSeedMode::ContinueQueue)
        {
            activeMode = AutomixRecommended::RecommendedSeedMode::ContinueQueue;
            updateModeButtons();
            reloadResults();
        }
    };
    addChildComponent(continueQueueBtn);

    mixNowBtn.setFontSize(10.5f);
    mixNowBtn.setCornerRadius(3.0f);
    mixNowBtn.onClick = [this]() {
        if (activeMode != AutomixRecommended::RecommendedSeedMode::MixNow)
        {
            activeMode = AutomixRecommended::RecommendedSeedMode::MixNow;
            updateModeButtons();
            reloadResults();
        }
    };
    addChildComponent(mixNowBtn);

    sectionCountLabel.setFont(makeRecFont(AppFonts::sansBold(), 10.5f, juce::Font::bold));
    sectionCountLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(130, 140, 160));
    addAndMakeVisible(sectionCountLabel);

    selectAllToggleBtn.setFontSize(10.5f);
    selectAllToggleBtn.setCornerRadius(3.0f);
    selectAllToggleBtn.setCustomColours(juce::Colour::fromRGB(24, 28, 38),
                                        juce::Colour::fromRGB(185, 195, 215),
                                        juce::Colour::fromRGB(185, 195, 215),
                                        juce::Colour::fromRGB(46, 52, 68));
    selectAllToggleBtn.onClick = [this]() { toggleSelectAll(); };
    addAndMakeVisible(selectAllToggleBtn);

    listContent = std::make_unique<ListContent>();
    listViewport.setViewedComponent(listContent.get(), false);
    listViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(listViewport);

    emptyStateLabel.setFont(makeRecFont(AppFonts::sansRegular(), 13.0f));
    emptyStateLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(142, 149, 165));
    emptyStateLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(emptyStateLabel);

    footerNoteLabel.setFont(makeRecFont(AppFonts::sansRegular(), 11.0f));
    footerNoteLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(142, 149, 165));
    addAndMakeVisible(footerNoteLabel);

    addSelectedBtn.setIcon(LucideIcons::IconType::Plus, 12.0f);
    addSelectedBtn.setFontSize(11.5f);
    addSelectedBtn.setCornerRadius(3.0f);
    addSelectedBtn.onClick = [this]() {
        std::vector<AutomixRecommended::RecommendedTrackResult> selected;
        for (size_t i = 0; i < currentBatch.items.size() && i < checkedStates.size(); ++i)
        {
            if (checkedStates[i])
                selected.push_back(currentBatch.items[i]);
        }
        if (selected.empty())
            return;
        if (confirmFn)
            confirmFn(selected);
        if (cancelFn)
            cancelFn();
    };
    addAndMakeVisible(addSelectedBtn);

    cancelBtn.setFontSize(11.5f);
    cancelBtn.setCornerRadius(3.0f);
    cancelBtn.setCustomColours(juce::Colour::fromRGB(24, 27, 36),
                               juce::Colour::fromRGB(180, 188, 204),
                               juce::Colour::fromRGB(180, 188, 204),
                               juce::Colour::fromRGB(48, 54, 70));
    cancelBtn.onClick = [this]() {
        if (cancelFn)
            cancelFn();
    };
    addAndMakeVisible(cancelBtn);

    LanguageManager::getInstance().addListener(this);
    activeMode = seedSet.continueQueueSeed.valid
        ? AutomixRecommended::RecommendedSeedMode::ContinueQueue
        : AutomixRecommended::RecommendedSeedMode::MixNow;
    updateModeButtons();
    reloadResults();
}

RecommendedTracksDialog::~RecommendedTracksDialog()
{
    LanguageManager::getInstance().removeListener(this);
}

void RecommendedTracksDialog::languageChanged()
{
    refreshTexts();
    for (auto& c : rowCards)
    {
        if (c != nullptr)
        {
            c->refreshTooltip();
            c->repaint();
        }
    }
    repaint();
}

void RecommendedTracksDialog::updateModeButtons()
{
    continueQueueBtn.setVisible(seedSet.hasSeparateOptions);
    mixNowBtn.setVisible(seedSet.hasSeparateOptions);

    const bool contActive = (activeMode == AutomixRecommended::RecommendedSeedMode::ContinueQueue);
    continueQueueBtn.setCustomColours(
        contActive ? UiPalette::accent.withAlpha(0.24f) : juce::Colour::fromRGB(20, 23, 31),
        contActive ? UiPalette::accentBright : juce::Colour::fromRGB(142, 149, 165),
        contActive ? UiPalette::accentBright : juce::Colour::fromRGB(142, 149, 165),
        contActive ? UiPalette::accent.withAlpha(0.60f) : juce::Colour::fromRGB(38, 43, 56));

    mixNowBtn.setCustomColours(
        !contActive ? UiPalette::accent.withAlpha(0.24f) : juce::Colour::fromRGB(20, 23, 31),
        !contActive ? UiPalette::accentBright : juce::Colour::fromRGB(142, 149, 165),
        !contActive ? UiPalette::accentBright : juce::Colour::fromRGB(142, 149, 165),
        !contActive ? UiPalette::accent.withAlpha(0.60f) : juce::Colour::fromRGB(38, 43, 56));
}

void RecommendedTracksDialog::reloadResults()
{
    if (queryFn && seedSet.hasAnyValidSeed())
        currentBatch = queryFn(activeMode);
    else
        currentBatch = {};

    checkedStates.assign(currentBatch.items.size(), false); // Desmarcado por defecto
    rebuildRows();
    refreshTexts();
    resized();
}

void RecommendedTracksDialog::rebuildRows()
{
    rowCards.clear();
    if (listContent != nullptr)
        listContent->removeAllChildren();

    for (size_t i = 0; i < currentBatch.items.size(); ++i)
    {
        auto card = std::make_unique<RowCard>(
            currentBatch.items[i],
            checkedStates[i],
            [this, i](bool isChecked) {
                if (i < checkedStates.size())
                    checkedStates[i] = isChecked;
                updateSelectionSummary();
            });
        if (listContent != nullptr)
            listContent->addAndMakeVisible(*card);
        rowCards.push_back(std::move(card));
    }

    if (listContent != nullptr)
    {
        const int w = juce::jmax(100, listViewport.getMaximumVisibleWidth());
        listContent->layoutCards(rowCards, w);
        listViewport.setViewPosition(0, 0);
    }
}

int RecommendedTracksDialog::selectedCount() const
{
    int count = 0;
    for (bool b : checkedStates)
        if (b) ++count;
    return count;
}

void RecommendedTracksDialog::toggleSelectAll()
{
    if (checkedStates.empty())
        return;
    const bool selectAll = (selectedCount() < static_cast<int>(checkedStates.size()));
    std::fill(checkedStates.begin(), checkedStates.end(), selectAll);
    for (size_t i = 0; i < rowCards.size(); ++i)
    {
        if (rowCards[i] != nullptr)
            rowCards[i]->setChecked(selectAll);
    }
    updateSelectionSummary();
}

void RecommendedTracksDialog::updateSelectionSummary()
{
    const int n = selectedCount();
    const bool hasItems = !currentBatch.items.empty();
    const bool allSelected = hasItems && (n == static_cast<int>(currentBatch.items.size()));

    selectAllToggleBtn.setVisible(hasItems);
    selectAllToggleBtn.setText(allSelected
        ? LanguageManager::trUtf8("Ninguno", "None")
        : LanguageManager::trUtf8("Seleccionar todos", "Select all"));

    addSelectedBtn.setEnabled(n > 0);
    addSelectedBtn.setText(LanguageManager::trUtf8("Agregar seleccionados (", "Add selected (")
                           + juce::String(n) + ")");
    if (n > 0)
    {
        addSelectedBtn.setCustomColours(UiPalette::accent.withAlpha(0.28f),
                                        juce::Colours::white,
                                        UiPalette::accentBright,
                                        UiPalette::accentBright.withAlpha(0.7f));
    }
    else
    {
        addSelectedBtn.setCustomColours(juce::Colour::fromRGB(22, 25, 34),
                                        juce::Colour::fromRGB(96, 104, 120),
                                        juce::Colour::fromRGB(96, 104, 120),
                                        juce::Colour::fromRGB(36, 41, 52));
    }
}

void RecommendedTracksDialog::refreshTexts()
{
    titleLabel.setText(LanguageManager::trUtf8("Temas recomendados", "Recommended tracks"),
                       juce::dontSendNotification);
    cancelBtn.setText(LanguageManager::trUtf8("Cancelar", "Cancel"));

    continueQueueBtn.setText(LanguageManager::trUtf8("Continuar cola", "Continue queue"));
    mixNowBtn.setText(LanguageManager::trUtf8("Mezclar ahora (ON AIR / NEXT)", "Mix now (ON AIR / NEXT)"));

    if (!seedSet.hasAnyValidSeed())
    {
        subtitleLabel.setText(LanguageManager::trUtf8(
            "Carga o selecciona una pista para ver recomendaciones",
            "Load or select a track to see recommendations"), juce::dontSendNotification);
        sectionCountLabel.setText({}, juce::dontSendNotification);
        emptyStateLabel.setText(LanguageManager::trUtf8(
            "Carga o selecciona una pista para ver recomendaciones.\nSolo se sugieren temas locales/USB ya analizados en caché.",
            "Load or select a track to see recommendations.\nOnly cached local/USB analyzed tracks are suggested."),
            juce::dontSendNotification);
        emptyStateLabel.setVisible(true);
        listViewport.setVisible(false);
        footerNoteLabel.setText({}, juce::dontSendNotification);
        updateSelectionSummary();
        return;
    }

    const auto& seed = currentBatch.usedSeed.valid
        ? currentBatch.usedSeed
        : seedSet.activeSeed(activeMode);

    juce::String seedSummary = LanguageManager::trUtf8("Basado en", "Based on");
    if (seed.originTag.isNotEmpty())
        seedSummary += " [" + seed.originTag + "]";
    seedSummary += ": " + seed.title;
    if (seed.bpm >= 20.0)
        seedSummary += juce::String::fromUTF8(" · ") + juce::String(seed.bpm, 1) + " BPM";
    if (seed.key.isNotEmpty() && seed.key != "--")
        seedSummary += juce::String::fromUTF8(" · ") + seed.key;
    subtitleLabel.setText(seedSummary, juce::dontSendNotification);

    const int nItems = static_cast<int>(currentBatch.items.size());
    sectionCountLabel.setText(
        LanguageManager::trUtf8("TOP ", "TOP ") + juce::String(nItems)
        + LanguageManager::trUtf8(" DESDE CACHÉ DE DISCOS", " FROM DISK CACHE"),
        juce::dontSendNotification);

    if (nItems == 0)
    {
        emptyStateLabel.setText(LanguageManager::trUtf8(
            "No hay otras pistas compatibles cacheadas (BPM ±10 % / ×2) en tus discos.",
            "No other compatible cached tracks (BPM ±10% / ×2) found on your disks."),
            juce::dontSendNotification);
        emptyStateLabel.setVisible(true);
        listViewport.setVisible(false);
        footerNoteLabel.setText(LanguageManager::trUtf8(
            "Analiza más carpetas para ampliar sugerencias.",
            "Analyze more folders to expand suggestions."), juce::dontSendNotification);
    }
    else
    {
        emptyStateLabel.setVisible(false);
        listViewport.setVisible(true);
        if (nItems < 10)
        {
            footerNoteLabel.setText(
                LanguageManager::trUtf8("Mostrando ", "Showing ")
                + juce::String(nItems)
                + LanguageManager::trUtf8(" sugerencias compatibles disponibles en caché.",
                                          " compatible suggestions available in cache."),
                juce::dontSendNotification);
        }
        else
        {
            footerNoteLabel.setText(LanguageManager::trUtf8(
                "Solo pistas locales/USB con BPM cacheado (sin analizar en vivo).",
                "Only local/USB tracks with cached BPM (zero live decoding)."),
                juce::dontSendNotification);
        }
    }

    updateSelectionSummary();
}

void RecommendedTracksDialog::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour::fromRGB(12, 13, 18));

    // Cabecera
    g.setColour(juce::Colour::fromRGB(18, 20, 28));
    const int headerH = seedSet.hasSeparateOptions ? 96 : 64;
    g.fillRect(0, 0, getWidth(), headerH);
    g.setColour(juce::Colour::fromRGB(34, 39, 52));
    g.drawHorizontalLine(headerH, 0.0f, static_cast<float>(getWidth()));

    // Pie
    const int footerH = 54;
    g.setColour(juce::Colour::fromRGB(18, 20, 28));
    g.fillRect(0, getHeight() - footerH, getWidth(), footerH);
    g.setColour(juce::Colour::fromRGB(34, 39, 52));
    g.drawHorizontalLine(getHeight() - footerH, 0.0f, static_cast<float>(getWidth()));
}

void RecommendedTracksDialog::resized()
{
    auto area = getLocalBounds();

    const int headerH = seedSet.hasSeparateOptions ? 96 : 64;
    auto headerArea = area.removeFromTop(headerH).reduced(16, 10);
    titleLabel.setBounds(headerArea.removeFromTop(22));
    headerArea.removeFromTop(2);
    subtitleLabel.setBounds(headerArea.removeFromTop(18));

    if (seedSet.hasSeparateOptions)
    {
        headerArea.removeFromTop(6);
        auto toggleRow = headerArea.removeFromTop(24);
        continueQueueBtn.setBounds(toggleRow.removeFromLeft(134));
        toggleRow.removeFromLeft(6);
        mixNowBtn.setBounds(toggleRow.removeFromLeft(210));
    }

    auto footerArea = area.removeFromBottom(54).reduced(16, 11);
    addSelectedBtn.setBounds(footerArea.removeFromRight(192));
    footerArea.removeFromRight(8);
    cancelBtn.setBounds(footerArea.removeFromRight(92));
    footerArea.removeFromRight(10);
    footerNoteLabel.setBounds(footerArea);

    auto bodyArea = area.reduced(16, 10);
    auto subHeader = bodyArea.removeFromTop(24);
    selectAllToggleBtn.setBounds(subHeader.removeFromRight(136).reduced(0, 1));
    subHeader.removeFromRight(8);
    sectionCountLabel.setBounds(subHeader);

    bodyArea.removeFromTop(6);
    listViewport.setBounds(bodyArea);
    emptyStateLabel.setBounds(bodyArea.reduced(20, 20));

    if (listContent != nullptr)
    {
        const int w = juce::jmax(100, listViewport.getMaximumVisibleWidth());
        listContent->layoutCards(rowCards, w);
    }
}

bool RecommendedTracksDialog::keyPressed(const juce::KeyPress& key)
{
    if (key.getKeyCode() == juce::KeyPress::escapeKey)
    {
        if (cancelFn)
            cancelFn();
        return true;
    }
    return false;
}
