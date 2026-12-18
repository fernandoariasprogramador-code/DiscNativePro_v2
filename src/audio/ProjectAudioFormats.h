#pragma once

#include <juce_audio_formats/juce_audio_formats.h>

#if JUCE_WINDOWS
#include "MediaFoundationAudioFormat_win.h"
#endif

namespace ProjectAudioFormats
{
inline void registerAll(juce::AudioFormatManager& manager)
{
    if (manager.getNumKnownFormats() == 0)
        manager.registerBasicFormats();

#if JUCE_WINDOWS
    bool hasMediaFoundation = false;
    for (int i = 0; i < manager.getNumKnownFormats(); ++i)
    {
        if (const auto* fmt = manager.getKnownFormat(i))
        {
            if (fmt->getFormatName() == "Media Foundation Audio")
            {
                hasMediaFoundation = true;
                break;
            }
        }
    }
    if (!hasMediaFoundation)
        manager.registerFormat(new MediaFoundationAudioFormat(), false);
#endif
}
} // namespace ProjectAudioFormats
