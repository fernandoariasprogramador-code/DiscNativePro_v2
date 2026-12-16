#include "AIMatchView.h"
#include "AppFonts.h"
#include "CoverArtGenerator.h"
#include "../services/YouTubeService.h"
#include "UiPalette.h"
#include <cmath>

namespace
{
juce::Font makeUiFont(juce::Typeface::Ptr typeface, float height, int styleFlags = juce::Font::plain)
{
    if (typeface != nullptr)
        return juce::Font(juce::FontOptions(typeface).withHeight(height));
    return juce::Font(juce::FontOptions(height, styleFlags));
}

float measureTextWidth(const juce::Font& font, const juce::String& text)
{
    if (text.isEmpty())
        return 0.0f;
    juce::GlyphArrangement ga;
    ga.addLineOfText(font, text, 0.0f, 0.0f);
    return std::ceil(ga.getBoundingBox(0, -1, true).getWidth());
}
} // namespace

class RecommendationCardComponent : public juce::Component
{
public:
    RecommendationCardComponent(const AIRecommendation& rec, int targetDeck,
                                std::function<void(const juce::File&, int)> loadLocalCb,
                                std::function<void(const juce::File&)> addToAutomixCb,
                                std::function<void(const juce::String&, int)> searchYtCb)
        : recommendation(rec),
          targetDeckIndex(targetDeck),
          onLoadLocal(std::move(loadLocalCb)),
          onAddToAutomix(std::move(addToAutomixCb)),
          onSearchYt(std::move(searchYtCb))
    {
        if (rec.isLocal)
        {
            actionButton.setText(LanguageManager::trUtf8("Cargar Deck ", "Load Deck ") + juce::String(targetDeck + 1));
            actionButton.setTooltip(LanguageManager::trUtf8("Carga esta pista local en el Deck ", "Load this local track onto Deck ") + juce::String(targetDeck + 1));
            actionButton.setIcon(LucideIcons::IconType::Music, 11.0f);
            actionButton.setCustomColours(juce::Colour::fromRGB(16, 185, 129),
                                          juce::Colours::white,
                                          juce::Colours::white,
                                          juce::Colour::fromRGB(5, 150, 105));
            actionButton.onClick = [this]() {
                if (onLoadLocal && recommendation.localFile.existsAsFile())
                    onLoadLocal(recommendation.localFile, targetDeckIndex);
            };

            automixButton.setText(LanguageManager::trUtf8("AutoMix", "AutoMix"));
            automixButton.setTooltip(LanguageManager::trUtf8("Agregar esta pista a la cola de AutoMix", "Add this track to the AutoMix queue"));
            automixButton.setIcon(LucideIcons::IconType::Plus, 11.0f);
            automixButton.setFontSize(10.5f);
            automixButton.setCornerRadius(3.0f);
            automixButton.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                           UiPalette::accentBright,
                                           UiPalette::accentBright,
                                           UiPalette::accent.withAlpha(0.55f));
            automixButton.onClick = [this]() {
                if (onAddToAutomix && recommendation.localFile.existsAsFile())
                {
                    onAddToAutomix(recommendation.localFile);
                    automixButton.setText(LanguageManager::trUtf8("En cola", "Queued"));
                    automixButton.setIcon(LucideIcons::IconType::Check, 11.0f);
                    automixButton.setCustomColours(juce::Colour::fromRGB(6, 78, 59).withAlpha(0.65f),
                                                   juce::Colour::fromRGB(110, 231, 183),
                                                   juce::Colour::fromRGB(110, 231, 183),
                                                   juce::Colour::fromRGB(16, 185, 129).withAlpha(0.6f));
                    juce::Component::SafePointer<RecommendationCardComponent> safeThis(this);
                    juce::Timer::callAfterDelay(1500, [safeThis]() {
                        if (safeThis == nullptr)
                            return;
                        safeThis->automixButton.setText(LanguageManager::trUtf8("AutoMix", "AutoMix"));
                        safeThis->automixButton.setIcon(LucideIcons::IconType::Plus, 11.0f);
                        safeThis->automixButton.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                                                 UiPalette::accentBright,
                                                                 UiPalette::accentBright,
                                                                 UiPalette::accent.withAlpha(0.55f));
                    });
                }
            };
            addAndMakeVisible(automixButton);
        }
        else
        {
            actionButton.setText(LanguageManager::trUtf8("Buscar en YouTube", "Search YouTube"));
            actionButton.setTooltip(LanguageManager::trUtf8("Buscar esta recomendación en YouTube", "Search this recommendation on YouTube"));
            actionButton.setIcon(LucideIcons::IconType::Tv, 11.0f);
            actionButton.setCustomColours(juce::Colour::fromRGB(220, 38, 38),
                                          juce::Colours::white,
                                          juce::Colours::white,
                                          juce::Colour::fromRGB(185, 28, 28));
            actionButton.onClick = [this]() {
                if (onSearchYt)
                    onSearchYt(recommendation.artist + " " + recommendation.title, targetDeckIndex);
            };
        }

        actionButton.setFontSize(11.0f);
        actionButton.setCornerRadius(3.0f);
        addAndMakeVisible(actionButton);
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(4.0f, 3.0f);

        // Dark card background
        g.setColour(juce::Colour::fromRGB(18, 20, 26));
        g.fillRoundedRectangle(bounds, 3.0f);

        // Border
        g.setColour(recommendation.isLocal ? juce::Colour::fromRGB(16, 185, 129).withAlpha(0.35f)
                                           : juce::Colour::fromRGB(38, 43, 56));
        g.drawRoundedRectangle(bounds, 3.0f, 1.0f);

        auto contentArea = bounds.reduced(10.0f, 8.0f);

        // 1. Left Icon Thumbnail (36x36)
        auto iconRect = contentArea.removeFromLeft(36.0f).withHeight(36.0f);
        g.setColour(juce::Colour::fromRGB(28, 32, 44));
        g.fillRoundedRectangle(iconRect, 3.0f);

        LucideIcons::draw(g, recommendation.isLocal ? LucideIcons::IconType::Disc : LucideIcons::IconType::Sparkles,
                          iconRect.reduced(8.0f),
                          recommendation.isLocal ? juce::Colour::fromRGB(16, 185, 129)
                                                 : juce::Colour::fromRGB(147, 51, 234),
                          1.8f);

        contentArea.removeFromLeft(12.0f);

        // Reserve space for right action button(s)
        contentArea.removeFromRight(recommendation.isLocal ? 216.0f : 154.0f);

        // 2. Track Title & Artist
        auto textRect = contentArea;
        auto titleRect = textRect.removeFromTop(18.0f);

        g.setColour(juce::Colours::white);
        g.setFont(makeUiFont(AppFonts::sansBold(), 13.0f, juce::Font::bold));
        juce::String fullTitle = recommendation.title;
        if (recommendation.artist.isNotEmpty())
            fullTitle += juce::String::fromUTF8(" — ") + recommendation.artist;
        g.drawText(fullTitle, titleRect, juce::Justification::centredLeft, true);

        // 3. Badges Row (BPM, Key, Energy, Genre, LOCAL, Affinity) — dynamically measured
        auto badgesRect = textRect.removeFromTop(17.0f);
        float bx = badgesRect.getX();
        const float maxRight = badgesRect.getRight();
        const auto badgeFont = makeUiFont(AppFonts::sansBold(), 9.5f, juce::Font::bold);

        auto drawBadge = [&](const juce::String& text, juce::Colour bg, juce::Colour fg, float maxBadgeWidth = 150.0f) {
            if (text.isEmpty() || bx >= maxRight - 20.0f)
                return;
            const float desiredW = std::ceil(measureTextWidth(badgeFont, text)) + 12.0f;
            float w = juce::jlimit(26.0f, maxBadgeWidth, desiredW);
            const float avail = maxRight - bx;
            if (w > avail)
            {
                if (avail < 34.0f)
                    return;
                w = avail;
            }

            juce::Rectangle<float> r(bx, badgesRect.getY() + 1.0f, w, 15.0f);
            g.setColour(bg);
            g.fillRoundedRectangle(r, 3.0f);
            g.setColour(fg);
            g.setFont(badgeFont);
            g.drawText(text, r.reduced(3.0f, 0.0f), juce::Justification::centred, true);
            bx += w + 5.0f;
        };

        if (recommendation.bpm > 0.0)
        {
            drawBadge(juce::String(recommendation.bpm, 0) + " BPM",
                      juce::Colour::fromRGB(30, 41, 59),
                      juce::Colour::fromRGB(148, 163, 184));
        }

        if (recommendation.key.isNotEmpty() && recommendation.key != "--")
        {
            drawBadge(recommendation.key,
                      juce::Colour::fromRGB(30, 58, 138).withAlpha(0.45f),
                      UiPalette::accentBright);
        }

        if (recommendation.energy > 0)
        {
            const juce::Colour energyBg = (recommendation.energy >= 8)
                ? juce::Colour::fromRGB(127, 29, 29).withAlpha(0.45f)
                : (recommendation.energy >= 5
                    ? juce::Colour::fromRGB(120, 53, 15).withAlpha(0.45f)
                    : juce::Colour::fromRGB(30, 58, 138).withAlpha(0.4f));
            const juce::Colour energyFg = (recommendation.energy >= 8)
                ? juce::Colour::fromRGB(252, 165, 165)
                : (recommendation.energy >= 5
                    ? juce::Colour::fromRGB(253, 224, 71)
                    : juce::Colour::fromRGB(147, 197, 253));
            drawBadge("E: " + juce::String(recommendation.energy) + "/10", energyBg, energyFg);
        }

        if (recommendation.genre.isNotEmpty())
        {
            drawBadge(recommendation.genre,
                      juce::Colour::fromRGB(55, 48, 163).withAlpha(0.35f),
                      juce::Colour::fromRGB(192, 132, 252), 140.0f);
        }

        if (recommendation.isLocal)
        {
            drawBadge("LOCAL",
                      juce::Colour::fromRGB(6, 78, 59).withAlpha(0.45f),
                      juce::Colour::fromRGB(52, 211, 153));
        }

        auto mt = recommendation.matchType.toLowerCase().trim();
        if (mt == "crowd")
        {
            drawBadge("CROWD",
                      juce::Colour::fromRGB(120, 53, 15).withAlpha(0.45f),
                      juce::Colour::fromRGB(251, 191, 36));
        }
        else if (mt == "harmonic")
        {
            drawBadge(LanguageManager::trUtf8("ARMONÍA", "HARMONY"),
                      juce::Colour::fromRGB(30, 58, 138).withAlpha(0.45f),
                      UiPalette::accentBright);
        }
        else
        {
            drawBadge(LanguageManager::trUtf8("GÉNERO", "GENRE"),
                      juce::Colour::fromRGB(55, 48, 163).withAlpha(0.35f),
                      juce::Colour::fromRGB(192, 132, 252));
        }

        // 4. Reason Subtitle
        if (recommendation.reason.isNotEmpty())
        {
            auto reasonRect = textRect;
            g.setColour(juce::Colour::fromRGB(142, 149, 165));
            g.setFont(makeUiFont(AppFonts::sansRegular(), 10.5f, juce::Font::italic));
            g.drawText(recommendation.reason,
                       reasonRect, juce::Justification::centredLeft, true);
        }
    }

    void resized() override
    {
        auto bounds = getLocalBounds().reduced(12, 14);
        const int btnY = bounds.getCentreY() - 15;
        if (recommendation.isLocal)
        {
            actionButton.setBounds(bounds.removeFromRight(112).withHeight(30).withY(btnY));
            bounds.removeFromRight(6);
            automixButton.setBounds(bounds.removeFromRight(88).withHeight(30).withY(btnY));
        }
        else
        {
            actionButton.setBounds(bounds.removeFromRight(142).withHeight(30).withY(btnY));
        }
    }

private:
    AIRecommendation recommendation;
    int targetDeckIndex;
    std::function<void(const juce::File&, int)> onLoadLocal;
    std::function<void(const juce::File&)> onAddToAutomix;
    std::function<void(const juce::String&, int)> onSearchYt;
    DjButton actionButton;
    DjButton automixButton;
};

class AIMatchView::CardListContainer : public juce::Component
{
public:
    CardListContainer() = default;

    void clear()
    {
        cards.clear();
        resized();
    }

    void updateWidth(int newWidth)
    {
        setSize(newWidth, getHeight());
        resized();
    }

    void addCard(std::unique_ptr<RecommendationCardComponent> card)
    {
        addAndMakeVisible(*card);
        cards.push_back(std::move(card));
        resized();
    }

    void resized() override
    {
        int y = 0;
        const int cardHeight = 70;
        const int w = getWidth();

        for (auto& c : cards)
        {
            c->setBounds(0, y, w, cardHeight);
            y += cardHeight + 4;
        }

        setSize(w, std::max(y, 10));
    }

private:
    std::vector<std::unique_ptr<RecommendationCardComponent>> cards;
};

AIMatchView::AIMatchView()
    : listContainer(std::make_unique<CardListContainer>())
{
    selectedEnergy = AIService::getSessionEnergyIntent();

    // Scope selector (Solo mi biblioteca vs Descubrir)
    scopeCombo.setJustificationType(juce::Justification::centredLeft);
    scopeCombo.onChange = [this]() {
        const int id = scopeCombo.getSelectedId();
        selectedScope = (id == 1) ? AISearchScope::LocalLibrary : AISearchScope::Discover;
        currentContext.scope = selectedScope;
        if (!tryRestoreFromCache())
        {
            recommendations.clear();
            isLocalFallbackMode = false;
            loadedFromCache = false;
            resultsUncertain = false;
            modeBannerMessage = {};
            errorMessage = {};
            updateCardList();
            updateActionButtonsText();
            resized();
            repaint();
        }
    };
    addAndMakeVisible(scopeCombo);

    // Energy curve selector
    energyCombo.setJustificationType(juce::Justification::centredLeft);
    energyCombo.onChange = [this]() {
        const int id = energyCombo.getSelectedId();
        if (id >= 1 && id <= 6)
            selectedEnergy = static_cast<AIEnergyIntent>(id - 1);
        else
            selectedEnergy = AIEnergyIntent::Auto;
        currentContext.energyIntent = selectedEnergy;
        AIService::setSessionEnergyIntent(selectedEnergy);

        if (!tryRestoreFromCache())
        {
            recommendations.clear();
            isLocalFallbackMode = false;
            loadedFromCache = false;
            resultsUncertain = false;
            modeBannerMessage = {};
            errorMessage = {};
            updateCardList();
            updateActionButtonsText();
            resized();
            repaint();
        }
    };
    addAndMakeVisible(energyCombo);

    // Header Buttons
    refreshButton.setIcon(LucideIcons::IconType::Sparkles, 12.0f);
    refreshButton.setFontSize(11.0f);
    refreshButton.setCornerRadius(3.0f);
    refreshButton.setCustomColours(juce::Colour::fromRGB(88, 28, 135),
                                   juce::Colours::white,
                                   juce::Colours::white,
                                   juce::Colour::fromRGB(126, 34, 206));
    refreshButton.onClick = [this]() { refreshRecommendations(true); };
    addAndMakeVisible(refreshButton);

    settingsShortcutButton.setIcon(LucideIcons::IconType::Sliders, 12.0f);
    settingsShortcutButton.setFontSize(11.0f);
    settingsShortcutButton.setCornerRadius(3.0f);
    settingsShortcutButton.setCustomColours(juce::Colour::fromRGB(24, 27, 36),
                                            juce::Colour::fromRGB(142, 149, 165),
                                            juce::Colours::white,
                                            juce::Colour::fromRGB(45, 52, 70));
    settingsShortcutButton.onClick = [this]() {
        if (onOpenSettings)
            onOpenSettings();
    };
    addAndMakeVisible(settingsShortcutButton);

    // Viewport for scrollable cards
    viewport.setViewedComponent(listContainer.get(), false);
    viewport.setScrollBarsShown(true, false);
    addAndMakeVisible(viewport);

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();
}

AIMatchView::~AIMatchView()
{
    LanguageManager::getInstance().removeListener(this);
}

void AIMatchView::languageChanged()
{
    refreshLanguage();
}

void AIMatchView::populateFilterCombos()
{
    const int scopeId = (selectedScope == AISearchScope::LocalLibrary) ? 1 : 2;
    scopeCombo.clear(juce::dontSendNotification);
    scopeCombo.addItem(LanguageManager::trUtf8("Solo mi biblioteca", "Only my library"), 1);
    scopeCombo.addItem(LanguageManager::trUtf8("Descubrir", "Discover"), 2);
    scopeCombo.setSelectedId(scopeId, juce::dontSendNotification);
    scopeCombo.setTooltip(LanguageManager::trUtf8("Alcance de recomendaciones: solo pistas locales o descubrir nuevas + locales",
                                                  "Recommendation scope: local library tracks only or discover new + local"));

    const int energyId = static_cast<int>(selectedEnergy) + 1;
    energyCombo.clear(juce::dontSendNotification);
    energyCombo.addItem(LanguageManager::trUtf8("Energía: Auto", "Energy: Auto"), 1);
    energyCombo.addItem(LanguageManager::trUtf8("Warm-up", "Warm-up"), 2);
    energyCombo.addItem(LanguageManager::trUtf8("Mantener", "Maintain"), 3);
    energyCombo.addItem(LanguageManager::trUtf8("Subir", "Build"), 4);
    energyCombo.addItem(LanguageManager::trUtf8("Peak", "Peak"), 5);
    energyCombo.addItem(LanguageManager::trUtf8("Bajar", "Cool-down"), 6);
    energyCombo.setSelectedId(energyId, juce::dontSendNotification);
    energyCombo.setTooltip(LanguageManager::trUtf8("Intención energética de la siguiente mezcla (también usada por AutoMix IA)",
                                                   "Energy intention for the next transition (also used by Smart AutoMix)"));
}

void AIMatchView::updateActionButtonsText()
{
    if (!recommendations.empty())
    {
        refreshButton.setText(LanguageManager::trUtf8("Regenerar", "Regenerate"));
        refreshButton.setTooltip(LanguageManager::trUtf8("Forzar una nueva generación ignorando la caché",
                                                         "Force a fresh generation bypassing cache"));
    }
    else
    {
        refreshButton.setText(LanguageManager::trUtf8("Generar", "Generate"));
        refreshButton.setTooltip(LanguageManager::trUtf8("Generar sugerencias de mezcla para la pista activa",
                                                         "Generate transition suggestions for the active track"));
    }
}

void AIMatchView::refreshLanguage()
{
    populateFilterCombos();
    updateActionButtonsText();
    settingsShortcutButton.setText(LanguageManager::trUtf8("Configurar IA", "Configure AI"));
    settingsShortcutButton.setTooltip(LanguageManager::trUtf8("Abrir ajustes de Inteligencia Artificial",
                                                              "Open Artificial Intelligence settings"));

    if (isLocalFallbackMode && !recommendations.empty())
    {
        modeBannerMessage = LanguageManager::trUtf8(
            "Modo Local / Crowd (sin API key requerida) — usando afinidad armónica, BPM y audiencia",
            "Local / Crowd Mode (no API key required) — using harmonic affinity, BPM & crowd signals");
    }
    else if (loadedFromCache && !recommendations.empty())
    {
        modeBannerMessage = LanguageManager::trUtf8(
            "Resultados en caché para esta pista y filtros · pulsa Regenerar para actualizar",
            "Cached results for this track & filters · click Regenerate to refresh");
    }

    updateCardList();
    resized();
    repaint();
}

juce::String AIMatchView::buildTrackSignature(const CurrentTrackContext& ctx) const
{
    return ctx.title.trim().toLowerCase() + "|"
         + ctx.artist.trim().toLowerCase() + "|"
         + ctx.videoId.trim() + "|"
         + juce::String(ctx.bpm, 1) + "|"
         + ctx.key.trim().toUpperCase();
}

juce::String AIMatchView::buildCacheKey(const CurrentTrackContext& ctx) const
{
    juce::String aiKeyPart;
    if (!AIService::isEnabled() || !AIService::isConfigured())
    {
        aiKeyPart = "local_fallback";
    }
    else
    {
        const auto prov = AIService::getProvider();
        aiKeyPart = AIService::getProviderName(prov) + "|" + AIService::getModel(prov);
        if (prov == AIProvider::Local)
            aiKeyPart += "|" + AIService::getLocalEndpoint();
    }

    return buildTrackSignature(ctx) + "|scope:" + juce::String((int)selectedScope)
         + "|energy:" + juce::String((int)selectedEnergy)
         + "|ai:" + aiKeyPart;
}

std::vector<CandidateTrackInfo> AIMatchView::collectLocalCandidates() const
{
    if (onRequestLocalTracks)
    {
        auto fresh = onRequestLocalTracks();
        if (!fresh.empty())
            return fresh;
    }
    return localTracks;
}

bool AIMatchView::tryRestoreFromCache()
{
    if (currentContext.title.isEmpty() && currentContext.artist.isEmpty())
        return false;

    const auto key = buildCacheKey(currentContext);
    auto it = recommendationCache.find(key);
    if (it == recommendationCache.end())
        return false;

    recommendations = it->second.recommendations;
    isLocalFallbackMode = it->second.isLocalFallback;
    resultsUncertain = it->second.resultsUncertain;
    loadedFromCache = true;
    errorMessage = {};

    const auto candidates = collectLocalCandidates();
    if (!candidates.empty())
        AIService::resolveLocalMatches(recommendations, candidates);

    if (isLocalFallbackMode)
    {
        modeBannerMessage = LanguageManager::trUtf8(
            "Modo Local / Crowd (sin API key requerida) · desde caché",
            "Local / Crowd Mode (no API key required) · cached");
    }
    else
    {
        modeBannerMessage = LanguageManager::trUtf8(
            "Resultados en caché para esta pista y filtros · pulsa Regenerar para actualizar",
            "Cached results for this track & filters · click Regenerate to refresh");
    }

    updateCardList();
    updateActionButtonsText();
    resized();
    repaint();
    return true;
}

void AIMatchView::updateActiveTrack(const CurrentTrackContext& ctx)
{
    const juce::String newSig = buildTrackSignature(ctx);
    const bool trackChanged = (newSig != activeTrackSignature);

    currentContext = ctx;
    currentContext.scope = selectedScope;
    currentContext.energyIntent = selectedEnergy;

    // Precarga de señal de audiencia al cambiar de video
    if (ctx.isVideo && ctx.videoId.isNotEmpty() && ctx.videoId != lastPrefetchedVideoId)
    {
        lastPrefetchedVideoId = ctx.videoId;
        YouTubeService::prefetchAudienceSignals(ctx.videoId);
    }

    if (trackChanged)
    {
        activeTrackSignature = newSig;
        errorMessage = {};
        statusMessage = {};

        if (!tryRestoreFromCache())
        {
            recommendations.clear();
            isLocalFallbackMode = false;
            loadedFromCache = false;
            resultsUncertain = false;
            modeBannerMessage = {};
            updateCardList();
            updateActionButtonsText();
            resized();
            repaint();
        }
    }
}

void AIMatchView::setLocalLibraryFiles(const std::vector<juce::File>& files)
{
    localTracks.clear();
    localTracks.reserve(files.size());
    for (const auto& f : files)
    {
        CandidateTrackInfo c;
        c.title = f.getFileNameWithoutExtension();
        c.file = f;
        localTracks.push_back(std::move(c));
    }
}

void AIMatchView::setLocalLibraryTracks(const std::vector<CandidateTrackInfo>& tracks)
{
    localTracks = tracks;
}

void AIMatchView::refreshRecommendations(bool forceRefresh)
{
    if (currentContext.title.isEmpty() && currentContext.artist.isEmpty())
    {
        errorMessage = LanguageManager::trUtf8("Carga y reproduce una pista primero en cualquier bandeja para generar recomendaciones.",
                                               "Load and play a track first on any deck to generate recommendations.");
        resultsUncertain = false;
        isLocalFallbackMode = false;
        loadedFromCache = false;
        modeBannerMessage = {};
        recommendations.clear();
        listContainer->clear();
        updateActionButtonsText();
        resized();
        repaint();
        return;
    }

    if (!forceRefresh && tryRestoreFromCache())
        return;

    auto candidates = collectLocalCandidates();
    if (selectedScope == AISearchScope::LocalLibrary && candidates.empty())
    {
        errorMessage = LanguageManager::trUtf8("Tu biblioteca local está vacía. Importa música o cambia el alcance a 'Descubrir'.",
                                               "Your local library is empty. Import tracks or switch scope to 'Discover'.");
        recommendations.clear();
        listContainer->clear();
        isLocalFallbackMode = false;
        loadedFromCache = false;
        resultsUncertain = false;
        modeBannerMessage = {};
        updateActionButtonsText();
        resized();
        repaint();
        return;
    }

    CurrentTrackContext reqCtx = currentContext;
    reqCtx.scope = selectedScope;
    reqCtx.energyIntent = selectedEnergy;

    if (selectedScope == AISearchScope::LocalLibrary)
    {
        auto scored = AIService::scoreLocalCandidates(reqCtx, candidates, true);
        if (scored.empty())
            scored = AIService::scoreLocalCandidates(reqCtx, candidates, false);

        const size_t numToPass = std::min((size_t)30, scored.size());
        reqCtx.libraryCandidates.clear();
        reqCtx.libraryCandidates.reserve(numToPass);
        for (size_t i = 0; i < numToPass; ++i)
        {
            auto info = scored[i].item;
            info.index = static_cast<int>(i + 1);
            reqCtx.libraryCandidates.push_back(std::move(info));
        }
    }

    const auto cacheKey = buildCacheKey(reqCtx);
    const bool useCloudOrLocalLlm = AIService::isEnabled() && AIService::isConfigured();

    isLoading = true;
    errorMessage = {};
    modeBannerMessage = {};
    loadedFromCache = false;
    statusMessage = useCloudOrLocalLlm
        ? LanguageManager::trUtf8("Analizando pista y generando mezclas armónicas...",
                                  "Analyzing track and generating harmonic transitions...")
        : LanguageManager::trUtf8("Calculando mezclas compatibles en Modo Local / Crowd...",
                                  "Computing compatible transitions in Local / Crowd Mode...");
    listContainer->clear();
    repaint();

    juce::Component::SafePointer<AIMatchView> safeThis(this);

    if (!useCloudOrLocalLlm)
    {
        AIService::buildLocalAndCrowdRecommendationsAsync(reqCtx, candidates,
            [safeThis, cacheKey, candidates](const std::vector<AIRecommendation>& recs, const juce::String& /*status*/) {
                if (safeThis == nullptr)
                    return;

                safeThis->isLoading = false;
                safeThis->isLocalFallbackMode = true;
                safeThis->loadedFromCache = false;
                safeThis->resultsUncertain = false;

                if (recs.empty())
                {
                    safeThis->recommendations.clear();
                    safeThis->modeBannerMessage = {};
                    safeThis->errorMessage = LanguageManager::trUtf8(
                        "No se encontraron pistas compatibles en tu biblioteca ni señal de audiencia. Importa más música o configura una API Key en Ajustes.",
                        "No compatible tracks found in your library or audience signals. Import more music or configure an API Key in Settings.");
                    safeThis->updateCardList();
                    safeThis->updateActionButtonsText();
                    safeThis->resized();
                    safeThis->repaint();
                    return;
                }

                safeThis->recommendations = recs;
                AIService::resolveLocalMatches(safeThis->recommendations, candidates);
                safeThis->modeBannerMessage = LanguageManager::trUtf8(
                    "Modo Local / Crowd (sin API key requerida) — usando afinidad armónica, BPM y audiencia",
                    "Local / Crowd Mode (no API key required) — using harmonic affinity, BPM & crowd signals");

                CachedMatchResult cached;
                cached.recommendations = safeThis->recommendations;
                cached.isLocalFallback = true;
                cached.resultsUncertain = false;
                cached.statusBanner = safeThis->modeBannerMessage;
                safeThis->recommendationCache[cacheKey] = std::move(cached);

                safeThis->updateCardList();
                safeThis->updateActionButtonsText();
                safeThis->resized();
                safeThis->repaint();
            });
        return;
    }

    AIService::requestRecommendationsAsync(reqCtx,
        [safeThis, cacheKey, candidates](const std::vector<AIRecommendation>& recs, const juce::String& err) {
            if (safeThis == nullptr)
                return;

            safeThis->isLoading = false;
            safeThis->isLocalFallbackMode = false;
            safeThis->loadedFromCache = false;

            if (err.isNotEmpty() && recs.empty())
            {
                safeThis->recommendations.clear();
                safeThis->errorMessage = err;
                safeThis->resultsUncertain = false;
                safeThis->modeBannerMessage = {};
                safeThis->updateCardList();
                safeThis->updateActionButtonsText();
                safeThis->resized();
                safeThis->repaint();
                return;
            }

            safeThis->recommendations = recs;
            AIService::resolveLocalMatches(safeThis->recommendations, candidates);

            bool anyKnown = safeThis->recommendations.empty();
            for (const auto& r : safeThis->recommendations)
            {
                if (r.known)
                {
                    anyKnown = true;
                    break;
                }
            }
            safeThis->resultsUncertain = !anyKnown;
            safeThis->modeBannerMessage = {};

            CachedMatchResult cached;
            cached.recommendations = safeThis->recommendations;
            cached.isLocalFallback = false;
            cached.resultsUncertain = safeThis->resultsUncertain;
            safeThis->recommendationCache[cacheKey] = std::move(cached);

            safeThis->updateCardList();
            safeThis->updateActionButtonsText();
            safeThis->resized();
            safeThis->repaint();
        });
}

void AIMatchView::updateCardList()
{
    listContainer->clear();

    // The target deck is the opposite deck (0 if currently 1, 1 if currently 0)
    const int targetDeck = (currentContext.activeDeck == 0) ? 1 : 0;

    for (const auto& r : recommendations)
    {
        auto card = std::make_unique<RecommendationCardComponent>(
            r, targetDeck, onLoadLocalTrack, onAddToAutomix, onSearchYouTube);
        listContainer->addCard(std::move(card));
    }

    listContainer->resized();
}

void AIMatchView::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    // Background #0c0d10
    g.fillAll(juce::Colour::fromRGB(12, 13, 16));

    // Top Header bar background (38px)
    auto headerRect = bounds.removeFromTop(38.0f);
    g.setColour(juce::Colour::fromRGB(16, 18, 23));
    g.fillRect(headerRect);
    g.setColour(juce::Colour::fromRGB(28, 31, 40));
    g.drawHorizontalLine(37, 0.0f, (float)getWidth());

    // Context label in header (stop cleanly before right-hand controls)
    auto infoArea = headerRect.reduced(10.0f, 6.0f);
    const int leftEdgeOfRightControls = scopeCombo.getWidth() > 0 ? scopeCombo.getX() - 10 : getWidth() - 520;
    if (leftEdgeOfRightControls > infoArea.getX() + 40.0f)
        infoArea.setRight((float)leftEdgeOfRightControls);

    juce::String contextText = LanguageManager::trUtf8("Pista Activa: ", "Active Track: ");
    if (currentContext.title.isNotEmpty())
    {
        contextText << "\"" << currentContext.title << "\"";
        if (currentContext.artist.isNotEmpty())
            contextText << " - " << currentContext.artist;
        if (currentContext.bpm > 0.0)
            contextText << " (" << juce::String(currentContext.bpm, 1) << " BPM";
        if (currentContext.key.isNotEmpty() && currentContext.key != "--")
            contextText << (currentContext.bpm > 0.0 ? " / " : " (") << currentContext.key;
        if (currentContext.bpm > 0.0 || (currentContext.key.isNotEmpty() && currentContext.key != "--"))
            contextText << ")";
    }
    else
    {
        contextText << LanguageManager::trUtf8("Ninguna (Reproduce en Deck 1 o Deck 2)", "None (Play on Deck 1 or Deck 2)");
    }

    if (resultsUncertain && !recommendations.empty())
        contextText << LanguageManager::trUtf8("  •  poco conocido (por género)", "  •  less known (by genre)");

    g.setColour(juce::Colour::fromRGB(192, 132, 252));
    LucideIcons::draw(g, LucideIcons::IconType::Sparkles,
                      juce::Rectangle<float>(infoArea.getX(), infoArea.getY() + 4.0f, 15.0f, 15.0f),
                      juce::Colour::fromRGB(192, 132, 252), 1.6f);

    infoArea.removeFromLeft(22.0f);
    g.setColour(juce::Colours::white);
    g.setFont(makeUiFont(AppFonts::sansBold(), 12.0f, juce::Font::bold));
    g.drawText(contextText, infoArea, juce::Justification::centredLeft, true);

    // Optional Mode / Cache Info Banner (22px below header)
    const bool showBanner = !isLoading && errorMessage.isEmpty() && !recommendations.empty() && modeBannerMessage.isNotEmpty();
    if (showBanner)
    {
        auto bannerRect = bounds.removeFromTop(22.0f);
        const juce::Colour bg = isLocalFallbackMode
            ? juce::Colour::fromRGB(6, 78, 59).withAlpha(0.28f)
            : UiPalette::accentDim.withAlpha(0.28f);
        const juce::Colour fg = isLocalFallbackMode
            ? juce::Colour::fromRGB(110, 231, 183)
            : UiPalette::accentBright;
        g.setColour(bg);
        g.fillRect(bannerRect);
        g.setColour(fg);
        g.setFont(makeUiFont(AppFonts::sansRegular(), 10.5f, juce::Font::plain));
        g.drawText(modeBannerMessage, bannerRect.reduced(12.0f, 0.0f), juce::Justification::centredLeft, true);
    }

    // Empty / Status / Error states
    const int contentTop = 38 + (showBanner ? 22 : 0);
    if (isLoading)
    {
        auto center = getLocalBounds().reduced(20).withTrimmedTop(contentTop);
        g.setColour(juce::Colour::fromRGB(192, 132, 252));
        g.setFont(makeUiFont(AppFonts::sansBold(), 13.0f, juce::Font::bold));
        g.drawText(statusMessage, center, juce::Justification::centred, false);
    }
    else if (errorMessage.isNotEmpty())
    {
        auto center = getLocalBounds().reduced(20).withTrimmedTop(contentTop);
        g.setColour(juce::Colour::fromRGB(239, 68, 68));
        g.setFont(makeUiFont(AppFonts::sansRegular(), 12.5f, juce::Font::plain));
        g.drawText(errorMessage, center, juce::Justification::centred, true);
    }
    else if (recommendations.empty())
    {
        auto center = getLocalBounds().reduced(20).withTrimmedTop(contentTop);
        g.setColour(juce::Colour::fromRGB(142, 149, 165));
        g.setFont(makeUiFont(AppFonts::sansRegular(), 12.5f, juce::Font::plain));
        const auto hint = (AIService::isEnabled() && AIService::isConfigured())
            ? LanguageManager::trUtf8("Haz clic en 'Generar' para obtener mezclas sugeridas por IA.",
                                      "Click 'Generate' to get AI suggested transitions.")
            : LanguageManager::trUtf8("Haz clic en 'Generar' para sugerencias en Modo Local / Crowd (o configura una IA en Ajustes).",
                                      "Click 'Generate' for Local / Crowd Mode suggestions (or configure an AI in Settings).");
        g.drawText(hint, center, juce::Justification::centred, true);
    }
}

void AIMatchView::resized()
{
    auto area = getLocalBounds();
    auto header = area.removeFromTop(38).reduced(8, 6);

    settingsShortcutButton.setBounds(header.removeFromRight(102));
    header.removeFromRight(6);
    refreshButton.setBounds(header.removeFromRight(112));
    header.removeFromRight(6);
    energyCombo.setBounds(header.removeFromRight(116));
    header.removeFromRight(6);
    scopeCombo.setBounds(header.removeFromRight(142));

    const bool showBanner = !isLoading && errorMessage.isEmpty() && !recommendations.empty() && modeBannerMessage.isNotEmpty();
    if (showBanner)
        area.removeFromTop(22);

    viewport.setBounds(area.reduced(6, 4));
    if (listContainer)
    {
        listContainer->updateWidth(juce::jmax(100, viewport.getWidth() - 14));
    }
}
