#include "FxPanelComponent.h"
#include "../audio/AudioEngine.h"
#include "../services/LanguageManager.h"
#include "UiPalette.h"

FxPanelComponent::FxPanelComponent(DjMixer& djMixer)
    : mixer(djMixer),
      slot1_1(djMixer.getFxChain(0).getSlot(0)),
      slot1_2(djMixer.getFxChain(0).getSlot(1)),
      slot1_3(djMixer.getFxChain(0).getSlot(2)),
      slot2_1(djMixer.getFxChain(1).getSlot(0)),
      slot2_2(djMixer.getFxChain(1).getSlot(1)),
      slot2_3(djMixer.getFxChain(1).getSlot(2))
{
    // 1. Deck 1 FX slots (slot 1 principal visible siempre; 2 y 3 bajo demanda con "+ FX")
    addAndMakeVisible(slot1_1);
    addChildComponent(slot1_2);
    addChildComponent(slot1_3);

    // 2. Center FX Mode Controls
    fxTitleLabel.setText("FX", juce::dontSendNotification);
    fxTitleLabel.setFont(juce::FontOptions(12.5f, juce::Font::bold));
    fxTitleLabel.setColour(juce::Label::textColourId, UiPalette::textSecondary);
    fxTitleLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(fxTitleLabel);

    manualBtn.setText("MANUAL");
    manualBtn.setFontSize(8.5f);
    manualBtn.setTooltip(LanguageManager::trUtf8("Modo manual: control de los efectos con precisión", "Manual mode: precise FX control"));
    manualBtn.setCornerRadius(3.0f);
    manualBtn.onClick = [this]() {
        isInstantMode = false;
        updateModeButtons();
    };
    addAndMakeVisible(manualBtn);

    instantBtn.setText("INSTANT");
    instantBtn.setFontSize(8.5f);
    instantBtn.setTooltip(LanguageManager::trUtf8("Modo instantáneo: control de los efectos con un clic", "Instant mode: one-click FX control"));
    instantBtn.setCornerRadius(3.0f);
    instantBtn.onClick = [this]() {
        isInstantMode = true;
        updateModeButtons();
    };
    addAndMakeVisible(instantBtn);

    expandBtn.setText("+ FX");
    expandBtn.setFontSize(9.5f);
    expandBtn.setCornerRadius(3.5f);
    expandBtn.setTooltip(LanguageManager::trUtf8("Desplegar u ocultar slots extra de FX", "Expand or collapse extra FX slots"));
    expandBtn.onClick = [this]() {
        expanded = !expanded;
        updateExpandState();
        if (onExpandedChanged)
            onExpandedChanged();
    };
    addAndMakeVisible(expandBtn);

    updateModeButtons();
    updateExpandState();

    // 3. Deck 2 FX slots
    addAndMakeVisible(slot2_1);
    addChildComponent(slot2_2);
    addChildComponent(slot2_3);

    // F9: cada slot avisa al panel para persistir su macro de filtro.
    for (auto* slotComponent : { &slot1_1, &slot1_2, &slot1_3, &slot2_1, &slot2_2, &slot2_3 })
        slotComponent->onMacroChanged = [this]() { saveMacroSettings(); };
    applyMacroSettings();
}

void FxPanelComponent::applyMacroSettings()
{
    auto file = AudioEngine::getSettingsFile();
    if (file.existsAsFile())
    {
        const auto json = juce::JSON::parse(file);
        if (json.isObject())
        {
            if (auto* entries = json.getDynamicObject()->getProperty("fxMacro").getArray())
            {
                int index = 0;
                for (int deck = 0; deck < 2; ++deck)
                {
                    for (int i = 0; i < DeckFxChain::numSlots && index < entries->size(); ++i, ++index)
                    {
                        auto* obj = (*entries)[index].getDynamicObject();
                        if (obj == nullptr)
                            continue;
                        auto& slot = mixer.getFxChain(deck).getSlot(i);
                        if (obj->hasProperty("modSource"))
                            slot.modSource.store((int) obj->getProperty("modSource") == 0 ? 0 : -1);
                        if (obj->hasProperty("modDepth"))
                            slot.modDepth.store(juce::jlimit(0.0f, 1.0f,
                                                             (float) (double) obj->getProperty("modDepth")));
                        if (obj->hasProperty("modTarget"))
                            slot.modTarget.store((int) obj->getProperty("modTarget") == 1 ? 1 : 0);
                    }
                }
            }
        }
    }

    for (auto* slotComponent : { &slot1_1, &slot1_2, &slot1_3, &slot2_1, &slot2_2, &slot2_3 })
        slotComponent->updateUiFromSlot();
}

void FxPanelComponent::saveMacroSettings()
{
    auto file = AudioEngine::getSettingsFile();
    juce::var json;
    if (file.existsAsFile())
        json = juce::JSON::parse(file);
    if (! json.isObject())
        json = juce::var(new juce::DynamicObject());

    juce::Array<juce::var> entries;
    for (int deck = 0; deck < 2; ++deck)
    {
        auto& chain = mixer.getFxChain(deck);
        for (int i = 0; i < DeckFxChain::numSlots; ++i)
        {
            const auto& slot = chain.getSlot(i);
            auto* entry = new juce::DynamicObject();
            entry->setProperty("modSource", slot.modSource.load());
            entry->setProperty("modDepth", (double) slot.modDepth.load());
            entry->setProperty("modTarget", slot.modTarget.load());
            entries.add(juce::var(entry));
        }
    }

    json.getDynamicObject()->setProperty("fxMacro", entries);
    file.replaceWithText(juce::JSON::toString(json, true));
}

void FxPanelComponent::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();

    // Outer container background
    g.setColour(juce::Colour::fromRGB(12, 14, 19));
    g.fillRoundedRectangle(bounds, 3.0f);

    // Outline
    g.setColour(juce::Colour::fromRGB(26, 30, 42));
    g.drawRoundedRectangle(bounds, 3.0f, 1.0f);
}

void FxPanelComponent::updateExpandState()
{
    slot1_2.setVisible(expanded);
    slot1_3.setVisible(expanded);
    slot2_2.setVisible(expanded);
    slot2_3.setVisible(expanded);

    expandBtn.setText(expanded ? "- FX" : "+ FX");
    expandBtn.setCustomColours(
        expanded ? UiPalette::bgElevated : UiPalette::bgCard,
        expanded ? UiPalette::textPrimary : UiPalette::accentBright,
        UiPalette::accentBright,
        expanded ? UiPalette::accent : UiPalette::borderStrong);
    resized();
}

void FxPanelComponent::resized()
{
    auto area = getLocalBounds().reduced(6, 4);

    const int centerWidth = 104;
    const int deckAreaWidth = std::max(100, (area.getWidth() - centerWidth - 16) / 2);

    auto leftArea = area.removeFromLeft(deckAreaWidth);
    auto rightArea = area.removeFromRight(deckAreaWidth);

    if (!expanded)
    {
        // Vista limpia: 1 barra espaciosa por deck
        slot1_1.setBounds(leftArea);
        slot2_1.setBounds(rightArea);
    }
    else
    {
        // Vista expandida: fila superior = slot 1 principal; fila inferior = slots 2 y 3
        const int rowGap = 4;
        const int topH = (leftArea.getHeight() - rowGap) / 2;
        slot1_1.setBounds(leftArea.removeFromTop(topH));
        leftArea.removeFromTop(rowGap);
        const int subW1 = (leftArea.getWidth() - 4) / 2;
        slot1_2.setBounds(leftArea.removeFromLeft(subW1));
        leftArea.removeFromLeft(4);
        slot1_3.setBounds(leftArea);

        slot2_1.setBounds(rightArea.removeFromTop(topH));
        rightArea.removeFromTop(rowGap);
        const int subW2 = (rightArea.getWidth() - 4) / 2;
        slot2_2.setBounds(rightArea.removeFromLeft(subW2));
        rightArea.removeFromLeft(4);
        slot2_3.setBounds(rightArea);
    }

    // Center Group
    area.reduce(4, 0);
    auto topRow = area.removeFromTop(20);
    fxTitleLabel.setBounds(topRow.removeFromLeft(34));
    topRow.removeFromLeft(4);
    expandBtn.setBounds(topRow.reduced(0, 1));

    area.removeFromTop(3);
    auto modeArea = area.removeFromTop(18);
    manualBtn.setBounds(modeArea.removeFromLeft(modeArea.getWidth() / 2 - 1));
    instantBtn.setBounds(modeArea.removeFromRight(modeArea.getWidth()));
}

void FxPanelComponent::updateModeButtons()
{
    if (!isInstantMode)
    {
        manualBtn.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                  UiPalette::accentBright,
                                  juce::Colours::transparentBlack,
                                  UiPalette::accent.withAlpha(0.5f));
        instantBtn.setCustomColours(juce::Colour::fromRGB(18, 20, 28),
                                   juce::Colour::fromRGB(100, 116, 139),
                                   juce::Colours::transparentBlack,
                                   juce::Colours::transparentBlack);
    }
    else
    {
        manualBtn.setCustomColours(juce::Colour::fromRGB(18, 20, 28),
                                   juce::Colour::fromRGB(100, 116, 139),
                                   juce::Colours::transparentBlack,
                                   juce::Colours::transparentBlack);
        instantBtn.setCustomColours(juce::Colour::fromRGB(30, 41, 59),
                                   UiPalette::accentBright,
                                   juce::Colours::transparentBlack,
                                   UiPalette::accent.withAlpha(0.5f));
    }
}
