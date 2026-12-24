#include "YouTubeLibraryView.h"
#include "LibraryComponent.h"
#include "AiMixCellButton.h"
#include "../services/YouTubeAudioDownloader.h"
#include "../services/LibraryCacheManager.h"
#include "UiPalette.h"
#include <algorithm>
#include <chrono>
#include <thread>
#include <unordered_set>

namespace
{
    class YtDownloadButtonComponent : public juce::Component
    {
    public:
        YtDownloadButtonComponent()
        {
            btn.setFontSize(10.0f);
            btn.setCornerRadius(3.0f);
            btn.onClick = [this]() {
                if (videoId.isEmpty() || YouTubeAudioDownloader::getInstance().isDownloading(videoId))
                    return;

                if (YouTubeAudioDownloader::getSavedDownloadsFile(videoId).existsAsFile())
                {
                    refreshFromCacheState();
                    return;
                }

                // Solo guarda permanentemente si ya está en caché temporal (acción explícita del usuario).
                if (YouTubeAudioDownloader::getInstance().getCachedAudioFile(videoId).existsAsFile())
                {
                    if (onSaveRequested && onSaveRequested())
                        refreshFromCacheState();
                }
            };
            addAndMakeVisible(btn);
        }

        void setTrack(const YouTubeSearchResult& item,
                      const juce::String& genre,
                      std::function<bool()> onSaveCallback)
        {
            videoId = item.id;
            trackTitle = item.title;
            trackArtist = item.artist;
            trackGenre = genre;
            onSaveRequested = std::move(onSaveCallback);
            refreshFromCacheState();
        }

        void refreshFromCacheState()
        {
            if (videoId.isEmpty())
                return;

            const bool isSaved = YouTubeAudioDownloader::getSavedDownloadsFile(videoId).existsAsFile();
            const bool isDown = YouTubeAudioDownloader::getInstance().isDownloading(videoId);
            const bool isCached = YouTubeAudioDownloader::getInstance().getCachedAudioFile(videoId).existsAsFile();

            if (isSaved)
            {
                btn.setEnabled(false);
                btn.setIcon(LucideIcons::IconType::Check, 11.0f);
                btn.setText(LanguageManager::trUtf8("Guardado", "Saved"));
                btn.setCustomColours(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.20f),
                                     juce::Colour::fromRGB(52, 211, 153),
                                     juce::Colour::fromRGB(52, 211, 153),
                                     juce::Colour::fromRGB(16, 185, 129).withAlpha(0.35f));
                btn.setTooltip(LanguageManager::trUtf8("Guardado permanentemente en disco", "Permanently saved to disk"));
            }
            else if (isDown)
            {
                btn.setEnabled(false);
                btn.setIcon(LucideIcons::IconType::Download, 11.0f);
                btn.setText(LanguageManager::trUtf8("Bajando...", "Downloading..."));
                btn.setCustomColours(juce::Colour::fromRGB(245, 158, 11).withAlpha(0.20f),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(251, 191, 36),
                                     juce::Colour::fromRGB(245, 158, 11).withAlpha(0.35f));
                btn.setTooltip(LanguageManager::trUtf8("Descargando audio a caché temporal...", "Downloading audio to temp cache..."));
            }
            else if (isCached)
            {
                btn.setEnabled(true);
                btn.setIcon(LucideIcons::IconType::Download, 11.0f);
                btn.setText(LanguageManager::trUtf8("Guardar en disco", "Save to disk"));
                btn.setCustomColours(UiPalette::accent.withAlpha(0.20f),
                                     UiPalette::accentBright,
                                     UiPalette::accentBright,
                                     UiPalette::accent.withAlpha(0.45f));
                btn.setTooltip(LanguageManager::trUtf8("Guardar esta pista de caché permanentemente en disco",
                                                       "Save this cached track permanently to disk"));
            }
            else
            {
                btn.setEnabled(false);
                btn.setIcon(LucideIcons::IconType::Music, 10.5f);
                btn.setText(LanguageManager::trUtf8("Solo lista", "List only"));
                btn.setCustomColours(juce::Colour::fromRGB(18, 21, 29),
                                     juce::Colour::fromRGB(100, 108, 125),
                                     juce::Colour::fromRGB(100, 108, 125),
                                     juce::Colour::fromRGB(32, 36, 48));
                btn.setTooltip(LanguageManager::trUtf8("Carga en un plato o pulsa + para bajarlo a caché temporal y añadirlo a AutoMix",
                                                       "Load to a deck or click + to download to temp cache and add to AutoMix"));
            }
        }

        void resized() override
        {
            auto area = getLocalBounds();
            int btnH = 26;
            int y = (area.getHeight() - btnH) / 2;
            btn.setBounds(area.reduced(4, y));
        }

    private:
        DjButton btn;
        juce::String videoId;
        juce::String trackTitle;
        juce::String trackArtist;
        juce::String trackGenre;
        std::function<bool()> onSaveRequested;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(YtDownloadButtonComponent)
    };
}

YouTubeLibraryView::YouTubeLibraryView()
{
    // 1. Header Title
    headerTitle.setText("YouTube DJ Streaming", juce::dontSendNotification);
    headerTitle.setFont(juce::FontOptions(13.0f, juce::Font::bold));
    headerTitle.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(headerTitle);

    // 1b. Playback Mode Toggle: Audio (Native) vs Video (Web)
    audioModeBtn.setIcon(LucideIcons::IconType::Music, 11.0f);
    audioModeBtn.setFontSize(11.0f);
    audioModeBtn.setCornerRadius(3.0f);
    audioModeBtn.setTooltip(LanguageManager::trUtf8("Reproducir en modo Audio nativo", "Play in native Audio mode"));
    audioModeBtn.onClick = [this]() {
        YouTubeService::setAudioPlaybackMode(true);
        updateModeButtons();
    };
    addAndMakeVisible(audioModeBtn);

    videoModeBtn.setIcon(LucideIcons::IconType::Video, 11.0f);
    videoModeBtn.setFontSize(11.0f);
    videoModeBtn.setCornerRadius(3.0f);
    videoModeBtn.setTooltip(LanguageManager::trUtf8("Reproducir en modo Video híbrido", "Play in hybrid Video mode"));
    videoModeBtn.onClick = [this]() {
        YouTubeService::setAudioPlaybackMode(false);
        updateModeButtons();
    };
    addAndMakeVisible(videoModeBtn);
    updateModeButtons();

    // 2. Search Box
    searchBox.setTextToShowWhenEmpty("Buscar canciones, mixes o pegar enlace de YouTube...", juce::Colour::fromRGB(110, 118, 135));
    searchBox.setColour(juce::TextEditor::backgroundColourId, juce::Colour::fromRGB(16, 18, 25));
    searchBox.setColour(juce::TextEditor::textColourId, juce::Colours::white);
    searchBox.setColour(juce::TextEditor::outlineColourId, juce::Colour::fromRGB(38, 43, 58));
    searchBox.onReturnKey = [this]() { performSearch(searchBox.getText()); };
    addAndMakeVisible(searchBox);

    // 3. Search Button
    searchBtn.setIcon(LucideIcons::IconType::Search, 13.0f);
    searchBtn.setText("Buscar");
    searchBtn.setFontSize(11.0f);
    searchBtn.setCornerRadius(3.0f);
    searchBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 36),
                               UiPalette::accentBright,
                               UiPalette::accentBright,
                               juce::Colour::fromRGB(38, 43, 56));
    searchBtn.onClick = [this]() { performSearch(searchBox.getText()); };
    searchBtn.setTooltip(LanguageManager::trUtf8("Busca en YouTube el texto del campo", "Search YouTube for the query"));
    addAndMakeVisible(searchBtn);

    // 4. Paste URL Button
    pasteUrlBtn.setIcon(LucideIcons::IconType::Plus, 12.0f);
    pasteUrlBtn.setText("Pegar URL");
    pasteUrlBtn.setFontSize(11.0f);
    pasteUrlBtn.setCornerRadius(3.0f);
    pasteUrlBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 36),
                                 juce::Colour::fromRGB(245, 158, 11),
                                 juce::Colour::fromRGB(245, 158, 11),
                                 juce::Colour::fromRGB(38, 43, 56));
    pasteUrlBtn.onClick = [this]() { handlePasteUrl(); };
    pasteUrlBtn.setTooltip(LanguageManager::trUtf8("Pega una URL de YouTube desde el portapapeles", "Paste a YouTube URL from the clipboard"));
    addAndMakeVisible(pasteUrlBtn);

    // 4b. Radio IA row (busca con IA + descarga a carpeta caché temporal de YouTube)
    radioPromptBox.setMultiLine(false);
    radioPromptBox.setReturnKeyStartsNewLine(false);
    radioPromptBox.setColour(juce::TextEditor::backgroundColourId, juce::Colour::fromRGB(16, 18, 25));
    radioPromptBox.setColour(juce::TextEditor::textColourId, juce::Colours::white);
    radioPromptBox.setColour(juce::TextEditor::outlineColourId, juce::Colour::fromRGB(38, 43, 58));
    radioPromptBox.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colour::fromRGB(239, 68, 68));
    radioPromptBox.onReturnKey = [this]() { performRadioAiSearch(radioPromptBox.getText()); };
    addAndMakeVisible(radioPromptBox);

    radioCountBtn.setFontSize(10.5f);
    radioCountBtn.setCornerRadius(3.0f);
    radioCountBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 36),
                                   juce::Colour::fromRGB(180, 188, 204),
                                   juce::Colours::white,
                                   juce::Colour::fromRGB(45, 50, 64));
    radioCountBtn.onClick = [this]() {
        if (radioTrackCount == 3) radioTrackCount = 5;
        else if (radioTrackCount == 5) radioTrackCount = 10;
        else if (radioTrackCount == 10) radioTrackCount = 20;
        else radioTrackCount = 3;
        refreshLanguage();
    };
    addAndMakeVisible(radioCountBtn);

    radioGenerateBtn.setIcon(LucideIcons::IconType::Radio, 12.0f);
    radioGenerateBtn.setFontSize(11.0f);
    radioGenerateBtn.setCornerRadius(3.0f);
    radioGenerateBtn.setCustomColours(juce::Colour::fromRGB(239, 68, 68).withAlpha(0.24f),
                                      juce::Colour::fromRGB(252, 165, 165),
                                      juce::Colours::white,
                                      juce::Colour::fromRGB(239, 68, 68).withAlpha(0.65f));
    radioGenerateBtn.onClick = [this]() { performRadioAiSearch(radioPromptBox.getText()); };
    addAndMakeVisible(radioGenerateBtn);

    addCachedQueueBtn.setIcon(LucideIcons::IconType::Plus, 11.0f);
    addCachedQueueBtn.setFontSize(10.5f);
    addCachedQueueBtn.setCornerRadius(3.0f);
    addCachedQueueBtn.setCustomColours(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.20f),
                                       juce::Colour::fromRGB(74, 222, 128),
                                       juce::Colours::white,
                                       juce::Colour::fromRGB(16, 185, 129).withAlpha(0.55f));
    addCachedQueueBtn.onClick = [this]() { sendCachedResultsToAutomix(); };
    addAndMakeVisible(addCachedQueueBtn);

    // 5. API Status Badge
    apiStatusBadge.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    apiStatusBadge.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(apiStatusBadge);
    updateApiStatus();

    // 6. Status text
    statusLabel.setFont(juce::FontOptions(11.0f));
    statusLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(142, 149, 165));
    addAndMakeVisible(statusLabel);

    // 7. Results Table
    table.setModel(this);
    table.setColour(juce::TableListBox::backgroundColourId, juce::Colour::fromRGB(12, 13, 18));
    table.getHeader().addColumn("#", 1, 36, 28, 45, juce::TableHeaderComponent::notSortable);
    table.getHeader().addColumn("VISTA PREVIA", 2, 96, 85, 110, juce::TableHeaderComponent::notSortable);
    table.getHeader().addColumn(juce::String::fromUTF8("TÍTULO DEL VIDEO"), 3, 300, 180, 600);
    table.getHeader().addColumn("CANAL / ARTISTA", 4, 150, 100, 300);
    table.getHeader().addColumn("FECHA", 8, 105, 80, 140, juce::TableHeaderComponent::notSortable, 5);
    table.getHeader().addColumn(juce::String::fromUTF8("DURACIÓN"), 5, 75, 55, 95);
    table.getHeader().addColumn(LanguageManager::trUtf8("COLA", "QUEUE"), 6, 52, 42, 68, juce::TableHeaderComponent::notSortable);
    table.getHeader().addColumn(LanguageManager::trUtf8("DISCO", "DISK"), 7, 120, 96, 150, juce::TableHeaderComponent::notSortable);
    table.getHeader().setColour(juce::TableHeaderComponent::backgroundColourId, juce::Colour::fromRGB(16, 18, 24));
    table.getHeader().setColour(juce::TableHeaderComponent::textColourId, juce::Colour::fromRGB(142, 149, 165));
    table.setRowHeight(56);
    table.setMultipleSelectionEnabled(false);
    addAndMakeVisible(table);

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();
    startTimer(1000);
}

YouTubeLibraryView::~YouTubeLibraryView()
{
    stopTimer();
    ++radioGeneration;
    if (radioCancelFlag != nullptr)
        radioCancelFlag->store(true);
    LanguageManager::getInstance().removeListener(this);
}

void YouTubeLibraryView::timerCallback()
{
    if (!isVisible() || searchResults.empty())
        return;

    auto& downloader = YouTubeAudioDownloader::getInstance();
    bool anyDownloading = false;
    for (const auto& yt : searchResults)
    {
        if (downloader.isDownloading(yt.id))
        {
            anyDownloading = true;
            break;
        }
    }

    if (anyDownloading || hadActiveDownloadsOnTick)
    {
        hadActiveDownloadsOnTick = anyDownloading;
        table.updateContent();
        table.repaint();
    }
}

void YouTubeLibraryView::languageChanged()
{
    refreshLanguage();
}

void YouTubeLibraryView::setActiveTrackContext(const CurrentTrackContext& ctx)
{
    activeTrackCtx = ctx;
}

juce::String YouTubeLibraryView::genreForVideo(const juce::String& videoId) const
{
    auto it = radioGenresByVideoId.find(videoId);
    return (it != radioGenresByVideoId.end()) ? it->second : juce::String();
}

void YouTubeLibraryView::updateModeButtons()
{
    bool audioMode = YouTubeService::isAudioPlaybackMode();
    if (audioMode)
    {
        audioModeBtn.setCustomColours(UiPalette::accent.withAlpha(0.25f),
                                      UiPalette::accentBright,
                                      UiPalette::accentBright,
                                      UiPalette::accent.withAlpha(0.45f));
        videoModeBtn.setCustomColours(juce::Colour::fromRGB(20, 23, 30),
                                      juce::Colour::fromRGB(142, 149, 165),
                                      juce::Colour::fromRGB(142, 149, 165),
                                      juce::Colour::fromRGB(38, 43, 56));
    }
    else
    {
        audioModeBtn.setCustomColours(juce::Colour::fromRGB(20, 23, 30),
                                      juce::Colour::fromRGB(142, 149, 165),
                                      juce::Colour::fromRGB(142, 149, 165),
                                      juce::Colour::fromRGB(38, 43, 56));
        videoModeBtn.setCustomColours(juce::Colour::fromRGB(239, 68, 68).withAlpha(0.22f),
                                      juce::Colour::fromRGB(248, 113, 113),
                                      juce::Colour::fromRGB(248, 113, 113),
                                      juce::Colour::fromRGB(239, 68, 68).withAlpha(0.45f));
    }
}

void YouTubeLibraryView::refreshLanguage()
{
    searchBtn.setText(LanguageManager::trUtf8("Buscar", "Search"));
    pasteUrlBtn.setText(LanguageManager::trUtf8("Pegar URL", "Paste URL"));
    searchBox.setTextToShowWhenEmpty(LanguageManager::trUtf8("Buscar canciones, mixes o pegar enlace de YouTube...",
                                                             "Search songs, mixes or paste YouTube link..."),
                                     juce::Colour::fromRGB(110, 118, 135));

    radioPromptBox.setTextToShowWhenEmpty(
        LanguageManager::trUtf8("Radio IA: artistas, género o vibra (vacío = tema actual)...",
                                "AI Radio: artists, genre or vibe (empty = current track)..."),
        juce::Colour::fromRGB(110, 118, 135));
    radioPromptBox.setTooltip(LanguageManager::trUtf8(
        "Pedido para Radio IA (tolera errores de tipeo). Si está vacío usa la canción activa como semilla.",
        "AI Radio request (typo-tolerant). Leave empty to use the active track as seed."));

    radioCountBtn.setText(juce::String(radioTrackCount) + LanguageManager::trUtf8(" temas", " trks"));
    radioCountBtn.setTooltip(LanguageManager::trUtf8("Cantidad de temas a buscar (clic para cambiar: 3/5/10/20)",
                                                     "Tracks to fetch (click to cycle: 3/5/10/20)"));
    radioGenerateBtn.setText(LanguageManager::trUtf8("Radio IA", "AI Radio"));
    radioGenerateBtn.setTooltip(LanguageManager::trUtf8(
        "Lista temas curados con IA en YouTube (sin descargar hasta que los cargues o envíes a Automix)",
        "Lists AI-curated YouTube tracks (no download until loaded or sent to Automix)"));
    addCachedQueueBtn.setText(LanguageManager::trUtf8("+ Automix", "+ Automix"));
    addCachedQueueBtn.setTooltip(LanguageManager::trUtf8(
        "Agrega los temas ya descargados en caché temporal a la cola de Automix",
        "Adds cached temp tracks to the Automix queue"));

    audioModeBtn.setText(LanguageManager::trUtf8("Audio", "Audio"));
    videoModeBtn.setText(LanguageManager::trUtf8("Video", "Video"));

    table.getHeader().setColumnName(2, LanguageManager::trUtf8("VISTA PREVIA", "PREVIEW"));
    table.getHeader().setColumnName(3, LanguageManager::trUtf8("TÍTULO DEL VIDEO", "VIDEO TITLE"));
    table.getHeader().setColumnName(4, LanguageManager::trUtf8("CANAL / ARTISTA", "CHANNEL / ARTIST"));
    table.getHeader().setColumnName(8, LanguageManager::trUtf8("FECHA", "DATE"));
    table.getHeader().setColumnName(5, LanguageManager::trUtf8("DURACIÓN", "DURATION"));
    table.getHeader().setColumnName(6, LanguageManager::trUtf8("COLA", "QUEUE"));
    table.getHeader().setColumnName(7, LanguageManager::trUtf8("DISCO", "DISK"));

    updateApiStatus();
    updateModeButtons();
    table.repaint();
    repaint();
}

void YouTubeLibraryView::updateApiStatus()
{
    if (YouTubeService::hasApiKey())
    {
        apiStatusBadge.setText(LanguageManager::trUtf8("● YouTube API v3: Conectada (Sin Anuncios)", "● YouTube API v3: Connected (No Ads)"), juce::dontSendNotification);
        apiStatusBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(74, 222, 128));
    }
    else
    {
        apiStatusBadge.setText(LanguageManager::trUtf8("● Modo Scraping Público Activo", "● Public Scraping Active"), juce::dontSendNotification);
        apiStatusBadge.setColour(juce::Label::textColourId, UiPalette::accentBright);
    }
}

void YouTubeLibraryView::performSearch(const juce::String& query)
{
    auto q = query.trim();
    if (q.isEmpty())
        return;

    juce::String extracted = YouTubeService::extractVideoId(q);
    if (extracted.length() == 11 && !q.contains(" "))
    {
        statusLabel.setText(LanguageManager::trUtf8("Cargando video directo...", "Loading direct video..."), juce::dontSendNotification);
        auto details = YouTubeService::getVideoDetails(extracted);
        searchResults.clear();
        searchResults.push_back(details);
        table.updateContent();
        table.repaint();
        statusLabel.setText(LanguageManager::trUtf8("Video listo para cargar o arrastrar", "Video ready to load or drag"), juce::dontSendNotification);
        return;
    }

    isSearching = true;
    statusLabel.setText(LanguageManager::trUtf8("Buscando en YouTube...", "Searching YouTube..."), juce::dontSendNotification);
    repaint();

    YouTubeService::searchAsync(q, [this, q](const std::vector<YouTubeSearchResult>& results) {
        isSearching = false;
        searchResults = results;
        table.updateContent();
        table.repaint();

        if (searchResults.empty())
        {
            statusLabel.setText(LanguageManager::trUtf8("No se encontraron resultados para '", "No results found for '") + q + "'.", juce::dontSendNotification);
        }
        else
        {
            statusLabel.setText(LanguageManager::trUtf8("Mostrando ", "Showing ") + juce::String((int)searchResults.size())
                                + LanguageManager::trUtf8(" videos encontrados en YouTube", " videos found on YouTube"),
                                juce::dontSendNotification);
        }
    });
}

void YouTubeLibraryView::performRadioAiSearch(const juce::String& requestText)
{
    const juce::String req = requestText.trim();
    if (radioCancelFlag != nullptr)
        radioCancelFlag->store(true);
    radioCancelFlag = std::make_shared<std::atomic<bool>>(false);
    const uint64_t gen = ++radioGeneration;

    isSearching = true;
    statusLabel.setText(LanguageManager::trUtf8(
        "Radio IA curando lista y buscando en YouTube...",
        "AI Radio curating playlist & searching YouTube..."), juce::dontSendNotification);
    repaint();

    juce::Component::SafePointer<YouTubeLibraryView> safeThis(this);
    auto cancel = radioCancelFlag;
    const int targetCount = radioTrackCount;

    AIService::requestRadioPlaylistAsync(req, activeTrackCtx, targetCount + 2,
        [safeThis, gen, cancel, targetCount](const std::vector<RadioPlaylistCandidate>& candidates, const juce::String& err) {
            if (safeThis == nullptr || safeThis->radioGeneration != gen || cancel->load())
                return;

            if (candidates.empty())
            {
                safeThis->isSearching = false;
                safeThis->statusLabel.setText(err.isNotEmpty() ? err
                    : LanguageManager::trUtf8("Radio IA no obtuvo candidatos.", "AI Radio found no candidates."),
                    juce::dontSendNotification);
                safeThis->repaint();
                return;
            }

            safeThis->searchResults.clear();
            safeThis->table.updateContent();
            safeThis->table.repaint();
            safeThis->statusLabel.setText(
                LanguageManager::trUtf8("Buscando 0 / ", "Searching 0 / ")
                    + juce::String(targetCount) + "...",
                juce::dontSendNotification);

            std::thread([safeThis, gen, cancel, candidates, targetCount]() {
                std::unordered_set<juce::String> seenIds;
                int resolvedCount = 0;

                for (const auto& c : candidates)
                {
                    if (cancel->load())
                        return;
                    if (resolvedCount >= targetCount)
                        break;

                    auto yt = YouTubeService::searchRadioTrack(c.artist, c.title);
                    if (cancel->load())
                        return;

                    if (yt.id.isNotEmpty() && seenIds.insert(yt.id).second)
                    {
                        ++resolvedCount;
                        const int currentCount = resolvedCount;
                        const juce::String genre = c.genre;
                        juce::MessageManager::callAsync([safeThis, gen, cancel, yt = std::move(yt),
                                                         genre, currentCount, targetCount]() mutable {
                            if (safeThis == nullptr || safeThis->radioGeneration != gen || cancel->load())
                                return;

                            safeThis->radioGenresByVideoId[yt.id] = genre;
                            safeThis->searchResults.push_back(std::move(yt));
                            safeThis->table.updateContent();
                            safeThis->table.repaint();
                            safeThis->statusLabel.setText(
                                LanguageManager::trUtf8("Buscando ", "Searching ")
                                    + juce::String(currentCount) + " / " + juce::String(targetCount) + "...",
                                juce::dontSendNotification);
                        });
                    }

                    // Pacing anti-rate-limit (250-350 ms) entre consultas, cancelable al instante.
                    if (resolvedCount < targetCount)
                    {
                        for (int s = 0; s < 6 && !cancel->load(); ++s)
                            std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                }

                juce::MessageManager::callAsync([safeThis, gen, cancel]() {
                    if (safeThis == nullptr || safeThis->radioGeneration != gen || cancel->load())
                        return;

                    safeThis->isSearching = false;
                    if (safeThis->searchResults.empty())
                    {
                        safeThis->statusLabel.setText(LanguageManager::trUtf8(
                            "No se encontraron videos válidos en YouTube para el pedido.",
                            "No valid YouTube videos found for request."), juce::dontSendNotification);
                        return;
                    }

                    safeThis->statusLabel.setText(
                        LanguageManager::trUtf8("Radio IA lista (", "AI Radio ready (")
                            + juce::String(static_cast<int>(safeThis->searchResults.size()))
                            + LanguageManager::trUtf8(" temas). Doble clic para cargar o '+' para cola AutoMix.",
                                                      " tracks). Double-click to load or '+' for AutoMix queue."),
                        juce::dontSendNotification);
                });
            }).detach();
        });
}

bool YouTubeLibraryView::saveVideoToDisk(const YouTubeSearchResult& item)
{
    if (item.id.isEmpty())
        return false;

    if (YouTubeAudioDownloader::getSavedDownloadsFile(item.id).existsAsFile())
        return true;

    const auto cached = YouTubeAudioDownloader::getInstance().getCachedAudioFile(item.id);
    if (!cached.existsAsFile())
        return false;

    const auto genre = genreForVideo(item.id);
    juce::File saved;
    if (genre.isNotEmpty())
        saved = YouTubeAudioDownloader::saveCachedToGenreFolder(item.id, item.title, item.artist, genre);
    if (!saved.existsAsFile())
        saved = YouTubeAudioDownloader::saveCachedToDownloads(item.id, item.title, item.artist);

    if (saved.existsAsFile())
    {
        statusLabel.setText(
            LanguageManager::trUtf8("Guardado en disco: ", "Saved to disk: ") + saved.getFileName(),
            juce::dontSendNotification);
        table.updateContent();
        table.repaint();
        return true;
    }
    return false;
}

TrackItem YouTubeLibraryView::buildTrackItemFromYouTube(const YouTubeSearchResult& yt, const juce::File& localFile) const
{
    TrackItem t;
    t.id = juce::String(juce::Random::getSystemRandom().nextInt());
    t.file = localFile;
    t.title = yt.title.isNotEmpty() ? yt.title : localFile.getFileNameWithoutExtension();
    t.artist = yt.artist.isNotEmpty() ? yt.artist : "YouTube";
    const auto g = genreForVideo(yt.id);
    t.album = g.isNotEmpty() ? ("AI Radio · " + g) : "YouTube Cache";
    t.bpm = 0.0;
    t.key = "--";
    t.duration = yt.durationSeconds > 0 ? static_cast<double>(yt.durationSeconds) : 0.0;

    CachedTrackMetadata meta;
    if (LibraryCacheManager::getInstance().getTrack(localFile, meta))
    {
        if (meta.bpm >= 40.0) t.bpm = meta.bpm;
        if (meta.key.isNotEmpty()) t.key = meta.key;
        if (meta.duration > 0.0) t.duration = meta.duration;
    }
    return t;
}

void YouTubeLibraryView::sendCachedResultsToAutomix()
{
    if (searchResults.empty() || !onAddTracksToAutomix)
        return;

    auto& downloader = YouTubeAudioDownloader::getInstance();
    std::vector<TrackItem> toQueue;
    toQueue.reserve(searchResults.size());

    for (const auto& yt : searchResults)
    {
        const auto cached = downloader.getCachedAudioFile(yt.id);
        if (!cached.existsAsFile())
            continue;

        toQueue.push_back(buildTrackItemFromYouTube(yt, cached));
    }

    if (toQueue.empty())
    {
        statusLabel.setText(LanguageManager::trUtf8(
            "Aún no hay pistas descargadas en caché temporal para agregar.",
            "No cached tracks ready yet to add."), juce::dontSendNotification);
        return;
    }

    onAddTracksToAutomix(toQueue);
    statusLabel.setText(LanguageManager::trUtf8("Agregadas ", "Added ")
                            + juce::String(static_cast<int>(toQueue.size()))
                            + LanguageManager::trUtf8(" pistas de caché temporal a la cola Automix.",
                                                      " temp cached tracks to Automix queue."),
                        juce::dontSendNotification);
}

void YouTubeLibraryView::focusSearchBox()
{
    searchBox.grabKeyboardFocus();
    searchBox.selectAll();
}

void YouTubeLibraryView::runSearchFromBox()
{
    performSearch(searchBox.getText());
}

void YouTubeLibraryView::navigateResults(int delta)
{
    const int numRows = static_cast<int>(searchResults.size());
    if (numRows <= 0)
        return;
    int cur = table.getSelectedRow();
    if (cur < 0)
        cur = 0;
    else
        cur = juce::jlimit(0, numRows - 1, cur + delta);
    table.selectRow(cur, false, true);
    table.scrollToEnsureRowIsOnscreen(cur);
}

void YouTubeLibraryView::loadSelectedToDeck(int deckIndex)
{
    int row = table.getSelectedRow();
    if (row < 0 && !searchResults.empty())
    {
        row = 0;
        table.selectRow(0, false, true);
    }
    if (row >= 0 && row < static_cast<int>(searchResults.size()) && onLoadTrack)
        onLoadTrack(deckIndex, searchResults[static_cast<size_t>(row)]);
}

void YouTubeLibraryView::handlePasteUrl()
{
    juce::String clip = juce::SystemClipboard::getTextFromClipboard().trim();
    if (clip.isEmpty())
    {
        statusLabel.setText(LanguageManager::trUtf8("El portapapeles está vacío", "Clipboard is empty"), juce::dontSendNotification);
        return;
    }

    juce::String videoId = YouTubeService::extractVideoId(clip);
    if (videoId.isNotEmpty())
    {
        searchBox.setText(clip, juce::dontSendNotification);
        statusLabel.setText(LanguageManager::trUtf8("Obteniendo información del video...", "Getting video information..."), juce::dontSendNotification);
        auto item = YouTubeService::getVideoDetails(videoId);
        searchResults.clear();
        searchResults.push_back(item);
        table.updateContent();
        table.repaint();
        statusLabel.setText(LanguageManager::trUtf8("Video listo: ", "Video ready: ") + item.title, juce::dontSendNotification);
    }
    else
    {
        searchBox.setText(clip, juce::dontSendNotification);
        performSearch(clip);
    }
}

int YouTubeLibraryView::getNumRows()
{
    return static_cast<int>(searchResults.size());
}

void YouTubeLibraryView::paintRowBackground(juce::Graphics& g, int rowNumber, int /*width*/, int /*height*/, bool rowIsSelected)
{
    if (rowIsSelected)
        g.fillAll(juce::Colour::fromRGB(45, 50, 65));
    else if (rowNumber % 2 == 1)
        g.fillAll(juce::Colour::fromRGB(15, 17, 23));
    else
        g.fillAll(juce::Colour::fromRGB(12, 13, 18));
}

void YouTubeLibraryView::paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool /*rowIsSelected*/)
{
    if (rowNumber < 0 || rowNumber >= (int)searchResults.size())
        return;

    const auto& item = searchResults[static_cast<size_t>(rowNumber)];

    switch (columnId)
    {
        case 1:
            g.setColour(juce::Colour::fromRGB(110, 118, 135));
            g.setFont(juce::FontOptions(11.0f));
            g.drawText(juce::String(rowNumber + 1), 0, 0, width, height, juce::Justification::centred, false);
            break;

        case 2:
        {
            float thumbW = 80.0f;
            float thumbH = 45.0f;
            float thumbX = ((float)width - thumbW) * 0.5f;
            float thumbY = ((float)height - thumbH) * 0.5f;
            auto thumbRect = juce::Rectangle<float>(thumbX, thumbY, thumbW, thumbH);

            auto img = ThumbnailCache::getInstance().getThumbnail(item.id, item.thumbnailUrl, [this](const juce::String&) {
                table.repaint();
            });

            g.setColour(juce::Colour::fromRGB(22, 25, 34));
            g.fillRoundedRectangle(thumbRect, 3.0f);

            if (img.isValid())
            {
                juce::Graphics::ScopedSaveState state(g);
                juce::Path clipPath;
                clipPath.addRoundedRectangle(thumbRect, 3.0f);
                g.reduceClipRegion(clipPath);
                g.drawImage(img, thumbRect, juce::RectanglePlacement::centred | juce::RectanglePlacement::fillDestination);
            }
            else
            {
                auto iconArea = juce::Rectangle<float>(thumbRect.getCentreX() - 10.0f,
                                                       thumbRect.getCentreY() - 10.0f,
                                                       20.0f, 20.0f);
                LucideIcons::draw(g, LucideIcons::IconType::Tv, iconArea, juce::Colour::fromRGB(75, 82, 100), 1.5f);
            }

            g.setColour(juce::Colour::fromRGB(42, 47, 62));
            g.drawRoundedRectangle(thumbRect, 3.0f, 1.0f);

            if (item.durationText.isNotEmpty())
            {
                juce::Font badgeFont(juce::FontOptions(9.5f, juce::Font::bold));
                juce::GlyphArrangement ga;
                ga.addLineOfText(badgeFont, item.durationText, 0.0f, 0.0f);
                float badgeW = ga.getBoundingBox(0, -1, true).getWidth() + 8.0f;
                float badgeH = 14.0f;
                auto badgeRect = juce::Rectangle<float>(thumbRect.getRight() - badgeW - 3.0f,
                                                        thumbRect.getBottom() - badgeH - 3.0f,
                                                        badgeW, badgeH);
                g.setColour(juce::Colours::black.withAlpha(0.82f));
                g.fillRoundedRectangle(badgeRect, 3.0f);
                g.setColour(juce::Colours::white);
                g.setFont(badgeFont);
                g.drawText(item.durationText, badgeRect, juce::Justification::centred, false);
            }
            break;
        }

        case 3:
            g.setColour(juce::Colours::white);
            g.setFont(juce::FontOptions(12.5f, juce::Font::bold));
            g.drawText(item.title, 10, 0, width - 20, height, juce::Justification::centredLeft, true);
            break;

        case 4:
        {
            const auto gName = genreForVideo(item.id);
            const auto label = gName.isNotEmpty() ? (item.artist + "  [" + gName + "]") : item.artist;
            g.setColour(juce::Colour::fromRGB(150, 158, 175));
            g.setFont(juce::FontOptions(11.5f, juce::Font::plain));
            g.drawText(label, 6, 0, width - 12, height, juce::Justification::centredLeft, true);
            break;
        }

        case 5:
            g.setColour(UiPalette::accentBright);
            g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
            g.drawText(item.durationText, 4, 0, width - 8, height, juce::Justification::centred, false);
            break;

        case 8:
            if (item.publishedText.isEmpty())
            {
                g.setColour(juce::Colour::fromRGB(80, 86, 100));
                g.setFont(juce::FontOptions(11.5f, juce::Font::plain));
                g.drawText(juce::String::fromUTF8("—"), 4, 0, width - 8, height,
                           juce::Justification::centred, false);
            }
            else
            {
                g.setColour(juce::Colour::fromRGB(150, 158, 175));
                g.setFont(juce::FontOptions(11.5f, juce::Font::plain));
                g.drawText(item.publishedText, 4, 0, width - 8, height,
                           juce::Justification::centred, true);
            }
            break;

        default:
            break;
    }
}

juce::Component* YouTubeLibraryView::refreshComponentForCell(int rowNumber, int columnId, bool /*isRowSelected*/, juce::Component* existingComponentToUpdate)
{
    if (columnId == 6)
    {
        if (rowNumber < 0 || rowNumber >= (int)searchResults.size())
        {
            delete existingComponentToUpdate;
            return nullptr;
        }

        auto* comp = dynamic_cast<AiMixCellButton*>(existingComponentToUpdate);
        if (comp == nullptr)
        {
            delete existingComponentToUpdate;
            comp = new AiMixCellButton();
        }

        const auto& item = searchResults[static_cast<size_t>(rowNumber)];
        const juce::String videoId = item.id;

        const auto now = juce::Time::getMillisecondCounter();
        auto itAdded = recentlyAddedUntilMs.find(videoId);
        const bool showRecent = (itAdded != recentlyAddedUntilMs.end()
                                 && static_cast<juce::int32>(itAdded->second - now) > 0);
        if (itAdded != recentlyAddedUntilMs.end() && !showRecent)
            recentlyAddedUntilMs.erase(itAdded);

        const juce::File cachedOrSaved = YouTubeAudioDownloader::getInstance().getCachedAudioFile(videoId).existsAsFile()
            ? YouTubeAudioDownloader::getInstance().getCachedAudioFile(videoId)
            : YouTubeAudioDownloader::getSavedDownloadsFile(videoId);
        const bool inQueue = showRecent || (isInAutomixQueue && isInAutomixQueue(videoId, cachedOrSaved));

        const bool isPending = (pendingAutomixDownloads.find(videoId) != pendingAutomixDownloads.end());
        const auto state = isPending
            ? AiMixCellButton::VisualState::Downloading
            : (inQueue ? AiMixCellButton::VisualState::Added : AiMixCellButton::VisualState::Idle);

        comp->configure(videoId, state, [this, rowNumber, comp]() {
            if (rowNumber < 0 || rowNumber >= (int)searchResults.size())
                return;

            const auto yt = searchResults[static_cast<size_t>(rowNumber)];
            if (yt.id.isEmpty())
                return;

            if (pendingAutomixDownloads.find(yt.id) != pendingAutomixDownloads.end())
                return;

            auto& downloader = YouTubeAudioDownloader::getInstance();
            juce::File localFile = downloader.getCachedAudioFile(yt.id);
            if (!localFile.existsAsFile())
                localFile = YouTubeAudioDownloader::getSavedDownloadsFile(yt.id);

            if (localFile.existsAsFile())
            {
                if (onAddTracksToAutomix)
                    onAddTracksToAutomix({ buildTrackItemFromYouTube(yt, localFile) });

                recentlyAddedUntilMs[yt.id] = juce::Time::getMillisecondCounter() + 800u;
                if (comp != nullptr)
                    comp->setTemporaryAddedFeedback();
                statusLabel.setText(
                    LanguageManager::trUtf8("Añadida a la cola Automix: ", "Added to Automix queue: ") + yt.title,
                    juce::dontSendNotification);
                return;
            }

            pendingAutomixDownloads.insert(yt.id);
            table.updateContent();
            table.repaint();
            statusLabel.setText(
                LanguageManager::trUtf8("Descargando a caché temporal para Automix: ",
                                        "Downloading to temp cache for Automix: ") + yt.title,
                juce::dontSendNotification);

            juce::Component::SafePointer<YouTubeLibraryView> safeThis(this);
            downloader.downloadAudioAsync(
                yt.id,
                yt.title,
                yt.artist,
                [](float, const juce::String&) {},
                [safeThis, yt](const juce::File& file, bool success, const juce::String& error) {
                    if (safeThis == nullptr)
                        return;

                    safeThis->pendingAutomixDownloads.erase(yt.id);

                    if (success && file.existsAsFile())
                    {
                        if (safeThis->onAddTracksToAutomix)
                            safeThis->onAddTracksToAutomix({ safeThis->buildTrackItemFromYouTube(yt, file) });

                        const juce::String completedId = yt.id;
                        safeThis->recentlyAddedUntilMs[completedId] = juce::Time::getMillisecondCounter() + 800u;
                        juce::Timer::callAfterDelay(850, [safeThis, completedId]() {
                            if (safeThis == nullptr)
                                return;
                            safeThis->recentlyAddedUntilMs.erase(completedId);
                            safeThis->table.updateContent();
                            safeThis->table.repaint();
                        });
                        safeThis->statusLabel.setText(
                            LanguageManager::trUtf8("Añadida a la cola Automix: ", "Added to Automix queue: ") + yt.title,
                            juce::dontSendNotification);
                    }
                    else
                    {
                        safeThis->statusLabel.setText(
                            error.isNotEmpty()
                                ? error
                                : LanguageManager::trUtf8("No se pudo descargar el audio para Automix.",
                                                          "Could not download audio for Automix."),
                            juce::dontSendNotification);
                    }

                    safeThis->table.updateContent();
                    safeThis->table.repaint();
                },
                true);
        });
        return comp;
    }
    else if (columnId == 7)
    {
        if (rowNumber < 0 || rowNumber >= (int)searchResults.size())
        {
            delete existingComponentToUpdate;
            return nullptr;
        }

        auto* comp = dynamic_cast<YtDownloadButtonComponent*>(existingComponentToUpdate);
        if (comp == nullptr)
        {
            delete existingComponentToUpdate;
            comp = new YtDownloadButtonComponent();
        }

        const auto item = searchResults[static_cast<size_t>(rowNumber)];
        comp->setTrack(item, genreForVideo(item.id), [this, item]() {
            return saveVideoToDisk(item);
        });
        return comp;
    }
    delete existingComponentToUpdate;
    return nullptr;
}

void YouTubeLibraryView::cellDoubleClicked(int rowNumber, int /*columnId*/, const juce::MouseEvent&)
{
    if (rowNumber >= 0 && rowNumber < (int)searchResults.size() && onLoadTrack)
    {
        const int targetDeck = resolveIdleDeck ? resolveIdleDeck() : 0;
        onLoadTrack(targetDeck, searchResults[static_cast<size_t>(rowNumber)]);
    }
}

void YouTubeLibraryView::cellClicked(int rowNumber, int /*columnId*/, const juce::MouseEvent& e)
{
    if (!e.mods.isPopupMenu())
        return;
    if (rowNumber < 0 || rowNumber >= (int)searchResults.size())
        return;

    table.selectRow(rowNumber);
    const YouTubeSearchResult item = searchResults[static_cast<size_t>(rowNumber)];

    juce::PopupMenu m;
    m.addItem(1, LanguageManager::trUtf8("Cargar en Bandeja 1", "Load on Deck 1"));
    m.addItem(2, LanguageManager::trUtf8("Cargar en Bandeja 2", "Load on Deck 2"));

    const bool isSaved = YouTubeAudioDownloader::getSavedDownloadsFile(item.id).existsAsFile();
    const bool isCached = YouTubeAudioDownloader::getInstance().getCachedAudioFile(item.id).existsAsFile();
    if (isSaved || isCached)
    {
        m.addSeparator();
        m.addItem(3,
                  isSaved ? LanguageManager::trUtf8("Guardado en disco", "Saved to disk")
                          : LanguageManager::trUtf8("Guardar en disco", "Save to disk"),
                  !isSaved, false);
    }

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(),
        [safe = juce::Component::SafePointer<YouTubeLibraryView>(this), item](int result) {
            if (safe == nullptr)
                return;
            if ((result == 1 || result == 2) && safe->onLoadTrack)
                safe->onLoadTrack(result - 1, item);
            else if (result == 3)
                safe->saveVideoToDisk(item);
        });
}

juce::var YouTubeLibraryView::getDragSourceDescription(const juce::SparseSet<int>& currentlySelectedRows)
{
    if (currentlySelectedRows.isEmpty())
        return {};

    int firstRow = currentlySelectedRows[0];
    if (firstRow >= 0 && firstRow < (int)searchResults.size())
    {
        const auto& it = searchResults[static_cast<size_t>(firstRow)];
        return juce::var("yt:" + it.id + "\t" + it.title + "\t" + it.artist + "\t"
                         + it.thumbnailUrl + "\t" + juce::String(it.durationSeconds) + "\t" + it.durationText);
    }
    return {};
}

void YouTubeLibraryView::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour(juce::Colour::fromRGB(12, 13, 18));
    g.fillRoundedRectangle(bounds, 3.0f);

    auto iconRect = juce::Rectangle<float>(10.0f, 13.0f, 20.0f, 18.0f);
    LucideIcons::draw(g, LucideIcons::IconType::YouTube, iconRect, juce::Colour::fromRGB(239, 68, 68));
}

void YouTubeLibraryView::resized()
{
    auto area = getLocalBounds().reduced(10, 8);

    // Row 1: Header + Mode Switch + API status badge (28px)
    auto topRow = area.removeFromTop(28);
    topRow.removeFromLeft(26);
    headerTitle.setBounds(topRow.removeFromLeft(180));
    topRow.removeFromLeft(8);
    audioModeBtn.setBounds(topRow.removeFromLeft(74).reduced(0, 2));
    topRow.removeFromLeft(4);
    videoModeBtn.setBounds(topRow.removeFromLeft(74).reduced(0, 2));
    topRow.removeFromLeft(10);
    apiStatusBadge.setBounds(topRow);

    area.removeFromTop(6);

    // Row 2: Search input + Search button + Paste URL button (30px)
    auto searchRow = area.removeFromTop(30);
    searchBox.setBounds(searchRow.removeFromLeft(juce::jmax(120, searchRow.getWidth() - 190)).reduced(0, 1));
    searchRow.removeFromLeft(6);
    searchBtn.setBounds(searchRow.removeFromLeft(84).reduced(0, 1));
    searchRow.removeFromLeft(6);
    pasteUrlBtn.setBounds(searchRow.reduced(0, 1));

    area.removeFromTop(5);

    // Row 3: Radio IA prompt + Count + Radio IA button + "+ Automix" button (28px)
    auto radioRow = area.removeFromTop(28);
    addCachedQueueBtn.setBounds(radioRow.removeFromRight(88).reduced(0, 1));
    radioRow.removeFromRight(5);
    radioGenerateBtn.setBounds(radioRow.removeFromRight(88).reduced(0, 1));
    radioRow.removeFromRight(5);
    radioCountBtn.setBounds(radioRow.removeFromRight(72).reduced(0, 1));
    radioRow.removeFromRight(6);
    radioPromptBox.setBounds(radioRow.reduced(0, 1));

    area.removeFromTop(5);

    // Row 4: Status text (18px)
    statusLabel.setBounds(area.removeFromTop(18));
    area.removeFromTop(4);

    // Table fills remaining space
    table.setBounds(area);
}
