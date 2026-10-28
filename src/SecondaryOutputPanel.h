#pragma once

#include "OutputChannelSelector.h"
#include "UiLayout.h"
#include <functional>

namespace mic_daw
{
struct SecondaryOutputView
{
    int routeIndex = 0;
    juce::String chainId;
    juce::StringArray chainIds, chainNames;
    bool driverAvailable = false, direct = false;
    bool enabled = false;
    juce::String backend = "wasapi-low-latency", device;
    juce::StringArray devices, channels;
    juce::Array<int> buffers;
    int channel = 0, buffer = 0, queueMs = 20;
    double sampleRate = 0.0;
    juce::String status, diagnostics;
};

// Pure view: used by the real window and device-free rendering/interaction tests.
class SecondaryOutputPanel final : public juce::Component
{
public:
    SecondaryOutputPanel()
    {
        intro.setText(uiText("Each output selects a chain. Outputs sharing a chain receive the same FX result. "
            "Choose a different chain for independent processing."), juce::dontSendNotification);
        intro.setJustificationType(juce::Justification::topLeft);
        intro.setMinimumHorizontalScale(1.0f);
        for (int i = 0; i < 4; ++i) output.addItem("Output " + juce::String(i + 1), i + 1);
        backend.addItem("WASAPI shared", 1);
        backend.addItem("WASAPI low latency", 2);
        backend.addItem("ASIO", 3);
        device.setTextWhenNothingSelected(uiText("Choose an output device"));
        for (const int value : { 5, 10, 15, 20, 30, 40, 60, 80, 100, 150, 200 })
            queue.addItem(juce::String(value) + " ms", value);
        queue.setTooltip(uiText("Clock-matching queue for this output. Same-driver ASIO monitoring bypasses it. "
            "Lower values may cause dropouts."));
        buffer.setTooltip(uiText("Device processing period. Auto uses the device default. "
            "WASAPI shared uses its default period; low latency offers supported sizes."));
        status.setJustificationType(juce::Justification::topLeft);
        status.setMinimumHorizontalScale(1.0f);
        diagnostics.setMultiLine(true);
        diagnostics.setReadOnly(true);
        diagnostics.setCaretVisible(false);
        diagnostics.setScrollbarsShown(true);
        hint.setText(uiText("In Discord, select the cable's recording endpoint (for VB-CABLE: CABLE Output). "
            "Run bridge controls all outputs; each On switch controls only its own sound."), juce::dontSendNotification);
        hint.setJustificationType(juce::Justification::topLeft);
        const std::initializer_list<juce::Component*> controls {
            &intro, &outputLabel, &output, &chainLabel, &chain, &enabled, &backendLabel, &backend, &deviceLabel, &device,
            &channelLabel, &channel, &bufferLabel, &buffer, &queueLabel, &queue,
            &status, &diagnostics, &hint, &driver, &driverBuffer
        };
        for (auto* control : controls) addAndMakeVisible(control);
        enabled.setComponentID("secondary-enabled");
        backend.setComponentID("secondary-backend");
        device.setComponentID("secondary-device");
        channel.setComponentID("secondary-channel");
        buffer.setComponentID("secondary-buffer");
        queue.setComponentID("secondary-queue");
        status.setComponentID("secondary-status");
        output.setComponentID("output-route");
        chain.setComponentID("output-chain");
        driver.setComponentID("output-driver");
        driverBuffer.setComponentID("driver-buffer");
        output.onChange = [this]
        {
            renderedRoute = -1;
            if (onRoute) onRoute(output.getSelectedId() - 1);
        };
        chain.onChange = [this]
        {
            renderedChain.clear();
            const auto index = chain.getSelectedId() - 1;
            if (onChain && juce::isPositiveAndBelow(index, renderedChainIds.size())) onChain(renderedChainIds[index]);
        };
        driver.onClick = [this] { if (onDriver) onDriver(); };
        enabled.onClick = [this] { if (onEnabled) onEnabled(enabled.getToggleState()); };
        backend.onChange = [this]
        {
            renderedBackend.clear();
            if (onBackend) onBackend(backend.getSelectedId() == 3 ? "asio" : backend.getSelectedId() == 1 ? "wasapi" : "wasapi-low-latency");
        };
        device.onChange = [this]
        {
            renderedDevice = "\n";
            if (onDevice) onDevice(device.getSelectedId() == 1 ? juce::String{} : device.getText());
        };
        channel.onSelectionChanged = [this](int value) { if (onChannel) onChannel(value); };
        buffer.onChange = [this]
        {
            renderedBuffer = -1;
            if (onBuffer && buffer.getSelectedId() > 0) onBuffer(buffer.getSelectedId() - 1);
        };
        queue.onChange = [this]
        {
            renderedQueue = -1;
            if (onQueue && queue.getSelectedId() > 0) onQueue(queue.getSelectedId());
        };
        setSize(660, 650);
    }

    void refresh(const SecondaryOutputView& view)
    {
        if (!output.isPopupActive() && view.routeIndex != renderedRoute)
        {
            output.setSelectedId(view.routeIndex + 1, juce::dontSendNotification);
            renderedRoute = view.routeIndex;
            renderedBackend.clear(); renderedDevice = "\n"; renderedBuffer = renderedQueue = -1;
            renderedChain.clear();
        }
        if (!chain.isPopupActive() && (view.chainId != renderedChain
            || view.chainIds != renderedChainIds || view.chainNames != renderedChainNames))
        {
            chain.clear(juce::dontSendNotification);
            chain.addItemList(view.chainNames, 1);
            chain.setSelectedId(view.chainIds.indexOf(view.chainId) + 1, juce::dontSendNotification);
            renderedChain = view.chainId; renderedChainIds = view.chainIds; renderedChainNames = view.chainNames;
        }
        enabled.setToggleState(view.enabled, juce::dontSendNotification);
        if (!backend.isPopupActive() && view.backend != renderedBackend)
        {
            backend.setSelectedId(view.backend == "asio" ? 3 : view.backend == "wasapi" ? 1 : 2, juce::dontSendNotification);
            renderedBackend = view.backend;
        }
        auto choices = view.devices;
        if (view.device.isNotEmpty() && !choices.contains(view.device)) choices.add(view.device);
        if (!device.isPopupActive() && (choices != renderedDevices || view.device != renderedDevice))
        {
            device.clear(juce::dontSendNotification);
            device.addItem("Not configured", 1);
            device.addItemList(choices, 2);
            device.setSelectedId(view.device.isEmpty() ? 1 : choices.indexOf(view.device) + 2, juce::dontSendNotification);
            renderedDevices = choices;
            renderedDevice = view.device;
        }
        channel.refresh(view.channels, view.channel, true);
        if (!buffer.isPopupActive() && (view.buffers != renderedBuffers
            || view.buffer != renderedBuffer || view.sampleRate != renderedRate))
        {
            buffer.clear(juce::dontSendNotification);
            buffer.addItem("Auto", 1);
            for (const auto size : view.buffers)
                if (size > 0 && size <= 32768)
                    buffer.addItem(juce::String(size) + " samples"
                        + (view.sampleRate > 0 ? " / " + juce::String(1000.0 * size / view.sampleRate, 2) + " ms" : ""), size + 1);
            if (view.buffer > 0 && buffer.indexOfItemId(view.buffer + 1) < 0)
                buffer.addItem(juce::String(view.buffer) + " samples (requested)", view.buffer + 1);
            buffer.setSelectedId(view.buffer + 1, juce::dontSendNotification);
            renderedBuffers = view.buffers;
            renderedBuffer = view.buffer;
            renderedRate = view.sampleRate;
        }
        if (!queue.isPopupActive() && view.queueMs != renderedQueue)
        {
            if (queue.indexOfItemId(view.queueMs) < 0) queue.addItem(juce::String(view.queueMs) + " ms", view.queueMs);
            queue.setSelectedId(view.queueMs, juce::dontSendNotification);
            renderedQueue = view.queueMs;
        }
        status.setText(view.status, juce::dontSendNotification);
        status.setTooltip(view.status);
        buffer.setVisible(view.backend != "asio");
        driverBuffer.setVisible(view.backend == "asio");
        driver.setEnabled(view.driverAvailable);
        queue.setEnabled(!view.direct);
        if (diagnostics.getText() != view.diagnostics) diagnostics.setText(view.diagnostics, false);
    }

    void paint(juce::Graphics& g) override { g.fillAll(juce::Colour(0xff111a27)); }
    void resized() override
    {
        auto area = getLocalBounds().reduced(20);
        intro.setBounds(area.removeFromTop(54));
        const auto row = [&area](juce::Label& label, juce::Component& control)
        {
            auto bounds = area.removeFromTop(30);
            label.setBounds(bounds.removeFromLeft(130));
            control.setBounds(bounds);
            area.removeFromTop(8);
        };
        row(outputLabel, output); row(chainLabel, chain);
        enabled.setBounds(area.removeFromTop(standardButtonHeight).removeFromLeft(standardButtonWidth));
        area.removeFromTop(8);
        row(backendLabel, backend); row(deviceLabel, device); row(channelLabel, channel);
        row(bufferLabel, buffer); row(queueLabel, queue);
        driverBuffer.setBounds(buffer.getBounds());
        driver.setBounds(area.removeFromTop(standardButtonHeight).removeFromLeft(standardButtonWidth));
        area.removeFromTop(8);
        status.setBounds(area.removeFromTop(50));
        hint.setBounds(area.removeFromBottom(52));
        area.removeFromBottom(8);
        diagnostics.setBounds(area);
    }

    std::function<void(bool)> onEnabled;
    std::function<void(const juce::String&)> onBackend, onDevice, onChain;
    std::function<void(int)> onChannel, onBuffer, onQueue;
    std::function<void(int)> onRoute;
    std::function<void()> onDriver;

private:
    juce::Label intro, status, hint;
    juce::ToggleButton enabled { uiText("Output On") };
    juce::TextButton driver { uiText("Driver panel...") };
    juce::Label outputLabel { {}, "Output" }, chainLabel { {}, "FX chain" },
        driverBuffer { {}, "Driver controlled" };
    juce::Label backendLabel { {}, "Mode" }, deviceLabel { {}, "Device" },
        channelLabel { {}, "Channel" }, bufferLabel { {}, "Device buffer" }, queueLabel { {}, "Output queue" };
    juce::ComboBox output, chain, backend, device, buffer, queue;
    OutputChannelSelector channel;
    juce::TextEditor diagnostics;
    juce::String renderedBackend, renderedDevice;
    juce::String renderedChain;
    juce::StringArray renderedChainIds, renderedChainNames;
    int renderedRoute = -1;
    juce::StringArray renderedDevices;
    juce::Array<int> renderedBuffers;
    int renderedBuffer = -1, renderedQueue = -1;
    double renderedRate = -1;
};
}
