#include "AIService.h"
#include "YouTubeService.h"
#include "SecretStore.h"
#include "LanguageManager.h"
#include "PerfMonitor.h"
#include "../audio/AudioEngine.h"
#include <juce_events/juce_events.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>

namespace
{
std::atomic<int> gSessionEnergyIntent { static_cast<int>(AIEnergyIntent::Auto) };
std::mutex gFetchedModelsMutex;
std::map<AIProvider, juce::StringArray> gFetchedModelsCache;

bool isGeminiChatModelCandidate(const juce::String& id)
{
    const auto lower = id.toLowerCase();
    if (!(lower.startsWith("gemini-") || lower.startsWith("gemma-")))
        return false;
    if (lower.contains("embedding") || lower.contains("imagen") || lower.contains("veo")
        || lower.contains("lyria") || lower.contains("tts") || lower.contains("audio")
        || lower.contains("robotics") || lower.contains("computer-use") || lower.contains("aqa"))
        return false;
    return true;
}

int scoreGeminiModelPriority(const juce::String& id)
{
    const auto lower = id.toLowerCase();
    int score = 0;
    if (lower.startsWith("gemini-")) score += 100;
    if (lower.contains("flash-lite")) score += 60;
    else if (lower.contains("flash")) score += 45;
    else if (lower.contains("pro")) score += 25;

    if (lower.contains("3.5")) score += 40;
    else if (lower.contains("3.0") || lower.startsWith("gemini-3")) score += 35;
    else if (lower.contains("2.5")) score += 25;
    else if (lower.contains("2.0")) score += 10;

    if (lower.contains("preview") || lower.contains("-exp")) score -= 12;
    if (lower.contains("latest")) score += 5;
    return score;
}

juce::String pickBestResolvedModel(AIProvider provider,
                                   const juce::String& requested,
                                   const juce::StringArray& fetched)
{
    juce::String cleanReq = requested.trim();
    if (cleanReq.startsWithIgnoreCase("models/"))
        cleanReq = cleanReq.substring(7);

    if (!fetched.isEmpty())
    {
        for (const auto& m : fetched)
        {
            if (m.equalsIgnoreCase(cleanReq))
                return m;
        }
        return fetched[0];
    }
    return cleanReq.isNotEmpty() ? cleanReq : AIService::getDefaultModel(provider);
}

bool executeGetJsonRequest(const juce::String& url,
                           const juce::String& headers,
                           int timeoutMs,
                           juce::String& outRawResponse,
                           int& outStatusCode)
{
    outRawResponse = {};
    outStatusCode = 0;
    auto request = juce::URL::createWithoutParsing(url);
    auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                       .withHttpRequestCmd("GET")
                       .withExtraHeaders(headers)
                       .withConnectionTimeoutMs(timeoutMs)
                       .withNumRedirectsToFollow(3)
                       .withStatusCode(&outStatusCode);
    auto stream = request.createInputStream(options);
    if (stream == nullptr)
        return false;
    outRawResponse = stream->readEntireStreamAsString();
    return outRawResponse.isNotEmpty();
}

bool isGenericArtistPlaceholder(const juce::String& normalizedArtist)
{
    return normalizedArtist.isEmpty()
        || normalizedArtist == "artista local"
        || normalizedArtist == "local artist"
        || normalizedArtist == "unknown"
        || normalizedArtist == "unknown artist"
        || normalizedArtist == "desconocido";
}

juce::StringArray tokenizeWords(const juce::String& normalized)
{
    juce::StringArray raw = juce::StringArray::fromTokens(normalized, " ", "");
    juce::StringArray out;
    for (const auto& t : raw)
    {
        auto trimmed = t.trim();
        if (trimmed.isNotEmpty())
            out.add(trimmed);
    }
    return out;
}

bool containsWordSequence(const juce::String& haystack, const juce::String& needle)
{
    if (needle.isEmpty() || haystack.isEmpty())
        return false;
    const juce::String paddedHay = " " + haystack + " ";
    const juce::String paddedNeedle = " " + needle + " ";
    return paddedHay.contains(paddedNeedle);
}

bool artistsCompatible(const juce::String& normTrackArtist,
                       const juce::String& normFileName,
                       const juce::String& normRecArtist)
{
    if (isGenericArtistPlaceholder(normRecArtist))
        return true;

    const bool trackArtistKnown = !isGenericArtistPlaceholder(normTrackArtist);
    if (trackArtistKnown)
    {
        if (normTrackArtist == normRecArtist
            || containsWordSequence(normTrackArtist, normRecArtist)
            || containsWordSequence(normRecArtist, normTrackArtist))
        {
            return true;
        }
    }

    if (normFileName.isNotEmpty() && containsWordSequence(normFileName, normRecArtist))
        return true;

    // Check shared significant artist tokens (length >= 3)
    const auto recTokens = tokenizeWords(normRecArtist);
    for (const auto& tok : recTokens)
    {
        if (tok.length() < 3 || tok == "the" || tok == "los" || tok == "las" || tok == "dj")
            continue;
        if ((trackArtistKnown && containsWordSequence(normTrackArtist, tok))
            || containsWordSequence(normFileName, tok))
        {
            return true;
        }
    }
    return false;
}

int camelotDistance(const juce::String& k1, const juce::String& k2)
{
    if (k1.isEmpty() || k2.isEmpty() || k1 == "--" || k2 == "--" || k1 == "YT" || k2 == "YT")
        return 99;
    auto s1 = k1.trim().toUpperCase();
    auto s2 = k2.trim().toUpperCase();
    if (s1 == s2)
        return 0;

    const int num1 = s1.retainCharacters("0123456789").getIntValue();
    const int num2 = s2.retainCharacters("0123456789").getIntValue();
    const juce::String let1 = s1.retainCharacters("AB");
    const juce::String let2 = s2.retainCharacters("AB");
    if (num1 < 1 || num1 > 12 || num2 < 1 || num2 > 12 || let1.isEmpty() || let2.isEmpty())
        return 99;

    if (num1 == num2 && let1 != let2)
        return 1;

    if (let1 == let2)
    {
        const int diff = std::abs(num1 - num2);
        const int circular = std::min(diff, 12 - diff);
        return circular;
    }
    return 99;
}

juce::String energyPromptInstruction(AIEnergyIntent intent)
{
    switch (intent)
    {
        case AIEnergyIntent::WarmUp:
            return juce::String::fromUTF8("Intención energética: WARM-UP (inicio de sesión, groove contenido, energía 4-6/10, evita drops agresivos o picos prematuros).");
        case AIEnergyIntent::Maintain:
            return juce::String::fromUTF8("Intención energética: MANTENER (sostener exactamente el nivel actual de intensidad y flujo de pista sin saltos bruscos).");
        case AIEnergyIntent::Build:
            return juce::String::fromUTF8("Intención energética: SUBIR (progresión ascendente gradual +1 a +2 puntos de energía, construyendo tensión hacia el clímax).");
        case AIEnergyIntent::Peak:
            return juce::String::fromUTF8("Intención energética: PEAK TIME (máxima energía 8-10/10, himnos de pista, drops contundentes y alto impacto en el público).");
        case AIEnergyIntent::CoolDown:
            return juce::String::fromUTF8("Intención energética: BAJAR (transición descendente / cierre elegante, reduce intensidad progresivamente a 3-6/10 manteniendo coherencia musical).");
        case AIEnergyIntent::Auto:
        default:
            return juce::String::fromUTF8("Intención energética: AUTO (mantener o elevar suavemente la energía según la vibra natural de la pista activa).");
    }
}
} // namespace

juce::File AIService::getSettingsFile()
{
    auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                       .getChildFile("DiscNativePro");
    if (!appData.exists())
        appData.createDirectory();
    return appData.getChildFile("settings.json");
}

AIProvider AIService::getProvider()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("aiProvider"))
        {
            auto p = json["aiProvider"].toString().toLowerCase();
            if (p == "openai") return AIProvider::OpenAI;
            if (p == "claude") return AIProvider::Claude;
            if (p == "deepseek") return AIProvider::DeepSeek;
            if (p == "openrouter") return AIProvider::OpenRouter;
            if (p == "local") return AIProvider::Local;
            return AIProvider::Gemini;
        }
    }
    return AIProvider::Gemini;
}

void AIService::setProvider(AIProvider provider)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        obj->setProperty("aiProvider", getProviderKeyName(provider));
    }
    file.replaceWithText(juce::JSON::toString(json));
}

juce::String AIService::getProviderName(AIProvider provider)
{
    switch (provider)
    {
        case AIProvider::Gemini:     return "Google Gemini";
        case AIProvider::OpenAI:     return "OpenAI (ChatGPT)";
        case AIProvider::Claude:     return "Anthropic Claude";
        case AIProvider::DeepSeek:   return "DeepSeek";
        case AIProvider::OpenRouter: return "OpenRouter";
        case AIProvider::Local:      return LanguageManager::trUtf8("Local / Custom (Ollama, LM Studio)", "Local / Custom (Ollama, LM Studio)");
    }
    return "Google Gemini";
}

juce::String AIService::getProviderKeyName(AIProvider provider)
{
    switch (provider)
    {
        case AIProvider::Gemini:     return "gemini";
        case AIProvider::OpenAI:     return "openai";
        case AIProvider::Claude:     return "claude";
        case AIProvider::DeepSeek:   return "deepseek";
        case AIProvider::OpenRouter: return "openrouter";
        case AIProvider::Local:      return "local";
    }
    return "gemini";
}

bool AIService::isValidModelName(const juce::String& model)
{
    if (model.isEmpty())
        return false;
    for (auto c : model)
    {
        const auto ch = (juce::juce_wchar) c;
        const bool allowed = juce::CharacterFunctions::isLetterOrDigit(ch)
                             || ch == '-' || ch == '_' || ch == '.' || ch == '/' || ch == ':';
        if (!allowed)
            return false;
    }
    return true;
}

juce::String AIService::getDefaultModel(AIProvider provider)
{
    switch (provider)
    {
        case AIProvider::Gemini:     return "gemini-3.5-flash-lite";
        case AIProvider::OpenAI:     return "gpt-4.1-mini";
        case AIProvider::Claude:     return "claude-haiku-4-5";
        case AIProvider::DeepSeek:   return "deepseek-chat";
        case AIProvider::OpenRouter: return "google/gemini-2.5-flash";
        case AIProvider::Local:      return "llama3.2";
    }
    return "gemini-3.5-flash-lite";
}

juce::StringArray AIService::getAvailableModels(AIProvider provider)
{
    {
        std::lock_guard<std::mutex> lock(gFetchedModelsMutex);
        auto it = gFetchedModelsCache.find(provider);
        if (it != gFetchedModelsCache.end() && !it->second.isEmpty())
            return it->second;
    }

    switch (provider)
    {
        case AIProvider::Gemini:
            return { "gemini-3.5-flash-lite", "gemini-2.5-flash-lite", "gemini-2.5-pro", "gemini-2.5-flash" };
        case AIProvider::OpenAI:
            return { "gpt-4.1-mini", "gpt-4o-mini", "gpt-4.1", "gpt-4o" };
        case AIProvider::Claude:
            return { "claude-haiku-4-5", "claude-sonnet-4-5", "claude-3-5-haiku-20241022" };
        case AIProvider::DeepSeek:
            return { "deepseek-chat", "deepseek-reasoner" };
        case AIProvider::OpenRouter:
            return { "google/gemini-2.5-flash", "anthropic/claude-haiku-4-5", "deepseek/deepseek-chat",
                     "openai/gpt-4.1-mini", "meta-llama/llama-3.3-70b-instruct" };
        case AIProvider::Local:
            return { "llama3.2", "qwen2.5", "mistral", "gemma3", "deepseek-r1:8b" };
    }
    return { getDefaultModel(provider) };
}

juce::StringArray AIService::fetchModelsSync(AIProvider provider,
                                             const juce::String& apiKey,
                                             const juce::String& localEndpoint,
                                             juce::String& outError)
{
    outError = {};
    const juce::String cleanKey = apiKey.trim();
    const juce::String cleanLocal = localEndpoint.trim().isNotEmpty() ? localEndpoint.trim() : getDefaultLocalEndpoint();

    if (provider != AIProvider::Local && cleanKey.isEmpty())
        return {};

    juce::String url;
    juce::String headers;

    if (provider == AIProvider::Gemini)
    {
        url = "https://generativelanguage.googleapis.com/v1beta/models?pageSize=100";
        headers = "x-goog-api-key: " + cleanKey;
    }
    else if (provider == AIProvider::OpenAI)
    {
        url = "https://api.openai.com/v1/models";
        headers = "Authorization: Bearer " + cleanKey;
    }
    else if (provider == AIProvider::DeepSeek)
    {
        url = "https://api.deepseek.com/models";
        headers = "Authorization: Bearer " + cleanKey;
    }
    else if (provider == AIProvider::Claude)
    {
        url = "https://api.anthropic.com/v1/models";
        headers = "x-api-key: " + cleanKey + "\r\nanthropic-version: 2023-06-01";
    }
    else if (provider == AIProvider::OpenRouter)
    {
        url = "https://openrouter.ai/api/v1/models";
        headers = "Authorization: Bearer " + cleanKey
                + "\r\nHTTP-Referer: https://discnativepro.app"
                + "\r\nX-Title: DiscNativePro";
    }
    else // Local (Ollama / LM Studio)
    {
        if (cleanLocal.endsWithIgnoreCase("/v1/chat/completions"))
            url = cleanLocal.dropLastCharacters(static_cast<int>(juce::String("/chat/completions").length())) + "/models";
        else if (cleanLocal.endsWithIgnoreCase("/chat/completions"))
            url = cleanLocal.dropLastCharacters(static_cast<int>(juce::String("/chat/completions").length())) + "/models";
        else
            url = cleanLocal.trimCharactersAtEnd("/") + "/v1/models";

        if (cleanKey.isNotEmpty())
            headers = "Authorization: Bearer " + cleanKey;
    }

    juce::String raw;
    int statusCode = 0;
    const int timeoutMs = (provider == AIProvider::Local) ? 5000 : 10000;
    executeGetJsonRequest(url, headers, timeoutMs, raw, statusCode);

    if (statusCode == 401 || statusCode == 403)
    {
        outError = LanguageManager::trUtf8("Clave API rechazada (HTTP ", "API key rejected (HTTP ")
                 + juce::String(statusCode) + ").";
        return {};
    }

    juce::StringArray models;
    auto parsed = juce::JSON::parse(raw);

    if (provider == AIProvider::Gemini && parsed.isObject() && parsed["models"].isArray())
    {
        std::vector<juce::String> candidates;
        if (auto* arr = parsed["models"].getArray())
        {
            for (const auto& entry : *arr)
            {
                if (!entry.isObject())
                    continue;

                bool supportsGenerate = false;
                if (auto* methods = entry["supportedGenerationMethods"].getArray())
                {
                    for (const auto& m : *methods)
                    {
                        if (m.toString() == "generateContent")
                        {
                            supportsGenerate = true;
                            break;
                        }
                    }
                }
                if (!supportsGenerate)
                    continue;

                juce::String name = entry["name"].toString().trim();
                if (name.startsWithIgnoreCase("models/"))
                    name = name.substring(7);
                if (name.isNotEmpty() && isGeminiChatModelCandidate(name))
                    candidates.push_back(name);
            }
        }

        std::sort(candidates.begin(), candidates.end(), [](const juce::String& a, const juce::String& b) {
            const int sa = scoreGeminiModelPriority(a);
            const int sb = scoreGeminiModelPriority(b);
            if (sa != sb)
                return sa > sb;
            return a.compareNatural(b) > 0;
        });

        for (const auto& c : candidates)
            models.addIfNotAlreadyThere(c);
    }
    else if (parsed.isObject() && parsed["data"].isArray())
    {
        if (auto* arr = parsed["data"].getArray())
        {
            for (const auto& entry : *arr)
            {
                if (!entry.isObject())
                    continue;
                const juce::String id = entry["id"].toString().trim();
                if (id.isEmpty())
                    continue;

                if (provider == AIProvider::OpenAI)
                {
                    const auto low = id.toLowerCase();
                    if (!(low.startsWith("gpt-") || low.startsWith("o1") || low.startsWith("o3")
                          || low.startsWith("o4") || low.startsWith("chatgpt-")))
                        continue;
                    if (low.contains("realtime") || low.contains("audio") || low.contains("transcribe")
                        || low.contains("tts") || low.contains("image") || low.contains("search"))
                        continue;
                }

                models.addIfNotAlreadyThere(id);
                if (provider == AIProvider::OpenRouter && models.size() >= 80)
                    break;
            }
        }
        if (provider == AIProvider::OpenAI || provider == AIProvider::DeepSeek)
            models.sort(true);
    }

    // Fallback a /api/tags nativo de Ollama si /v1/models no devolvió modelos locales
    if (provider == AIProvider::Local && models.isEmpty())
    {
        const int slashV1 = cleanLocal.indexOfIgnoreCase("/v1/");
        if (slashV1 > 0)
        {
            const juce::String tagsUrl = cleanLocal.substring(0, slashV1) + "/api/tags";
            juce::String tagsRaw;
            int tagsStatus = 0;
            if (executeGetJsonRequest(tagsUrl, {}, 4000, tagsRaw, tagsStatus))
            {
                auto tagsJson = juce::JSON::parse(tagsRaw);
                if (tagsJson.isObject() && tagsJson["models"].isArray())
                {
                    if (auto* arr = tagsJson["models"].getArray())
                    {
                        for (const auto& entry : *arr)
                        {
                            const juce::String name = entry["name"].toString().trim();
                            if (name.isNotEmpty())
                                models.addIfNotAlreadyThere(name);
                        }
                    }
                }
            }
        }
    }

    if (!models.isEmpty())
    {
        std::lock_guard<std::mutex> lock(gFetchedModelsMutex);
        gFetchedModelsCache[provider] = models;
    }
    return models;
}

juce::String AIService::getModel(AIProvider provider)
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject())
        {
            juce::Identifier propId("aiModel_" + getProviderKeyName(provider));
            if (json.hasProperty(propId))
            {
                auto m = json[propId].toString().trim();
                if (m.isNotEmpty())
                {
                    // Migrate obsolete non-existent Gemini presets transparently
                    if (provider == AIProvider::Gemini
                        && (m.equalsIgnoreCase("gemini-3.8-flash") || m.equalsIgnoreCase("gemini-3.6-flash")))
                    {
                        return getDefaultModel(provider);
                    }
                    return m;
                }
            }
        }
    }
    return getDefaultModel(provider);
}

void AIService::setModel(AIProvider provider, const juce::String& model)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        juce::Identifier propId("aiModel_" + getProviderKeyName(provider));
        auto m = model.trim();
        if (m.isNotEmpty())
            obj->setProperty(propId, m);
        else
            obj->removeProperty(propId);
    }
    file.replaceWithText(juce::JSON::toString(json));
}

juce::String AIService::getApiKey(AIProvider provider)
{
    const auto account = "ai/" + getProviderKeyName(provider);
    const auto secureValue = SecretStore::read(account);
    if (secureValue.isNotEmpty())
        return secureValue.trim();

    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject())
        {
            juce::Identifier propId("aiApiKey_" + getProviderKeyName(provider));
            if (json.hasProperty(propId))
            {
                auto legacyValue = json[propId].toString().trim();
                if (legacyValue.isNotEmpty() && SecretStore::write(account, legacyValue))
                {
                    if (auto* obj = json.getDynamicObject())
                    {
                        obj->removeProperty(propId);
                        file.replaceWithText(juce::JSON::toString(json));
                    }
                }
                return legacyValue;
            }
            // Fallback to generic aiApiKey if it's the current provider
            if (json.hasProperty("aiApiKey") && getProvider() == provider)
            {
                auto legacyValue = json["aiApiKey"].toString().trim();
                if (legacyValue.isNotEmpty() && SecretStore::write(account, legacyValue))
                {
                    if (auto* obj = json.getDynamicObject())
                    {
                        obj->removeProperty("aiApiKey");
                        file.replaceWithText(juce::JSON::toString(json));
                    }
                }
                return legacyValue;
            }
        }
    }
    return {};
}

void AIService::setApiKey(AIProvider provider, const juce::String& key)
{
    const auto account = "ai/" + getProviderKeyName(provider);
    const auto trimmedKey = key.trim();
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        juce::Identifier propId("aiApiKey_" + getProviderKeyName(provider));
        if (trimmedKey.isNotEmpty())
        {
            if (SecretStore::write(account, trimmedKey))
                obj->removeProperty(propId);
            else
                obj->setProperty(propId, trimmedKey);
        }
        else
        {
            SecretStore::remove(account);
            obj->removeProperty(propId);
            obj->removeProperty("aiApiKey");
        }
    }
    file.replaceWithText(juce::JSON::toString(json));
}

void AIService::migrateLegacySecrets()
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

    const AIProvider allProviders[] { AIProvider::Gemini, AIProvider::OpenAI, AIProvider::Claude,
                                      AIProvider::DeepSeek, AIProvider::OpenRouter, AIProvider::Local };

    bool changed = false;
    for (auto provider : allProviders)
    {
        const auto account = juce::String("ai/") + getProviderKeyName(provider);
        const auto secure = SecretStore::read(account).trim();

        juce::Identifier propId("aiApiKey_" + getProviderKeyName(provider));
        const auto legacy = json.hasProperty(propId) ? json[propId].toString().trim() : juce::String();

        // Elimina la key en claro solo si el almacén seguro ya la tiene o la escritura tuvo éxito.
        if (legacy.isNotEmpty())
        {
            if (secure.isNotEmpty() || SecretStore::write(account, legacy))
            {
                obj->removeProperty(propId);
                changed = true;
            }
        }
        else if (json.hasProperty(propId))
        {
            obj->removeProperty(propId);
            changed = true;
        }
    }

    // Key genérica legacy: se asigna al proveedor actual.
    if (json.hasProperty("aiApiKey"))
    {
        const auto account = juce::String("ai/") + getProviderKeyName(getProvider());
        const auto legacy = json["aiApiKey"].toString().trim();
        if (legacy.isEmpty()
            || (SecretStore::read(account).isNotEmpty() || SecretStore::write(account, legacy)))
        {
            obj->removeProperty("aiApiKey");
            changed = true;
        }
    }

    if (changed)
        file.replaceWithText(juce::JSON::toString(json));
}

bool AIService::isEnabled()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("aiEnabled"))
        {
            return (bool)json["aiEnabled"];
        }
    }
    // Default to enabled if an API key is already configured
    return isConfigured();
}

void AIService::setEnabled(bool enabled)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        obj->setProperty("aiEnabled", enabled);
    }
    file.replaceWithText(juce::JSON::toString(json));
}

juce::String AIService::getDefaultLocalEndpoint()
{
    return "http://localhost:11434/v1/chat/completions";
}

juce::String AIService::getLocalEndpoint()
{
    auto file = getSettingsFile();
    if (file.existsAsFile())
    {
        auto json = juce::JSON::parse(file);
        if (json.isObject() && json.hasProperty("aiLocalEndpoint"))
        {
            auto url = json["aiLocalEndpoint"].toString().trim();
            if (url.isNotEmpty())
                return url;
        }
    }
    return getDefaultLocalEndpoint();
}

void AIService::setLocalEndpoint(const juce::String& endpoint)
{
    auto file = getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
    {
        const auto trimmed = endpoint.trim();
        if (trimmed.isNotEmpty())
            obj->setProperty("aiLocalEndpoint", trimmed);
        else
            obj->removeProperty("aiLocalEndpoint");
    }
    file.replaceWithText(juce::JSON::toString(json));
}

bool AIService::isConfigured()
{
    const auto provider = getProvider();
    if (provider == AIProvider::Local)
        return getLocalEndpoint().trim().isNotEmpty() && getModel(AIProvider::Local).trim().isNotEmpty();
    return getApiKey(provider).isNotEmpty();
}

AIEnergyIntent AIService::getSessionEnergyIntent()
{
    const int val = gSessionEnergyIntent.load(std::memory_order_relaxed);
    if (val >= (int)AIEnergyIntent::Auto && val <= (int)AIEnergyIntent::CoolDown)
        return static_cast<AIEnergyIntent>(val);
    return AIEnergyIntent::Auto;
}

void AIService::setSessionEnergyIntent(AIEnergyIntent intent)
{
    gSessionEnergyIntent.store(static_cast<int>(intent), std::memory_order_relaxed);
}

juce::String AIService::getEnergyIntentLabel(AIEnergyIntent intent)
{
    switch (intent)
    {
        case AIEnergyIntent::WarmUp:   return LanguageManager::trUtf8("Warm-up", "Warm-up");
        case AIEnergyIntent::Maintain: return LanguageManager::trUtf8("Mantener", "Maintain");
        case AIEnergyIntent::Build:    return LanguageManager::trUtf8("Subir", "Build");
        case AIEnergyIntent::Peak:     return LanguageManager::trUtf8("Peak", "Peak");
        case AIEnergyIntent::CoolDown: return LanguageManager::trUtf8("Bajar", "Cool-down");
        case AIEnergyIntent::Auto:
        default:                       return LanguageManager::trUtf8("Auto", "Auto");
    }
}

juce::String AIService::buildPrompt(const CurrentTrackContext& context)
{
    juce::String prompt;
    prompt << juce::String::fromUTF8("Actúa como un DJ experto que conoce qué pone el público junto a cada canción en festivales y clubes.\n");
    prompt << juce::String::fromUTF8("La pista en reproducción es:\n");
    prompt << juce::String::fromUTF8("- Título: \"") << (context.title.isNotEmpty() ? context.title : "desconocido") << "\"\n";
    if (context.artist.isNotEmpty())
        prompt << "- Artista: \"" << context.artist << "\"\n";
    if (context.bpm > 0.0)
        prompt << "- BPM Detectado: " << juce::String(context.bpm, 1) << "\n";
    if (context.key.isNotEmpty() && context.key != "--" && context.key != "YT")
        prompt << "- Tonalidad (Camelot): " << context.key << "\n";
    prompt << "- " << energyPromptInstruction(context.energyIntent) << "\n";

    if (context.recentTracks.size() > 0)
    {
        prompt << juce::String::fromUTF8("- Pistas recién reproducidas en esta sesión (PROHIBIDO repetirlas o recomendarlas): ");
        const int maxRecent = std::min(context.recentTracks.size(), 15);
        for (int i = 0; i < maxRecent; ++i)
        {
            if (i > 0) prompt << " | ";
            prompt << "\"" << context.recentTracks[i] << "\"";
        }
        prompt << "\n";
    }

    if (!context.libraryCandidates.empty())
    {
        prompt << "\n" << juce::String::fromUTF8("El DJ tiene las siguientes canciones en su biblioteca local disponible:\n");
        for (const auto& c : context.libraryCandidates)
        {
            prompt << "[" << juce::String(c.index) << "] \"" << c.title << "\" - " << c.artist;
            if (c.bpm > 0.0)
                prompt << " (BPM: " << juce::String(c.bpm, 1) << ")";
            if (c.key.isNotEmpty() && c.key != "--")
                prompt << " [Key: " << c.key << "]";
            if (c.folder.isNotEmpty() && c.folder != "Todas las Pistas")
                prompt << " {Carpeta: " << c.folder << "}";
            if (c.introType.isNotEmpty())
                prompt << " [Intro: " << c.introType << ", mixIn=" << juce::String(c.mixInSeconds, 1)
                       << "s, mixOut=" << juce::String(c.mixOutSeconds, 1) << "s]";
            if (c.rating > 0)
                prompt << " [Rating: " << juce::String(c.rating) << "/5]";
            prompt << " [Energy: " << juce::String(c.meanEnergy, 2) << "]";
            prompt << "\n";
        }
        prompt << "\n";
        prompt << juce::String::fromUTF8("INSTRUCCIÓN CRÍTICA Y OBLIGATORIA:\n");
        prompt << juce::String::fromUTF8("Debes armar la mejor selección seleccionando ÚNICAMENTE canciones de la lista de canciones disponibles en la biblioteca local del DJ de arriba.\n");
        prompt << juce::String::fromUTF8("Elige hasta 10 canciones de esa lista (o todas las que consideres coherentes si hay menos de 10) ")
               << juce::String::fromUTF8("y ordénalas en la secuencia perfecta para mezclar de manera fluida.\n");
        prompt << juce::String::fromUTF8("Criterios de selección y orden:\n");
        prompt << juce::String::fromUTF8("1. Mismo artista o mismo estilo/género/carpeta.\n");
        prompt << juce::String::fromUTF8("2. Tempo (BPM) compatible y transición armónica (Camelot: mismo tono, relativo o +/-1).\n");
        prompt << juce::String::fromUTF8("   REGLA DE HALF-TIME / DOUBLE-TIME: Considera plenamente compatibles los tempos a mitad o doble (ej. 70-75 BPM de Trap/Dubstep/Reggaeton equivale y mezcla perfecto con 140-150 BPM). En un set con energía ascendente, ubica los temas de half-time en su tempo efectivo doble (~140-150 BPM) según su impacto y drop, NUNCA los envíes al inicio de la sesión como si fueran canciones lentas.\n");
        prompt << juce::String::fromUTF8("3. Respeta estrictamente la intención energética indicada arriba.\n");
        prompt << juce::String::fromUTF8("En el JSON de respuesta, pon en 'title' y 'artist' EXACTAMENTE los mismos nombres que aparecen en la lista numerada de arriba.\n");
        prompt << juce::String::fromUTF8("Opcionalmente incluye en cada objeto \"transitionType\" (\"eq_swap_16\", \"eq_swap_32\", \"slam_cut\" o \"intro_layer\") y \"useStems\" (true/false) para sugerir la receta de mezcla de entrada.\n");
        prompt << juce::String::fromUTF8("PROHIBIDO recomendar canciones que no estén en la lista de disponibles.\n");
    }
    else
    {
        // Fuente + señales de audiencia (lo más importante va primero en el prompt)
        if (context.audienceAlsoPlays.size() > 0)
        {
            prompt << juce::String::fromUTF8("- La audiencia de esta pista también escucha/mezcla: ");
            for (int i = 0; i < context.audienceAlsoPlays.size(); ++i)
            {
                if (i > 0) prompt << " | ";
                prompt << "\"" << context.audienceAlsoPlays[i] << "\"";
            }
            prompt << "\n";
        }
        if (context.videoTags.size() > 0)
        {
            prompt << "- Etiquetas del video: ";
            for (int i = 0; i < context.videoTags.size(); ++i)
            {
                if (i > 0) prompt << ", ";
                prompt << context.videoTags[i];
            }
            prompt << "\n";
        }
        prompt << "\n";

        prompt << juce::String::fromUTF8("Paso 1: identifica el GÉNERO y escena exactos de la pista (ej. Latin Tech, Afro House, Melodic Techno). ")
               << juce::String::fromUTF8("El género manda: toda recomendación debe ser del mismo género o de un estilo hermano que suene en las mismas fiestas.\n");
        prompt << juce::String::fromUTF8("Paso 2: recomienda exactamente 10 canciones que el público y los DJs ponen JUNTO a esta canción ")
               << "(co-ocurrencia real en sets y sesiones, no canciones vagamente parecidas). "
               << juce::String::fromUTF8("Prioriza las de la lista de audiencia de arriba cuando encajen en género y energía.\n");
        prompt << juce::String::fromUTF8("Paso 3: filtra por compatibilidad de mezcla: tempo cercano (+/- 4 BPM del detectado o relación armónica Half/Double-Time) y ajusta el nivel de energía (escala 1-10) a la intención energética indicada.\n");
        prompt << juce::String::fromUTF8("Si NO reconoces la pista (título genérico, artista desconocido o es muy nueva), pon \"known\": false en TODAS ")
               << juce::String::fromUTF8("y recomienda por género y energía en vez de inventar afinidades.\n");
    }
    prompt << juce::String::fromUTF8("PROHIBIDO markdown, cercas ``` o texto fuera del JSON. "
                                     "Solo el objeto, nada más. Reasons de máximo 120 caracteres.\n");
    prompt << juce::String::fromUTF8("Responde ÚNICAMENTE un objeto JSON válido con la clave 'recommendations', exactamente así:\n")
           << "{\n"
           << "  \"recommendations\": [\n"
           << "    {\n"
           << juce::String::fromUTF8("      \"title\": \"Nombre de la canción\",\n")
           << "      \"artist\": \"Nombre del artista\",\n"
           << "      \"bpm\": 126,\n"
           << "      \"key\": \"8A\",\n"
           << "      \"genre\": \"Tech House\",\n"
           << juce::String::fromUTF8("      \"reason\": \"Suena en los mismos sets de FISHER; mismo groove y energía 8/10 para mantener la pista\",\n")
           << "      \"matchType\": \"crowd\",\n"
           << "      \"energy\": 8,\n"
           << "      \"known\": true\n"
           << "    }\n"
           << "  ]\n"
           << "}\n"
           << juce::String::fromUTF8("\"matchType\" solo admite: \"crowd\" (el público la pone junto a esta), ")
           << juce::String::fromUTF8("\"genre\" (mismo género/escena) o \"harmonic\" (compatible por tempo/tono). Ordena: crowd primero.\n");

    return prompt;
}

std::vector<AIRecommendation> AIService::parseResponse(AIProvider provider, const juce::String& rawJson, juce::String& outError)
{
    juce::ignoreUnused(provider);
    std::vector<AIRecommendation> list;

    auto parsed = juce::JSON::parse(rawJson);
    if (!parsed.isObject())
    {
        outError = LanguageManager::trUtf8("Respuesta no válida del servidor de IA.", "Invalid response from AI server.");
        return list;
    }

    juce::String textContent;
    bool truncated = false;

    // Check Gemini format: candidates[0].content.parts[*].text (todas las partes, no solo la primera)
    if (parsed.hasProperty("candidates"))
    {
        auto candidates = parsed["candidates"];
        if (candidates.isArray() && candidates.size() > 0)
        {
            auto first = candidates[0];
            if (first["finishReason"].toString().toUpperCase() == "MAX_TOKENS")
                truncated = true;
            if (first.hasProperty("content") && first["content"].hasProperty("parts"))
            {
                auto parts = first["content"]["parts"];
                if (parts.isArray())
                {
                    for (int p = 0; p < parts.size(); ++p)
                        textContent += parts[p]["text"].toString();
                }
            }
        }
    }
    // Check OpenAI / DeepSeek format: choices[0].message.content
    else if (parsed.hasProperty("choices"))
    {
        auto choices = parsed["choices"];
        if (choices.isArray() && choices.size() > 0)
        {
            auto first = choices[0];
            if (first["finish_reason"].toString().toLowerCase() == "length")
                truncated = true;
            if (first.hasProperty("message") && first["message"].hasProperty("content"))
            {
                textContent = first["message"]["content"].toString();
            }
        }
    }
    // Check Claude format: content[*].text (concatenar bloques de texto)
    else if (parsed.hasProperty("content"))
    {
        auto content = parsed["content"];
        if (content.isArray())
        {
            for (int c = 0; c < content.size(); ++c)
            {
                if (content[c]["type"].toString() == "text" || content[c].hasProperty("text"))
                    textContent += content[c]["text"].toString();
            }
        }
        if (parsed["stop_reason"].toString().toLowerCase() == "max_tokens")
            truncated = true;
    }
    // Direct recommendations key
    else if (parsed.hasProperty("recommendations"))
    {
        textContent = rawJson;
    }

    if (textContent.isEmpty())
    {
        if (parsed.hasProperty("error"))
        {
            const auto& errProp = parsed["error"];
            if (errProp.isString())
                outError = errProp.toString();
            else if (errProp.isObject())
                outError = errProp["message"].toString();
        }
        if (outError.isEmpty())
        {
            outError = LanguageManager::trUtf8("No se pudo interpretar el contenido generado por la IA.",
                                               "Could not interpret the AI-generated content.");
        }
        return list;
    }

    // Strip markdown code fences if present (e.g. ```json ... ```)
    juce::String cleanText = textContent.trim();
    if (cleanText.startsWith("```json"))
    {
        cleanText = cleanText.substring(7);
        if (cleanText.endsWith("```"))
            cleanText = cleanText.dropLastCharacters(3).trim();
    }
    else if (cleanText.startsWith("```"))
    {
        cleanText = cleanText.substring(3);
        if (cleanText.endsWith("```"))
            cleanText = cleanText.dropLastCharacters(3).trim();
    }
    cleanText = cleanText.trim();

    // Salvamento: recortar preámbulos/epílogos (primer '{'/'[' ... último '}'/']')
    {
        int openBrace = cleanText.indexOf("{");
        int openBracket = cleanText.indexOf("[");
        int start = -1;
        juce::String closeCh;
        if (openBrace >= 0 && (openBracket < 0 || openBrace < openBracket))
        {
            start = openBrace;
            closeCh = "}";
        }
        else if (openBracket >= 0)
        {
            start = openBracket;
            closeCh = "]";
        }
        if (start > 0)
            cleanText = cleanText.substring(start).trim();
        int end = (start >= 0) ? cleanText.lastIndexOf(closeCh) : -1;
        if (end > start)
            cleanText = cleanText.substring(0, end + 1).trim();
    }

    auto recsJson = juce::JSON::parse(cleanText);
    juce::var items;
    if (recsJson.isArray())
    {
        items = recsJson; // el modelo devolvió el array pelado
    }
    else if (recsJson.isObject() && recsJson.hasProperty("recommendations"))
    {
        items = recsJson["recommendations"];
    }
    else
    {
        if (truncated)
            outError = LanguageManager::trUtf8("Respuesta truncada por límite de tokens: regenera de nuevo.",
                                               "Response truncated by token limit: regenerate again.");
        else
            outError = LanguageManager::trUtf8("Formato JSON de recomendaciones no reconocido.",
                                               "Unrecognized recommendation JSON format.");
        return list;
    }

    if (!items.isArray())
    {
        outError = LanguageManager::trUtf8("La lista de recomendaciones está vacía.",
                                           "Recommendation list is empty.");
        return list;
    }

    for (int i = 0; i < items.size(); ++i)
    {
        auto it = items[i];
        if (!it.isObject()) continue;

        AIRecommendation rec;
        rec.title  = it["title"].toString();
        rec.artist = it["artist"].toString();
        rec.bpm    = (double)it["bpm"];
        rec.key    = it["key"].toString();
        rec.genre  = it["genre"].toString();
        rec.reason = it["reason"].toString();

        // Campos nuevos con defaults tolerantes (modelos viejos/configs viejas los omiten)
        auto mt = it["matchType"].toString().toLowerCase().trim();
        rec.matchType = (mt == "crowd" || mt == "harmonic") ? mt : "genre";
        rec.energy = juce::jlimit(0, 10, (int)it["energy"]);
        rec.known = it.hasProperty("known") ? (bool)it["known"] : true;

        auto tt = it["transitionType"].toString().toLowerCase().trim();
        if (tt == "eq_swap_16" || tt == "eq_swap_32" || tt == "slam_cut" || tt == "intro_layer")
            rec.transitionType = tt;
        rec.useStems = it.hasProperty("useStems") ? (bool)it["useStems"] : false;

        if (rec.title.isNotEmpty())
            list.push_back(rec);
    }

    return list;
}

bool AIService::executeChatRequest(AIProvider provider,
                                     const juce::String& apiKey,
                                     const juce::String& modelName,
                                     const juce::String& localEndpoint,
                                     const juce::String& promptText,
                                     int maxTokens,
                                     juce::String& outRawResponse,
                                     juce::String& outError,
                                     int& outStatusCode,
                                     bool expectJsonArray)
{
    PERF_SCOPE(PerfMetricId::AiServiceRequest);
    outRawResponse = {};
    outError = {};
    outStatusCode = 0;

    juce::String endpoint;
    juce::String extraHeaders;
    juce::var payload(new juce::DynamicObject());

    auto populateOpenAIChatPayload = [&](bool useJsonFormat, double temperature) {
        payload.getDynamicObject()->setProperty("model", modelName);

        juce::var messagesArray;
        juce::var msgObj(new juce::DynamicObject());
        msgObj.getDynamicObject()->setProperty("role", "user");
        msgObj.getDynamicObject()->setProperty("content", promptText);
        messagesArray.append(msgObj);
        payload.getDynamicObject()->setProperty("messages", messagesArray);

        if (useJsonFormat)
        {
            juce::var respFmt(new juce::DynamicObject());
            respFmt.getDynamicObject()->setProperty("type", "json_object");
            payload.getDynamicObject()->setProperty("response_format", respFmt);
        }
        payload.getDynamicObject()->setProperty("max_tokens", maxTokens);
        payload.getDynamicObject()->setProperty("temperature", temperature);
    };

    if (provider == AIProvider::Gemini)
    {
        endpoint = "https://generativelanguage.googleapis.com/v1beta/models/" + modelName + ":generateContent";
        extraHeaders = "x-goog-api-key: " + apiKey;

        juce::var partsArray;
        juce::var partObj(new juce::DynamicObject());
        partObj.getDynamicObject()->setProperty("text", promptText);
        partsArray.append(partObj);

        juce::var contentObj(new juce::DynamicObject());
        contentObj.getDynamicObject()->setProperty("parts", partsArray);
        juce::var contentsArray;
        contentsArray.append(contentObj);
        payload.getDynamicObject()->setProperty("contents", contentsArray);

        juce::var genConfig(new juce::DynamicObject());
        genConfig.getDynamicObject()->setProperty("responseMimeType", "application/json");
        genConfig.getDynamicObject()->setProperty("maxOutputTokens", maxTokens);
        payload.getDynamicObject()->setProperty("generationConfig", genConfig);
    }
    else if (provider == AIProvider::OpenAI)
    {
        endpoint = "https://api.openai.com/v1/chat/completions";
        extraHeaders = "Authorization: Bearer " + apiKey;
        populateOpenAIChatPayload(!expectJsonArray, expectJsonArray ? 0.25 : 0.0);
    }
    else if (provider == AIProvider::DeepSeek)
    {
        endpoint = "https://api.deepseek.com/chat/completions";
        extraHeaders = "Authorization: Bearer " + apiKey;
        populateOpenAIChatPayload(!expectJsonArray, expectJsonArray ? 0.25 : 0.0);
    }
    else if (provider == AIProvider::Claude)
    {
        endpoint = "https://api.anthropic.com/v1/messages";
        extraHeaders = "x-api-key: " + apiKey + "\r\nanthropic-version: 2023-06-01";

        payload.getDynamicObject()->setProperty("model", modelName);
        payload.getDynamicObject()->setProperty("max_tokens", maxTokens);

        juce::var messagesArray;
        juce::var msgObj(new juce::DynamicObject());
        msgObj.getDynamicObject()->setProperty("role", "user");
        msgObj.getDynamicObject()->setProperty("content", promptText);
        messagesArray.append(msgObj);
        payload.getDynamicObject()->setProperty("messages", messagesArray);
    }
    else if (provider == AIProvider::OpenRouter)
    {
        // API compatible con OpenAI; sin response_format (algunos modelos free devuelven 400).
        endpoint = "https://openrouter.ai/api/v1/chat/completions";
        extraHeaders = "Authorization: Bearer " + apiKey
                     + "\r\nHTTP-Referer: https://discnativepro.app"
                     + "\r\nX-Title: DiscNativePro";
        populateOpenAIChatPayload(false, 0.0);
    }
    else if (provider == AIProvider::Local)
    {
        endpoint = localEndpoint.trim().isNotEmpty() ? localEndpoint.trim() : getDefaultLocalEndpoint();
        if (apiKey.trim().isNotEmpty())
            extraHeaders = "Authorization: Bearer " + apiKey.trim();
        populateOpenAIChatPayload(false, 0.0);
    }

    const juce::String postData = juce::JSON::toString(payload);
    juce::String headers = "Content-Type: application/json";
    if (extraHeaders.isNotEmpty())
        headers += "\r\n" + extraHeaders;

    const int timeoutMs = (provider == AIProvider::Local) ? 30000 : 15000;
    auto request = juce::URL::createWithoutParsing(endpoint).withPOSTData(postData);
    auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                       .withHttpRequestCmd("POST")
                       .withExtraHeaders(headers)
                       .withConnectionTimeoutMs(timeoutMs)
                       .withNumRedirectsToFollow(3)
                       .withStatusCode(&outStatusCode);

    auto responseStream = request.createInputStream(options);
    if (responseStream != nullptr)
        outRawResponse = responseStream->readEntireStreamAsString();

    if (outRawResponse.isEmpty())
    {
        if (provider == AIProvider::Local)
        {
            outError = LanguageManager::trUtf8("No se pudo conectar al servidor local (", "Could not connect to local server (")
                     + endpoint
                     + LanguageManager::trUtf8("). Verifica que Ollama o LM Studio esté iniciado.",
                                               "). Make sure Ollama or LM Studio is running.");
        }
        else if (outStatusCode == 401 || outStatusCode == 403)
        {
            outError = LanguageManager::trUtf8("Autenticación rechazada (HTTP ", "Authentication rejected (HTTP ")
                     + juce::String(outStatusCode) + ").";
        }
        else if (outStatusCode == 429)
        {
            outError = LanguageManager::trUtf8("Límite de peticiones alcanzado (HTTP 429). Intenta nuevamente en unos segundos.",
                                               "Rate limit reached (HTTP 429). Please retry in a few seconds.");
        }
        else
        {
            outError = LanguageManager::trUtf8("No hubo respuesta del servidor o tiempo de espera agotado.",
                                               "No response from server or request timed out.");
        }
        return false;
    }

    return true;
}

void AIService::testConnectionAsync(
    AIProvider provider,
    const juce::String& apiKey,
    const juce::String& model,
    const juce::String& localEndpoint,
    std::function<void(bool, const juce::String&, const juce::StringArray&, const juce::String&)> onComplete)
{
    auto cleanKey = apiKey.trim();
    auto cleanEndpoint = localEndpoint.trim().isNotEmpty() ? localEndpoint.trim() : getDefaultLocalEndpoint();
    auto cleanModel = model.trim();
    if (!isValidModelName(cleanModel))
        cleanModel = getDefaultModel(provider);

    if (provider != AIProvider::Local && cleanKey.isEmpty())
    {
        juce::MessageManager::callAsync([onComplete, cleanModel]() {
            if (onComplete)
                onComplete(false,
                           LanguageManager::trUtf8("Ingresa una clave API primero.", "Enter an API key first."),
                           {},
                           cleanModel);
        });
        return;
    }

    std::thread([provider, cleanKey, cleanModel, cleanEndpoint, onComplete]() {
        const auto t0 = juce::Time::getMillisecondCounter();

        // 1. Consultar modelos disponibles con esa API Key / servidor antes de probar chat
        juce::String listError;
        juce::StringArray fetchedModels = fetchModelsSync(provider, cleanKey, cleanEndpoint, listError);
        if (listError.isNotEmpty() && fetchedModels.isEmpty())
        {
            juce::MessageManager::callAsync([onComplete, listError, cleanModel]() {
                if (onComplete)
                    onComplete(false, listError, {}, cleanModel);
            });
            return;
        }

        juce::String resolvedModel = pickBestResolvedModel(provider, cleanModel, fetchedModels);
        if (resolvedModel.startsWithIgnoreCase("models/"))
            resolvedModel = resolvedModel.substring(7);

        const juce::String testPrompt = "Respond ONLY with JSON: {\"ok\": true}";

        auto runCheck = [&](const juce::String& targetModel, juce::String& outErr, int& outCode) -> bool {
            juce::String rawResponse;
            const bool gotResponse = executeChatRequest(provider, cleanKey, targetModel, cleanEndpoint,
                                                        testPrompt, 32, rawResponse, outErr, outCode);
            if (!gotResponse)
                return false;

            auto parsed = juce::JSON::parse(rawResponse);
            const bool hasApiErr = parsed.isObject()
                && (parsed.hasProperty("error") || parsed["type"].toString() == "error");

            if (hasApiErr || outCode >= 400)
            {
                juce::String apiErr;
                parseResponse(provider, rawResponse, apiErr);
                if (apiErr.isEmpty())
                    apiErr = "HTTP " + juce::String(outCode);
                outErr = (outCode >= 400 ? ("HTTP " + juce::String(outCode) + ": ") : juce::String()) + apiErr;
                return false;
            }
            if (parsed.isObject())
                return true;

            outErr = LanguageManager::trUtf8("Respuesta inesperada del servidor.", "Unexpected server response.");
            return false;
        };

        juce::String errorMsg;
        int statusCode = 0;
        bool ok = runCheck(resolvedModel, errorMsg, statusCode);

        // Si el modelo seleccionado previamente devolvió 404/no disponible pero tenemos modelos en vivo,
        // reintentar automáticamente con el primer candidato vigente de la lista obtenida.
        if (!ok && statusCode == 404 && !fetchedModels.isEmpty() && !resolvedModel.equalsIgnoreCase(fetchedModels[0]))
        {
            const juce::String fallbackModel = fetchedModels[0];
            juce::String retryErr;
            int retryCode = 0;
            if (runCheck(fallbackModel, retryErr, retryCode))
            {
                resolvedModel = fallbackModel;
                ok = true;
            }
            else
            {
                errorMsg = retryErr;
            }
        }

        const auto elapsedMs = juce::Time::getMillisecondCounter() - t0;
        juce::String finalMsg;
        if (ok)
        {
            finalMsg = LanguageManager::trUtf8("Conexión exitosa (", "Connection successful (")
                     + resolvedModel + " · " + juce::String(elapsedMs) + " ms";
            if (!fetchedModels.isEmpty())
                finalMsg += " · " + juce::String(fetchedModels.size())
                         + LanguageManager::trUtf8(" modelos cargados", " models loaded");
            finalMsg += ")";
        }
        else
        {
            finalMsg = errorMsg;
        }

        juce::MessageManager::callAsync([onComplete, ok, finalMsg, fetchedModels, resolvedModel]() {
            if (onComplete)
                onComplete(ok, finalMsg, fetchedModels, resolvedModel);
        });
    }).detach();
}

void AIService::requestRecommendationsAsync(
    const CurrentTrackContext& context,
    std::function<void(const std::vector<AIRecommendation>&, const juce::String&)> onComplete)
{
    auto provider = getProvider();
    auto apiKey = getApiKey(provider);
    auto localEndpoint = getLocalEndpoint();
    auto modelName = getModel(provider).trim();
    if (!isValidModelName(modelName))
        modelName = getDefaultModel(provider);

    if (provider != AIProvider::Local && apiKey.isEmpty())
    {
        juce::MessageManager::callAsync([onComplete]() {
            if (onComplete)
                onComplete({}, LanguageManager::trUtf8("Clave API no configurada para el proveedor seleccionado.",
                                                       "API key is not configured for the selected provider."));
        });
        return;
    }

    std::thread([context, provider, apiKey, modelName, localEndpoint, onComplete]() {
#if JUCE_DEBUG
        const auto t0 = juce::Time::getMillisecondCounter();
#endif

        // Señal de audiencia en paralelo + caché (ver YouTubeService::getAudienceSignals)
        CurrentTrackContext enriched = context;
        if (enriched.isVideo && enriched.videoId.isNotEmpty()
            && enriched.scope == AISearchScope::Discover && enriched.libraryCandidates.empty())
        {
            auto signals = YouTubeService::getAudienceSignals(enriched.videoId);
            enriched.audienceAlsoPlays = signals.related;
            enriched.videoTags = signals.tags;
        }
        DBG("AI-Match: contexto listo en " << (juce::Time::getMillisecondCounter() - t0) << " ms");

        std::vector<AIRecommendation> recs;
        juce::String parseError;
        bool apiError = false;

        // Reintento con auto-reparación si el modelo devuelve formato inválido
        for (int attempt = 0; attempt < 2 && recs.empty() && !apiError; ++attempt)
        {
            juce::String promptText = (attempt == 0)
                ? buildPrompt(enriched)
                : buildPrompt(enriched) + juce::String::fromUTF8("\n\nTu respuesta anterior no fue JSON válido. Responde SOLO el objeto JSON, sin nada más.");

            juce::String rawResponse;
            int statusCode = 0;
            if (!executeChatRequest(provider, apiKey, modelName, localEndpoint,
                                    promptText, 1600, rawResponse, parseError, statusCode))
            {
                break;
            }

            {
                // Distinguir error de API (key/créditos/rate-limit: no tiene sentido reintentar)
                // de formato inválido (reintentable con auto-reparación).
                auto envelope = juce::JSON::parse(rawResponse);
                apiError = envelope.isObject()
                    && (envelope.hasProperty("error") || envelope["type"].toString() == "error" || statusCode >= 400);
                if (apiError)
                {
                    parseResponse(provider, rawResponse, parseError); // extrae el mensaje de la API
                    if (statusCode == 429 && parseError.isNotEmpty())
                        parseError = "HTTP 429: " + parseError;
                    break;
                }
            }
            recs = parseResponse(provider, rawResponse, parseError);
        } // for attempt

        if (recs.empty() && enriched.audienceAlsoPlays.size() > 0 && enriched.libraryCandidates.empty())
        {
            // Fallback determinístico cero-IA desde Up Next: nunca pantalla roja
            // si hay señal de audiencia (funciona incluso sin key/créditos).
            recs = buildCrowdFallback(enriched);
            parseError = {};
        }

        // Filtrar pistas recientes por seguridad si el modelo ignoró la instrucción
        if (!recs.empty() && enriched.recentTracks.size() > 0)
        {
            std::vector<AIRecommendation> filtered;
            filtered.reserve(recs.size());
            for (const auto& r : recs)
            {
                if (!isTrackInRecentHistory(r.title, r.artist, r.localFile, enriched.recentTracks))
                    filtered.push_back(r);
            }
            if (!filtered.empty())
                recs = std::move(filtered);
        }

        DBG("AI-Match: total " << (juce::Time::getMillisecondCounter() - t0) << " ms (" << recs.size() << " recs)");

        juce::MessageManager::callAsync([onComplete, recs, parseError]() {
            if (onComplete)
                onComplete(recs, parseError);
        });
    }).detach();
}

void AIService::buildLocalAndCrowdRecommendationsAsync(
    const CurrentTrackContext& context,
    const std::vector<CandidateTrackInfo>& localCandidates,
    std::function<void(const std::vector<AIRecommendation>&, const juce::String&)> onComplete)
{
    std::thread([context, localCandidates, onComplete]() {
        CurrentTrackContext enriched = context;
        if (enriched.scope == AISearchScope::Discover && enriched.isVideo && enriched.videoId.isNotEmpty())
        {
            auto signals = YouTubeService::getAudienceSignals(enriched.videoId);
            enriched.audienceAlsoPlays = signals.related;
            enriched.videoTags = signals.tags;
        }

        std::vector<AIRecommendation> recs;

        // 1. En modo Descubrir, priorizar Crowd de YouTube si existe
        if (enriched.scope == AISearchScope::Discover && enriched.audienceAlsoPlays.size() > 0)
        {
            recs = buildCrowdFallback(enriched);
            // Filtrar pistas recién tocadas
            if (enriched.recentTracks.size() > 0)
            {
                std::vector<AIRecommendation> filtered;
                for (const auto& r : recs)
                {
                    if (!isTrackInRecentHistory(r.title, r.artist, r.localFile, enriched.recentTracks))
                        filtered.push_back(r);
                }
                recs = std::move(filtered);
            }
            resolveLocalMatches(recs, localCandidates);
        }

        // 2. Completar hasta 10 (o generar todo en LocalLibrary / pistas locales) con el scorer compartido
        if ((int)recs.size() < 10 && !localCandidates.empty())
        {
            auto scored = scoreLocalCandidates(enriched, localCandidates, true);
            if (scored.empty())
                scored = scoreLocalCandidates(enriched, localCandidates, false);

            for (const auto& s : scored)
            {
                if ((int)recs.size() >= 10)
                    break;

                bool duplicate = false;
                for (const auto& existing : recs)
                {
                    if ((existing.isLocal && existing.localFile == s.item.file)
                        || matchesLocalTrack(s.item, existing.title, existing.artist))
                    {
                        duplicate = true;
                        break;
                    }
                }
                if (duplicate)
                    continue;

                AIRecommendation rec;
                rec.title = s.item.title.isNotEmpty() ? s.item.title : s.item.file.getFileNameWithoutExtension();
                rec.artist = s.item.artist;
                rec.bpm = s.item.bpm;
                rec.key = s.item.key;
                rec.genre = (s.item.folder.isNotEmpty() && s.item.folder != "Todas las Pistas")
                                ? s.item.folder
                                : LanguageManager::trUtf8("Biblioteca", "Library");
                rec.isLocal = true;
                rec.localFile = s.item.file;
                rec.known = true;

                const bool keyCompat = areCamelotKeysCompatible(enriched.key, s.item.key);
                rec.matchType = keyCompat ? "harmonic" : "genre";

                juce::StringArray reasons;
                if (!isGenericArtistPlaceholder(normalizeTrackMetadata(enriched.artist))
                    && artistsCompatible(normalizeTrackMetadata(s.item.artist),
                                         normalizeTrackMetadata(s.item.file.getFileNameWithoutExtension()),
                                         normalizeTrackMetadata(enriched.artist)))
                {
                    reasons.add(LanguageManager::trUtf8("mismo artista", "same artist"));
                }
                if (keyCompat)
                    reasons.add(LanguageManager::trUtf8("armonía Camelot ", "Camelot harmony ") + s.item.key);
                if (enriched.bpm > 20.0 && s.item.bpm > 20.0)
                {
                    const double normBpm = AudioEngine::normalizeBpmTo(s.item.bpm, enriched.bpm);
                    const double diffPct = std::abs(normBpm - enriched.bpm) / enriched.bpm;
                    if (diffPct <= 0.08)
                        reasons.add(LanguageManager::trUtf8("tempo compatible", "compatible tempo"));
                }
                if (reasons.isEmpty())
                    reasons.add(LanguageManager::trUtf8("afinidad local en tu biblioteca", "local library affinity"));

                rec.reason = LanguageManager::trUtf8("Modo Local: ", "Local Mode: ") + reasons.joinIntoString(", ");
                recs.push_back(std::move(rec));
            }
        }

        const juce::String modeMsg = LanguageManager::trUtf8(
            "Modo Local / Crowd (sin API key requerida)",
            "Local / Crowd Mode (no API key required)");

        juce::MessageManager::callAsync([onComplete, recs, modeMsg]() {
            if (onComplete)
                onComplete(recs, modeMsg);
        });
    }).detach();
}

std::vector<AIRecommendation> AIService::buildCrowdFallback(const CurrentTrackContext& context)
{
    std::vector<AIRecommendation> list;

    for (int i = 0; i < context.audienceAlsoPlays.size() && (int)list.size() < 10; ++i)
    {
        auto entry = context.audienceAlsoPlays[i].trim();
        if (entry.isEmpty())
            continue;

        AIRecommendation rec;
        int sep = entry.indexOf(juce::String::fromUTF8(" — "));
        if (sep > 0)
        {
            // getRelatedVideos guarda "título — canal"
            rec.title = entry.substring(0, sep).trim();
            rec.artist = entry.substring(sep + 3).trim();
        }
        else
        {
            rec.title = entry;
        }

        if (rec.title.isEmpty())
            continue;

        rec.matchType = "crowd";
        rec.known = true; // picks reales de audiencia, no invento del modelo
        rec.reason = LanguageManager::trUtf8("La audiencia de este video también mezcla esta pista.",
                                            "Audience of this video also mixes this track.");
        list.push_back(rec);
    }

    return list;
}

bool AIService::areCamelotKeysCompatible(const juce::String& k1, const juce::String& k2)
{
    return camelotDistance(k1, k2) <= 1;
}

juce::String AIService::normalizeTrackMetadata(const juce::String& text)
{
    if (text.isEmpty())
        return {};

    static const struct { const char* from; const char* to; } diacriticMap[] = {
        { "á", "a" }, { "à", "a" }, { "â", "a" }, { "ä", "a" }, { "ã", "a" }, { "å", "a" },
        { "é", "e" }, { "è", "e" }, { "ê", "e" }, { "ë", "e" },
        { "í", "i" }, { "ì", "i" }, { "î", "i" }, { "ï", "i" },
        { "ó", "o" }, { "ò", "o" }, { "ô", "o" }, { "ö", "o" }, { "õ", "o" }, { "ø", "o" },
        { "ú", "u" }, { "ù", "u" }, { "û", "u" }, { "ü", "u" },
        { "ñ", "n" }, { "ç", "c" }, { "ý", "y" }, { "ÿ", "y" },
        { "ž", "z" }, { "š", "s" }, { "č", "c" }, { "ř", "r" }, { "ł", "l" }, { "đ", "d" }, { "ß", "ss" }
    };

    juce::String out = text.toLowerCase();
    for (const auto& pair : diacriticMap)
        out = out.replace(juce::String::fromUTF8(pair.from), pair.to);

    // Strip [...] blocks completely (e.g. [Official Video], [HD], [Free Download])
    for (;;)
    {
        const int open = out.indexOfChar('[');
        if (open < 0)
            break;
        const int close = out.indexOfChar(open + 1, ']');
        if (close < 0)
            break;
        out = out.substring(0, open) + " " + out.substring(close + 1);
    }

    // Strip common mix/edit parentheticals while keeping meaningful remix artist names
    static const char* stripParens[] = {
        "original mix", "extended mix", "radio edit", "club mix", "extended",
        "original", "clean", "dirty", "explicit", "intro", "outro", "vip",
        "official video", "official audio", "official music video", "lyric video",
        "lyrics", "audio", "video", "hd", "hq", "remastered", "remaster"
    };
    int searchFrom = 0;
    for (;;)
    {
        const int open = out.indexOfChar(searchFrom, '(');
        if (open < 0)
            break;
        const int close = out.indexOfChar(open + 1, ')');
        if (close < 0)
            break;
        const auto inner = out.substring(open + 1, close).trim();
        bool shouldStrip = inner.startsWith("feat.") || inner.startsWith("feat ")
                        || inner.startsWith("ft.") || inner.startsWith("ft ")
                        || inner.startsWith("featuring ");
        if (!shouldStrip)
        {
            for (const auto* s : stripParens)
            {
                if (inner == s)
                {
                    shouldStrip = true;
                    break;
                }
            }
        }
        if (shouldStrip)
            out = out.substring(0, open) + " " + out.substring(close + 1);
        else
            searchFrom = close + 1;
    }

    // Strip trailing unparenthesized mix suffixes and feat./ft. clauses
    static const char* trailingSuffixes[] = {
        " - original mix", " - extended mix", " - radio edit", " - club mix",
        " original mix", " extended mix", " radio edit", " club mix"
    };
    for (const auto* s : trailingSuffixes)
        out = out.replace(s, " ");

    // Remove "feat." / "ft." / "featuring" marker and anything trailing after it up to " - " or end
    for (const char* marker : { " feat. ", " feat ", " ft. ", " ft ", " featuring " })
    {
        const int idx = out.indexOf(marker);
        if (idx >= 0)
        {
            const int dash = out.indexOf(idx + 1, " - ");
            out = (dash >= 0) ? (out.substring(0, idx) + " " + out.substring(dash)) : out.substring(0, idx);
        }
    }

    // Replace punctuation with spaces and collapse whitespace
    juce::String cleaned;
    bool prevSpace = true;
    for (auto ch : out)
    {
        const auto c = (juce::juce_wchar) ch;
        if (juce::CharacterFunctions::isLetterOrDigit(c))
        {
            cleaned << juce::String::charToString(c);
            prevSpace = false;
        }
        else if (!prevSpace)
        {
            cleaned << ' ';
            prevSpace = true;
        }
    }

    return cleaned.trim();
}

bool AIService::matchesLocalTrack(const juce::String& trackTitle,
                                  const juce::String& trackArtist,
                                  const juce::File& trackFile,
                                  const juce::String& recTitle,
                                  const juce::String& recArtist)
{
    const auto rTitle = normalizeTrackMetadata(recTitle);
    if (rTitle.isEmpty())
        return false;

    const auto rArtist = normalizeTrackMetadata(recArtist);
    const auto tTitle = normalizeTrackMetadata(trackTitle);
    const auto tArtist = normalizeTrackMetadata(trackArtist);
    const auto fName = normalizeTrackMetadata(trackFile.getFileNameWithoutExtension());

    const bool artistOk = artistsCompatible(tArtist, fName, rArtist);

    // 1. Exact normalized title match
    if (tTitle.isNotEmpty() && tTitle == rTitle)
    {
        // If both artists are explicitly known and completely disjoint, avoid colliding different songs with same short title
        if (!isGenericArtistPlaceholder(tArtist) && !isGenericArtistPlaceholder(rArtist) && !artistOk && rTitle.length() < 12)
            return false;
        return true;
    }

    // 2. Artist confirmed + title word-level / containment match
    if (!isGenericArtistPlaceholder(rArtist) && artistOk)
    {
        if (tTitle.isNotEmpty() && (containsWordSequence(tTitle, rTitle) || containsWordSequence(rTitle, tTitle)))
            return true;
        if (fName.isNotEmpty() && containsWordSequence(fName, rTitle))
            return true;

        // Significant title token overlap (>= 3 chars)
        const auto rTokens = tokenizeWords(rTitle);
        int matchedTokens = 0;
        int sigTokens = 0;
        for (const auto& tok : rTokens)
        {
            if (tok.length() < 3)
                continue;
            ++sigTokens;
            if ((tTitle.isNotEmpty() && containsWordSequence(tTitle, tok))
                || (fName.isNotEmpty() && containsWordSequence(fName, tok)))
            {
                ++matchedTokens;
            }
        }
        if (sigTokens > 0 && matchedTokens == sigTokens)
            return true;
    }

    // 3. No reliable artist match (e.g. YouTube channel name != artist or missing tag):
    // require a sufficiently specific multi-word or long title match at word boundaries
    const auto rWords = tokenizeWords(rTitle);
    const bool specificTitle = (rWords.size() >= 2 && rTitle.length() >= 8) || rTitle.length() >= 11;
    if (specificTitle)
    {
        if (tTitle.isNotEmpty() && (containsWordSequence(tTitle, rTitle) || (tTitle.length() >= 8 && containsWordSequence(rTitle, tTitle))))
            return true;
        if (fName.isNotEmpty() && containsWordSequence(fName, rTitle))
            return true;
    }

    return false;
}

bool AIService::matchesLocalTrack(const CandidateTrackInfo& candidate,
                                  const juce::String& recTitle,
                                  const juce::String& recArtist)
{
    return matchesLocalTrack(candidate.title, candidate.artist, candidate.file, recTitle, recArtist);
}

bool AIService::isTrackInRecentHistory(const juce::String& trackTitle,
                                       const juce::String& trackArtist,
                                       const juce::File& trackFile,
                                       const juce::StringArray& recentTracks)
{
    for (const auto& entry : recentTracks)
    {
        const auto trimmed = entry.trim();
        if (trimmed.isEmpty())
            continue;

        if (trackFile != juce::File() && trimmed == trackFile.getFullPathName())
            return true;

        juce::String histTitle = trimmed;
        juce::String histArtist;
        const int sep = trimmed.indexOf(" - ");
        const int emSep = trimmed.indexOf(juce::String::fromUTF8(" — "));
        if (emSep > 0)
        {
            histTitle = trimmed.substring(0, emSep).trim();
            histArtist = trimmed.substring(emSep + 3).trim();
        }
        else if (sep > 0)
        {
            histTitle = trimmed.substring(0, sep).trim();
            histArtist = trimmed.substring(sep + 3).trim();
        }

        if (matchesLocalTrack(trackTitle, trackArtist, trackFile, histTitle, histArtist))
            return true;
    }
    return false;
}

std::vector<ScoredTrackCandidate> AIService::scoreLocalCandidates(
    const CurrentTrackContext& context,
    const std::vector<CandidateTrackInfo>& candidates,
    bool excludeRecent,
    bool enforceMinDuration60s,
    bool strictAutomixBpmTiers,
    double pitchRangePct)
{
    std::vector<ScoredTrackCandidate> scored;
    scored.reserve(candidates.size());

    const auto curArtistNorm = normalizeTrackMetadata(context.artist);
    const bool curArtistKnown = !isGenericArtistPlaceholder(curArtistNorm);
    const auto curFolder = context.folder.trim();

    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const auto& c = candidates[i];

        // Exclude active track itself
        if (context.title.isNotEmpty() && matchesLocalTrack(c, context.title, context.artist))
            continue;

        // Exclude very short clips when filtering broad library, or < 3s SFX always
        const double minDur = enforceMinDuration60s ? 60.0 : 3.0;
        if (c.duration > 0.0 && c.duration < minDur)
            continue;

        // Exclude recently played tracks in session
        if (excludeRecent && context.recentTracks.size() > 0
            && isTrackInRecentHistory(c.title, c.artist, c.file, context.recentTracks))
        {
            continue;
        }

        AutomixBpmMatch bpmMatch;
        if (strictAutomixBpmTiers && context.bpm > 20.0 && c.bpm > 20.0)
        {
            bpmMatch = classifyAutomixBpmMatch(c.bpm, context.bpm, pitchRangePct);
            // Descartar x4 / ÷4 en el scorer de Automix (nunca emparejar a cuádruple/cuarta velocidad)
            if (bpmMatch.isQuadrupleMultiple)
                continue;
        }

        int score = 0;
        const auto candArtistNorm = normalizeTrackMetadata(c.artist);
        const auto candFileNorm = normalizeTrackMetadata(c.file.getFileNameWithoutExtension());

        // 1. Artist affinity
        if (curArtistKnown && !isGenericArtistPlaceholder(candArtistNorm))
        {
            if (candArtistNorm == curArtistNorm)
                score += 60;
            else if (artistsCompatible(candArtistNorm, candFileNorm, curArtistNorm))
                score += 45;
        }

        // 2. Folder / Genre affinity
        if (curFolder.isNotEmpty() && c.folder.isNotEmpty()
            && curFolder != "Todas las Pistas" && c.folder != "Todas las Pistas")
        {
            if (c.folder.equalsIgnoreCase(curFolder))
                score += 35;
        }

        // 3. BPM proximity (en Automix: clasificación estricta x1 > x2/÷2; fuera: normalizeBpmTo)
        double candAbsDiff = 1.0;
        if (context.bpm > 20.0 && c.bpm > 20.0)
        {
            const double candNorm = strictAutomixBpmTiers
                                        ? bpmMatch.matchedBpm
                                        : AudioEngine::normalizeBpmTo(c.bpm, context.bpm);
            const double signedDelta = (candNorm - context.bpm) / context.bpm;
            const double absDiff = std::abs(signedDelta);
            candAbsDiff = absDiff;

            if (!strictAutomixBpmTiers || bpmMatch.tier != AutomixBpmTier::FallbackIncompatible)
            {
                if (absDiff <= 0.04)
                    score += 25;
                else if (absDiff <= 0.08)
                    score += 18;
                else if (absDiff <= 0.15)
                    score += 8;
            }

            switch (context.energyIntent)
            {
                case AIEnergyIntent::WarmUp:
                case AIEnergyIntent::CoolDown:
                    if (signedDelta >= -0.08 && signedDelta <= 0.01)
                        score += 10;
                    else if (signedDelta > 0.05)
                        score -= 8;
                    break;
                case AIEnergyIntent::Build:
                    if (signedDelta >= 0.005 && signedDelta <= 0.07)
                        score += 12;
                    else if (signedDelta < -0.04)
                        score -= 6;
                    break;
                case AIEnergyIntent::Peak:
                    if (candNorm >= 124.0 || signedDelta >= 0.0)
                        score += 10;
                    break;
                case AIEnergyIntent::Maintain:
                    if (absDiff <= 0.025)
                        score += 10;
                    break;
                case AIEnergyIntent::Auto:
                default:
                    break;
            }
        }

        // 4. Harmonic Key (Camelot Wheel)
        const int keyDist = camelotDistance(context.key, c.key);
        if (keyDist == 0)
            score += 22;
        else if (keyDist == 1)
            score += 16;
        else if (keyDist == 2)
            score += 5;

        // 5. Energy curve fit + personal rating (1-5 stars)
        if (c.rating > 0)
            score += juce::jlimit(0, 5, c.rating) * 4;

        switch (context.energyIntent)
        {
            case AIEnergyIntent::WarmUp:
            case AIEnergyIntent::CoolDown:
                if (c.meanEnergy <= 0.55f)
                    score += 8;
                else if (c.meanEnergy > 0.78f)
                    score -= 5;
                break;
            case AIEnergyIntent::Build:
            case AIEnergyIntent::Peak:
                if (c.meanEnergy >= 0.60f)
                    score += 8;
                break;
            case AIEnergyIntent::Maintain:
                if (std::abs(c.meanEnergy - 0.55f) <= 0.20f)
                    score += 6;
                break;
            case AIEnergyIntent::Auto:
            default:
                break;
        }

        ScoredTrackCandidate entry;
        entry.score = score;
        entry.originalIndex = static_cast<int>(i);
        entry.bpmTier = strictAutomixBpmTiers ? bpmMatch.tier : AutomixBpmTier::DirectX1Preferred;
        entry.bpmAbsDeltaPct = candAbsDiff;
        entry.item = c;
        scored.push_back(std::move(entry));
    }

    if (strictAutomixBpmTiers)
    {
        sortAutomixScoredByTierAndScore(scored);
    }
    else
    {
        std::stable_sort(scored.begin(), scored.end(), [](const ScoredTrackCandidate& a, const ScoredTrackCandidate& b) {
            return a.score > b.score;
        });
    }

    return scored;
}

std::vector<ScoredTrackCandidate> AIService::orderCandidatesChain(
    const CurrentTrackContext& initialContext,
    const std::vector<CandidateTrackInfo>& candidates,
    bool excludeRecent,
    double pitchRangePct)
{
    std::vector<ScoredTrackCandidate> ordered;
    if (candidates.empty())
        return ordered;

    std::vector<bool> used(candidates.size(), false);
    CurrentTrackContext curCtx = initialContext;

    // Excluir la pista que ya está sonando si viene en initialContext
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const auto& c = candidates[i];
        if ((c.duration > 0.0 && c.duration < 3.0)
            || (initialContext.title.isNotEmpty()
                && matchesLocalTrack(c, initialContext.title, initialContext.artist)))
        {
            used[i] = true;
        }
    }

    // Si no hay deck activo con BPM/Key de referencia, elegir el mejor tema de apertura
    const bool hasSeed = (curCtx.bpm >= 20.0) || (curCtx.key.isNotEmpty() && curCtx.key != "--");
    if (!hasSeed)
    {
        int bestSeed = -1;
        int bestSeedScore = -10000;
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            if (used[i])
                continue;
            const auto& c = candidates[i];
            int s = c.rating * 10;
            if (c.bpm >= 40.0) s += 15;
            if (c.key.isNotEmpty() && c.key != "--") s += 10;
            if (c.introType.isNotEmpty()) s += 5;
            if (curCtx.energyIntent == AIEnergyIntent::WarmUp || curCtx.energyIntent == AIEnergyIntent::Build)
                s += (c.meanEnergy <= 0.60f) ? 8 : 0;
            else if (curCtx.energyIntent == AIEnergyIntent::Peak)
                s += (c.meanEnergy >= 0.62f) ? 8 : 0;
            if (s > bestSeedScore)
            {
                bestSeedScore = s;
                bestSeed = static_cast<int>(i);
            }
        }
        if (bestSeed >= 0)
        {
            const size_t idx = static_cast<size_t>(bestSeed);
            used[idx] = true;
            ordered.push_back({ bestSeedScore, bestSeed, AutomixBpmTier::DirectX1Preferred, 0.0, candidates[idx] });
            curCtx.title = candidates[idx].title;
            curCtx.artist = candidates[idx].artist;
            curCtx.bpm = candidates[idx].bpm;
            curCtx.key = candidates[idx].key;
            curCtx.folder = candidates[idx].folder;
        }
    }

    while (ordered.size() < candidates.size())
    {
        std::vector<CandidateTrackInfo> remaining;
        std::vector<int> remainingOrigIdx;
        remaining.reserve(candidates.size() - ordered.size());
        remainingOrigIdx.reserve(candidates.size() - ordered.size());
        for (size_t i = 0; i < candidates.size(); ++i)
        {
            if (!used[i])
            {
                remaining.push_back(candidates[i]);
                remainingOrigIdx.push_back(static_cast<int>(i));
            }
        }
        if (remaining.empty())
            break;

        auto ranked = scoreLocalCandidates(curCtx, remaining, excludeRecent, false, true, pitchRangePct);
        if (ranked.empty() && excludeRecent)
            ranked = scoreLocalCandidates(curCtx, remaining, false, false, true, pitchRangePct);
        if (ranked.empty())
            break;

        const auto& pick = ranked.front();
        const int origIdx = remainingOrigIdx[static_cast<size_t>(pick.originalIndex)];
        used[static_cast<size_t>(origIdx)] = true;
        ordered.push_back({ pick.score, origIdx, pick.bpmTier, pick.bpmAbsDeltaPct, pick.item });

        curCtx.title = pick.item.title;
        curCtx.artist = pick.item.artist;
        if (pick.item.bpm >= 20.0)
            curCtx.bpm = pick.item.bpm;
        if (pick.item.key.isNotEmpty() && pick.item.key != "--")
            curCtx.key = pick.item.key;
        curCtx.folder = pick.item.folder;
    }

    return ordered;
}

void AIService::resolveLocalMatches(std::vector<AIRecommendation>& recs,
                                    const std::vector<juce::File>& localLibraryFiles)
{
    std::vector<CandidateTrackInfo> wrapped;
    wrapped.reserve(localLibraryFiles.size());
    for (const auto& f : localLibraryFiles)
    {
        CandidateTrackInfo c;
        c.title = f.getFileNameWithoutExtension();
        c.file = f;
        wrapped.push_back(std::move(c));
    }
    resolveLocalMatches(recs, wrapped);
}

void AIService::resolveLocalMatches(std::vector<AIRecommendation>& recs,
                                    const std::vector<CandidateTrackInfo>& localCandidates)
{
    for (auto& r : recs)
    {
        r.isLocal = false;
        r.localFile = juce::File();

        for (const auto& c : localCandidates)
        {
            if (matchesLocalTrack(c, r.title, r.artist))
            {
                r.isLocal = true;
                r.localFile = c.file;
                if (r.bpm <= 0.0 && c.bpm > 0.0)
                    r.bpm = c.bpm;
                if (r.key.isEmpty() && c.key.isNotEmpty() && c.key != "--")
                    r.key = c.key;
                break;
            }
        }
    }
}

namespace
{
juce::String stripDiacriticsLower(const juce::String& input)
{
    static const struct { const char* from; const char* to; } map[] = {
        { "á", "a" }, { "à", "a" }, { "ä", "a" }, { "â", "a" },
        { "é", "e" }, { "è", "e" }, { "ë", "e" }, { "ê", "e" },
        { "í", "i" }, { "ì", "i" }, { "ï", "i" }, { "î", "i" },
        { "ó", "o" }, { "ò", "o" }, { "ö", "o" }, { "ô", "o" },
        { "ú", "u" }, { "ù", "u" }, { "ü", "u" }, { "û", "u" },
        { "ñ", "n" }, { "ç", "c" }
    };
    auto s = input.toLowerCase().trim();
    for (const auto& p : map)
        s = s.replace(juce::String::fromUTF8(p.from), p.to);
    return s;
}

bool extractEnvelopeTextContent(const juce::String& rawJson,
                                  juce::String& outText,
                                  bool& outTruncated,
                                  juce::String& outError)
{
    outText.clear();
    outTruncated = false;

    auto parsed = juce::JSON::parse(rawJson);
    if (parsed.isArray())
    {
        outText = rawJson;
        return true;
    }
    if (!parsed.isObject())
    {
        outError = LanguageManager::trUtf8("Respuesta no válida del servidor de IA.",
                                           "Invalid response from AI server.");
        return false;
    }

    if (parsed.hasProperty("candidates"))
    {
        auto candidates = parsed["candidates"];
        if (candidates.isArray() && candidates.size() > 0)
        {
            auto first = candidates[0];
            if (first["finishReason"].toString().toUpperCase() == "MAX_TOKENS")
                outTruncated = true;
            if (first.hasProperty("content") && first["content"].hasProperty("parts"))
            {
                auto parts = first["content"]["parts"];
                if (parts.isArray())
                {
                    for (int p = 0; p < parts.size(); ++p)
                        outText += parts[p]["text"].toString();
                }
            }
        }
    }
    else if (parsed.hasProperty("choices"))
    {
        auto choices = parsed["choices"];
        if (choices.isArray() && choices.size() > 0)
        {
            auto first = choices[0];
            if (first["finish_reason"].toString().toLowerCase() == "length")
                outTruncated = true;
            if (first.hasProperty("message") && first["message"].hasProperty("content"))
                outText = first["message"]["content"].toString();
        }
    }
    else if (parsed.hasProperty("content"))
    {
        auto content = parsed["content"];
        if (content.isArray())
        {
            for (int c = 0; c < content.size(); ++c)
            {
                if (content[c]["type"].toString() == "text" || content[c].hasProperty("text"))
                    outText += content[c]["text"].toString();
            }
        }
        if (parsed["stop_reason"].toString().toLowerCase() == "max_tokens")
            outTruncated = true;
    }
    else if (parsed.hasProperty("recommendations") || parsed.hasProperty("tracks") || parsed.hasProperty("playlist"))
    {
        outText = rawJson;
    }

    if (outText.isEmpty())
    {
        if (parsed.hasProperty("error"))
        {
            const auto& errProp = parsed["error"];
            if (errProp.isString())
                outError = errProp.toString();
            else if (errProp.isObject())
                outError = errProp["message"].toString();
        }
        if (outError.isEmpty())
        {
            outError = LanguageManager::trUtf8("No se pudo interpretar el contenido generado por la IA.",
                                               "Could not interpret the AI-generated content.");
        }
        return false;
    }
    return true;
}

juce::String buildRadioPlaylistPrompt(const juce::String& userRequestText,
                                      const CurrentTrackContext& seed,
                                      int targetCount)
{
    juce::String prompt;
    prompt << juce::String::fromUTF8(
        "Actúa como un DJ profesional programador de sets en vivo y radio continua.\n");

    if (userRequestText.trim().isNotEmpty())
    {
        prompt << juce::String::fromUTF8("PEDIDO EN VIVO DEL DJ: \"") << userRequestText.trim() << "\"\n";
        prompt << juce::String::fromUTF8(
            "Reglas para el pedido:\n"
            "- TOLERANCIA ORTOGRÁFICA: interpreta y corrige automáticamente nombres de artistas, canciones o géneros mal escritos "
            "(ej: 'daddy yankye' -> 'Daddy Yankee', 'wising' -> 'Wisin', 'carol g' -> 'Karol G', 'regeton' -> 'Reggaeton').\n"
            "- REPARTO EQUILIBRADO Y ORDEN ESTRICTO:\n"
            "  1) PRIMERO ordena los temas más escuchados / hits principales y más bailables del pedido.\n"
            "  2) SEGUNDO ordena por afinidad de BPM cercano (±8-10% respecto al plato activo si hay uno sonando), mismo género/estilo y vibra de pista.\n"
            "  - Si el pedido menciona varios artistas, reparte las ")
               << juce::String(targetCount)
               << juce::String::fromUTF8(" canciones de forma equilibrada entre ellos.\n"
            "  - Prioriza temas que habitualmente tienen versiones de pista/club (Extended Mix, Intro/Outro, Club Edit).\n");
    }
    else
    {
        prompt << juce::String::fromUTF8(
            "MODO RADIO IA (semilla actual): genera una continuación coherente del set actual sin pedido manual.\n"
            "Ordena estrictamente: 1) primero los hits más escuchados compatibles; 2) segundo afinidad de BPM cercano (±8-10%), mismo género y vibra de pista.\n"
            "Prioriza temas con versiones de club/DJ (Extended Mix, Intro/Outro, Club Edit).\n");
    }

    if (seed.title.isNotEmpty() || seed.artist.isNotEmpty() || seed.bpm > 0.0)
    {
        prompt << juce::String::fromUTF8("PISTA ACTIVA EN CABINA (anclaje de mezcla):\n");
        if (seed.title.isNotEmpty())
            prompt << "- Título: \"" << seed.title << "\"\n";
        if (seed.artist.isNotEmpty())
            prompt << "- Artista: \"" << seed.artist << "\"\n";
        if (seed.bpm > 0.0)
        {
            const double lowBpm = seed.bpm * 0.91;
            const double highBpm = seed.bpm * 1.09;
            prompt << "- BPM activo real: " << juce::String(seed.bpm, 1)
                   << juce::String::fromUTF8(" -> PRIORIZA canciones cuyo tempo real esté dentro de ±8-10% (aprox. ")
                   << juce::String(lowBpm, 0) << "-" << juce::String(highBpm, 0)
                   << juce::String::fromUTF8(" BPM) y mantén coherencia de energía y vibra de pista (evita baladas lentas o saltos bruscos).\n");
        }
        if (seed.key.isNotEmpty() && seed.key != "--" && seed.key != "YT")
            prompt << "- Tonalidad Camelot activa: " << seed.key << " (prioriza compatibilidad armónica cuando sea posible).\n";
    }

    if (seed.audienceAlsoPlays.size() > 0)
    {
        prompt << juce::String::fromUTF8("- Co-ocurrencias reales de audiencia: ");
        const int maxRel = std::min(seed.audienceAlsoPlays.size(), 8);
        for (int i = 0; i < maxRel; ++i)
        {
            if (i > 0) prompt << " | ";
            prompt << "\"" << seed.audienceAlsoPlays[i] << "\"";
        }
        prompt << "\n";
    }

    if (seed.recentTracks.size() > 0)
    {
        prompt << juce::String::fromUTF8("- HISTORIAL RECIENTE (PROHIBIDO repetir estas canciones): ");
        const int maxRecent = std::min(seed.recentTracks.size(), 15);
        for (int i = 0; i < maxRecent; ++i)
        {
            if (i > 0) prompt << " | ";
            prompt << "\"" << seed.recentTracks[i] << "\"";
        }
        prompt << "\n";
    }

    prompt << juce::String::fromUTF8("\nCANTIDAD EXACTA REQUERIDA: ") << juce::String(targetCount) << " canciones.\n";
    prompt << juce::String::fromUTF8(
        "GÉNERO NORMALIZADO OBLIGATORIO: el campo \"genre\" DEBE ser EXACTAMENTE uno de estos valores:\n"
        "\"House\", \"Tech House\", \"Reggaeton\", \"Cumbia\", \"Cachengue\", \"Pop\", \"Hip-Hop\", \"Electronica\", \"Rock\", \"80s-90s\", \"Otros\".\n\n"
        "FORMATO DE SALIDA ESTRICTO:\n"
        "Devuelve ÚNICAMENTE un array JSON válido (sin markdown, sin ``` y sin texto antes ni después):\n"
        "[\n"
        "  {\"artist\": \"Daddy Yankee\", \"title\": \"Gasolina\", \"genre\": \"Reggaeton\"}\n"
        "]\n");
    return prompt;
}
} // namespace

juce::String AIService::normalizeRadioGenre(const juce::String& rawGenre)
{
    const auto g = stripDiacriticsLower(rawGenre);
    if (g.isEmpty())
        return "Otros";

    if (g == "tech house" || g == "techhouse" || g.contains("tech house") || g.contains("latin tech") || g.contains("minimal tech"))
        return "Tech House";
    if (g == "house" || g.contains("afro house") || g.contains("deep house") || g.contains("progressive house")
        || g.contains("funky house") || g.contains("piano house") || g.contains("tropical house") || g.contains("house"))
        return "House";
    if (g == "reggaeton" || g.contains("reggaeton") || g.contains("regueton") || g.contains("perreo")
        || g.contains("dembow") || g.contains("urbano") || g.contains("latin urban"))
        return "Reggaeton";
    if (g == "cumbia" || g.contains("cumbia"))
        return "Cumbia";
    if (g == "cachengue" || g.contains("cachengue") || g.contains("rkt") || g.contains("turreo")
        || g.contains("cuarteto") || g.contains("guaracha") || g.contains("fiesta"))
        return "Cachengue";
    if (g == "hip-hop" || g.contains("hip-hop") || g.contains("hip hop") || g.contains("rap") || g.contains("trap"))
        return "Hip-Hop";
    if (g == "electronica" || g.contains("electron") || g.contains("edm") || g.contains("techno")
        || g.contains("trance") || g.contains("electro") || g.contains("dance") || g.contains("dubstep") || g.contains("drum"))
        return "Electronica";
    if (g == "80s-90s" || g.contains("80s") || g.contains("90s") || g.contains("retro") || g.contains("disco") || g.contains("classic"))
        return "80s-90s";
    if (g == "rock" || g.contains("rock") || g.contains("indie") || g.contains("punk") || g.contains("metal"))
        return "Rock";
    if (g == "pop" || g.contains("pop") || g.contains("synth") || g.contains("latino"))
        return "Pop";

    return "Otros";
}

std::vector<RadioPlaylistCandidate> AIService::parseRadioPlaylistJson(const juce::String& rawText,
                                                                      juce::String& outError)
{
    std::vector<RadioPlaylistCandidate> list;
    juce::String cleanText = rawText.trim();
    if (cleanText.startsWith("```json"))
    {
        cleanText = cleanText.substring(7);
        if (cleanText.endsWith("```"))
            cleanText = cleanText.dropLastCharacters(3).trim();
    }
    else if (cleanText.startsWith("```"))
    {
        cleanText = cleanText.substring(3);
        if (cleanText.endsWith("```"))
            cleanText = cleanText.dropLastCharacters(3).trim();
    }
    cleanText = cleanText.trim();

    const int openBracket = cleanText.indexOf("[");
    const int openBrace = cleanText.indexOf("{");
    int start = -1;
    juce::String closeCh;
    if (openBracket >= 0 && (openBrace < 0 || openBracket < openBrace))
    {
        start = openBracket;
        closeCh = "]";
    }
    else if (openBrace >= 0)
    {
        start = openBrace;
        closeCh = "}";
    }
    if (start > 0)
        cleanText = cleanText.substring(start).trim();
    const int end = (start >= 0) ? cleanText.lastIndexOf(closeCh) : -1;
    if (end > 0)
        cleanText = cleanText.substring(0, end + 1).trim();

    auto parsed = juce::JSON::parse(cleanText);
    juce::var items;
    if (parsed.isArray())
        items = parsed;
    else if (parsed.isObject())
    {
        if (parsed.hasProperty("tracks")) items = parsed["tracks"];
        else if (parsed.hasProperty("playlist")) items = parsed["playlist"];
        else if (parsed.hasProperty("recommendations")) items = parsed["recommendations"];
    }

    if (!items.isArray() || items.size() == 0)
    {
        outError = LanguageManager::trUtf8("Formato JSON de Radio IA no reconocido.",
                                           "Unrecognized AI Radio JSON format.");
        return list;
    }

    for (int i = 0; i < items.size(); ++i)
    {
        auto it = items[i];
        if (!it.isObject())
            continue;
        RadioPlaylistCandidate c;
        c.artist = it["artist"].toString().trim();
        c.title = it["title"].toString().trim();
        c.genre = normalizeRadioGenre(it["genre"].toString());
        if (c.title.isNotEmpty() && c.artist.isNotEmpty())
            list.push_back(std::move(c));
    }

    if (list.empty())
    {
        outError = LanguageManager::trUtf8("La lista de Radio IA está vacía.",
                                           "AI Radio playlist is empty.");
    }
    return list;
}

void AIService::requestRadioPlaylistAsync(
    const juce::String& userRequestText,
    const CurrentTrackContext& activeDeckSeed,
    int requestedCount,
    std::function<void(const std::vector<RadioPlaylistCandidate>&, const juce::String&)> onComplete)
{
    const int targetCount = (requestedCount <= 0) ? 7 : juce::jlimit(1, 24, requestedCount);
    const auto provider = getProvider();
    const auto apiKey = getApiKey(provider);
    const auto localEndpoint = getLocalEndpoint();
    auto modelName = getModel(provider).trim();
    if (!isValidModelName(modelName))
        modelName = getDefaultModel(provider);

    std::thread([userRequestText, activeDeckSeed, targetCount, provider, apiKey, modelName, localEndpoint, onComplete]() {
        CurrentTrackContext enriched = activeDeckSeed;
        if (userRequestText.trim().isEmpty() && enriched.videoId.isNotEmpty())
        {
            auto signals = YouTubeService::getAudienceSignals(enriched.videoId);
            enriched.audienceAlsoPlays = signals.related;
            enriched.videoTags = signals.tags;
        }

        std::vector<RadioPlaylistCandidate> candidates;
        juce::String lastError;
        const bool canCallLlm = (provider == AIProvider::Local) || apiKey.isNotEmpty();

        if (canCallLlm)
        {
            bool apiError = false;
            const auto basePrompt = buildRadioPlaylistPrompt(userRequestText, enriched, targetCount);
            for (int attempt = 0; attempt < 2 && candidates.empty() && !apiError; ++attempt)
            {
                const auto promptText = (attempt == 0)
                    ? basePrompt
                    : (basePrompt + juce::String::fromUTF8("\nResponde SOLO el array JSON [{\"artist\":\"...\",\"title\":\"...\",\"genre\":\"...\"}], sin markdown."));
                juce::String rawResponse;
                int statusCode = 0;
                if (!executeChatRequest(provider, apiKey, modelName, localEndpoint,
                                        promptText, 1600, rawResponse, lastError, statusCode, true))
                {
                    break;
                }

                juce::String envelopeText;
                bool truncated = false;
                auto envelope = juce::JSON::parse(rawResponse);
                apiError = envelope.isObject()
                    && (envelope.hasProperty("error") || envelope["type"].toString() == "error" || statusCode >= 400);
                if (!extractEnvelopeTextContent(rawResponse, envelopeText, truncated, lastError))
                {
                    if (apiError)
                        break;
                    continue;
                }

                candidates = parseRadioPlaylistJson(envelopeText, lastError);
                if (candidates.empty() && truncated)
                    lastError = LanguageManager::trUtf8("Respuesta truncada de IA.", "Truncated AI response.");
            }
        }
        else
        {
            lastError = LanguageManager::trUtf8("Clave API de IA no configurada.", "AI API key not configured.");
        }

        // Fallback determinístico si no hay API key o falló la IA
        if (candidates.empty())
        {
            const juce::String req = userRequestText.trim();
            if (req.isNotEmpty())
            {
                juce::StringArray tokens;
                tokens.addTokens(req, ",;/", "\"");
                tokens.trim();
                tokens.removeEmptyStrings();
                if (tokens.isEmpty())
                    tokens.add(req);

                const auto inferredGenre = normalizeRadioGenre(req);
                for (int i = 0; i < targetCount; ++i)
                {
                    const auto q = tokens[i % tokens.size()];
                    const auto yt = YouTubeService::searchPublic(q + " official audio");
                    for (const auto& r : yt)
                    {
                        if (r.durationSeconds < 120 || r.durationSeconds > 510)
                            continue;
                        if (isTrackInRecentHistory(r.title, r.artist, juce::File(), enriched.recentTracks))
                            continue;
                        bool dup = false;
                        for (const auto& ex : candidates)
                        {
                            if (matchesLocalTrack(ex.title, ex.artist, juce::File(), r.title, r.artist))
                            {
                                dup = true;
                                break;
                            }
                        }
                        if (dup)
                            continue;
                        RadioPlaylistCandidate c;
                        c.artist = r.artist;
                        c.title = r.title;
                        c.genre = inferredGenre;
                        candidates.push_back(std::move(c));
                        break;
                    }
                }
            }
            else if (enriched.audienceAlsoPlays.size() > 0)
            {
                const auto inferredGenre = normalizeRadioGenre(enriched.folder);
                for (const auto& rel : enriched.audienceAlsoPlays)
                {
                    if ((int)candidates.size() >= targetCount)
                        break;
                    auto parts = juce::StringArray::fromTokens(rel, "—-", "");
                    RadioPlaylistCandidate c;
                    if (parts.size() >= 2)
                    {
                        c.title = parts[0].trim();
                        c.artist = parts[1].trim();
                    }
                    else
                    {
                        c.title = rel.trim();
                        c.artist = enriched.artist.isNotEmpty() ? enriched.artist : "Various";
                    }
                    c.genre = inferredGenre;
                    if (c.title.isNotEmpty() && !isTrackInRecentHistory(c.title, c.artist, juce::File(), enriched.recentTracks))
                        candidates.push_back(std::move(c));
                }
            }
            if (!candidates.empty())
                lastError.clear();
        }

        // Filtrar historial reciente y deduplicar candidatos
        if (!candidates.empty())
        {
            std::vector<RadioPlaylistCandidate> clean;
            clean.reserve(candidates.size());
            for (const auto& c : candidates)
            {
                if (enriched.recentTracks.size() > 0
                    && isTrackInRecentHistory(c.title, c.artist, juce::File(), enriched.recentTracks))
                    continue;
                bool dup = false;
                for (const auto& prev : clean)
                {
                    if (matchesLocalTrack(prev.title, prev.artist, juce::File(), c.title, c.artist))
                    {
                        dup = true;
                        break;
                    }
                }
                if (!dup)
                    clean.push_back(c);
            }
            if (!clean.empty())
                candidates = std::move(clean);
        }

        juce::MessageManager::callAsync([onComplete, candidates = std::move(candidates), lastError]() {
            if (onComplete)
                onComplete(candidates, lastError);
        });
    }).detach();
}
