#pragma once

// Design System tokens for DiscNativePro.
// Semantic color discipline:
//   - Deck 1 identity: Cyan
//   - Deck 2 identity: Coral / Orange-Red
//   - Live transport / ON AIR: Emerald Green
//   - AutoMix / AI ecosystem: Soft Violet / Indigo (#8B5CF6)
//   - Stems technical badge (4S): Neutral Slate Gray
//   - WCAG AA text on dark surfaces (#0B0D12 / #101115): >= 4.5:1

#include <juce_gui_basics/juce_gui_basics.h>

namespace UiPalette
{
    // Base neutral surfaces (night booth dark)
    inline const juce::Colour bgBase       { juce::Colour::fromRGB(11, 13, 18) };   // #0B0D12
    inline const juce::Colour bgPanel      { juce::Colour::fromRGB(16, 17, 21) };   // #101115
    inline const juce::Colour bgCard       { juce::Colour::fromRGB(21, 24, 33) };   // #151821
    inline const juce::Colour bgElevated   { juce::Colour::fromRGB(28, 32, 43) };   // #1C202B
    inline const juce::Colour borderSubtle { juce::Colour::fromRGB(38, 43, 56) };   // #262B38
    inline const juce::Colour borderStrong { juce::Colour::fromRGB(59, 66, 84) };   // #3B4254

    // WCAG AA text hierarchy (>= 4.5:1 against #0B0D12 / #101115)
    inline const juce::Colour textPrimary   { juce::Colour::fromRGB(244, 246, 250) }; // #F4F6FA
    inline const juce::Colour textSecondary { juce::Colour::fromRGB(184, 192, 208) }; // #B8C0D0
    inline const juce::Colour textMuted     { juce::Colour::fromRGB(154, 163, 181) }; // #9AA3B5

    // Deck identities
    inline const juce::Colour deck1       { juce::Colour::fromRGB(0, 212, 255) };   // #00D4FF Cyan
    inline const juce::Colour deck1Bright { juce::Colour::fromRGB(103, 232, 249) }; // #67E8F9
    inline const juce::Colour deck1Dim    { juce::Colour::fromRGB(14, 116, 144) };  // #0E7490

    inline const juce::Colour deck2       { juce::Colour::fromRGB(255, 107, 74) };  // #FF6B4A Coral
    inline const juce::Colour deck2Bright { juce::Colour::fromRGB(255, 160, 136) }; // #FFA088
    inline const juce::Colour deck2Dim    { juce::Colour::fromRGB(154, 52, 18) };   // #9A3412

    // Live transport & ON AIR (exclusive Emerald Green)
    inline const juce::Colour liveGreen       { juce::Colour::fromRGB(16, 185, 129) };  // #10B981
    inline const juce::Colour liveGreenBright { juce::Colour::fromRGB(52, 211, 153) };  // #34D399
    inline const juce::Colour liveGreenBg     { juce::Colour::fromRGB(14, 42, 34) };    // #0E2A22

    // Hardware deck / control panel neutral key family (matches SHIFT / KEY / COLUMNAS)
    inline const juce::Colour hwCardBg       { juce::Colour::fromRGB(16, 18, 24) };   // #101218
    inline const juce::Colour hwCardBorder   { juce::Colour::fromRGB(35, 40, 51) };   // #232833
    inline const juce::Colour hwKeyBg        { juce::Colour::fromRGB(21, 24, 32) };   // #151820
    inline const juce::Colour hwKeyBorder    { juce::Colour::fromRGB(42, 48, 60) };   // #2A303C
    inline const juce::Colour hwKeyText      { juce::Colour::fromRGB(229, 233, 240) }; // #E5E9F0
    inline const juce::Colour hwActiveBg     { juce::Colour::fromRGB(26, 31, 42) };   // #1A1F2A
    inline const juce::Colour hwActiveBorder { juce::Colour::fromRGB(118, 138, 168) }; // #768AA8 muted slate-indigo
    inline const juce::Colour hwActiveLed    { juce::Colour::fromRGB(168, 190, 222) }; // #A8BEDE sober LED dot

    // AutoMix / AI accents (aligned with sober hardware slate-indigo, zero heavy violet fills)
    inline const juce::Colour aiViolet       { juce::Colour::fromRGB(118, 138, 168) };
    inline const juce::Colour aiVioletBright { juce::Colour::fromRGB(184, 200, 224) };
    inline const juce::Colour aiVioletDim    { juce::Colour::fromRGB(68, 82, 108) };
    inline const juce::Colour aiVioletBg     { juce::Colour::fromRGB(26, 31, 42) };

    // Stems technical badge (4S): neutral slate gray
    inline const juce::Colour stemSlate       { juce::Colour::fromRGB(100, 116, 139) }; // #64748B
    inline const juce::Colour stemSlateText   { juce::Colour::fromRGB(203, 213, 225) }; // #CBD5E1
    inline const juce::Colour stemSlateBg     { juce::Colour::fromRGB(30, 36, 48) };    // #1E2430
    inline const juce::Colour stemSlateBorder { juce::Colour::fromRGB(71, 85, 105) };   // #475569

    // Global subtle dark-gray scrollbars (never bright cyan)
    inline const juce::Colour scrollbarTrack      { juce::Colour::fromRGB(16, 18, 24) };
    inline const juce::Colour scrollbarThumb      { juce::Colour::fromRGB(58, 64, 78) };
    inline const juce::Colour scrollbarThumbHover { juce::Colour::fromRGB(82, 90, 108) };

    // Legacy / shared UI steel-blue accents
    inline const juce::Colour accent       { juce::Colour::fromRGB(91, 141, 184) };  // #5B8DB8
    inline const juce::Colour accentBright { juce::Colour::fromRGB(143, 179, 217) }; // #8FB3D9
    inline const juce::Colour accentDim    { juce::Colour::fromRGB(51, 80, 107) };   // #33506B

    // Waveform band defaults (harmonized smooth 3-layer palettes for Deck 1 Cyan / Deck 2 Coral)
    inline const juce::Colour waveLowDeckOne  { juce::Colour::fromRGB(12, 74, 94) };    // #0C4A5E
    inline const juce::Colour waveMidDeckOne  { juce::Colour::fromRGB(0, 168, 204) };   // #00A8CC
    inline const juce::Colour waveHighDeckOne { juce::Colour::fromRGB(126, 232, 250) }; // #7EE8FA

    inline const juce::Colour waveLowDeckTwo  { juce::Colour::fromRGB(110, 39, 30) };   // #6E271E
    inline const juce::Colour waveMidDeckTwo  { juce::Colour::fromRGB(224, 86, 59) };   // #E0563B
    inline const juce::Colour waveHighDeckTwo { juce::Colour::fromRGB(255, 168, 148) }; // #FFA894

    // Deck 2 load accent
    inline const juce::Colour deckTwoLoadFill   { juce::Colour::fromRGB(255, 107, 74).withAlpha(0.18f) };
    inline const juce::Colour deckTwoLoadText   { juce::Colour::fromRGB(255, 160, 136) };
    inline const juce::Colour deckTwoLoadBorder { juce::Colour::fromRGB(255, 107, 74).withAlpha(0.45f) };
}
