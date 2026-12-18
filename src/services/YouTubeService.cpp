#include "YouTubeService.h"
#include "SecretStore.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string>
#include <thread>
#include <mutex>
#include <map>
#include <unordered_set>

namespace
{
    juce::String extractYtText(const juce::var& node)
    {
        if (!node.isObject())
            return {};
        auto simple = node["simpleText"].toString();
        if (simple.isNotEmpty())
            return simple;
        auto runs = node["runs"];
        if (runs.isArray() && runs.size() > 0)
        {
            juce::String combined;
            for (int i = 0; i < runs.size(); ++i)
                combined << runs[i]["text"].toString();
            return combined;
        }
        return {};
    }

    int64_t parseViewCountText(const juce::String& vcText)
    {
        if (vcText.isEmpty())
            return 0;

        const auto lower = vcText.toLowerCase();
        double mult = 1.0;
        if (lower.contains("mil millones") || lower.contains("millardo")
            || lower.contains("millard") || lower.contains("billion")
            || lower.contains(" b ") || lower.endsWith(" b"))
            mult = 1e9;
        else if (lower.contains("millones") || lower.contains("millón")
                 || lower.contains("million") || lower.contains(" m ")
                 || lower.endsWith(" m"))
            mult = 1e6;
        else if (lower.contains("mil") || lower.contains("thousand")
                 || lower.contains(" k ") || lower.endsWith(" k"))
            mult = 1e3;
        else
        {
            // Compact forms without space, e.g. "1.2M views" or "450K views"
            for (int i = 0; i < lower.length(); ++i)
            {
                if (!juce::CharacterFunctions::isDigit(lower[i]))
                    continue;
                int j = i;
                while (j < lower.length()
                       && (juce::CharacterFunctions::isDigit(lower[j]) || lower[j] == '.' || lower[j] == ','))
                    ++j;
                if (j < lower.length())
                {
                    const auto suffix = lower[j];
                    if (suffix == 'b') { mult = 1e9; break; }
                    if (suffix == 'm') { mult = 1e6; break; }
                    if (suffix == 'k') { mult = 1e3; break; }
                }
                break;
            }
        }

        juce::String digits;
        for (int d = 0; d < vcText.length(); ++d)
        {
            const auto ch = vcText[d];
            if (juce::CharacterFunctions::isDigit(ch))
                digits += ch;
            else if (ch == '.' || ch == ',')
            {
                if (mult > 1.0)
                    digits += '.';
                // When mult == 1.0 (e.g. "1.234.567 vistas"), separators are thousands separators.
            }
            else if (digits.isNotEmpty())
                break;
        }

        if (digits.isEmpty())
            return 0;

        if (mult > 1.0)
            return static_cast<int64_t>(std::llround(digits.getDoubleValue() * mult));
        return digits.getLargeIntValue();
    }

    bool isExtendedDjTitle(const juce::String& lowerTitle)
    {
        return lowerTitle.contains("extended")
            || lowerTitle.contains("extended mix")
            || lowerTitle.contains("intro outro")
            || lowerTitle.contains("intro/outro")
            || lowerTitle.contains("club mix")
            || lowerTitle.contains("dj edit")
            || lowerTitle.contains("club edit");
    }

    bool isNoiseOrShortCandidate(const YouTubeSearchResult& r, bool allowLive, bool allowSetOrMix)
    {
        const auto lt = r.title.toLowerCase();
        if (lt.contains("#short") || lt.contains("shorts") || lt.contains("reaction")
            || lt.contains("tutorial") || lt.contains("tiktok") || lt.contains("podcast")
            || lt.contains("entrevista") || lt.contains("interview"))
            return true;

        if (!allowSetOrMix && (r.durationSeconds > 720
            || lt.contains("full set") || lt.contains("dj set") || lt.contains("megamix")
            || lt.contains("1 hour") || lt.contains("2 hours")
            || lt.contains("mixtape") || lt.contains("enganche") || lt.contains("enganchado")))
            return true;

        if (!allowLive && (lt.contains("en vivo") || lt.contains("live at")
            || lt.contains("live from") || lt.contains("(live)")))
            return true;

        return false;
    }

    double scoreYouTubeCandidate(const YouTubeSearchResult& r,
                                 const juce::String& normArtist,
                                 const juce::String& normTitle,
                                 const juce::StringArray& queryTokens,
                                 bool allowDerivatives)
    {
        const auto lt = r.title.toLowerCase();
        const auto la = r.artist.toLowerCase();

        double score = 0.0;
        if (r.viewCount > 0)
            score += std::log10(static_cast<double>(std::max<int64_t>(1, r.viewCount))) * 8.0;

        // Bono de prioridad para versiones Extended legítimas en rango DJ (2:00 - 8:30 min).
        if (isExtendedDjTitle(lt) && r.durationSeconds >= 120 && r.durationSeconds <= 510)
        {
            if (r.viewCount >= 50000)
                score += 20.0;
            else if (r.viewCount >= 5000)
                score += 12.0;
            else if (r.viewCount == 0)
                score += 10.0;
            else
                score += 4.0;
        }

        if (lt.contains("official audio") || lt.contains("audio oficial"))
            score += 10.0;
        else if (lt.contains("official video") || lt.contains("video oficial") || lt.contains("official music video"))
            score += 8.0;
        if (la.endsWith("- topic"))
            score += 6.0;

        if (normArtist.isNotEmpty() && (la.contains(normArtist) || lt.contains(normArtist)))
            score += 16.0;
        if (normTitle.isNotEmpty() && lt.contains(normTitle))
            score += 20.0;

        if (!queryTokens.isEmpty())
        {
            const auto combined = lt + " " + la;
            int hits = 0;
            for (const auto& tok : queryTokens)
                if (tok.length() >= 2 && combined.contains(tok))
                    ++hits;
            score += (static_cast<double>(hits) / static_cast<double>(queryTokens.size())) * 20.0;
        }

        if (!allowDerivatives
            && (lt.contains("cover") || lt.contains("karaoke") || lt.contains("instrumental")
                || lt.contains("slowed") || lt.contains("nightcore") || lt.contains("8d audio")
                || lt.contains("sped up") || lt.contains("reverb")))
        {
            score -= 35.0;
        }

        return score;
    }
}

juce::File YouTubeService::getSettingsFile()
{
    auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                       .getChildFile("DiscNativePro");
    if (!appData.exists())
        appData.createDirectory();
    return appData.getChildFile("settings.json");
}

juce::String YouTubeService::getApiKey()
{
    const auto secureValue = SecretStore::read("youtube");
    if (secureValue.isNotEmpty())
        return secureValue.trim();

    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("youtubeApiKey"))
        {
            auto legacyValue = json["youtubeApiKey"].toString().trim();
            if (legacyValue.isNotEmpty() && SecretStore::write("youtube", legacyValue))
            {
                if (auto* obj = json.getDynamicObject())
                {
                    obj->removeProperty("youtubeApiKey");
                    file.replaceWithText(juce::JSON::toString(json));
                }
            }
            return legacyValue;
        }
    }
    return {};
}

void YouTubeService::setApiKey(const juce::String& key)
{
    const auto trimmedKey = key.trim();
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
    {
        json = juce::JSON::parse(file);
    }
    if (!json.isObject())
    {
        json = juce::var(new juce::DynamicObject());
    }

    if (auto* obj = json.getDynamicObject())
    {
        if (trimmedKey.isNotEmpty())
        {
            if (SecretStore::write("youtube", trimmedKey))
                obj->removeProperty("youtubeApiKey");
            else
                obj->setProperty("youtubeApiKey", trimmedKey);
        }
        else
        {
            SecretStore::remove("youtube");
            obj->removeProperty("youtubeApiKey");
        }
    }

    file.replaceWithText(juce::JSON::toString(json));
}

void YouTubeService::migrateLegacySecret()
{
    auto file = getSettingsFile();
    if (!file.existsAsFile())
        return;

    auto json = juce::JSON::parse(file);
    if (!json.isObject())
        return;

    auto* obj = json.getDynamicObject();
    if (obj == nullptr)
        return;

    const auto account = juce::String("youtube");
    const auto legacy = json.hasProperty("youtubeApiKey") ? json["youtubeApiKey"].toString().trim() : juce::String();

    bool changed = false;
    if (legacy.isNotEmpty())
    {
        if (SecretStore::read(account).isNotEmpty() || SecretStore::write(account, legacy))
        {
            obj->removeProperty("youtubeApiKey");
            changed = true;
        }
    }
    else if (json.hasProperty("youtubeApiKey"))
    {
        obj->removeProperty("youtubeApiKey");
        changed = true;
    }

    if (changed)
        file.replaceWithText(juce::JSON::toString(json));
}

bool YouTubeService::hasApiKey()
{
    return getApiKey().isNotEmpty();
}

bool YouTubeService::isVideoAutoplayEnabled()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("youtubeAutoplay"))
            return (bool)json["youtubeAutoplay"];
    }
    return true; // default ON: conserva el comportamiento actual
}

void YouTubeService::setVideoAutoplayEnabled(bool enabled)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("youtubeAutoplay", enabled);

    file.replaceWithText(juce::JSON::toString(json));
}

bool YouTubeService::isAudioPlaybackMode()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("youtubePlaybackMode"))
            return json["youtubePlaybackMode"].toString().equalsIgnoreCase("audio");
    }
    return true; // Solo Audio por defecto: pasa directo por DeckPlayer + DjMixer + AutomixTransitionEngine
}

void YouTubeService::setAudioPlaybackMode(bool audioMode)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("youtubePlaybackMode", audioMode ? "audio" : "video");

    file.replaceWithText(juce::JSON::toString(json));
}

bool YouTubeService::isSaveDownloadsEnabled()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("saveDownloadedTracks"))
            return (bool)json["saveDownloadedTracks"];
    }
    return true; // P80: por defecto el botón Descargar guarda en disco (toggle lo puede desactivar)
}

void YouTubeService::setSaveDownloadsEnabled(bool enabled)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("saveDownloadedTracks", enabled);

    file.replaceWithText(juce::JSON::toString(json));
}

bool YouTubeService::isFollowControllerAudioEnabled()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("followControllerAudio"))
            return (bool)json["followControllerAudio"];
    }
    return false; // P82: el comportamiento actual (no seguir a la controladora) es el default
}

void YouTubeService::setFollowControllerAudioEnabled(bool enabled)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("followControllerAudio", enabled);

    file.replaceWithText(juce::JSON::toString(json));
}

juce::File YouTubeService::getDefaultDownloadsFolder()
{
    return juce::File::getSpecialLocation(juce::File::userMusicDirectory)
               .getChildFile("DiscNativePro")
               .getChildFile("Downloads");
}

juce::File YouTubeService::getDownloadsFolder()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("downloadsFolder"))
        {
            auto path = json["downloadsFolder"].toString().trim();
            if (path.isNotEmpty())
                return juce::File(path);
        }
    }
    return getDefaultDownloadsFolder();
}

void YouTubeService::setDownloadsFolder(const juce::File& folder)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty("downloadsFolder", folder.getFullPathName());

    file.replaceWithText(juce::JSON::toString(json));
}

juce::String YouTubeService::sanitizeFilename(const juce::String& name)
{
    juce::String safe = name;
    safe = safe.replaceCharacter('/', '-');
    safe = safe.replaceCharacter(':', '-');
    safe = safe.replaceCharacter('\\', '-');
    safe = safe.replaceCharacter('*', ' ');
    safe = safe.replaceCharacter('?', ' ');
    safe = safe.replaceCharacter('"', '\'');
    safe = safe.replaceCharacter('<', ' ');
    safe = safe.replaceCharacter('>', ' ');
    safe = safe.replaceCharacter('|', '-');
    safe = safe.trim();
    if (safe.isEmpty())
        safe = "Track";
    return safe;
}

juce::String YouTubeService::extractVideoId(const juce::String& input)
{
    auto clean = input.trim();
    if (clean.isEmpty()) return {};

    // 1. Direct 11-character ID
    if (clean.length() == 11 && clean.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-"))
        return clean;

    // 2. Standard ?v= or &v=
    int vIdx = clean.indexOf("v=");
    if (vIdx >= 0)
    {
        auto sub = clean.substring(vIdx + 2);
        int amp = sub.indexOfAnyOf("&?/");
        if (amp >= 0) sub = sub.substring(0, amp);
        if (sub.length() >= 11) return sub.substring(0, 11);
    }

    // 3. Shortened youtu.be/
    int beIdx = clean.indexOf("youtu.be/");
    if (beIdx >= 0)
    {
        auto sub = clean.substring(beIdx + 9);
        int q = sub.indexOfAnyOf("?&/");
        if (q >= 0) sub = sub.substring(0, q);
        if (sub.length() >= 11) return sub.substring(0, 11);
    }

    // 4. Shorts / Embed / Live
    const char* prefixes[] = { "/shorts/", "/embed/", "/live/" };
    for (const char* prefix : prefixes)
    {
        int pIdx = clean.indexOf(prefix);
        if (pIdx >= 0)
        {
            auto sub = clean.substring(pIdx + (int)strlen(prefix));
            int q = sub.indexOfAnyOf("?&/");
            if (q >= 0) sub = sub.substring(0, q);
            if (sub.length() >= 11) return sub.substring(0, 11);
        }
    }

    return {};
}

YouTubeSearchResult YouTubeService::getVideoDetails(const juce::String& videoIdOrUrl)
{
    auto vidId = extractVideoId(videoIdOrUrl);
    if (vidId.isEmpty())
        vidId = videoIdOrUrl.trim();

    YouTubeSearchResult result;
    result.id = vidId;
    result.title = "YouTube Video (" + vidId + ")";
    result.artist = "YouTube";
    result.thumbnailUrl = "https://i.ytimg.com/vi/" + vidId + "/hqdefault.jpg";
    result.durationSeconds = 210;
    result.durationText = "3:30";

    // Attempt lightweight oembed lookup
    auto oembedUrl = "https://noembed.com/embed?url=https://www.youtube.com/watch?v=" + vidId;
    juce::URL url(oembedUrl);
    std::unique_ptr<juce::InputStream> stream(url.createInputStream(
        juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
            .withConnectionTimeoutMs(3000)));

    if (stream != nullptr)
    {
        auto json = juce::JSON::parse(stream->readEntireStreamAsString());
        if (json.isObject())
        {
            auto t = json["title"].toString();
            auto a = json["author_name"].toString();
            if (t.isNotEmpty()) result.title = t;
            if (a.isNotEmpty()) result.artist = a;
        }
    }

    result.thumbnailUrl = "https://i.ytimg.com/vi/" + vidId + "/mqdefault.jpg";
    return result;
}

namespace
{
// Descarga una página de YouTube (watch o results) con la misma técnica que searchPublic
juce::String downloadYouTubePage(const juce::String& pageUrl)
{
    juce::String html;

#if !JUCE_WINDOWS
    // curl sin shell (argumentos separados: sin interpolación de comandos).
    juce::ChildProcess curlProc;
    juce::StringArray curlArgs { "curl", "-s", "-L", "--max-time", "6",
                                 "-H", "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36",
                                 "-H", "Accept-Language: es,en-US;q=0.9,en;q=0.8",
                                 pageUrl };
    if (curlProc.start(curlArgs))
        html = curlProc.readAllProcessOutput();
#endif

    if (html.isEmpty())
    {
        juce::URL url(pageUrl);
        juce::String extraHeaders =
#if JUCE_WINDOWS
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/122.0.0.0 Safari/537.36\r\n"
#else
            "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
#endif
            "Accept-Language: es,en-US;q=0.9,en;q=0.8\r\n";

        std::unique_ptr<juce::InputStream> stream(url.createInputStream(
            juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                .withConnectionTimeoutMs(8000)
                .withExtraHeaders(extraHeaders)));

        if (stream != nullptr)
            html = stream->readEntireStreamAsString();
    }

    return html;
}

// Extrae el JSON de ytInitialData del HTML (misma técnica que searchPublic)
juce::var parseInitialData(const juce::String& html)
{
    if (html.isEmpty())
        return {};

    const char* raw = html.toRawUTF8();
    const char* pData = strstr(raw, "var ytInitialData = {");
    if (pData == nullptr)
        pData = strstr(raw, "ytInitialData = {");
    if (pData == nullptr)
        return {};

    const char* pStart = strchr(pData, '{');
    if (pStart == nullptr)
        return {};

    const char* pEndTag = strstr(pStart, "</script>");
    if (pEndTag == nullptr)
        return {};

    const char* pEnd = pEndTag;
    while (pEnd > pStart && (*(pEnd - 1) == ';' || *(pEnd - 1) == ' ' || *(pEnd - 1) == '\n' || *(pEnd - 1) == '\r' || *(pEnd - 1) == '\t'))
        pEnd--;

    if (pEnd <= pStart)
        return {};

    return juce::JSON::parse(juce::String::fromUTF8(pStart, static_cast<int>(pEnd - pStart)));
}

juce::String rendererTitle(const juce::var& vr)
{
    auto runs = vr["title"]["runs"];
    if (runs.isArray() && runs.size() > 0)
        return runs[0]["text"].toString();
    return vr["title"]["simpleText"].toString();
}

juce::String rendererChannel(const juce::var& vr)
{
    auto byline = vr["longBylineText"]["runs"];
    if (byline.isArray() && byline.size() > 0)
        return byline[0]["text"].toString();
    auto owner = vr["ownerText"]["runs"];
    if (owner.isArray() && owner.size() > 0)
        return owner[0]["text"].toString();
    auto shortByline = vr["shortBylineText"]["runs"];
    if (shortByline.isArray() && shortByline.size() > 0)
        return shortByline[0]["text"].toString();
    return {};
}

// ponytail: caché de sesión (sin TTL; Up Next es estable durante un set).
// Evita re-scrapear al regenerar sobre la misma pista.
struct SignalsCache
{
    std::mutex mutex;
    std::map<std::string, juce::StringArray> related;
    std::map<std::string, juce::StringArray> tags;
};

SignalsCache& signalsCache()
{
    static SignalsCache cache;
    return cache;
}
} // namespace

juce::StringArray YouTubeService::getRelatedVideos(const juce::String& videoId, int maxResults)
{
    juce::StringArray related;
    auto vid = extractVideoId(videoId);
    if (vid.isEmpty() || maxResults <= 0)
        return related;

    {
        std::lock_guard<std::mutex> lock(signalsCache().mutex);
        auto it = signalsCache().related.find(vid.toStdString());
        if (it != signalsCache().related.end())
        {
            for (int i = 0; i < it->second.size() && related.size() < maxResults; ++i)
                related.add(it->second[i]);
            return related;
        }
    }

    auto data = parseInitialData(downloadYouTubePage("https://www.youtube.com/watch?v=" + vid));
    if (!data.isObject())
        return related;

    auto results = data["contents"]["twoColumnWatchNextResults"]["secondaryResults"]["secondaryResults"]["results"];
    if (!results.isArray())
        return related;

    for (int i = 0; i < results.size() && related.size() < maxResults; ++i)
    {
        auto vr = results[i]["compactVideoRenderer"];
        if (!vr.isObject())
            continue; // playlists, ads, shorts shelves: se ignoran

        auto title = rendererTitle(vr);
        if (title.isEmpty())
            continue;

        auto channel = rendererChannel(vr);
        related.add(channel.isNotEmpty() ? title + juce::String::fromUTF8(" — ") + channel : title);
    }

    {
        std::lock_guard<std::mutex> lock(signalsCache().mutex);
        signalsCache().related[vid.toStdString()] = related;
    }

    return related;
}

juce::StringArray YouTubeService::getVideoTags(const juce::String& videoId)
{
    juce::StringArray tags;
    auto vid = extractVideoId(videoId);
    auto apiKey = getApiKey();
    if (vid.isEmpty() || apiKey.isEmpty())
        return tags;

    {
        std::lock_guard<std::mutex> lock(signalsCache().mutex);
        auto it = signalsCache().tags.find(vid.toStdString());
        if (it != signalsCache().tags.end())
            return it->second;
    }

    juce::URL url("https://www.googleapis.com/youtube/v3/videos?part=snippet&id=" + vid + "&key=" + apiKey);
    std::unique_ptr<juce::InputStream> stream(url.createInputStream(
        juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
            .withConnectionTimeoutMs(8000)));
    if (stream == nullptr)
        return tags;

    auto json = juce::JSON::parse(stream->readEntireStreamAsString());
    if (!json.isObject())
        return tags;

    auto items = json["items"];
    if (!items.isArray() || items.size() == 0)
        return tags;

    auto tagList = items[0]["snippet"]["tags"];
    if (tagList.isArray())
    {
        for (int i = 0; i < tagList.size() && tags.size() < 10; ++i)
        {
            auto t = tagList[i].toString().trim();
            if (t.isNotEmpty())
                tags.add(t);
        }
    }

    {
        std::lock_guard<std::mutex> lock(signalsCache().mutex);
        signalsCache().tags[vid.toStdString()] = tags;
    }

    return tags;
}

YouTubeService::AudienceSignals YouTubeService::getAudienceSignals(const juce::String& videoId)
{
    AudienceSignals signals;

    // Related (scrape ≤6s) y tags (API ≤8s) son independientes: en paralelo
    std::thread relatedThread([&signals, videoId]() {
        signals.related = getRelatedVideos(videoId, 8);
    });
    std::thread tagsThread([&signals, videoId]() {
        signals.tags = getVideoTags(videoId);
    });
    relatedThread.join();
    tagsThread.join();

    return signals;
}

void YouTubeService::prefetchAudienceSignals(const juce::String& videoId)
{
    auto vid = extractVideoId(videoId);
    if (vid.isEmpty())
        return;

    {
        std::lock_guard<std::mutex> lock(signalsCache().mutex);
        if (signalsCache().related.find(vid.toStdString()) != signalsCache().related.end())
            return; // ya en caché: evita spawn de hilos en cada tick de 0.5s
    }

    juce::Thread::launch([vid]() {
        getAudienceSignals(vid);
    });
}

std::vector<YouTubeSearchResult> YouTubeService::search(const juce::String& query)
{
    auto q = query.trim();
    if (q.isEmpty()) return {};

    // Check if input is a direct video ID or URL
    auto directId = extractVideoId(q);
    if (directId.isNotEmpty())
    {
        return { getVideoDetails(directId) };
    }

    auto apiKey = getApiKey();
    if (apiKey.isNotEmpty())
    {
        auto results = searchOfficialApi(q, apiKey);
        if (!results.empty())
            return results;
    }

    return searchPublic(q);
}

void YouTubeService::searchAsync(const juce::String& query,
                                 std::function<void(const std::vector<YouTubeSearchResult>&)> onComplete)
{
    juce::Thread::launch([query, onComplete]() {
        auto res = search(query);
        juce::MessageManager::callAsync([onComplete, res]() {
            if (onComplete) onComplete(res);
        });
    });
}

std::vector<YouTubeSearchResult> YouTubeService::searchPublic(const juce::String& query)
{
    std::vector<YouTubeSearchResult> results;

    juce::String html;

#if !JUCE_WINDOWS
    // curl sin shell (argumentos separados: sin interpolación de comandos ni quoting manual).
    juce::ChildProcess curlProc;
    juce::StringArray curlArgs { "curl", "-s", "-L", "--max-time", "6",
                                 "-H", "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36",
                                 "-H", "Accept-Language: es,en-US;q=0.9,en;q=0.8",
                                 "https://www.youtube.com/results?search_query=" + juce::URL::addEscapeChars(query, true) };
    if (curlProc.start(curlArgs))
        html = curlProc.readAllProcessOutput();
#endif

    // On Windows (or fallback on macOS), use native juce::URL in-memory streaming
    // to avoid spawning visible cmd.exe console windows
    if (html.isEmpty())
    {
        juce::String urlStr = "https://www.youtube.com/results?search_query=" + juce::URL::addEscapeChars(query, true);
        juce::URL url(urlStr);
        juce::String extraHeaders =
#if JUCE_WINDOWS
            "User-Agent: Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/122.0.0.0 Safari/537.36\r\n"
#else
            "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/120.0.0.0 Safari/537.36\r\n"
#endif
            "Accept-Language: es,en-US;q=0.9,en;q=0.8\r\n";

        std::unique_ptr<juce::InputStream> stream(url.createInputStream(
            juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                .withConnectionTimeoutMs(8000)
                .withExtraHeaders(extraHeaders)));

        if (stream != nullptr)
            html = stream->readEntireStreamAsString();
    }

    if (html.isEmpty())
        return results;

    const char* raw = html.toRawUTF8();
    const char* pData = strstr(raw, "var ytInitialData = {");
    if (pData == nullptr)
        pData = strstr(raw, "ytInitialData = {");

    if (pData == nullptr)
        return results;

    const char* pStart = strchr(pData, '{');
    if (pStart == nullptr)
        return results;

    const char* pEndTag = strstr(pStart, "</script>");
    if (pEndTag == nullptr)
        return results;

    const char* pEnd = pEndTag;
    while (pEnd > pStart && (*(pEnd - 1) == ';' || *(pEnd - 1) == ' ' || *(pEnd - 1) == '\n' || *(pEnd - 1) == '\r' || *(pEnd - 1) == '\t'))
    {
        pEnd--;
    }

    if (pEnd <= pStart)
        return results;

    auto jsonString = juce::String::fromUTF8(pStart, static_cast<int>(pEnd - pStart));
    auto data = juce::JSON::parse(jsonString);

    if (!data.isObject())
        return results;

    auto sectionList = data["contents"]["twoColumnSearchResultsRenderer"]["primaryContents"]["sectionListRenderer"]["contents"];
    if (!sectionList.isArray())
        return results;

    for (int s = 0; s < sectionList.size() && results.size() < 30; ++s)
    {
        auto itemSection = sectionList[s]["itemSectionRenderer"]["contents"];
        if (!itemSection.isArray())
            continue;

        for (int i = 0; i < itemSection.size() && results.size() < 30; ++i)
        {
            auto item = itemSection[i];
            if (item.hasProperty("videoRenderer"))
            {
                auto vr = item["videoRenderer"];
                auto vidId = vr["videoId"].toString();
                if (vidId.isEmpty()) continue;

                YouTubeSearchResult res;
                res.id = vidId;

                // Title
                res.title = extractYtText(vr["title"]);
                if (res.title.isEmpty())
                    res.title = "YouTube Video (" + vidId + ")";

                // Channel / Artist
                res.artist = extractYtText(vr["ownerText"]);
                if (res.artist.isEmpty())
                    res.artist = extractYtText(vr["longBylineText"]);
                if (res.artist.isEmpty())
                    res.artist = "YouTube Creator";

                // Duration
                res.durationText = extractYtText(vr["lengthText"]);
                if (res.durationText.isNotEmpty())
                {
                    auto parts = juce::StringArray::fromTokens(res.durationText, ":", "");
                    if (parts.size() == 2)
                        res.durationSeconds = parts[0].getIntValue() * 60 + parts[1].getIntValue();
                    else if (parts.size() == 3)
                        res.durationSeconds = parts[0].getIntValue() * 3600 + parts[1].getIntValue() * 60 + parts[2].getIntValue();
                    else
                        res.durationSeconds = 180;
                }
                else
                {
                    res.durationSeconds = 180;
                    res.durationText = "3:00";
                }

                // Fecha de publicación relativa ("hace 2 años")
                res.publishedText = extractYtText(vr["publishedTimeText"]);

                // Reproducciones: viewCountText / shortViewCountText
                auto vcText = extractYtText(vr["viewCountText"]);
                if (vcText.isEmpty())
                    vcText = extractYtText(vr["shortViewCountText"]);
                res.viewCount = parseViewCountText(vcText);

                // Thumbnail (always clean 16:9 JPEG)
                res.thumbnailUrl = "https://i.ytimg.com/vi/" + vidId + "/mqdefault.jpg";

                results.push_back(res);
            }
        }
    }

    const auto normQuery = query.toLowerCase().trim();
    const bool allowLive = normQuery.contains("live") || normQuery.contains("en vivo");
    const bool allowSetOrMix = normQuery.contains("set") || normQuery.contains("mix")
                            || normQuery.contains("session") || normQuery.contains("hour");
    const bool allowDerivatives = normQuery.contains("cover") || normQuery.contains("karaoke")
                               || normQuery.contains("instrumental") || normQuery.contains("slowed")
                               || normQuery.contains("nightcore");

    juce::StringArray qTokens;
    qTokens.addTokens(normQuery, " -_.,/()", "\"");
    qTokens.removeEmptyStrings();

    std::vector<YouTubeSearchResult> filtered;
    filtered.reserve(results.size());
    for (const auto& r : results)
    {
        if (!allowSetOrMix && r.durationSeconds < 45)
            continue; // descarta #shorts
        if (isNoiseOrShortCandidate(r, allowLive, allowSetOrMix))
            continue;
        filtered.push_back(r);
    }

    if (!filtered.empty())
        results = std::move(filtered);

    std::stable_sort(results.begin(), results.end(),
        [&normQuery, &qTokens, allowDerivatives](const YouTubeSearchResult& a, const YouTubeSearchResult& b) {
            const double sa = scoreYouTubeCandidate(a, {}, normQuery, qTokens, allowDerivatives);
            const double sb = scoreYouTubeCandidate(b, {}, normQuery, qTokens, allowDerivatives);
            return sa > sb;
        });

    if (results.size() > 20)
        results.resize(20);

    return results;
}

std::vector<YouTubeSearchResult> YouTubeService::searchOfficialApi(const juce::String& query, const juce::String& apiKey)
{
    std::vector<YouTubeSearchResult> results;

    juce::String urlStr = "https://www.googleapis.com/youtube/v3/search?part=snippet&type=video&maxResults=20&q="
                        + juce::URL::addEscapeChars(query, true)
                        + "&key=" + apiKey;

    juce::URL url(urlStr);
    std::unique_ptr<juce::InputStream> stream(url.createInputStream(
        juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
            .withConnectionTimeoutMs(8000)));

    if (stream == nullptr)
        return results;

    auto json = juce::JSON::parse(stream->readEntireStreamAsString());
    if (!json.isObject())
        return results;

    auto items = json["items"];
    if (!items.isArray())
        return results;

    for (int i = 0; i < items.size(); ++i)
    {
        auto item = items[i];
        auto vidId = item["id"]["videoId"].toString();
        if (vidId.isEmpty()) continue;

        YouTubeSearchResult res;
        res.id = vidId;
        res.title = item["snippet"]["title"].toString();
        res.artist = item["snippet"]["channelTitle"].toString();
        res.durationSeconds = 210;
        res.durationText = "3:30";
        res.thumbnailUrl = "https://i.ytimg.com/vi/" + vidId + "/mqdefault.jpg";

        // Salvaguarda: esta ruta (solo con API key configurada) sí trae la fecha
        // absoluta. Se pinta en ISO para no dejar la columna vacía.
        auto publishedAt = item["snippet"]["publishedAt"].toString();
        if (publishedAt.isNotEmpty())
            res.publishedText = juce::Time::fromISO8601(publishedAt).formatted("%Y-%m-%d");

        results.push_back(res);
    }

    return results;
}

YouTubeSearchResult YouTubeService::searchRadioTrack(const juce::String& artist, const juce::String& title)
{
    const juce::String query = (artist.trim() + " - " + title.trim()).trim();
    if (query.isEmpty())
        return {};

    auto raw = searchPublic(query);

    // Evaluar si ya vino una versión Extended popular; si no, buscar explícitamente Extended.
    bool hasPopularExtended = false;
    for (const auto& r : raw)
    {
        if (r.durationSeconds >= 120 && r.durationSeconds <= 510
            && isExtendedDjTitle(r.title.toLowerCase())
            && r.viewCount >= 5000)
        {
            hasPopularExtended = true;
            break;
        }
    }

    if (!hasPopularExtended)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        auto extRaw = searchPublic(artist.trim() + " " + title.trim() + " extended");
        std::unordered_set<juce::String> seenIds;
        for (const auto& r : raw)
            if (r.id.isNotEmpty())
                seenIds.insert(r.id);
        for (const auto& r : extRaw)
            if (r.id.isNotEmpty() && seenIds.insert(r.id).second)
                raw.push_back(r);
    }

    if (raw.empty())
        raw = searchPublic(artist.trim() + " " + title.trim() + " official audio");
    if (raw.empty())
        return {};

    const auto normArtist = artist.toLowerCase().trim();
    const auto normTitle = title.toLowerCase().trim();
    const bool reqAsksLive = normTitle.contains("live") || normTitle.contains("en vivo");
    const bool reqAsksMix = normTitle.contains("mix") || normTitle.contains("remix") || normTitle.contains("session");
    const bool reqAsksDerivatives = normTitle.contains("cover") || normTitle.contains("karaoke")
                                 || normTitle.contains("instrumental") || normTitle.contains("slowed");

    juce::StringArray tokens;
    tokens.addTokens(normArtist + " " + normTitle, " -_.,/()", "\"");
    tokens.removeEmptyStrings();

    int bestIdx = -1;
    double bestScore = -1e9;

    for (size_t i = 0; i < raw.size(); ++i)
    {
        const auto& r = raw[i];
        if (r.id.isEmpty())
            continue;
        // Duración DJ razonable: 2:00 a 8:30 min (descarta sets largos >12 min, directos y shorts).
        if (r.durationSeconds < 120 || r.durationSeconds > 510)
            continue;
        if (isNoiseOrShortCandidate(r, reqAsksLive, reqAsksMix))
            continue;

        const double score = scoreYouTubeCandidate(r, normArtist, normTitle, tokens, reqAsksDerivatives);
        if (score > bestScore)
        {
            bestScore = score;
            bestIdx = static_cast<int>(i);
        }
    }

    if (bestIdx >= 0)
        return raw[static_cast<size_t>(bestIdx)];
    return {};
}
