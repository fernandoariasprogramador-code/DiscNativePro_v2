#include "PhraseRingComponent.h"
#include "AppFonts.h"
#include "PhraseBeatMath.h"
#include "UiPalette.h"
#include <cmath>

namespace
{
    constexpr const char* kPhraseRingModeProperty = "ui.phraseRingMode";

    juce::String modeToSettingString(PhraseRingComponent::Mode mode)
    {
        switch (mode)
        {
            case PhraseRingComponent::Mode::Beats8:  return "8";
            case PhraseRingComponent::Mode::Beats16: return "16";
            case PhraseRingComponent::Mode::Beats32: return "32";
            case PhraseRingComponent::Mode::Auto:
            default:                                 return "auto";
        }
    }

    PhraseRingComponent::Mode settingStringToMode(const juce::String& raw)
    {
        const auto s = raw.trim().toLowerCase();
        if (s == "8")  return PhraseRingComponent::Mode::Beats8;
        if (s == "16") return PhraseRingComponent::Mode::Beats16;
        if (s == "32") return PhraseRingComponent::Mode::Beats32;
        return PhraseRingComponent::Mode::Auto;
    }
} // namespace

PhraseRingComponent::PhraseRingComponent(AudioEngine& engine)
    : audioEngine(engine)
{
    setOpaque(false);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    loadModeFromSettings();
    LanguageManager::getInstance().addListener(this);
    updateFromEngine();
    updateTooltip();
}

PhraseRingComponent::~PhraseRingComponent()
{
    LanguageManager::getInstance().removeListener(this);
}

void PhraseRingComponent::languageChanged()
{
    lastTooltipLength = -1;
    updateTooltip();
}

void PhraseRingComponent::loadModeFromSettings()
{
    const auto file = AudioEngine::getSettingsFile();
    if (!file.existsAsFile())
    {
        currentMode = Mode::Auto;
        return;
    }

    const auto json = juce::JSON::parse(file);
    if (!json.isObject() || !json.hasProperty(kPhraseRingModeProperty))
    {
        currentMode = Mode::Auto;
        return;
    }

    currentMode = settingStringToMode(json[kPhraseRingModeProperty].toString());
}

void PhraseRingComponent::saveModeToSettings() const
{
    auto file = AudioEngine::getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (!json.isObject())
        json = juce::var(new juce::DynamicObject());

    if (auto* obj = json.getDynamicObject())
        obj->setProperty(kPhraseRingModeProperty, modeToSettingString(currentMode));

    file.replaceWithText(juce::JSON::toString(json));
}

int PhraseRingComponent::resolveMasterDeckIndex() const noexcept
{
    if (audioEngine.isAutomixPhaseLockActive())
    {
        const int amMaster = audioEngine.getAutomixMasterDeck();
        if ((amMaster == 0 || amMaster == 1)
            && audioEngine.getDeck(amMaster).isLoaded()
            && audioEngine.getDeck(amMaster).isPlaying())
        {
            return amMaster;
        }
    }

    const auto& d0 = audioEngine.getDeck(0);
    const auto& d1 = audioEngine.getDeck(1);
    const bool p0 = d0.isLoaded() && d0.isPlaying();
    const bool p1 = d1.isLoaded() && d1.isPlaying();

    if (p0 && !p1) return 0;
    if (p1 && !p0) return 1;

    const float xf = audioEngine.getMixer().getCrossfader();
    if (p0 && p1)
    {
        if (xf < -0.02f) return 0;
        if (xf > 0.02f)  return 1;
        const float v0 = audioEngine.getMixer().getChannel(0).volumeFader.load();
        const float v1 = audioEngine.getMixer().getChannel(1).volumeFader.load();
        return (v0 >= v1) ? 0 : 1;
    }

    if (d0.isLoaded() && !d1.isLoaded()) return 0;
    if (d1.isLoaded() && !d0.isLoaded()) return 1;
    return (xf <= 0.0f) ? 0 : 1;
}

void PhraseRingComponent::updateTooltip()
{
    if (lastTooltipMode == currentMode && lastTooltipLength == activePhraseLength)
        return;

    lastTooltipMode = currentMode;
    lastTooltipLength = activePhraseLength;

    const juce::String beatsStr(activePhraseLength);
    if (currentMode == Mode::Auto)
    {
        setTooltip(LanguageManager::trUtf8(
            "Fraseo: AUTO (%1 tiempos) \xc2\xb7 Clic para cambiar",
            "Phrase: AUTO (%1 beats) \xc2\xb7 Click to switch").replace("%1", beatsStr));
    }
    else
    {
        setTooltip(LanguageManager::trUtf8(
            "Fraseo: %1 tiempos (manual) \xc2\xb7 Clic para cambiar",
            "Phrase: %1 beats (manual) \xc2\xb7 Click to switch").replace("%1", beatsStr));
    }
}

void PhraseRingComponent::updateFromEngine()
{
    const int masterIdx = resolveMasterDeckIndex();
    const auto& masterDeck = audioEngine.getDeck(masterIdx);

    int newLength = activePhraseLength;
    if (currentMode != Mode::Auto)
    {
        newLength = static_cast<int>(currentMode);
    }
    else
    {
        TrackFingerprint fp;
        fp.loaded = masterDeck.isLoaded();
        fp.originalBpm = masterDeck.getOriginalBpm();
        fp.durationSec = masterDeck.getLengthInSeconds();
        fp.sectionRev = masterDeck.getSectionRevision();
        fp.structureRev = masterDeck.getStructureRevision();
        fp.filePath = masterDeck.getCurrentFile().getFullPathName();

        if (masterIdx != lastMasterIndex || fp != lastMasterFingerprint)
        {
            lastMasterIndex = masterIdx;
            lastMasterFingerprint = fp;
            if (fp.loaded && fp.originalBpm > 0.0)
            {
                cachedAutoPhraseLength = PhraseBeatMath::detectDominantPhraseLength(
                    fp.originalBpm,
                    fp.durationSec,
                    masterDeck.getTrackStructure().energyProfile,
                    masterDeck.getSections());
            }
            else
            {
                cachedAutoPhraseLength = 16;
            }
        }
        newLength = cachedAutoPhraseLength;
    }

    bool changed = (newLength != activePhraseLength);
    activePhraseLength = newLength;

    for (int i = 0; i < 2; ++i)
    {
        const auto& d = audioEngine.getDeck(i);
        const bool ready = d.isLoaded() && d.getOriginalBpm() > 0.0;
        const double phase = ready
            ? PhraseBeatMath::computePhrasePhase(
                true, d.getOriginalBpm(), d.getPosition(), d.getFirstBeatOffset(), activePhraseLength)
            : -1.0;

        if (ready != deckReady[static_cast<size_t>(i)])
        {
            deckReady[static_cast<size_t>(i)] = ready;
            deckPhase[static_cast<size_t>(i)] = phase;
            changed = true;
        }
        else if (ready && std::abs(phase - deckPhase[static_cast<size_t>(i)]) >= 1e-4)
        {
            deckPhase[static_cast<size_t>(i)] = phase;
            changed = true;
        }
        else if (!ready && deckPhase[static_cast<size_t>(i)] >= 0.0)
        {
            deckPhase[static_cast<size_t>(i)] = -1.0;
            changed = true;
        }
    }

    updateTooltip();

    if (changed)
        repaint();
}

void PhraseRingComponent::mouseDown(const juce::MouseEvent& e)
{
    if (!e.mods.isLeftButtonDown())
        return;

    switch (currentMode)
    {
        case Mode::Auto:    currentMode = Mode::Beats8;  break;
        case Mode::Beats8:  currentMode = Mode::Beats16; break;
        case Mode::Beats16: currentMode = Mode::Beats32; break;
        case Mode::Beats32: currentMode = Mode::Auto;    break;
    }

    // Forzar re-evaluación inmediata incluso si el deck está en pausa
    lastMasterFingerprint = TrackFingerprint{};
    saveModeToSettings();
    updateFromEngine();
    repaint();
}

void PhraseRingComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    const float dia = std::min(bounds.getWidth(), bounds.getHeight()) - 2.0f;
    if (dia < 24.0f)
        return;

    const auto center = bounds.getCentre();
    const float outerRadius = dia * 0.5f;

    // 1. Pista circular oscura (#181B24) con borde sutil
    g.setColour(juce::Colour::fromRGB(24, 27, 36));
    g.fillEllipse(center.x - outerRadius, center.y - outerRadius, dia, dia);
    g.setColour(currentMode == Mode::Auto
                    ? juce::Colour::fromRGB(44, 50, 66)
                    : UiPalette::accent.withAlpha(0.60f));
    g.drawEllipse(center.x - outerRadius, center.y - outerRadius, dia, dia, 1.0f);

    // Radios concéntricos: exterior = Deck 2 (terracota), interior = Deck 1 (azul acero)
    const float strokeW = juce::jlimit(2.4f, 3.6f, dia * 0.072f);
    const float rOuter = outerRadius - strokeW * 0.5f - 2.0f;
    const float rInner = rOuter - strokeW - 2.0f;

    // 2. Carriles guía tenues para ambos anillos
    g.setColour(juce::Colour::fromRGB(34, 38, 50));
    g.drawEllipse(center.x - rOuter, center.y - rOuter, rOuter * 2.0f, rOuter * 2.0f, strokeW);
    g.drawEllipse(center.x - rInner, center.y - rInner, rInner * 2.0f, rInner * 2.0f, strokeW);

    // 3. Muescas radiales dividiendo los tiempos del ciclo (8 / 16 / 32) desde las 12 en punto (-pi/2)
    const int numTicks = juce::jmax(8, activePhraseLength);
    const float tickInnerR = rInner - strokeW * 0.5f - 1.0f;
    const float tickOuterR = rOuter + strokeW * 0.5f + 1.0f;
    for (int i = 0; i < numTicks; ++i)
    {
        const bool isStart = (i == 0);
        const bool isBar = (i % 4) == 0;
        const float angle = -juce::MathConstants<float>::halfPi
            + static_cast<float>(i) * (juce::MathConstants<float>::twoPi / static_cast<float>(numTicks));
        const float cosA = std::cos(angle);
        const float sinA = std::sin(angle);

        const float r0 = isStart ? (tickInnerR - 1.0f) : (isBar ? tickInnerR : (rInner + rOuter) * 0.5f - 1.2f);
        const float r1 = isStart ? (tickOuterR + 1.0f) : (isBar ? tickOuterR : (rInner + rOuter) * 0.5f + 1.2f);

        const float alpha = isStart ? 0.50f : (isBar ? 0.22f : (numTicks >= 32 ? 0.08f : 0.12f));
        g.setColour(juce::Colours::white.withAlpha(alpha));
        g.drawLine(center.x + cosA * r0, center.y + sinA * r0,
                   center.x + cosA * r1, center.y + sinA * r1,
                   isStart ? 1.1f : 0.8f);
    }

    // 4. Arcos de fase: addCentredArc empieza a las 12 en punto en 0.0f y avanza en sentido horario
    constexpr float kTwoPi = juce::MathConstants<float>::twoPi;
    const juce::PathStrokeType arcStroke(strokeW, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);

    // Anillo exterior: Deck 2 (terracota)
    if (deckReady[1] && deckPhase[1] >= 0.0)
    {
        const float sweep = juce::jmax(0.05f, static_cast<float>(deckPhase[1]) * kTwoPi);
        juce::Path outerArc;
        outerArc.addCentredArc(center.x, center.y, rOuter, rOuter, 0.0f, 0.0f, sweep, true);
        g.setColour(UiPalette::waveHighDeckTwo);
        g.strokePath(outerArc, arcStroke);
    }

    // Anillo interior: Deck 1 (azul acero)
    if (deckReady[0] && deckPhase[0] >= 0.0)
    {
        const float sweep = juce::jmax(0.05f, static_cast<float>(deckPhase[0]) * kTwoPi);
        juce::Path innerArc;
        innerArc.addCentredArc(center.x, center.y, rInner, rInner, 0.0f, 0.0f, sweep, true);
        g.setColour(UiPalette::accentBright);
        g.strokePath(innerArc, arcStroke);
    }

    // 5. Etiqueta central en JetBrains Mono: 8 / 16 / 32 (+ micro-punto en AUTO)
    const bool anyReady = deckReady[0] || deckReady[1];
    const float fontPx = juce::jlimit(10.5f, 13.5f, dia * 0.27f);
    juce::Font labelFont(juce::FontOptions(AppFonts::monoBold()).withHeight(fontPx));
    g.setFont(labelFont);
    g.setColour(anyReady ? juce::Colour::fromRGB(232, 237, 245) : juce::Colour::fromRGB(130, 138, 154));

    const float textOffsetY = (currentMode == Mode::Auto) ? -1.5f : 0.0f;
    g.drawText(juce::String(activePhraseLength),
               juce::Rectangle<float>(center.x - rInner, center.y - fontPx * 0.65f + textOffsetY,
                                      rInner * 2.0f, fontPx * 1.25f),
               juce::Justification::centred, false);

    if (currentMode == Mode::Auto)
    {
        constexpr float dotDia = 2.6f;
        const float dotY = center.y + fontPx * 0.45f;
        g.setColour(UiPalette::accentBright.withAlpha(anyReady ? 0.90f : 0.50f));
        g.fillEllipse(center.x - dotDia * 0.5f, dotY - dotDia * 0.5f, dotDia, dotDia);
    }
}
