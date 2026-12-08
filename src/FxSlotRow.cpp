#include "FxSlotRow.h"
#include "UiText.h"
#include "UiTheme.h"

namespace mic_daw
{
FxSlotRow::FxSlotRow(int slotIndexToUse)
    : slotIndex(slotIndexToUse),
      loadButton(mic_daw::uiText(u8"추가", "Add"))
{
    numberLabel.setText("#" + juce::String(slotIndex + 1), juce::dontSendNotification);
    numberLabel.setJustificationType(juce::Justification::centred);

    nameLabel.setJustificationType(juce::Justification::centredLeft);
    nameLabel.setFont(juce::Font(juce::FontOptions(13.5f)));

    loadButton.setTooltip(mic_daw::uiText(
        u8"이 슬롯에 플러그인을 추가하거나 교체합니다.",
        "Add or replace the plugin in this slot."));
    activeMenu.setComponentID("active");
    bypassButton.setComponentID("bypass");
    editorButton.setComponentID("editor");
    nameLabel.setComponentID("name");
    activeMenu.addItem(mic_daw::uiText("Active"), 1);
    activeMenu.addItem(mic_daw::uiText("Inactive"), 2);
    activeMenu.setTooltip(mic_daw::uiText("Inactive skips this plugin's audio processing and latency, keeping its settings."));
    bypassButton.setTooltip(mic_daw::uiText("Use the plugin's bypass. It may retain latency and processing load. Use Inactive to skip it entirely."));
    editorButton.setTooltip(mic_daw::uiText(
        u8"플러그인 편집기를 엽니다.",
        "Open the plugin editor."));
    moveUpButton.setTooltip(mic_daw::uiText(
        u8"한 단계 위로 이동합니다.",
        "Move up one position."));
    moveDownButton.setTooltip(mic_daw::uiText(
        u8"한 단계 아래로 이동합니다.",
        "Move down one position."));
    removeButton.setTooltip(mic_daw::uiText(
        u8"체인에서 제거합니다.",
        "Remove this plugin from the chain."));

    const std::array<juce::Component*, 9> components {
        &numberLabel, &nameLabel, &loadButton, &bypassButton,
        &editorButton, &moveUpButton, &moveDownButton, &removeButton, &activeMenu
    };

    for (auto* component : components)
        addAndMakeVisible(component);

    loadButton.onClick = [this]
    {
        if (onLoad)
            onLoad(slotIndex);
    };
    editorButton.onClick = [this]
    {
        if (onEdit)
            onEdit(slotIndex);
    };
    removeButton.onClick = [this]
    {
        if (onRemove)
            onRemove(slotIndex);
    };
    moveUpButton.onClick = [this]
    {
        if (onMove)
            onMove(slotIndex, slotIndex - 1);
    };
    moveDownButton.onClick = [this]
    {
        if (onMove)
            onMove(slotIndex, slotIndex + 1);
    };
    bypassButton.onClick = [this]
    {
        if (onBypass)
            onBypass(slotIndex, bypassButton.getToggleState());
    };
    activeMenu.onChange = [this]
    {
        const auto id = activeMenu.getSelectedId();
        renderedActiveId = -1;
        if (onActive && (id == 1 || id == 2))
            onActive(slotIndex, id == 1);
    };
}

void FxSlotRow::paint(juce::Graphics& graphics)
{
    const auto bounds = getLocalBounds().toFloat();
    graphics.setColour(findColour(occupied && active ? themePanelColourId : themeInactiveColourId));
    graphics.fillRoundedRectangle(bounds, 4.0f);
    graphics.setColour(findColour(themeOutlineColourId));
    graphics.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);
}

void FxSlotRow::lookAndFeelChanged()
{
    numberLabel.setColour(juce::Label::textColourId, findColour(themeMutedTextColourId));
    nameLabel.setColour(juce::Label::textColourId, findColour(
        occupied && !available ? themeWarningColourId
        : !occupied || bypassed || !active ? themeMutedTextColourId : themeTextColourId));
    repaint();
}

void FxSlotRow::resized()
{
    auto area = getLocalBounds().reduced(6, 2);
    numberLabel.setBounds(area.removeFromLeft(30));
    area.removeFromLeft(4);

    removeButton.setBounds(area.removeFromRight(50));
    area.removeFromRight(4);
    moveDownButton.setBounds(area.removeFromRight(32));
    area.removeFromRight(4);
    moveUpButton.setBounds(area.removeFromRight(32));
    area.removeFromRight(4);
    editorButton.setBounds(area.removeFromRight(54));
    area.removeFromRight(4);
    bypassButton.setBounds(area.removeFromRight(76));
    area.removeFromRight(4);
    activeMenu.setBounds(area.removeFromRight(96));
    area.removeFromRight(4);
    loadButton.setBounds(area.removeFromRight(64));
    area.removeFromRight(8);
    nameLabel.setBounds(area);
}

void FxSlotRow::update(const FxSlotState* snapshot,
                                      int pluginCount,
                                      bool controlsEnabled)
{
    occupied = snapshot != nullptr;
    active = snapshot == nullptr || snapshot->active;
    available = snapshot != nullptr && snapshot->available;
    bypassed = snapshot != nullptr && snapshot->bypassed;
    setAlpha(occupied && !active ? 0.5f : 1.0f);
    // The menu notification is asynchronous. Preserve a pending user selection
    // when a timer refresh sees the same model value as the preceding refresh.
    const auto activeId = occupied ? (active ? 1 : 2) : 0;
    if (activeId != renderedActiveId && !activeMenu.isPopupActive())
    {
        activeMenu.setSelectedId(activeId, juce::dontSendNotification);
        renderedActiveId = activeId;
    }

    if (snapshot != nullptr)
    {
        auto description = snapshot->name;
        if (snapshot->formatName.isNotEmpty())
            description += juce::String(u8"  ·  ") + snapshot->formatName;
        if (!snapshot->available)
            description += mic_daw::uiText(u8"  ·  복원 대기", "  |  Waiting to restore");
        if (snapshot->available)
            description += juce::String(u8"  ·  ") + juce::String(snapshot->effectiveLatencySamples) + " samples";
        if (!active)
            description += mic_daw::uiText("  |  Inactive");

        nameLabel.setText(description, juce::dontSendNotification);
        nameLabel.setTooltip(snapshot->restoreError.isNotEmpty()
                                 ? snapshot->path + "\n" + snapshot->restoreError
                                 : snapshot->path);
        loadButton.setButtonText(mic_daw::uiText(u8"교체", "Replace"));
        bypassButton.setToggleState(snapshot->bypassed, juce::dontSendNotification);
    }
    else
    {
        nameLabel.setText(mic_daw::uiText(u8"비어 있음", "Empty"), juce::dontSendNotification);
        nameLabel.setTooltip({});
        loadButton.setButtonText(mic_daw::uiText(u8"추가", "Add"));
        bypassButton.setToggleState(false, juce::dontSendNotification);
    }

    const auto canAddHere = slotIndex == pluginCount
                            && pluginCount < maxSlots;
    loadButton.setEnabled(controlsEnabled && (occupied || canAddHere));
    activeMenu.setEnabled(controlsEnabled && occupied);
    bypassButton.setEnabled(controlsEnabled && available && active);
    editorButton.setEnabled(controlsEnabled && available);
    removeButton.setEnabled(controlsEnabled && occupied);
    moveUpButton.setEnabled(controlsEnabled && occupied && slotIndex > 0);
    moveDownButton.setEnabled(controlsEnabled && occupied && slotIndex + 1 < pluginCount);
    lookAndFeelChanged();
}

//==============================================================================
} // namespace mic_daw
