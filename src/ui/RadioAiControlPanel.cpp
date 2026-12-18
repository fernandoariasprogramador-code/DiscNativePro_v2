#include "RadioAiControlPanel.h"
#include "UiPalette.h"
#include <algorithm>

RadioAiControlPanel::RadioAiControlPanel(AudioEngine& engine)
    : audioEngine(engine)
{
    juce::ignoreUnused(audioEngine);

    titleLabel.setFont(juce::FontOptions(10.0f, juce::Font::bold));
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    titleLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(248, 113, 113));
    addAndMakeVisible(titleLabel);

    ytProgressLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    ytProgressLabel.setJustificationType(juce::Justification::centredRight);
    ytProgressLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(110, 231, 183));
    addAndMakeVisible(ytProgressLabel);

    requestEditor.setMultiLine(false);
    requestEditor.setReturnKeyStartsNewLine(false);
    requestEditor.setFont(juce::FontOptions(10.5f));
    requestEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colour::fromRGB(22, 26, 36));
    requestEditor.setColour(juce::TextEditor::textColourId, juce::Colours::white);
    requestEditor.setColour(juce::TextEditor::outlineColourId, juce::Colour::fromRGB(48, 55, 72));
    requestEditor.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colour::fromRGB(239, 68, 68));
    requestEditor.setText(AudioEngine::getAutomixLiveRequestTextSetting(), juce::dontSendNotification);
    lastRequestSynced = requestEditor.getText();
    requestEditor.onFocusLost = [this]() {
        const auto txt = requestEditor.getText().trim();
        AudioEngine::setAutomixLiveRequestTextSetting(txt);
        lastRequestSynced = txt;
    };
    requestEditor.onReturnKey = [this]() {
        const auto txt = requestEditor.getText().trim();
        AudioEngine::setAutomixLiveRequestTextSetting(txt);
        lastRequestSynced = txt;
        if (onGenerateYoutubeRadio)
            onGenerateYoutubeRadio(txt);
    };
    addAndMakeVisible(requestEditor);

    generateBtn.setFontSize(9.5f);
    generateBtn.setCornerRadius(3.5f);
    generateBtn.setCustomColours(juce::Colour::fromRGB(239, 68, 68).withAlpha(0.28f),
                                 juce::Colour::fromRGB(252, 165, 165),
                                 juce::Colours::white,
                                 juce::Colour::fromRGB(239, 68, 68));
    generateBtn.onClick = [this]() {
        const auto txt = requestEditor.getText().trim();
        AudioEngine::setAutomixLiveRequestTextSetting(txt);
        lastRequestSynced = txt;
        if (onGenerateYoutubeRadio)
            onGenerateYoutubeRadio(txt);
    };
    addAndMakeVisible(generateBtn);

    clearRequestBtn.setText(juce::String::fromUTF8("✕"));
    clearRequestBtn.setFontSize(9.5f);
    clearRequestBtn.setCornerRadius(3.5f);
    clearRequestBtn.setCustomColours(juce::Colour::fromRGB(24, 28, 38),
                                     juce::Colour::fromRGB(148, 156, 172),
                                     juce::Colours::white,
                                     juce::Colour::fromRGB(48, 55, 72));
    clearRequestBtn.onClick = [this]() {
        requestEditor.clear();
        AudioEngine::setAutomixLiveRequestTextSetting({});
        lastRequestSynced.clear();
    };
    addAndMakeVisible(clearRequestBtn);

    sourceLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    sourceLabel.setJustificationType(juce::Justification::centredLeft);
    sourceLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 156, 172));
    addAndMakeVisible(sourceLabel);

    auto wireSourceBtn = [this](DjButton& btn, AutomixSourceMode src) {
        btn.setFontSize(9.0f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, src]() {
            AudioEngine::setAutomixSourceSetting(src);
            updateSourceButtons(src);
            if (onAutomixSourceChanged)
                onAutomixSourceChanged(src);
        };
        addAndMakeVisible(btn);
    };
    wireSourceBtn(sourceLocalBtn, AutomixSourceMode::Local);
    wireSourceBtn(sourceYoutubeBtn, AutomixSourceMode::YouTube);

    ytCountLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    ytCountLabel.setJustificationType(juce::Justification::centredLeft);
    ytCountLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 156, 172));
    addAndMakeVisible(ytCountLabel);

    auto wireCountBtn = [this](DjButton& btn, int count) {
        btn.setFontSize(9.0f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, count]() {
            AudioEngine::setAutomixYoutubeTrackCountSetting(count);
            updateYtCountButtons(count);
            if (onYoutubeCountChanged)
                onYoutubeCountChanged(count);
        };
        addAndMakeVisible(btn);
    };
    wireCountBtn(ytCount3Btn, 3);
    wireCountBtn(ytCount5Btn, 5);
    wireCountBtn(ytCount10Btn, 10);
    wireCountBtn(ytCount20Btn, 20);
    wireCountBtn(ytCountInfBtn, 0);

    afterYtLabel.setFont(juce::FontOptions(9.0f, juce::Font::bold));
    afterYtLabel.setJustificationType(juce::Justification::centredLeft);
    afterYtLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(148, 156, 172));
    addAndMakeVisible(afterYtLabel);

    auto wireAfterBtn = [this](DjButton& btn, AutomixAfterYoutubeAction action) {
        btn.setFontSize(9.0f);
        btn.setCornerRadius(3.5f);
        btn.onClick = [this, action]() {
            AudioEngine::setAutomixAfterYoutubeActionSetting(action);
            updateAfterYtButtons(action);
            if (onAfterYoutubeBatchChanged)
                onAfterYoutubeBatchChanged(action);
        };
        addAndMakeVisible(btn);
    };
    wireAfterBtn(afterResumeLocalBtn, AutomixAfterYoutubeAction::ResumeLocal);
    wireAfterBtn(afterKeepYtBtn, AutomixAfterYoutubeAction::KeepOnYouTube);

    autoSaveToggleBtn.setFontSize(9.0f);
    autoSaveToggleBtn.setCornerRadius(3.5f);
    autoSaveToggleBtn.onClick = [this]() {
        const bool next = !AudioEngine::getAutomixAutoSaveYoutubeByGenreSetting();
        AudioEngine::setAutomixAutoSaveYoutubeByGenreSetting(next);
        updateAutoSaveButton(next);
        if (onAutoSaveYoutubeChanged)
            onAutoSaveYoutubeChanged(next);
    };
    addAndMakeVisible(autoSaveToggleBtn);

    refreshLanguage();
    syncFromEngine();
    LanguageManager::getInstance().addListener(this);
}

RadioAiControlPanel::~RadioAiControlPanel()
{
    LanguageManager::getInstance().removeListener(this);
}

void RadioAiControlPanel::languageChanged()
{
    refreshLanguage();
}

void RadioAiControlPanel::refreshLanguage()
{
    titleLabel.setText(LanguageManager::trUtf8("RADIO IA / YOUTUBE", "AI RADIO / YOUTUBE"),
                       juce::dontSendNotification);

    requestEditor.setTextToShowWhenEmpty(
        LanguageManager::trUtf8("Pedido: artistas, género o vibra...",
                                "Request: artists, genre or vibe..."),
        juce::Colour::fromRGB(115, 124, 144));
    requestEditor.setTooltip(LanguageManager::trUtf8(
        "Escribe artistas, género o vibra (tolera errores de tipeo). Si está vacío, usa la canción actual como semilla Radio IA.",
        "Type artists, genre or vibe (typo-tolerant). Leave empty to use the active track as AI Radio seed."));

    generateBtn.setText(LanguageManager::trUtf8("Generar", "Generate"));
    generateBtn.setTooltip(LanguageManager::trUtf8(
        "Genera la lista de YouTube con IA y la prepara/arranca en Automix (Enter)",
        "Generates AI YouTube playlist and prepares/starts Automix (Enter)"));
    clearRequestBtn.setTooltip(LanguageManager::trUtf8(
        "Limpia el pedido en vivo para usar modo Radio IA por semilla",
        "Clears live request to use seed-based AI Radio mode"));

    sourceLabel.setText(LanguageManager::trUtf8("ORIGEN AUTOMIX", "AUTOMIX SOURCE"),
                        juce::dontSendNotification);
    sourceLocalBtn.setText("Local");
    sourceLocalBtn.setTooltip(LanguageManager::trUtf8(
        "Usa únicamente pistas de tu biblioteca local o USB (aplica en caliente al próximo enganche)",
        "Uses only local or USB library tracks (applies live on next mix)"));
    sourceYoutubeBtn.setText("YouTube");
    sourceYoutubeBtn.setTooltip(LanguageManager::trUtf8(
        "Busca y engancha temas desde YouTube vía Radio IA / Pedido en vivo (aplica en caliente)",
        "Finds and mixes tracks from YouTube via AI Radio / Live request (applies live)"));

    ytCountLabel.setText(LanguageManager::trUtf8("CANT. YOUTUBE", "YOUTUBE COUNT"),
                         juce::dontSendNotification);
    ytCount3Btn.setText("3");
    ytCount5Btn.setText("5");
    ytCount10Btn.setText("10");
    ytCount20Btn.setText("20");
    ytCountInfBtn.setText(juce::String::fromUTF8("∞"));
    ytCount3Btn.setTooltip(LanguageManager::trUtf8("Buscar lote de 3 temas en YouTube", "Queue a 3-track YouTube batch"));
    ytCount5Btn.setTooltip(LanguageManager::trUtf8("Buscar lote de 5 temas en YouTube", "Queue a 5-track YouTube batch"));
    ytCount10Btn.setTooltip(LanguageManager::trUtf8("Buscar lote de 10 temas en YouTube", "Queue a 10-track YouTube batch"));
    ytCount20Btn.setTooltip(LanguageManager::trUtf8("Buscar lote de 20 temas en YouTube", "Queue a 20-track YouTube batch"));
    ytCountInfBtn.setTooltip(LanguageManager::trUtf8("Modo continuo infinito en YouTube", "Continuous infinite YouTube mode"));

    afterYtLabel.setText(LanguageManager::trUtf8("AL TERMINAR YT", "AFTER YT BATCH"),
                         juce::dontSendNotification);
    afterResumeLocalBtn.setText(LanguageManager::trUtf8("Volver a Local", "Resume Local"));
    afterResumeLocalBtn.setTooltip(LanguageManager::trUtf8(
        "Al completar los N temas de YouTube, retoma automáticamente la biblioteca o cola local",
        "After finishing N YouTube tracks, automatically resumes the local queue or folder"));
    afterKeepYtBtn.setText(LanguageManager::trUtf8("Seguir en YT", "Keep on YT"));
    afterKeepYtBtn.setTooltip(LanguageManager::trUtf8(
        "Seguir en YouTube: genera un nuevo lote tomando el último tema reproducido como semilla",
        "Keep on YouTube: generates a new batch using the last played track as seed"));

    autoSaveToggleBtn.setTooltip(LanguageManager::trUtf8(
        "Opcional (apagado por defecto): guarda automáticamente por género en Descargas/AI_Radio solo los temas aceptados",
        "Optional (off by default): auto-saves accepted tracks by genre into Downloads/AI_Radio"));

    updateSourceButtons(AudioEngine::getAutomixSourceSetting());
    updateYtCountButtons(AudioEngine::getAutomixYoutubeTrackCountSetting());
    updateAfterYtButtons(AudioEngine::getAutomixAfterYoutubeActionSetting());
    updateAutoSaveButton(AudioEngine::getAutomixAutoSaveYoutubeByGenreSetting());
}

void RadioAiControlPanel::updateSourceButtons(AutomixSourceMode source)
{
    lastSourceShown = static_cast<int>(source);
    const bool isLocal = (source == AutomixSourceMode::Local);
    sourceLocalBtn.setCustomColours(
        isLocal ? UiPalette::accent.withAlpha(0.26f) : juce::Colour::fromRGB(22, 25, 34),
        isLocal ? UiPalette::accentBright : juce::Colour::fromRGB(148, 156, 172),
        juce::Colours::white,
        isLocal ? UiPalette::accent : juce::Colour::fromRGB(45, 50, 64));

    sourceYoutubeBtn.setCustomColours(
        !isLocal ? juce::Colour::fromRGB(239, 68, 68).withAlpha(0.28f) : juce::Colour::fromRGB(22, 25, 34),
        !isLocal ? juce::Colour::fromRGB(252, 165, 165) : juce::Colour::fromRGB(148, 156, 172),
        juce::Colours::white,
        !isLocal ? juce::Colour::fromRGB(239, 68, 68) : juce::Colour::fromRGB(45, 50, 64));
}

void RadioAiControlPanel::updateYtCountButtons(int count)
{
    lastYtCountShown = count;
    auto styleCount = [count](DjButton& btn, int target) {
        const bool active = (count == target);
        btn.setCustomColours(
            active ? juce::Colour::fromRGB(239, 68, 68).withAlpha(0.25f) : juce::Colour::fromRGB(22, 25, 34),
            active ? juce::Colour::fromRGB(252, 165, 165) : juce::Colour::fromRGB(148, 156, 172),
            juce::Colours::white,
            active ? juce::Colour::fromRGB(239, 68, 68) : juce::Colour::fromRGB(45, 50, 64));
    };
    styleCount(ytCount3Btn, 3);
    styleCount(ytCount5Btn, 5);
    styleCount(ytCount10Btn, 10);
    styleCount(ytCount20Btn, 20);
    styleCount(ytCountInfBtn, 0);
}

void RadioAiControlPanel::updateAfterYtButtons(AutomixAfterYoutubeAction action)
{
    lastAfterYtShown = static_cast<int>(action);
    const bool resumeLocal = (action == AutomixAfterYoutubeAction::ResumeLocal);
    afterResumeLocalBtn.setCustomColours(
        resumeLocal ? juce::Colour::fromRGB(37, 99, 235).withAlpha(0.28f) : juce::Colour::fromRGB(22, 25, 34),
        resumeLocal ? juce::Colour::fromRGB(147, 197, 253) : juce::Colour::fromRGB(148, 156, 172),
        juce::Colours::white,
        resumeLocal ? juce::Colour::fromRGB(59, 130, 246) : juce::Colour::fromRGB(45, 50, 64));

    afterKeepYtBtn.setCustomColours(
        !resumeLocal ? juce::Colour::fromRGB(239, 68, 68).withAlpha(0.26f) : juce::Colour::fromRGB(22, 25, 34),
        !resumeLocal ? juce::Colour::fromRGB(252, 165, 165) : juce::Colour::fromRGB(148, 156, 172),
        juce::Colours::white,
        !resumeLocal ? juce::Colour::fromRGB(239, 68, 68) : juce::Colour::fromRGB(45, 50, 64));
}

void RadioAiControlPanel::updateAutoSaveButton(bool enabled)
{
    lastAutoSaveShown = enabled ? 1 : 0;
    autoSaveToggleBtn.setText(
        LanguageManager::trUtf8("Auto-guardar todos: ", "Auto-save all: ")
        + (enabled ? "ON" : "OFF"));
    autoSaveToggleBtn.setCustomColours(
        enabled ? juce::Colour::fromRGB(16, 185, 129).withAlpha(0.26f) : juce::Colour::fromRGB(22, 25, 34),
        enabled ? juce::Colour::fromRGB(110, 231, 183) : juce::Colour::fromRGB(148, 156, 172),
        juce::Colours::white,
        enabled ? juce::Colour::fromRGB(16, 185, 129) : juce::Colour::fromRGB(45, 50, 64));
}

void RadioAiControlPanel::setYoutubeStatus(int playedCount, int totalCount, bool active, const juce::String& statusText)
{
    if (statusText.isNotEmpty())
    {
        ytProgressLabel.setText(statusText, juce::dontSendNotification);
        ytProgressLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(251, 191, 36));
        return;
    }

    if (!active && playedCount <= 0)
    {
        ytProgressLabel.setText({}, juce::dontSendNotification);
        return;
    }

    const juce::String totalStr = (totalCount <= 0) ? juce::String::fromUTF8("∞") : juce::String(totalCount);
    ytProgressLabel.setText("YT: " + juce::String(playedCount) + " / " + totalStr, juce::dontSendNotification);
    ytProgressLabel.setColour(juce::Label::textColourId,
                              active ? juce::Colour::fromRGB(110, 231, 183)
                                     : juce::Colour::fromRGB(148, 156, 172));
}

juce::String RadioAiControlPanel::getLiveRequestText() const
{
    return requestEditor.getText().trim();
}

void RadioAiControlPanel::syncFromEngine()
{
    const auto source = AudioEngine::getAutomixSourceSetting();
    if (static_cast<int>(source) != lastSourceShown)
        updateSourceButtons(source);

    const int ytCount = AudioEngine::getAutomixYoutubeTrackCountSetting();
    if (ytCount != lastYtCountShown)
        updateYtCountButtons(ytCount);

    const auto afterAction = AudioEngine::getAutomixAfterYoutubeActionSetting();
    if (static_cast<int>(afterAction) != lastAfterYtShown)
        updateAfterYtButtons(afterAction);

    const bool autoSave = AudioEngine::getAutomixAutoSaveYoutubeByGenreSetting();
    if ((autoSave ? 1 : 0) != lastAutoSaveShown)
        updateAutoSaveButton(autoSave);

    if (!requestEditor.hasKeyboardFocus(true))
    {
        const auto savedReq = AudioEngine::getAutomixLiveRequestTextSetting();
        if (savedReq != lastRequestSynced)
        {
            lastRequestSynced = savedReq;
            requestEditor.setText(savedReq, juce::dontSendNotification);
        }
    }
}

void RadioAiControlPanel::paint(juce::Graphics& g)
{
    const auto b = getLocalBounds().toFloat().reduced(1.0f);
    g.setColour(juce::Colour::fromRGB(16, 19, 27));
    g.fillRoundedRectangle(b, 5.0f);
    g.setColour(juce::Colour::fromRGB(239, 68, 68).withAlpha(0.42f));
    g.drawRoundedRectangle(b, 5.0f, 1.0f);
}

void RadioAiControlPanel::resized()
{
    auto area = getLocalBounds().reduced(8, 5);
    if (area.getHeight() < 40 || area.getWidth() < 40)
        return;

    const bool compact = area.getHeight() < 165;
    const bool showLabels = area.getHeight() >= 195;

    if (!compact)
    {
        auto hdr = area.removeFromTop(14);
        ytProgressLabel.setBounds(hdr.removeFromRight(76));
        titleLabel.setVisible(true);
        titleLabel.setBounds(hdr);
        area.removeFromTop(3);
    }
    else
    {
        titleLabel.setVisible(false);
        ytProgressLabel.setBounds({});
    }

    // Fila inferior: Auto-guardar todos (siempre visible abajo)
    const int btnH = compact ? juce::jlimit(16, 20, area.getHeight() / 6) : 22;
    autoSaveToggleBtn.setBounds(area.removeFromBottom(btnH));
    area.removeFromBottom(compact ? 3 : 5);

    // Fila 1: Caja de Pedido en vivo + Generar + ✕
    const int reqH = compact ? 20 : 24;
    if (area.getWidth() >= 210 && !compact)
    {
        auto reqRow = area.removeFromTop(reqH);
        clearRequestBtn.setBounds(reqRow.removeFromRight(24));
        reqRow.removeFromRight(4);
        generateBtn.setBounds(reqRow.removeFromRight(66));
        reqRow.removeFromRight(4);
        requestEditor.setBounds(reqRow);
        area.removeFromTop(5);
    }
    else
    {
        requestEditor.setBounds(area.removeFromTop(reqH));
        area.removeFromTop(2);
        auto reqBtns = area.removeFromTop(compact ? 18 : 21);
        clearRequestBtn.setBounds(reqBtns.removeFromRight(24));
        reqBtns.removeFromRight(4);
        generateBtn.setBounds(reqBtns);
        area.removeFromTop(compact ? 3 : 5);
    }

    // Fila 2: Origen Automix (Local / YouTube)
    if (showLabels && area.getHeight() >= 68)
    {
        sourceLabel.setVisible(true);
        sourceLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        sourceLabel.setVisible(false);
    }

    const int rowH = juce::jlimit(16, 22, (area.getHeight() - (showLabels ? 28 : 8)) / 3);
    {
        auto srcRow = area.removeFromTop(rowH);
        const int gap = 4;
        const int halfW = std::max(10, (srcRow.getWidth() - gap) / 2);
        sourceLocalBtn.setBounds(srcRow.removeFromLeft(halfW));
        srcRow.removeFromLeft(gap);
        sourceYoutubeBtn.setBounds(srcRow);
    }
    area.removeFromTop(compact ? 2 : 5);

    // Fila 3: Cant. YouTube (3 / 5 / 10 / 20 / ∞)
    if (showLabels && area.getHeight() >= 48)
    {
        ytCountLabel.setVisible(true);
        ytCountLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        ytCountLabel.setVisible(false);
    }

    {
        auto cntRow = area.removeFromTop(rowH);
        const int btnGap = 3;
        const int bw = std::max(10, (cntRow.getWidth() - btnGap * 4) / 5);
        ytCount3Btn.setBounds(cntRow.removeFromLeft(bw));
        cntRow.removeFromLeft(btnGap);
        ytCount5Btn.setBounds(cntRow.removeFromLeft(bw));
        cntRow.removeFromLeft(btnGap);
        ytCount10Btn.setBounds(cntRow.removeFromLeft(bw));
        cntRow.removeFromLeft(btnGap);
        ytCount20Btn.setBounds(cntRow.removeFromLeft(bw));
        cntRow.removeFromLeft(btnGap);
        ytCountInfBtn.setBounds(cntRow);
    }
    area.removeFromTop(compact ? 2 : 5);

    // Fila 4: Al terminar YT (Volver a Local / Seguir en YT)
    if (showLabels && area.getHeight() >= 30)
    {
        afterYtLabel.setVisible(true);
        afterYtLabel.setBounds(area.removeFromTop(12));
        area.removeFromTop(2);
    }
    else
    {
        afterYtLabel.setVisible(false);
    }

    if (area.getHeight() >= 14)
    {
        auto afterRow = area.removeFromTop(juce::jlimit(14, 22, area.getHeight()));
        const int gap = 4;
        const int halfW = std::max(10, (afterRow.getWidth() - gap) / 2);
        afterResumeLocalBtn.setBounds(afterRow.removeFromLeft(halfW));
        afterRow.removeFromLeft(gap);
        afterKeepYtBtn.setBounds(afterRow);
    }
}
