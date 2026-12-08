#pragma once

#include "UiText.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

namespace mic_daw
{
// Selection values are persisted by AudioPreferences: 0 auto, 1..256 mono,
// 257..511 adjacent stereo. ComboBox IDs are selection + 1 (zero means empty).
class OutputChannelSelector final : public juce::ComboBox
{
public:
    OutputChannelSelector()
    {
        setTooltip(uiText("Output channels. Stereo sends L/R; mono averages L/R."));
        onChange = [this]
        {
            const auto selection = getSelectedId() - 1;
            renderedSelection = -1;
            if (selection >= 0 && onSelectionChanged)
                onSelectionChanged(selection);
        };
    }

    void refresh(const juce::StringArray& names, int selection, bool enabled)
    {
        setEnabled(enabled);
        if (isPopupActive() || (renderedNames == names && renderedSelection == selection))
            return;
        clear(juce::dontSendNotification);
        addItem(uiText("Auto"), 1);
        const auto count = juce::jmin(256, names.size());
        const auto channelName = [&](int index)
        {
            return names[index].isNotEmpty() ? names[index] : "Output " + juce::String(index + 1);
        };
        if (count >= 2)
        {
            addSectionHeading(uiText("Stereo"));
            for (int first = 0; first + 1 < count; ++first)
                addItem(juce::String(first + 1) + "/" + juce::String(first + 2) + " (Stereo)", 258 + first);
        }
        if (count > 0)
        {
            addSectionHeading(uiText("Mono"));
            for (int channel = 0; channel < count; ++channel)
                addItem(juce::String(channel + 1) + " (Mono)", channel + 2);
        }
        if (indexOfItemId(selection + 1) < 0)
        {
            const auto destination = selection >= 257
                ? juce::String(selection - 256) + "/" + juce::String(selection - 255) + " (Stereo)"
                : juce::String(selection) + " (Mono)";
            addItem(destination + (names.isEmpty() ? " (saved; device closed)" : " (unavailable)"), selection + 1);
        }
        setSelectedId(selection + 1, juce::dontSendNotification);
        juce::String physical;
        const int first = selection >= 257 ? selection - 257 : selection > 0 ? selection - 1 : 0;
        if (juce::isPositiveAndBelow(first, count))
        {
            physical = channelName(first);
            if ((selection == 0 || selection >= 257) && first + 1 < count)
                physical += " / " + channelName(first + 1);
        }
        setTooltip("Output channels. Stereo sends L/R; mono averages L/R."
            + (physical.isNotEmpty() ? "\n" + physical : juce::String{}));
        renderedNames = names;
        renderedSelection = selection;
    }

    std::function<void(int)> onSelectionChanged;

private:
    juce::StringArray renderedNames;
    int renderedSelection = -1;
};
} // namespace mic_daw
