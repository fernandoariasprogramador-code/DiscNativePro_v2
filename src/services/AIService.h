#pragma once

#include <juce_core/juce_core.h>
#include "AutomixBpmScorer.h"
#include <functional>
#include <vector>

enum class AIProvider
{
    Gemini,
    OpenAI,
    Claude,
    DeepSeek,
    OpenRouter,
    Local
};

enum class AISearchScope
{
    LocalLibrary,
    Discover
};

enum class AIEnergyIntent
{
    Auto,
    WarmUp,
    Maintain,
    Build,
    Peak,
    CoolDown
};

struct AIRecommendation
{
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::String genre;
    juce::String reason;

    // Affinity signal: "crowd" (el público la pone junto a esta) > "genre" > "harmonic"
    juce::String matchType { "genre" };
    int energy { 0 }; // 1-10, 0 = desconocido
    bool known { true }; // false = el modelo no reconoce la pista -> fallback por género

    // Hybrid library resolution (badge only, never reorders)
    bool isLocal { false };
    juce::File localFile;

    // Fase 4: receta creativa opcional de transición Auto-DJ
    juce::String transitionType; // "", "eq_swap_16", "eq_swap_32", "slam_cut", "intro_layer"
    bool useStems { false };
};

struct CandidateTrackInfo
{
    int index { 0 };
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::String folder;
    double duration { 0.0 };
    juce::File file;
    // Metadatos ligeros opcionales de estructura (nunca audio crudo)
    juce::String introType;
    double mixInSeconds { 0.0 };
    double mixOutSeconds { 0.0 };
    int rating { 0 };
    float meanEnergy { 0.5f };
};

struct CurrentTrackContext
{
    juce::String title;
    juce::String artist;
    double bpm { 0.0 };
    juce::String key;
    juce::String folder;
    bool isVideo { false };
    int activeDeck { 1 };
    juce::String videoId; // YouTube ID cuando isVideo (para señal de audiencia)
    AISearchScope scope { AISearchScope::Discover };
    AIEnergyIntent energyIntent { AIEnergyIntent::Auto };
    juce::StringArray audienceAlsoPlays; // "la audiencia también ve/mezcla" (scrape Up Next)
    juce::StringArray videoTags; // tags de videos.list (solo con API key oficial)
    juce::StringArray recentTracks; // historial reciente de la sesión para evitar repeticiones
    std::vector<CandidateTrackInfo> libraryCandidates; // Pistas locales disponibles en la biblioteca
};

struct RadioPlaylistCandidate
{
    juce::String artist;
    juce::String title;
    juce::String genre;
};

struct ScoredTrackCandidate
{
    int score { 0 };
    int originalIndex { 0 };
    AutomixBpmTier bpmTier { AutomixBpmTier::FallbackIncompatible };
    double bpmAbsDeltaPct { 1.0 };
    CandidateTrackInfo item;
};

class AIService
{
public:
    static juce::File getSettingsFile();

    // Provider & Configuration
    static AIProvider getProvider();
    static void setProvider(AIProvider provider);
    static juce::String getProviderName(AIProvider provider);

    static juce::String getApiKey(AIProvider provider);
    static void setApiKey(AIProvider provider, const juce::String& key);

    static juce::String getDefaultLocalEndpoint();
    static juce::String getLocalEndpoint();
    static void setLocalEndpoint(const juce::String& endpoint);

    // Migración única: mueve todas las keys legacy de settings.json al almacén seguro.
    static void migrateLegacySecrets();

    // Model per provider (user-configurable, persisted; never hardcoded at call sites)
    static juce::String getDefaultModel(AIProvider provider);
    static juce::StringArray getAvailableModels(AIProvider provider);
    static juce::String getModel(AIProvider provider);
    static void setModel(AIProvider provider, const juce::String& model);

    // Live model discovery using the provided API key / endpoint
    static juce::StringArray fetchModelsSync(AIProvider provider,
                                             const juce::String& apiKey,
                                             const juce::String& localEndpoint,
                                             juce::String& outError);

    static bool isEnabled();
    static void setEnabled(bool enabled);

    static bool isConfigured();

    // Shared session energy intention (synchronized between AIMatchView & AutoMix IA)
    static AIEnergyIntent getSessionEnergyIntent();
    static void setSessionEnergyIntent(AIEnergyIntent intent);
    static juce::String getEnergyIntentLabel(AIEnergyIntent intent);

    // Asynchronous connection validation & model discovery for Settings -> AI
    static void testConnectionAsync(
        AIProvider provider,
        const juce::String& apiKey,
        const juce::String& model,
        const juce::String& localEndpoint,
        std::function<void(bool ok,
                           const juce::String& message,
                           const juce::StringArray& fetchedModels,
                           const juce::String& resolvedModel)> onComplete);

    // Asynchronous Recommendation Generation
    // Returns results on the JUCE Message Thread
    static void requestRecommendationsAsync(
        const CurrentTrackContext& context,
        std::function<void(const std::vector<AIRecommendation>& recommendations, const juce::String& errorMsg)> onComplete);

    // Asynchronous Local + Crowd fallback (no API key required)
    static void buildLocalAndCrowdRecommendationsAsync(
        const CurrentTrackContext& context,
        const std::vector<CandidateTrackInfo>& localCandidates,
        std::function<void(const std::vector<AIRecommendation>& recommendations, const juce::String& statusMsg)> onComplete);

    // Radio IA / Pedido en Vivo en YouTube:
    // Normaliza cualquier texto de género a la taxonomía fija DJ (House, Tech House,
    // Reggaeton, Cumbia, Cachengue, Pop, Hip-Hop, Electronica, Rock, 80s-90s, Otros).
    static juce::String normalizeRadioGenre(const juce::String& rawGenre);

    // Parsea un payload JSON estricto [{"artist":"...","title":"...","genre":"..."}]
    // (soporta cercas markdown o preámbulos leves).
    static std::vector<RadioPlaylistCandidate> parseRadioPlaylistJson(const juce::String& rawText,
                                                                      juce::String& outError);

    // Genera una playlist curada para YouTube (anclada al BPM/Camelot activo o a un
    // pedido libre tolerante a errores ortográficos). Devuelve en el Message Thread.
    static void requestRadioPlaylistAsync(
        const juce::String& userRequestText,
        const CurrentTrackContext& activeDeckSeed,
        int requestedCount,
        std::function<void(const std::vector<RadioPlaylistCandidate>& candidates,
                           const juce::String& errorMsg)> onComplete);

    // Shared DJ harmony, metadata normalization, matching and local scoring helpers
    static bool areCamelotKeysCompatible(const juce::String& k1, const juce::String& k2);
    static juce::String normalizeTrackMetadata(const juce::String& text);
    static bool matchesLocalTrack(const juce::String& trackTitle,
                                  const juce::String& trackArtist,
                                  const juce::File& trackFile,
                                  const juce::String& recTitle,
                                  const juce::String& recArtist);
    static bool matchesLocalTrack(const CandidateTrackInfo& candidate,
                                  const juce::String& recTitle,
                                  const juce::String& recArtist);
    static bool isTrackInRecentHistory(const juce::String& trackTitle,
                                       const juce::String& trackArtist,
                                       const juce::File& trackFile,
                                       const juce::StringArray& recentTracks);
    static std::vector<ScoredTrackCandidate> scoreLocalCandidates(
        const CurrentTrackContext& context,
        const std::vector<CandidateTrackInfo>& candidates,
        bool excludeRecent = true,
        bool enforceMinDuration60s = true,
        bool strictAutomixBpmTiers = false,
        double pitchRangePct = 10.0);

    // Ordenamiento encadenado greedy (niveles BPM x1 > x2/÷2, Camelot, curva de
    // energía y valoración rating) para listas de Automix ya analizadas.
    static std::vector<ScoredTrackCandidate> orderCandidatesChain(
        const CurrentTrackContext& initialContext,
        const std::vector<CandidateTrackInfo>& candidates,
        bool excludeRecent = false,
        double pitchRangePct = 10.0);

    // Helper to resolve whether a recommendation matches any track in local library
    static void resolveLocalMatches(std::vector<AIRecommendation>& recs,
                                    const std::vector<juce::File>& localLibraryFiles);
    static void resolveLocalMatches(std::vector<AIRecommendation>& recs,
                                    const std::vector<CandidateTrackInfo>& localCandidates);

private:
    static juce::String getProviderKeyName(AIProvider provider);
    static bool isValidModelName(const juce::String& model);
    static juce::String buildPrompt(const CurrentTrackContext& context);
    static std::vector<AIRecommendation> parseResponse(AIProvider provider, const juce::String& rawJson, juce::String& outError);
    // Fallback determinístico desde Up Next (cero IA): garantiza cards aunque la IA falle
    static std::vector<AIRecommendation> buildCrowdFallback(const CurrentTrackContext& context);
    static bool executeChatRequest(AIProvider provider,
                                   const juce::String& apiKey,
                                   const juce::String& modelName,
                                   const juce::String& localEndpoint,
                                   const juce::String& promptText,
                                   int maxTokens,
                                   juce::String& outRawResponse,
                                   juce::String& outError,
                                   int& outStatusCode,
                                   bool expectJsonArray = false);
};
