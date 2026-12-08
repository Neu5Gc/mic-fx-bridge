#pragma once
#include "AudioEngine.h"
#include "OutputChannelSelector.h"
#include "MeterReadout.h"
#include "UiLayout.h"
#include "OutputRouteSetup.h"
#include "PeakLevelMeter.h"

namespace mic_daw
{
// A wheel gesture over an unselected gain belongs to the page, not the gain.
class ClickToAdjustSlider final : public juce::Slider
{
public:
    ClickToAdjustSlider() { setWantsKeyboardFocus(true); setScrollWheelEnabled(false); }
    void mouseDown(const juce::MouseEvent& e) override
    {
        setScrollWheelEnabled(isEnabled() && e.mods.isLeftButtonDown());
        juce::Slider::mouseDown(e);
    }
    void mouseExit(const juce::MouseEvent& e) override
    {
        setScrollWheelEnabled(false);
        juce::Slider::mouseExit(e);
    }
    void focusLost(FocusChangeType cause) override
    {
        setScrollWheelEnabled(false);
        juce::Slider::focusLost(cause);
    }
    void enablementChanged() override
    {
        if (!isEnabled()) setScrollWheelEnabled(false);
        juce::Slider::enablementChanged();
    }
};

// One layout for all endpoints. Refresh never rewrites a pending ComboBox edit.
class EndpointCard final : public juce::Component
{
public:
    EndpointCard(AudioEngine& e, int outputIndex, std::function<void()> changedCallback,
                 std::function<void(const juce::String&)> errorCallback)
        : engine(e), index(outputIndex), changed(std::move(changedCallback)), error(std::move(errorCallback))
    {
        title.setText(index < 0 ? "Microphone input" : "Output " + juce::String(index + 1), juce::dontSendNotification);
        title.setFont(juce::Font(juce::FontOptions(17.0f, juce::Font::bold)));
        backend.addItem("WASAPI shared", 1); backend.addItem("WASAPI low latency", 2); backend.addItem("ASIO", 3);
        inputChannel.addItem("1 (Mono)", 1); inputChannel.addItem("2 (Mono)", 2); inputChannel.addItem("1/2 (Stereo)", 3);
        inputChannel.setTooltip("Input channels: one channel to mono, or channels 1/2 to stereo.");
        for (int ms : { 5, 10, 15, 20, 30, 40, 60, 80, 100, 150, 200 }) queue.addItem(juce::String(ms) + " ms", ms);
        gain.setSliderStyle(juce::Slider::LinearHorizontal);
        gain.setTextBoxStyle(juce::Slider::TextBoxRight, false, 76, 26);
        gain.setRange(-60.0, 24.0, 0.1); gain.setDoubleClickReturnValue(true, 0.0); gain.setTextValueSuffix(" dB");
        gain.setTooltip((index < 0 ? juce::String("Input gain before every FX chain. Raw input remains visible.")
                                  : juce::String("Final gain for this output only. No limiter is applied."))
            + " Click to enable wheel adjustment; leaving the slider disables it. Double-click for 0 dB.");
        clip.setTooltip("Reset this endpoint's recorded maximum and clipping. Max is held since launch or last reset, even after silence or reconnecting. CLIP means a sample reached 0 dBFS; this is not true-peak detection.");
        queue.setTooltip("Independent output clock-matching buffer. Same-driver ASIO bypasses it.");
        buffer.setTooltip("Requested WASAPI device period; actual running size is shown below. ASIO is controlled by its driver.");
        for (auto* label : { &status, &readout, &detail })
        {
            label->setFont(juce::Font(juce::FontOptions(12.0f)));
            label->setMinimumHorizontalScale(1.0f);
        }
        readout.setJustificationType(juce::Justification::centredRight);
        for (auto* component : std::initializer_list<juce::Component*> { &title, &enabled, &add, &remove,
            &backend, &driver, &device, &inputChannel, &channel, &chain, &buffer, &driverBuffer,
            &queueLabel, &queue, &gainLabel, &gain, &observe, &apply, &status, &detail, &meter, &clip, &readout })
            addAndMakeVisible(component);
        setComponentID(index < 0 ? "input-card" : "output-card-" + juce::String(index + 1));
        add.setComponentID("add-output"); meter.setComponentID("level-meter"); clip.setComponentID("clip-reset");
        gain.setComponentID("gain"); enabled.setComponentID("enabled"); device.setComponentID("device");
        backend.setComponentID("backend"); chain.setComponentID("chain"); buffer.setComponentID("buffer");
        queue.setComponentID("queue");
        observe.setComponentID("observe-stability"); apply.setComponentID("apply-suggestion");
        add.onClick = [this] { expanded = true; refresh(); resized(); };
        remove.onClick = [this]
        {
            edit([&](auto& c) { c = AudioEngine::RouteConfig{}; c.chainId = engine.getChains().front().id; });
            expanded = false; refresh(); resized();
        };
        enabled.onClick = [this] { edit([&](auto& c) { c.enabled = enabled.getToggleState(); }); };
        backend.onChange = [this]
        {
            const auto value = backend.getSelectedId() == 3 ? "asio" : backend.getSelectedId() == 2 ? "wasapi-low-latency" : "wasapi";
            if (index < 0) accept(engine.setInputBackend(value));
            else edit([&](auto& c) { c.backend = value; c.device.clear(); c.bufferSize = 0; c.channelSelection = 0; });
        };
        device.onChange = [this]
        {
            const auto value = device.getSelectedId() == 1 ? juce::String{} : device.getText();
            if (index < 0) { engine.setInputDevice(value); accept(juce::Result::ok()); }
            else
            {
                auto config = engine.getOutputRoute(index);
                const bool first = config.device.isEmpty(); config.device = value;
                if (first && value.isNotEmpty()) config.enabled = true;
                std::array<AudioEngine::RouteConfig, AudioEngine::kMaxOutputRoutes> routes;
                int available = 0;
                for (int i = 0; i < AudioEngine::kMaxOutputRoutes; ++i)
                {
                    routes[static_cast<std::size_t>(i)] = engine.getOutputRoute(i);
                    if (routes[static_cast<std::size_t>(i)].device == value && routes[static_cast<std::size_t>(i)].backend == config.backend)
                        available = juce::jmax(available, engine.getRouteChannelNames(i).size());
                }
                const auto prepared = prepareSharedOutputSelection(config, index, routes, available);
                accept(prepared.failed() ? prepared : engine.setOutputRoute(index, config));
            }
        };
        inputChannel.onChange = [this] { engine.setInputChannelMode(inputChannel.getSelectedId() - 1); accept(juce::Result::ok()); };
        channel.onSelectionChanged = [this](int value) { edit([&](auto& c) { c.channelSelection = value; }); };
        chain.onChange = [this]
        {
            const int selected = chain.getSelectedId() - 1;
            if (juce::isPositiveAndBelow(selected, chainIds.size())) edit([&](auto& c) { c.chainId = chainIds[selected]; });
        };
        buffer.onChange = [this]
        {
            if (buffer.getSelectedId() <= 0) return;
            if (index < 0) accept(engine.setInputBufferSize(buffer.getSelectedId() - 1));
            else edit([&](auto& c) { c.bufferSize = buffer.getSelectedId() - 1; });
        };
        queue.onChange = [this] { if (queue.getSelectedId() > 0) edit([&](auto& c) { c.fifoMs = queue.getSelectedId(); }); };
        gain.onValueChange = [this]
        {
            if (index < 0) accept(engine.setInputGainDb(static_cast<float>(gain.getValue())));
            else edit([&](auto& c) { c.gainDb = static_cast<float>(gain.getValue()); });
        };
        driver.onClick = [this] { accept(index < 0 ? engine.showInputControlPanel() : engine.showRouteControlPanel(index), false); };
        observe.onClick = [this] { accept(engine.startLatencyObservation(index), false); };
        apply.onClick = [this] { accept(engine.applyLatencyRecommendation()); };
        clip.onClick = [this]
        {
            if (index < 0) engine.resetInputClip(); else engine.resetRouteClip(index);
            clipped = false; updateClipStyle(); meter.setLevels(0, 0);
        };
        refresh(false); updateLevels(0, 0, 0);
    }

    void resetPresentation() { expanded = false; }

    void refresh(bool listDevices = true)
    {
        const bool input = index < 0;
        const auto config = input ? AudioEngine::RouteConfig{} : engine.getOutputRoute(index);
        const auto mode = input ? engine.getInputBackend() : config.backend;
        const auto selected = input ? engine.getDesiredInputDevice() : config.device;
        const auto endpoint = input ? engine.getInputSnapshot() : engine.getRouteSnapshot(index);
        const bool populated = input || index == 0 || expanded || selected.isNotEmpty();
        for (auto* component : std::initializer_list<juce::Component*> { &backend, &device, &gain, &gainLabel, &status, &detail }) component->setVisible(populated);
        add.setVisible(!populated); remove.setVisible(!input && index > 0 && populated);
        enabled.setVisible(!input && populated);
        enabled.setToggleState(config.enabled, juce::dontSendNotification);
        select(backend, mode == "asio" ? 3 : mode == "wasapi-low-latency" ? 2 : 1, cachedBackend);
        auto choices = listDevices && populated ? (input ? engine.getInputDevices() : engine.getRouteDevices(index)) : juce::StringArray{};
        if (selected.isNotEmpty() && !choices.contains(selected)) choices.add(selected);
        if (!device.isPopupActive() && (choices != cachedDevices || selected != cachedDevice))
        {
            device.clear(juce::dontSendNotification); device.addItem("Choose device...", 1); device.addItemList(choices, 2);
            device.setSelectedId(selected.isEmpty() ? 1 : choices.indexOf(selected) + 2, juce::dontSendNotification);
            cachedDevices = choices; cachedDevice = selected;
        }
        inputChannel.setVisible(input); channel.setVisible(!input && populated); chain.setVisible(!input && populated);
        if (input) select(inputChannel, engine.getInputChannelMode() + 1, cachedInputChannel);
        else
        {
            channel.refresh(engine.getRouteChannelNames(index), config.channelSelection, true);
            juce::StringArray ids, names;
            for (const auto& c : engine.getChains()) { ids.add(c.id); names.add(c.name); }
            if (!chain.isPopupActive() && (ids != chainIds || names != chainNames || config.chainId != cachedChain))
            {
                chain.clear(juce::dontSendNotification); chain.addItemList(names, 1);
                chain.setSelectedId(ids.indexOf(config.chainId) + 1, juce::dontSendNotification);
                chainIds = ids; chainNames = names; cachedChain = config.chainId;
            }
        }
        const auto sizes = input ? engine.getInputBufferSizes() : engine.getRouteBufferSizes(index);
        const int requested = input ? engine.getInputBufferSize() : config.bufferSize;
        if (!buffer.isPopupActive() && (sizes != cachedBuffers || requested != cachedBuffer))
        {
            buffer.clear(juce::dontSendNotification); buffer.addItem("Device buffer: Auto", 1);
            for (int size : sizes) if (size > 0) buffer.addItem(juce::String(size) + " samples", size + 1);
            if (requested > 0 && buffer.indexOfItemId(requested + 1) < 0) buffer.addItem(juce::String(requested) + " samples", requested + 1);
            buffer.setSelectedId(requested + 1, juce::dontSendNotification); cachedBuffers = sizes; cachedBuffer = requested;
        }
        buffer.setVisible(populated && mode != "asio"); driverBuffer.setVisible(populated && mode == "asio");
        driver.setVisible(populated); driver.setEnabled(mode == "asio" && endpoint.state == AudioEngine::EndpointState::running);
        queue.setVisible(!input && populated); queueLabel.setVisible(!input && populated);
        const bool direct = !input && mode == "asio" && engine.getInputBackend() == mode && selected.isNotEmpty() && selected == engine.getDesiredInputDevice();
        queue.setEnabled(!direct);
        if (queue.indexOfItemId(config.fifoMs) < 0) queue.addItem(juce::String(config.fifoMs) + " ms", config.fifoMs);
        select(queue, config.fifoMs, cachedQueue);
        const float db = input ? engine.getInputGainDb() : config.gainDb;
        if (db != cachedGain && !gain.isMouseButtonDown()) { gain.setValue(db, juce::dontSendNotification); cachedGain = db; }
        auto text = endpoint.state == AudioEngine::EndpointState::running
            ? "Device " + juce::String(endpoint.sampleRate / 1000.0, 1) + " kHz | " + juce::String(endpoint.bufferSize) + " samples / "
                + juce::String(endpoint.sampleRate > 0 ? 1000.0 * endpoint.bufferSize / endpoint.sampleRate : 0, 2) + " ms"
            : endpoint.detail.isNotEmpty() ? endpoint.detail : "Waiting for device";
        if (!input && !config.enabled) text = "Off | " + text;
        status.setText(text, juce::dontSendNotification); status.setTooltip(text + "\n" + endpoint.detail);
        const bool showStability = !input && populated && mode != "asio";
        observe.setVisible(showStability); apply.setVisible(showStability);
        const auto observation = engine.getLatencySnapshot();
        const bool current = engine.getObservedRoute() == index;
        observe.setEnabled(!observation.observing && endpoint.state == AudioEngine::EndpointState::running && engine.getInputSnapshot().state == AudioEngine::EndpointState::running && !direct);
        apply.setEnabled(current && observation.valid && observation.complete && observation.recommendedFifoMs > 0 && observation.recommendedFifoMs != config.fifoMs && !direct);
        auto explanation = direct ? juce::String("Direct ASIO | no output queue") : "Output queue: " + juce::String(config.fifoMs) + " ms";
        if (showStability && current && observation.observing) explanation = "Observing: " + juce::String(observation.elapsedSeconds, 0) + " / " + juce::String(observation.observationSeconds) + " s";
        if (showStability && current && observation.complete) explanation = observation.valid ? "Suggested queue: " + juce::String(observation.recommendedFifoMs) + " ms" : "Observation invalid; repeat test";
        if (!input) { detail.setText(explanation, juce::dontSendNotification); detail.setTooltip(engine.getRouteDiagnostics(index)
            + (showStability ? "\n" + (current ? observation.detail : juce::String{}) + "\nObserve checks transport stability, not audible quality or end-to-end latency. Retest after applying a suggestion." : juce::String{})); }
    }

    void updateLevels(float rawPeak, float rawRms, float firstOutputPeak)
    {
        const float peak = index < 0 ? engine.getInputPostGainPeak() : index == 0 ? firstOutputPeak : engine.getRoutePeak(index);
        const float rms = index < 0 ? engine.getInputPostGainRms() : engine.getRouteRms(index);
        meter.setLevels(peak, index < 0 ? engine.getInputHeldPeak() : engine.getRouteHeldPeak(index));
        clipped = index < 0 ? engine.isInputClipped() : engine.isRouteClipped(index);
        updateClipStyle();
        readout.setText(formatPeakAndRms(peak, rms), juce::dontSendNotification);
        if (index < 0)
        {
            detail.setText("Raw input: " + juce::String(juce::Decibels::gainToDecibels(rawPeak, -100.0f), 1) + " dBFS peak | "
                + juce::String(juce::Decibels::gainToDecibels(rawRms, -100.0f), 1) + " RMS", juce::dontSendNotification);
            detail.setTooltip("Raw input before gain. Raw max: " + formatDbfs(engine.getInputRawHeldPeak())
                + ". Red CLIP includes raw-input and post-gain clipping. Lower hardware input gain if raw input clips.");
        }
    }
    void paint(juce::Graphics& g) override
    {
        g.setColour(findColour(themePanelColourId)); g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(1), 8);
        g.setColour(findColour(themeOutlineColourId)); g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1), 8, 1);
    }
    void lookAndFeelChanged() override { updateClipStyle(); repaint(); }
    void resized() override
    {
        auto area = getLocalBounds().reduced(12);
        auto row = area.removeFromTop(28); title.setBounds(row.removeFromLeft(160));
        remove.setBounds(row.removeFromRight(72)); enabled.setBounds(row.removeFromRight(100));
        area.removeFromTop(6);
        const auto next = [&area] { auto r = area.removeFromTop(28); area.removeFromTop(5); return r; };
        row = next(); driver.setBounds(row.removeFromRight(160)); row.removeFromRight(8); backend.setBounds(row);
        device.setBounds(next());
        row = next(); inputChannel.setBounds(row); chain.setBounds(row.removeFromRight(160)); row.removeFromRight(8); channel.setBounds(row);
        row = next(); auto right = row.removeFromRight(160); queueLabel.setBounds(right.removeFromLeft(52)); queue.setBounds(right);
        row.removeFromRight(8); buffer.setBounds(row); driverBuffer.setBounds(row);
        row = next(); observe.setBounds(row.removeFromLeft(160)); row.removeFromLeft(8); apply.setBounds(row.removeFromLeft(160));
        status.setBounds(area.removeFromTop(18)); detail.setBounds(area.removeFromTop(18));
        row = getLocalBounds().reduced(12).withY(getHeight() - 75).withHeight(28);
        gainLabel.setBounds(row.removeFromLeft(48)); gain.setBounds(row);
        row = getLocalBounds().reduced(12).removeFromBottom(30);
        clip.setBounds(row.removeFromRight(72)); row.removeFromRight(6); readout.setBounds(row.removeFromRight(120));
        row.removeFromRight(8); meter.setBounds(row);
        add.setBounds(getLocalBounds().withSizeKeepingCentre(160, 30));
    }
private:
    void updateClipStyle()
    {
        clip.setButtonText(clipped ? "CLIP" : "Reset");
        if (clipped)
        {
            clip.setColour(juce::TextButton::buttonColourId, juce::Colour(0xffbd2828));
            clip.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        }
        else
        {
            clip.removeColour(juce::TextButton::buttonColourId);
            clip.removeColour(juce::TextButton::textColourOffId);
        }
    }
    PeakLevelMeter meter;
    static void select(juce::ComboBox& box, int id, int& cached)
    { if (!box.isPopupActive() && id != cached) { box.setSelectedId(id, juce::dontSendNotification); cached = id; } }
    template <typename F> void edit(F&& f) { auto c = engine.getOutputRoute(index); f(c); accept(engine.setOutputRoute(index, c)); }
    void accept(const juce::Result& result, bool persist = true)
    {
        if (result.failed()) { cachedBackend = cachedBuffer = cachedQueue = -1; cachedDevice = "\n"; cachedChain.clear(); cachedGain = -999; if (error) error(result.getErrorMessage()); }
        else if (persist && changed) changed();
        refresh();
    }
    AudioEngine& engine; int index; bool expanded = false, clipped = false;
    std::function<void()> changed; std::function<void(const juce::String&)> error;
    juce::Label title, status, detail, readout, driverBuffer { {}, "Buffer: driver controlled" }, queueLabel { {}, "Queue" }, gainLabel { {}, "Gain" };
    juce::ToggleButton enabled { "Output On" };
    juce::TextButton add { "+ Add output" }, remove { "Remove" }, driver { "Driver panel..." },
        observe { "Observe stability" }, apply { "Apply suggestion" }, clip { "Reset" };
    juce::ComboBox backend, device, inputChannel, chain, buffer, queue;
    OutputChannelSelector channel;
    ClickToAdjustSlider gain;
    int cachedBackend = -1, cachedInputChannel = -1, cachedBuffer = -1, cachedQueue = -1;
    float cachedGain = -999;
    juce::String cachedDevice = "\n", cachedChain;
    juce::StringArray cachedDevices, chainIds, chainNames;
    juce::Array<int> cachedBuffers;
};
}
