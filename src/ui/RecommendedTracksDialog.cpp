#include "RecommendedTracksDialog.h"
#include "AppFonts.h"
#include "UiPalette.h"
#include "LucideIcons.h"
#include "TimeFormat.h"
#include "../audio/KeyDetector.h"
#include <cmath>
#if JUCE_WINDOWS
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #ifndef WIN32_LEAN_AND_MEAN
        #define WIN32_LEAN_AND_MEAN
    #endif
    #include <windows.h>
#endif

namespace
{
#if JUCE_WINDOWS
void applyRecommendedDarkTitleBar(juce::ComponentPeer* peer)
{
    if (peer == nullptr)
        return;
    HWND hwnd = static_cast<HWND>(peer->getNativeHandle());
    if (hwnd == nullptr)
        return;
    if (HMODULE dwm = ::LoadLibraryW(L"dwmapi.dll"))
    {
        using DwmSetWindowAttributeFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        auto fn = reinterpret_cast<DwmSetWindowAttributeFn>(
            reinterpret_cast<void*>(::GetProcAddress(dwm, "DwmSetWindowAttribute")));
        if (fn != nullptr)
        {
            BOOL dark = TRUE;
            constexpr DWORD kDwmwaDarkMode = 20;
            constexpr DWORD kDwmwaDarkModeFallback = 19;
            if (FAILED(fn(hwnd, kDwmwaDarkMode, &dark, sizeof(dark))))
                fn(hwnd, kDwmwaDarkModeFallback, &dark, sizeof(dark));
        }
        ::FreeLibrary(dwm);
    }
}
#endif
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
        if (item.exceedsAutomixRange)
        {
            const juce::String warn = LanguageManager::trUtf8(
                "Fuera de \xC2\xB1" "10%: Automix usar\xC3\xA1 corte",
                "Outside \xC2\xB1" "10%: Automix will use cut");
            tip = warn + (reason.isNotEmpty() ? (" \xC2\xB7 " + reason) : "") + "\n" + tip;
        }
        else if (reason.isNotEmpty())
        {
            tip = reason + "\n" + tip;
        }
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

        juce::Colour bg = UiPalette::hwCardBg;
        if (checked)
            bg = UiPalette::hwActiveBg;
        else if (hovered)
            bg = juce::Colour::fromRGB(24, 28, 38);

        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 4.0f);

        const juce::Colour borderCol = checked
            ? UiPalette::hwActiveBorder
            : (hovered ? UiPalette::borderStrong : UiPalette::hwCardBorder);
        g.setColour(borderCol);
        g.drawRoundedRectangle(bounds, 4.0f, checked ? 1.4f : 1.0f);

        auto content = bounds.reduced(10.0f, 7.0f);

        // Checkbox a la izquierda
        auto checkRect = content.removeFromLeft(18.0f).withSizeKeepingCentre(16.0f, 16.0f);
        g.setColour(checked ? UiPalette::hwActiveBorder : UiPalette::bgBase);
        g.fillRoundedRectangle(checkRect, 3.0f);
        g.setColour(checked ? UiPalette::hwActiveLed : UiPalette::borderStrong);
        g.drawRoundedRectangle(checkRect, 3.0f, 1.2f);
        if (checked)
            LucideIcons::draw(g, LucideIcons::IconType::Check, checkRect.reduced(2.5f), UiPalette::textPrimary, 2.0f);

        content.removeFromLeft(10.0f);

        // Línea superior: título + artista + disco/carpeta corta
        auto topRow = content.removeFromTop(19.0f);
        const auto badgeFont = makeRecFont(AppFonts::sansBold(), 9.5f, juce::Font::bold);

        if (item.diskOrFolder.isNotEmpty())
        {
            const float desiredDiskW = std::ceil(measureRecTextWidth(badgeFont, item.diskOrFolder)) + 14.0f;
            const float diskW = juce::jlimit(46.0f, 175.0f, desiredDiskW);
            auto diskRect = topRow.removeFromRight(diskW).withSizeKeepingCentre(diskW, 16.0f);
            g.setColour(UiPalette::hwKeyBg);
            g.fillRoundedRectangle(diskRect, 3.0f);
            g.setColour(UiPalette::hwKeyBorder);
            g.drawRoundedRectangle(diskRect, 3.0f, 1.0f);
            g.setColour(UiPalette::textSecondary);
            g.setFont(badgeFont);
            g.drawText(item.diskOrFolder, diskRect.reduced(5.0f, 0.0f), juce::Justification::centred, true);
            topRow.removeFromRight(8.0f);
        }

        const auto titleFont = makeRecFont(AppFonts::sansBold(), 12.5f, juce::Font::bold);
        const auto artistFont = makeRecFont(AppFonts::sansRegular(), 11.5f);
        const auto sanitizedArtist = TimeFormat::sanitizeDisplayArtist(item.artist, item.title);
        const float titleTextW = std::ceil(measureRecTextWidth(titleFont, item.title));
        const bool hasArtist = sanitizedArtist.isNotEmpty();
        const float drawTitleW = hasArtist
            ? juce::jmin(titleTextW + 4.0f, topRow.getWidth() * 0.65f)
            : topRow.getWidth();

        g.setColour(UiPalette::textPrimary);
        g.setFont(titleFont);
        auto titlePart = topRow.removeFromLeft(drawTitleW);
        g.drawText(item.title, titlePart, juce::Justification::centredLeft, true);

        if (hasArtist && topRow.getWidth() > 24.0f)
        {
            g.setColour(UiPalette::textSecondary);
            g.setFont(artistFont);
            g.drawText(juce::String::fromUTF8(" \xE2\x80\x94 ") + sanitizedArtist, topRow, juce::Justification::centredLeft, true);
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
                  UiPalette::hwKeyBg,
                  UiPalette::textPrimary,
                  UiPalette::hwKeyBorder);

        // Diferencia BPM: verde suave dentro de ±10 %, ámbar/naranja si excede ±10 % o x2
        const juce::String deltaLabel = AutomixRecommended::formatBpmDeltaBadge(item.bpmMatch, item.bpm);
        juce::Colour deltaBg = juce::Colour::fromRGB(6, 78, 59).withAlpha(0.45f);
        juce::Colour deltaFg = juce::Colour::fromRGB(52, 211, 153);
        juce::Colour deltaStroke = juce::Colours::transparentBlack;
        if (item.exceedsAutomixRange || item.bpmMatch.isHalfOrDouble)
        {
            deltaBg = juce::Colour::fromRGB(120, 53, 15).withAlpha(0.50f);
            deltaFg = juce::Colour::fromRGB(251, 191, 36);
            if (item.exceedsAutomixRange)
                deltaStroke = juce::Colour::fromRGB(217, 119, 6).withAlpha(0.75f);
        }
        drawBadge(deltaLabel, deltaBg, deltaFg, deltaStroke);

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
                      UiPalette::hwKeyBg,
                      UiPalette::textSecondary,
                      juce::Colours::transparentBlack);
        }

        // Estructura (si existe en caché)
        if (item.structureSignature.isNotEmpty())
        {
            drawBadge(item.structureSignature,
                      UiPalette::hwActiveBg,
                      UiPalette::hwActiveLed,
                      UiPalette::hwKeyBorder,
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
    setSize(740, 560);
    setWantsKeyboardFocus(true);

    titleLabel.setFont(makeRecFont(AppFonts::sansBold(), 15.5f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    addAndMakeVisible(titleLabel);

    subtitleLabel.setFont(makeRecFont(AppFonts::sansRegular(), 12.0f));
    subtitleLabel.setColour(juce::Label::textColourId, UiPalette::hwActiveLed);
    addAndMakeVisible(subtitleLabel);

    continueQueueBtn.setFontSize(10.5f);
    continueQueueBtn.setCornerRadius(3.5f);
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
    mixNowBtn.setCornerRadius(3.5f);
    mixNowBtn.onClick = [this]() {
        if (activeMode != AutomixRecommended::RecommendedSeedMode::MixNow)
        {
            activeMode = AutomixRecommended::RecommendedSeedMode::MixNow;
            updateModeButtons();
            reloadResults();
        }
    };
    addChildComponent(mixNowBtn);

    auto wireDirBtn = [this](DjButton& btn, AutomixRecommended::RhythmDirection dir) {
        btn.setFontSize(10.2f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, dir]() {
            if (activeDirection != dir)
            {
                activeDirection = dir;
                updateDirectionButtons();
                reloadResults();
            }
        };
        addAndMakeVisible(btn);
    };
    wireDirBtn(dirDownBtn, AutomixRecommended::RhythmDirection::Down);
    wireDirBtn(dirKeepBtn, AutomixRecommended::RhythmDirection::Keep);
    wireDirBtn(dirUpBtn, AutomixRecommended::RhythmDirection::Up);

    sectionCountLabel.setFont(makeRecFont(AppFonts::sansBold(), 10.5f, juce::Font::bold));
    sectionCountLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    addAndMakeVisible(sectionCountLabel);

    selectAllToggleBtn.setFontSize(10.5f);
    selectAllToggleBtn.setCornerRadius(3.5f);
    selectAllToggleBtn.setCustomColours(UiPalette::hwKeyBg,
                                        UiPalette::hwKeyText,
                                        UiPalette::hwKeyText,
                                        UiPalette::hwKeyBorder);
    selectAllToggleBtn.onClick = [this]() { toggleSelectAll(); };
    addAndMakeVisible(selectAllToggleBtn);

    listContent = std::make_unique<ListContent>();
    listViewport.setViewedComponent(listContent.get(), false);
    listViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(listViewport);

    emptyStateLabel.setFont(makeRecFont(AppFonts::sansRegular(), 13.0f));
    emptyStateLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    emptyStateLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(emptyStateLabel);

    footerNoteLabel.setFont(makeRecFont(AppFonts::sansRegular(), 11.0f));
    footerNoteLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    addAndMakeVisible(footerNoteLabel);

    addSelectedBtn.setIcon(LucideIcons::IconType::Plus, 12.0f);
    addSelectedBtn.setFontSize(11.5f);
    addSelectedBtn.setCornerRadius(3.5f);
    addSelectedBtn.onClick = [this]() {
        if (selectedByPath.empty())
            return;
        std::vector<AutomixRecommended::RecommendedTrackResult> selected;
        selected.reserve(selectedByPath.size());
        std::unordered_set<juce::String> emittedKeys;
        // Preservar orden visible primero y luego el resto seleccionado en otros modos
        for (size_t i = 0; i < currentBatch.items.size() && i < checkedStates.size(); ++i)
        {
            if (checkedStates[i])
            {
                const auto k = AutomixQueueLogic::normalizePathKey(currentBatch.items[i].file);
                selected.push_back(currentBatch.items[i]);
                if (k.isNotEmpty())
                    emittedKeys.insert(k);
            }
        }
        for (const auto& kv : selectedByPath)
        {
            if (emittedKeys.count(kv.first) == 0)
                selected.push_back(kv.second);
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
    cancelBtn.setCornerRadius(3.5f);
    cancelBtn.setCustomColours(UiPalette::hwKeyBg,
                               UiPalette::hwKeyText,
                               UiPalette::hwKeyText,
                               UiPalette::hwKeyBorder);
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
    updateDirectionButtons();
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

void RecommendedTracksDialog::parentHierarchyChanged()
{
#if JUCE_WINDOWS
    if (auto* top = getTopLevelComponent())
        applyRecommendedDarkTitleBar(top->getPeer());
#endif
}

void RecommendedTracksDialog::updateModeButtons()
{
    continueQueueBtn.setVisible(seedSet.hasSeparateOptions);
    mixNowBtn.setVisible(seedSet.hasSeparateOptions);

    const bool contActive = (activeMode == AutomixRecommended::RecommendedSeedMode::ContinueQueue);
    continueQueueBtn.setCustomColours(
        contActive ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
        UiPalette::hwKeyText,
        UiPalette::hwActiveLed,
        contActive ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
    continueQueueBtn.setBorderWidth(contActive ? 1.5f : 1.0f);

    mixNowBtn.setCustomColours(
        !contActive ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
        UiPalette::hwKeyText,
        UiPalette::hwActiveLed,
        !contActive ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
    mixNowBtn.setBorderWidth(!contActive ? 1.5f : 1.0f);
}

void RecommendedTracksDialog::updateDirectionButtons()
{
    const bool hasSeed = seedSet.hasAnyValidSeed();
    dirDownBtn.setVisible(hasSeed);
    dirKeepBtn.setVisible(hasSeed);
    dirUpBtn.setVisible(hasSeed);

    auto styleDir = [this](DjButton& btn, AutomixRecommended::RhythmDirection d) {
        const bool active = (activeDirection == d);
        btn.setCustomColours(
            active ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
            UiPalette::hwKeyText,
            UiPalette::hwActiveLed,
            active ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
        btn.setBorderWidth(active ? 1.5f : 1.0f);
        btn.setIndicatorDot(active, UiPalette::hwActiveLed);
    };
    styleDir(dirDownBtn, AutomixRecommended::RhythmDirection::Down);
    styleDir(dirKeepBtn, AutomixRecommended::RhythmDirection::Keep);
    styleDir(dirUpBtn, AutomixRecommended::RhythmDirection::Up);
}

void RecommendedTracksDialog::reloadResults()
{
    if (queryFn && seedSet.hasAnyValidSeed())
        currentBatch = queryFn(activeMode, activeDirection);
    else
        currentBatch = {};

    checkedStates.assign(currentBatch.items.size(), false);
    for (size_t i = 0; i < currentBatch.items.size(); ++i)
    {
        const auto k = AutomixQueueLogic::normalizePathKey(currentBatch.items[i].file);
        if (k.isNotEmpty() && selectedByPath.count(k) > 0)
            checkedStates[i] = true;
    }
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
                if (i < currentBatch.items.size())
                {
                    const auto k = AutomixQueueLogic::normalizePathKey(currentBatch.items[i].file);
                    if (k.isNotEmpty())
                    {
                        if (isChecked)
                            selectedByPath[k] = currentBatch.items[i];
                        else
                            selectedByPath.erase(k);
                    }
                }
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

int RecommendedTracksDialog::totalSelectedCount() const
{
    return static_cast<int>(selectedByPath.size());
}

int RecommendedTracksDialog::visibleSelectedCount() const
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
    const bool selectAll = (visibleSelectedCount() < static_cast<int>(checkedStates.size()));
    std::fill(checkedStates.begin(), checkedStates.end(), selectAll);
    for (size_t i = 0; i < rowCards.size() && i < currentBatch.items.size(); ++i)
    {
        if (rowCards[i] != nullptr)
            rowCards[i]->setChecked(selectAll);
        const auto k = AutomixQueueLogic::normalizePathKey(currentBatch.items[i].file);
        if (k.isNotEmpty())
        {
            if (selectAll)
                selectedByPath[k] = currentBatch.items[i];
            else
                selectedByPath.erase(k);
        }
    }
    updateSelectionSummary();
}

void RecommendedTracksDialog::updateSelectionSummary()
{
    const int visN = visibleSelectedCount();
    const int totalN = totalSelectedCount();
    const int hiddenN = juce::jmax(0, totalN - visN);
    const bool hasItems = !currentBatch.items.empty();
    const bool allSelected = hasItems && (visN == static_cast<int>(currentBatch.items.size()));

    selectAllToggleBtn.setVisible(hasItems);
    selectAllToggleBtn.setText(allSelected
        ? LanguageManager::trUtf8("Ninguno", "None")
        : LanguageManager::trUtf8("Seleccionar todos", "Select all"));

    addSelectedBtn.setEnabled(totalN > 0);
    addSelectedBtn.setText(LanguageManager::trUtf8("Agregar seleccionados (", "Add selected (")
                           + juce::String(totalN) + ")");
    if (hiddenN > 0)
    {
        addSelectedBtn.setTooltip(LanguageManager::trUtf8("Incluye ", "Includes ")
                                  + juce::String(hiddenN)
                                  + LanguageManager::trUtf8(hiddenN == 1 ? " pista marcada en otra vista" : " pistas marcadas en otras vistas",
                                                            hiddenN == 1 ? " track checked in another view" : " tracks checked in other views"));
    }
    else
    {
        addSelectedBtn.setTooltip(LanguageManager::trUtf8("Agrega las pistas marcadas a la cola de AutoMix",
                                                          "Adds checked tracks to the AutoMix queue"));
    }

    if (totalN > 0)
    {
        addSelectedBtn.setCustomColours(UiPalette::hwActiveBg,
                                        UiPalette::hwKeyText,
                                        UiPalette::hwActiveLed,
                                        UiPalette::hwActiveBorder);
        addSelectedBtn.setBorderWidth(1.5f);
    }
    else
    {
        addSelectedBtn.setCustomColours(UiPalette::hwKeyBg,
                                        UiPalette::textMuted,
                                        UiPalette::textMuted,
                                        UiPalette::hwCardBorder);
        addSelectedBtn.setBorderWidth(1.0f);
    }
}

void RecommendedTracksDialog::refreshTexts()
{
    titleLabel.setText(LanguageManager::trUtf8("Temas recomendados", "Recommended tracks"),
                       juce::dontSendNotification);
    cancelBtn.setText(LanguageManager::trUtf8("Cancelar", "Cancel"));

    continueQueueBtn.setText(LanguageManager::trUtf8("Continuar cola", "Continue queue"));
    mixNowBtn.setText(LanguageManager::trUtf8("Mezclar ahora (ON AIR / NEXT)", "Mix now (ON AIR / NEXT)"));

    dirDownBtn.setText(LanguageManager::trUtf8("\xE2\x86\x93 Bajar ritmo", "\xE2\x86\x93 Slower"));
    dirDownBtn.setTooltip(LanguageManager::trUtf8("Busca temas entre -1% y -10% m\xC3\xA1s lentos",
                                                  "Find tracks between -1% and -10% slower"));
    dirKeepBtn.setText(LanguageManager::trUtf8("= Mantener", "= Keep"));
    dirKeepBtn.setTooltip(LanguageManager::trUtf8("Busca temas en el mismo ritmo",
                                                  "Find tracks in the same tempo range"));
    dirUpBtn.setText(LanguageManager::trUtf8("\xE2\x86\x91 Subir ritmo", "\xE2\x86\x91 Faster"));
    dirUpBtn.setTooltip(LanguageManager::trUtf8("Busca temas entre +1% y +10% m\xC3\xA1s r\xC3\xA1pidos",
                                                "Find tracks between +1% and +10% faster"));

    if (!seedSet.hasAnyValidSeed())
    {
        subtitleLabel.setText(LanguageManager::trUtf8(
            "Carga o selecciona una pista para ver recomendaciones",
            "Load or select a track to see recommendations"), juce::dontSendNotification);
        sectionCountLabel.setText({}, juce::dontSendNotification);
        emptyStateLabel.setText(LanguageManager::trUtf8(
            "Carga o selecciona una pista para ver recomendaciones.\nSolo se sugieren temas locales/USB ya analizados en cach\xC3\xA9.",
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
        seedSummary += juce::String::fromUTF8(" \xC2\xB7 ") + juce::String(seed.bpm, 1) + " BPM";
    if (seed.key.isNotEmpty() && seed.key != "--")
        seedSummary += juce::String::fromUTF8(" \xC2\xB7 ") + seed.key;
    subtitleLabel.setText(seedSummary, juce::dontSendNotification);

    const int nItems = static_cast<int>(currentBatch.items.size());
    juce::String sectionText = LanguageManager::trUtf8("TOP ", "TOP ") + juce::String(nItems)
                             + LanguageManager::trUtf8(" DESDE CACH\xC3\x89 DE DISCOS", " FROM DISK CACHE");
    if (seed.bpm >= 20.0)
    {
        double loBpm = seed.bpm * 0.90;
        double hiBpm = seed.bpm * 1.10;
        if (activeDirection == AutomixRecommended::RhythmDirection::Up)
        {
            loBpm = seed.bpm * 1.01;
            hiBpm = seed.bpm * 1.10;
        }
        else if (activeDirection == AutomixRecommended::RhythmDirection::Down)
        {
            loBpm = seed.bpm * 0.90;
            hiBpm = seed.bpm * 0.99;
        }
        sectionText += LanguageManager::trUtf8(" \xC2\xB7 Objetivo: ", " \xC2\xB7 Target: ")
                    + juce::String(loBpm, 1) + "\xE2\x80\x93" + juce::String(hiBpm, 1) + " BPM";
    }
    sectionCountLabel.setText(sectionText, juce::dontSendNotification);

    if (nItems == 0)
    {
        if (activeDirection == AutomixRecommended::RhythmDirection::Up && seed.bpm >= 20.0)
        {
            emptyStateLabel.setText(LanguageManager::trUtf8(
                "No hay temas cacheados m\xC3\xA1s r\xC3\xA1pidos compatibles cerca de ",
                "No compatible faster cached tracks found near ")
                + juce::String(seed.bpm, 1) + " BPM.",
                juce::dontSendNotification);
        }
        else if (activeDirection == AutomixRecommended::RhythmDirection::Down && seed.bpm >= 20.0)
        {
            emptyStateLabel.setText(LanguageManager::trUtf8(
                "No hay temas cacheados m\xC3\xA1s lentos compatibles cerca de ",
                "No compatible slower cached tracks found near ")
                + juce::String(seed.bpm, 1) + " BPM.",
                juce::dontSendNotification);
        }
        else
        {
            emptyStateLabel.setText(LanguageManager::trUtf8(
                "No hay otras pistas compatibles cacheadas (BPM \xC2\xB1" "10 % / \xC3\x97" "2) en tus discos.",
                "No other compatible cached tracks (BPM \xC2\xB1" "10% / \xC3\x97" "2) found on your disks."),
                juce::dontSendNotification);
        }
        emptyStateLabel.setVisible(true);
        listViewport.setVisible(false);
        footerNoteLabel.setText(LanguageManager::trUtf8(
            "Analiza m\xC3\xA1s carpetas para ampliar sugerencias.",
            "Analyze more folders to expand suggestions."), juce::dontSendNotification);
    }
    else
    {
        emptyStateLabel.setVisible(false);
        listViewport.setVisible(true);
        const int hiddenN = juce::jmax(0, totalSelectedCount() - visibleSelectedCount());
        if (hiddenN > 0)
        {
            footerNoteLabel.setText(
                LanguageManager::trUtf8("Marcadas en otras vistas: ", "Checked in other views: ")
                + juce::String(hiddenN)
                + LanguageManager::trUtf8(" (se agregar\xC3\xA1n juntas)", " (will be added together)"),
                juce::dontSendNotification);
        }
        else if (nItems < 10)
        {
            footerNoteLabel.setText(
                LanguageManager::trUtf8("Mostrando ", "Showing ")
                + juce::String(nItems)
                + LanguageManager::trUtf8(" sugerencias compatibles disponibles en cach\xC3\xA9.",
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
    g.fillAll(UiPalette::bgBase);

    // Cabecera
    g.setColour(UiPalette::hwCardBg);
    const int headerH = seedSet.hasAnyValidSeed() ? 96 : 64;
    g.fillRect(0, 0, getWidth(), headerH);
    g.setColour(UiPalette::hwCardBorder);
    g.drawHorizontalLine(headerH, 0.0f, static_cast<float>(getWidth()));

    // Pie
    const int footerH = 54;
    g.setColour(UiPalette::hwCardBg);
    g.fillRect(0, getHeight() - footerH, getWidth(), footerH);
    g.setColour(UiPalette::hwCardBorder);
    g.drawHorizontalLine(getHeight() - footerH, 0.0f, static_cast<float>(getWidth()));
}

void RecommendedTracksDialog::resized()
{
    auto area = getLocalBounds();

    const int headerH = seedSet.hasAnyValidSeed() ? 96 : 64;
    auto headerArea = area.removeFromTop(headerH).reduced(16, 10);
    titleLabel.setBounds(headerArea.removeFromTop(22));
    headerArea.removeFromTop(2);
    subtitleLabel.setBounds(headerArea.removeFromTop(18));

    if (seedSet.hasAnyValidSeed())
    {
        headerArea.removeFromTop(6);
        auto toggleRow = headerArea.removeFromTop(24);
        if (seedSet.hasSeparateOptions)
        {
            continueQueueBtn.setBounds(toggleRow.removeFromLeft(112));
            toggleRow.removeFromLeft(4);
            mixNowBtn.setBounds(toggleRow.removeFromLeft(194));
            toggleRow.removeFromLeft(10);
        }

        const int dirGroupW = juce::jmin(toggleRow.getWidth(), 324);
        auto dirRow = toggleRow.removeFromRight(dirGroupW);
        const int dirGap = 3;
        const int bw = juce::jmax(60, (dirRow.getWidth() - dirGap * 2) / 3);
        dirDownBtn.setBounds(dirRow.removeFromLeft(bw));
        dirRow.removeFromLeft(dirGap);
        dirKeepBtn.setBounds(dirRow.removeFromLeft(bw));
        dirRow.removeFromLeft(dirGap);
        dirUpBtn.setBounds(dirRow);
    }

    auto footerArea = area.removeFromBottom(54).reduced(16, 11);
    addSelectedBtn.setBounds(footerArea.removeFromRight(202));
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
