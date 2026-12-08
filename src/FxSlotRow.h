#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "UiText.h"
#include <array>
#include <functional>

namespace mic_daw
{
struct FxSlotState
{
    juce::String name, path, formatName, restoreError;
    bool available = false, bypassed = false, active = true;
    int reportedLatencySamples = 0, effectiveLatencySamples = 0;
};

class FxSlotRow final : public juce::Component
{
public:
    static constexpr int maxSlots = 8;
    explicit FxSlotRow(int slotIndexToUse);

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    void lookAndFeelChanged() override;
    void update(const FxSlotState* snapshot,
                int pluginCount,
                bool controlsEnabled);

    std::function<void(int)> onLoad;
    std::function<void(int)> onEdit;
    std::function<void(int)> onRemove;
    std::function<void(int, int)> onMove;
    std::function<void(int, bool)> onBypass;
    std::function<void(int, bool)> onActive;

private:
    const int slotIndex;
    juce::Label numberLabel;
    juce::Label nameLabel;
    juce::TextButton loadButton;
    juce::ComboBox activeMenu;
    juce::ToggleButton bypassButton { "Bypass" };
    juce::TextButton editorButton { mic_daw::uiText(u8"편집", "Edit") };
    juce::TextButton moveUpButton { juce::CharPointer_UTF8("\xe2\x86\x91") };
    juce::TextButton moveDownButton { juce::CharPointer_UTF8("\xe2\x86\x93") };
    juce::TextButton removeButton { mic_daw::uiText(u8"삭제", "Remove") };
    bool occupied = false;
    bool active = true;
    bool available = false, bypassed = false;
    int renderedActiveId = -1;
};

} // namespace mic_daw
