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

TopBarComponent::TopBarComponent()
{
    // 1. Left Action Buttons
    recButton.setIcon(LucideIcons::IconType::CircleDot, 12.0f);
    recButton.setText("REC");
    recButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                               juce::Colour::fromRGB(142, 149, 165),
                               juce::Colour::fromRGB(239, 68, 68),
                               juce::Colour::fromRGB(45, 50, 65));
    recButton.onClick = [this]() { if (onRecClicked) onRecClicked(); };
    addAndMakeVisible(recButton);

    fxButton.setText("FX");
    fxButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                              UiPalette::accentBright,
                              UiPalette::accentBright,
                              juce::Colour::fromRGB(45, 50, 65));
    fxButton.onClick = [this]() { if (onFxClicked) onFxClicked(); };
    addAndMakeVisible(fxButton);

    smpButton.setText("SMP");
    smpButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                               UiPalette::accentBright,
                               UiPalette::accentBright,
                               juce::Colour::fromRGB(45, 50, 65));
    smpButton.onClick = [this]() { if (onSmpClicked) onSmpClicked(); };
    smpButton.setTooltip(LanguageManager::trUtf8("Abrir el panel del Sampler", "Open the Sampler panel"));
    addAndMakeVisible(smpButton);

    ddj200Button.setText("DDJ-200");
    ddj200Button.setFontSize(10.5f);
    ddj200Button.setCornerRadius(6.0f);
    ddj200Button.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                  juce::Colour::fromRGB(205, 212, 224),
                                  juce::Colour::fromRGB(244, 63, 94),
                                  juce::Colour::fromRGB(45, 50, 65));
    ddj200Button.onClick = [this]()
    {
        const LayoutMode target = (currentLayoutMode == LayoutMode::Ddj200)
                                    ? LayoutMode::TwoDecks
                                    : LayoutMode::Ddj200;
        setLayoutMode(target);
        if (onLayoutModeChanged)
            onLayoutModeChanged(target);
    };
    addAndMakeVisible(ddj200Button);

    // 2. Center Brand
    brandLabel.setText("DiscNativePro", juce::dontSendNotification);
    brandLabel.setFont(juce::FontOptions(15.0f, juce::Font::bold));
    brandLabel.setColour(juce::Label::textColourId, juce::Colours::white);
    brandLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(brandLabel);

    // 3. Right Status & Actions
    updateClock();
    clockLabel.setFont(juce::FontOptions("Menlo", 11.0f, juce::Font::plain));
    clockLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(142, 149, 165));
    clockLabel.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(22, 24, 32));
    clockLabel.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(37, 40, 51));
    clockLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(clockLabel);

    updateMemoryUsage();
    ramLabel.setFont(juce::FontOptions("Menlo", 11.0f, juce::Font::plain));
    ramLabel.setColour(juce::Label::textColourId, juce::Colour::fromRGB(142, 149, 165));
    ramLabel.setColour(juce::Label::backgroundColourId, juce::Colour::fromRGB(22, 24, 32));
    ramLabel.setColour(juce::Label::outlineColourId, juce::Colour::fromRGB(37, 40, 51));
    ramLabel.setJustificationType(juce::Justification::centred);
    ramLabel.setMouseCursor(juce::MouseCursor::PointingHandCursor);
    ramLabel.addMouseListener(this, false);
    ramLabel.setTooltip("Consumo de memoria RAM de DiscNativePro en tiempo real (clic para abrir Monitor de Rendimiento)");
    addAndMakeVisible(ramLabel);

    layoutBadge.setIcon(LucideIcons::IconType::CircleDot, 12.0f);
    layoutBadge.setTooltip(LanguageManager::trUtf8("Distribución activa de la interfaz", "Active UI layout"));
    layoutBadge.setText("2 Decks");
    layoutBadge.setFontSize(10.5f);
    layoutBadge.setCornerRadius(6.0f);
    layoutBadge.setCustomColours(juce::Colour::fromRGB(22, 24, 32),
                                UiPalette::accentBright,
                                UiPalette::accentBright,
                                juce::Colour::fromRGB(37, 40, 51));
    layoutBadge.onClick = [this]()
    {
        juce::PopupMenu menu;
        menu.addItem(1, LanguageManager::trUtf8("2 Bandejas", "2 Decks"), true, currentLayoutMode == LayoutMode::TwoDecks);
        menu.addItem(2, LanguageManager::trUtf8("Modo Ondas", "Waves Mode"), true, currentLayoutMode == LayoutMode::Waves);
        menu.addItem(3, "Pioneer DDJ-200", true, currentLayoutMode == LayoutMode::Ddj200);
        menu.showMenuAsync(juce::PopupMenu::Options(),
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

    perfButton.setIcon(LucideIcons::IconType::Activity, 13.0f);
    perfButton.setText("PERF");
    perfButton.setFontSize(10.0f);
    perfButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                juce::Colours::white,
                                juce::Colour::fromRGB(142, 149, 165),
                                juce::Colour::fromRGB(45, 50, 65));
    perfButton.onClick = [this]() { if (onPerfClicked) onPerfClicked(); };
    addAndMakeVisible(perfButton);

    settingsButton.setIcon(LucideIcons::IconType::Settings, 15.0f);
    settingsButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                   juce::Colours::white,
                                   juce::Colour::fromRGB(142, 149, 165),
                                   juce::Colour::fromRGB(45, 50, 65));
    settingsButton.onClick = [this]() { if (onSettingsClicked) onSettingsClicked(); };
    addAndMakeVisible(settingsButton);

    fullscreenButton.setIcon(LucideIcons::IconType::Maximize, 14.0f);
    fullscreenButton.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                     juce::Colours::white,
                                     juce::Colour::fromRGB(142, 149, 165),
                                     juce::Colour::fromRGB(45, 50, 65));
    fullscreenButton.onClick = [this]() { if (onFullscreenClicked) onFullscreenClicked(); };
    addAndMakeVisible(fullscreenButton);

    LanguageManager::getInstance().addListener(this);
    refreshLanguage();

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
    ddj200Button.setTooltip(LanguageManager::trUtf8("Activar / desactivar consola Pioneer DDJ-200", "Toggle Pioneer DDJ-200 console view"));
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

    layoutBadge.setIcon(mode == LayoutMode::TwoDecks ? LucideIcons::IconType::ChevronDown
                                                     : LucideIcons::IconType::CircleDot, 12.0f);

    if (mode == LayoutMode::Ddj200)
    {
        ddj200Button.setCustomColours(juce::Colour::fromRGB(58, 22, 34),
                                      juce::Colour::fromRGB(251, 113, 133),
                                      juce::Colour::fromRGB(251, 113, 133),
                                      juce::Colour::fromRGB(244, 63, 94).withAlpha(0.85f));
    }
    else
    {
        ddj200Button.setCustomColours(juce::Colour::fromRGB(24, 26, 32),
                                      juce::Colour::fromRGB(205, 212, 224),
                                      juce::Colour::fromRGB(244, 63, 94),
                                      juce::Colour::fromRGB(45, 50, 65));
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
    bool pm = h >= 12;
    if (h == 0) h = 12;
    else if (h > 12) h -= 12;

    timeString = juce::String::formatted("%d:%02d %s", h, m, pm ? "PM" : "AM");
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

void TopBarComponent::resized()
{
    auto area = getLocalBounds().reduced(8, 4);

    // Left Buttons
    recButton.setBounds(area.removeFromLeft(78).reduced(0, 2));
    area.removeFromLeft(6);
    fxButton.setBounds(area.removeFromLeft(58).reduced(0, 2));
    area.removeFromLeft(6);
    smpButton.setBounds(area.removeFromLeft(58).reduced(0, 2));

    // P48: el badge/selector de distribución va en el cluster izquierdo para no
    // sobrecargar el lado derecho (donde quedan RAM/reloj/settings/full).
    area.removeFromLeft(6);
    layoutBadge.setBounds(area.removeFromLeft(95).reduced(0, 3));
    area.removeFromLeft(6);
    ddj200Button.setBounds(area.removeFromLeft(74).reduced(0, 3));

    // Right Buttons & Indicators
    fullscreenButton.setBounds(area.removeFromRight(32).reduced(0, 2));
    area.removeFromRight(4);
    settingsButton.setBounds(area.removeFromRight(32).reduced(0, 2));
    area.removeFromRight(4);
    perfButton.setBounds(area.removeFromRight(62).reduced(0, 2));
    area.removeFromRight(6);
    clockLabel.setBounds(area.removeFromRight(80).reduced(0, 3));
    area.removeFromRight(6);
    ramLabel.setBounds(area.removeFromRight(95).reduced(0, 3));

    // Centro el conjunto [logo Disc + texto] como una sola unidad, para que
    // el logo no quede pegado a la «D» de DiscNativePro.
    juce::Font brandFont(juce::FontOptions(15.0f, juce::Font::bold));
    constexpr float iconSize = 16.0f;
    constexpr float gap = 4.0f;
    juce::GlyphArrangement brandGlyphs;
    brandGlyphs.addLineOfText(brandFont, brandLabel.getText(), 0.0f, 0.0f);
    float textWidth = brandGlyphs.getBoundingBox(0, -1, true).getWidth();
    float groupWidth = iconSize + gap + textWidth;
    float groupX = static_cast<float>(getWidth()) * 0.5f - groupWidth * 0.5f;
    groupX = juce::jmax(static_cast<float>(ddj200Button.getRight() + 16),
                        juce::jmin(groupX, static_cast<float>(ramLabel.getX()) - groupWidth));
    discLogoBounds = juce::Rectangle<float>(groupX,
                                            static_cast<float>(area.getCentreY()) - iconSize * 0.5f,
                                            iconSize, iconSize);
    brandLabel.setBounds(juce::roundToInt(groupX + iconSize + gap), area.getY(),
                         juce::roundToInt(textWidth) + 2, area.getHeight());
}
