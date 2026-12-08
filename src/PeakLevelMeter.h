#pragma once
#include "UiTheme.h"
#include "MeterReadout.h"

namespace mic_daw
{
// Display only. Engine-owned history survives UI ticks, silence and reconnection.
class PeakLevelMeter final : public juce::Component
{
public:
    void setLevels(float current, float maximum)
    {
        level = current; held = maximum;
        setTitle("Max " + formatDbfs(held));
        repaint();
    }
    void paint(juce::Graphics& g) override
    {
        auto area = getLocalBounds().toFloat();
        g.setColour(findColour(themeTextColourId));
        g.setFont(juce::Font(juce::FontOptions(11.0f)));
        g.drawText(getTitle(), area.removeFromTop(14), juce::Justification::centredLeft);
        auto bar = area.reduced(0, 2);
        g.setColour(findColour(themeMeterBackgroundColourId)); g.fillRoundedRectangle(bar, 3);
        const auto fraction = [](float peak)
        { return juce::jlimit(0.0f, 1.0f, (juce::Decibels::gainToDecibels(peak, -60.0f) + 60) / 60); };
        auto filled = bar; filled.setWidth(bar.getWidth() * fraction(level));
        g.setColour(juce::Colour(level >= 1 ? 0xffe23b3b : level > 0.7f ? 0xffd69a12 : 0xff219c62));
        g.fillRoundedRectangle(filled, 3);
        if (held > 0 && bar.getWidth() >= 2)
        {
            const float x = juce::jlimit(bar.getX() + 1, bar.getRight() - 1,
                                        bar.getX() + bar.getWidth() * fraction(held));
            g.setColour(findColour(themePeakHoldColourId));
            g.drawLine(x, bar.getY() - 1, x, bar.getBottom() + 1, 2);
        }
    }
private:
    float level = 0, held = 0;
};
}
