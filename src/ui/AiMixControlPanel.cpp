#include "AiMixControlPanel.h"
#include "UiPalette.h"
#include "AppLookAndFeel.h"
#include <algorithm>
#include <cmath>

class AiMixControlPanel::MixRangeLookAndFeel : public AppLookAndFeel
{
public:
    juce::Slider::SliderLayout getSliderLayout(juce::Slider& slider) override
    {
        juce::Slider::SliderLayout layout;
        layout.sliderBounds = slider.getLocalBounds().reduced(8, 0);
        return layout;
    }

    void drawLinearSlider(juce::Graphics& g, int x, int y, int width, int height,
                          float /*sliderPos*/, float minSliderPos, float maxSliderPos,
                          juce::Slider::SliderStyle style, juce::Slider& /*slider*/) override
    {
        if (style != juce::Slider::TwoValueHorizontal)
            return;

        const float cy = static_cast<float>(y) + static_cast<float>(height) * 0.5f;
        const float trackH = 4.0f;
        const float trackX = static_cast<float>(x);
        const float trackW = static_cast<float>(width);

        // Background track
        g.setColour(UiPalette::bgBase);
        g.fillRoundedRectangle(trackX, cy - trackH * 0.5f, trackW, trackH, 2.0f);
        g.setColour(UiPalette::borderSubtle);
        g.drawRoundedRectangle(trackX, cy - trackH * 0.5f, trackW, trackH, 2.0f, 0.8f);

        // Selected range fill (aligned exactly with minSliderPos .. maxSliderPos)
        const float x0 = juce::jlimit(trackX, trackX + trackW, minSliderPos);
        const float x1 = juce::jlimit(x0, trackX + trackW, maxSliderPos);
        if (x1 > x0)
        {
            g.setColour(UiPalette::hwActiveBorder);
            g.fillRoundedRectangle(x0, cy - trackH * 0.5f, x1 - x0, trackH, 2.0f);
        }

        // Dos cápsulas redondeadas centradas verticalmente directamente sobre el track
        auto drawHandle = [&](float px) {
            const float clampedX = juce::jlimit(trackX + 3.0f, trackX + trackW - 3.0f, px);
            const auto pill = juce::Rectangle<float>(clampedX - 3.0f, cy - 5.5f, 6.0f, 11.0f);
            g.setColour(juce::Colours::black.withAlpha(0.50f));
            g.fillRoundedRectangle(pill.translated(0.0f, 1.0f), 3.0f);
            g.setColour(UiPalette::hwActiveLed);
            g.fillRoundedRectangle(pill, 3.0f);
            g.setColour(UiPalette::hwKeyText);
            g.drawRoundedRectangle(pill, 3.0f, 1.0f);
        };

        drawHandle(x0);
        drawHandle(x1);
    }
};

AiMixControlPanel::AiMixControlPanel(AudioEngine& engine)
    : audioEngine(engine)
{
    rangeLookAndFeel = std::make_unique<MixRangeLookAndFeel>();

    titleLabel.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    titleLabel.setColour(juce::Label::textColourId, UiPalette::hwKeyText);
    addAndMakeVisible(titleLabel);

    mixWindowLabel.setFont(juce::FontOptions(9.5f, juce::Font::bold));
    mixWindowLabel.setJustificationType(juce::Justification::centredLeft);
    mixWindowLabel.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    addAndMakeVisible(mixWindowLabel);

    int initMin = 45, initMax = 65;
    AudioEngine::getMixWindowPctSetting(initMin, initMax);

    mixWindowSlider.setLookAndFeel(rangeLookAndFeel.get());
    mixWindowSlider.setSliderStyle(juce::Slider::TwoValueHorizontal);
    mixWindowSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mixWindowSlider.setRange(20.0, 95.0, 1.0);
    mixWindowSlider.setMinAndMaxValues(static_cast<double>(initMin), static_cast<double>(initMax), juce::dontSendNotification);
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
    durationLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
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
    curveLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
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
    mixNowBtn.setBorderWidth(1.5f);
    mixNowBtn.setCustomColours(UiPalette::hwActiveBg,
                               UiPalette::hwKeyText,
                               UiPalette::hwActiveLed,
                               UiPalette::hwActiveBorder);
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
    mixWindowSlider.setLookAndFeel(nullptr);
    LanguageManager::getInstance().removeListener(this);
}

void AiMixControlPanel::languageChanged()
{
    refreshLanguage();
}

void AiMixControlPanel::refreshLanguage()
{
    titleLabel.setText(LanguageManager::trUtf8("CURVA DE MEZCLA AUT0MIX", "AUTOMIX MIX CURVE"),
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
    durCutBtn.setText(LanguageManager::trUtf8("Corte", "Cut"));
    durCutBtn.setTooltip(LanguageManager::trUtf8("Corte limpio sincronizado al beat (Slam Cut)", "Beat-synced clean cut (Slam Cut)"));

    curveSmoothBtn.setText(LanguageManager::trUtf8("Suave", "Smooth"));
    curveSmoothBtn.setTooltip(LanguageManager::trUtf8(
        "Mezcla suave: curva progresiva ideal para transiciones largas",
        "Smooth blend: progressive curve for long transitions"));
    curveClubBtn.setText("Club");
    curveClubBtn.setTooltip(LanguageManager::trUtf8(
        "Club / Full-Center: mantiene el volumen al máximo hasta el centro sin caída de energía",
        "Club / Full-Center: keeps full energy up to the center without volume dip"));
    curveCutBtn.setText(LanguageManager::trUtf8("Corte", "Cut"));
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
            active ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
            UiPalette::hwKeyText,
            UiPalette::hwActiveLed,
            active ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
        btn.setBorderWidth(active ? 1.5f : 1.0f);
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
            active ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
            UiPalette::hwKeyText,
            UiPalette::hwActiveLed,
            active ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
        btn.setBorderWidth(active ? 1.5f : 1.0f);
    };
    styleCurve(curveSmoothBtn, AutomixCrossfaderCurve::Smooth);
    styleCurve(curveClubBtn, AutomixCrossfaderCurve::Club);
    styleCurve(curveCutBtn, AutomixCrossfaderCurve::Cut);
}

void AiMixControlPanel::updateBassLoopButton(bool engaged)
{
    bassLoopBtn.setCustomColours(
        engaged ? UiPalette::hwActiveBg : UiPalette::hwKeyBg,
        engaged ? UiPalette::hwActiveLed : UiPalette::hwKeyText,
        UiPalette::hwActiveLed,
        engaged ? UiPalette::hwActiveBorder : UiPalette::hwKeyBorder);
    bassLoopBtn.setBorderWidth(engaged ? 1.5f : 1.0f);
    bassLoopBtn.setIndicatorDot(engaged, UiPalette::hwActiveLed);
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
    g.setColour(UiPalette::hwCardBg);
    g.fillRoundedRectangle(b, 5.0f);
    g.setColour(UiPalette::hwCardBorder);
    g.drawRoundedRectangle(b, 5.0f, 1.0f);
    g.setColour(UiPalette::hwActiveBorder.withAlpha(0.65f));
    g.fillRoundedRectangle(b.getX() + 8.0f, b.getY() + 1.0f, b.getWidth() - 16.0f, 2.0f, 1.0f);
}

void AiMixControlPanel::resized()
{
    auto area = getLocalBounds().reduced(6, 5);
    if (area.getHeight() < 40 || area.getWidth() < 40)
        return;

    const bool showTitle = area.getHeight() >= 145;
    const bool showSectionLabels = area.getHeight() >= 165;
    const int gap = (area.getHeight() < 150) ? 3 : 4;

    if (showTitle)
    {
        titleLabel.setVisible(true);
        titleLabel.setBounds(area.removeFromTop(13));
        area.removeFromTop(2);
    }
    else
    {
        titleLabel.setVisible(false);
    }

    // Fila 1: Etiqueta + Slider de rango doble [min% - max%] con triángulos alineados
    mixWindowLabel.setBounds(area.removeFromTop(13));
    mixWindowSlider.setBounds(area.removeFromTop(20));
    area.removeFromTop(gap);

    const int labelsH = showSectionLabels ? 28 : 0;
    const int availRowsH = juce::jmax(54, area.getHeight() - labelsH - gap * 2);
    const int rowH = juce::jlimit(18, 25, availRowsH / 3);

    // Fila 2: Duración 8B / 16B / 32B / Corte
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

    auto durRow = area.removeFromTop(rowH);
    const int btnGap = 3;
    const int bw = std::max(10, (durRow.getWidth() - btnGap * 3) / 4);
    dur8Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    dur16Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    dur32Btn.setBounds(durRow.removeFromLeft(bw));
    durRow.removeFromLeft(btnGap);
    durCutBtn.setBounds(durRow);

    area.removeFromTop(gap);

    // Fila 3: Curva Crossfader (Suave / Club / Corte)
    if (showSectionLabels && area.getHeight() >= rowH * 2 + 16)
    {
        curveLabel.setVisible(true);
        curveLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        curveLabel.setVisible(false);
    }

    auto curveRow = area.removeFromTop(rowH);
    const int cbw = std::max(10, (curveRow.getWidth() - btnGap * 2) / 3);
    curveSmoothBtn.setBounds(curveRow.removeFromLeft(cbw));
    curveRow.removeFromLeft(btnGap);
    curveClubBtn.setBounds(curveRow.removeFromLeft(cbw));
    curveRow.removeFromLeft(btnGap);
    curveCutBtn.setBounds(curveRow);

    area.removeFromTop(gap);

    // Fila 4: BASE 4B + MEZCLAR YA pegada justo debajo con ancho holgado para "MEZCLAR YA"
    const int actionH = juce::jlimit(19, 24, area.getHeight());
    auto actionRow = area.removeFromTop(actionH);
    const int actionGap = 4;
    const int bassW = juce::jmax(10, (actionRow.getWidth() - actionGap) * 43 / 100);
    bassLoopBtn.setBounds(actionRow.removeFromLeft(bassW));
    actionRow.removeFromLeft(actionGap);
    mixNowBtn.setBounds(actionRow);
}
