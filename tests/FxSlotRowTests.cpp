#include "FxSlotRow.h"
#include "UiTheme.h"
#include <cmath>
#include <iostream>

void testOutputChannelSelector(const std::function<void(bool, const char*)>& expect);
void testSecondaryOutputPanel(const std::function<void(bool, const char*)>& expect);

namespace
{
struct Canvas : juce::Component
{
    void paint(juce::Graphics& graphics) override { graphics.fillAll(juce::Colour(0xff0c1119)); }
};
}

int main()
{
    const juce::ScopedJuceInitialiser_GUI gui;
    int checks = 0, failures = 0;
    const auto expect = [&](bool value, const char* message)
    {
        ++checks;
        if (!value) { ++failures; std::cerr << message << '\n'; }
    };
    testOutputChannelSelector(expect);
    testSecondaryOutputPanel(expect);
    mic_daw::FxSlotRow row(0);
    row.setBounds(0, 0, 960, 34);
    mic_daw::FxSlotState state { "Example limiter", "C:/Example.vst3", "VST3", {}, true, false, true, 720, 720 };
    auto* menu = dynamic_cast<juce::ComboBox*>(row.findChildWithID("active"));
    auto* bypass = dynamic_cast<juce::ToggleButton*>(row.findChildWithID("bypass"));
    auto* editor = row.findChildWithID("editor");
    auto* name = dynamic_cast<juce::Label*>(row.findChildWithID("name"));
    expect(menu != nullptr && bypass != nullptr && editor != nullptr && name != nullptr, "Required row controls exist");
    if (failures != 0) return 1;
    row.update(&state, 1, true);
    expect(menu->isEnabled() && menu->getSelectedId() == 1 && row.getAlpha() == 1.0f, "Loaded slot defaults visibly active");
    expect(bypass->isEnabled() && name->getText().contains("720 samples"), "Active slot retains bypass and reported delay");
    int activationCalls = 0;
    row.onActive = [&](int index, bool active)
    {
        ++activationCalls;
        expect(index == 0, "Activation command addresses correct slot");
        state.active = active;
        state.effectiveLatencySamples = active ? 720 : 0;
        row.update(&state, 1, true);
    };
    menu->setSelectedId(2, juce::sendNotificationAsync);
    row.update(&state, 1, true); // timer runs before the queued user command
    expect(menu->getSelectedId() == 2, "Timer does not overwrite pending inactive selection");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    // JUCE stores alpha in 8 bits; 0.5 becomes 128/255, not exact float 0.5.
    expect(activationCalls == 1 && !state.active
        && std::abs(row.getAlpha() - 0.5f) <= 0.5f / 255.0f + 0.000001f,
        "User command darkens the whole inactive row");
    expect(menu->isEnabled() && !bypass->isEnabled() && editor->isEnabled(), "Inactive row can reactivate/edit but cannot bypass");
    expect(name->getText().contains("0 samples") && name->getText().contains("Inactive"), "Inactive slot explicitly shows zero effective delay");
    menu->setSelectedId(1, juce::sendNotificationAsync);
    row.update(&state, 1, true);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(activationCalls == 2 && state.active && row.getAlpha() == 1.0f, "Inactive menu can restore active appearance");

    // A failed engine reactivation leaves the old model; restore menu rather
    // than displaying the rejected selection forever.
    state.active = false;
    state.effectiveLatencySamples = 0;
    state.bypassed = true;
    row.update(&state, 1, true);
    row.onActive = [&](int, bool) { row.update(&state, 1, true); };
    menu->setSelectedId(1, juce::sendNotificationAsync);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(menu->getSelectedId() == 2 && bypass->getToggleState(), "Failed activation reverts menu and retains stored bypass");
    row.update(&state, 1, false);
    expect(!menu->isEnabled() && !editor->isEnabled(), "Persistence/busy guard disables actions");
    state.available = false;
    row.update(&state, 1, true);
    expect(menu->isEnabled() && !editor->isEnabled(), "Missing plugin retains editable activation preference");
    row.update(nullptr, 0, true);
    expect(!menu->isEnabled() && menu->getSelectedId() == 0 && row.getAlpha() == 1.0f, "Empty slots have no activation command");

    juce::LookAndFeel_V4 theme;
    mic_daw::applyUiTheme(theme, mic_daw::UiTheme::dark);
    theme.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff192230));
    theme.setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff354258));
    theme.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff27364a));
    theme.setColour(juce::ToggleButton::textColourId, juce::Colour(0xffe8edf5));
    Canvas canvas;
    canvas.setLookAndFeel(&theme);
    canvas.setSize(980, 132);
    mic_daw::FxSlotRow activeRow(0), inactiveRow(1), bypassRow(2);
    mic_daw::FxSlotState visible { "Example limiter", "C:/Example.vst3", "VST3", {}, true, false, true, 720, 720 };
    int top = 8;
    for (auto* example : { &activeRow, &inactiveRow, &bypassRow })
    {
        canvas.addAndMakeVisible(example);
        example->setBounds(10, top, 960, 34);
        top += 40;
    }
    activeRow.update(&visible, 3, true);
    visible.active = false; visible.effectiveLatencySamples = 0;
    inactiveRow.update(&visible, 3, true);
    visible.active = true; visible.bypassed = true; visible.effectiveLatencySamples = 720;
    bypassRow.update(&visible, 3, true);
    for (const auto scale : { 1.0f, 1.5f })
    {
        const auto image = canvas.createComponentSnapshot(canvas.getLocalBounds(), true, scale);
        const auto outputFile = juce::File::getCurrentWorkingDirectory().getChildFile(
            scale == 1.0f ? "fx-slot-rows-100.png" : "fx-slot-rows-150.png");
        juce::FileOutputStream output(outputFile);
        expect(output.openedOk() && output.setPosition(0) && output.truncate().wasOk()
            && juce::PNGImageFormat().writeImageToStream(image, output), "Write actual row preview without audio devices");
    }
    canvas.setLookAndFeel(nullptr);
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
