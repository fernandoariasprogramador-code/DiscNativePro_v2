#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <algorithm>
#include <cmath>

// Escala tipográfica base (en píxeles) para Ajustes y diálogos.
namespace UiType
{
    inline constexpr float micro   = 10.5f; // texto terciario: badges, estados
    inline constexpr float caption = 11.5f; // botones secundarios, descripciones
    inline constexpr float body    = 12.5f; // etiquetas de opciones y valores
    inline constexpr float section = 13.5f; // títulos de sección
    inline constexpr float heading = 14.5f; // títulos de bloque / tarjeta
    inline constexpr float title   = 19.0f; // título de la app
}

enum class ResponsiveProfile : int
{
    Auto     = 0,
    Compact  = 1, // Netbook 1024x600 - 1280x720
    Standard = 2, // Notebook 1366x768 - 1536x864
    Expanded = 3  // PC 1920x1080+
};

class UiScale
{
public:
    static juce::File settingsFile()
    {
#if defined(DISCNATIVEPRO_HEADLESS_TEST)
        auto appData = juce::File::getSpecialLocation(juce::File::tempDirectory)
                           .getChildFile("DiscNativePro_HeadlessTest");
#else
        auto appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                           .getChildFile("DiscNativePro");
#endif
        if (!appData.exists())
            appData.createDirectory();
        return appData.getChildFile("settings.json");
    }

    static int getPercent() noexcept
    {
        return state().percent;
    }

    static float scale() noexcept
    {
        return static_cast<float>(getPercent()) / 100.0f;
    }

    static float px(float basePx) noexcept
    {
        return basePx * scale();
    }

    static int ipx(int basePx) noexcept
    {
        return juce::roundToInt(static_cast<float>(basePx) * scale());
    }

    static int sanitizePercent(int pct) noexcept
    {
        if (pct >= 123) return 130;
        if (pct >= 108) return 115;
        return 100;
    }

    static void setPercent(int pct, bool persist = true)
    {
        const int clean = sanitizePercent(pct);
        state().percent = clean;
        if (persist)
            saveSettings();
    }

    static void setRuntimePreviewPercent(int pct) noexcept
    {
        state().percent = sanitizePercent(pct);
    }

    static ResponsiveProfile getProfileOverride() noexcept
    {
        return state().profileOverride;
    }

    static void setProfileOverride(ResponsiveProfile profile, bool persist = true)
    {
        state().profileOverride = profile;
        if (persist)
            saveSettings();
    }

    static ResponsiveProfile resolveProfile(int windowWidth, int windowHeight) noexcept
    {
        const auto ov = getProfileOverride();
        if (ov != ResponsiveProfile::Auto)
            return ov;
        if (windowWidth <= 1280 || windowHeight <= 680)
            return ResponsiveProfile::Compact;
        if (windowWidth <= 1600 || windowHeight <= 900)
            return ResponsiveProfile::Standard;
        return ResponsiveProfile::Expanded;
    }

private:
    struct State
    {
        int percent { 100 };
        ResponsiveProfile profileOverride { ResponsiveProfile::Auto };
    };

    static State& state()
    {
        static State s = loadSettings();
        return s;
    }

    static State loadSettings()
    {
        State s;
        const auto f = settingsFile();
        if (!f.existsAsFile())
            return s;
        const auto json = juce::JSON::parse(f);
        if (!json.isObject())
            return s;
        if (json.hasProperty("ui.scalePercent"))
            s.percent = sanitizePercent(static_cast<int>(static_cast<double>(json["ui.scalePercent"])));
        if (json.hasProperty("ui.responsiveProfile"))
        {
            const int raw = static_cast<int>(static_cast<double>(json["ui.responsiveProfile"]));
            if (raw >= 0 && raw <= 3)
                s.profileOverride = static_cast<ResponsiveProfile>(raw);
        }
        return s;
    }

    static void saveSettings()
    {
        const auto f = settingsFile();
        juce::var json;
        if (f.existsAsFile())
            json = juce::JSON::parse(f);
        if (!json.isObject())
            json = juce::var(new juce::DynamicObject());
        if (auto* obj = json.getDynamicObject())
        {
            obj->setProperty("ui.scalePercent", static_cast<double>(state().percent));
            obj->setProperty("ui.responsiveProfile", static_cast<double>(static_cast<int>(state().profileOverride)));
        }
        f.replaceWithText(juce::JSON::toString(json));
    }
};

// Lightweight ease-out scalar animator (150-180 ms) with zero heap allocations.
struct EaseOutFloat
{
    float value { 1.0f };
    float startValue { 1.0f };
    float targetValue { 1.0f };
    juce::uint32 startMs { 0 };
    int durationMs { 165 };
    bool animating { false };

    void snap(float v) noexcept
    {
        value = startValue = targetValue = v;
        animating = false;
    }

    void animateTo(float target, int durMs = 165) noexcept
    {
        if (std::abs(target - targetValue) < 1e-4f && animating)
            return;
        if (std::abs(target - value) < 1e-4f)
        {
            snap(target);
            return;
        }
        startValue = value;
        targetValue = target;
        startMs = juce::Time::getMillisecondCounter();
        durationMs = juce::jlimit(120, 220, durMs);
        animating = true;
    }

    bool step() noexcept
    {
        if (!animating)
            return false;
        const juce::uint32 elapsed = juce::Time::getMillisecondCounter() - startMs;
        if (elapsed >= static_cast<juce::uint32>(durationMs))
        {
            value = targetValue;
            animating = false;
            return true;
        }
        const float t = static_cast<float>(elapsed) / static_cast<float>(durationMs);
        const float inv = 1.0f - t;
        const float ease = 1.0f - (inv * inv * inv);
        value = startValue + (targetValue - startValue) * ease;
        return true;
    }
};
