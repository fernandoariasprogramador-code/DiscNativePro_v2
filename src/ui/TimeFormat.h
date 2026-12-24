#pragma once

#include <juce_core/juce_core.h>
#include <algorithm>
#include <cmath>

namespace TimeFormat
{
    inline int totalWholeSeconds(double seconds) noexcept
    {
        if (!std::isfinite(seconds) || seconds <= 0.0)
            return 0;
        return static_cast<int>(std::round(seconds));
    }

    inline int elapsedWholeSeconds(double positionSec, double durationSec) noexcept
    {
        if (!std::isfinite(positionSec) || positionSec <= 0.0)
            return 0;
        const int tot = totalWholeSeconds(durationSec);
        const int el = static_cast<int>(std::floor(positionSec + 0.05));
        return (tot > 0) ? juce::jlimit(0, tot, el) : std::max(0, el);
    }

    inline int remainingWholeSeconds(double positionSec, double durationSec) noexcept
    {
        const int tot = totalWholeSeconds(durationSec);
        const int el = elapsedWholeSeconds(positionSec, durationSec);
        return std::max(0, tot - el);
    }

    inline juce::String formatWholeSecondsMmSs(int wholeSeconds)
    {
        const int clamped = std::max(0, wholeSeconds);
        const int hours = clamped / 3600;
        const int mins = (clamped % 3600) / 60;
        const int secs = clamped % 60;
        if (hours > 0)
            return juce::String::formatted("%d:%02d:%02d", hours, mins, secs);
        return juce::String::formatted("%02d:%02d", mins, secs);
    }

    inline juce::String formatMmSs(double seconds)
    {
        if (!std::isfinite(seconds) || seconds <= 0.0)
            return "00:00";
        return formatWholeSecondsMmSs(totalWholeSeconds(seconds));
    }

    inline juce::String formatLibraryDuration(double seconds)
    {
        if (!std::isfinite(seconds) || seconds <= 0.0)
            return "--:--";
        return formatWholeSecondsMmSs(totalWholeSeconds(seconds));
    }

    inline juce::String formatElapsedMmSs(double positionSec, double durationSec)
    {
        return formatWholeSecondsMmSs(elapsedWholeSeconds(positionSec, durationSec));
    }

    inline juce::String formatRemainingMmSs(double positionSec, double durationSec)
    {
        return "-" + formatWholeSecondsMmSs(remainingWholeSeconds(positionSec, durationSec));
    }

    inline juce::String formatRemainingMmSsTenths(double positionSec, double durationSec)
    {
        const double rem = std::max(0.0, (std::isfinite(durationSec) ? durationSec : 0.0)
                                       - (std::isfinite(positionSec) ? positionSec : 0.0));
        const int totalTenths = static_cast<int>(std::floor(rem * 10.0 + 0.05));
        const int tenths = totalTenths % 10;
        const int totalSecs = totalTenths / 10;
        const int mins = totalSecs / 60;
        const int secs = totalSecs % 60;
        return "-" + juce::String::formatted("%02d:%02d.%1d", mins, secs, tenths);
    }

    inline bool isPlaceholderArtist(const juce::String& artist)
    {
        const auto trimmed = artist.trim();
        return trimmed.isEmpty()
            || trimmed.equalsIgnoreCase("Artista Local")
            || trimmed.equalsIgnoreCase("Local Artist");
    }

    inline juce::String sanitizeDisplayArtist(const juce::String& artist, const juce::String& title = {})
    {
        if (isPlaceholderArtist(artist))
            return {};
        const auto trimmedArtist = artist.trim();
        if (title.isNotEmpty() && title.containsIgnoreCase(trimmedArtist))
            return {};
        return trimmedArtist;
    }
}
