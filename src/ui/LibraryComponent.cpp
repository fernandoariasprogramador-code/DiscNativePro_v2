#include "LibraryComponent.h"
#include "AiMixCellButton.h"
#include "DjLookAndFeel.h"
#include "BpmFormat.h"
#include "TimeFormat.h"
#include "DeckComponent.h"
#include "YouTubeLibraryView.h"
#include "UsbLibraryView.h"
#include "SoundCloudLibraryView.h"
#include "../services/YouTubeService.h"
#include "../services/YouTubeAudioDownloader.h"
#include "../services/AsyncFolderScanner.h"
#include "../services/LibraryCacheManager.h"
#include "../services/PortableCacheManager.h"
#include "../services/FolderCacheStore.h"
#include "../services/StemSeparationService.h"
#include "../services/PlaylistStore.h"
#include "../services/PerfMonitor.h"
#include "../audio/AudioEngine.h"
#include "../audio/SampleTrackGenerator.h"
#include "../audio/BeatDetector.h"
#include "../audio/KeyDetector.h"
#include "../audio/SectionAnalyzer.h"
#include "../audio/TrackStructureAnalyzer.h"
#include "CoverArtGenerator.h"
#include <cstdio>
#include <cmath>
#include <unordered_set>
#include <thread>
#include "UiPalette.h"

namespace
{
    constexpr const char* folderTreeWidthProperty = "library.folderTreeWidth";

    // P83: ancho del árbol de carpetas persistido en settings.json (merge sobre
    // el fichero existente, mismo patrón que los helpers de AudioEngine).
    int readFolderTreeWidthSetting()
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return 216;

        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(folderTreeWidthProperty))
            return 216;

        return juce::jlimit(160, 420, (int) (double) json[folderTreeWidthProperty]);
    }

    void writeFolderTreeWidthSetting(int width)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());

        if (auto* obj = json.getDynamicObject())
            obj->setProperty(folderTreeWidthProperty, (double) width);

        file.replaceWithText(juce::JSON::toString(json));
    }

    // Lista de carpetas importadas por el usuario (Mis Archivos). Antes no se
    // guardaba y habia que reimportarlas en cada arranque.
    constexpr const char* libraryFoldersProperty = "library.folders";

    juce::StringArray readLibraryFoldersSetting()
    {
        juce::StringArray out;
        const auto file = AudioEngine::getSettingsFile();
        if (! file.existsAsFile())
            return out;
        const auto json = juce::JSON::parse (file);
        if (! json.isObject())
            return out;
        const auto v = json.getProperty (libraryFoldersProperty, {});
        if (const auto* arr = v.getArray())
            for (const auto& item : *arr)
            {
                const auto path = item.toString();
                if (path.isNotEmpty() && ! out.contains (path))
                    out.add (path);
            }
        return out;
    }

    void saveLibraryFoldersSetting (const juce::StringArray& folders)
    {
        const auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse (file);
        if (! json.isObject())
            json = juce::var (new juce::DynamicObject());

        juce::Array<juce::var> arr;
        for (const auto& f : folders)
            arr.add (f);

        if (auto* obj = json.getDynamicObject())
            obj->setProperty (libraryFoldersProperty, arr);

        file.replaceWithText (juce::JSON::toString (json));
    }
    // P92: ancho y visibilidad del panel Automix persistidos en settings.json.
    constexpr const char* automixPanelWidthProperty = "library.automixPanelWidth";
    constexpr const char* automixPanelHiddenProperty = "library.automixPanelHidden";

    int readAutomixPanelWidthSetting()
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return 250;

        auto json = juce::JSON::parse(file);
        if (!json.isObject() || !json.hasProperty(automixPanelWidthProperty))
            return 250;

        return juce::jlimit(180, 420, (int) (double) json[automixPanelWidthProperty]);
    }

    bool readAutomixPanelHiddenSetting()
    {
        auto file = AudioEngine::getSettingsFile();
        if (!file.existsAsFile())
            return false;

        auto json = juce::JSON::parse(file);
        return json.isObject() && json.hasProperty(automixPanelHiddenProperty)
               && (int) json[automixPanelHiddenProperty] != 0;
    }

    void writeAutomixPanelSetting(int width, bool hidden)
    {
        auto file = AudioEngine::getSettingsFile();
        juce::var json;
        if (file.existsAsFile())
            json = juce::JSON::parse(file);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());

        if (auto* obj = json.getDynamicObject())
        {
            obj->setProperty(automixPanelWidthProperty, (double) width);
            obj->setProperty(automixPanelHiddenProperty, hidden ? 1.0 : 0.0);
        }

        file.replaceWithText(juce::JSON::toString(json));
    }

    juce::String formatDuration(double seconds)
    {
        return TimeFormat::formatLibraryDuration(seconds);
    }
}

// Columna 9: valoración con 5 estrellas (0 = sin valorar, 1–5 = estrellas).
// No guarda el índice de fila: resuelve por ruta para sobrevivir a reordenamientos (D8).
class LibraryComponent::StarRatingComponent : public juce::Component
{
public:
    StarRatingComponent(juce::String newTrackPath, int currentRating,
                        std::function<void(const juce::String& path, int newRating)> onRateCallback)
        : trackPath(std::move(newTrackPath)), onRate(std::move(onRateCallback))
    {
        setRating(currentRating);
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    }

    void setRating(int newRating)
    {
        const int clamped = juce::jlimit(0, 5, newRating);
        if (rating == clamped)
            return;
        rating = clamped;
        repaint();
    }

    // Reasigna la celda reciclada a otra fila sin reemplazar el componente:
    // JUCE no borra el componente viejo si refreshComponentForCell devuelve otro,
    // y las estrellas quedaban dibujadas encima tras ordenar/filtrar (CA6/CA1).
    void setTrack(juce::String newTrackPath, int newRating)
    {
        const int clamped = juce::jlimit(0, 5, newRating);
        if (trackPath == newTrackPath && rating == clamped)
            return;
        trackPath = std::move(newTrackPath);
        rating = clamped;
        preview = 0;
        repaint();
    }

    int getRating() const { return rating; }
    const juce::String& getTrackPath() const { return trackPath; }

    // Clic derecho: no toca el rating, abre el menú contextual de la fila.
    std::function<void(const juce::String& path)> onPopupMenu;

private:
    static constexpr float margin = 4.0f;
    static constexpr float starSize = 14.0f;
    static constexpr float step = 16.0f; // 14 px de estrella + 2 px de separación

    int starIndexAt(float x) const
    {
        const float local = x - margin;
        if (local < 0.0f)
            return 0;
        return juce::jlimit(1, 5, static_cast<int>(local / step) + 1);
    }

    static juce::Path makeStarPath(float cx, float cy, float outer, float inner)
    {
        juce::Path p;
        for (int i = 0; i < 10; ++i)
        {
            const float r = (i % 2 == 0) ? outer : inner;
            const float angle = -juce::MathConstants<float>::halfPi
                                + static_cast<float>(i) * juce::MathConstants<float>::pi / 5.0f;
            const float px = cx + r * std::cos(angle);
            const float py = cy + r * std::sin(angle);
            if (i == 0)
                p.startNewSubPath(px, py);
            else
                p.lineTo(px, py);
        }
        p.closeSubPath();
        return p;
    }

    void paint(juce::Graphics& g) override
    {
        const auto gold = juce::Colour::fromRGB(0xF5, 0xC5, 0x18);
        const auto outline = juce::Colour::fromRGB(0x3A, 0x40, 0x50);
        const float cy = static_cast<float>(getHeight()) * 0.5f;

        for (int i = 1; i <= 5; ++i)
        {
            const float cx = margin + static_cast<float>(i - 1) * step + starSize * 0.5f;
            const auto star = makeStarPath(cx, cy, starSize * 0.5f, starSize * 0.32f);

            if (i <= rating)
            {
                g.setColour(gold);
                g.fillPath(star);
            }
            else if (i <= preview)
            {
                g.setColour(gold.withAlpha(0.55f));
                g.fillPath(star);
            }
            else
            {
                g.setColour(outline);
                g.strokePath(star, juce::PathStrokeType(1.1f, juce::PathStrokeType::curved,
                                                        juce::PathStrokeType::rounded));
            }
        }
    }

    void mouseMove(const juce::MouseEvent& e) override
    {
        const int hovered = starIndexAt(e.position.x);
        if (hovered != preview)
        {
            preview = hovered;
            repaint();
        }
    }

    void mouseExit(const juce::MouseEvent&) override
    {
        if (preview != 0)
        {
            preview = 0;
            repaint();
        }
    }

    void mouseUp(const juce::MouseEvent& e) override
    {
        if (e.mods.isPopupMenu())
        {
            if (onPopupMenu)
                onPopupMenu(trackPath);
            return;
        }

        if (e.mods.isLeftButtonDown())
        {
            const int n = starIndexAt(e.position.x);
            if (n > 0 && onRate)
                onRate(trackPath, rating == n ? 0 : n); // toggle D5
        }
    }

    juce::String trackPath;
    int rating { 0 };
    int preview { 0 };
    std::function<void(const juce::String&, int)> onRate;
};

class LibraryComponent::AutomixQueueView : public juce::Component,
                                           public juce::DragAndDropTarget
{
public:
    class DeleteButton : public juce::Component
    {
    public:
        std::function<void()> onClick;

        DeleteButton()
        {
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
        }

        void mouseEnter(const juce::MouseEvent&) override { isHover = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override  { isHover = false; repaint(); }
        void mouseUp(const juce::MouseEvent&) override    { if (onClick) onClick(); }

        void paint(juce::Graphics& g) override
        {
            auto b = getLocalBounds().toFloat().reduced(2.0f);
            if (isHover)
            {
                g.setColour(juce::Colour::fromRGB(244, 63, 94).withAlpha(0.25f));
                g.fillEllipse(b);
            }
            g.setColour(isHover ? juce::Colour::fromRGB(244, 63, 94) : juce::Colour::fromRGB(110, 118, 135));
            auto centre = b.getCentre();
            float r = 3.2f;
            g.drawLine(centre.x - r, centre.y - r, centre.x + r, centre.y + r, 1.4f);
            g.drawLine(centre.x - r, centre.y + r, centre.x + r, centre.y - r, 1.4f);
        }

    private:
        bool isHover { false };
    };

    class SaveDiskButton : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        std::function<void()> onClick;
        bool isSaved { false };

        SaveDiskButton()
        {
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
            refreshTooltip();
        }

        void refreshTooltip()
        {
            setTooltip(isSaved
                ? LanguageManager::trUtf8("Guardado permanentemente en disco", "Permanently saved to disk")
                : LanguageManager::trUtf8("Guardar en disco", "Save to disk"));
        }

        void mouseEnter(const juce::MouseEvent&) override { isHover = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override  { isHover = false; repaint(); }
        void mouseUp(const juce::MouseEvent& e) override
        {
            if (e.mods.isLeftButtonDown() && !isSaved && onClick)
                onClick();
        }

        void paint(juce::Graphics& g) override
        {
            auto b = getLocalBounds().toFloat().reduced(2.0f);
            if (isSaved)
            {
                g.setColour(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.18f));
                g.fillEllipse(b);
                LucideIcons::draw(g, LucideIcons::IconType::Check, b.reduced(3.0f),
                                  juce::Colour::fromRGB(52, 211, 153), 1.6f);
            }
            else
            {
                if (isHover)
                {
                    g.setColour(UiPalette::accent.withAlpha(0.22f));
                    g.fillEllipse(b);
                }
                LucideIcons::draw(g, LucideIcons::IconType::Download, b.reduced(3.0f),
                                  isHover ? UiPalette::accentBright : juce::Colour::fromRGB(142, 149, 165), 1.5f);
            }
        }

    private:
        bool isHover { false };
    };

    class RowItem : public juce::Component
    {
    public:
        static juce::String extractTempYouTubeId(const TrackItem& item)
        {
            if (!item.file.existsAsFile())
                return {};
            const auto cacheDir = YouTubeAudioDownloader::getInstance().getCacheFolder();
            if (item.file.getParentDirectory() == cacheDir)
                return item.file.getFileNameWithoutExtension();
            return {};
        }

        RowItem(LibraryComponent& parentLibrary, int index, int visualOrder,
                const TrackItem& item, bool isPlaying, bool isNext)
            : owner(parentLibrary), rowIndex(index), displayOrder(visualOrder), track(item),
              playing(isPlaying), next(isNext), ytVideoId(extractTempYouTubeId(item))
        {
            deleteBtn.onClick = [this]() {
                owner.deleteTrackFromAutomixQueue(rowIndex);
            };
            addAndMakeVisible(deleteBtn);

            if (ytVideoId.isNotEmpty())
            {
                saveBtn.isSaved = YouTubeAudioDownloader::getSavedDownloadsFile(ytVideoId).existsAsFile();
                saveBtn.refreshTooltip();
                saveBtn.onClick = [this]() { saveTrackToDisk(); };
                addAndMakeVisible(saveBtn);
            }
            else
            {
                addChildComponent(saveBtn);
            }
        }

        void saveTrackToDisk()
        {
            if (ytVideoId.isEmpty() || saveBtn.isSaved)
                return;

            juce::File saved;
            if (track.album.startsWith("AI Radio \xC2\xB7 ") || track.album.startsWith(juce::String::fromUTF8("AI Radio · ")))
            {
                const auto genre = track.album.fromFirstOccurrenceOf(juce::String::fromUTF8("AI Radio · "), false, false).trim();
                if (genre.isNotEmpty())
                    saved = YouTubeAudioDownloader::saveCachedToGenreFolder(ytVideoId, track.title, track.artist, genre);
            }
            if (!saved.existsAsFile())
                saved = YouTubeAudioDownloader::saveCachedToDownloads(ytVideoId, track.title, track.artist);

            if (saved.existsAsFile())
            {
                saveBtn.isSaved = true;
                saveBtn.refreshTooltip();
                saveBtn.repaint();
                owner.setQueueMessage(LanguageManager::trUtf8("Guardado en disco: ", "Saved to disk: ") + saved.getFileName());
            }
        }

        void mouseEnter(const juce::MouseEvent&) override { isHover = true; repaint(); }
        void mouseExit(const juce::MouseEvent&) override  { isHover = false; repaint(); }

        void mouseDown(const juce::MouseEvent& e) override
        {
            mouseDownPos = e.position;
            hasStartedDrag = false;
        }

        void mouseDrag(const juce::MouseEvent& e) override
        {
            if (!hasStartedDrag && e.getDistanceFromDragStart() > 4)
            {
                hasStartedDrag = true;
                if (auto* ddc = juce::DragAndDropContainer::findParentDragContainerFor(this))
                {
                    ddc->startDragging("automix_reorder:" + juce::String(rowIndex), this);
                }
            }
        }

        void mouseUp(const juce::MouseEvent& e) override
        {
            hasStartedDrag = false;
            if (e.mods.isPopupMenu() && ytVideoId.isNotEmpty())
            {
                const bool alreadySaved = YouTubeAudioDownloader::getSavedDownloadsFile(ytVideoId).existsAsFile();
                saveBtn.isSaved = alreadySaved;
                saveBtn.refreshTooltip();

                juce::PopupMenu m;
                m.addItem(1,
                          alreadySaved ? LanguageManager::trUtf8("Guardado en disco", "Saved to disk")
                                       : LanguageManager::trUtf8("Guardar en disco", "Save to disk"),
                          !alreadySaved, false);
                m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(),
                    [safe = juce::Component::SafePointer<RowItem>(this)](int result) {
                        if (safe != nullptr && result == 1)
                            safe->saveTrackToDisk();
                    });
            }
        }

        void paint(juce::Graphics& g) override
        {
            auto itemRect = getLocalBounds().reduced(2, 1);

            // Alternating row background
            juce::Colour bg = (rowIndex % 2 == 0) ? juce::Colour::fromRGB(18, 20, 28) : juce::Colour::fromRGB(14, 16, 22);
            if (isHover)
                bg = bg.brighter(0.08f);
            g.setColour(bg);
            g.fillRoundedRectangle(itemRect.toFloat(), 3.0f);

            // Highlight playing (ON AIR = green) or next track (NEXT = violet)
            if (playing)
            {
                g.setColour(UiPalette::liveGreenBg.withAlpha(0.85f));
                g.fillRoundedRectangle(itemRect.toFloat(), 4.0f);
                g.setColour(UiPalette::liveGreen);
                g.drawRoundedRectangle(itemRect.toFloat().reduced(0.5f), 4.0f, 1.5f);
            }
            else if (next)
            {
                g.setColour(UiPalette::hwActiveBg);
                g.fillRoundedRectangle(itemRect.toFloat(), 4.0f);
                g.setColour(UiPalette::hwActiveBorder);
                g.drawRoundedRectangle(itemRect.toFloat().reduced(0.5f), 4.0f, 1.3f);
            }

            // Posición visual coherente: icono Play en ON AIR y numeración secuencial 1, 2, 3... en pendientes
            auto numArea = itemRect;
            auto numBox = numArea.removeFromLeft(20).reduced(2, 0);
            if (playing)
            {
                LucideIcons::draw(g, LucideIcons::IconType::Play,
                                  numBox.toFloat().withSizeKeepingCentre(9.5f, 9.5f),
                                  UiPalette::liveGreenBright, 1.8f);
            }
            else
            {
                g.setColour(next ? UiPalette::hwActiveLed : UiPalette::textMuted);
                g.setFont(juce::FontOptions(10.0f, juce::Font::bold));
                g.drawText(juce::String(displayOrder), numBox, juce::Justification::centred, false);
            }

            // Delete button (+ optional Save-to-disk button for cached YouTube) on the right
            numArea.removeFromRight(20);
            if (saveBtn.isVisible())
                numArea.removeFromRight(20);

            // BPM badge or status tag
            auto badgeArea = numArea.removeFromRight(42).reduced(1, 5);
            if (playing)
            {
                g.setColour(UiPalette::liveGreen.withAlpha(0.24f));
                g.fillRoundedRectangle(badgeArea.toFloat(), 3.0f);
                g.setColour(UiPalette::liveGreen);
                g.drawRoundedRectangle(badgeArea.toFloat(), 3.0f, 1.0f);
                g.setColour(UiPalette::liveGreenBright);
                g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
                g.drawText("ON AIR", badgeArea, juce::Justification::centred, false);
            }
            else if (next)
            {
                g.setColour(UiPalette::hwKeyBg);
                g.fillRoundedRectangle(badgeArea.toFloat(), 3.0f);
                g.setColour(UiPalette::hwActiveBorder);
                g.drawRoundedRectangle(badgeArea.toFloat(), 3.0f, 1.0f);
                g.setColour(UiPalette::hwActiveLed);
                g.setFont(juce::FontOptions(8.5f, juce::Font::bold));
                g.drawText("NEXT", badgeArea, juce::Justification::centred, false);
            }
            else
            {
                g.setColour(UiPalette::bgElevated);
                g.fillRoundedRectangle(badgeArea.toFloat(), 3.0f);
                g.setColour(UiPalette::textSecondary);
                g.setFont(juce::FontOptions(9.5f, juce::Font::bold));
                g.drawText(formatBpm(track.bpm), badgeArea, juce::Justification::centred, false);
            }

            // Title + Artist (hide "Artista Local" / "Local Artist")
            const auto displayArtist = TimeFormat::sanitizeDisplayArtist(track.artist, track.title);
            auto textArea = numArea.reduced(4, 1);
            g.setColour(UiPalette::textPrimary);
            g.setFont(juce::FontOptions(11.0f, juce::Font::bold));
            if (displayArtist.isEmpty())
            {
                g.drawText(track.title, textArea, juce::Justification::centredLeft, true);
            }
            else
            {
                g.drawText(track.title, textArea.removeFromTop(15), juce::Justification::centredLeft, true);
                g.setColour(UiPalette::textSecondary);
                g.setFont(juce::FontOptions(9.5f));
                g.drawText(displayArtist, textArea, juce::Justification::centredLeft, true);
            }
        }

        void resized() override
        {
            auto r = getLocalBounds();
            deleteBtn.setBounds(r.removeFromRight(20).reduced(2, 8));
            if (saveBtn.isVisible())
                saveBtn.setBounds(r.removeFromRight(20).reduced(2, 8));
        }

    private:
        LibraryComponent& owner;
        int rowIndex;
        int displayOrder { 1 };
        TrackItem track;
        bool playing { false };
        bool next { false };
        bool isHover { false };
        bool hasStartedDrag { false };
        juce::Point<float> mouseDownPos;
        juce::String ytVideoId;
        DeleteButton deleteBtn;
        SaveDiskButton saveBtn;
    };

    class ListContentComponent : public juce::Component
    {
    public:
        ListContentComponent(AutomixQueueView& parent) : view(parent) {}

        void updateRows(LibraryComponent& libOwner)
        {
            rows.clear();
            const int total = static_cast<int>(libOwner.automixQueue.size());
            if (total <= 0)
            {
                resized();
                repaint();
                return;
            }

            const int playIdx = libOwner.automixRunning ? libOwner.automixPlayingIndex : -1;
            const int nextIdx = libOwner.automixRunning
                ? ((libOwner.automixNextIndex >= 0)
                       ? libOwner.automixNextIndex
                       : ((playIdx == -1) ? 0 : ((playIdx + 1 < total) ? playIdx + 1 : -1)))
                : -1;

            // Pin ON AIR first and NEXT second at the very top of the visible list
            std::vector<int> orderedIndices;
            orderedIndices.reserve(static_cast<size_t>(total));
            if (playIdx >= 0 && playIdx < total)
                orderedIndices.push_back(playIdx);
            if (nextIdx >= 0 && nextIdx < total && nextIdx != playIdx)
                orderedIndices.push_back(nextIdx);
            for (int i = 0; i < total; ++i)
            {
                if (i != playIdx && i != nextIdx)
                    orderedIndices.push_back(i);
            }

            int nextPendingNumber = 1;
            for (int idx : orderedIndices)
            {
                const auto& item = libOwner.automixQueue[static_cast<size_t>(idx)];
                const bool isPlaying = (libOwner.automixRunning && idx == playIdx);
                const bool isNext = (libOwner.automixRunning && !isPlaying && idx == nextIdx);
                const int visualOrder = isPlaying ? -1 : nextPendingNumber++;
                auto r = std::make_unique<RowItem>(libOwner, idx, visualOrder, item, isPlaying, isNext);
                addAndMakeVisible(*r);
                rows.push_back(std::move(r));
            }
            resized();
            repaint();
        }

        int calculateTotalHeight() const
        {
            return (int)rows.size() * 34 + 4;
        }

        void setInsertLine(int index)
        {
            if (insertLineIndex != index)
            {
                insertLineIndex = index;
                repaint();
            }
        }

        void paintOverChildren(juce::Graphics& g) override
        {
            if (insertLineIndex >= 0 && insertLineIndex <= (int)rows.size())
            {
                float y = 2.0f + (float)(insertLineIndex * 34);
                g.setColour(UiPalette::aiVioletBright);
                g.drawLine(4.0f, y, (float)getWidth() - 4.0f, y, 2.0f);
                g.fillEllipse(2.0f, y - 3.0f, 6.0f, 6.0f);
            }
        }

        void resized() override
        {
            int y = 2;
            int w = getWidth();
            for (auto& row : rows)
            {
                row->setBounds(0, y, w, 34);
                y += 34;
            }
        }

    private:
        [[maybe_unused]] AutomixQueueView& view;
        std::vector<std::unique_ptr<RowItem>> rows;
        int insertLineIndex { -1 };
    };

    AutomixQueueView(LibraryComponent& parent)
        : owner(parent), contentComp(*this)
    {
        viewport.setViewedComponent(&contentComp, false);
        viewport.setScrollBarsShown(true, false);
        viewport.setScrollBarThickness(6);
        addAndMakeVisible(viewport);
    }

    void updateContent(bool forceScrollTop = false)
    {
        bool hasItems = !owner.automixQueue.empty();
        viewport.setVisible(hasItems);
        if (hasItems)
        {
            contentComp.updateRows(owner);
            int totalH = contentComp.calculateTotalHeight();
            const int sbW = viewport.getScrollBarThickness();
            contentComp.setSize(std::max(10, viewport.getWidth() - sbW - 2), totalH);
            if (owner.automixRunning || forceScrollTop)
                viewport.setViewPosition(0, 0);
        }
        repaint();
    }

    void resized() override
    {
        viewport.setBounds(getLocalBounds().reduced(3, 2));
        if (!owner.automixQueue.empty())
        {
            int totalH = contentComp.calculateTotalHeight();
            const int sbW = viewport.getScrollBarThickness();
            contentComp.setSize(std::max(10, viewport.getWidth() - sbW - 2), totalH);
        }
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();
        bool isHover = owner.automixDropHover || externalDropHover;
        g.setColour(isHover ? juce::Colour::fromRGB(37, 99, 235).withAlpha(0.12f) : juce::Colour::fromRGB(16, 18, 25));
        g.fillRoundedRectangle(bounds, 3.0f);

        g.setColour(isHover ? UiPalette::accent.withAlpha(0.6f) : juce::Colour::fromRGB(36, 42, 56));
        g.drawRoundedRectangle(bounds, 3.0f, isHover ? 2.0f : 1.0f);

        if (owner.automixQueue.empty())
        {
            // Empty state placeholder
            float iconCentreX = bounds.getCentreX();
            float totalBlockHeight = 94.0f;
            float contentTop = juce::jmax(bounds.getY() + 14.0f,
                                          bounds.getY() + (bounds.getHeight() - totalBlockHeight) * 0.45f);
            float iconCentreY = contentTop + 16.0f;

            g.setColour(juce::Colour::fromRGB(24, 28, 38));
            g.fillEllipse(iconCentreX - 16.0f, iconCentreY - 16.0f, 32.0f, 32.0f);
            LucideIcons::draw(g, LucideIcons::IconType::Music,
                              juce::Rectangle<float>(iconCentreX - 8.0f, iconCentreY - 8.0f, 16.0f, 16.0f),
                              juce::Colour::fromRGB(142, 149, 165), 1.6f);

            g.setColour(juce::Colour::fromRGB(203, 213, 225));
            g.setFont(juce::FontOptions(11.5f, juce::Font::bold));
            g.drawText(LanguageManager::trUtf8("Arrastra canciones aquí", "Drop tracks here"),
                       (int)bounds.getX(), (int)(iconCentreY + 22.0f), (int)bounds.getWidth(), 18,
                       juce::Justification::centred, false);

            g.setColour(juce::Colour::fromRGB(100, 108, 125));
            g.setFont(juce::FontOptions(9.5f));
            g.drawText(LanguageManager::trUtf8("Usa Shift o Cmd+A para seleccionar\ny arrastrar varias pistas.",
                                               "Use Shift or Cmd+A to select\nand drag multiple tracks."),
                       (int)bounds.getX() + 8, (int)(iconCentreY + 42.0f), (int)bounds.getWidth() - 16, 30,
                       juce::Justification::centred, true);
        }
    }

    bool isInterestedInDragSource(const SourceDetails& details) override
    {
        return details.description.toString().startsWith("automix_reorder:") ||
               details.description.toString().isNotEmpty();
    }

    void itemDragEnter(const SourceDetails& details) override
    {
        itemDragMove(details);
    }

    void itemDragMove(const SourceDetails& details) override
    {
        if (details.description.toString().startsWith("automix_reorder:"))
        {
            auto posInContent = contentComp.getLocalPoint(this, details.localPosition);
            int idx = juce::jlimit(0, (int)owner.automixQueue.size(), (int)((posInContent.y + 17) / 34));
            contentComp.setInsertLine(idx);
            externalDropHover = false;
        }
        else
        {
            contentComp.setInsertLine(-1);
            if (!externalDropHover)
            {
                externalDropHover = true;
                repaint();
            }
        }
    }

    void itemDragExit(const SourceDetails&) override
    {
        contentComp.setInsertLine(-1);
        if (externalDropHover)
        {
            externalDropHover = false;
            repaint();
        }
    }

    void itemDropped(const SourceDetails& details) override
    {
        contentComp.setInsertLine(-1);
        externalDropHover = false;
        repaint();

        if (details.description.toString().startsWith("automix_reorder:"))
        {
            int fromIdx = details.description.toString().substring(16).getIntValue();
            auto posInContent = contentComp.getLocalPoint(this, details.localPosition);
            int toIdx = juce::jlimit(0, (int)owner.automixQueue.size() - 1, (int)((posInContent.y + 17) / 34));
            owner.reorderAutomixQueue(fromIdx, toIdx);
        }
        else
        {
            owner.handleAutomixDropTracks(details.description.toString());
        }
    }

private:
    LibraryComponent& owner;
    juce::Viewport viewport;
    ListContentComponent contentComp;
    bool externalDropHover { false };
};

class LibraryComponent::DownloadsEmptyOverlay : public juce::Component
{
public:
    DownloadsEmptyOverlay()
    {
        titleLabel.setFont(juce::FontOptions(13.5f, juce::Font::bold));
        titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
        titleLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(titleLabel);

        descLabel.setFont(juce::FontOptions(11.5f, juce::Font::plain));
        descLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 163, 184));
        descLabel.setJustificationType(juce::Justification::centred);
        addAndMakeVisible(descLabel);

        actionBtn.setFontSize(11.0f);
        actionBtn.setCornerRadius(3.0f);
        addAndMakeVisible(actionBtn);
    }

    void updateState(bool saveEnabled)
    {
        isSaveEnabled = saveEnabled;
        if (!isSaveEnabled)
        {
            titleLabel.setText(LanguageManager::trUtf8("Carpeta de Descargas vacía", "Downloads folder is empty"), juce::dontSendNotification);
            descLabel.setText(LanguageManager::trUtf8("Habilita el guardado de las descargas de audio en la configuración General para ver tus canciones.",
                                                      "Enable saving audio downloads in General settings to see your tracks."), juce::dontSendNotification);
            actionBtn.setIcon(LucideIcons::IconType::Settings, 13.0f);
            actionBtn.setText(LanguageManager::trUtf8("Abrir Configuración General", "Open General Settings"));
            actionBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 35),
                                       UiPalette::accentBright,
                                       UiPalette::accentBright,
                                       juce::Colour::fromRGB(38, 43, 56));
            actionBtn.onClick = [this]() {
                if (onOpenSettings) onOpenSettings();
            };
        }
        else
        {
            titleLabel.setText(LanguageManager::trUtf8("Aún no tienes canciones descargadas", "No downloaded tracks yet"), juce::dontSendNotification);
            descLabel.setText(LanguageManager::trUtf8("Busca temas en la pestaña YouTube y pulsa Descargar para guardarlos en esta carpeta.",
                                                      "Search for tracks on the YouTube tab and click Download to save them to this folder."), juce::dontSendNotification);
            actionBtn.setIcon(LucideIcons::IconType::YouTube, 13.0f);
            actionBtn.setText(LanguageManager::trUtf8("Ir a YouTube", "Go to YouTube"));
            actionBtn.setCustomColours(juce::Colour::fromRGB(26, 20, 24),
                                       juce::Colour::fromRGB(239, 68, 68),
                                       juce::Colour::fromRGB(239, 68, 68),
                                       juce::Colour::fromRGB(48, 30, 36));
            actionBtn.onClick = [this]() {
                if (onGoToYouTube) onGoToYouTube();
            };
        }
        resized();
        repaint();
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat();
        g.fillAll(juce::Colour::fromRGB(12, 13, 18));

        // Circular badge for icon
        float centreX = bounds.getCentreX();
        float startY = juce::jmax(10.0f, bounds.getCentreY() - 80.0f);
        auto badgeRect = juce::Rectangle<float>(centreX - 24.0f, startY, 48.0f, 48.0f);

        if (!isSaveEnabled)
        {
            g.setColour(UiPalette::accent.withAlpha(0.12f));
            g.fillRoundedRectangle(badgeRect, 3.0f);
            g.setColour(UiPalette::accent.withAlpha(0.35f));
            g.drawRoundedRectangle(badgeRect, 3.0f, 1.2f);
            LucideIcons::draw(g, LucideIcons::IconType::Download, badgeRect.reduced(13.0f), UiPalette::accentBright, 1.8f);
        }
        else
        {
            g.setColour(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.12f));
            g.fillRoundedRectangle(badgeRect, 3.0f);
            g.setColour(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.35f));
            g.drawRoundedRectangle(badgeRect, 3.0f, 1.2f);
            LucideIcons::draw(g, LucideIcons::IconType::Download, badgeRect.reduced(13.0f), juce::Colour::fromRGB(52, 211, 153), 1.8f);
        }
    }

    void resized() override
    {
        auto bounds = getLocalBounds();
        int centreX = bounds.getCentreX();
        int startY = juce::jmax(10, bounds.getCentreY() - 80);

        int y = startY + 56;
        titleLabel.setBounds(centreX - 250, y, 500, 22);
        y += 24;
        descLabel.setBounds(centreX - 260, y, 520, 20);
        y += 28;
        actionBtn.setBounds(centreX - 110, y, 220, 30);
    }

    std::function<void()> onOpenSettings;
    std::function<void()> onGoToYouTube;

private:
    juce::Label titleLabel;
    juce::Label descLabel;
    DjButton actionBtn;
    bool isSaveEnabled { false };
};

    struct LightweightDspResult
    {
        bool ok { false };
        CachedTrackMetadata meta;
    };

    // Análisis liviano DSP compartido entre BackgroundBpmScanner y el Gate de Automix.
    // NUNCA dispara StemSeparationService / OnnxStemEngine / TwoStemEngine.
    LightweightDspResult runLightweightDspAnalysisForFile(juce::AudioFormatManager& fm,
                                                          const juce::File& nextFile,
                                                          bool force,
                                                          const std::function<bool()>& shouldExit,
                                                          bool includeSections = true)
    {
        LightweightDspResult out;
        if (!nextFile.existsAsFile() || (shouldExit && shouldExit()))
            return out;

        std::unique_ptr<juce::AudioFormatReader> reader(fm.createReaderFor(nextFile));
        if (reader == nullptr || (shouldExit && shouldExit()))
            return out;

        const double duration = (reader->lengthInSamples > 0 && reader->sampleRate > 0)
                                    ? (double) reader->lengthInSamples / reader->sampleRate
                                    : 0.0;

        CachedTrackMetadata cachedMeta;
        bool haveCache = PortableCacheManager::getInstance().getTrack(nextFile, cachedMeta);
        CachedTrackMetadata localMeta;
        const bool haveLocal = LibraryCacheManager::getInstance().getTrack(nextFile, localMeta);
        auto mergeMissingFrom = [](CachedTrackMetadata& dst, const CachedTrackMetadata& src)
        {
            if (dst.bpm < 40.0 && src.bpm >= 40.0) dst.bpm = src.bpm;
            if (dst.firstBeatOffset < 0.0 && src.firstBeatOffset >= 0.0) dst.firstBeatOffset = src.firstBeatOffset;
            if (dst.beatDetectorVersion == 0 && src.beatDetectorVersion > 0) dst.beatDetectorVersion = src.beatDetectorVersion;
            if (dst.gridBpm <= 0.0 && src.gridBpm > 0.0) dst.gridBpm = src.gridBpm;
            if (dst.gridFirstBeatOffset < 0.0 && src.gridFirstBeatOffset >= 0.0) dst.gridFirstBeatOffset = src.gridFirstBeatOffset;
            if ((dst.key.isEmpty() || dst.key == "--") && src.key.isNotEmpty() && src.key != "--") dst.key = src.key;
            if (dst.sections.empty() && !src.sections.empty())
            {
                dst.sections = src.sections;
                dst.structureSignature = src.structureSignature;
                dst.sectionsVersion = src.sectionsVersion;
                dst.sectionsBpm = src.sectionsBpm;
                dst.sectionsOffset = src.sectionsOffset;
            }
            if (dst.analysisVersion != TrackStructureAnalyzer::version
                && src.analysisVersion == TrackStructureAnalyzer::version
                && src.mixOutSeconds > 0.0)
            {
                dst.analysisVersion = src.analysisVersion;
                dst.introType = src.introType;
                dst.mixInSeconds = src.mixInSeconds;
                dst.mixOutSeconds = src.mixOutSeconds;
                dst.mixOutMidSeconds = src.mixOutMidSeconds;
                dst.mixOutFullSeconds = src.mixOutFullSeconds;
                dst.bestBassLoopSeconds = src.bestBassLoopSeconds;
                dst.mixOutManualOverride = src.mixOutManualOverride;
                dst.manualMixOutSeconds = src.manualMixOutSeconds;
                dst.vocalInMixWindow = src.vocalInMixWindow;
                dst.noMixZones = src.noMixZones;
                dst.energyProfile = src.energyProfile;
            }
        };

        if (!haveCache)
        {
            if (haveLocal)
            {
                cachedMeta = localMeta;
                haveCache = true;
            }
        }
        else if (haveLocal)
        {
            mergeMissingFrom(cachedMeta, localMeta);
        }

        if (!haveCache || cachedMeta.bpm < 40.0 || cachedMeta.key.isEmpty() || cachedMeta.key == "--"
            || cachedMeta.sections.empty())
        {
            CachedTrackMetadata folderMeta;
            if (FolderCacheStore::readEntry(nextFile, folderMeta))
            {
                if (!haveCache)
                {
                    cachedMeta = folderMeta;
                    haveCache = true;
                }
                else
                {
                    mergeMissingFrom(cachedMeta, folderMeta);
                }
            }
        }

        double detectedBpm = (haveCache && !force && cachedMeta.bpm >= 40.0 && cachedMeta.bpm <= 250.0)
                                ? cachedMeta.bpm : 0.0;
        double detectedOffset = (haveCache && !force && cachedMeta.firstBeatOffset >= 0.0)
                                   ? cachedMeta.firstBeatOffset : -1.0;
        int detectedBeatVer = (haveCache && !force) ? cachedMeta.beatDetectorVersion : 0;

        const double prevEffectiveBpm = (cachedMeta.gridBpm > 0.0) ? cachedMeta.gridBpm : detectedBpm;
        const double prevEffectiveOffset = (cachedMeta.gridFirstBeatOffset >= 0.0)
                                               ? cachedMeta.gridFirstBeatOffset
                                               : std::max(0.0, detectedOffset);

        const bool needBeatAnalysis = force
            || (detectedBeatVer != BeatDetector::version)
            || (detectedBpm <= 0.0);

        if (needBeatAnalysis)
        {
            auto beatRes = BeatDetector::analyze(reader.get());
            const double analyzedBpm = (beatRes.bpm >= 40.0 && beatRes.bpm <= 250.0) ? beatRes.bpm : 0.0;
            const double analyzedOffset = (analyzedBpm > 0.0 && beatRes.offset >= 0.0) ? beatRes.offset : -1.0;
            if (analyzedBpm > 0.0)
            {
                detectedBpm = analyzedBpm;
                detectedOffset = analyzedOffset;
            }
            detectedBeatVer = BeatDetector::version;
            // Actualización no destructiva: nunca pisa gridBpm (> 0), gridFirstBeatOffset (>= 0),
            // rating, hotCues ni manualMixOutSeconds.
            LibraryCacheManager::getInstance().updateBeatAnalysis(
                nextFile, detectedBpm, detectedOffset, detectedBeatVer, duration);
            PortableCacheManager::getInstance().updateBeatAnalysis(
                nextFile, detectedBpm, detectedOffset, detectedBeatVer, duration);
        }

        const double effectiveBpm = (cachedMeta.gridBpm > 0.0) ? cachedMeta.gridBpm : detectedBpm;
        const double effectiveOffset = (cachedMeta.gridFirstBeatOffset >= 0.0)
                                           ? cachedMeta.gridFirstBeatOffset
                                           : std::max(0.0, detectedOffset);
        const bool gridShifted = needBeatAnalysis && effectiveBpm > 0.0
            && (std::abs(effectiveBpm - prevEffectiveBpm) > 0.15
                || std::abs(effectiveOffset - prevEffectiveOffset) > 0.010);

        juce::String detectedKey = (haveCache && !force && cachedMeta.key.isNotEmpty() && cachedMeta.key != "--")
                                     ? cachedMeta.key : juce::String();
        if (detectedKey.isEmpty() && (!shouldExit || !shouldExit()))
        {
            auto keyRes = KeyDetector::analyze(reader.get(), 45.0);
            detectedKey = (keyRes.formattedKey.isNotEmpty() && keyRes.formattedKey != "--")
                          ? keyRes.formattedKey
                          : keyRes.camelot;
        }

        juce::String structure;
        std::vector<TrackSection> sections = cachedMeta.sections;
        if (!sections.empty())
            structure = cachedMeta.structureSignature.isNotEmpty()
                            ? cachedMeta.structureSignature
                            : sectionStructureSignature(sections);
        if (includeSections && (!shouldExit || !shouldExit()))
        {
            const bool cachedSections = haveCache && !force && !gridShifted
                && cachedMeta.sectionsVersion == SectionAnalyzer::version
                && validTrackSections(cachedMeta.sections, duration);
            if (!cachedSections && effectiveBpm > 0.0)
            {
                sections = SectionAnalyzer::analyze(reader.get(), effectiveBpm, effectiveOffset,
                                                    shouldExit ? shouldExit : [] { return false; });
                if (!sections.empty() && (!shouldExit || !shouldExit()))
                {
                    LibraryCacheManager::getInstance().updateSections(
                        nextFile, sections, effectiveBpm, effectiveOffset);
                    structure = sectionStructureSignature(sections);
                }
                else
                {
                    sections.clear();
                }
            }
        }

        TrackStructureResult structResult;
        if (!shouldExit || !shouldExit())
        {
            const bool cachedStruct = haveCache && !force && !gridShifted
                && cachedMeta.analysisVersion == TrackStructureAnalyzer::version
                && isValidIntroType(cachedMeta.introType)
                && cachedMeta.mixOutSeconds > 0.0;
            if (cachedStruct)
            {
                structResult.analysisVersion = cachedMeta.analysisVersion;
                structResult.introType = cachedMeta.introType;
                structResult.mixInSeconds = cachedMeta.mixInSeconds;
                structResult.mixOutSeconds = cachedMeta.mixOutSeconds;
                structResult.mixOutMidSeconds = cachedMeta.mixOutMidSeconds > 0.0 ? cachedMeta.mixOutMidSeconds : cachedMeta.mixOutSeconds;
                structResult.mixOutFullSeconds = cachedMeta.mixOutFullSeconds > 0.0 ? cachedMeta.mixOutFullSeconds : cachedMeta.mixOutSeconds;
                structResult.bestBassLoopSeconds = cachedMeta.bestBassLoopSeconds;
                structResult.mixOutManualOverride = cachedMeta.mixOutManualOverride;
                structResult.manualMixOutSeconds = cachedMeta.manualMixOutSeconds;
                structResult.vocalInMixWindow = cachedMeta.vocalInMixWindow;
                structResult.noMixZones = cachedMeta.noMixZones;
                structResult.energyProfile = cachedMeta.energyProfile;
                structResult.valid = true;
            }
            else
            {
                const double structBpm = (effectiveBpm >= 40.0) ? effectiveBpm : 120.0;
                structResult = TrackStructureAnalyzer::analyze(reader.get(), structBpm, effectiveOffset,
                                                               shouldExit ? shouldExit : [] { return false; });
                if (structResult.valid && (!shouldExit || !shouldExit()))
                {
                    if (cachedMeta.mixOutManualOverride && cachedMeta.manualMixOutSeconds > 0.0)
                    {
                        structResult.mixOutManualOverride = true;
                        structResult.manualMixOutSeconds = cachedMeta.manualMixOutSeconds;
                        structResult.mixOutSeconds = cachedMeta.manualMixOutSeconds;
                    }
                    LibraryCacheManager::getInstance().updateTrackStructureAnalysis(nextFile, structResult, duration);
                }
            }
        }

        if (shouldExit && shouldExit())
            return out;

        LibraryCacheManager::getInstance().updateBpmAndKey(nextFile, detectedBpm, detectedKey, duration);

        CachedTrackMetadata folderMeta = cachedMeta;
        folderMeta.duration = duration;
        if (detectedBpm > 0.0) folderMeta.bpm = detectedBpm;
        if (detectedOffset >= 0.0) folderMeta.firstBeatOffset = detectedOffset;
        if (detectedBeatVer > 0) folderMeta.beatDetectorVersion = detectedBeatVer;
        if (detectedKey.isNotEmpty()) folderMeta.key = detectedKey;
        if (!sections.empty())
        {
            folderMeta.sections = std::move(sections);
            folderMeta.structureSignature = structure;
            folderMeta.sectionsVersion = SectionAnalyzer::version;
            folderMeta.sectionsBpm = effectiveBpm;
            folderMeta.sectionsOffset = effectiveOffset;
        }
        if (structResult.valid)
        {
            folderMeta.analysisVersion = structResult.analysisVersion;
            folderMeta.introType = structResult.introType;
            folderMeta.mixInSeconds = structResult.mixInSeconds;
            folderMeta.mixOutSeconds = structResult.mixOutSeconds;
            folderMeta.mixOutMidSeconds = structResult.mixOutMidSeconds;
            folderMeta.mixOutFullSeconds = structResult.mixOutFullSeconds;
            if (structResult.bestBassLoopSeconds > 0.0)
                folderMeta.bestBassLoopSeconds = structResult.bestBassLoopSeconds;
            if (structResult.mixOutManualOverride)
            {
                folderMeta.mixOutManualOverride = true;
                folderMeta.manualMixOutSeconds = structResult.manualMixOutSeconds;
            }
            folderMeta.vocalInMixWindow = structResult.vocalInMixWindow;
            folderMeta.noMixZones = structResult.noMixZones;
            folderMeta.energyProfile = structResult.energyProfile;
        }
        if (!PortableCacheManager::getInstance().storeTrack(nextFile, folderMeta, false))
            FolderCacheStore::writeEntry(nextFile, folderMeta);

        out.ok = true;
        out.meta = std::move(folderMeta);
        return out;
    }

    void hydrateTrackFromCache(TrackItem& t)
    {
        CachedTrackMetadata cached;
        bool hasAny = PortableCacheManager::getInstance().getTrack(t.file, cached);
        CachedTrackMetadata localCached;
        const bool hasLocal = LibraryCacheManager::getInstance().getTrack(t.file, localCached);
        if (!hasAny)
        {
            if (!hasLocal)
                return;
            cached = localCached;
        }
        else if (hasLocal)
        {
            if (cached.duration <= 0.0 && localCached.duration > 0.0) cached.duration = localCached.duration;
            if (cached.bpm < 40.0 && localCached.bpm >= 40.0) cached.bpm = localCached.bpm;
            if (cached.firstBeatOffset < 0.0 && localCached.firstBeatOffset >= 0.0) cached.firstBeatOffset = localCached.firstBeatOffset;
            if (cached.beatDetectorVersion == 0 && localCached.beatDetectorVersion > 0) cached.beatDetectorVersion = localCached.beatDetectorVersion;
            if (cached.gridBpm <= 0.0 && localCached.gridBpm > 0.0) cached.gridBpm = localCached.gridBpm;
            if (cached.gridFirstBeatOffset < 0.0 && localCached.gridFirstBeatOffset >= 0.0) cached.gridFirstBeatOffset = localCached.gridFirstBeatOffset;
            if ((cached.key.isEmpty() || cached.key == "--") && localCached.key.isNotEmpty() && localCached.key != "--")
                cached.key = localCached.key;
            if (cached.rating == 0 && localCached.rating > 0) cached.rating = localCached.rating;
            if (cached.sections.empty() && !localCached.sections.empty())
            {
                cached.sections = localCached.sections;
                cached.structureSignature = localCached.structureSignature;
            }
            if (cached.analysisVersion != TrackStructureAnalyzer::version
                && localCached.analysisVersion == TrackStructureAnalyzer::version
                && localCached.mixOutSeconds > 0.0)
            {
                cached.analysisVersion = localCached.analysisVersion;
                cached.introType = localCached.introType;
                cached.mixInSeconds = localCached.mixInSeconds;
                cached.mixOutSeconds = localCached.mixOutSeconds;
                cached.mixOutMidSeconds = localCached.mixOutMidSeconds;
                cached.mixOutFullSeconds = localCached.mixOutFullSeconds;
                cached.bestBassLoopSeconds = localCached.bestBassLoopSeconds;
                cached.mixOutManualOverride = localCached.mixOutManualOverride;
                cached.manualMixOutSeconds = localCached.manualMixOutSeconds;
                cached.noMixZones = localCached.noMixZones;
                cached.energyProfile = localCached.energyProfile;
            }
        }
        if (cached.duration > 0.0) t.duration = cached.duration;
        if (cached.bpm >= 40.0) t.bpm = cached.bpm;
        if (cached.firstBeatOffset >= 0.0) t.firstBeatOffset = cached.firstBeatOffset;
        if (cached.beatDetectorVersion > 0) t.beatDetectorVersion = cached.beatDetectorVersion;
        if (cached.key.isNotEmpty() && cached.key != "--") t.key = cached.key;
        if (cached.rating > 0) t.rating = cached.rating;
        if (!cached.sections.empty()) t.sections = cached.sections;
        if (cached.structureSignature.isNotEmpty()) t.structureSignature = cached.structureSignature;
        if (cached.analysisVersion > 0)
        {
            t.analysisVersion = cached.analysisVersion;
            t.introType = cached.introType;
            t.mixInSeconds = cached.mixInSeconds;
            t.mixOutSeconds = cached.mixOutSeconds;
            t.mixOutMidSeconds = cached.mixOutMidSeconds;
            t.mixOutFullSeconds = cached.mixOutFullSeconds;
            t.noMixZones = cached.noMixZones;
            t.energyProfile = cached.energyProfile;
        }
    }

    bool trackNeedsDspAnalysis(const TrackItem& t)
    {
        return (t.bpm < 40.0)
            || (t.beatDetectorVersion != BeatDetector::version)
            || t.key.isEmpty() || t.key == "--"
            || (t.analysisVersion != TrackStructureAnalyzer::version)
            || (t.mixOutSeconds <= 0.0);
    }

    juce::File resolvePhysicalDirFromTracks(const std::vector<TrackItem>& tracks,
                                            const juce::String& folderKey)
    {
        for (const auto& t : tracks)
        {
            if (t.folder == folderKey && t.file.existsAsFile())
                return t.file.getParentDirectory();
        }
        const juce::String prefix = folderKey + " / ";
        for (const auto& t : tracks)
        {
            if (t.folder.startsWith(prefix) && t.file.existsAsFile())
            {
                const juce::String rel = t.folder.substring(prefix.length());
                int depth = 1;
                for (int i = 0; i < rel.length(); ++i)
                    if (rel[i] == '/')
                        ++depth;
                juce::File dir = t.file.getParentDirectory();
                for (int i = 0; i < depth; ++i)
                    dir = dir.getParentDirectory();
                if (dir.isDirectory())
                    return dir;
            }
        }
        return {};
    }

    bool physicalFolderHasAudioSubfolders(const juce::File& dir)
    {
        if (!dir.isDirectory())
            return false;
        juce::Array<juce::File> subdirs;
        dir.findChildFiles(subdirs, juce::File::findDirectories, false);
        for (const auto& sd : subdirs)
        {
            juce::Array<juce::File> files;
            sd.findChildFiles(files, juce::File::findFiles, true);
            for (const auto& f : files)
                if (AsyncFolderScanner::isValidAudioFile(f))
                    return true;
        }
        return false;
    }

    void appendPhysicalSubfolderTracks(const juce::File& physDir,
                                       const juce::String& rootFolderKey,
                                       juce::AudioFormatManager& fm,
                                       std::vector<TrackItem>& dest)
    {
        if (!physDir.isDirectory())
            return;
        std::unordered_set<juce::String> seen;
        for (const auto& t : dest)
            seen.insert(t.file.getFullPathName());

        juce::Array<juce::File> subdirs;
        physDir.findChildFiles(subdirs, juce::File::findDirectories, false);
        for (const auto& sd : subdirs)
        {
            juce::Array<juce::File> files;
            sd.findChildFiles(files, juce::File::findFiles, true);
            for (const auto& f : files)
            {
                const auto path = f.getFullPathName();
                if (!AsyncFolderScanner::isValidAudioFile(f) || seen.count(path) > 0)
                    continue;
                seen.insert(path);

                TrackItem item;
                item.file = f;
                item.title = f.getFileNameWithoutExtension();
                item.artist = "Artista Local";
                item.bpm = 0.0;
                item.key = "--";
                item.folder = rootFolderKey + " / "
                            + f.getParentDirectory().getRelativePathFrom(physDir)
                                  .replaceCharacter('\\', '/').replace("/", " / ");
                hydrateTrackFromCache(item);
                if (item.duration <= 0.0)
                {
                    if (auto r = std::unique_ptr<juce::AudioFormatReader>(fm.createReaderFor(f)))
                        item.duration = (r->sampleRate > 0.0) ? (double) r->lengthInSamples / r->sampleRate : 0.0;
                }
                dest.push_back(std::move(item));
            }
        }
    }

class LibraryComponent::BackgroundBpmScanner : public juce::Thread
{
public:
    // F8: además de BPM/key/duración, el scanner publica la firma de estructura
    // (F0), sus secciones y la versión del análisis para actualizar las vistas.
    using ReadyCallback = std::function<void(const juce::File&, CachedTrackMetadata)>;
    using ProgressCallback = std::function<void(int done, int remaining)>;

    BackgroundBpmScanner(juce::AudioFormatManager& fm, ReadyCallback onAnalysisReady, ProgressCallback onProgress = {})
        : juce::Thread("AudioBackgroundScanner"),
          formatManager(fm),
          callback(std::move(onAnalysisReady)),
          progressCallback(std::move(onProgress))
    {
    }

    ~BackgroundBpmScanner() override
    {
        signalThreadShouldExit();
        notify();
        stopThread(2000);
    }

    void queueTrack(const juce::File& file, bool forceReanalyze = false)
    {
        {
            const juce::ScopedLock sl(queueLock);
            auto it = std::find_if(pendingFiles.begin(), pendingFiles.end(),
                                   [&file](const PendingJob& j) { return j.file == file; });
            if (it == pendingFiles.end())
            {
                pendingFiles.push_back({ file, forceReanalyze });
            }
            else if (forceReanalyze)
            {
                it->force = true;
            }
        }
        notify();
        if (!isThreadRunning())
        {
            doneCount.store(0);
            startThread(juce::Thread::Priority::low);
        }
    }

    void replaceQueueWithFiles(const std::vector<juce::File>& files, bool forceReanalyze = false)
    {
        ++jobGeneration;
        {
            const juce::ScopedLock sl(queueLock);
            pendingFiles.clear();
            doneCount.store(0);
            std::unordered_set<juce::String> seen;
            seen.reserve(files.size());
            for (const auto& f : files)
            {
                const auto p = f.getFullPathName();
                if (seen.insert(p).second)
                    pendingFiles.push_back({ f, forceReanalyze });
            }
        }
        notify();
        if (!files.empty() && !isThreadRunning())
            startThread(juce::Thread::Priority::low);
    }

    void clearQueue()
    {
        ++jobGeneration;
        {
            const juce::ScopedLock sl(queueLock);
            pendingFiles.clear();
            doneCount.store(0);
        }
        notify();
    }

    int getPendingCount() const
    {
        const juce::ScopedLock sl(queueLock);
        return static_cast<int>(pendingFiles.size());
    }

    void run() override
    {
        while (!threadShouldExit())
        {
            PendingJob job;
            int remainingAfterPop = 0;
            uint64_t gen = 0;
            {
                const juce::ScopedLock sl(queueLock);
                if (pendingFiles.empty())
                {
                    wait(500);
                    if (pendingFiles.empty() || threadShouldExit())
                        break;
                }
                if (threadShouldExit()) break;
                job = pendingFiles.front();
                pendingFiles.erase(pendingFiles.begin());
                remainingAfterPop = static_cast<int>(pendingFiles.size());
                gen = jobGeneration.load();
            }

            const juce::File& nextFile = job.file;
            const bool force = job.force;

            if (auto res = runLightweightDspAnalysisForFile(
                    formatManager, nextFile, force,
                    [this, gen] { return threadShouldExit() || jobGeneration.load() != gen; },
                    true);
                res.ok && !threadShouldExit() && jobGeneration.load() == gen)
            {
                if (callback)
                {
                    juce::MessageManager::callAsync([cb = callback, f = nextFile, meta = std::move(res.meta)]() mutable {
                        cb(f, std::move(meta));
                    });
                }
            }

            if (jobGeneration.load() == gen && !threadShouldExit())
            {
                const int finishedNow = ++doneCount;
                if (progressCallback)
                {
                    juce::MessageManager::callAsync([pcb = progressCallback, finishedNow, remainingAfterPop]() {
                        pcb(finishedNow, remainingAfterPop);
                    });
                }
            }

            wait(25);
        }
    }

private:
    struct PendingJob
    {
        juce::File file;
        bool force { false };
    };

    juce::AudioFormatManager& formatManager;
    ReadyCallback callback;
    ProgressCallback progressCallback;
    juce::CriticalSection queueLock;
    std::vector<PendingJob> pendingFiles;
    std::atomic<int> doneCount { 0 };
    std::atomic<uint64_t> jobGeneration { 0 };
};

class LibraryComponent::AutomixPrepThread : public juce::Thread
{
public:
    using ProgressFn = std::function<void(int done, int total, const juce::File& file, const CachedTrackMetadata& meta)>;
    using CompleteFn = std::function<void()>;

    AutomixPrepThread(juce::AudioFormatManager& fm,
                      std::vector<juce::File> filesIn,
                      ProgressFn onProgressIn,
                      CompleteFn onCompleteIn)
        : juce::Thread("AutomixPrepScanner"),
          formatManager(fm),
          filesToAnalyze(std::move(filesIn)),
          onProgress(std::move(onProgressIn)),
          onComplete(std::move(onCompleteIn))
    {
    }

    ~AutomixPrepThread() override
    {
        signalThreadShouldExit();
        stopThread(3000);
    }

    void run() override
    {
        const int total = static_cast<int>(filesToAnalyze.size());
        std::atomic<int> nextIdx { 0 };
        std::atomic<int> completed { 0 };
        std::atomic<bool> anyUpdated { false };

        auto workerLoop = [&]()
        {
            while (!threadShouldExit())
            {
                const int idx = nextIdx.fetch_add(1);
                if (idx >= total)
                    break;

                const auto& f = filesToAnalyze[static_cast<size_t>(idx)];
                // includeSections=false: Automix ordena y mezcla por BPM/Key/estructura
                // (TrackStructureAnalyzer), evitando análisis de secciones durante la espera.
                const auto res = runLightweightDspAnalysisForFile(
                    formatManager, f, false, [this] { return threadShouldExit(); }, false);

                if (threadShouldExit())
                    break;

                if (res.ok)
                    anyUpdated.store(true);

                const int done = ++completed;
                if (onProgress)
                {
                    auto metaCopy = res.ok ? res.meta : CachedTrackMetadata{};
                    juce::MessageManager::callAsync([cb = onProgress, done, total, f, meta = std::move(metaCopy)]() {
                        cb(done, total, f, meta);
                    });
                }
            }
        };

        // Usar hasta 2 workers paralelos para acelerar lotes grandes sin saturar USB/disco
        const int numWorkers = (total >= 4) ? 2 : 1;
        std::vector<std::thread> extraWorkers;
        extraWorkers.reserve(static_cast<size_t>(std::max(0, numWorkers - 1)));
        for (int w = 1; w < numWorkers; ++w)
            extraWorkers.emplace_back(workerLoop);

        workerLoop();

        for (auto& t : extraWorkers)
        {
            if (t.joinable())
                t.join();
        }

        // Persistir siempre los avances parciales aunque se haya cancelado a mitad del lote.
        if (anyUpdated.load())
        {
            LibraryCacheManager::getInstance().saveCache();
            PortableCacheManager::getInstance().flushAll();
        }

        if (!threadShouldExit() && onComplete)
        {
            juce::MessageManager::callAsync([cb = onComplete]() {
                cb();
            });
        }
    }

private:
    juce::AudioFormatManager& formatManager;
    std::vector<juce::File> filesToAnalyze;
    ProgressFn onProgress;
    CompleteFn onComplete;
};

LibraryComponent::LibraryComponent(juce::AudioFormatManager& fm)
    : formatManager(fm)
{
    bpmScanner = std::make_unique<BackgroundBpmScanner>(
        formatManager,
        [safeThis = juce::Component::SafePointer<LibraryComponent>(this)](const juce::File& file, CachedTrackMetadata meta) {
            if (safeThis != nullptr)
                safeThis->applyTrackAnalysisToViews(file, meta);
        },
        [safeThis = juce::Component::SafePointer<LibraryComponent>(this)](int done, int remaining) {
            if (safeThis != nullptr)
                safeThis->updateAnalyzeProgress(done, remaining);
        });

    folderScanner = std::make_unique<AsyncFolderScanner>(formatManager);
    folderScanner->onTracksDiscovered = [this](const std::vector<TrackItem>& batch, uint64_t /*scanId*/) {
        for (auto item : batch)
        {
            auto path = item.file.getFullPathName();
            if (knownTrackPaths.find(path) == knownTrackPaths.end())
            {
                knownTrackPaths.insert(path);
                item.id = juce::String(allTracks.size() + 1);
                allTracks.push_back(item);

                if ((item.bpm <= 0.0 || item.beatDetectorVersion != BeatDetector::version
                     || item.key == "--" || item.key.isEmpty() || item.sections.empty()
                     || item.analysisVersion != TrackStructureAnalyzer::version)
                    && shouldAutoQueueBpm(item))
                {
                    if (bpmScanner != nullptr)
                        bpmScanner->queueTrack(item.file);
                }
            }
            else if (item.folder.isNotEmpty())
            {
                for (auto& existing : allTracks)
                {
                    if (existing.file == item.file && existing.folder == "Mis Archivos")
                    {
                        existing.folder = item.folder;
                        existing.rootFolderPath = item.rootFolderPath;
                        break;
                    }
                }
            }
        }
        applySorting();
        filterTracks(searchBox.getText());
        folderTree.updateTree(allTracks);
        updateSyncStatus((int)filteredTracks.size(), true);
    };

    folderScanner->onProgress = [this](int totalFound, const juce::String& currentFolderName, uint64_t /*scanId*/) {
        updateSyncStatus(totalFound, true, currentFolderName);
    };

    folderScanner->onScanFinished = [this](int /*totalFound*/, uint64_t /*scanId*/) {
        isFolderSyncing = false;
        applySorting();
        filterTracks(searchBox.getText());
        folderTree.updateTree(allTracks);
        updateSyncStatus((int)filteredTracks.size(), false);
        startNextRestoreFolder();
    };

    // 1. Far-Left Vertical Icon Rail
    auto setupRailIcon = [this](DjButton& btn, LucideIcons::IconType iconType, juce::Colour col, bool active) {
        btn.setIcon(iconType, 16.0f);
        btn.setCornerRadius(3.0f);
        btn.setCustomColours(active ? UiPalette::accent.withAlpha(0.2f) : juce::Colour::fromRGB(18, 20, 26),
                             col,
                             col,
                             active ? UiPalette::accent.withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));
        addAndMakeVisible(btn);
    };
    setupRailIcon(railLocalBtn, LucideIcons::IconType::Music, UiPalette::accentBright, true); // Active music
    setupRailIcon(railUsbBtn, LucideIcons::IconType::Usb, juce::Colour::fromRGB(52, 211, 153), false); // USB Library
    setupRailIcon(railAiBtn, LucideIcons::IconType::Sparkles, juce::Colour::fromRGB(192, 132, 252), false); // AI Smart Match
    setupRailIcon(railYtBtn, LucideIcons::IconType::YouTube, juce::Colour::fromRGB(239, 68, 68), false); // YouTube
    setupRailIcon(railScBtn, LucideIcons::IconType::SoundCloud, juce::Colour::fromRGB(255, 85, 0), false); // SoundCloud

    railLocalBtn.onClick = [this]() { setLibraryMode(LibraryMode::Local); };
    railUsbBtn.onClick = [this]() { setLibraryMode(LibraryMode::USB); };
    railAiBtn.onClick = [this]() { setLibraryMode(LibraryMode::AIMatch); };
    railYtBtn.onClick = [this]() { setLibraryMode(LibraryMode::YouTube); };
    railScBtn.onClick = [this]() { setLibraryMode(LibraryMode::SoundCloud); };

    // USB View
    usbView = std::make_unique<UsbLibraryView>(formatManager);
    usbView->resolveIdleDeck = [this]() {
        return resolveIdleDeck ? resolveIdleDeck() : 0;
    };
    usbView->onLoadTrack = [this](int deckIndex, const juce::File& file) {
        if (onLoadTrack)
            onLoadTrack(deckIndex, file);
    };
    usbView->onAddToAutomix = [this](const TrackItem& track) {
        addToAutomixQueue({ track });
    };
    usbView->isInAutomixQueue = [this](const juce::File& file) {
        return isFileInAutomixQueue(file);
    };
    usbView->onFolderFocusChanged = [this](const juce::String& /*folderPath*/) {
        restoreFolders.clear();
        if (isFolderSyncing && folderScanner != nullptr)
        {
            folderScanner->cancelScan();
            isFolderSyncing = false;
            updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
        }
        if (bpmScanner != nullptr)
            bpmScanner->clearQueue();
    };
    addChildComponent(*usbView);

    // YouTube View
    youtubeView = std::make_unique<YouTubeLibraryView>();
    youtubeView->resolveIdleDeck = [this]() {
        return resolveIdleDeck ? resolveIdleDeck() : 0;
    };
    youtubeView->onLoadTrack = [this](int deckIndex, const YouTubeSearchResult& video) {
        if (onLoadYouTubeTrack)
            onLoadYouTubeTrack(deckIndex, video);
    };
    youtubeView->onOpenSettings = [this]() {
        if (onOpenSettings) onOpenSettings(5);
    };
    youtubeView->onAddTracksToAutomix = [this](const std::vector<TrackItem>& ytLocalItems) {
        if (!ytLocalItems.empty())
            addToAutomixQueue(ytLocalItems);
    };
    youtubeView->isInAutomixQueue = [this](const juce::String& videoId, const juce::File& file) {
        return isVideoInAutomixQueue(videoId) || (file.existsAsFile() && isFileInAutomixQueue(file));
    };
    addChildComponent(*youtubeView);

    // AI Match View
    aiMatchView = std::make_unique<AIMatchView>();
    aiMatchView->onLoadLocalTrack = [this](const juce::File& file, int targetDeck) {
        if (onLoadTrack)
            onLoadTrack(targetDeck, file);
    };
    aiMatchView->onAddToAutomix = [this](const juce::File& file) {
        for (const auto& t : allLocalTrackItems())
        {
            if (t.file == file)
            {
                addToAutomixQueue({ t });
                return;
            }
        }
        if (file.existsAsFile())
        {
            TrackItem fallbackItem;
            fallbackItem.file = file;
            fallbackItem.title = file.getFileNameWithoutExtension();
            fallbackItem.artist = LanguageManager::trUtf8("Artista Local", "Local Artist");
            addToAutomixQueue({ fallbackItem });
        }
    };
    aiMatchView->onSearchYouTube = [this](const juce::String& query, int /*targetDeck*/) {
        setLibraryMode(LibraryMode::YouTube);
        if (youtubeView)
            youtubeView->performSearch(query);
    };
    aiMatchView->onOpenSettings = [this]() {
        if (onOpenSettings) onOpenSettings(6);
    };
    aiMatchView->onRequestLocalTracks = [this]() {
        return allLocalCandidateTracks();
    };
    addChildComponent(*aiMatchView);

    // SoundCloud View
    soundcloudView = std::make_unique<SoundCloudLibraryView>();
    soundcloudView->onLoadTrack = [this](int deckIndex, const juce::File& file, const juce::String&, const juce::String&) {
        if (onLoadTrack)
            onLoadTrack(deckIndex, file);
    };
    addChildComponent(*soundcloudView);

    // 2. "Mis Archivos" Hierarchical Folder Tree
    folderTree.onSelectFolder = [this](const juce::String& folderPath) {
        currentSelectedFolder = folderPath;
        filterTracks(searchBox.getText());
        updateDownloadsEmptyState();
        focusScansOnActiveFolder(folderPath);
    };
    folderTree.onAddFolder = [this]() {
        importFolder();
    };
    folderTree.onUnsyncFolder = [this](const juce::String& folderPath) {
        unsyncFolder(folderPath);
    };
    folderTree.onAnalyzeFolder = [this](const juce::String& folderPath, bool forceReanalyze) {
        analyzeFolderTracks(folderPath, forceReanalyze);
    };
    folderTree.onCreatePlaylist = [this]() {
        showPlaylistNameDialog(LanguageManager::trUtf8("Nueva playlist", "New playlist"), {},
            [this](const juce::String& name) {
                if (PlaylistStore::getInstance().createPlaylist(name))
                    refreshPlaylists();
            });
    };
    folderTree.onRenamePlaylist = [this](const juce::String& playlistId) {
        auto playlists = PlaylistStore::getInstance().getPlaylists();
        for (const auto& pl : playlists)
        {
            if (pl.id != playlistId)
                continue;
            showPlaylistNameDialog(LanguageManager::trUtf8("Renombrar playlist", "Rename playlist"), pl.name,
                [this, playlistId](const juce::String& name) {
                    if (PlaylistStore::getInstance().renamePlaylist(playlistId, name))
                        refreshPlaylists();
                });
            break;
        }
    };
    folderTree.onDeletePlaylist = [this](const juce::String& playlistId) {
        juce::String plName;
        auto playlists = PlaylistStore::getInstance().getPlaylists();
        for (const auto& pl : playlists)
        {
            if (pl.id == playlistId)
            {
                plName = pl.name;
                break;
            }
        }
        if (plName.isEmpty())
            return;

        auto message = LanguageManager::trUtf8("¿Eliminar la playlist '", "Delete playlist '")
                     + plName + LanguageManager::trUtf8("'? Las pistas no se borran del disco.", "'? Tracks are not deleted from disk.");
        auto* alert = new juce::AlertWindow(LanguageManager::trUtf8("Eliminar playlist", "Delete playlist"),
                                            message, juce::MessageBoxIconType::QuestionIcon, this);
        alert->addButton(LanguageManager::trUtf8("Eliminar", "Delete"), 1);
        alert->addButton(LanguageManager::trUtf8("Cancelar", "Cancel"), 0,
                         juce::KeyPress(juce::KeyPress::escapeKey));
        alert->enterModalState(true,
            juce::ModalCallbackFunction::create(
                [safe = juce::Component::SafePointer<LibraryComponent>(this), playlistId](int result) {
                    if (safe != nullptr && result == 1)
                    {
                        PlaylistStore::getInstance().deletePlaylist(playlistId);
                        safe->refreshPlaylists();
                        if (safe->isPlaylistView() && safe->currentPlaylistId() == playlistId)
                        {
                            safe->currentSelectedFolder = "Todas las Pistas";
                            safe->folderTree.setSelectedFolder("Todas las Pistas");
                            safe->filterTracks(safe->searchBox.getText());
                        }
                    }
                }),
            true);
    };
    addAndMakeVisible(folderTree);

    // P83: grip del borde derecho del árbol (ancho persistente en settings.json)
    folderTreeWidth = readFolderTreeWidthSetting();
    treeEdgeGrip.onMouseDown = [this](const juce::MouseEvent& e) {
        treeDragStartWidth = folderTreeWidth;
        treeDragStartX = e.getScreenX();
    };
    treeEdgeGrip.onMouseDrag = [this](const juce::MouseEvent& e) {
        const int newWidth = juce::jlimit(160, 420, treeDragStartWidth + (e.getScreenX() - treeDragStartX));
        if (newWidth != folderTreeWidth)
        {
            folderTreeWidth = newWidth;
            folderAnim.snap(static_cast<float>(effectiveFolderTargetW()));
            resized();
        }
    };
    treeEdgeGrip.onMouseUp = [this](const juce::MouseEvent&) {
        saveTreeWidthSetting();
    };
    addAndMakeVisible(treeEdgeGrip);

    folderToggleBtn.setCornerRadius(3.0f);
    folderToggleBtn.setCustomColours(UiPalette::bgCard,
                                     UiPalette::textSecondary,
                                     UiPalette::textPrimary,
                                     UiPalette::borderStrong);
    folderToggleBtn.onClick = [this]() { toggleFolderPanel(); };
    folderToggleBtn.setTooltip(LanguageManager::trUtf8("Oculta o muestra el panel Mis Archivos",
                                                       "Hide or show the My Files panel"));
    addAndMakeVisible(folderToggleBtn);

    refreshPlaylists();
    folderTree.onTracksDroppedIntoPlaylist = [this](const juce::String& playlistId, const juce::StringArray& paths) {
        auto& plStore = PlaylistStore::getInstance();
        for (const auto& p : paths)
            plStore.addTrack(playlistId, p.trim());
        refreshPlaylists();
        if (isPlaylistView() && currentPlaylistId() == playlistId)
            filterTracks(searchBox.getText());
    };

    // 3. Center Table Area Header
    tableHeaderTitle.setText(LanguageManager::trUtf8("Todas las Pistas", "All Tracks") + "  0 " + LanguageManager::trUtf8("Canciones", "Tracks"), juce::dontSendNotification);
    tableHeaderTitle.setFont(juce::FontOptions(12.5f, juce::Font::bold));
    tableHeaderTitle.setColour(juce::Label::textColourId, juce::Colours::white);
    addAndMakeVisible(tableHeaderTitle);

    searchBox.setTextToShowWhenEmpty("Explora Mis Archivos...", juce::Colour::fromRGB(100, 108, 125));
    searchBox.setColour(juce::TextEditor::backgroundColourId, juce::Colour::fromRGB(16, 18, 24));
    searchBox.setColour(juce::TextEditor::textColourId, juce::Colours::white);
    searchBox.setColour(juce::TextEditor::outlineColourId, juce::Colour::fromRGB(36, 40, 54));
    searchBox.onTextChange = [this]() { filterTracks(searchBox.getText()); };
    addAndMakeVisible(searchBox);

    addBtn.setIcon(LucideIcons::IconType::FolderPlus, 13.0f);
    addBtn.setText(juce::String::fromUTF8("Añadir"));
    addBtn.setFontSize(11.0f);
    addBtn.setCornerRadius(3.0f);
    addBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 35),
                            UiPalette::accentBright,
                            UiPalette::accentBright,
                            juce::Colour::fromRGB(38, 43, 56));
    addBtn.onClick = [this]() { importFiles(); };
    addBtn.setTooltip(LanguageManager::trUtf8("Importa archivos o carpetas a la biblioteca", "Import files or folders into the library"));
    addAndMakeVisible(addBtn);

    // Fase 10: selector de columnas visibles de la tabla.
    columnsBtn.setIcon(LucideIcons::IconType::Sliders, 13.0f);
    columnsBtn.setText(juce::String::fromUTF8("COLUMNAS"));
    columnsBtn.setFontSize(11.0f);
    columnsBtn.setCornerRadius(3.0f);
    columnsBtn.setCustomColours(juce::Colour::fromRGB(22, 26, 35),
                                UiPalette::accentBright,
                                UiPalette::accentBright,
                                juce::Colour::fromRGB(38, 43, 56));
    columnsBtn.onClick = [this]() { showColumnChooser(); };
    columnsBtn.setTooltip(LanguageManager::trUtf8("Elige qué columnas mostrar", "Choose which columns to show"));
    addAndMakeVisible(columnsBtn);

    analyzeFolderBtn.setIcon(LucideIcons::IconType::Zap, 13.0f);
    analyzeFolderBtn.setText(LanguageManager::trUtf8("Analizar", "Analyze"));
    analyzeFolderBtn.setFontSize(11.0f);
    analyzeFolderBtn.setCornerRadius(3.0f);
    analyzeFolderBtn.setCustomColours(juce::Colour::fromRGB(22, 32, 42),
                                      juce::Colour::fromRGB(103, 232, 249),
                                      juce::Colour::fromRGB(34, 211, 238),
                                      juce::Colour::fromRGB(34, 211, 238).withAlpha(0.45f));
    analyzeFolderBtn.onClick = [this]() { showAnalyzeFolderMenu(); };
    analyzeFolderBtn.setTooltip(LanguageManager::trUtf8(
        "Inspecciona BPM, ritmo/beatgrid, tonalidad y estructura de la carpeta y guarda caché oculto (.discnative_cache.json)",
        "Analyzes BPM, beatgrid, key and structure of the folder and saves a hidden cache (.discnative_cache.json)"));
    addAndMakeVisible(analyzeFolderBtn);

    // Setup Table Columns
    table.setModel(this);
    table.setColour(juce::TableListBox::backgroundColourId, juce::Colour::fromRGB(12, 13, 18));

    // Solo el header recibe el LF: aplicarlo a `table` cambiaría el dibujo de las
    // estrellas y del botón + AI MIX (CA7).
    headerLookAndFeel = std::make_unique<DjLookAndFeel>();
    table.getHeader().setLookAndFeel(headerLookAndFeel.get());

    // D9: ninguna columna incluye el flag `draggable` (no existe `notDraggable`
    // en la enum de JUCE 8; se omite el bit).
    const int fixedFlags = juce::TableHeaderComponent::visible
                         | juce::TableHeaderComponent::resizable
                         | juce::TableHeaderComponent::appearsOnColumnMenu;
    const int sortableFlags = juce::TableHeaderComponent::visible
                            | juce::TableHeaderComponent::resizable
                            | juce::TableHeaderComponent::sortable
                            | juce::TableHeaderComponent::appearsOnColumnMenu;

    table.getHeader().addColumn("#", 1, 38, 28, 55, fixedFlags);
    table.getHeader().addColumn("", 2, 34, 28, 45, fixedFlags);
    table.getHeader().addColumn(juce::String::fromUTF8("TÍTULO"), 3, 200, 100, 900, sortableFlags);
    table.getHeader().addColumn(juce::String::fromUTF8("ARTISTA"), 4, 140, 80, 600, sortableFlags);
    table.getHeader().addColumn(juce::String::fromUTF8("ÁLBUM"), 5, 130, 70, 500, sortableFlags);
    table.getHeader().addColumn(juce::String::fromUTF8("DURACIÓN"), 6, 68, 50, 130, sortableFlags);
    table.getHeader().addColumn("BPM", 7, 62, 48, 120, sortableFlags);
    table.getHeader().addColumn("KEY", 8, 76, 55, 130, sortableFlags);
    table.getHeader().addColumn(juce::String::fromUTF8("VALORACIÓN"), 9, 104, 84, 160, sortableFlags);
    // F8: columna ordenable que agrupa por firma de estructura (F0).
    table.getHeader().addColumn(juce::String::fromUTF8("ESTRUCTURA"), 11, 92, 70, 140, sortableFlags);
    table.getHeader().addColumn(LanguageManager::trUtf8("COLA", "QUEUE"), 10, 48, 40, 64, fixedFlags);
    table.getHeader().setColour(juce::TableHeaderComponent::backgroundColourId, juce::Colour::fromRGB(16, 18, 24));
    table.getHeader().setColour(juce::TableHeaderComponent::textColourId, juce::Colour::fromRGB(142, 149, 165));

    table.getHeader().addMouseListener(this, false);
    table.getHeader().addListener(this);
    table.getViewport()->setScrollBarsShown(true, false);
    suppressLayoutSave = true;
    restoreColumnLayout();
    suppressLayoutSave = false;
    table.setRowHeight(juce::jmax(28, UiScale::ipx(34)));
    table.setMultipleSelectionEnabled(true);
    addAndMakeVisible(table);

    // Overlay para estado vacío de Descargas
    downloadsEmptyOverlay = std::make_unique<DownloadsEmptyOverlay>();
    downloadsEmptyOverlay->onOpenSettings = [this]() {
        if (onOpenSettings) onOpenSettings(0);
    };
    downloadsEmptyOverlay->onGoToYouTube = [this]() {
        setLibraryMode(LibraryMode::YouTube);
    };
    downloadsEmptyOverlay->setVisible(false);
    addChildComponent(*downloadsEmptyOverlay);

    // 4. Right Automix Panel (misma línea estética hardware que decks y Mis Archivos)
    automixHeader.setIcon(LucideIcons::IconType::ArrowLeftRight, 13.0f);
    automixHeader.setText("AutoMix");
    automixHeader.setAlignLeft(true);
    automixHeader.setTooltip(LanguageManager::trUtf8("Panel de AutoMix: mezcla automática de la cola", "AutoMix panel: automatic queue mixing"));
    automixHeader.setFontSize(12.5f);
    automixHeader.setInterceptsMouseClicks(false, false);
    automixHeader.setCustomColours(juce::Colours::transparentBlack,
                                   UiPalette::hwKeyText,
                                   UiPalette::hwActiveLed,
                                   juce::Colours::transparentBlack);
    addAndMakeVisible(automixHeader);

    startAutomixBtn.setIcon(LucideIcons::IconType::ArrowLeftRight, 11.5f);
    startAutomixBtn.setText(LanguageManager::trUtf8("Iniciar", "Start"));
    startAutomixBtn.setTooltip(LanguageManager::trUtf8("Iniciar AutoMix", "Start AutoMix"));
    startAutomixBtn.setFontSize(10.5f);
    startAutomixBtn.setCornerRadius(3.5f);
    startAutomixBtn.setCustomColours(UiPalette::hwKeyBg,
                                     UiPalette::hwKeyText,
                                     UiPalette::hwActiveLed,
                                     UiPalette::hwKeyBorder);
    startAutomixBtn.onClick = [this]() {
        if (automixRunning)
        {
            if (onStopAutomix) onStopAutomix();
        }
        else if (automixGateBusy || smartBusy)
        {
            return;
        }
        else if (!automixQueue.empty())
        {
            ensureTracksAnalyzedAndRun(automixQueue, false, true);
        }
        else
        {
            startAutomixFromActiveFolder(false);
        }
    };
    addAndMakeVisible(startAutomixBtn);

    smartAutomixBtn.setIcon(LucideIcons::IconType::Sparkles, 11.0f);
    smartAutomixBtn.setFontSize(10.5f);
    smartAutomixBtn.setCornerRadius(3.5f);
    smartAutomixBtn.setCustomColours(UiPalette::hwKeyBg,
                                     UiPalette::hwKeyText,
                                     UiPalette::hwActiveLed,
                                     UiPalette::hwKeyBorder);
    smartAutomixBtn.onClick = [this]() {
        if (smartBusy || automixGateBusy)
            return;
        if (onSortAutomixQueue)
            onSortAutomixQueue();
        else if (onSmartAutomix)
            onSmartAutomix();
    };
    addAndMakeVisible(smartAutomixBtn);
    smartAutomixBtn.setTooltip(LanguageManager::trUtf8("Ordenar cola por ritmo y tonalidad", "Sort queue by tempo and key"));

    recommendedAutomixBtn.setIcon(LucideIcons::IconType::Sparkles, 11.0f);
    recommendedAutomixBtn.setFontSize(10.5f);
    recommendedAutomixBtn.setCornerRadius(3.5f);
    recommendedAutomixBtn.setCustomColours(UiPalette::hwKeyBg,
                                           UiPalette::hwKeyText,
                                           UiPalette::hwActiveLed,
                                           UiPalette::hwKeyBorder);
    recommendedAutomixBtn.onClick = [this]() {
        if (onRecommendedAutomix)
            onRecommendedAutomix();
    };
    addAndMakeVisible(recommendedAutomixBtn);

    clearQueueBtn.setIcon(LucideIcons::IconType::Minus, 10.0f);
    clearQueueBtn.setTooltip(LanguageManager::trUtf8("Vacía la cola de reproducción", "Empty the playback queue"));
    clearQueueBtn.setCornerRadius(3.0f);
    clearQueueBtn.setCustomColours(juce::Colours::transparentBlack,
                                   juce::Colour::fromRGB(100, 108, 125),
                                   juce::Colour::fromRGB(244, 63, 94),
                                   juce::Colours::transparentBlack);
    clearQueueBtn.onClick = [this]() {
        if (!automixRunning)
            clearAutomixQueue();
    };
    addAndMakeVisible(clearQueueBtn);

    automixCancelGateBtn.setText(LanguageManager::trUtf8("Cancelar", "Cancel"));
    automixCancelGateBtn.setTooltip(LanguageManager::trUtf8("Cancela el análisis previo de Automix", "Cancel Automix pre-analysis"));
    automixCancelGateBtn.setFontSize(9.5f);
    automixCancelGateBtn.setCornerRadius(3.0f);
    automixCancelGateBtn.setCustomColours(juce::Colour::fromRGB(127, 29, 29).withAlpha(0.35f),
                                          juce::Colour::fromRGB(248, 113, 113),
                                          juce::Colour::fromRGB(252, 165, 165),
                                          juce::Colour::fromRGB(185, 28, 28).withAlpha(0.45f));
    automixCancelGateBtn.onClick = [this]() { cancelAutomixAnalysisGate(); };
    addChildComponent(automixCancelGateBtn);

    queueTitle.setText(juce::String::fromUTF8("COLA DE REPRODUCCIÓN"), juce::dontSendNotification);
    queueTitle.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    queueTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(100, 108, 125));
    addAndMakeVisible(queueTitle);

    automixQueueView = std::make_unique<AutomixQueueView>(*this);
    addAndMakeVisible(*automixQueueView);

    // P92: grip + pestaña del panel Automix (ocultar/mostrar y ancho persistente)
    automixPanelWidth = readAutomixPanelWidthSetting();
    automixPanelHidden = readAutomixPanelHiddenSetting();
    automixEdgeGrip.onMouseDown = [this](const juce::MouseEvent& e) {
        automixDragStartWidth = automixPanelWidth;
        automixDragStartX = e.getScreenX();
    };
    automixEdgeGrip.onMouseDrag = [this](const juce::MouseEvent& e) {
        // El panel está a la derecha: arrastrar hacia la izquierda lo ensancha.
        const int desired = automixDragStartWidth - (e.getScreenX() - automixDragStartX);
        if (desired <= 150)
        {
            if (!automixPanelHidden)
            {
                automixPanelHidden = true;
                automixAnim.snap(0.0f);
                updateAutomixPanelWidgets();
                resized();
            }
            return;
        }
        if (automixPanelHidden)
        {
            automixPanelHidden = false;
            updateAutomixPanelWidgets();
        }
        const int newWidth = juce::jlimit(180, 420, desired);
        if (newWidth != automixPanelWidth)
        {
            automixPanelWidth = newWidth;
            automixAnim.snap(static_cast<float>(effectiveAutomixTargetW()));
            resized();
        }
    };
    automixEdgeGrip.onMouseUp = [this](const juce::MouseEvent&) {
        saveAutomixPanelSetting();
    };
    addAndMakeVisible(automixEdgeGrip);

    automixToggleBtn.setCornerRadius(3.0f);
    automixToggleBtn.setCustomColours(UiPalette::bgCard,
                                      UiPalette::textSecondary,
                                      UiPalette::textPrimary,
                                      UiPalette::borderStrong);
    automixToggleBtn.onClick = [this]() { toggleAutomixPanel(); };
    automixToggleBtn.setTooltip(LanguageManager::trUtf8("Oculta o muestra el panel AutoMix",
                                                        "Hide or show the AutoMix panel"));
    addAndMakeVisible(automixToggleBtn);

    folderAnim.snap(static_cast<float>(effectiveFolderTargetW()));
    automixAnim.snap(static_cast<float>(effectiveAutomixTargetW()));
    updateAutomixPanelWidgets();

    setWantsKeyboardFocus(true);

    // Escaneo inicial de la carpeta de Descargas persistentes
    scanDownloadsFolder();

    // Carpetas importadas por el usuario: se vuelven a escanear al arrancar,
    // pero cuando el componente ya esta montado (arrancarlo dentro del
    // constructor tumbaba la app).
    restoreFolders = readLibraryFoldersSetting();
    if (! restoreFolders.isEmpty())
    {
        juce::Timer::callAfterDelay (300, [safe = juce::Component::SafePointer<LibraryComponent> (this)]()
        {
            if (safe != nullptr)
                safe->startNextRestoreFolder();
        });
    }

    // Listener para registrar inmediatamente nuevas canciones descargadas de YouTube
    auto safeSelf = juce::Component::SafePointer<LibraryComponent>(this);
    YouTubeAudioDownloader::getInstance().onTrackSavedToDownloads = [safeSelf](const juce::File& file, const juce::String& /*id*/, const juce::String& /*title*/, const juce::String& /*artist*/) {
        if (safeSelf == nullptr)
            return;
        auto dlFolder = YouTubeService::getDownloadsFolder();
        safeSelf->addTrack(file, "Descargas", dlFolder.getFullPathName(), false);
        safeSelf->folderTree.updateTree(safeSelf->allTracks);
        safeSelf->filterTracks(safeSelf->searchBox.getText());
    };
    YouTubeAudioDownloader::getInstance().onTrackSavedToGenreFolder = [safeSelf](const juce::File& file, const juce::String& /*id*/, const juce::String& /*title*/, const juce::String& /*artist*/, const juce::String& genre) {
        if (safeSelf == nullptr)
            return;
        auto dlFolder = YouTubeService::getDownloadsFolder();
        const juce::String tag = genre.isNotEmpty() ? ("Descargas / AI_Radio / " + genre) : "Descargas";
        safeSelf->addTrack(file, tag, dlFolder.getFullPathName(), false);
        safeSelf->folderTree.updateTree(safeSelf->allTracks);
        safeSelf->filterTracks(safeSelf->searchBox.getText());
    };

    filteredTracks = allTracks;
    folderTree.updateTree(allTracks);
    table.updateContent();

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();

    setLibraryMode(LibraryMode::Local);

    // Polling permanente del estado de stems (badge SEP/STEMS) y de eventos
    // puntuales que marcan tableNeedsRepaint.
    startTimer(1000);
}

LibraryComponent::~LibraryComponent()
{
    YouTubeAudioDownloader::getInstance().onTrackSavedToDownloads = nullptr;
    YouTubeAudioDownloader::getInstance().onTrackSavedToGenreFolder = nullptr;
    stopTimer();
    table.getHeader().removeMouseListener(this);
    table.getHeader().removeListener(this);
    layoutSaveTimer.stopTimer();
    saveColumnLayout();

    if (automixPrepThread != nullptr)
    {
        automixPrepThread->signalThreadShouldExit();
        automixPrepThread->stopThread(3000);
        automixPrepThread.reset();
    }

    if (folderScanner != nullptr)
        folderScanner->cancelScan();

    if (bpmScanner != nullptr)
    {
        bpmScanner->clearQueue();
        bpmScanner->signalThreadShouldExit();
        bpmScanner->notify();
        bpmScanner->stopThread(2000);
        bpmScanner.reset();
    }
    LanguageManager::getInstance().removeListener(this);
}

void LibraryComponent::saveColumnLayout()
{
    auto file = AudioEngine::getSettingsFile();
    const bool existed = file.existsAsFile();
    juce::var json;
    if (existed)
        json = juce::JSON::parse(file);

    if (existed && ! json.isObject())
    {
        juce::Logger::writeToLog("DiscNativePro: settings.json invalido; no se guardo libraryColumnLayout");
        return;
    }
    if (! json.isObject())
        json = juce::var(new juce::DynamicObject());

    json.getDynamicObject()->setProperty("libraryColumnLayout", table.getHeader().toString());
    file.replaceWithText(juce::JSON::toString(json));
}

void LibraryComponent::restoreColumnLayout()
{
    auto file = AudioEngine::getSettingsFile();
    if (! file.existsAsFile())
        return;

    const auto json = juce::JSON::parse(file);
    if (! json.isObject() || ! json.hasProperty("libraryColumnLayout"))
        return;

    const auto layout = json["libraryColumnLayout"].toString();
    if (layout.isEmpty())
        return;

    auto doc = juce::XmlDocument::parse(layout);
    if (doc == nullptr || doc->getTagName() != "TABLELAYOUT")
    {
        juce::Logger::writeToLog("DiscNativePro: libraryColumnLayout descartado (formato invalido)");
        return;
    }

    // Valores de la spec §2.4 + F8, por id (1..11). El id 11 (ESTRUCTURA)
    // se muestra antes de CARGAR (id 10), así que la validación es por
    // pertenencia de ids, no por orden.
    static constexpr int limits[11][2] = {
        { 28, 55 }, { 28, 45 }, { 100, 900 }, { 80, 600 }, { 70, 500 },
        { 50, 130 }, { 48, 120 }, { 55, 130 }, { 84, 160 }, { 40, 120 },
        { 70, 140 }
    };

    bool seen[12] = {};
    int columnCount = 0;
    int visibleCount = 0;
    for (auto* col : doc->getChildIterator())
    {
        const int id = col->getIntAttribute("id");
        const int width = col->getIntAttribute("width");
        if (col->getTagName() != "COLUMN" || id < 1 || id > 11 || seen[id]
            || width < limits[id - 1][0] || width > limits[id - 1][1])
            return;
        if (col->getBoolAttribute("visible", true))
            ++visibleCount;
        seen[id] = true;
        ++columnCount;
    }
    // Layouts antiguos (10 columnas, sin F8) y nuevos (11) son válidos.
    if (columnCount != 10 && columnCount != 11)
        return;
    for (int id = 1; id <= columnCount; ++id)
        if (! seen[id])
            return;
    // Fase 10: las columnas ocultas se aceptan, pero la tabla nunca queda vacía.
    if (visibleCount == 0)
        return;

    // restoreFromString borra columnas si el string es corrupto: solo se llama
    // después de validar, y con suppressLayoutSave activo (R2).
    table.getHeader().restoreFromString(layout);
    enforceAtLeastOneVisibleColumn();
}

void LibraryComponent::showColumnChooser()
{
    auto& header = table.getHeader();
    const int visibleCount = countVisibleColumns();

    juce::PopupMenu menu;
    for (int i = 0; i < header.getNumColumns(false); ++i)
    {
        const int id = header.getColumnIdOfIndex(i, false);
        const bool isVisible = header.isColumnVisible(id);

        juce::String title = header.getColumnName(id);
        if (title.isEmpty())
            title = LanguageManager::trUtf8("ICONO", "ICON");

        // La última columna visible no se puede desmarcar.
        const bool isEnabled = ! (isVisible && visibleCount <= 1);
        menu.addItem(id, title, isEnabled, isVisible);
    }

    menu.addSeparator();
    menu.addItem(1000, LanguageManager::trUtf8("Mostrar todas", "Show all"));

    menu.showMenuAsync(juce::PopupMenu::Options(),
                       [this](int result)
                       {
                           if (result == 0)
                               return;

                           if (result == 1000)
                           {
                               auto& headerRef = table.getHeader();
                               for (int i = 0; i < headerRef.getNumColumns(false); ++i)
                                   headerRef.setColumnVisible(headerRef.getColumnIdOfIndex(i, false), true);
                               return;
                           }

                           applyColumnVisibility(result, ! table.getHeader().isColumnVisible(result));
                       });
}

void LibraryComponent::applyColumnVisibility(int columnId, bool shouldBeVisible)
{
    auto& header = table.getHeader();
    if (! shouldBeVisible && header.isColumnVisible(columnId) && countVisibleColumns() <= 1)
        return;

    header.setColumnVisible(columnId, shouldBeVisible);
}

int LibraryComponent::countVisibleColumns() const
{
    const auto& header = table.getHeader();
    int count = 0;
    for (int i = 0; i < header.getNumColumns(false); ++i)
        if (header.isColumnVisible(header.getColumnIdOfIndex(i, false)))
            ++count;
    return count;
}

void LibraryComponent::enforceAtLeastOneVisibleColumn()
{
    if (enforcingColumnVisibility)
        return;

    auto& header = table.getHeader();
    int visibleCount = 0;
    int firstVisibleId = 0;
    for (int i = 0; i < header.getNumColumns(false); ++i)
    {
        const int id = header.getColumnIdOfIndex(i, false);
        if (header.isColumnVisible(id))
        {
            if (firstVisibleId == 0)
                firstVisibleId = id;
            ++visibleCount;
        }
    }

    if (visibleCount > 0)
    {
        lastVisibleColumnId = firstVisibleId;
        return;
    }

    // El menú nativo de JUCE no pasa por applyColumnVisibility: se revierte aquí.
    enforcingColumnVisibility = true;
    header.setColumnVisible(lastVisibleColumnId > 0 ? lastVisibleColumnId : 3, true);
    enforcingColumnVisibility = false;
}

void LibraryComponent::saveColumnLayoutSoon()
{
    if (! suppressLayoutSave)
        layoutSaveTimer.startTimer(300); // D6: una escritura al soltar, no por píxel.
}

void LibraryComponent::tableColumnsResized(juce::TableHeaderComponent*)
{
    saveColumnLayoutSoon();
}

void LibraryComponent::tableColumnsChanged(juce::TableHeaderComponent*)
{
    if (suppressLayoutSave)
        return;

    enforceAtLeastOneVisibleColumn();
    table.updateContent();
    table.repaint();
    saveColumnLayoutSoon();
}
void LibraryComponent::tableSortOrderChanged(juce::TableHeaderComponent*) {}

void LibraryComponent::tableColumnDraggingChanged(juce::TableHeaderComponent*, int)
{
    // D9: el reorder por arrastre está desactivado; no hay nada que persistir.
}

int LibraryComponent::boundaryColumnFromX(int x) const
{
    const auto& header = table.getHeader();
    if (x < 0 || x >= header.getWidth())
        return -1;

    int rightEdge = 0;
    for (int i = 0; i < header.getNumColumns(true); ++i)
    {
        const int id = header.getColumnIdOfIndex(i, true);
        rightEdge += header.getColumnWidth(id);
        if (std::abs(x - rightEdge) <= 3)
            return id;
    }
    return -1;
}

void LibraryComponent::mouseMove(const juce::MouseEvent& e)
{
    // Component ya es MouseListener: estos overrides también llegan desde el
    // LibraryComponent. Solo actuar cuando el evento viene del header.
    if (e.eventComponent != &table.getHeader())
        return;

    const int col = boundaryColumnFromX(e.x);
    if (col != hoveredBoundaryColumn)
    {
        hoveredBoundaryColumn = col;
        headerLookAndFeel->setHoveredBoundaryColumn(col);
        table.getHeader().repaint();
    }
}

void LibraryComponent::mouseExit(const juce::MouseEvent& e)
{
    if (e.eventComponent != &table.getHeader())
        return;

    if (hoveredBoundaryColumn != -1)
    {
        hoveredBoundaryColumn = -1;
        headerLookAndFeel->setHoveredBoundaryColumn(-1);
        table.getHeader().repaint();
    }
}

void LibraryComponent::mouseDown(const juce::MouseEvent& e)
{
    if (e.eventComponent != &table.getHeader())
        return;

    const int col = boundaryColumnFromX(e.x);
    if (col < 0)
        return; // Cuerpo de la columna: JUCE se encarga del ordenamiento por clic.

    const double now = juce::Time::getMillisecondCounterHiRes();
    if (now - lastBoundaryClickMs <= 400.0 && std::abs(e.x - lastBoundaryClickPos.x) <= 5)
    {
        // Anchos por defecto indexados por id (1..11); el id 11 es ESTRUCTURA.
        static constexpr int defaultWidths[12] = { 0, 38, 34, 200, 140, 130, 68, 62, 76, 104, 74, 92 };
        if (col >= 1 && col <= 11)
            table.getHeader().setColumnWidth(col, defaultWidths[col]);
        lastBoundaryClickMs = 0.0; // Evita que un tercer clic cuente como doble.
        return;
    }

    lastBoundaryClickMs = now;
    lastBoundaryClickPos = { e.x, e.y };
}

void LibraryComponent::timerCallback()
{
    if (tableNeedsRepaint)
    {
        tableNeedsRepaint = false;
        table.updateContent();
        table.repaint();
        if (automixQueueView != nullptr)
            automixQueueView->updateContent();
    }
}

void LibraryComponent::updateSyncStatus(int count, bool isScanning, const juce::String& currentFolder)
{
    isFolderSyncing = isScanning;
    juce::String folderDisplay = currentSelectedFolder;
    if (currentSelectedFolder == "Todas las Pistas")
        folderDisplay = LanguageManager::trUtf8("Todas las Pistas", "All Tracks");
    else if (currentSelectedFolder == "Descargas")
        folderDisplay = LanguageManager::trUtf8("Descargas", "Downloads");

    if (isScanning)
    {
        tableHeaderTitle.setColour(juce::Label::textColourId, UiPalette::accentBright);
        juce::String status = folderDisplay + "  " + LanguageManager::trUtf8("Sincronizando: ", "Syncing: ") + juce::String(count) + " " + LanguageManager::trUtf8("Canciones...", "Tracks...");
        if (currentFolder.isNotEmpty())
            status += " (" + currentFolder + ")";
        tableHeaderTitle.setText(status, juce::dontSendNotification);
    }
    else
    {
        tableHeaderTitle.setColour(juce::Label::textColourId, juce::Colours::white);
        tableHeaderTitle.setText(folderDisplay + "  " + juce::String(count) + " " + LanguageManager::trUtf8("Canciones", "Tracks"), juce::dontSendNotification);
    }
}

void LibraryComponent::languageChanged()
{
    refreshLanguage();
}

void LibraryComponent::refreshLanguage()
{
    table.getHeader().setColumnName(3, LanguageManager::trUtf8("TÍTULO", "TITLE"));
    table.getHeader().setColumnName(4, LanguageManager::trUtf8("ARTISTA", "ARTIST"));
    table.getHeader().setColumnName(5, LanguageManager::trUtf8("ÁLBUM", "ALBUM"));
    table.getHeader().setColumnName(6, LanguageManager::trUtf8("DURACIÓN", "DURATION"));
    table.getHeader().setColumnName(9, LanguageManager::trUtf8("VALORACIÓN", "RATING"));
    table.getHeader().setColumnName(10, LanguageManager::trUtf8("COLA", "QUEUE"));
    table.getHeader().setColumnName(11, LanguageManager::trUtf8("ESTRUCTURA", "STRUCTURE"));

    addBtn.setText(LanguageManager::trUtf8("Añadir", "Add"));
    columnsBtn.setText(LanguageManager::trUtf8("COLUMNAS", "COLUMNS"));
    analyzeFolderBtn.setText(LanguageManager::trUtf8("Analizar", "Analyze"));
    searchBox.setTextToShowWhenEmpty(LanguageManager::trUtf8("Explora Mis Archivos...", "Browse My Files..."), UiPalette::textMuted);

    if (automixRunning)
    {
        startAutomixBtn.setText(LanguageManager::trUtf8("Parar", "Stop"));
        startAutomixBtn.setTooltip(LanguageManager::trUtf8("Detener AutoMix activo", "Stop active AutoMix"));
    }
    else
    {
        startAutomixBtn.setText(LanguageManager::trUtf8("Iniciar", "Start"));
        startAutomixBtn.setTooltip(LanguageManager::trUtf8("Iniciar AutoMix", "Start AutoMix"));
    }

    smartAutomixBtn.setText(smartBusy ? LanguageManager::trUtf8("IA…", "AI…")
                                      : LanguageManager::trUtf8("Ordenar", "Order"));
    recommendedAutomixBtn.setText(LanguageManager::trUtf8("Rec.", "Rec."));
    recommendedAutomixBtn.setTooltip(LanguageManager::trUtf8(
        "Ver pistas recomendadas compatibles cacheadas en tus discos",
        "View compatible recommended tracks cached on your disks"));

    if (automixGateBusy)
        queueTitle.setText(LanguageManager::trUtf8("Analizando pistas (", "Analyzing tracks (")
                               + juce::String(automixGateDone) + " / " + juce::String(automixGateTotal) + ")...",
                           juce::dontSendNotification);
    else if (automixRunning)
        queueTitle.setText(automixQueue.empty()
                               ? LanguageManager::trUtf8("AutoMix activo · agrega pistas", "AutoMix active · add tracks")
                               : (LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
                                  + juce::String((int)automixQueue.size())
                                  + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                                            (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue")),
                           juce::dontSendNotification);
    else if (automixQueue.empty())
        queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · agrega pistas", "AutoMix idle · add tracks"),
                           juce::dontSendNotification);
    else
        queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · ", "AutoMix idle · ")
                               + juce::String((int)automixQueue.size())
                               + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                                         (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue"),
                           juce::dontSendNotification);

    automixCancelGateBtn.setText(LanguageManager::trUtf8("Cancelar", "Cancel"));
    automixCancelGateBtn.setTooltip(LanguageManager::trUtf8("Cancela el análisis previo de Automix", "Cancel Automix pre-analysis"));

    railLocalBtn.setTooltip(LanguageManager::trUtf8("Biblioteca Local (Mis Archivos)", "Local Library (My Files)"));
    railUsbBtn.setTooltip(LanguageManager::trUtf8("Biblioteca USB", "USB Library"));
    railAiBtn.setTooltip(LanguageManager::trUtf8("Recomendaciones IA (AI Match)", "AI Match Recommendations"));
    railYtBtn.setTooltip(LanguageManager::trUtf8("YouTube DJ Streaming", "YouTube DJ Streaming"));
    railScBtn.setTooltip(LanguageManager::trUtf8("SoundCloud DJ Streaming", "SoundCloud DJ Streaming"));

    juce::String folderDisplay = currentSelectedFolder;
    if (currentSelectedFolder == "Todas las Pistas")
        folderDisplay = LanguageManager::trUtf8("Todas las Pistas", "All Tracks");
    else if (currentSelectedFolder == "Descargas")
        folderDisplay = LanguageManager::trUtf8("Descargas", "Downloads");
    tableHeaderTitle.setText(folderDisplay + "  " + juce::String((int)filteredTracks.size()) + " " + LanguageManager::trUtf8("Canciones", "Tracks"), juce::dontSendNotification);

    table.repaint();
    updateDownloadsEmptyState();
    repaint();
}

void LibraryComponent::importFiles()
{
    fileChooser = std::make_unique<juce::FileChooser>(
        LanguageManager::trUtf8("Seleccionar archivos de musica...", "Select music files..."),
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.mp3;*.flac;*.aiff;*.aif;*.m4a;*.ogg;*.aac");

    auto folderFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems;
    fileChooser->launchAsync(folderFlags, [this](const juce::FileChooser& fc) {
        auto results = fc.getResults();
        for (const auto& file : results)
        {
            addTrack(file, "Mis Archivos", {}, false);
        }
        folderTree.updateTree(allTracks);
        filterTracks(searchBox.getText());
    });
}

void LibraryComponent::importFolder()
{
    fileChooser = std::make_unique<juce::FileChooser>(
        LanguageManager::trUtf8("Seleccionar carpeta con musica...", "Select music folder..."),
        juce::File::getSpecialLocation(juce::File::userMusicDirectory));

    auto folderFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories;
    fileChooser->launchAsync(folderFlags, [this](const juce::FileChooser& fc) {
        auto folder = fc.getResult();
        if (folder.isDirectory())
        {
            auto saved = readLibraryFoldersSetting();
            if (! saved.contains (folder.getFullPathName()))
            {
                saved.add (folder.getFullPathName());
                saveLibraryFoldersSetting (saved);
            }
            if (searchBox.getText().isNotEmpty())
                searchBox.setText({}, juce::dontSendNotification);
            scanFolderRecursive(folder);
            folderTree.updateTree(allTracks);
            folderTree.expandFolder(folder.getFileName());
            currentSelectedFolder = folder.getFileName();
            folderTree.setSelectedFolder(currentSelectedFolder);
            filterTracks(searchBox.getText());
        }
    });
}

void LibraryComponent::scanFolderRecursive(const juce::File& folder)
{
    if (!folder.isDirectory())
        return;

    auto rootName = folder.getFileName();
    currentSelectedFolder = rootName;
    folderTree.expandFolder(rootName);
    folderTree.setSelectedFolder(currentSelectedFolder);
    restoreFolders.clear();
    if (bpmScanner != nullptr)
        bpmScanner->clearQueue();

    if (folderScanner != nullptr)
    {
        activeScanBaseTag = rootName;
        activeScanRootDir = folder;
        isFolderSyncing = true;
        updateSyncStatus((int)filteredTracks.size(), true);
        folderScanner->startScan(folder, rootName, folder);
    }
}

void LibraryComponent::startNextRestoreFolder()
{
    if (folderScanner == nullptr)
        return;

    while (! restoreFolders.isEmpty())
    {
        const auto path = restoreFolders[0];
        restoreFolders.remove (0);
        const juce::File folder (path);
        if (! folder.isDirectory())
            continue;

        activeScanBaseTag = folder.getFileName();
        activeScanRootDir = folder;
        isFolderSyncing = true;
        updateSyncStatus ((int) filteredTracks.size(), true, folder.getFileName());
        folderScanner->startScan (folder, activeScanBaseTag, folder);
        return;
    }
}

bool LibraryComponent::shouldAutoQueueBpm(const TrackItem& item) const
{
    if (automixGateBusy || currentMode != LibraryMode::Local || item.isDemo)
        return false;
    if (currentSelectedFolder == "Todas las Pistas")
        return true;
    if (currentSelectedFolder == "Descargas")
        return item.folder == "Descargas" || item.folder.startsWith("Descargas / ");
    return item.folder == currentSelectedFolder;
}

void LibraryComponent::focusScansOnActiveFolder(const juce::String& folderPath)
{
    const juce::String targetRootTag = folderPath.upToFirstOccurrenceOf(" / ", false, false);
    if (folderPath == "Descargas" || folderPath.startsWith("playlist:"))
    {
        restoreFolders.clear();
        if (isFolderSyncing && folderScanner != nullptr)
        {
            folderScanner->cancelScan();
            isFolderSyncing = false;
            updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
        }
    }
    else if (folderPath != "Todas las Pistas")
    {
        for (int i = restoreFolders.size() - 1; i >= 0; --i)
        {
            if (juce::File(restoreFolders[i]).getFileName() != targetRootTag)
                restoreFolders.remove(i);
        }

        if (isFolderSyncing && folderScanner != nullptr && folderScanner->isScanning())
        {
            if (activeScanBaseTag != targetRootTag)
            {
                folderScanner->cancelScan();
                isFolderSyncing = false;
                updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
            }
            else if (activeScanRootDir.isDirectory())
            {
                const juce::File physDir = resolvePhysicalDirFromTracks(allTracks, folderPath);
                if (physDir.isDirectory() && folderScanner->getRootToScan() != physDir)
                {
                    folderScanner->cancelScan();
                    folderScanner->startScan(physDir, activeScanBaseTag, activeScanRootDir);
                }
            }
        }
    }

    if (bpmScanner == nullptr)
        return;

    if (automixGateBusy || currentMode != LibraryMode::Local)
    {
        bpmScanner->clearQueue();
        return;
    }

    juce::StringArray plSet;
    const bool inPlaylist = folderPath.startsWith("playlist:");
    if (inPlaylist)
        plSet = PlaylistStore::getInstance().playlistPaths(folderPath.substring(9));

    std::vector<juce::File> targetFiles;
    for (const auto& t : allTracks)
    {
        if (t.isDemo || !t.file.existsAsFile())
            continue;

        bool match = false;
        if (folderPath == "Todas las Pistas")
            match = true;
        else if (folderPath == "Descargas")
            match = (t.folder == "Descargas" || t.folder.startsWith("Descargas / "));
        else if (inPlaylist)
            match = plSet.contains(t.file.getFullPathName());
        else
            match = (t.folder == folderPath);

        if (!match)
            continue;

        if (t.bpm <= 0.0 || t.beatDetectorVersion != BeatDetector::version
            || t.key == "--" || t.key.isEmpty() || t.sections.empty()
            || t.analysisVersion != TrackStructureAnalyzer::version)
        {
            targetFiles.push_back(t.file);
        }
    }

    bpmScanner->replaceQueueWithFiles(targetFiles, false);
}

void LibraryComponent::scanDownloadsFolder()
{
    auto dlFolder = YouTubeService::getDownloadsFolder();
    if (!dlFolder.exists())
        dlFolder.createDirectory();

    juce::Array<juce::File> files;
    dlFolder.findChildFiles(files, juce::File::findFiles, false, "*.wav;*.mp3;*.flac;*.aiff;*.aif;*.m4a;*.ogg;*.aac");

    for (const auto& f : files)
    {
        addTrack(f, "Descargas", dlFolder.getFullPathName(), false);
    }
}

TrackItem LibraryComponent::addTrack(const juce::File& file, const juce::String& folderTag, const juce::String& rootFolder, bool isDemo)
{
    // Fast O(1) duplicate check
    auto path = file.getFullPathName();
    if (knownTrackPaths.find(path) != knownTrackPaths.end())
    {
        for (const auto& existing : allTracks)
            if (existing.file == file)
                return existing;
        return {};
    }
    knownTrackPaths.insert(path);

    TrackItem item;
    item.file = file;
    item.folder = folderTag;
    item.rootFolderPath = rootFolder;
    item.isDemo = isDemo;
    item.id = juce::String(allTracks.size() + 1);

    // Check persistent cache first (portable volume cache -> local global cache -> hidden subfolder legacy fallback)
    CachedTrackMetadata cachedMeta;
    bool cacheHit = !isDemo && PortableCacheManager::getInstance().getTrack(file, cachedMeta);
    if (!isDemo && !cacheHit)
        cacheHit = LibraryCacheManager::getInstance().getTrack(file, cachedMeta);
    if (!isDemo && (!cacheHit || cachedMeta.bpm <= 0.0 || cachedMeta.key.isEmpty() || cachedMeta.key == "--"))
    {
        CachedTrackMetadata folderMeta;
        if (FolderCacheStore::readEntry(file, folderMeta))
        {
            if (!cacheHit)
                cachedMeta = folderMeta;
            else
            {
                if (cachedMeta.bpm <= 0.0 && folderMeta.bpm > 0.0) cachedMeta.bpm = folderMeta.bpm;
                if ((cachedMeta.key.isEmpty() || cachedMeta.key == "--") && folderMeta.key.isNotEmpty()) cachedMeta.key = folderMeta.key;
                if (cachedMeta.firstBeatOffset < 0.0 && folderMeta.firstBeatOffset >= 0.0) cachedMeta.firstBeatOffset = folderMeta.firstBeatOffset;
                if (cachedMeta.beatDetectorVersion == 0 && folderMeta.beatDetectorVersion > 0) cachedMeta.beatDetectorVersion = folderMeta.beatDetectorVersion;
                if (cachedMeta.sections.empty() && !folderMeta.sections.empty())
                {
                    cachedMeta.sections = folderMeta.sections;
                    cachedMeta.structureSignature = folderMeta.structureSignature;
                    cachedMeta.sectionsVersion = folderMeta.sectionsVersion;
                }
            }
            LibraryCacheManager::getInstance().storeTrack(file, cachedMeta, false);
            cacheHit = true;
        }
    }
    if (cacheHit)
    {
        item.title = cachedMeta.title;
        item.artist = cachedMeta.artist;
        item.album = cachedMeta.album;
        item.duration = cachedMeta.duration;
        item.bpm = cachedMeta.bpm;
        item.firstBeatOffset = cachedMeta.firstBeatOffset;
        item.beatDetectorVersion = cachedMeta.beatDetectorVersion;
        item.key = cachedMeta.key;
        item.rating = cachedMeta.rating;
        item.structureSignature = cachedMeta.structureSignature;
        item.sections = cachedMeta.sections;
        item.analysisVersion = cachedMeta.analysisVersion;
        item.introType = cachedMeta.introType;
        item.mixInSeconds = cachedMeta.mixInSeconds;
        item.mixOutSeconds = cachedMeta.mixOutSeconds;
        item.mixOutMidSeconds = cachedMeta.mixOutMidSeconds;
        item.mixOutFullSeconds = cachedMeta.mixOutFullSeconds;
        item.noMixZones = cachedMeta.noMixZones;
        item.energyProfile = cachedMeta.energyProfile;
        allTracks.push_back(item);

        const bool sectionsMissing = cachedMeta.sectionsVersion != SectionAnalyzer::version
                                  || ! validTrackSections(cachedMeta.sections, cachedMeta.duration);
        const bool structureMissing = cachedMeta.analysisVersion != TrackStructureAnalyzer::version;
        const bool beatOutdated = cachedMeta.beatDetectorVersion != BeatDetector::version;
        if ((item.bpm <= 0.0 || beatOutdated || item.key == "--" || item.key.isEmpty() || item.duration <= 0.0
             || sectionsMissing || structureMissing)
            && shouldAutoQueueBpm(item) && bpmScanner != nullptr)
            bpmScanner->queueTrack(file);
        return item;
    }

    // Try reading audio metadata and detect BPM
    bool bpmFound = false;
    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(file));
    if (reader != nullptr)
    {
        item.duration = (double)reader->lengthInSamples / reader->sampleRate;
        auto title = reader->metadataValues.getValue("title", "");
        auto artist = reader->metadataValues.getValue("artist", "");
        auto album = reader->metadataValues.getValue("album", "");

        item.title = title.isNotEmpty() ? title : file.getFileNameWithoutExtension().replaceCharacter('_', ' ');
        item.artist = artist.isNotEmpty() ? artist : "Artista Local";
        item.album = album.isNotEmpty() ? album : "Local Audio";

        item.title = DeckComponent::sanitizeTrackString(item.title);
        item.artist = DeckComponent::sanitizeTrackString(item.artist);
        item.album = DeckComponent::sanitizeTrackString(item.album);

        if (item.artist.isEmpty() || item.artist == "Artista Local" || item.artist == "Local Artist")
        {
            juce::String splitArtist, splitTitle;
            if (DeckComponent::splitArtistTitle(item.title, splitArtist, splitTitle))
            {
                item.artist = splitArtist;
                item.title = splitTitle;
            }
            else
            {
                item.title = DeckComponent::stripTrackNumberPrefix(item.title);
            }
        }

        // 1. Try reading BPM from metadata tags (ID3 TBPM, bpm, tempo)
        auto bpmStr = reader->metadataValues.getValue("bpm", "");
        if (bpmStr.isEmpty()) bpmStr = reader->metadataValues.getValue("TBPM", "");
        if (bpmStr.isEmpty()) bpmStr = reader->metadataValues.getValue("tempo", "");
        if (bpmStr.isNotEmpty())
        {
            double val = bpmStr.getDoubleValue();
            if (val >= 40.0 && val <= 250.0)
            {
                item.bpm = val;
                bpmFound = true;
            }
        }

        // 2. Try reading Key from metadata
        bool keyFound = false;
        auto keyStr = reader->metadataValues.getValue("initialkey", "");
        if (keyStr.isEmpty()) keyStr = reader->metadataValues.getValue("TKEY", "");
        if (keyStr.isEmpty()) keyStr = reader->metadataValues.getValue("key", "");
        if (keyStr.isNotEmpty())
        {
            auto formatted = KeyDetector::formatKeyString(keyStr);
            if (formatted.isNotEmpty() && formatted != "--")
            {
                item.key = formatted;
                keyFound = true;
            }
        }
        if (!keyFound)
            item.key = "--";

        // 3. If BPM or Key not in metadata, queue for asynchronous background analysis (zero UI freeze)
        if ((!bpmFound || !keyFound) && shouldAutoQueueBpm(item))
        {
            if (bpmScanner != nullptr)
                bpmScanner->queueTrack(file);
        }
    }
    else
    {
        item.title = file.getFileNameWithoutExtension().replaceCharacter('_', ' ');
        juce::String splitArtist, splitTitle;
        if (DeckComponent::splitArtistTitle(item.title, splitArtist, splitTitle))
        {
            item.artist = splitArtist;
            item.title = splitTitle;
        }
        else
        {
            item.title = DeckComponent::stripTrackNumberPrefix(item.title);
            item.artist = "Artista Local";
        }
        item.album = "Local Audio";
        item.duration = 0.0;
        item.key = "--";
    }

    if (isDemo && !bpmFound)
    {
        if (item.title.containsIgnoreCase("Latin") || item.title.containsIgnoreCase("Groove"))
        {
            item.bpm = 124.0;
            item.key = "8A / Am";
            item.album = "Club Sessions Vol. 1";
        }
        else if (item.title.containsIgnoreCase("Sunset") || item.title.containsIgnoreCase("Beach"))
        {
            item.bpm = 126.0;
            item.key = "11A / F#m";
            item.album = "Ibiza Opening 2026";
        }
        else
        {
            item.bpm = 124.0;
            item.key = "8A / Am";
        }
    }
    else if (!bpmFound)
    {
        item.bpm = 0.0;
        if (item.key.isEmpty())
            item.key = "--";
    }

    // B8/CA10: rating independiente de la validez de metadata (D4).
    item.rating = LibraryCacheManager::getInstance().getRating(file);

    // F8: sin entrada en caché tampoco hay secciones; encolar el escaneo de
    // estructura (el scanner deduplica archivos ya pendientes).
    if (shouldAutoQueueBpm(item) && bpmScanner != nullptr)
        bpmScanner->queueTrack(file);

    allTracks.push_back(item);
    return item;
}

void LibraryComponent::setLibraryMode(LibraryMode mode)
{
    currentMode = mode;
    bool isLocal  = (currentMode == LibraryMode::Local);
    bool isUsb    = (currentMode == LibraryMode::USB);
    bool isYt     = (currentMode == LibraryMode::YouTube);
    bool isAi     = (currentMode == LibraryMode::AIMatch);
    bool isSc     = (currentMode == LibraryMode::SoundCloud);

    railLocalBtn.setCustomColours(isLocal ? UiPalette::accent.withAlpha(0.2f) : juce::Colour::fromRGB(18, 20, 26),
                               UiPalette::accentBright,
                               UiPalette::accentBright,
                               isLocal ? UiPalette::accent.withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));

    railUsbBtn.setCustomColours(isUsb ? juce::Colour::fromRGB(52, 211, 153).withAlpha(0.25f) : juce::Colour::fromRGB(18, 20, 26),
                               isUsb ? juce::Colour::fromRGB(110, 231, 183) : juce::Colour::fromRGB(148, 163, 184),
                               isUsb ? juce::Colour::fromRGB(110, 231, 183) : juce::Colour::fromRGB(148, 163, 184),
                               isUsb ? juce::Colour::fromRGB(52, 211, 153).withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));

    railAiBtn.setCustomColours(isAi ? juce::Colour::fromRGB(147, 51, 234).withAlpha(0.25f) : juce::Colour::fromRGB(18, 20, 26),
                               isAi ? juce::Colour::fromRGB(192, 132, 252) : juce::Colour::fromRGB(148, 163, 184),
                               isAi ? juce::Colour::fromRGB(192, 132, 252) : juce::Colour::fromRGB(148, 163, 184),
                               isAi ? juce::Colour::fromRGB(147, 51, 234).withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));

    railYtBtn.setCustomColours(isYt ? juce::Colour::fromRGB(220, 38, 38).withAlpha(0.2f) : juce::Colour::fromRGB(18, 20, 26),
                               isYt ? juce::Colour::fromRGB(239, 68, 68) : juce::Colour::fromRGB(148, 163, 184),
                               isYt ? juce::Colour::fromRGB(239, 68, 68) : juce::Colour::fromRGB(148, 163, 184),
                               isYt ? juce::Colour::fromRGB(220, 38, 38).withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));

    railScBtn.setCustomColours(isSc ? juce::Colour::fromRGB(255, 85, 0).withAlpha(0.25f) : juce::Colour::fromRGB(18, 20, 26),
                               isSc ? juce::Colour::fromRGB(255, 120, 40) : juce::Colour::fromRGB(148, 163, 184),
                               isSc ? juce::Colour::fromRGB(255, 120, 40) : juce::Colour::fromRGB(148, 163, 184),
                                isSc ? juce::Colour::fromRGB(255, 85, 0).withAlpha(0.4f) : juce::Colour::fromRGB(30, 34, 44));

    folderTree.setVisible(isLocal);
    tableHeaderTitle.setVisible(isLocal);
    searchBox.setVisible(isLocal);
    addBtn.setVisible(isLocal);
    columnsBtn.setVisible(isLocal);
    analyzeFolderBtn.setVisible(isLocal);
    table.setVisible(isLocal);
    // El panel Automix está disponible en Local, USB y YouTube (visibilidad
    // centralizada, incluye el estado oculto y la pestaña).
    updateAutomixPanelWidgets();

    updateDownloadsEmptyState();

    if (usbView != nullptr)
    {
        usbView->setVisible(isUsb);
        if (isUsb)
            usbView->refreshDrives();
    }

    if (youtubeView != nullptr)
    {
        youtubeView->setVisible(isYt);
        if (isYt)
        {
            youtubeView->updateApiStatus();
            // P78: al entrar a YouTube, foco en el buscador para tipear sin mouse.
            youtubeView->focusSearchBox();
        }
    }

    if (aiMatchView != nullptr)
    {
        aiMatchView->setVisible(isAi);
        if (isAi)
            aiMatchView->setLocalLibraryTracks(allLocalCandidateTracks());
    }

    if (soundcloudView != nullptr)
    {
        soundcloudView->setVisible(isSc);
    }

    if (!isLocal)
    {
        restoreFolders.clear();
        if (isFolderSyncing && folderScanner != nullptr)
        {
            folderScanner->cancelScan();
            isFolderSyncing = false;
            updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
        }
        if (bpmScanner != nullptr)
            bpmScanner->clearQueue();
    }
    else
    {
        focusScansOnActiveFolder(currentSelectedFolder);
    }

    resized();
    repaint();
}

void LibraryComponent::refocusYouTubeSearch()
{
    if (youtubeView != nullptr)
        youtubeView->focusSearchBox();
}

void LibraryComponent::updateActiveTrackContext(const CurrentTrackContext& ctx)
{
    if (aiMatchView != nullptr)
    {
        CurrentTrackContext enriched = ctx;
        if (enriched.folder.isEmpty() && enriched.title.isNotEmpty())
        {
            for (const auto& t : allTracks)
            {
                if (AIService::matchesLocalTrack(t.title, t.artist, t.file, enriched.title, enriched.artist))
                {
                    enriched.folder = t.folder;
                    break;
                }
            }
        }
        aiMatchView->updateActiveTrack(enriched);
    }
    if (youtubeView != nullptr)
        youtubeView->setActiveTrackContext(ctx);
}

void LibraryComponent::filterTracks(const juce::String& query)
{
    filteredTracks.clear();
    auto q = query.trim().toLowerCase();

    const bool inPlaylistView = isPlaylistView();
    juce::StringArray plOrder;
    juce::StringArray plSet;
    if (inPlaylistView)
    {
        plOrder = PlaylistStore::getInstance().playlistPaths(currentPlaylistId());
        for (const auto& p : plOrder)
            plSet.add(p);
    }

    for (const auto& t : allTracks)
    {
        // 1. Check folder matching
        bool matchesFolder = false;
        if (currentSelectedFolder == "Todas las Pistas")
        {
            matchesFolder = true;
        }
        else if (currentSelectedFolder == "Descargas")
        {
            matchesFolder = (t.folder == "Descargas" || t.folder.startsWith("Descargas / "));
        }
        else if (inPlaylistView)
        {
            matchesFolder = plSet.contains(t.file.getFullPathName());
        }
        else
        {
            // Solo pistas directamente en la carpeta seleccionada; si hay búsqueda activa,
            // buscar también dentro de sus subcarpetas.
            matchesFolder = (t.folder == currentSelectedFolder)
                         || (q.isNotEmpty() && t.folder.startsWith(currentSelectedFolder + " / "));
        }

        if (!matchesFolder)
            continue;

        // 2. Check search query matching
        if (q.isNotEmpty())
        {
            if (!t.title.toLowerCase().contains(q) &&
                !t.artist.toLowerCase().contains(q) &&
                !t.album.toLowerCase().contains(q))
            {
                continue;
            }
        }

        filteredTracks.push_back(t);
    }

    // P17: en una playlist el orden es el manual del store, no el sorting de columnas
    if (inPlaylistView)
    {
        std::vector<TrackItem> ordered;
        ordered.reserve(filteredTracks.size());
        for (const auto& p : plOrder)
        {
            for (const auto& t : filteredTracks)
            {
                if (t.file.getFullPathName() == p)
                {
                    ordered.push_back(t);
                    break;
                }
            }
        }
        filteredTracks.swap(ordered);
    }
    else
    {
        applySorting();
    }

    // Update table header title
    juce::String folderDisplay = currentSelectedFolder;
    if (currentSelectedFolder == "Todas las Pistas")
        folderDisplay = LanguageManager::trUtf8("Todas las Pistas", "All Tracks");
    else if (currentSelectedFolder == "Descargas")
        folderDisplay = LanguageManager::trUtf8("Descargas", "Downloads");
    else if (inPlaylistView)
    {
        folderDisplay.clear();
        for (const auto& pl : PlaylistStore::getInstance().getPlaylists())
        {
            if (pl.id == currentPlaylistId())
            {
                folderDisplay = pl.name;
                break;
            }
        }
    }
    tableHeaderTitle.setText(folderDisplay + "  " + juce::String((int)filteredTracks.size()) + " " + LanguageManager::trUtf8("Canciones", "Tracks"), juce::dontSendNotification);

    table.updateContent();
    table.repaint();
    updateDownloadsEmptyState();
}

void LibraryComponent::updateDownloadsEmptyState()
{
    if (downloadsEmptyOverlay == nullptr)
        return;

    bool shouldShow = (currentMode == LibraryMode::Local &&
                       currentSelectedFolder == "Descargas" &&
                       filteredTracks.empty());

    if (shouldShow)
    {
        downloadsEmptyOverlay->updateState(YouTubeService::isSaveDownloadsEnabled());
        downloadsEmptyOverlay->setVisible(true);
        downloadsEmptyOverlay->toFront(false);
    }
    else
    {
        downloadsEmptyOverlay->setVisible(false);
    }
}

void LibraryComponent::unsyncFolder(const juce::String& folderPath)
{
    if (folderPath == "Descargas" || folderPath == "Todas las Pistas")
        return;

    allTracks.erase(std::remove_if(allTracks.begin(), allTracks.end(), [&](const TrackItem& t) {
        return t.folder == folderPath ||
               t.folder.startsWith(folderPath + " / ") ||
               t.rootFolderPath == folderPath;
    }), allTracks.end());

    if (currentSelectedFolder == folderPath || currentSelectedFolder.startsWith(folderPath + " / "))
    {
        currentSelectedFolder = "Todas las Pistas";
        folderTree.setSelectedFolder("Todas las Pistas");
    }

    folderTree.updateTree(allTracks);
    filterTracks(searchBox.getText());
}

void LibraryComponent::saveTreeWidthSetting()
{
    writeFolderTreeWidthSetting(folderTreeWidth);
}

int LibraryComponent::getNumRows()
{
    return static_cast<int>(filteredTracks.size());
}

void LibraryComponent::paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height, bool rowIsSelected)
{
    if (rowIsSelected)
    {
        // Doble codificación visual: fondo elevado + barra lateral + borde 2px
        g.fillAll(UiPalette::bgElevated);
        g.setColour(UiPalette::deck1Bright);
        g.fillRect(0, 0, 4, height);
        g.setColour(UiPalette::deck1Bright.withAlpha(0.70f));
        g.drawRect(0, 0, width, height, 2);
    }
    else if (rowNumber == 0 || rowNumber == 1)
    {
        // Deck 1 / Deck 2 active rows have subtle highlight
        g.fillAll(juce::Colour::fromRGB(20, 24, 34).withAlpha(0.6f));
    }
    else if (rowNumber % 2 == 1)
    {
        g.fillAll(UiPalette::bgPanel);
    }
    else
    {
        g.fillAll(UiPalette::bgBase);
    }

    // P17: línea de inserción durante el drag de reordenación en playlists
    if (isPlaylistView() && rowNumber == playlistDropRow)
    {
        g.setColour(UiPalette::aiVioletBright);
        g.fillRect(0, 0, width, 2);
    }
}

void LibraryComponent::paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool rowIsSelected)
{
    PERF_SCOPE(PerfMetricId::LibraryTablePaint);
    if (rowNumber < 0 || rowNumber >= (int)filteredTracks.size())
        return;

    const auto& track = filteredTracks[static_cast<size_t>(rowNumber)];
    auto cellBounds = juce::Rectangle<int>(0, 0, width, height).reduced(4, 2);

    g.setFont(juce::FontOptions(UiScale::px(12.0f)));

    switch (columnId)
    {
        case 1: // # or Playing Speaker
        {
            if (rowNumber == 0 || rowNumber == 1)
            {
                auto iconCol = (rowNumber == 0) ? UiPalette::deck1Bright : UiPalette::deck2Bright;
                g.setColour(iconCol);

                float cx = cellBounds.toFloat().getCentreX();
                float cy = cellBounds.toFloat().getCentreY();

                juce::Path speaker;
                speaker.startNewSubPath(cx - 5.5f, cy - 2.5f);
                speaker.lineTo(cx - 2.5f, cy - 2.5f);
                speaker.lineTo(cx + 1.5f, cy - 5.5f);
                speaker.lineTo(cx + 1.5f, cy + 5.5f);
                speaker.lineTo(cx - 2.5f, cy + 2.5f);
                speaker.lineTo(cx - 5.5f, cy + 2.5f);
                speaker.closeSubPath();
                g.fillPath(speaker);

                juce::Path wave1;
                wave1.addCentredArc(cx + 1.0f, cy, 4.5f, 4.5f, 0.0f, -0.6f, 0.6f, true);
                g.strokePath(wave1, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

                juce::Path wave2;
                wave2.addCentredArc(cx + 1.0f, cy, 7.5f, 7.5f, 0.0f, -0.7f, 0.7f, true);
                g.strokePath(wave2, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            }
            else
            {
                g.setColour(UiPalette::textSecondary);
                g.setFont(juce::FontOptions(UiScale::px(11.5f)));
                g.drawText(juce::String(rowNumber + 1), cellBounds, juce::Justification::centred, false);
            }
            break;
        }

        case 2: // Album Cover Art Thumbnail
        {
            auto thumb = cellBounds.reduced(3, 4);
            auto cover = CoverArtGenerator::getCoverForTrack(track.title, 128);

            juce::Path p;
            p.addRoundedRectangle(thumb.toFloat(), 3.0f);
            juce::Graphics::ScopedSaveState state(g);
            g.reduceClipRegion(p);
            g.setOpacity(1.0f);
            g.drawImage(cover, thumb.toFloat(), juce::RectanglePlacement::fillDestination);
            g.setColour(UiPalette::borderStrong);
            g.drawRoundedRectangle(thumb.toFloat(), 3.0f, 1.0f);
            break;
        }

        case 3: // Título
        {
            g.setColour(UiPalette::textPrimary);
            g.setFont(juce::FontOptions(UiScale::px(14.0f), juce::Font::bold));
            g.drawText(track.title, cellBounds, juce::Justification::centredLeft, true);
            break;
        }

        case 4: // Artista
            g.setColour(rowIsSelected ? UiPalette::textPrimary : UiPalette::textSecondary);
            g.setFont(juce::FontOptions(UiScale::px(12.0f)));
            g.drawText(TimeFormat::sanitizeDisplayArtist(track.artist, track.title), cellBounds, juce::Justification::centredLeft, true);
            break;

        case 5: // Álbum
            g.setColour(UiPalette::textSecondary);
            g.setFont(juce::FontOptions(UiScale::px(12.0f)));
            g.drawText(track.album, cellBounds, juce::Justification::centredLeft, true);
            break;

        case 6: // Duración
            g.setColour(UiPalette::textSecondary);
            g.setFont(juce::FontOptions(UiScale::px(12.5f)));
            g.drawText(formatDuration(track.duration), cellBounds, juce::Justification::centred, false);
            break;

        case 7: // BPM
            g.setColour(UiPalette::textPrimary);
            g.setFont(juce::FontOptions(UiScale::px(15.0f), juce::Font::bold));
            g.drawText(formatBpm(track.bpm), cellBounds, juce::Justification::centred, false);
            break;

        case 8: // Key
        {
            auto pill = cellBounds.reduced(3, 6).toFloat();
            auto keyCol = KeyDetector::getCamelotColour(track.key);
            g.setColour(keyCol.withAlpha(0.16f));
            g.fillRoundedRectangle(pill, 3.0f);
            g.setColour(keyCol.withAlpha(0.40f));
            g.drawRoundedRectangle(pill, 3.0f, 1.0f);

            g.setColour(keyCol.brighter(0.25f));
            g.setFont(juce::FontOptions(10.5f, juce::Font::bold));
            juce::String dispKey = KeyDetector::formatKeyString(track.key);
            g.drawText(dispKey, pill, juce::Justification::centred, false);
            break;
        }

        case 11: // F8: icono de estructura (un guion por sección, color por tipo)
        {
            if (track.sections.empty())
            {
                g.setColour(juce::Colour::fromRGB(80, 86, 100));
                g.setFont(juce::FontOptions(11.0f));
                g.drawText("--", cellBounds, juce::Justification::centred, false);
                break;
            }
            const double total = track.sections.back().endSec - track.sections.front().startSec;
            if (total <= 0.0)
                break;
            auto strip = cellBounds.toFloat().reduced(2.0f, 0.0f);
            strip = strip.withSizeKeepingCentre(strip.getWidth(), 9.0f);
            float x = strip.getX();
            for (size_t i = 0; i < track.sections.size(); ++i)
            {
                const auto& section = track.sections[i];
                const float fraction = (float) ((section.endSec - section.startSec) / total);
                const float w = (i + 1 == track.sections.size())
                                    ? std::max(1.5f, strip.getRight() - x)
                                    : std::max(1.5f, strip.getWidth() * fraction - 1.0f);
                g.setColour(sectionColour(section.type).withAlpha(0.85f));
                g.fillRoundedRectangle(x, strip.getY(), w, strip.getHeight(), 1.5f);
                x += w + 1.0f;
                if (x >= strip.getRight())
                    break;
            }
            break;
        }

        default:
            break;
    }
}

juce::Component* LibraryComponent::refreshComponentForCell(int rowNumber, int columnId, bool /*isRowSelected*/, juce::Component* existingComponentToUpdate)
{
    if (columnId == 9) // Column 9: VALORACIÓN (5 estrellas)
    {
        if (rowNumber < 0 || rowNumber >= (int)filteredTracks.size())
            return nullptr;

        const auto& track = filteredTracks[static_cast<size_t>(rowNumber)];
        auto* comp = static_cast<StarRatingComponent*>(existingComponentToUpdate);
        if (comp == nullptr)
        {
            comp = new StarRatingComponent(track.file.getFullPathName(), track.rating,
                [this](const juce::String& path, int newRating)
                {
                    // Resolución por ruta, nunca por índice (D8).
                    for (auto& t : allTracks)
                        if (t.file.getFullPathName() == path)
                            t.rating = newRating;
                    for (auto& t : filteredTracks)
                        if (t.file.getFullPathName() == path)
                            t.rating = newRating;

                    LibraryCacheManager::getInstance().updateRating(juce::File(path), newRating);

                    table.updateContent();
                    table.repaint();
                });

            comp->onPopupMenu = [this](const juce::String& path)
            {
                for (int i = 0; i < (int)filteredTracks.size(); ++i)
                {
                    if (filteredTracks[static_cast<size_t>(i)].file.getFullPathName() == path)
                    {
                        showTrackContextMenu(i);
                        return;
                    }
                }
            };
        }
        else
        {
            // La celda se recicla al ordenar/filtrar: actualizar ruta y rating juntos (D8/CA6).
            comp->setTrack(track.file.getFullPathName(), track.rating);
        }
        return comp;
    }

    if (columnId == 10) // Column 10: COLA
    {
        if (rowNumber < 0 || rowNumber >= (int)filteredTracks.size())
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

        const auto& track = filteredTracks[static_cast<size_t>(rowNumber)];
        const juce::String trackKey = track.file.getFullPathName();
        const auto now = juce::Time::getMillisecondCounter();
        auto it = recentlyAddedAutomixUntilMs.find(trackKey);
        const bool showRecent = (it != recentlyAddedAutomixUntilMs.end()
                                 && static_cast<juce::int32>(it->second - now) > 0);
        if (it != recentlyAddedAutomixUntilMs.end() && !showRecent)
            recentlyAddedAutomixUntilMs.erase(it);

        const bool inQueue = showRecent || isFileInAutomixQueue(track.file);

        // P88: reasignar siempre el callback con la fila ACTUAL (celdas recicladas).
        comp->configure(
            trackKey,
            inQueue ? AiMixCellButton::VisualState::Added : AiMixCellButton::VisualState::Idle,
            [this, rowNumber, comp]() {
                if (rowNumber >= 0 && rowNumber < (int)filteredTracks.size())
                {
                    const auto& currentTrack = filteredTracks[static_cast<size_t>(rowNumber)];
                    addToAutomixQueue({ currentTrack });
                    recentlyAddedAutomixUntilMs[currentTrack.file.getFullPathName()]
                        = juce::Time::getMillisecondCounter() + 800u;
                    if (comp != nullptr)
                        comp->setTemporaryAddedFeedback();
                }
            });
        return comp;
    }

    delete existingComponentToUpdate;
    return nullptr;
}

void LibraryComponent::cellDoubleClicked(int rowNumber, int /*columnId*/, const juce::MouseEvent&)
{
    if (rowNumber >= 0 && rowNumber < (int)filteredTracks.size() && onLoadTrack)
    {
        const int targetDeck = resolveIdleDeck ? resolveIdleDeck() : 0;
        onLoadTrack(targetDeck, filteredTracks[static_cast<size_t>(rowNumber)].file);
    }
}

void LibraryComponent::cellClicked(int rowNumber, int /*columnId*/, const juce::MouseEvent& e)
{
    if (!e.mods.isPopupMenu())
        return;
    if (rowNumber < 0 || rowNumber >= (int)filteredTracks.size())
        return;
    showTrackContextMenu(rowNumber);
}

void LibraryComponent::refreshPlaylists()
{
    std::vector<PlaylistRowInfo> infos;
    for (const auto& pl : PlaylistStore::getInstance().getPlaylists())
    {
        PlaylistRowInfo info;
        info.id = pl.id;
        info.name = pl.name;
        info.trackCount = (int) pl.paths.size();
        infos.push_back(std::move(info));
    }
    folderTree.setPlaylists(infos);
}

void LibraryComponent::showPlaylistNameDialog(const juce::String& title, const juce::String& initialName,
                                              const std::function<void(const juce::String&)>& onAccepted)
{
    auto* alert = new juce::AlertWindow(title, {}, juce::MessageBoxIconType::NoIcon, this);
    alert->addTextEditor("plname", initialName, LanguageManager::trUtf8("Nombre", "Name"));
    alert->addButton(LanguageManager::trUtf8("Guardar", "Save"), 1,
                     juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton(LanguageManager::trUtf8("Cancelar", "Cancel"), 0,
                     juce::KeyPress(juce::KeyPress::escapeKey));
    if (auto* editor = alert->getTextEditor("plname"))
        editor->grabKeyboardFocus();

    alert->enterModalState(true,
        juce::ModalCallbackFunction::create(
            [safe = juce::Component::SafePointer<LibraryComponent>(this), alert, onAccepted](int result) {
                if (safe == nullptr || result != 1)
                    return;
                auto name = alert->getTextEditorContents("plname").trim();
                if (name.isNotEmpty() && onAccepted)
                    onAccepted(name);
            }),
        true);
}

void LibraryComponent::showTrackContextMenu(int rowNumber)
{
    // El menú aplica a la selección; si la fila clicada no está en ella,
    // la selección pasa a ser esa fila.
    if (!table.isRowSelected(rowNumber))
    {
        table.deselectAllRows();
        table.selectRow(rowNumber);
    }

    std::vector<TrackItem> tracks;
    auto sel = table.getSelectedRows();
    for (int i = 0; i < sel.size(); ++i)
    {
        int r = sel[i];
        if (r >= 0 && r < (int)filteredTracks.size())
            tracks.push_back(filteredTracks[static_cast<size_t>(r)]);
    }
    if (tracks.empty())
        return;

    const bool inPlaylistView = isPlaylistView();
    const auto& store = PlaylistStore::getInstance();
    auto playlists = store.getPlaylists();

    enum { idLoadDeck1 = 5, idLoadDeck2 = 6, idAddAutomix = 7, idEditGrid = 3, idRemove = 1, idNew = 2, idDeleteFile = 4, idFirstPlaylist = 100 };

    juce::PopupMenu m;
    m.addItem(idLoadDeck1,
              LanguageManager::trUtf8("Cargar en Bandeja 1", "Load on Deck 1"),
              true, false);
    m.addItem(idLoadDeck2,
              LanguageManager::trUtf8("Cargar en Bandeja 2", "Load on Deck 2"),
              true, false);
    m.addItem(idAddAutomix,
              LanguageManager::trUtf8("Añadir a AutoMix", "Add to AutoMix"),
              true, false);
    m.addSeparator();
    // P45 (Notion #21): edición de BPM/beat grid estilo Virtual DJ — aplica
    // sobre la fila clicada (editor mono-pista), sin cargar la bandeja.
    m.addItem(idEditGrid,
              LanguageManager::trUtf8("Editar BPM / beat grid", "Edit BPM / beat grid"),
              true, false);
    if (inPlaylistView)
        m.addItem(idRemove,
                  LanguageManager::trUtf8("Quitar de esta playlist", "Remove from this playlist"),
                  true, false);

    // P80: borrar los archivos reales de la biblioteca/descargas del disco.
    // filteredTracks no incluye la caché temporal de YouTube.
    m.addSeparator();
    m.addItem(idDeleteFile,
              LanguageManager::trUtf8("Eliminar archivo del disco", "Delete file from disk"),
              true, false);

    juce::PopupMenu plMenu;
    std::map<int, juce::String> itemToPlaylist;
    int nextId = idFirstPlaylist;
    for (const auto& pl : playlists)
    {
        if (inPlaylistView && pl.id == currentPlaylistId())
            continue;
        plMenu.addItem(nextId, pl.name, true, false);
        itemToPlaylist[nextId] = pl.id;
        ++nextId;
    }
    plMenu.addSeparator();
    plMenu.addItem(idNew, LanguageManager::trUtf8("Nueva playlist…", "New playlist…"), true, false);
    m.addSubMenu(LanguageManager::trUtf8("Añadir a playlist", "Add to playlist"), plMenu);

    m.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this).withMousePosition(),
        [this, inPlaylistView, itemToPlaylist, tracks, clickedFile = filteredTracks[static_cast<size_t>(rowNumber)].file](int result) {
            if ((result == idLoadDeck1 || result == idLoadDeck2) && onLoadTrack)
            {
                onLoadTrack(result == idLoadDeck1 ? 0 : 1, clickedFile);
                return;
            }
            if (result == idAddAutomix)
            {
                addToAutomixQueue(tracks);
                return;
            }
            // P45 (Notion #21): editar BPM/beat grid de la fila clicada.
            if (result == idEditGrid && onEditTrackGrid)
            {
                onEditTrackGrid(clickedFile);
                return;
            }

            if (result == idDeleteFile)
            {
                // Sin confirmación: el usuario lo eligió explícitamente en el menú.
                for (const auto& t : tracks)
                {
                    const auto path = t.file.getFullPathName();
                    t.file.deleteFile();
                    knownTrackPaths.erase(path);
                    allTracks.erase(std::remove_if(allTracks.begin(), allTracks.end(),
                        [&path](const TrackItem& a) { return a.file.getFullPathName() == path; }),
                        allTracks.end());
                }
                // La misma pista puede estar en varias playlists: quitarla de todas.
                auto& plStoreDel = PlaylistStore::getInstance();
                for (const auto& pl : plStoreDel.getPlaylists())
                    for (const auto& t : tracks)
                        plStoreDel.removeTrack(pl.id, t.file.getFullPathName());
                table.deselectAllRows();
                folderTree.updateTree(allTracks);
                refreshPlaylists();
                filterTracks(searchBox.getText());
                repaint();
                return;
            }

            auto& plStore = PlaylistStore::getInstance();

            if (result == idRemove && inPlaylistView)
            {
                auto plId = currentPlaylistId();
                for (const auto& t : tracks)
                    plStore.removeTrack(plId, t.file.getFullPathName());
                refreshPlaylists();
                filterTracks(searchBox.getText());
                return;
            }

            if (result == idNew)
            {
                showPlaylistNameDialog(LanguageManager::trUtf8("Nueva playlist", "New playlist"), {},
                    [this, tracks](const juce::String& name) {
                        auto& plStore2 = PlaylistStore::getInstance();
                        if (!plStore2.createPlaylist(name))
                            return;
                        auto plList = plStore2.getPlaylists();
                        juce::String newId;
                        for (const auto& pl : plList)
                        {
                            if (pl.name.equalsIgnoreCase(name))
                            {
                                newId = pl.id;
                                break;
                            }
                        }
                        if (newId.isNotEmpty())
                        {
                            for (const auto& t : tracks)
                                PlaylistStore::getInstance().addTrack(newId, t.file.getFullPathName());
                        }
                        refreshPlaylists();
                    });
                return;
            }

            auto itPl = itemToPlaylist.find(result);
            if (itPl != itemToPlaylist.end())
            {
                for (const auto& t : tracks)
                    plStore.addTrack(itPl->second, t.file.getFullPathName());
                refreshPlaylists();
                if (isPlaylistView() && currentPlaylistId() == itPl->second)
                    filterTracks(searchBox.getText());
            }
        });
}

juce::var LibraryComponent::getDragSourceDescription(const juce::SparseSet<int>& currentlySelectedRows)
{
    juce::StringArray paths;
    for (int i = 0; i < currentlySelectedRows.size(); ++i)
    {
        int row = currentlySelectedRows[i];
        if (row >= 0 && row < (int)filteredTracks.size())
            paths.add(filteredTracks[static_cast<size_t>(row)].file.getFullPathName());
    }
    if (paths.isEmpty()) return {};
    return paths.joinIntoString("\n");
}

void LibraryComponent::sortOrderChanged(int newSortColumnId, bool isForwards)
{
    currentSortColumnId = newSortColumnId;
    currentSortForwards = isForwards;
    applySorting();
    table.updateContent();
    table.repaint();
}

static int parseCamelotOrder(const juce::String& key)
{
    auto k = key.trim().toUpperCase();
    if (k.isEmpty() || k == "--") return 999;
    int num = k.getIntValue();
    bool isB = k.endsWith("B");
    return (num * 2) + (isB ? 1 : 0);
}

void LibraryComponent::applySorting()
{
    if (currentSortColumnId <= 0 || filteredTracks.empty())
        return;

    std::stable_sort(filteredTracks.begin(), filteredTracks.end(), [this](const TrackItem& a, const TrackItem& b) {
        int res = 0;
        switch (currentSortColumnId)
        {
            case 3: // TÍTULO
                res = a.title.compareNatural(b.title);
                break;
            case 4: // ARTISTA
                res = a.artist.compareNatural(b.artist);
                break;
            case 5: // ÁLBUM
                res = a.album.compareNatural(b.album);
                break;
            case 6: // DURACIÓN
                if (a.duration < b.duration) res = -1;
                else if (a.duration > b.duration) res = 1;
                break;
            case 7: // BPM
                if (a.bpm < b.bpm) res = -1;
                else if (a.bpm > b.bpm) res = 1;
                break;
            case 8: // KEY
            {
                int orderA = parseCamelotOrder(a.key);
                int orderB = parseCamelotOrder(b.key);
                if (orderA < orderB) res = -1;
                else if (orderA > orderB) res = 1;
                else res = a.key.compareNatural(b.key);
                break;
            }
            case 9: // VALORACIÓN
                if (a.rating < b.rating) res = -1;
                else if (a.rating > b.rating) res = 1;
                break;
            case 11: // F8: ESTRUCTURA (firma normalizada; sin secciones al final)
                if (a.structureSignature != b.structureSignature)
                {
                    if (a.structureSignature.isEmpty()) res = 1;
                    else if (b.structureSignature.isEmpty()) res = -1;
                    else res = a.structureSignature.compareNatural(b.structureSignature);
                }
                else
                {
                    res = a.title.compareNatural(b.title);
                }
                break;
            default:
                break;
        }
        return currentSortForwards ? (res < 0) : (res > 0);
    });
}

void LibraryComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    // Dark Library base background #0c0d12
    g.fillAll(UiPalette::bgBase);

    // Top border separating Decks/Mixer from Library
    g.setColour(UiPalette::borderSubtle);
    g.drawHorizontalLine(0, 0.0f, bounds.getWidth());

    // Panel vertical dividers
    g.drawVerticalLine(42, 0.0f, bounds.getHeight());  // after icon rail

    const int curFolderW = juce::roundToInt(folderAnim.value);
    if (currentMode == LibraryMode::Local && curFolderW > 2)
        g.drawVerticalLine(42 + curFolderW, 0.0f, bounds.getHeight());

    const int curAutomixW = juce::roundToInt(automixAnim.value);
    if (automixPanelVisible() && curAutomixW > 2)
    {
        const auto ax = static_cast<float>(getWidth() - curAutomixW);
        const auto panelCard = juce::Rectangle<float>(ax + 2.0f, 3.0f,
                                                      static_cast<float>(curAutomixW) - 5.0f,
                                                      bounds.getHeight() - 6.0f);
        g.setColour(UiPalette::hwCardBg);
        g.fillRoundedRectangle(panelCard, 5.0f);
        g.setColour(UiPalette::hwCardBorder);
        g.drawRoundedRectangle(panelCard, 5.0f, 1.0f);
        g.setColour(automixRunning ? UiPalette::hwActiveBorder.withAlpha(0.75f)
                                   : UiPalette::hwKeyBorder.withAlpha(0.85f));
        g.fillRoundedRectangle(panelCard.getX() + 6.0f, panelCard.getY() + 1.0f,
                               panelCard.getWidth() - 12.0f, 2.0f, 1.0f);
        g.setColour(UiPalette::borderSubtle);
        g.drawVerticalLine(getWidth() - curAutomixW, 0.0f, bounds.getHeight());
    }
}

// P91: layout compartido del panel Automix (cabecera izquierda alineada con Mis Archivos y 1 fila de 3 botones).
void LibraryComponent::layoutAutomixPanel(juce::Rectangle<int> panelArea)
{
    if (panelArea.getWidth() < 40)
        return;
    auto automixArea = panelArea.reduced(8, 6);
    const int hdrH = (activeProfile == ResponsiveProfile::Compact)
                         ? juce::jmax(34, UiScale::ipx(34))
                         : juce::jmax(28, UiScale::ipx(30));
    automixHeader.setBounds(automixArea.removeFromTop(hdrH));
    automixArea.removeFromTop(4);

    // 3 botones en UNA sola fila compacta (28-30 px): [Iniciar] · [Ordenar] · [Rec.]
    const int minBtn = (activeProfile == ResponsiveProfile::Compact) ? 34 : 28;
    const int btnH = juce::jmax(minBtn, UiScale::ipx(28));
    auto btnRow = automixArea.removeFromTop(btnH);
    const int btnGap = 4;
    const int thirdW = std::max(10, (btnRow.getWidth() - btnGap * 2) / 3);
    startAutomixBtn.setBounds(btnRow.removeFromLeft(thirdW));
    btnRow.removeFromLeft(btnGap);
    smartAutomixBtn.setBounds(btnRow.removeFromLeft(thirdW));
    btnRow.removeFromLeft(btnGap);
    recommendedAutomixBtn.setBounds(btnRow);

    automixArea.removeFromTop(4);
    auto queueRow = automixArea.removeFromTop(UiScale::ipx(16));
    if (automixCancelGateBtn.isVisible())
    {
        queueTitle.setBounds(queueRow.removeFromLeft(queueRow.getWidth() - 62));
        automixCancelGateBtn.setBounds(queueRow.reduced(1, 0));
    }
    else if (clearQueueBtn.isVisible())
    {
        queueTitle.setBounds(queueRow.removeFromLeft(queueRow.getWidth() - 22));
        clearQueueBtn.setBounds(queueRow.reduced(2, 0));
    }
    else
    {
        queueTitle.setBounds(queueRow);
    }
    automixArea.removeFromTop(5);
    automixDropArea = automixArea.toFloat();
    if (automixQueueView != nullptr)
        automixQueueView->setBounds(automixArea);
}

// P92: visibilidad centralizada de los widgets del panel Automix (incluye el
// estado oculto y el icono de la pestaña).
void LibraryComponent::updateAutomixPanelWidgets()
{
    const bool show = automixPanelVisible() && !automixPanelHidden;
    const bool busy = smartBusy || automixGateBusy;
    int anchoredCount = 0;
    if (automixRunning)
    {
        const int total = static_cast<int>(automixQueue.size());
        if (automixPlayingIndex >= 0 && automixPlayingIndex < total)
            ++anchoredCount;
        if (automixNextIndex >= 0 && automixNextIndex < total && automixNextIndex != automixPlayingIndex)
            ++anchoredCount;
    }
    const int pendingCount = std::max(0, static_cast<int>(automixQueue.size()) - anchoredCount);
    const bool canSort = !busy && pendingCount >= 2;

    automixHeader.setVisible(show);
    startAutomixBtn.setVisible(show);
    smartAutomixBtn.setVisible(show);
    recommendedAutomixBtn.setVisible(show);
    startAutomixBtn.setEnabled(!busy);
    smartAutomixBtn.setEnabled(canSort);
    smartAutomixBtn.setTooltip(canSort
        ? LanguageManager::trUtf8("Ordenar cola por ritmo y tonalidad",
                                  "Sort queue by tempo and key")
        : LanguageManager::trUtf8("Agrega al menos 2 pistas pendientes para ordenar",
                                  "Add at least 2 pending tracks to sort"));
    recommendedAutomixBtn.setEnabled(!busy);
    queueTitle.setVisible(show);
    const bool wantCancelBtn = show && automixGateBusy;
    const bool wantClearBtn = show && !automixGateBusy && !automixQueue.empty() && !automixRunning;
    const bool rowLayoutChanged = (automixCancelGateBtn.isVisible() != wantCancelBtn)
                               || (clearQueueBtn.isVisible() != wantClearBtn);
    automixCancelGateBtn.setVisible(wantCancelBtn);
    clearQueueBtn.setVisible(wantClearBtn);
    if (automixQueueView != nullptr)
        automixQueueView->setVisible(show);

    const bool showFolder = (currentMode == LibraryMode::Local) && !folderPanelHidden;
    folderTree.setVisible(showFolder || folderAnim.value > 2.0f);
    folderToggleBtn.setVisible(currentMode == LibraryMode::Local);
    folderToggleBtn.setIcon(folderPanelHidden ? LucideIcons::IconType::ChevronRight
                                              : LucideIcons::IconType::ChevronLeft, 12.0f);

    automixToggleBtn.setVisible(automixPanelVisible());
    automixToggleBtn.setIcon(automixPanelHidden ? LucideIcons::IconType::ChevronLeft
                                                : LucideIcons::IconType::ChevronRight, 12.0f);
    automixEdgeGrip.setVisible(automixPanelVisible());
    if (rowLayoutChanged)
        resized();
    repaint();
}

int LibraryComponent::effectiveFolderTargetW() const
{
    if (currentMode != LibraryMode::Local || folderPanelHidden)
        return 0;
    if (activeProfile == ResponsiveProfile::Compact)
        return 184;
    if (activeProfile == ResponsiveProfile::Standard)
        return (folderTreeWidth == 216) ? 180 : juce::jlimit(165, 200, folderTreeWidth);
    return folderTreeWidth;
}

int LibraryComponent::effectiveAutomixTargetW() const
{
    if (!automixPanelVisible() || automixPanelHidden)
        return 0;
    if (activeProfile == ResponsiveProfile::Compact)
        return 236;
    if (activeProfile == ResponsiveProfile::Standard)
        return (automixPanelWidth == 250) ? 270 : juce::jlimit(230, 290, automixPanelWidth);
    return automixPanelWidth;
}

void LibraryComponent::startDrawerAnimIfNeeded()
{
    if (drawerAnimTimer == nullptr)
    {
        juce::Component::SafePointer<LibraryComponent> safeThis(this);
        drawerAnimTimer = std::make_unique<DrawerAnimTimer>([safeThis]() {
            if (safeThis == nullptr)
                return;
            const bool stepF = safeThis->folderAnim.step();
            const bool stepA = safeThis->automixAnim.step();
            safeThis->resized();
            safeThis->repaint();
            if (!stepF && !stepA && !safeThis->folderAnim.animating && !safeThis->automixAnim.animating)
            {
                safeThis->updateAutomixPanelWidgets();
                safeThis->drawerAnimTimer->stopTimer();
            }
        });
    }
    if (!drawerAnimTimer->isTimerRunning())
        drawerAnimTimer->startTimerHz(60);
}

void LibraryComponent::setSnapshotDemoData(const std::vector<TrackItem>& demoTracks, int demoQueueCount)
{
    allTracks = demoTracks;
    filteredTracks = demoTracks;
    automixQueue.clear();
    const int qMax = juce::jmin(demoQueueCount, static_cast<int>(demoTracks.size()));
    for (int i = 0; i < qMax; ++i)
    {
        auto item = demoTracks[static_cast<size_t>(i)];
        item.queueEntryId = nextAutomixQueueEntryId++;
        automixQueue.push_back(std::move(item));
    }
    automixRunning = !automixQueue.empty();
    automixPlayingIndex = automixQueue.empty() ? -1 : 0;
    automixNextIndex = (automixQueue.size() >= 2) ? 1 : -1;
    updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
    refreshLanguage();
    updateAutomixPanelWidgets();
    table.updateContent();
    table.repaint();
    if (automixQueueView != nullptr)
        automixQueueView->updateContent();
}

void LibraryComponent::applyUiScale()
{
    tableHeaderTitle.setFont(juce::FontOptions(UiScale::px(13.0f), juce::Font::bold));
    addBtn.setFontSize(UiScale::px(11.5f));
    columnsBtn.setFontSize(UiScale::px(11.5f));
    analyzeFolderBtn.setFontSize(UiScale::px(11.5f));
    automixHeader.setFontSize(UiScale::px(13.0f));
    startAutomixBtn.setFontSize(UiScale::px(11.5f));
    smartAutomixBtn.setFontSize(UiScale::px(11.0f));
    recommendedAutomixBtn.setFontSize(UiScale::px(11.0f));
    queueTitle.setFont(juce::FontOptions(UiScale::px(10.5f), juce::Font::bold));
    table.setRowHeight(juce::jmax(28, UiScale::ipx(34)));
    table.setHeaderHeight(juce::jmax(24, UiScale::ipx(26)));
    resized();
    table.repaint();
    repaint();
}

void LibraryComponent::setResponsiveProfile(ResponsiveProfile profile)
{
    const bool changed = (!hasAppliedProfile || profile != activeProfile);
    activeProfile = profile;
    if (changed)
    {
        if (profile == ResponsiveProfile::Compact)
        {
            // En netbook ambos cajones arrancan colapsados (solo 1 abierto a la vez al abrir)
            folderPanelHidden = true;
            automixPanelHidden = true;
        }
        else if (hasAppliedProfile)
        {
            // Al volver a notebook/PC restaurar paneles visibles según preferencia
            folderPanelHidden = false;
            automixPanelHidden = readAutomixPanelHiddenSetting();
        }
    }

    const float targetF = static_cast<float>(effectiveFolderTargetW());
    const float targetA = static_cast<float>(effectiveAutomixTargetW());
    if (!hasAppliedProfile)
    {
        folderAnim.snap(targetF);
        automixAnim.snap(targetA);
        hasAppliedProfile = true;
    }
    else
    {
        folderAnim.animateTo(targetF, 165);
        automixAnim.animateTo(targetA, 165);
        startDrawerAnimIfNeeded();
    }

    updateAutomixPanelWidgets();
    resized();
}

void LibraryComponent::toggleFolderPanel()
{
    folderPanelHidden = !folderPanelHidden;
    if (activeProfile == ResponsiveProfile::Compact && !folderPanelHidden && !automixPanelHidden)
    {
        automixPanelHidden = true;
        automixAnim.animateTo(0.0f, 165);
    }
    folderAnim.animateTo(static_cast<float>(effectiveFolderTargetW()), 165);
    updateAutomixPanelWidgets();
    startDrawerAnimIfNeeded();
}

// P92: oculta o muestra el panel Automix con la pestaña.
void LibraryComponent::toggleAutomixPanel()
{
    automixPanelHidden = !automixPanelHidden;
    if (activeProfile == ResponsiveProfile::Compact && !automixPanelHidden && !folderPanelHidden)
    {
        folderPanelHidden = true;
        folderAnim.animateTo(0.0f, 165);
    }
    automixAnim.animateTo(static_cast<float>(effectiveAutomixTargetW()), 165);
    updateAutomixPanelWidgets();
    startDrawerAnimIfNeeded();
    saveAutomixPanelSetting();
}

void LibraryComponent::saveAutomixPanelSetting()
{
    writeAutomixPanelSetting(automixPanelWidth, automixPanelHidden);
}

// P92: grip y pestaña en el borde izquierdo del panel Automix. La pestaña
// vive dentro del carril separador de 16 px para nunca tapar el scrollbar de la tabla.
void LibraryComponent::placeAutomixEdge(const juce::Rectangle<int>& gutterAndTableArea)
{
    if (!automixPanelVisible())
        return;

    const int edgeX = gutterAndTableArea.getRight();
    automixEdgeGrip.setBounds(edgeX - 2, gutterAndTableArea.getY(), 5, gutterAndTableArea.getHeight());
    automixToggleBtn.setBounds(edgeX - 15, gutterAndTableArea.getCentreY() - 24, 14, 48);
    automixToggleBtn.toFront(false);
}

void LibraryComponent::fitColumnsToAvailableWidth()
{
    auto& header = table.getHeader();
    if (table.getWidth() < 120)
        return;

    const int sbW = (table.getViewport() != nullptr) ? table.getViewport()->getScrollBarThickness() : 8;
    const int availW = juce::jmax(180, table.getWidth() - sbW - 2);

    struct ColSpec { int id; int minW; int baseW; int maxW; bool flexible; };
    const ColSpec specs[11] = {
        {  1, UiScale::ipx(28),  UiScale::ipx(34),  80,  false }, // #
        {  2, UiScale::ipx(30),  UiScale::ipx(34),  64,  false }, // Cover
        {  3, UiScale::ipx(120), UiScale::ipx(210), 900, true  }, // Título
        {  4, UiScale::ipx(90),  UiScale::ipx(145), 600, true  }, // Artista
        {  5, UiScale::ipx(80),  UiScale::ipx(120), 500, true  }, // Álbum
        {  6, UiScale::ipx(56),  UiScale::ipx(68),  130, false }, // Duración
        {  7, UiScale::ipx(54),  UiScale::ipx(64),  120, false }, // BPM
        {  8, UiScale::ipx(62),  UiScale::ipx(76),  130, false }, // Key
        {  9, UiScale::ipx(86),  UiScale::ipx(96),  160, false }, // Valoración
        { 11, UiScale::ipx(72),  UiScale::ipx(88),  140, false }, // Estructura
        { 10, UiScale::ipx(44),  UiScale::ipx(52),  72,  false }, // Cola
    };

    bool vis[12] = {};
    for (int id = 1; id <= 11; ++id)
        vis[id] = true;

    if (activeProfile == ResponsiveProfile::Compact)
    {
        vis[1] = false;
        vis[2] = false;
        vis[5] = false;
        vis[6] = false;
        vis[9] = false;
        vis[11] = false;
    }
    else if (activeProfile == ResponsiveProfile::Standard)
    {
        vis[5] = false; // Álbum
        vis[9] = false; // Valoración
    }

    auto calcMinSum = [&]() {
        int sum = 0;
        for (const auto& sp : specs)
            if (vis[sp.id])
                sum += sp.baseW;
        return sum;
    };

    // Prioridad dinámica descendente al recortar:
    // Valoración (9) -> Álbum (5) -> Estructura (11) -> Cover (2) -> # (1) -> Duración (6) -> Artista (4)
    const int dropOrder[] = { 9, 5, 11, 2, 1, 6, 4 };
    for (int dropId : dropOrder)
    {
        if (calcMinSum() <= availW)
            break;
        vis[dropId] = false;
    }

    // Si aún supera levemente, usar minW antes de aplicar
    int widths[12] = {};
    int totalW = 0;
    for (const auto& sp : specs)
    {
        if (!vis[sp.id])
            continue;
        widths[sp.id] = sp.baseW;
        totalW += widths[sp.id];
    }

    if (totalW > availW)
    {
        int over = totalW - availW;
        for (const auto& sp : specs)
        {
            if (!vis[sp.id] || over <= 0)
                continue;
            const int reducible = juce::jmax(0, widths[sp.id] - sp.minW);
            const int take = juce::jmin(over, reducible);
            widths[sp.id] -= take;
            over -= take;
        }
    }
    else if (totalW < availW)
    {
        int extra = availW - totalW;
        if (vis[3] && vis[4] && vis[5])
        {
            const int add3 = extra * 50 / 100;
            const int add4 = extra * 30 / 100;
            const int add5 = extra - add3 - add4;
            widths[3] += add3;
            widths[4] += add4;
            widths[5] += add5;
        }
        else if (vis[3] && vis[4])
        {
            const int add3 = extra * 62 / 100;
            widths[3] += add3;
            widths[4] += (extra - add3);
        }
        else if (vis[3])
        {
            widths[3] += extra;
        }
    }

    suppressLayoutSave = true;
    for (const auto& sp : specs)
    {
        header.setColumnVisible(sp.id, vis[sp.id]);
        if (vis[sp.id])
            header.setColumnWidth(sp.id, juce::jlimit(sp.minW, sp.maxW, widths[sp.id]));
    }
    suppressLayoutSave = false;
}

void LibraryComponent::resized()
{
    auto area = getLocalBounds();

    // 1. Far-Left Vertical Icon Rail (42px)
    auto railArea = area.removeFromLeft(42).reduced(4, 6);
    railLocalBtn.setBounds(railArea.removeFromTop(32).reduced(1, 1));
    railArea.removeFromTop(4);
    railUsbBtn.setBounds(railArea.removeFromTop(32).reduced(1, 1));
    railArea.removeFromTop(4);
    railAiBtn.setBounds(railArea.removeFromTop(32).reduced(1, 1));
    railArea.removeFromTop(4);
    railYtBtn.setBounds(railArea.removeFromTop(32).reduced(1, 1));
    railArea.removeFromTop(4);
    railScBtn.setBounds(railArea.removeFromTop(32).reduced(1, 1));

    treeEdgeGrip.setVisible(false);
    folderToggleBtn.setVisible(false);

    if (currentMode == LibraryMode::USB)
    {
        const int automixW = juce::roundToInt(automixAnim.value);
        auto automixPanel = area.removeFromRight(automixW);
        placeAutomixEdge(area);
        if (automixPanelVisible())
            area.removeFromRight(16);
        if (usbView != nullptr)
            usbView->setBounds(area);
        layoutAutomixPanel(automixPanel);
        return;
    }

    if (currentMode == LibraryMode::YouTube)
    {
        const int automixW = juce::roundToInt(automixAnim.value);
        auto automixPanel = area.removeFromRight(automixW);
        placeAutomixEdge(area);
        if (automixPanelVisible())
            area.removeFromRight(16);
        if (youtubeView != nullptr)
            youtubeView->setBounds(area);
        layoutAutomixPanel(automixPanel);
        return;
    }

    if (currentMode == LibraryMode::AIMatch)
    {
        if (aiMatchView != nullptr)
            aiMatchView->setBounds(area);
        return;
    }

    if (currentMode == LibraryMode::SoundCloud)
    {
        if (soundcloudView != nullptr)
            soundcloudView->setBounds(area);
        return;
    }

    // 2. "Mis Archivos" Folder Tree Sidebar (colapsable animada + pestaña simétrica sin tocar tabla)
    const int folderW = juce::roundToInt(folderAnim.value);
    auto sidebarArea = area.removeFromLeft(folderW);
    folderTree.setVisible(folderW > 2);
    folderTree.setBounds(sidebarArea);
    treeEdgeGrip.setVisible(folderW > 2);
    treeEdgeGrip.setBounds(sidebarArea.getRight() - 2, sidebarArea.getY(), 5, sidebarArea.getHeight());
    folderToggleBtn.setVisible(true);
    folderToggleBtn.setBounds(sidebarArea.getRight() + 1, area.getCentreY() - 24, 14, 48);
    folderToggleBtn.toFront(false);
    area.removeFromLeft(16);

    // 3. Right Automix Panel (colapsable animada + carril limpio separado del scrollbar)
    {
        const int automixW = juce::roundToInt(automixAnim.value);
        auto automixPanel = area.removeFromRight(automixW);
        layoutAutomixPanel(automixPanel);
        placeAutomixEdge(area);
        if (automixPanelVisible())
            area.removeFromRight(16);
    }

    // 4. Center Track Table Area (remaining width)
    auto centerArea = area.reduced(4, 6);
    const int barH = (activeProfile == ResponsiveProfile::Compact)
                         ? juce::jmax(34, UiScale::ipx(34))
                         : juce::jmax(28, UiScale::ipx(30));
    auto searchBarRow = centerArea.removeFromTop(barH);

    const int titleW = (activeProfile == ResponsiveProfile::Compact) ? 130 : 185;
    tableHeaderTitle.setBounds(searchBarRow.removeFromLeft(titleW));
    addBtn.setBounds(searchBarRow.removeFromRight(UiScale::ipx(74)));
    searchBarRow.removeFromRight(5);
    analyzeFolderBtn.setBounds(searchBarRow.removeFromRight(UiScale::ipx(86)));
    searchBarRow.removeFromRight(5);
    columnsBtn.setBounds(searchBarRow.removeFromRight(UiScale::ipx(98)));
    searchBarRow.removeFromRight(6);
    searchBox.setBounds(searchBarRow.reduced(2, 0));

    centerArea.removeFromTop(6);
    table.setBounds(centerArea);
    fitColumnsToAvailableWidth();

    if (downloadsEmptyOverlay != nullptr)
    {
        auto emptyArea = centerArea;
        int headerH = table.getHeader().getHeight();
        if (headerH > 0)
            emptyArea.removeFromTop(headerH);
        downloadsEmptyOverlay->setBounds(emptyArea);
    }
}

bool LibraryComponent::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress('a', juce::ModifierKeys::commandModifier, 0))
    {
        int numRows = getNumRows();
        if (numRows > 0)
        {
            table.selectRangeOfRows(0, numRows - 1);
        }
        return true;
    }
    return false;
}

bool LibraryComponent::isInterestedInDragSource(const SourceDetails& dragSourceDetails)
{
    // In JUCE, localPosition is (0,0) during this initial inquiry,
    // so we accept any non-empty drag description here.
    return dragSourceDetails.description.toString().isNotEmpty();
}

void LibraryComponent::itemDragEnter(const SourceDetails& dragSourceDetails)
{
    itemDragMove(dragSourceDetails);
}

void LibraryComponent::itemDragMove(const SourceDetails& dragSourceDetails)
{
    bool hover = automixDropArea.contains(dragSourceDetails.localPosition.toFloat());
    if (hover != automixDropHover)
    {
        automixDropHover = hover;
        repaint();
    }

    // P17: previsualización del punto de inserción en la vista de playlist
    int newDropRow = -1;
    if (isPlaylistView())
    {
        auto pt = table.getLocalPoint(this, dragSourceDetails.localPosition);
        int row = table.getRowContainingPosition(pt.x, pt.y);
        if (row >= 0)
        {
            auto rowPos = table.getRowPosition(row, true);
            int offsetInRow = pt.y - rowPos.getY();
            newDropRow = row + ((offsetInRow >= table.getRowHeight() / 2) ? 1 : 0);
            newDropRow = juce::jlimit(0, (int) filteredTracks.size(), newDropRow);
        }
    }
    if (newDropRow != playlistDropRow)
    {
        playlistDropRow = newDropRow;
        table.repaint();
    }
}

void LibraryComponent::itemDragExit(const SourceDetails&)
{
    if (automixDropHover)
    {
        automixDropHover = false;
        repaint();
    }
    if (playlistDropRow != -1)
    {
        playlistDropRow = -1;
        table.repaint();
    }
}

void LibraryComponent::itemDropped(const SourceDetails& dragSourceDetails)
{
    automixDropHover = false;

    // Check if the drop happened over the Automix drop zone or panel
    // (P92: solo si el panel está visible; su borde sigue el ancho real)
    if ((automixPanelVisible() && !automixPanelHidden
         && (automixDropArea.contains(dragSourceDetails.localPosition.toFloat())
             || dragSourceDetails.localPosition.x >= getWidth() - automixPanelWidth)))
    {
        handleAutomixDropTracks(dragSourceDetails.description.toString());
    }
    else if (isPlaylistView() && table.getBounds().contains(dragSourceDetails.localPosition))
    {
        // P17: reordenar la playlist según el punto de inserción
        auto pt = table.getLocalPoint(this, dragSourceDetails.localPosition);
        int row = table.getRowContainingPosition(pt.x, pt.y);
        if (row >= 0)
        {
            auto rowPos = table.getRowPosition(row, true);
            int insertIdx = row + ((pt.y - rowPos.getY()) >= table.getRowHeight() / 2 ? 1 : 0);

            juce::String beforePath;
            if (insertIdx < (int) filteredTracks.size())
                beforePath = filteredTracks[static_cast<size_t>(insertIdx)].file.getFullPathName();

            juce::StringArray lines;
            lines.addTokens(dragSourceDetails.description.toString(), "\n", "");
            juce::String dragPath = lines[0].trim();
            if (dragPath.isNotEmpty())
            {
                PlaylistStore::getInstance().reorderTrack(currentPlaylistId(), dragPath, beforePath);
                refreshPlaylists();
                filterTracks(searchBox.getText());
            }
        }
    }

    if (playlistDropRow != -1)
    {
        playlistDropRow = -1;
        table.repaint();
    }
    repaint();
}

void LibraryComponent::handleAutomixDropTracks(const juce::String& description)
{
    juce::StringArray paths;
    paths.addTokens(description, "\n", "");

    std::vector<TrackItem> tracksToAdd;
    for (const auto& path : paths)
    {
        auto trimmed = path.trim();
        if (trimmed.isEmpty()) continue;

        bool found = false;
        // 1. Search in allTracks
        for (const auto& track : allTracks)
        {
            if (track.file.getFullPathName() == trimmed || track.file == juce::File(trimmed))
            {
                // Excluir audios de menos de 60s (samples / jingles)
                if (track.duration <= 0.0 || track.duration >= 60.0)
                    tracksToAdd.push_back(track);
                found = true;
                break;
            }
        }
        // 2. Search in filteredTracks
        if (!found)
        {
            for (const auto& track : filteredTracks)
            {
                if (track.file.getFullPathName() == trimmed || track.file == juce::File(trimmed))
                {
                    if (track.duration <= 0.0 || track.duration >= 60.0)
                        tracksToAdd.push_back(track);
                    found = true;
                    break;
                }
            }
        }
        // 2.5 P91: pistas USB escaneadas — conserva BPM/Key/duración ya analizados
        if (!found && usbView != nullptr)
        {
            for (const auto& track : usbView->getAllTracks())
            {
                if (track.file.getFullPathName() == trimmed || track.file == juce::File(trimmed))
                {
                    if (track.duration <= 0.0 || track.duration >= 60.0)
                        tracksToAdd.push_back(track);
                    found = true;
                    break;
                }
            }
        }
        // 3. Fallback: if it's a YouTube drag ("yt:<id>\t...") or valid local file dropped
        if (!found && trimmed.startsWith("yt:"))
        {
            juce::StringArray cols;
            cols.addTokens(trimmed.substring(3), "\t", "");
            const juce::String vid = cols.size() > 0 ? cols[0].trim() : juce::String();
            const juce::String ytTitle = cols.size() > 1 ? cols[1].trim() : juce::String();
            const juce::String ytArtist = cols.size() > 2 ? cols[2].trim() : juce::String();
            const double ytDuration = cols.size() > 4 ? cols[4].getDoubleValue() : 0.0;
            juce::File cachedYt = YouTubeAudioDownloader::getInstance().getCachedAudioFile(vid);
            if (!cachedYt.existsAsFile())
                cachedYt = YouTubeAudioDownloader::getSavedDownloadsFile(vid);

            auto makeYtTrackItem = [this, ytTitle, ytArtist, ytDuration](const juce::File& audioFile) {
                TrackItem ti;
                ti.id = juce::String(juce::Random::getSystemRandom().nextInt());
                ti.file = audioFile;
                ti.title = ytTitle.isNotEmpty() ? ytTitle : audioFile.getFileNameWithoutExtension();
                ti.artist = ytArtist.isNotEmpty() ? ytArtist : "YouTube";
                ti.album = "YouTube Cache";
                ti.bpm = 0.0;
                ti.key = "--";
                ti.duration = ytDuration;
                hydrateTrackFromCache(ti);
                if (ti.duration <= 0.0)
                {
                    if (auto r = std::unique_ptr<juce::AudioFormatReader>(formatManager.createReaderFor(audioFile)))
                        ti.duration = (r->sampleRate > 0.0) ? static_cast<double>(r->lengthInSamples) / r->sampleRate : 0.0;
                }
                return ti;
            };

            if (cachedYt.existsAsFile())
            {
                auto ti = makeYtTrackItem(cachedYt);
                if (ti.duration <= 0.0 || ti.duration >= 60.0)
                    tracksToAdd.push_back(std::move(ti));
                found = true;
            }
            else if (vid.isNotEmpty())
            {
                juce::Component::SafePointer<LibraryComponent> safeThis(this);
                YouTubeAudioDownloader::getInstance().downloadAudioAsync(
                    vid,
                    ytTitle,
                    ytArtist,
                    {},
                    [safeThis, makeYtTrackItem](const juce::File& file, bool success, const juce::String&) {
                        if (safeThis == nullptr || !success || !file.existsAsFile())
                            return;
                        auto ti = makeYtTrackItem(file);
                        if (ti.duration <= 0.0 || ti.duration >= 60.0)
                            safeThis->addToAutomixQueue({ std::move(ti) });
                    },
                    true);
                found = true;
            }
        }
        if (!found)
        {
            juce::File f(trimmed);
            if (f.existsAsFile())
            {
                TrackItem ti;
                ti.id = juce::String(juce::Random::getSystemRandom().nextInt());
                ti.file = f;
                ti.title = f.getFileNameWithoutExtension().replaceCharacter('_', ' ');
                ti.artist = "Artista Local";
                ti.album = "Local Audio";
                ti.bpm = 0.0;
                ti.key = "--";
                ti.duration = 0.0;

                std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(f));
                if (reader != nullptr)
                {
                    ti.duration = (double)reader->lengthInSamples / reader->sampleRate;
                    auto metaTitle = reader->metadataValues.getValue("title", "");
                    auto metaArtist = reader->metadataValues.getValue("artist", "");
                    auto metaAlbum = reader->metadataValues.getValue("album", "");
                    if (metaTitle.isNotEmpty()) ti.title = metaTitle;
                    if (metaArtist.isNotEmpty()) ti.artist = metaArtist;
                    if (metaAlbum.isNotEmpty()) ti.album = metaAlbum;

                    auto bpmStr = reader->metadataValues.getValue("bpm", "");
                    if (bpmStr.isEmpty()) bpmStr = reader->metadataValues.getValue("TBPM", "");
                    if (bpmStr.isEmpty()) bpmStr = reader->metadataValues.getValue("tempo", "");
                    if (bpmStr.isNotEmpty())
                    {
                        double val = bpmStr.getDoubleValue();
                        if (val >= 40.0 && val <= 250.0)
                            ti.bpm = val;
                    }

                    auto keyStr = reader->metadataValues.getValue("initialkey", "");
                    if (keyStr.isEmpty()) keyStr = reader->metadataValues.getValue("TKEY", "");
                    if (keyStr.isEmpty()) keyStr = reader->metadataValues.getValue("key", "");
                    if (keyStr.isNotEmpty()) ti.key = KeyDetector::formatKeyString(keyStr);
                }

                if (ti.duration <= 0.0 || ti.duration >= 60.0)
                    tracksToAdd.push_back(ti);
            }
        }
    }

    if (!tracksToAdd.empty())
        addToAutomixQueue(tracksToAdd);
}

bool LibraryComponent::isFileInAutomixQueue(const juce::File& file) const
{
    if (!file.existsAsFile())
        return false;
    const auto path = file.getFullPathName();
    for (const auto& item : automixQueue)
    {
        if (item.file == file || item.file.getFullPathName().equalsIgnoreCase(path))
            return true;
    }
    return false;
}

bool LibraryComponent::isVideoInAutomixQueue(const juce::String& videoId) const
{
    if (videoId.isEmpty())
        return false;
    for (const auto& item : automixQueue)
    {
        if (item.id == videoId || item.file.getFileNameWithoutExtension() == videoId)
            return true;
    }
    return false;
}

void LibraryComponent::addToAutomixQueue(const std::vector<TrackItem>& tracks)
{
    bool addedAny = false;
    for (auto t : tracks)
    {
        if (!t.file.existsAsFile()
            || t.file.getFileExtension().equalsIgnoreCase(".part")
            || t.file.getSize() <= 0)
        {
            juce::Logger::writeToLog("Automix: pista ignorada al encolar (archivo inválido o .part): "
                                     + t.file.getFullPathName());
            continue;
        }

        hydrateTrackFromCache(t);
        if (t.duration <= 0.0)
        {
            if (auto r = std::unique_ptr<juce::AudioFormatReader>(formatManager.createReaderFor(t.file)))
                t.duration = (r->sampleRate > 0.0) ? static_cast<double>(r->lengthInSamples) / r->sampleRate : 0.0;
        }
        if (t.queueEntryId == 0)
            t.queueEntryId = nextAutomixQueueEntryId++;
        const bool needsAnalysis = !t.isDemo
            && (t.beatDetectorVersion <= 0 || t.bpm < 20.0 || t.key.isEmpty() || t.key == "--");
        t.pendingInitialAnalysisReeval = needsAnalysis;
        if (needsAnalysis && bpmScanner != nullptr)
            bpmScanner->queueTrack(t.file);
        automixQueue.push_back(std::move(t));
        addedAny = true;
    }

    if (!addedAny)
        return;

    updateAutomixPanelWidgets();

    if (!automixRunning)
    {
        startAutomixBtn.setCustomColours(UiPalette::aiViolet.withAlpha(0.22f),
                                         UiPalette::textPrimary,
                                         UiPalette::aiVioletBright,
                                         UiPalette::aiViolet.withAlpha(0.75f));
    }

    queueTitle.setText(
        (automixRunning ? LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
                        : LanguageManager::trUtf8("AutoMix en espera · ", "AutoMix idle · "))
            + juce::String((int)automixQueue.size())
            + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                      (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue"),
        juce::dontSendNotification);

    if (automixQueueView != nullptr)
        automixQueueView->updateContent();

    if (automixRunning && onAutomixQueueChanged)
        onAutomixQueueChanged(automixQueue, AutomixQueueChangeReason::Added);

    table.updateContent();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::clearAutomixQueue()
{
    automixQueue.clear();
    automixPlayingIndex = -1;
    automixNextIndex = -1;
    recentlyAddedAutomixUntilMs.clear();
    updateAutomixPanelWidgets();

    startAutomixBtn.setCustomColours(UiPalette::bgCard,
                                     UiPalette::textSecondary,
                                     UiPalette::aiVioletBright,
                                     UiPalette::borderStrong);

    queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · agrega pistas", "AutoMix idle · add tracks"), juce::dontSendNotification);
    queueTitle.setTooltip("");

    if (automixQueueView != nullptr)
        automixQueueView->updateContent();

    table.updateContent();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::setAutomixQueue(const std::vector<TrackItem>& tracks)
{
    // Reemplazo total (compone clear + add para reutilizar sus estados UI)
    automixQueue.clear();
    automixPlayingIndex = -1;
    automixNextIndex = -1;
    updateAutomixPanelWidgets();
    addToAutomixQueue(tracks);
}

void LibraryComponent::syncAutomixQueueSilently(std::vector<TrackItem> syncedQueue,
                                               int playingIndex,
                                               int nextIndex,
                                               const juce::String& statusMsg,
                                               bool scrollToTop)
{
    automixQueue = std::move(syncedQueue);
    for (auto& t : automixQueue)
    {
        if (t.queueEntryId == 0)
            t.queueEntryId = nextAutomixQueueEntryId++;
    }
    automixPlayingIndex = playingIndex;
    automixNextIndex = nextIndex;
    updateAutomixPanelWidgets();

    if (automixQueue.empty())
    {
        queueTitle.setText(
            automixRunning
                ? LanguageManager::trUtf8("AutoMix activo · agrega pistas", "AutoMix active · add tracks")
                : LanguageManager::trUtf8("AutoMix en espera · agrega pistas", "AutoMix idle · add tracks"),
            juce::dontSendNotification);
        queueTitle.setTooltip("");
    }
    else if (statusMsg.isNotEmpty())
    {
        queueTitle.setText(statusMsg, juce::dontSendNotification);
        queueTitle.setTooltip(statusMsg);
    }
    else
    {
        queueTitle.setText(
            (automixRunning ? LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
                            : LanguageManager::trUtf8("AutoMix en espera · ", "AutoMix idle · "))
                + juce::String((int)automixQueue.size())
                + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                          (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue"),
            juce::dontSendNotification);
    }

    if (automixQueueView != nullptr)
        automixQueueView->updateContent(scrollToTop);

    table.updateContent();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::queueTracksForBackgroundAnalysis(const std::vector<juce::File>& files)
{
    if (bpmScanner == nullptr || files.empty())
        return;

    for (const auto& f : files)
    {
        if (f.existsAsFile() && !f.getFileExtension().equalsIgnoreCase(".part") && f.getSize() > 0)
            bpmScanner->queueTrack(f);
    }
}

void LibraryComponent::setAutomixPlayingIndex(int index)
{
    automixPlayingIndex = index;
    if (automixQueueView != nullptr)
        automixQueueView->updateContent();
    repaint();
}

void LibraryComponent::setAutomixNextIndex(int index)
{
    automixNextIndex = index;
    if (automixQueueView != nullptr)
        automixQueueView->updateContent();
    repaint();
}

void LibraryComponent::deleteTrackFromAutomixQueue(int index)
{
    if (index < 0 || index >= (int)automixQueue.size())
        return;

    automixQueue.erase(automixQueue.begin() + index);

    if (onAutomixQueueChanged)
        onAutomixQueueChanged(automixQueue, AutomixQueueChangeReason::Removed);

    updateAutomixPanelWidgets();
    if (automixQueue.empty())
    {
        if (automixRunning)
        {
            queueTitle.setText(LanguageManager::trUtf8("AutoMix activo · agrega pistas",
                                                       "AutoMix active · add tracks"),
                               juce::dontSendNotification);
        }
        else
        {
            queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · agrega pistas",
                                                       "AutoMix idle · add tracks"),
                               juce::dontSendNotification);
        }
    }
    else
    {
        queueTitle.setText(
            (automixRunning ? LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
                            : LanguageManager::trUtf8("AutoMix en espera · ", "AutoMix idle · "))
                + juce::String((int)automixQueue.size())
                + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                          (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue"),
            juce::dontSendNotification);
    }

    if (automixQueueView != nullptr)
        automixQueueView->updateContent();

    table.updateContent();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::reorderAutomixQueue(int fromIndex, int toIndex)
{
    if (fromIndex < 0 || fromIndex >= (int)automixQueue.size() ||
        toIndex < 0 || toIndex >= (int)automixQueue.size() || fromIndex == toIndex)
        return;

    auto item = automixQueue[(size_t)fromIndex];
    automixQueue.erase(automixQueue.begin() + fromIndex);
    automixQueue.insert(automixQueue.begin() + toIndex, item);

    if (onAutomixQueueChanged)
        onAutomixQueueChanged(automixQueue, AutomixQueueChangeReason::ManualReordered);

    if (automixQueueView != nullptr)
        automixQueueView->updateContent();

    table.repaint();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::setQueueMessage(const juce::String& message)
{
    queueTitle.setText(message, juce::dontSendNotification);
    queueTitle.setTooltip(message);
    repaint();
}

void LibraryComponent::setSmartBusy(bool busy)
{
    smartBusy = busy;
    refreshLanguage();
    updateAutomixPanelWidgets();
    repaint();
}

void LibraryComponent::applyTrackAnalysisToViews(const juce::File& file, const CachedTrackMetadata& meta)
{
    if (meta.bpm >= 40.0 || (meta.key.isNotEmpty() && meta.key != "--") || meta.duration > 0.0)
        updateTrackBpmAndKey(file, meta.bpm, meta.key, meta.duration);
    if (meta.structureSignature.isNotEmpty() || !meta.sections.empty())
        updateTrackStructure(file, meta.structureSignature, meta.sections);

    for (auto* list : { &allTracks, &filteredTracks, &automixQueue })
    {
        for (auto& t : *list)
        {
            if (t.file == file)
            {
                if (meta.beatDetectorVersion > 0)
                    t.beatDetectorVersion = meta.beatDetectorVersion;
                if (meta.firstBeatOffset >= 0.0)
                    t.firstBeatOffset = meta.firstBeatOffset;
                if (meta.analysisVersion > 0)
                {
                    t.analysisVersion = meta.analysisVersion;
                    t.introType = meta.introType;
                    t.mixInSeconds = meta.mixInSeconds;
                    t.mixOutSeconds = meta.mixOutSeconds;
                    t.mixOutMidSeconds = meta.mixOutMidSeconds;
                    t.mixOutFullSeconds = meta.mixOutFullSeconds;
                    t.noMixZones = meta.noMixZones;
                    t.energyProfile = meta.energyProfile;
                }
            }
        }
    }

    if (usbView != nullptr)
        usbView->updateTrackMetadataFromGate(file, meta);
}

void LibraryComponent::cancelAutomixAnalysisGate()
{
    if (!automixGateBusy && automixPrepThread == nullptr)
        return;

    automixGateBusy = false;
    automixGateDone = 0;
    automixGateTotal = 0;

    if (automixPrepThread != nullptr)
    {
        automixPrepThread->signalThreadShouldExit();
        automixPrepThread->stopThread(3000);
        automixPrepThread.reset();
    }

    queueTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(100, 108, 125));
    refreshLanguage();
    updateAutomixPanelWidgets();
}

void LibraryComponent::ensureTracksAnalyzedAndRun(std::vector<TrackItem> tracks, bool useAI, bool preserveOrder)
{
    if (automixGateBusy)
        return;

    std::vector<TrackItem> validBatch;
    validBatch.reserve(tracks.size());
    std::vector<juce::File> missingFiles;

    for (auto& t : tracks)
    {
        if (t.isDemo || !t.file.existsAsFile()
            || t.file.getFileExtension().equalsIgnoreCase(".part")
            || t.file.getSize() <= 0)
            continue;
        hydrateTrackFromCache(t);
        if (t.duration <= 0.0)
        {
            if (auto r = std::unique_ptr<juce::AudioFormatReader>(formatManager.createReaderFor(t.file)))
                t.duration = (r->sampleRate > 0.0) ? static_cast<double>(r->lengthInSamples) / r->sampleRate : 0.0;
        }
        if (trackNeedsDspAnalysis(t))
            missingFiles.push_back(t.file);
        validBatch.push_back(t);
    }

    if (validBatch.empty())
    {
        setQueueMessage(LanguageManager::trUtf8("No hay pistas válidas en la selección",
                                                "No valid tracks in selection"));
        return;
    }

    auto dispatchReady = [this, useAI, preserveOrder](std::vector<TrackItem>& batch) {
        if (preserveOrder && !useAI)
        {
            setAutomixQueue(batch);
            if (onStartAutomix)
                onStartAutomix(batch);
        }
        else if (onAutomixTracksReady)
        {
            onAutomixTracksReady(batch, useAI);
        }
    };

    // Paso 3 bypass: todas las pistas ya están completamente cacheadas -> Paso 4 directo
    if (missingFiles.empty())
    {
        dispatchReady(validBatch);
        return;
    }

    // Detener cualquier escaneo secundario (bpmScanner / folderScanner / restoreFolders)
    // para que el disco/USB y la CPU queden dedicados 100 % al lote de Automix.
    restoreFolders.clear();
    if (isFolderSyncing && folderScanner != nullptr)
    {
        folderScanner->cancelScan();
        isFolderSyncing = false;
        updateSyncStatus(static_cast<int>(filteredTracks.size()), false);
    }
    if (bpmScanner != nullptr)
        bpmScanner->clearQueue();

    // Detener hilo previo por seguridad antes de lanzar el gate
    if (automixPrepThread != nullptr)
    {
        automixPrepThread->signalThreadShouldExit();
        automixPrepThread->stopThread(3000);
        automixPrepThread.reset();
    }

    automixGateBusy = true;
    automixGateDone = 0;
    automixGateTotal = static_cast<int>(missingFiles.size());
    queueTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(103, 232, 249));
    queueTitle.setText(LanguageManager::trUtf8("Analizando pistas (0 / ", "Analyzing tracks (0 / ")
                           + juce::String(automixGateTotal) + ")...",
                       juce::dontSendNotification);
    updateAutomixPanelWidgets();

    juce::Component::SafePointer<LibraryComponent> safeThis(this);
    auto sharedBatch = std::make_shared<std::vector<TrackItem>>(std::move(validBatch));

    automixPrepThread = std::make_unique<AutomixPrepThread>(
        formatManager,
        std::move(missingFiles),
        [safeThis](int done, int total, const juce::File& file, const CachedTrackMetadata& meta) {
            if (safeThis == nullptr || !safeThis->automixGateBusy)
                return;
            safeThis->automixGateDone = done;
            safeThis->automixGateTotal = total;
            if (meta.bpm >= 40.0 || meta.analysisVersion > 0 || meta.key.isNotEmpty())
                safeThis->applyTrackAnalysisToViews(file, meta);
            safeThis->queueTitle.setText(
                LanguageManager::trUtf8("Analizando pistas (", "Analyzing tracks (")
                    + juce::String(done) + " / " + juce::String(total) + ")...",
                juce::dontSendNotification);
        },
        [safeThis, sharedBatch, useAI, preserveOrder]() {
            if (safeThis == nullptr || !safeThis->automixGateBusy)
                return;

            safeThis->automixGateBusy = false;
            safeThis->automixGateDone = 0;
            safeThis->automixGateTotal = 0;
            safeThis->automixPrepThread.reset();

            for (auto& t : *sharedBatch)
            {
                hydrateTrackFromCache(t);
                if (t.duration <= 0.0)
                {
                    if (auto r = std::unique_ptr<juce::AudioFormatReader>(safeThis->formatManager.createReaderFor(t.file)))
                        t.duration = (r->sampleRate > 0.0) ? static_cast<double>(r->lengthInSamples) / r->sampleRate : 0.0;
                }
            }

            safeThis->queueTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(100, 108, 125));
            safeThis->refreshLanguage();
            safeThis->updateAutomixPanelWidgets();

            if (preserveOrder && !useAI)
            {
                safeThis->setAutomixQueue(*sharedBatch);
                if (safeThis->onStartAutomix)
                    safeThis->onStartAutomix(*sharedBatch);
            }
            else if (safeThis->onAutomixTracksReady)
            {
                safeThis->onAutomixTracksReady(*sharedBatch, useAI);
            }
        });
    automixPrepThread->startThread(juce::Thread::Priority::normal);
}

void LibraryComponent::startAutomixFromActiveFolder(bool useAI)
{
    if (automixGateBusy || smartBusy || automixRunning)
        return;

    // Paso 1: Detectar modo activo (Local o USB) y carpeta abierta actualmente
    const bool isUsb = (currentMode == LibraryMode::USB && usbView != nullptr);
    juce::String activeFolderKey;
    bool hasSpecificFolder = false;
    std::vector<TrackItem> fallbackVisible;
    const std::vector<TrackItem>* sourceAll = nullptr;

    if (isUsb)
    {
        activeFolderKey = usbView->getSelectedFolderName();
        if (activeFolderKey == "Todas las pistas" || activeFolderKey.isEmpty())
        {
            for (const auto& t : usbView->getFilteredTracks())
                if (!t.isDemo && t.file.existsAsFile())
                    fallbackVisible.push_back(t);
        }
        else
        {
            hasSpecificFolder = true;
            sourceAll = &usbView->getAllTracks();
        }
    }
    else
    {
        activeFolderKey = currentSelectedFolder;
        if (activeFolderKey == "Todas las Pistas" || activeFolderKey.isEmpty() || isPlaylistView())
        {
            for (const auto& t : filteredTracks)
                if (!t.isDemo && t.file.existsAsFile())
                    fallbackVisible.push_back(t);
        }
        else
        {
            hasSpecificFolder = true;
            sourceAll = &allTracks;
        }
    }

    if (!hasSpecificFolder)
    {
        ensureTracksAnalyzedAndRun(std::move(fallbackVisible), useAI);
        return;
    }

    std::vector<TrackItem> directTracks;
    std::vector<TrackItem> subfolderTracks;
    const juce::String subPrefix = activeFolderKey + " / ";

    if (sourceAll != nullptr)
    {
        for (const auto& t : *sourceAll)
        {
            if (t.isDemo || !t.file.existsAsFile())
                continue;
            if (t.folder == activeFolderKey)
                directTracks.push_back(t);
            else if (t.folder.startsWith(subPrefix))
                subfolderTracks.push_back(t);
        }
    }

    juce::File physDir = isUsb
        ? usbView->resolveSelectedPhysicalFolder()
        : resolvePhysicalDirFromTracks(sourceAll != nullptr ? *sourceAll : allTracks, activeFolderKey);

    const bool hasSubfolders = !subfolderTracks.empty() || physicalFolderHasAudioSubfolders(physDir);

    // Paso 2: Si no hay subcarpetas, omitir modal y continuar al Paso 3
    if (!hasSubfolders)
    {
        ensureTracksAnalyzedAndRun(std::move(directTracks), useAI);
        return;
    }

    // Si tiene subcarpetas: modal asíncrono bilingüe con AlertWindow + enterModalState + SafePointer
    auto* alert = new juce::AlertWindow(
        LanguageManager::trUtf8("Incluir subcarpetas en Automix", "Include subfolders in Automix"),
        LanguageManager::trUtf8(
            "La carpeta seleccionada contiene subcarpetas. ¿Quieres incluir también sus canciones en la lista de Automix?",
            "The selected folder contains subfolders. Do you want to include their tracks in the Automix list?"),
        juce::MessageBoxIconType::QuestionIcon,
        this);

    alert->addButton(LanguageManager::trUtf8("Incluir subcarpetas", "Include subfolders"),
                     1, juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton(LanguageManager::trUtf8("Solo esta carpeta", "This folder only"), 2);
    alert->addButton(LanguageManager::trUtf8("Cancelar", "Cancel"),
                     0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<LibraryComponent> safeThis(this);
    alert->enterModalState(true,
        juce::ModalCallbackFunction::create(
            [safeThis,
             direct = std::move(directTracks),
             subs = std::move(subfolderTracks),
             physDir,
             activeFolderKey,
             useAI](int result) mutable
            {
                if (safeThis == nullptr || result == 0)
                    return; // Cancelado: abortar sin tocar automixQueue

                if (result == 2)
                {
                    if (direct.empty())
                    {
                        safeThis->setQueueMessage(LanguageManager::trUtf8(
                            "La carpeta seleccionada no contiene pistas directas",
                            "Selected folder has no direct tracks"));
                        return;
                    }
                    safeThis->ensureTracksAnalyzedAndRun(std::move(direct), useAI);
                    return;
                }

                // result == 1: Incluir subcarpetas
                std::vector<TrackItem> merged = std::move(direct);
                merged.insert(merged.end(), subs.begin(), subs.end());
                if (subs.empty() && physDir.isDirectory())
                    appendPhysicalSubfolderTracks(physDir, activeFolderKey, safeThis->formatManager, merged);

                safeThis->ensureTracksAnalyzedAndRun(std::move(merged), useAI);
            }),
        true);
}

std::vector<TrackItem> LibraryComponent::allLocalTrackItems() const
{
    std::vector<TrackItem> items = allTracks;
    if (usbView != nullptr)
    {
        const auto& usbTracks = usbView->getAllTracks();
        items.insert(items.end(), usbTracks.begin(), usbTracks.end());
    }
    return items;
}

std::vector<CandidateTrackInfo> LibraryComponent::allLocalCandidateTracks() const
{
    auto items = allLocalTrackItems();
    std::vector<CandidateTrackInfo> out;
    out.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i)
    {
        CandidateTrackInfo c;
        c.index = static_cast<int>(i + 1);
        c.title = items[i].title;
        c.artist = items[i].artist;
        c.bpm = items[i].bpm;
        c.key = items[i].key;
        c.folder = items[i].folder;
        c.duration = items[i].duration;
        c.file = items[i].file;
        out.push_back(std::move(c));
    }
    return out;
}

void LibraryComponent::setAutomixRunning(bool running)
{
    automixRunning = running;
    if (running)
    {
        startAutomixBtn.setText(LanguageManager::trUtf8("Parar", "Stop"));
        startAutomixBtn.setTooltip(LanguageManager::trUtf8("Detener AutoMix activo", "Stop active AutoMix"));
        startAutomixBtn.setIcon(LucideIcons::IconType::Pause, 11.5f);
        startAutomixBtn.setCustomColours(UiPalette::hwActiveBg,
                                         UiPalette::hwKeyText,
                                         UiPalette::hwActiveLed,
                                         UiPalette::hwActiveBorder);
        startAutomixBtn.setBorderWidth(1.5f);
        startAutomixBtn.setIndicatorDot(true, UiPalette::hwActiveLed);
        updateAutomixPanelWidgets();
        queueTitle.setText(automixQueue.empty()
                               ? LanguageManager::trUtf8("AutoMix activo · agrega pistas", "AutoMix active · add tracks")
                               : (LanguageManager::trUtf8("AutoMix activo · ", "AutoMix active · ")
                                  + juce::String((int)automixQueue.size())
                                  + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                                            (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue")),
                           juce::dontSendNotification);
    }
    else
    {
        automixPlayingIndex = -1;
        automixNextIndex = -1;
        startAutomixBtn.setText(LanguageManager::trUtf8("Iniciar", "Start"));
        startAutomixBtn.setTooltip(LanguageManager::trUtf8("Iniciar AutoMix", "Start AutoMix"));
        startAutomixBtn.setIcon(LucideIcons::IconType::ArrowLeftRight, 11.5f);
        startAutomixBtn.setBorderWidth(automixQueue.empty() ? 1.0f : 1.5f);
        startAutomixBtn.setIndicatorDot(!automixQueue.empty(), UiPalette::hwActiveLed);
        updateAutomixPanelWidgets();

        if (automixQueue.empty())
        {
            startAutomixBtn.setCustomColours(UiPalette::hwKeyBg,
                                             UiPalette::hwKeyText,
                                             UiPalette::hwActiveLed,
                                             UiPalette::hwKeyBorder);
            queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · agrega pistas", "AutoMix idle · add tracks"),
                               juce::dontSendNotification);
        }
        else
        {
            startAutomixBtn.setCustomColours(UiPalette::hwKeyBg,
                                             UiPalette::hwKeyText,
                                             UiPalette::hwActiveLed,
                                             UiPalette::hwActiveBorder);
            queueTitle.setText(LanguageManager::trUtf8("AutoMix en espera · ", "AutoMix idle · ")
                                   + juce::String((int)automixQueue.size())
                                   + LanguageManager::trUtf8((int)automixQueue.size() == 1 ? " pista en cola" : " pistas en cola",
                                                             (int)automixQueue.size() == 1 ? " track in queue" : " tracks in queue"),
                               juce::dontSendNotification);
        }
    }

    if (automixQueueView != nullptr)
        automixQueueView->updateContent();

    table.repaint();
    if (usbView != nullptr) usbView->repaint();
    if (youtubeView != nullptr) youtubeView->repaint();
    repaint();
}

void LibraryComponent::navigateBrowser(int delta)
{
    // P78: en modo YouTube la rueda navega los resultados de la vista YT.
    if (currentMode == LibraryMode::YouTube && youtubeView != nullptr)
    {
        youtubeView->navigateResults(delta);
        return;
    }

    // P88: en modo USB la rueda navega carpetas o pistas de la vista USB.
    if (currentMode == LibraryMode::USB && usbView != nullptr)
    {
        usbView->browseNavigate(delta);
        return;
    }

    if (isBrowsingFolders)
    {
        folderTree.navigateFolders(delta);
    }
    else
    {
        int numRows = getNumRows();
        if (numRows <= 0)
            return;

        int curRow = table.getSelectedRow();
        if (curRow < 0)
            curRow = 0;
        else
            curRow = juce::jlimit(0, numRows - 1, curRow + delta);

        table.selectRow(curRow, false, true);
        table.scrollToEnsureRowIsOnscreen(curRow);
    }
    repaint();
}

void LibraryComponent::handleBrowseClick()
{
    // P78: enter (browser_push) en YouTube dispara la búsqueda del texto actual.
    if (currentMode == LibraryMode::YouTube && youtubeView != nullptr)
    {
        youtubeView->runSearchFromBox();
        return;
    }

    // P88: push en USB alterna el foco carpeta↔tabla de la vista USB.
    if (currentMode == LibraryMode::USB && usbView != nullptr)
    {
        usbView->browsePush();
        return;
    }

    if (isBrowsingFolders)
    {
        // If current folder has subfolders: expand/collapse it
        bool expandedOrCollapsed = folderTree.toggleExpandCurrentFolder();
        if (!expandedOrCollapsed)
        {
            // Leaf folder: switch focus directly to track table
            isBrowsingFolders = false;
            if (table.getSelectedRow() < 0 && getNumRows() > 0)
            {
                table.selectRow(0, false, true);
                table.scrollToEnsureRowIsOnscreen(0);
            }
        }
    }
    else
    {
        // In song list: toggle back to browsing folder tree
        isBrowsingFolders = true;
    }
    repaint();
}

juce::File LibraryComponent::getSelectedTrackFile() const
{
    int row = table.getSelectedRow();
    if (row >= 0 && row < static_cast<int>(filteredTracks.size()))
    {
        return filteredTracks[static_cast<size_t>(row)].file;
    }
    if (!filteredTracks.empty())
    {
        return filteredTracks[0].file;
    }
    return {};
}

std::optional<TrackItem> LibraryComponent::getSelectedTrackItemForRecommendation() const
{
    if (currentMode != LibraryMode::Local)
        return std::nullopt;
    const int row = table.getSelectedRow();
    if (row >= 0 && row < static_cast<int>(filteredTracks.size()))
    {
        const auto& item = filteredTracks[static_cast<size_t>(row)];
        if (item.file.existsAsFile() && item.bpm >= 20.0)
            return item;
    }
    return std::nullopt;
}

void LibraryComponent::loadSelectedTrack(int deckIndex)
{
    // P78: load d1/d2 en YouTube carga el resultado resaltado en el deck.
    if (currentMode == LibraryMode::YouTube && youtubeView != nullptr)
    {
        youtubeView->loadSelectedToDeck(deckIndex);
        return;
    }

    // P88: load d1/d2 en USB carga la pista seleccionada de la vista USB.
    if (currentMode == LibraryMode::USB && usbView != nullptr)
    {
        usbView->browseLoad(deckIndex);
        return;
    }

    int row = table.getSelectedRow();
    if (row < 0 && !filteredTracks.empty())
    {
        row = 0;
        table.selectRow(0, false, true);
    }

    if (row >= 0 && row < static_cast<int>(filteredTracks.size()) && onLoadTrack)
    {
        onLoadTrack(deckIndex, filteredTracks[static_cast<size_t>(row)].file);
    }
}

void LibraryComponent::updateTrackBpmAndKey(const juce::File& file, double bpm, const juce::String& key, double duration)
{
    if (bpm <= 0.0 && (key.isEmpty() || key == "--") && duration <= 0.0)
        return;

    LibraryCacheManager::getInstance().updateBpmAndKey(file, bpm, key, duration);

    bool updated = false;
    for (auto& t : allTracks)
    {
        if (t.file == file)
        {
            if (bpm > 0.0) t.bpm = bpm;
            if (key.isNotEmpty() && key != "--") t.key = key;
            if (duration > 0.0) t.duration = duration;
            updated = true;
            break;
        }
    }

    for (auto& t : filteredTracks)
    {
        if (t.file == file)
        {
            if (bpm > 0.0) t.bpm = bpm;
            if (key.isNotEmpty() && key != "--") t.key = key;
            if (duration > 0.0) t.duration = duration;
            updated = true;
            break;
        }
    }

    bool queueAnalysisUpdated = false;
    for (auto& t : automixQueue)
    {
        if (t.file == file)
        {
            const bool hadMissingMeta = t.pendingInitialAnalysisReeval && (t.bpm < 20.0 || t.key.isEmpty() || t.key == "--" || t.beatDetectorVersion <= 0);
            if (bpm > 0.0)
            {
                t.bpm = bpm;
                if (t.beatDetectorVersion <= 0)
                    t.beatDetectorVersion = 1;
            }
            if (key.isNotEmpty() && key != "--") t.key = key;
            if (duration > 0.0) t.duration = duration;
            if (hadMissingMeta && t.bpm >= 20.0)
            {
                t.pendingInitialAnalysisReeval = false;
                queueAnalysisUpdated = true;
            }
            updated = true;
        }
    }

    if (queueAnalysisUpdated && automixRunning && onAutomixPendingAnalysisUpdated)
        onAutomixPendingAnalysisUpdated(file);

    if (updated)
    {
        tableNeedsRepaint = true;
        if (!isTimerRunning())
            startTimer(500);
    }
}

void LibraryComponent::updateTrackStructure(const juce::File& file, const juce::String& signature,
                                            const std::vector<TrackSection>& sections)
{
    bool updated = false;
    for (auto* list : { &allTracks, &filteredTracks, &automixQueue })
    {
        for (auto& t : *list)
        {
            if (t.file == file)
            {
                t.structureSignature = signature;
                t.sections = sections;
                updated = true;
                break;
            }
        }
    }

    if (updated)
    {
        // Si el orden activo es ESTRUCTURA las filas pueden cambiar de sitio.
        applySorting();
        tableNeedsRepaint = true;
        if (!isTimerRunning())
            startTimer(500);
    }
}

void LibraryComponent::updateTrackBpm(const juce::File& file, double bpm)
{
    if (bpm <= 0.0)
        return;
    updateTrackBpmAndKey(file, bpm, {});
}

void LibraryComponent::updateTrackKey(const juce::File& file, const juce::String& key)
{
    if (key.isEmpty() || key == "--")
        return;
    updateTrackBpmAndKey(file, 0.0, key);
}

void LibraryComponent::showAnalyzeFolderMenu()
{
    juce::PopupMenu menu;
    menu.addItem(1, LanguageManager::trUtf8("Analizar carpeta actual (solo faltantes)",
                                            "Analyze current folder (missing only)"));
    menu.addItem(2, LanguageManager::trUtf8("Re-analizar carpeta actual completa (forzar)",
                                            "Force re-analyze full current folder"));
    menu.addSeparator();
    menu.addItem(3, LanguageManager::trUtf8("Elegir carpeta del disco y analizar...",
                                            "Choose disk folder and analyze..."));

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(analyzeFolderBtn),
                       [safeThis = juce::Component::SafePointer<LibraryComponent>(this)](int res) {
        if (safeThis == nullptr || res == 0)
            return;

        if (res == 1)
            safeThis->analyzeFolderTracks(safeThis->currentSelectedFolder, false);
        else if (res == 2)
            safeThis->analyzeFolderTracks(safeThis->currentSelectedFolder, true);
        else if (res == 3)
        {
            safeThis->fileChooser = std::make_unique<juce::FileChooser>(
                LanguageManager::trUtf8("Seleccionar carpeta de música para analizar", "Select music folder to analyze"),
                juce::File::getSpecialLocation(juce::File::userMusicDirectory));
            safeThis->fileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [safeThis](const juce::FileChooser& chooser) {
                    if (safeThis == nullptr)
                        return;
                    auto folder = chooser.getResult();
                    if (!folder.isDirectory())
                        return;
                    safeThis->scanFolderRecursive(folder);
                    const auto tag = folder.getFileName();
                    safeThis->currentSelectedFolder = tag;
                    safeThis->folderTree.setSelectedFolder(tag);
                    juce::Timer::callAfterDelay(650, [safeThis, tag]() {
                        if (safeThis != nullptr)
                            safeThis->analyzeFolderTracks(tag, true);
                    });
                });
        }
    });
}

void LibraryComponent::analyzeFolderTracks(const juce::String& folderPath, bool forceReanalyze)
{
    if (bpmScanner == nullptr)
        return;

    int queued = 0;
    for (const auto& t : allTracks)
    {
        if (t.isDemo || !t.file.existsAsFile())
            continue;

        bool match = false;
        if (folderPath == "Todas las Pistas" || folderPath.isEmpty())
            match = true;
        else if (folderPath.startsWith("playlist:"))
        {
            const auto plPaths = PlaylistStore::getInstance().playlistPaths(folderPath.substring(9));
            match = plPaths.contains(t.file.getFullPathName());
        }
        else
        {
            match = (t.folder == folderPath)
                 || t.folder.startsWith(folderPath + " / ")
                 || (t.rootFolderPath == folderPath);
        }

        if (!match)
            continue;

        const bool missingData = (t.bpm <= 0.0 || t.beatDetectorVersion != BeatDetector::version
                                  || t.key == "--" || t.key.isEmpty() || t.sections.empty()
                                  || t.analysisVersion != TrackStructureAnalyzer::version);
        if (forceReanalyze || missingData)
        {
            bpmScanner->queueTrack(t.file, forceReanalyze);
            ++queued;
        }
        else
        {
            // Asegurar caché portable (si es externo) o legado local
            CachedTrackMetadata cached;
            if (LibraryCacheManager::getInstance().getTrack(t.file, cached))
            {
                if (!PortableCacheManager::getInstance().storeTrack(t.file, cached, false))
                    FolderCacheStore::writeEntry(t.file, cached);
            }
        }
    }

    if (queued > 0)
    {
        tableHeaderTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(154, 164, 180));
        tableHeaderTitle.setText(LanguageManager::trUtf8("Analizando BPM / Ritmo / Key: 0/", "Analyzing BPM / Beatgrid / Key: 0/")
                                 + juce::String(queued) + "...", juce::dontSendNotification);
    }
    else
    {
        tableHeaderTitle.setColour(juce::Label::textColourId, UiPalette::textSecondary);
        tableHeaderTitle.setText(LanguageManager::trUtf8("Caché oculto al día (.discnative_cache.json)",
                                                         "Hidden cache up to date (.discnative_cache.json)"),
                                 juce::dontSendNotification);
    }
}

void LibraryComponent::updateAnalyzeProgress(int done, int remaining)
{
    const int total = done + remaining;
    if (remaining > 0)
    {
        tableHeaderTitle.setColour(juce::Label::textColourId, juce::Colour::fromRGB(154, 164, 180));
        tableHeaderTitle.setText(LanguageManager::trUtf8("Analizando: ", "Analyzing: ")
                                 + juce::String(done) + "/" + juce::String(total)
                                 + LanguageManager::trUtf8(" (caché oculto)...", " (hidden cache)..."),
                                 juce::dontSendNotification);
    }
    else
    {
        LibraryCacheManager::getInstance().saveCache();
        PortableCacheManager::getInstance().flushAll();
        tableHeaderTitle.setColour(juce::Label::textColourId, UiPalette::textSecondary);
        tableHeaderTitle.setText(LanguageManager::trUtf8("Caché oculto guardado (", "Hidden cache saved (")
                                 + juce::String(done) + LanguageManager::trUtf8(" pistas)", " tracks)"),
                                 juce::dontSendNotification);
    }
}

int LibraryComponent::getBackgroundQueueCount() const
{
    int count = 0;
    if (bpmScanner != nullptr)
        count += bpmScanner->getPendingCount();
    if (isFolderSyncing)
        ++count;
    if (automixPrepThread != nullptr && automixPrepThread->isThreadRunning())
        ++count;
    return count;
}

