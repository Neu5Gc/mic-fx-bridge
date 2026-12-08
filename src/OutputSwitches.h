#pragma once

#include "UiLayout.h"
#include "UiText.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <array>

namespace mic_daw
{
class OutputSwitches final : public juce::Component
{
public:
    OutputSwitches()
    {
        for (int i = 0; i < 4; ++i)
        {
            auto& button = buttons[static_cast<std::size_t>(i)];
            addAndMakeVisible(button);
            button.setButtonText("Output " + juce::String(i + 1));
            button.setComponentID(i == 0 ? "main-output" : i == 1 ? "second-output" : "output-" + juce::String(i + 1));
            button.setTooltip(uiText("On sends sound to this output. Off silences only this output; input capture and FX keep running."));
            button.onClick = [this, i]
            {
                const bool enabled = buttons[static_cast<std::size_t>(i)].getToggleState();
                if (onOutput) onOutput(i, enabled);
                if (i == 0 && onMain) onMain(enabled);
                if (i == 1 && onSecond) onSecond(enabled);
            };
        }
        setSize(standardButtonWidth * 4 + 24, standardButtonHeight);
    }
    void refresh(bool mainEnabled, bool secondEnabled, bool controlsEnabled)
    {
        refresh({mainEnabled, secondEnabled, false, false}, controlsEnabled);
    }
    void refresh(const std::array<bool, 4>& enabled, bool controlsEnabled)
    {
        for (std::size_t i = 0; i < buttons.size(); ++i)
            buttons[i].setToggleState(enabled[i], juce::dontSendNotification);
        setEnabled(controlsEnabled);
    }
    void resized() override
    {
        auto row = getLocalBounds();
        for (auto& button : buttons)
        {
            button.setBounds(row.removeFromLeft(standardButtonWidth).withHeight(standardButtonHeight));
            row.removeFromLeft(8);
        }
    }
    std::function<void(bool)> onMain, onSecond;
    std::function<void(int, bool)> onOutput;
private:
    std::array<juce::ToggleButton, 4> buttons;
};
}
