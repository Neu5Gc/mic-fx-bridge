#include "OutputChannelSelector.h"
#include "OutputSwitches.h"

void testOutputChannelSelector(const std::function<void(bool, const char*)>& expect)
{
    mic_daw::OutputSwitches switches;
    bool mainEnabled = true, secondEnabled = false;
    int mainChanges = 0, secondChanges = 0;
    const auto refreshSwitches = [&] { switches.refresh(mainEnabled, secondEnabled, true); };
    switches.onMain = [&](bool value) { mainEnabled = value; ++mainChanges; refreshSwitches(); };
    switches.onSecond = [&](bool value) { secondEnabled = value; ++secondChanges; refreshSwitches(); };
    refreshSwitches();
    auto* mainToggle = dynamic_cast<juce::ToggleButton*>(switches.findChildWithID("main-output"));
    auto* secondToggle = dynamic_cast<juce::ToggleButton*>(switches.findChildWithID("second-output"));
    expect(mainToggle && secondToggle, "Both independent output switches are visible");
    if (mainToggle && secondToggle)
    {
        mainToggle->triggerClick();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        expect(!mainEnabled && !secondEnabled && mainChanges == 1 && secondChanges == 0,
            "Main switch only changes main output");
        secondToggle->triggerClick();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        expect(!mainEnabled && secondEnabled && mainChanges == 1 && secondChanges == 1,
            "Second can turn On independently while main is Off");
        secondEnabled = false; refreshSwitches();
        expect(!secondToggle->getToggleState(), "Main-screen switch follows settings-window changes");
        switches.refresh(true, true, false);
        expect(!mainToggle->isEnabled() && !secondToggle->isEnabled(), "Settings transaction disables both switches");
        expect(mainToggle->getWidth() == mic_daw::standardButtonWidth
            && secondToggle->getHeight() == mic_daw::standardButtonHeight,
            "Output switches retain standard button sizes");
    }
    std::array<bool, 4> routeStates { true, false, false, true };
    int changedRoute = -1;
    switches.onOutput = [&](int index, bool enabled)
    {
        changedRoute = index; routeStates[static_cast<std::size_t>(index)] = enabled;
        switches.refresh(routeStates, true);
    };
    switches.onMain = {}; switches.onSecond = {};
    switches.refresh(routeStates, true);
    auto* fourth = dynamic_cast<juce::ToggleButton*>(switches.findChildWithID("output-4"));
    expect(fourth && fourth->getToggleState(), "Fourth output has its own persisted switch");
    if (fourth)
    {
        fourth->triggerClick();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
        expect(changedRoute == 3 && routeStates[0] && !routeStates[3], "Fourth output mute leaves first output untouched");
    }
    mic_daw::OutputChannelSelector selector;
    const juce::StringArray names { "Main L", "Main R", "Aux L", "Aux R" };
    selector.refresh(names, 0, true);
    expect(selector.getSelectedId() == 1 && selector.isEnabled(), "Output defaults to Auto without changing routing");
    expect(selector.indexOfItemId(260) >= 0 && selector.getItemText(selector.indexOfItemId(260)) == "3/4 (Stereo)",
        "Stereo destination uses concise channel numbering");
    expect(selector.indexOfItemId(5) >= 0 && selector.getItemText(selector.indexOfItemId(5)) == "4 (Mono)",
        "All individual device outputs are offered for mono");
    int selected = 0, calls = 0;
    selector.onSelectionChanged = [&](int value)
    {
        selected = value;
        ++calls;
        selector.refresh(names, selected, true);
    };
    selector.setSelectedId(260, juce::sendNotificationAsync);
    selector.refresh(names, 0, true);
    expect(selector.getSelectedId() == 260, "Timer refresh retains a pending stereo user choice");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(calls == 1 && selected == 259, "Menu emits persisted stereo selection once");
    expect(selector.getTooltip().contains("Aux L / Aux R"), "Physical output names remain available in the tooltip");
    selector.onSelectionChanged = [&](int) { selector.refresh(names, selected, true); };
    selector.setSelectedId(2, juce::sendNotificationAsync);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(selector.getSelectedId() == 260, "Rejected routing change restores existing choice");
    selector.refresh({ "Left", "Right" }, selected, true);
    expect(selector.getSelectedId() == 260 && selector.getText().contains("unavailable")
        && selector.indexOfItemId(1) >= 0, "Unavailable saved pair stays explicit with Auto available for repair");
    selector.refresh({}, selected, true);
    expect(selector.getText().contains("saved; device closed"), "Closed device preserves selected channel identity");
    selector.refresh({ "Only output" }, 0, true);
    expect(selector.indexOfItemId(2) >= 0 && selector.indexOfItemId(258) < 0,
        "Single-channel device offers mono and no impossible stereo pair");
    selector.refresh(names, 0, false);
    expect(!selector.isEnabled(), "Settings transaction disables output channel edits");

    // Render the same selector used by MainComponent, without constructing an
    // AudioEngine, reading settings or opening devices.
    juce::LookAndFeel_V4 theme;
    theme.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff192230));
    theme.setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff354258));
    struct Preview : juce::Component
    {
        void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff101722)); }
    } preview;
    preview.setLookAndFeel(&theme);
    preview.setSize(710, 230);
    mic_daw::OutputChannelSelector stereo, mono, missing;
    int y = 12;
    for (auto* box : { &stereo, &mono, &missing })
    {
        preview.addAndMakeVisible(box);
        box->setBounds(12, y, 366, 30);
        y += 44;
    }
    stereo.refresh(names, 259, true);
    mono.refresh(names, 2, true);
    missing.refresh({ "Left", "Right" }, 259, true);
    mic_daw::OutputSwitches monitorOnly, cableOnly;
    preview.addAndMakeVisible(monitorOnly); preview.addAndMakeVisible(cableOnly);
    monitorOnly.setBounds(12, 144, 686, 30); cableOnly.setBounds(12, 182, 686, 30);
    monitorOnly.refresh(true, false, true); cableOnly.refresh(false, true, true);
    for (const auto scale : { 1.0f, 1.5f })
    {
        const auto image = preview.createComponentSnapshot(preview.getLocalBounds(), true, scale);
        juce::FileOutputStream output(juce::File::getCurrentWorkingDirectory().getChildFile(
            scale == 1.0f ? "output-channels-100.png" : "output-channels-150.png"));
        expect(output.openedOk() && output.setPosition(0) && output.truncate().wasOk()
            && juce::PNGImageFormat().writeImageToStream(image, output), "Write actual output selector preview");
    }
    preview.setLookAndFeel(nullptr);
}
