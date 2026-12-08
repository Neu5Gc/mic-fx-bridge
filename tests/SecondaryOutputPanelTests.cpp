#include "SecondaryOutputPanel.h"

void testSecondaryOutputPanel(const std::function<void(bool, const char*)>& expect)
{
    mic_daw::SecondaryOutputPanel panel;
    mic_daw::SecondaryOutputView view;
    view.chainIds = { "chain-1", "chain-2" };
    view.chainNames = { "Broadcast", "Monitor" };
    view.chainId = "chain-1";
    view.devices = { "CABLE Input (VB-Audio Virtual Cable)", "Other output" };
    view.channels = { "Left", "Right" };
    view.buffers = { 128, 256, 480 };
    view.sampleRate = 48000;
    view.status = "Second output disabled";
    panel.refresh(view);
    auto* enabled = dynamic_cast<juce::ToggleButton*>(panel.findChildWithID("secondary-enabled"));
    auto* backend = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("secondary-backend"));
    auto* device = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("secondary-device"));
    auto* channel = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("secondary-channel"));
    auto* buffer = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("secondary-buffer"));
    auto* queue = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("secondary-queue"));
    expect(enabled && backend && device && channel && buffer && queue, "Second output exposes all routing controls");
    if (!(enabled && backend && device && channel && buffer && queue)) return;
    expect(!enabled->getToggleState() && device->getSelectedId() == 1, "Unused output has explicit unconfigured choice");
    expect(backend->getNumItems() == 3 && backend->getSelectedId() == 2, "Every output offers ASIO and both WASAPI modes");
    auto* output = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("output-route"));
    auto* chain = dynamic_cast<juce::ComboBox*>(panel.findChildWithID("output-chain"));
    auto* driver = dynamic_cast<juce::TextButton*>(panel.findChildWithID("output-driver"));
    expect(output && chain && driver, "Common output panel exposes output, chain and driver controls");
    if (!(output && chain && driver)) return;
    expect(output->getNumItems() == 4 && chain->getNumItems() == 2, "Four outputs can select either named chain");
    panel.onRoute = [&](int value) { view.routeIndex = value; panel.refresh(view); };
    output->setSelectedId(4, juce::sendNotificationAsync);
    panel.refresh(view);
    expect(output->getSelectedId() == 4, "Timer preserves pending fourth-output selection");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(view.routeIndex == 3, "Fourth output uses the same panel adapter");
    panel.onChain = [&](const juce::String& value) { view.chainId = value; panel.refresh(view); };
    chain->setSelectedId(2, juce::sendNotificationAsync);
    panel.refresh(view);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(view.chainId == "chain-2", "Chain assignment uses stable identity, not display name");
    expect(device->isEnabled() && queue->isEnabled(), "Disabled output remains configurable before enabling");
    int calls = 0;
    panel.onDevice = [&](const juce::String& value) { ++calls; view.device = value; panel.refresh(view); };
    device->setSelectedId(2, juce::sendNotificationAsync);
    panel.refresh(view);
    expect(device->getSelectedId() == 2, "Timer retains queued second-device selection");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(calls == 1 && view.device == view.devices[0], "Selected second device reaches the adapter once");
    panel.onBackend = [&](const juce::String&) { ++calls; panel.refresh(view); };
    backend->setSelectedId(1, juce::sendNotificationAsync);
    panel.refresh(view);
    expect(backend->getSelectedId() == 1, "Timer retains queued backend selection");
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(calls == 2 && backend->getSelectedId() == 2, "Rejected backend choice restores accepted model");
    panel.onBuffer = [&](int value) { view.buffer = value; panel.refresh(view); };
    buffer->setSelectedId(129, juce::sendNotificationAsync);
    panel.refresh(view);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(view.buffer == 128 && buffer->getText().contains("2.67 ms"), "Device period is distinct from second queue");
    panel.onQueue = [&](int value) { view.queueMs = value; panel.refresh(view); };
    queue->setSelectedId(10, juce::sendNotificationAsync);
    panel.refresh(view);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(view.queueMs == 10 && view.buffer == 128, "Changing second queue preserves device period");
    panel.onQueue = [&](int) { panel.refresh(view); };
    queue->setSelectedId(20, juce::sendNotificationAsync);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(20);
    expect(queue->getSelectedId() == 10, "Rejected queue edit restores accepted queue");
    view.backend = "asio"; view.driverAvailable = true; view.direct = true;
    panel.refresh(view);
    expect(backend->getSelectedId() == 3 && !buffer->isVisible() && driver->isEnabled()
        && !queue->isEnabled(), "Same-driver ASIO exposes driver authority and bypasses route queue");
    view.backend = "wasapi-low-latency"; view.driverAvailable = false; view.direct = false;
    panel.refresh(view);
    expect(buffer->isVisible() && !driver->isEnabled() && queue->isEnabled(), "Independent output restores device period and clock queue");
    view.device = "Disconnected cable";
    panel.refresh(view);
    expect(device->getText() == view.device && device->getNumItems() == 4, "Missing saved endpoint is not replaced by an available speaker");
    panel.setEnabled(false);
    expect(!device->isEnabled() && !enabled->isEnabled(), "Settings transaction guard reaches all second-output controls");
    panel.setEnabled(true);
    for (int i = 0; i < panel.getNumChildComponents(); ++i)
        expect(panel.getLocalBounds().contains(panel.getChildComponent(i)->getBounds()), "Second-output controls fit inside window");
    juce::LookAndFeel_V4 theme;
    theme.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff192230));
    theme.setColour(juce::ComboBox::outlineColourId, juce::Colour(0xff354258));
    theme.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xff0e1520));
    panel.setLookAndFeel(&theme);
    view.enabled = true;
    view.device = view.devices[0];
    view.status = "Running | 48.0 kHz | 128 samples / 2.67 ms";
    view.diagnostics = "Output queue: 10.0 ms\nUnderruns: 0 | Overflow frames: 0\nFX chain: Monitor | 0 samples";
    panel.refresh(view);
    for (const auto scale : { 1.0f, 1.5f })
    {
        const auto image = panel.createComponentSnapshot(panel.getLocalBounds(), true, scale);
        juce::FileOutputStream output(juce::File::getCurrentWorkingDirectory().getChildFile(
            scale == 1.0f ? "second-output-100.png" : "second-output-150.png"));
        expect(output.openedOk() && output.setPosition(0) && output.truncate().wasOk()
            && juce::PNGImageFormat().writeImageToStream(image, output), "Write actual second-output panel preview");
    }
    panel.setLookAndFeel(nullptr);
}
