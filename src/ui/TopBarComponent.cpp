#include "TopBarComponent.h"
#if JUCE_MAC
#include <mach/mach.h>
#elif JUCE_WINDOWS
#include <windows.h>
#include <psapi.h>
#elif JUCE_LINUX
#include <unistd.h>
#include <cstdio>
#endif
#include <cmath>
#include "UiPalette.h"
#include "UiTypeScale.h"
#include "AppFonts.h"

TopBarComponent::TopBarComponent()
{
    // 1. Left Action Buttons
    recButton.setIcon(LucideIcons::IconType::CircleDot, 12.0f);
    recButton.setText("REC");
    recButton.setCustomColours(UiPalette::bgCard,
                               UiPalette::textSecondary,
                               juce::Colour::fromRGB(239, 68, 68),
                               UiPalette::borderStrong);
    recButton.onClick = [this]() { if (onRecClicked) onRecClicked(); };
    addAndMakeVisible(recButton);

    fxButton.setText("FX");
    fxButton.setCustomColours(UiPalette::bgCard,
                              UiPalette::accentBright,
                              UiPalette::accentBright,
                              UiPalette::borderStrong);
    fxButton.onClick = [this]() { if (onFxClicked) onFxClicked(); };
    addAndMakeVisible(fxButton);

    smpButton.setText("SMP");
    smpButton.setCustomColours(UiPalette::bgCard,
                               UiPalette::accentBright,
                               UiPalette::accentBright,
                               UiPalette::borderStrong);
    smpButton.onClick = [this]() { if (onSmpClicked) onSmpClicked(); };
    smpButton.setTooltip(LanguageManager::trUtf8("Abrir el panel del Sampler", "Open the Sampler panel"));
    addAndMakeVisible(smpButton);

    // 2. Center Brand
    brandLabel.setText("DiscNativePro", juce::dontSendNotification);
    brandLabel.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    brandLabel.setColour(juce::Label::textColourId, UiPalette::textPrimary);
    brandLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(brandLabel);

    // 3. Right Status & Actions
    auto monoFontOpts = []() {
        if (auto tf = AppFonts::monoRegular())
            return juce::FontOptions(tf).withHeight(12.0f);
        return juce::FontOptions("JetBrains Mono", 12.0f, juce::Font::plain);
    };

    updateClock();
    clockLabel.setFont(monoFontOpts());
    clockLabel.setMinimumHorizontalScale(1.0f);
    clockLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    clockLabel.setColour(juce::Label::backgroundColourId, UiPalette::bgCard);
    clockLabel.setColour(juce::Label::outlineColourId, UiPalette::borderSubtle);
    clockLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(clockLabel);

    updateMemoryUsage();
    ramLabel.setFont(monoFontOpts());
    ramLabel.setMinimumHorizontalScale(0.9f);
    ramLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    ramLabel.setColour(juce::Label::backgroundColourId, UiPalette::bgCard);
    ramLabel.setColour(juce::Label::outlineColourId, UiPalette::borderSubtle);
    ramLabel.setJustificationType(juce::Justification::centred);
    ramLabel.setMouseCursor(juce::MouseCursor::PointingHandCursor);
    ramLabel.addMouseListener(this, false);
    ramLabel.setTooltip("Consumo de memoria RAM de DiscNativePro en tiempo real (clic para abrir Monitor de Rendimiento)");
    addAndMakeVisible(ramLabel);

    layoutBadge.setIcon(LucideIcons::IconType::ChevronDown, 12.0f);
    layoutBadge.setTooltip(LanguageManager::trUtf8("Selector de vista de cabina", "Booth view selector"));
    layoutBadge.setText("2 Bandejas");
    layoutBadge.setFontSize(11.0f);
    layoutBadge.setCornerRadius(6.0f);
    layoutBadge.setCustomColours(UiPalette::bgCard,
                                UiPalette::textPrimary,
                                UiPalette::deck1Bright,
                                UiPalette::borderStrong);
    layoutBadge.onClick = [this]()
    {
        juce::PopupMenu menu;
        menu.addItem(1, LanguageManager::trUtf8("2 Bandejas", "2 Decks"), true, currentLayoutMode == LayoutMode::TwoDecks);
        menu.addItem(2, LanguageManager::trUtf8("Modo Ondas", "Waves Mode"), true, currentLayoutMode == LayoutMode::Waves);
        menu.addItem(3, "DDJ-200", true, currentLayoutMode == LayoutMode::Ddj200);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(layoutBadge),
                           [this](int result)
        {
            if (result == 0)
                return;
            LayoutMode target = LayoutMode::TwoDecks;
            if (result == 2)      target = LayoutMode::Waves;
            else if (result == 3) target = LayoutMode::Ddj200;

            if (target != currentLayoutMode)
            {
                setLayoutMode(target);
                if (onLayoutModeChanged)
                    onLayoutModeChanged(target);
                else if (onWavesClicked && (target == LayoutMode::Waves || isWavesActive))
                    onWavesClicked();
            }
        });
    };
    addAndMakeVisible(layoutBadge);

    scaleButton.setFontSize(11.0f);
    scaleButton.setCornerRadius(6.0f);
    scaleButton.setCustomColours(UiPalette::bgCard,
                                 UiPalette::textPrimary,
                                 UiPalette::aiVioletBright,
                                 UiPalette::borderStrong);
    scaleButton.onClick = [this]()
    {
        const int cur = UiScale::getPercent();
        juce::PopupMenu menu;
        menu.addItem(100, LanguageManager::trUtf8("100 % (Normal)", "100% (Normal)"), true, cur == 100);
        menu.addItem(115, LanguageManager::trUtf8("115 % (Lectura Fácil)", "115% (Easy Read)"), true, cur == 115);
        menu.addItem(130, LanguageManager::trUtf8("130 % (Lectura Máxima)", "130% (Large Read)"), true, cur == 130);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(scaleButton),
                           [this](int res)
        {
            if (res == 100 || res == 115 || res == 130)
            {
                UiScale::setPercent(res, true);
                applyUiScale();
                if (onUiScaleChanged)
                    onUiScaleChanged(res);
            }
        });
    };
    addAndMakeVisible(scaleButton);

    perfButton.setIcon(LucideIcons::IconType::Activity, 13.0f);
    perfButton.setText("PERF");
    perfButton.setFontSize(10.5f);
    perfButton.setCustomColours(UiPalette::bgCard,
                                UiPalette::textPrimary,
                                UiPalette::textSecondary,
                                UiPalette::borderStrong);
    perfButton.onClick = [this]() { if (onPerfClicked) onPerfClicked(); };
    addAndMakeVisible(perfButton);

    settingsButton.setIcon(LucideIcons::IconType::Settings, 15.0f);
    settingsButton.setCustomColours(UiPalette::bgCard,
                                    UiPalette::textPrimary,
                                    UiPalette::textSecondary,
                                    UiPalette::borderStrong);
    settingsButton.onClick = [this]() { if (onSettingsClicked) onSettingsClicked(); };
    addAndMakeVisible(settingsButton);

    fullscreenButton.setIcon(LucideIcons::IconType::Maximize, 14.0f);
    fullscreenButton.setCustomColours(UiPalette::bgCard,
                                      UiPalette::textPrimary,
                                      UiPalette::textSecondary,
                                      UiPalette::borderStrong);
    fullscreenButton.onClick = [this]() { if (onFullscreenClicked) onFullscreenClicked(); };
    addAndMakeVisible(fullscreenButton);

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();
    applyUiScale();

    startTimer(1000); // 1-second clock timer
}

TopBarComponent::~TopBarComponent()
{
    ramLabel.removeMouseListener(this);
    LanguageManager::getInstance().removeListener(this);
    stopTimer();
}

void TopBarComponent::mouseUp(const juce::MouseEvent& event)
{
    if (event.eventComponent == &ramLabel && event.mouseWasClicked())
    {
        if (onPerfClicked)
            onPerfClicked();
    }
}

void TopBarComponent::languageChanged()
{
    refreshLanguage();
}

void TopBarComponent::refreshLanguage()
{
    ramLabel.setTooltip(LanguageManager::trUtf8("Consumo de memoria RAM de DiscNativePro en tiempo real (clic para Monitor de Rendimiento)",
                                                "Real-time RAM usage of DiscNativePro (click for Performance Monitor)"));
    perfButton.setTooltip(LanguageManager::trUtf8("Abrir Monitor de Rendimiento", "Open Performance Monitor"));
    settingsButton.setTooltip(LanguageManager::trUtf8("Preferencias", "Preferences"));
    fullscreenButton.setTooltip(LanguageManager::trUtf8("Pantalla Completa", "Fullscreen"));
    recButton.setTooltip(LanguageManager::trUtf8("Grabar Sesión (⌘R / Ctrl+R)", "Record Session (⌘R / Ctrl+R)"));
    fxButton.setTooltip(LanguageManager::trUtf8("Panel de Efectos (FX)", "Effects Panel (FX)"));
    layoutBadge.setTooltip(LanguageManager::trUtf8("Cambiar vista de cabina (2 Bandejas / Modo Ondas / DDJ-200)",
                                                   "Switch booth view (2 Decks / Waves Mode / DDJ-200)"));
    scaleButton.setTooltip(LanguageManager::trUtf8("Escala visual de accesibilidad (100% / 115% / 130%)",
                                                   "Visual accessibility scale (100% / 115% / 130%)"));
    layoutBadge.setText(currentLayoutMode == LayoutMode::Ddj200
                            ? "DDJ-200"
                            : LanguageManager::trUtf8(currentLayoutMode == LayoutMode::Waves ? "Modo Ondas" : "2 Bandejas",
                                                      currentLayoutMode == LayoutMode::Waves ? "Waves Mode" : "2 Decks"));
}

void TopBarComponent::setFxActive(bool active)
{
    if (active)
    {
        fxButton.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                  UiPalette::accentBright,
                                  UiPalette::accentBright,
                                  UiPalette::accent.withAlpha(0.6f));
    }
    else
    {
        fxButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                  UiPalette::accentBright,
                                  UiPalette::accentBright,
                                  juce::Colour::fromRGB(45, 50, 65));
    }
}

void TopBarComponent::setSmpActive(bool active)
{
    if (active)
    {
        smpButton.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                   UiPalette::accentBright,
                                   UiPalette::accentBright,
                                   UiPalette::accent.withAlpha(0.6f));
    }
    else
    {
        smpButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                   UiPalette::accentBright,
                                   UiPalette::accentBright,
                                   juce::Colour::fromRGB(45, 50, 65));
    }
}

void TopBarComponent::setWavesActive(bool active)
{
    setLayoutMode(active ? LayoutMode::Waves : LayoutMode::TwoDecks);
}

void TopBarComponent::setLayoutMode(LayoutMode mode)
{
    currentLayoutMode = mode;
    isWavesActive = (mode == LayoutMode::Waves);
    if (mode == LayoutMode::Ddj200)
        layoutBadge.setText("DDJ-200");
    else
        layoutBadge.setText(LanguageManager::trUtf8(isWavesActive ? "Modo Ondas" : "2 Bandejas",
                                                  isWavesActive ? "Waves Mode" : "2 Decks"));

    layoutBadge.setIcon(LucideIcons::IconType::ChevronDown, 12.0f);

    if (mode == LayoutMode::Ddj200)
    {
        layoutBadge.setCustomColours(UiPalette::bgElevated,
                                     UiPalette::textPrimary,
                                     UiPalette::deck1Bright,
                                     UiPalette::deck1.withAlpha(0.75f));
    }
    else
    {
        layoutBadge.setCustomColours(UiPalette::bgCard,
                                     UiPalette::textPrimary,
                                     UiPalette::accentBright,
                                     UiPalette::borderStrong);
    }
}

void TopBarComponent::setRecordingState(bool recording, double elapsedSeconds){
    isRecording = recording;
    currentRecSeconds = elapsedSeconds;

    if (isRecording)
    {
        int mins = (int)elapsedSeconds / 60;
        int secs = (int)elapsedSeconds % 60;
        recButton.setIcon(LucideIcons::IconType::CircleDot, 12.0f);
        recButton.setText(juce::String::formatted("%02d:%02d", mins, secs));
        recButton.setCustomColours(juce::Colour::fromRGB(220, 38, 38),
                                   juce::Colours::white,
                                   juce::Colours::white,
                                   juce::Colour::fromRGB(239, 68, 68));
    }
    else
    {
        recButton.setIcon(LucideIcons::IconType::CircleDot, 12.0f);
        recButton.setText("REC");
        recButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                   juce::Colour::fromRGB(142, 149, 165),
                                   juce::Colour::fromRGB(239, 68, 68),
                                   juce::Colour::fromRGB(45, 50, 65));
    }
}

void TopBarComponent::updateClock()
{
    auto now = juce::Time::getCurrentTime();
    int h = now.getHours();
    int m = now.getMinutes();
    const bool pm = h >= 12;
    if (h == 0) h = 12;
    else if (h > 12) h -= 12;

    timeString = juce::String::formatted("%02d:%02d", h, m) + (pm ? " PM" : " AM");
    clockLabel.setText(timeString, juce::dontSendNotification);
}

double TopBarComponent::getProcessMemoryMB()
{
#if JUCE_MAC
    mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS)
    {
        return static_cast<double>(info.resident_size) / (1024.0 * 1024.0);
    }
#elif JUCE_WINDOWS
    PROCESS_MEMORY_COUNTERS pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
    {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
#elif JUCE_LINUX
    FILE* file = std::fopen("/proc/self/statm", "r");
    if (file != nullptr)
    {
        long pages = 0;
        long resident = 0;
        if (std::fscanf(file, "%ld %ld", &pages, &resident) == 2)
        {
            std::fclose(file);
            long pageSize = sysconf(_SC_PAGESIZE);
            return static_cast<double>(resident * pageSize) / (1024.0 * 1024.0);
        }
        std::fclose(file);
    }
#endif
    return 0.0;
}

void TopBarComponent::updateMemoryUsage()
{
    double memMb = getProcessMemoryMB();
    if (memMb >= 1024.0)
    {
        memoryString = juce::String::formatted("RAM: %.1f GB", memMb / 1024.0);
    }
    else if (memMb > 0.0)
    {
        memoryString = juce::String::formatted("RAM: %d MB", static_cast<int>(std::round(memMb)));
    }
    else
    {
        memoryString = "RAM: --";
    }

    ramLabel.setText(memoryString, juce::dontSendNotification);
}

void TopBarComponent::timerCallback()
{
    updateClock();
    updateMemoryUsage();
}

void TopBarComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    // Dark TopBar background #0f1115
    g.fillAll(juce::Colour::fromRGB(15, 17, 21));

    // Bottom border #20232c
    g.setColour(juce::Colour::fromRGB(32, 35, 44));
    g.drawHorizontalLine(getHeight() - 1, 0.0f, bounds.getWidth());

    // Disc Logo (pure vector LucideIcons::Disc) — ubicado por resized() justo
    // a la izquierda del título, con separación fija (antes era centro-48 px
    // y se pegaba a la «D» de DiscNativePro).
    LucideIcons::draw(g, LucideIcons::IconType::Disc, discLogoBounds,
                      juce::Colour::fromRGB(200, 205, 215), 1.8f);
}

void TopBarComponent::applyUiScale()
{
    const int pct = UiScale::getPercent();
    scaleButton.setText(juce::String(pct) + "%");
    const bool scaledUp = (pct > 100);
    scaleButton.setCustomColours(
        scaledUp ? UiPalette::aiVioletBg : UiPalette::bgCard,
        UiPalette::textPrimary,
        UiPalette::aiVioletBright,
        scaledUp ? UiPalette::aiViolet : UiPalette::borderStrong);
    scaleButton.setBorderWidth(scaledUp ? 1.6f : 1.0f);

    const float btnFs = juce::jlimit(10.5f, 14.0f, UiScale::px(11.0f));
    recButton.setFontSize(btnFs);
    fxButton.setFontSize(btnFs);
    smpButton.setFontSize(btnFs);
    layoutBadge.setFontSize(btnFs);
    scaleButton.setFontSize(btnFs);
    perfButton.setFontSize(juce::jlimit(10.0f, 13.5f, UiScale::px(10.5f)));

    auto monoFont = [](float h) {
        if (auto tf = AppFonts::monoRegular())
            return juce::FontOptions(tf).withHeight(h);
        return juce::FontOptions("JetBrains Mono", h, juce::Font::plain);
    };
    const float statusFs = juce::jlimit(11.0f, 15.0f, UiScale::px(12.0f));
    clockLabel.setFont(monoFont(statusFs));
    ramLabel.setFont(monoFont(statusFs));
    brandLabel.setFont(juce::FontOptions(juce::jlimit(14.0f, 19.0f, UiScale::px(15.0f)), juce::Font::bold));
    resized();
    repaint();
}

void TopBarComponent::resized()
{
    auto area = getLocalBounds().reduced(8, 3);
    const int w = getWidth();
    const bool compactBar = (w <= 1120);

    // Left Buttons (single view selector: REC, FX, SMP, layoutBadge)
    const int recW = juce::jmax(64, UiScale::ipx(compactBar ? 68 : 78));
    const int fxW = juce::jmax(48, UiScale::ipx(compactBar ? 50 : 58));
    const int smpW = juce::jmax(48, UiScale::ipx(compactBar ? 50 : 58));
    const int viewW = juce::jmax(96, UiScale::ipx(compactBar ? 98 : 114));

    recButton.setBounds(area.removeFromLeft(recW).reduced(0, 1));
    area.removeFromLeft(4);
    fxButton.setBounds(area.removeFromLeft(fxW).reduced(0, 1));
    area.removeFromLeft(4);
    smpButton.setBounds(area.removeFromLeft(smpW).reduced(0, 1));
    area.removeFromLeft(4);
    layoutBadge.setBounds(area.removeFromLeft(viewW).reduced(0, 1));

    // Right Buttons & Indicators
    const int iconBtnW = juce::jmax(30, UiScale::ipx(32));
    fullscreenButton.setBounds(area.removeFromRight(iconBtnW).reduced(0, 1));
    area.removeFromRight(4);
    settingsButton.setBounds(area.removeFromRight(iconBtnW).reduced(0, 1));
    area.removeFromRight(4);
    perfButton.setBounds(area.removeFromRight(UiScale::ipx(compactBar ? 56 : 66)).reduced(0, 1));
    area.removeFromRight(5);
    scaleButton.setBounds(area.removeFromRight(UiScale::ipx(52)).reduced(0, 1));
    area.removeFromRight(5);
    clockLabel.setBounds(area.removeFromRight(UiScale::ipx(86)).reduced(0, 2));

    const bool showRam = !compactBar || w >= 1060;
    ramLabel.setVisible(showRam);
    if (showRam)
    {
        area.removeFromRight(5);
        ramLabel.setBounds(area.removeFromRight(UiScale::ipx(compactBar ? 82 : 98)).reduced(0, 2));
    }

    // Centro el conjunto [logo Disc + texto] como una sola unidad
    const float brandFs = juce::jlimit(14.0f, 19.0f, UiScale::px(15.0f));
    juce::Font brandFont(juce::FontOptions(brandFs, juce::Font::bold));
    const float iconSize = juce::jlimit(15.0f, 20.0f, UiScale::px(16.0f));
    constexpr float gap = 4.0f;
    juce::GlyphArrangement brandGlyphs;
    brandGlyphs.addLineOfText(brandFont, brandLabel.getText(), 0.0f, 0.0f);
    float textWidth = brandGlyphs.getBoundingBox(0, -1, true).getWidth();
    float groupWidth = iconSize + gap + textWidth;

    const float leftLimit = static_cast<float>(layoutBadge.getRight() + 10);
    const float rightLimit = static_cast<float>((showRam ? ramLabel.getX() : clockLabel.getX()) - 8);
    const bool showBrand = (rightLimit - leftLimit) >= groupWidth;
    brandLabel.setVisible(showBrand);

    if (showBrand)
    {
        float groupX = static_cast<float>(getWidth()) * 0.5f - groupWidth * 0.5f;
        groupX = juce::jmax(leftLimit, juce::jmin(groupX, rightLimit - groupWidth));
        discLogoBounds = juce::Rectangle<float>(groupX,
                                                static_cast<float>(area.getCentreY()) - iconSize * 0.5f,
                                                iconSize, iconSize);
        brandLabel.setBounds(juce::roundToInt(groupX + iconSize + gap), area.getY(),
                             juce::roundToInt(textWidth) + 4, area.getHeight());
    }
    else
    {
        discLogoBounds = {};
    }
}
