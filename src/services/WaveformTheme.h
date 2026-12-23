#pragma once

// Temas de color de waveform (Graves/Medios/Agudos) independientes por
// bandeja (Deck 1 / Deck 2). Caché en memoria + persistencia en
// settings.json. Los painters repintan a 30/60 Hz: cambios en vivo, cero I/O.
//
// Convención de índice de bandeja: 0 = Deck 1, 1 = Deck 2
// (misma convención que src/midi/MidiMapping.h).

#include <juce_graphics/juce_graphics.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

class WaveformTheme
{
public:
    enum Preset { RgbMulticolor = 0, BlueSteel = 1, SilverMono = 2, VirtualDjRgb = 3 };

    static constexpr int numDecks = 2;

    // Lectura del color de una banda o modo RGB mezclado para la bandeja indicada.
    static juce::Colour low(int deck)  { return cached(deck).low; }
    static juce::Colour mid(int deck)  { return cached(deck).mid; }
    static juce::Colour high(int deck) { return cached(deck).high; }
    static bool isRgbBlended(int deck) { return cached(deck).rgbBlended; }
    static juce::uint64 getRevision() noexcept { return revisionCounter().load(std::memory_order_relaxed); }

    // Escritura del color de una banda para la bandeja indicada (persiste).
    static void setLow(int deck, juce::Colour c)  { auto& t = cached(deck); t.low = c; t.rgbBlended = false; bumpRevision(); saveToDisk(); }
    static void setMid(int deck, juce::Colour c)  { auto& t = cached(deck); t.mid = c; t.rgbBlended = false; bumpRevision(); saveToDisk(); }
    static void setHigh(int deck, juce::Colour c) { auto& t = cached(deck); t.high = c; t.rgbBlended = false; bumpRevision(); saveToDisk(); }
    static void setRgbBlended(int deck, bool enabled) { auto& t = cached(deck); t.rgbBlended = enabled; bumpRevision(); saveToDisk(); }
    static void setRuntimePreviewRgbBlended(int deck, bool enabled) { cached(deck).rgbBlended = enabled; bumpRevision(); }

    // Preset aplicado únicamente sobre la bandeja indicada.
    static void applyPreset(int deck, int preset);

    // Mezcla aditiva RGB por columna estilo VirtualDJ:
    // - Graves (low)  -> Rojo/Rosa
    // - Medios (mid)  -> Verde/Amarillo
    // - Agudos (high) -> Azul/Cian
    // - Tres bandas fuertes simultáneas -> Blanco brillante
    static juce::Colour computeBlendedRgbColour(float low, float mid, float high) noexcept
    {
        const float l = juce::jlimit(0.0f, 1.0f, low);
        const float m = juce::jlimit(0.0f, 1.0f, mid);
        const float h = juce::jlimit(0.0f, 1.0f, high);

        const float gl = std::pow(l, 0.75f);
        const float gm = std::pow(m, 0.75f);
        const float gh = std::pow(h, 0.75f);

        const float maxBand = std::max({ gl, gm, gh, 1e-6f });

        float r = (gl + 0.28f * gm) / maxBand;
        float g = (0.92f * gm + 0.22f * gh + 0.08f * gl) / maxBand;
        float b = (gh + 0.20f * gl) / maxBand;

        const float minBand = std::min({ gl, gm, gh });
        const float whiteMix = juce::jlimit(0.0f, 1.0f, minBand * 1.15f);
        r = r + (1.0f - r) * whiteMix;
        g = g + (1.0f - g) * whiteMix;
        b = b + (1.0f - b) * whiteMix;

        const float energy = juce::jlimit(0.0f, 1.0f, maxBand);
        const float brightness = 0.36f + 0.64f * energy;

        const auto toByte = [brightness](float v) noexcept -> juce::uint8 {
            const float scaled = juce::jlimit(0.0f, 1.0f, v) * brightness * 255.0f;
            return static_cast<juce::uint8>(juce::jlimit(0, 255, static_cast<int>(std::lround(scaled))));
        };

        return juce::Colour::fromRGB(toByte(r), toByte(g), toByte(b));
    }

    // Variante espectral para OverviewWaveform (donde 1 px promedia decenas de picos):
    // evita que pistas comprimidas con graves/medios/agudos altos simultáneos
    // saturen a blanco sólido RGB(245,245,245).
    static juce::Colour computeOverviewBlendedRgbColour(float avgLow,
                                                        float avgMid,
                                                        float avgHigh,
                                                        float envelopeTotal) noexcept
    {
        const float l = juce::jlimit(0.0f, 1.0f, avgLow);
        const float m = juce::jlimit(0.0f, 1.0f, avgMid);
        const float h = juce::jlimit(0.0f, 1.0f, avgHigh);
        const float env = juce::jlimit(0.0f, 1.0f, envelopeTotal);

        const float floorE = 0.82f * std::min({ l, m, h });
        const float dl = std::pow(juce::jmax(0.0f, l - floorE), 1.45f);
        const float dm = std::pow(juce::jmax(0.0f, m - floorE), 1.45f);
        const float dh = std::pow(juce::jmax(0.0f, h - floorE), 1.45f);
        const float wSum = dl + dm + dh;

        float r = 0.28f, g = 0.58f, b = 0.85f;
        if (wSum > 1e-5f)
        {
            const float wl = dl / wSum;
            const float wm = dm / wSum;
            const float wh = dh / wSum;
            r = wl * 1.00f + wm * 0.42f + wh * 0.12f;
            g = wl * 0.14f + wm * 0.96f + wh * 0.64f;
            b = wl * 0.32f + wm * 0.16f + wh * 1.00f;
            const float maxRgb = std::max({ r, g, b, 1e-5f });
            r /= maxRgb;
            g /= maxRgb;
            b /= maxRgb;
        }

        const float brightness = 0.44f + 0.54f * std::pow(env, 0.75f);
        const auto toByte = [brightness](float v) noexcept -> juce::uint8 {
            const float scaled = juce::jlimit(0.0f, 1.0f, v) * brightness * 255.0f;
            return static_cast<juce::uint8>(juce::jlimit(0, 255, static_cast<int>(std::lround(scaled))));
        };
        return juce::Colour::fromRGB(toByte(r), toByte(g), toByte(b));
    }

private:
    struct Theme
    {
        juce::Colour low;
        juce::Colour mid;
        juce::Colour high;
        bool rgbBlended { false };
    };

    using ThemeArray = std::array<Theme, numDecks>;

    static Theme& cached(int deck);
    static std::atomic<juce::uint64>& revisionCounter() noexcept
    {
        static std::atomic<juce::uint64> rev { 1 };
        return rev;
    }
    static void bumpRevision() noexcept
    {
        revisionCounter().fetch_add(1, std::memory_order_relaxed);
    }
    static ThemeArray loadFromDisk();
    static void saveToDisk();
    static Theme defaultsForDeck(int deck);
    static juce::File getSettingsFile();
};
