#include "ChannelStripComponent.h"
#include "../audio/AudioEngine.h"
#include "../audio/StemDspMath.h"
#include "../services/StemSeparationService.h"
#include "../services/LanguageManager.h"

namespace
{
inline float stemEqGainToKnob(float gain) noexcept
{
    const float g = juce::jlimit(0.0f, 1.5f, gain);
    return (g <= 1.0f) ? (g * 0.5f) : (0.5f + (g - 1.0f));
}
}

ChannelStripComponent::ChannelStripComponent(int channelIdx, ChannelStrip& chStrip, DeckPlayer& deckPlayer, juce::Colour accent)
    : index(channelIdx), strip(chStrip), deck(deckPlayer), deckColor(accent)
{
    // 1. Header Badge: "CH 1" or "CH 2"
    headerBadge.setText(index == 0 ? "CH 1" : "CH 2", juce::dontSendNotification);
    headerBadge.setFont(juce::FontOptions(10.5f, juce::Font::bold));
    headerBadge.setColour(juce::Label::textColourId, deckColor);
    headerBadge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(24, 27, 35));
    headerBadge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(38, 43, 56));
    headerBadge.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(headerBadge);

    // 2. EQ Knobs & Filter (modos intercambiables EQ Clásico <-> Stems y FILTER <-> VOCALS)
    highKnob.setRange(0.0, 1.0, 0.01);
    highKnob.setDoubleClickReturnValue(true, 0.5);
    highKnob.setValue(0.5);
    highKnob.onValueChange = [this]() {
        const float val = (float)highKnob.getValue();
        if (eqStemMode)
        {
            strip.eqHigh.store(0.5f);
            deck.setStemEqGain(0, disc::stems::stemEqKnobToGain(val));
            if (std::abs(val - 0.5f) > 0.02f)
                deck.ensureStemEqControlActive("stem_eq_knob");
        }
        else
        {
            strip.eqHigh.store(val);
        }
    };
    addAndMakeVisible(highKnob);

    midKnob.setRange(0.0, 1.0, 0.01);
    midKnob.setDoubleClickReturnValue(true, 0.5);
    midKnob.setValue(0.5);
    midKnob.onValueChange = [this]() {
        const float val = (float)midKnob.getValue();
        if (eqStemMode)
        {
            strip.eqMid.store(0.5f);
            deck.setStemEqGain(1, disc::stems::stemEqKnobToGain(val));
            if (std::abs(val - 0.5f) > 0.02f)
                deck.ensureStemEqControlActive("stem_eq_knob");
        }
        else
        {
            strip.eqMid.store(val);
        }
    };
    addAndMakeVisible(midKnob);

    lowKnob.setRange(0.0, 1.0, 0.01);
    lowKnob.setDoubleClickReturnValue(true, 0.5);
    lowKnob.setValue(0.5);
    lowKnob.onValueChange = [this]() {
        const float val = (float)lowKnob.getValue();
        if (eqStemMode)
        {
            strip.eqLow.store(0.5f);
            deck.setStemEqGain(2, disc::stems::stemEqKnobToGain(val));
            if (std::abs(val - 0.5f) > 0.02f)
                deck.ensureStemEqControlActive("stem_eq_knob");
        }
        else
        {
            strip.eqLow.store(val);
        }
    };
    addAndMakeVisible(lowKnob);

    filterKnob.setRange(-1.0, 1.0, 0.01);
    filterKnob.setDoubleClickReturnValue(true, 0.0);
    filterKnob.setValue(0.0);
    filterKnob.onValueChange = [this]() {
        const float val = (float)filterKnob.getValue();
        if (filterVocalMode)
        {
            strip.filterKnob.store(0.0f);
            deck.applyVocalKnobControl(val);
        }
        else
        {
            strip.filterKnob.store(val);
        }
    };
    addAndMakeVisible(filterKnob);

    eqModeBtn.setIcon(LucideIcons::IconType::ChevronDown, 10.0f);
    eqModeBtn.setCornerRadius(3.0f);
    eqModeBtn.setTooltip(LanguageManager::trUtf8(
        "Cambiar bloque EQ entre Clásico (HIGH/MID/LOW) y Stems (HIHAT/MELO/KICK)",
        "Switch EQ block between Classic (HIGH/MID/LOW) and Stems (HIHAT/MELO/KICK)"));
    eqModeBtn.onClick = [this]() { showEqModeMenu(); };
    addAndMakeVisible(eqModeBtn);

    filterModeBtn.setIcon(LucideIcons::IconType::ChevronDown, 10.0f);
    filterModeBtn.setCornerRadius(3.0f);
    filterModeBtn.setTooltip(LanguageManager::trUtf8(
        "Cambiar perilla entre FILTER (LPF/HPF) y VOCALS (Instrumental ↔ A capella)",
        "Switch knob between FILTER (LPF/HPF) and VOCALS (Instrumental ↔ Acapella)"));
    filterModeBtn.onClick = [this]() { showFilterModeMenu(); };
    addAndMakeVisible(filterModeBtn);

    stemStatusBadge.setText("4S", juce::dontSendNotification);
    stemStatusBadge.setFont(juce::FontOptions(8.0f, juce::Font::bold));
    stemStatusBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(251, 191, 36));
    stemStatusBadge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(40, 28, 12));
    stemStatusBadge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(180, 110, 18));
    stemStatusBadge.setJustificationType(juce::Justification::centred);
    stemStatusBadge.setTooltip(LanguageManager::trUtf8(
        "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
        "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
    addChildComponent(stemStatusBadge);

    applyEqStemMode(AudioEngine::getMixerEqStemModeSetting(index), false);
    applyFilterVocalMode(AudioEngine::getMixerFilterVocalModeSetting(index), false);

    // 3. Channel Fader & Meter
    volumeFader.setLookAndFeel(&djLookAndFeel);
    volumeFader.setSliderStyle(juce::Slider::LinearVertical);
    volumeFader.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    volumeFader.setRange(0.0, 1.0, 0.01);
    volumeFader.setValue(0.85);
    volumeFader.onValueChange = [this]() { strip.volumeFader.store((float)volumeFader.getValue()); };
    addAndMakeVisible(volumeFader);

    addAndMakeVisible(vuMeter);

    // 4. CUE Button
    cueButton.setIcon(LucideIcons::IconType::Headphones, 12.0f);
    cueButton.setText("CUE");
    cueButton.setFontSize(10.5f);
    cueButton.setCornerRadius(4.0f);
    cueButton.setCustomColours(juce::Colour::fromRGB(24, 26, 34),
                               juce::Colour::fromRGB(113, 118, 132),
                               juce::Colour::fromRGB(113, 118, 132),
                               juce::Colour::fromRGB(38, 43, 56));
    cueButton.setClickingTogglesState(true);
    cueButton.onClick = [this]() {
        bool on = cueButton.getToggleState();
        strip.setCue(on);
        cueButton.setCustomColours(on ? juce::Colour::fromRGB(245, 158, 11) : juce::Colour::fromRGB(24, 26, 34),
                                   on ? juce::Colours::black : juce::Colour::fromRGB(113, 118, 132),
                                   on ? juce::Colours::black : juce::Colour::fromRGB(113, 118, 132),
                                   on ? juce::Colour::fromRGB(251, 191, 36) : juce::Colour::fromRGB(38, 43, 56));
    };
    addAndMakeVisible(cueButton);

    startTimerHz(30);
}

ChannelStripComponent::~ChannelStripComponent()
{
    stopTimer();
    volumeFader.setLookAndFeel(nullptr);
}

void ChannelStripComponent::setOndaMode(bool active)
{
    ondaMode = active;
    // P54: el vumetro se va con su fader al centro en modo ONDA.
    volumeFader.setVisible(!active);
    vuMeter.setVisible(!active);
    resized();
}

void ChannelStripComponent::setAiMixMode(bool active)
{
    aiMixMode = active;
    const bool showEq = !active;
    highKnob.setVisible(showEq);
    midKnob.setVisible(showEq);
    lowKnob.setVisible(showEq);
    filterKnob.setVisible(showEq);
    eqModeBtn.setVisible(showEq);
    filterModeBtn.setVisible(showEq);
    if (!showEq)
        stemStatusBadge.setVisible(false);
    resized();
}

void ChannelStripComponent::applyEqStemMode(bool stemMode, bool userAction)
{
    eqStemMode = stemMode;
    const juce::Colour neutralKnob(156, 163, 175);
    const juce::Colour stemCol = UiPalette::accentBright;

    if (stemMode)
    {
        highKnob.setLabelText("HIHAT");
        midKnob.setLabelText("MELO");
        lowKnob.setLabelText("KICK");
        highKnob.setAccentColour(stemCol);
        midKnob.setAccentColour(stemCol);
        lowKnob.setAccentColour(stemCol);
        eqModeBtn.setCustomColours(juce::Colour::fromRGB(22, 34, 52),
                                   stemCol,
                                   stemCol,
                                   stemCol.withAlpha(0.75f));
        strip.eqHigh.store(0.5f);
        strip.eqMid.store(0.5f);
        strip.eqLow.store(0.5f);
        if (userAction)
        {
            deck.resetStemEqControls();
            highKnob.setValue(0.5, juce::dontSendNotification);
            midKnob.setValue(0.5, juce::dontSendNotification);
            lowKnob.setValue(0.5, juce::dontSendNotification);
        }
        deck.setEqStemUiActive(true);
        if (userAction && deck.isLoaded())
            deck.requestStemsSeparation("eq_stem_menu", true);
    }
    else
    {
        highKnob.setLabelText("HIGH");
        midKnob.setLabelText("MID");
        lowKnob.setLabelText("LOW");
        highKnob.setAccentColour(neutralKnob);
        midKnob.setAccentColour(neutralKnob);
        lowKnob.setAccentColour(neutralKnob);
        eqModeBtn.setCustomColours(juce::Colour::fromRGB(28, 33, 45),
                                   juce::Colour::fromRGB(203, 213, 225),
                                   juce::Colour::fromRGB(203, 213, 225),
                                   juce::Colour::fromRGB(62, 72, 92));
        stemStatusBadge.setVisible(false);
        deck.setEqStemUiActive(false);
        if (userAction)
        {
            deck.resetStemEqControls();
            strip.eqHigh.store(0.5f);
            strip.eqMid.store(0.5f);
            strip.eqLow.store(0.5f);
            highKnob.setValue(0.5, juce::dontSendNotification);
            midKnob.setValue(0.5, juce::dontSendNotification);
            lowKnob.setValue(0.5, juce::dontSendNotification);
        }
    }
}

void ChannelStripComponent::applyFilterVocalMode(bool vocalMode, bool userAction)
{
    filterVocalMode = vocalMode;
    deck.setFilterVocalUiActive(vocalMode);
    const juce::Colour neutralKnob(156, 163, 175);
    const juce::Colour stemCol = UiPalette::accentBright;

    if (vocalMode)
    {
        filterKnob.setLabelText("VOCALS");
        filterKnob.setAccentColour(stemCol);
        filterModeBtn.setCustomColours(juce::Colour::fromRGB(22, 34, 52),
                                       stemCol,
                                       stemCol,
                                       stemCol.withAlpha(0.75f));
        strip.filterKnob.store(0.0f);
        if (userAction)
        {
            deck.setVocalStemBalance(0.0f);
            filterKnob.setValue(0.0, juce::dontSendNotification);
            if (deck.isLoaded())
                deck.requestStemsSeparation("vocal_menu", true);
        }
    }
    else
    {
        filterKnob.setLabelText("FILTER");
        filterKnob.setAccentColour(neutralKnob);
        filterModeBtn.setCustomColours(juce::Colour::fromRGB(28, 33, 45),
                                       juce::Colour::fromRGB(203, 213, 225),
                                       juce::Colour::fromRGB(203, 213, 225),
                                       juce::Colour::fromRGB(62, 72, 92));
        if (userAction)
        {
            deck.setVocalStemBalance(0.0f);
            strip.filterKnob.store(0.0f);
            filterKnob.setValue(0.0, juce::dontSendNotification);
        }
    }
}

void ChannelStripComponent::showEqModeMenu()
{
    juce::PopupMenu menu;
    menu.addItem(1, LanguageManager::trUtf8("EQ Clásico (HIGH / MID / LOW)", "Classic EQ (HIGH / MID / LOW)"),
                 true, !eqStemMode);
    menu.addItem(2, LanguageManager::trUtf8("Stems (HIHAT / MELO / KICK)", "Stems (HIHAT / MELO / KICK)"),
                 true, eqStemMode);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(eqModeBtn),
                       [safe = juce::Component::SafePointer<ChannelStripComponent>(this)](int res)
                       {
                           if (safe == nullptr || res == 0)
                               return;
                           const bool wantStem = (res == 2);
                           AudioEngine::setMixerEqStemModeSetting(safe->index, wantStem);
                           safe->applyEqStemMode(wantStem, true);
                       });
}

void ChannelStripComponent::showFilterModeMenu()
{
    juce::PopupMenu menu;
    menu.addItem(1, LanguageManager::trUtf8("FILTER (LPF / HPF)", "FILTER (LPF / HPF)"),
                 true, !filterVocalMode);
    menu.addItem(2, LanguageManager::trUtf8("VOCALS (Inst ↔ Acapella)", "VOCALS (Inst ↔ Acapella)"),
                 true, filterVocalMode);

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(filterModeBtn),
                       [safe = juce::Component::SafePointer<ChannelStripComponent>(this)](int res)
                       {
                           if (safe == nullptr || res == 0)
                               return;
                           const bool wantVocal = (res == 2);
                           AudioEngine::setMixerFilterVocalModeSetting(safe->index, wantVocal);
                           safe->applyFilterVocalMode(wantVocal, true);
                       });
}

void ChannelStripComponent::timerCallback()
{
    vuMeter.setLevels(strip.meterPeakLeft.load(), strip.meterPeakRight.load());

    // Sincronización de botón CUE (Preescucha) con MIDI / Software
    bool cueOn = strip.isCue();
    if (cueButton.getToggleState() != cueOn)
    {
        cueButton.setToggleState(cueOn, juce::dontSendNotification);
        cueButton.setCustomColours(cueOn ? juce::Colour::fromRGB(245, 158, 11) : juce::Colour::fromRGB(24, 26, 34),
                                   cueOn ? juce::Colours::black : juce::Colour::fromRGB(113, 118, 132),
                                   cueOn ? juce::Colours::black : juce::Colour::fromRGB(113, 118, 132),
                                   cueOn ? juce::Colour::fromRGB(251, 191, 36) : juce::Colour::fromRGB(38, 43, 56));
    }

    // Sincronización visual en tiempo real de faders y perillas (MIDI / Automix / Shortcuts)
    if (!volumeFader.isMouseButtonDown())
        volumeFader.setValue(strip.volumeFader.load(), juce::dontSendNotification);

    const bool persistedEq = AudioEngine::getMixerEqStemModeSetting(index);
    if (persistedEq != eqStemMode)
        applyEqStemMode(persistedEq, false);
    const bool persistedFilter = AudioEngine::getMixerFilterVocalModeSetting(index);
    if (persistedFilter != filterVocalMode)
        applyFilterVocalMode(persistedFilter, false);

    const auto curFile = deck.isLoaded() ? deck.getCurrentFile() : juce::File();
    if (curFile != lastTrackFile)
    {
        lastTrackFile = curFile;
        if (eqStemMode && deck.isLoaded())
        {
            const float h = (float) highKnob.getValue();
            const float m = (float) midKnob.getValue();
            const float l = (float) lowKnob.getValue();
            deck.setStemEqGain(0, disc::stems::stemEqKnobToGain(h));
            deck.setStemEqGain(1, disc::stems::stemEqKnobToGain(m));
            deck.setStemEqGain(2, disc::stems::stemEqKnobToGain(l));
            if (std::abs(h - 0.5f) > 0.02f || std::abs(m - 0.5f) > 0.02f || std::abs(l - 0.5f) > 0.02f)
                deck.ensureStemEqControlActive("stem_eq_track_load");
        }
        if (filterVocalMode && deck.isLoaded())
            deck.applyVocalKnobControl((float)filterKnob.getValue());
        if ((eqStemMode || filterVocalMode) && deck.isLoaded() && !deck.hasRequestedStems())
            deck.requestStemsSeparation("ui_track_load_stem_mode", true);
    }

    const auto stage = (!aiMixMode && (eqStemMode || filterVocalMode) && deck.isLoaded())
        ? deck.getActiveStemStage()
        : DeckPlayer::ActiveStemStage::Off;
    const bool showSepBadge = (stage != DeckPlayer::ActiveStemStage::Off);
    if (showSepBadge)
    {
        juce::String txt;
        if (stage == DeckPlayer::ActiveStemStage::Error)
        {
            txt = "ERR";
            stemStatusBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(248, 113, 113));
            stemStatusBadge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(46, 16, 20));
            stemStatusBadge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(220, 38, 38));
            const juce::String errTxt = deck.getStemErrorText();
            stemStatusBadge.setTooltip(LanguageManager::trUtf8("Error en Stems: ", "Stems Error: ")
                                       + (errTxt.isNotEmpty() ? errTxt : "Decode error"));
        }
        else if (stage == DeckPlayer::ActiveStemStage::Ready)
        {
            txt = "4S";
            stemStatusBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(74, 222, 128));
            stemStatusBadge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(14, 34, 24));
            stemStatusBadge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(34, 197, 94));
            stemStatusBadge.setTooltip(LanguageManager::trUtf8(
                "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
                "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
        }
        else
        {
            int done4 = 0, tot4 = 0;
            deck.getFourStemStreamProgress(done4, tot4);
            const int pct = (tot4 > 0) ? juce::jlimit(12, 99, (int)std::round(100.0 * done4 / tot4)) : 12;
            txt = juce::String(pct) + "%";
            stemStatusBadge.setColour(juce::Label::textColourId, juce::Colour::fromRGB(245, 158, 11));
            stemStatusBadge.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(36, 26, 12));
            stemStatusBadge.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(146, 64, 14));
            stemStatusBadge.setTooltip(LanguageManager::trUtf8(
                "Estado Stems Spleeter 4S en RAM: 12%..99% (separando), 4S (tema completo en RAM)",
                "Spleeter 4S RAM stems status: 12%..99% (separating), 4S (full track in RAM)"));
        }
        if (stemStatusBadge.getText() != txt)
            stemStatusBadge.setText(txt, juce::dontSendNotification);
    }
    if (stemStatusBadge.isVisible() != showSepBadge)
        stemStatusBadge.setVisible(showSepBadge);

    if (eqStemMode)
    {
        if (!highKnob.isMouseButtonDown())
            highKnob.setValue(stemEqGainToKnob(deck.getStemEqGain(0)), juce::dontSendNotification);
        if (!midKnob.isMouseButtonDown())
            midKnob.setValue(stemEqGainToKnob(deck.getStemEqGain(1)), juce::dontSendNotification);
        if (!lowKnob.isMouseButtonDown())
            lowKnob.setValue(stemEqGainToKnob(deck.getStemEqGain(2)), juce::dontSendNotification);
    }
    else
    {
        if (!highKnob.isMouseButtonDown())
            highKnob.setValue(strip.eqHigh.load(), juce::dontSendNotification);

        if (!midKnob.isMouseButtonDown())
            midKnob.setValue(strip.eqMid.load(), juce::dontSendNotification);

        if (!lowKnob.isMouseButtonDown())
            lowKnob.setValue(strip.eqLow.load(), juce::dontSendNotification);
    }

    if (!filterKnob.isMouseButtonDown())
        filterKnob.setValue(filterVocalMode ? deck.getVocalStemBalance() : strip.filterKnob.load(),
                            juce::dontSendNotification);
}

void ChannelStripComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    // Dark Channel Strip background #111318 with border #1e222d
    g.fillAll(juce::Colour::fromRGB(17, 19, 24));

    g.setColour(juce::Colour::fromRGB(30, 34, 45));
    g.drawVerticalLine(0, 0.0f, bounds.getHeight());
    g.drawVerticalLine(getWidth() - 1, 0.0f, bounds.getHeight());

    // Separator below header badge
    g.drawHorizontalLine(32, 4.0f, (float)getWidth() - 4.0f);

    // Separator between FILTER knob and Volume Fader (cleanly raised with ample fader headroom)
    if (volumeFader.isVisible() && faderSeparatorY > 0.0f)
    {
        g.setColour(juce::Colour::fromRGB(36, 42, 56));
        g.drawHorizontalLine((int)faderSeparatorY, 4.0f, (float)getWidth() - 4.0f);
    }
}

void ChannelStripComponent::resized()
{
    auto totalArea = getLocalBounds().reduced(4, 3);

    // 1. Header Badge (24px)
    headerBadge.setBounds(totalArea.removeFromTop(24).reduced(6, 2));
    totalArea.removeFromTop(8); // leaves gap at y = 32 for the top separator

    // 2. Bottom CUE button (24px)
    cueButton.setBounds(totalArea.removeFromBottom(24).reduced(4, 1));
    totalArea.removeFromBottom(8);

    // 3. EQ knobs: 4 filas iguales. En 2 decks el fader absorbe el faltante
    // (como antes); en ONDA fader y vumetro ya están en el centro, así que
    // toda la altura libre se reparte entre los knobs (P59).
    int availH = totalArea.getHeight();
    const int knobSpacing = ondaMode ? juce::jlimit(4, 10, availH / 40) : 3;
    const int knobH = ondaMode
        ? juce::jlimit(36, 56, (availH - knobSpacing * 3 - 8) / 4) // P75: antes 44–72
        : juce::jlimit(28, 44, (availH - 90 - 16) / 4);

    juce::Rectangle<int> faderContent;
    if (ondaMode)
    {
        faderSeparatorY = 0.0f;
    }
    else
    {
        const int knobsTotal = (knobH * 4) + (knobSpacing * 3) + 2;
        const int faderH = juce::jlimit(90, 180, availH - knobsTotal - 4);
        auto faderArea = totalArea.removeFromBottom(faderH);
        faderSeparatorY = (float)faderArea.getY() - 4.0f;
        faderArea.removeFromTop(4); // padding below separator line
        faderContent = faderArea.reduced(2, 0);
    }

    // 4. EQ Knobs section: centrados verticalmente en el área disponible.
    int totalKnobsHeight = (knobH * 4) + (knobSpacing * 3);
    int topOffset = juce::jmax(2, (totalArea.getHeight() - totalKnobsHeight) / 2);
    totalArea.removeFromTop(topOffset);

    highKnob.setBounds(totalArea.removeFromTop(knobH).reduced(2, 1));
    totalArea.removeFromTop(knobSpacing);
    midKnob.setBounds(totalArea.removeFromTop(knobH).reduced(2, 1));
    totalArea.removeFromTop(knobSpacing);
    lowKnob.setBounds(totalArea.removeFromTop(knobH).reduced(2, 1));
    totalArea.removeFromTop(knobSpacing);
    filterKnob.setBounds(totalArea.removeFromTop(knobH).reduced(2, 1));

    const auto eqTopBounds = highKnob.getBounds();
    eqModeBtn.setBounds(eqTopBounds.getRight() - 16, eqTopBounds.getY(), 16, 16);
    stemStatusBadge.setBounds(eqTopBounds.getX(), eqTopBounds.getY(), 38, 12);
    const auto fltBounds = filterKnob.getBounds();
    filterModeBtn.setBounds(fltBounds.getRight() - 16, fltBounds.getY(), 16, 16);
    eqModeBtn.toFront(false);
    filterModeBtn.toFront(false);
    stemStatusBadge.toFront(false);

    // 5. Volumen y VU: solo en modo clásico (en ONDA viven en el centro).
    if (!ondaMode)
    {
        vuMeter.setBounds(faderContent.removeFromRight(12).reduced(0, 2));
        faderContent.removeFromRight(4);
        volumeFader.setBounds(faderContent);
    }
}
