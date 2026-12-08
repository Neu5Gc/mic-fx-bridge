#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

namespace mic_daw
{
enum ThemeColourIds
{
    themeBackgroundColourId = 0x2100000,
    themePanelColourId,
    themeOutlineColourId,
    themeMeterBackgroundColourId,
    themePeakHoldColourId,
    themeTextColourId,
    themeMutedTextColourId,
    themeInactiveColourId,
    themeWarningColourId,
    themeSuccessColourId,
    themeSelectionColourId
};

enum class UiTheme { dark, light };
inline UiTheme readUiTheme(const juce::StringPairArray& values)
{
    return values["uiTheme"] == "light" ? UiTheme::light : UiTheme::dark;
}
inline void writeUiTheme(juce::StringPairArray& values, UiTheme theme)
{
    values.set("uiTheme", theme == UiTheme::light ? "light" : "dark");
}

inline void applyUiTheme(juce::LookAndFeel_V4& look, UiTheme theme)
{
    const bool light = theme == UiTheme::light;
    look.setColourScheme(light ? juce::LookAndFeel_V4::getLightColourScheme()
                               : juce::LookAndFeel_V4::getDarkColourScheme());
    const auto background = juce::Colour(light ? 0xffedf1f6 : 0xff0c131e);
    const auto panel = juce::Colour(light ? 0xffffffff : 0xff111c2a);
    const auto field = juce::Colour(light ? 0xfff4f6fa : 0xff1b2839);
    const auto outline = juce::Colour(light ? 0xff94a4b8 : 0xff52647b);
    const auto text = juce::Colour(light ? 0xff182a41 : 0xffedf3fc);
    const auto muted = juce::Colour(light ? 0xff4d6078 : 0xffaabbd0);
    const auto accent = juce::Colour(light ? 0xff126da6 : 0xff57c4ef);
    look.setColour(themeBackgroundColourId, background);
    look.setColour(themePanelColourId, panel);
    look.setColour(themeOutlineColourId, outline);
    look.setColour(themeMeterBackgroundColourId, juce::Colour(light ? 0xffd6e0eb : 0xff060c15));
    look.setColour(themePeakHoldColourId, juce::Colour(light ? 0xff8b4b00 : 0xffffcf66));
    look.setColour(themeTextColourId, text);
    look.setColour(themeMutedTextColourId, muted);
    look.setColour(themeInactiveColourId, juce::Colour(light ? 0xffdce3ec : 0xff0d1520));
    look.setColour(themeWarningColourId, juce::Colour(light ? 0xffa34100 : 0xffffb36c));
    look.setColour(themeSuccessColourId, juce::Colour(light ? 0xff14683f : 0xff95d7b2));
    look.setColour(themeSelectionColourId, juce::Colour(light ? 0xffcee7fc : 0xff284a72));
    look.setColour(juce::ResizableWindow::backgroundColourId, background);
    look.setColour(juce::Label::textColourId, text);
    look.setColour(juce::ComboBox::backgroundColourId, field);
    look.setColour(juce::ComboBox::outlineColourId, outline);
    look.setColour(juce::ComboBox::textColourId, text);
    look.setColour(juce::ComboBox::arrowColourId, text);
    look.setColour(juce::TextButton::buttonColourId, juce::Colour(light ? 0xffe2e9f3 : 0xff2c3c52));
    look.setColour(juce::TextButton::buttonOnColourId, accent);
    look.setColour(juce::TextButton::textColourOffId, text);
    look.setColour(juce::TextButton::textColourOnId, text);
    look.setColour(juce::ToggleButton::textColourId, text);
    look.setColour(juce::ToggleButton::tickColourId, text);
    look.setColour(juce::ToggleButton::tickDisabledColourId, muted);
    look.setColour(juce::GroupComponent::outlineColourId, outline);
    look.setColour(juce::GroupComponent::textColourId, muted);
    look.setColour(juce::Slider::backgroundColourId, juce::Colour(light ? 0xffb5c3d4 : 0xff66788d));
    look.setColour(juce::Slider::trackColourId, accent);
    look.setColour(juce::Slider::thumbColourId, accent);
    look.setColour(juce::Slider::textBoxTextColourId, text);
    look.setColour(juce::Slider::textBoxBackgroundColourId, field);
    look.setColour(juce::Slider::textBoxOutlineColourId, outline);
    look.setColour(juce::TextEditor::backgroundColourId, field);
    look.setColour(juce::TextEditor::textColourId, text);
    look.setColour(juce::TextEditor::outlineColourId, outline);
    look.setColour(juce::TextEditor::focusedOutlineColourId, accent);
    look.setColour(juce::TextEditor::highlightColourId, look.findColour(themeSelectionColourId));
    look.setColour(juce::TextEditor::highlightedTextColourId, text);
    look.setColour(juce::ListBox::backgroundColourId, panel);
    look.setColour(juce::ListBox::outlineColourId, outline);
    look.setColour(juce::ListBox::textColourId, text);
    look.setColour(juce::PopupMenu::backgroundColourId, panel);
    look.setColour(juce::PopupMenu::textColourId, text);
    look.setColour(juce::PopupMenu::highlightedBackgroundColourId, look.findColour(themeSelectionColourId));
    look.setColour(juce::PopupMenu::highlightedTextColourId, text);
    look.setColour(juce::AlertWindow::backgroundColourId, panel);
    look.setColour(juce::AlertWindow::textColourId, text);
    look.setColour(juce::AlertWindow::outlineColourId, outline);
    look.setColour(juce::ScrollBar::thumbColourId, accent);
    look.setColour(juce::TooltipWindow::backgroundColourId, panel);
    look.setColour(juce::TooltipWindow::textColourId, text);
    look.setColour(juce::TooltipWindow::outlineColourId, outline);
}
} // namespace mic_daw
