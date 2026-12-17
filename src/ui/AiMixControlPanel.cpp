#include "AiMixControlPanel.h"
#include "UiPalette.h"
#include <algorithm>
#include <cmath>

AiMixControlPanel::AiMixControlPanel(AudioEngine& engine)
    : audioEngine(engine)
{
    titleLabel.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    titleLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(16, 185, 129));
    addAndMakeVisible(titleLabel);

    mixWindowLabel.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    mixWindowLabel.setJustificationType(juce::Justification::centredLeft);
    mixWindowLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(220, 226, 236));
    addAndMakeVisible(mixWindowLabel);

    int initMin = 45, initMax = 65;
    AudioEngine::getMixWindowPctSetting(initMin, initMax);

    mixWindowSlider.setSliderStyle(juce::Slider::TwoValueHorizontal);
    mixWindowSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mixWindowSlider.setRange(20.0, 95.0, 1.0);
    mixWindowSlider.setMinAndMaxValues(static_cast<double>(initMin), static_cast<double>(initMax), juce::dontSendNotification);
    mixWindowSlider.setColour(juce::Slider::backgroundColourId, juce::Colour::fromRGB(24, 28, 38));
    mixWindowSlider.setColour(juce::Slider::trackColourId, juce::Colour::fromRGB(16, 185, 129));
    mixWindowSlider.setColour(juce::Slider::thumbColourId, juce::Colour::fromRGB(245, 158, 11));
    mixWindowSlider.onValueChange = [this]() {
        if (suppressSliderCallback)
            return;
        const int minPct = juce::jlimit(20, 95, static_cast<int>(std::round(mixWindowSlider.getMinValue())));
        const int maxPct = juce::jlimit(minPct, 95, static_cast<int>(std::round(mixWindowSlider.getMaxValue())));
        AudioEngine::setMixWindowPctSetting(minPct, maxPct);
        updateWindowLabel(minPct, maxPct);

        // Recálculo en caliente (<1 ms, sin tocar disco): respeta cualquier override manual.
        audioEngine.getDeck(0).updateMixOutWindowHot(minPct, maxPct);
        audioEngine.getDeck(1).updateMixOutWindowHot(minPct, maxPct);
        if (onMixWindowChanged)
            onMixWindowChanged();
    };
    addAndMakeVisible(mixWindowSlider);

    durationLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    durationLabel.setJustificationType(juce::Justification::centredLeft);
    durationLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 156, 172));
    addAndMakeVisible(durationLabel);

    auto wireDurBtn = [this](DjButton& btn, int beats) {
        btn.setFontSize(9.0f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, beats]() {
            AudioEngine::setAutomixTransitionBeatsSetting(beats);
            updateDurationButtons(beats);
            if (onTransitionDurationChanged)
                onTransitionDurationChanged();
        };
        addAndMakeVisible(btn);
    };
    wireDurBtn(dur8Btn, 8);
    wireDurBtn(dur16Btn, 16);
    wireDurBtn(dur32Btn, 32);
    wireDurBtn(durCutBtn, 0);

    curveLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    curveLabel.setJustificationType(juce::Justification::centredLeft);
    curveLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 156, 172));
    addAndMakeVisible(curveLabel);

    auto wireCurveBtn = [this](DjButton& btn, AutomixCrossfaderCurve curve) {
        btn.setFontSize(9.0f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, curve]() {
            AudioEngine::setAutomixCrossfaderCurveSetting(curve);
            audioEngine.getMixer().setAutomixCrossfaderCurve(curve);
            updateCurveButtons(curve);
            if (onCrossfaderCurveChanged)
                onCrossfaderCurveChanged();
        };
        addAndMakeVisible(btn);
    };
    wireCurveBtn(curveSmoothBtn, AutomixCrossfaderCurve::Smooth);
    wireCurveBtn(curveClubBtn, AutomixCrossfaderCurve::Club);
    wireCurveBtn(curveCutBtn, AutomixCrossfaderCurve::Cut);

    bassLoopBtn.setFontSize(9.5f);
    bassLoopBtn.setCornerRadius(4.0f);
    bassLoopBtn.onClick = [this]() {
        const bool engaged = audioEngine.isAiBaseLoopEngaged(0) || audioEngine.isAiBaseLoopEngaged(1);
        if (engaged)
        {
            audioEngine.releaseAiBaseLoop(0);
            audioEngine.releaseAiBaseLoop(1);
        }
        else
        {
            const int waitingIdx = audioEngine.determineWaitingDeckIndex();
            if (waitingIdx >= 0)
                audioEngine.engageAiBaseLoop(waitingIdx);
        }
        syncFromEngine();
    };
    addAndMakeVisible(bassLoopBtn);

    mixNowBtn.setFontSize(9.5f);
    mixNowBtn.setCornerRadius(4.0f);
    mixNowBtn.setCustomColours(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.28f),
                               juce::Colour::fromRGB(110, 231, 183),
                               juce::Colours::white,
                               juce::Colour::fromRGB(16, 185, 129));
    mixNowBtn.onClick = [this]() {
        if (onMixNowClicked)
            onMixNowClicked();
    };
    addAndMakeVisible(mixNowBtn);

    refreshLanguage();
    syncFromEngine();
    LanguageManager::getInstance().addListener(this);
}

AiMixControlPanel::~AiMixControlPanel()
{
    LanguageManager::getInstance().removeListener(this);
}

void AiMixControlPanel::languageChanged()
{
    refreshLanguage();
}

void AiMixControlPanel::refreshLanguage()
{
    titleLabel.setText(LanguageManager::trUtf8("CONTROL EN VIVO AI MIX", "AI MIX LIVE CONTROL"),
                       juce::dontSendNotification);
    durationLabel.setText(LanguageManager::trUtf8("DURACIÓN DE TRANSICIÓN", "TRANSITION LENGTH"),
                          juce::dontSendNotification);
    curveLabel.setText(LanguageManager::trUtf8("CURVA CROSSFADER", "CROSSFADER CURVE"),
                       juce::dontSendNotification);

    mixWindowSlider.setTooltip(LanguageManager::trUtf8(
        "Rango porcentual (20%-95%) para recalcular el punto de mezcla automático en caliente sin tocar overrides manuales",
        "Percentage search window (20%-95%) to recalculate auto mix-out live without overwriting manual overrides"));

    dur8Btn.setText("8B");
    dur8Btn.setTooltip(LanguageManager::trUtf8("Transición rápida de 8 beats", "Fast 8-beat transition"));
    dur16Btn.setText("16B");
    dur16Btn.setTooltip(LanguageManager::trUtf8("Transición estándar de 16 beats", "Standard 16-beat transition"));
    dur32Btn.setText("32B");
    dur32Btn.setTooltip(LanguageManager::trUtf8("Transición extendida de 32 beats", "Extended 32-beat transition"));
    durCutBtn.setText(LanguageManager::trUtf8("CORTE", "CUT"));
    durCutBtn.setTooltip(LanguageManager::trUtf8("Corte limpio sincronizado al beat (Slam Cut)", "Beat-synced clean cut (Slam Cut)"));

    curveSmoothBtn.setText("Smooth");
    curveSmoothBtn.setTooltip(LanguageManager::trUtf8(
        "Mezcla suave: curva progresiva ideal para transiciones largas",
        "Smooth blend: progressive curve for long transitions"));
    curveClubBtn.setText("Club");
    curveClubBtn.setTooltip(LanguageManager::trUtf8(
        "Club / Full-Center: mantiene el volumen al máximo hasta el centro sin caída de energía",
        "Club / Full-Center: keeps full energy up to the center without volume dip"));
    curveCutBtn.setText("Cut");
    curveCutBtn.setTooltip(LanguageManager::trUtf8(
        "Corte rápido: entra al 100 % en el primer 10–15 % del recorrido",
        "Fast cut: reaches 100% within the first 10–15% of travel"));

    bassLoopBtn.setText(LanguageManager::trUtf8("BASE 4B", "BASS LOOP"));
    bassLoopBtn.setTooltip(LanguageManager::trUtf8(
        "Activa un loop de 4 beats en el bloque de graves limpios del plato en espera y lo suelta al mezclar",
        "Engages a 4-beat loop on the waiting deck's clean bass section and releases on mix"));

    mixNowBtn.setText(LanguageManager::trUtf8("MEZCLAR YA", "MIX NOW"));
    mixNowBtn.setTooltip(LanguageManager::trUtf8(
        "Dispara la transición en el siguiente downbeat disponible sin esperar a mixOut",
        "Triggers the transition on the next available downbeat without waiting for mixOut"));

    int lo = 45, hi = 65;
    AudioEngine::getMixWindowPctSetting(lo, hi);
    updateWindowLabel(lo, hi);
    updateDurationButtons(AudioEngine::getAutomixTransitionBeatsSetting());
    updateCurveButtons(audioEngine.getMixer().getAutomixCrossfaderCurve());
    updateBassLoopButton(audioEngine.isAiBaseLoopEngaged(0) || audioEngine.isAiBaseLoopEngaged(1));
}

void AiMixControlPanel::updateWindowLabel(int minPct, int maxPct)
{
    mixWindowLabel.setText(
        LanguageManager::trUtf8("Ventana de mezcla: ", "Mix window: ")
        + juce::String(minPct) + "% – " + juce::String(maxPct) + "%",
        juce::dontSendNotification);
}

void AiMixControlPanel::updateDurationButtons(int beats)
{
    auto styleDur = [beats](DjButton& btn, int b) {
        const bool active = (beats == b);
        btn.setCustomColours(
            active ? juce::Colour::fromRGB(37, 99, 235).withAlpha(0.32f)
                   : juce::Colour::fromRGB(22, 25, 34),
            active ? juce::Colour::fromRGB(147, 197, 253)
                   : juce::Colour::fromRGB(148, 156, 172),
            juce::Colours::white,
            active ? juce::Colour::fromRGB(59, 130, 246)
                   : juce::Colour::fromRGB(45, 50, 64));
    };
    styleDur(dur8Btn, 8);
    styleDur(dur16Btn, 16);
    styleDur(dur32Btn, 32);
    styleDur(durCutBtn, 0);
}

void AiMixControlPanel::updateCurveButtons(AutomixCrossfaderCurve curve)
{
    auto styleCurve = [curve](DjButton& btn, AutomixCrossfaderCurve target) {
        const bool active = (curve == target);
        btn.setCustomColours(
            active ? juce::Colour::fromRGB(16, 185, 129).withAlpha(0.28f)
                   : juce::Colour::fromRGB(22, 25, 34),
            active ? UiPalette::accentBright
                   : juce::Colour::fromRGB(148, 156, 172),
            juce::Colours::white,
            active ? juce::Colour::fromRGB(16, 185, 129)
                   : juce::Colour::fromRGB(45, 50, 64));
    };
    styleCurve(curveSmoothBtn, AutomixCrossfaderCurve::Smooth);
    styleCurve(curveClubBtn, AutomixCrossfaderCurve::Club);
    styleCurve(curveCutBtn, AutomixCrossfaderCurve::Cut);
}

void AiMixControlPanel::updateBassLoopButton(bool engaged)
{
    bassLoopBtn.setCustomColours(
        engaged ? juce::Colour::fromRGB(245, 158, 11).withAlpha(0.32f)
                : juce::Colour::fromRGB(24, 27, 36),
        engaged ? juce::Colour::fromRGB(251, 191, 36)
                : juce::Colour::fromRGB(185, 192, 206),
        juce::Colour::fromRGB(251, 191, 36),
        engaged ? juce::Colour::fromRGB(245, 158, 11)
                : juce::Colour::fromRGB(52, 58, 72));
}

void AiMixControlPanel::syncFromEngine()
{
    int minPct = 45, maxPct = 65;
    AudioEngine::getMixWindowPctSetting(minPct, maxPct);
    const int curSliderMin = static_cast<int>(std::round(mixWindowSlider.getMinValue()));
    const int curSliderMax = static_cast<int>(std::round(mixWindowSlider.getMaxValue()));
    if (curSliderMin != minPct || curSliderMax != maxPct)
    {
        suppressSliderCallback = true;
        mixWindowSlider.setMinAndMaxValues(static_cast<double>(minPct), static_cast<double>(maxPct), juce::dontSendNotification);
        suppressSliderCallback = false;
        updateWindowLabel(minPct, maxPct);
    }

    updateDurationButtons(AudioEngine::getAutomixTransitionBeatsSetting());
    updateCurveButtons(audioEngine.getMixer().getAutomixCrossfaderCurve());
    updateBassLoopButton(audioEngine.isAiBaseLoopEngaged(0) || audioEngine.isAiBaseLoopEngaged(1));
}

void AiMixControlPanel::paint(juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(juce::Colour::fromRGB(16, 19, 27));
    g.fillRoundedRectangle(b, 5.0f);
    g.setColour(juce::Colour::fromRGB(16, 185, 129).withAlpha(0.35f));
    g.drawRoundedRectangle(b, 5.0f, 1.0f);
}

void AiMixControlPanel::resized()
{
    auto area = getLocalBounds().reduced(8, 5);
    if (area.getHeight() < 40 || area.getWidth() < 40)
        return;

    const bool compact = area.getHeight() < 138;
    const bool showSectionLabels = area.getHeight() >= 158;
    if (!compact)
    {
        titleLabel.setVisible(true);
        titleLabel.setBounds(area.removeFromTop(13));
        area.removeFromTop(2);
    }
    else
    {
        titleLabel.setVisible(false);
    }

    // Fila 1: Etiqueta + Slider de rango doble [min% - max%]
    mixWindowLabel.setBounds(area.removeFromTop(13));
    mixWindowSlider.setBounds(area.removeFromTop(compact ? 17 : 22));
    area.removeFromTop(compact ? 2 : 4);

    // Fila inferior: BASE 4B + MEZCLAR YA
    const int actionH = juce::jlimit(20, 26, area.getHeight() / 3);
    auto actionRow = area.removeFromBottom(actionH);
    const int gap = 6;
    const int halfW = std::max(10, (actionRow.getWidth() - gap) / 2);
    bassLoopBtn.setBounds(actionRow.removeFromLeft(halfW));
    actionRow.removeFromLeft(gap);
    mixNowBtn.setBounds(actionRow);

    area.removeFromBottom(compact ? 3 : 5);

    // Fila intermedia 1: Duración 8B / 16B / 32B / CORTE
    if (showSectionLabels)
    {
        durationLabel.setVisible(true);
        durationLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        durationLabel.setVisible(false);
    }

    const int rowH = juce::jlimit(18, 23, (area.getHeight() - (showSectionLabels ? 16 : 4)) / 2);
    auto durRow = area.removeFromTop(rowH);
    const int btnGap = 4;
    const int bw = std::max(10, (durRow.getWidth() - btnGap * 3) / 4);
    dur8Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    dur16Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    dur32Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    durCutBtn.setBounds(durRow);

    area.removeFromTop(compact ? 3 : 4);

    // Fila intermedia 2: Curva Crossfader (Smooth / Club / Cut)
    if (showSectionLabels && area.getHeight() >= 30)
    {
        curveLabel.setVisible(true);
        curveLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        curveLabel.setVisible(false);
    }

    auto curveRow = area.removeFromTop(juce::jlimit(18, 23, area.getHeight()));
    const int cbw = std::max(10, (curveRow.getWidth() - btnGap * 2) / 3);
    curveSmoothBtn.setBounds(curveRow.removeFromLeft(cbw));
    curveRow.removeFromLeft(btnGap);
    curveClubBtn.setBounds(curveRow.removeFromLeft(cbw));
    curveRow.removeFromLeft(btnGap);
    curveCutBtn.setBounds(curveRow);
}
