#include "MainComponent.h"
#include "PeakLevelMeter.h"
#include "PresetRestoreTests.h"
#include "AsioRouteProbe.h"
#include <iostream>
#include <stdexcept>
#include <chrono>
#include <algorithm>
#include <thread>
#include <limits>
#include "ChainLibraryTests.h"
#ifndef NOMINMAX
 #define NOMINMAX
#endif
#include <windows.h>

// Inject only an in-process synthetic effect; no plugin scan or device opening.
struct AudioEngineTestAccess
{
    static void changeRevision(AudioEngine& engine) { ++engine.pluginChangeRevision; }
    static void logicalRun(AudioEngine& engine, bool enabled) { engine.bridgeEnabled = enabled; }
    struct RateRejectingPlugin final : juce::AudioPluginInstance
    {
        struct FeedbackParameter final : juce::HostedAudioProcessorParameter
        {
            float value = 0;
            juce::String getParameterID() const override { return "feedback"; }
            float getValue() const override { return value; }
            void setValue(float v) override { value = v; }
            float getDefaultValue() const override { return 0; }
            juce::String getName(int) const override { return "Adaptive threshold"; }
            juce::String getLabel() const override { return {}; }
            float getValueForText(const juce::String& text) const override { return text.getFloatValue(); }
        };
        RateRejectingPlugin() : AudioPluginInstance(BusesProperties()
            .withInput("Input", juce::AudioChannelSet::stereo(), true)
            .withOutput("Output", juce::AudioChannelSet::stereo(), true)) { addHostedParameter(std::make_unique<FeedbackParameter>()); }
        bool rejectEveryRate = false;
        int processCalls = 0;
        bool failState = false;
        std::function<void()> onSnapshot;
        std::function<void()> afterSnapshot;
        juce::String stateText = "current-state";
        double prepared = 0;
        const juce::String getName() const override { return "Synthetic rate rejection"; }
        void fillInPluginDescription(juce::PluginDescription&) const override {}
        void prepareToPlay(double rate, int) override
        {
            if (rejectEveryRate || rate == 96000) throw std::runtime_error("Unsupported rate");
            prepared = rate;
            updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
        }
        void releaseResources() override
        {
            updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withProgramChanged(true));
        }
        void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override
        {
            ++processCalls;
            getHostedParameter(0)->setValueNotifyingHost((processCalls % 2) ? 0.5f : 0.0f);
        }
        double getTailLengthSeconds() const override { return 0; }
        bool acceptsMidi() const override { return false; }
        bool producesMidi() const override { return false; }
        bool hasEditor() const override { return false; }
        juce::AudioProcessorEditor* createEditor() override { return nullptr; }
        int getNumPrograms() override { return 1; }
        int getCurrentProgram() override { return 0; }
        void setCurrentProgram(int) override {}
        const juce::String getProgramName(int) override { return {}; }
        void changeProgramName(int, const juce::String&) override {}
        void getStateInformation(juce::MemoryBlock& state) override
        {
            if (onSnapshot) onSnapshot();
            if (!failState) state.append(stateText.toRawUTF8(), stateText.getNumBytesAsUTF8());
            if (afterSnapshot) afterSnapshot();
        }
        void setStateInformation(const void*, int) override {}
    };
    static RateRejectingPlugin* installSnapshotPlugin(AudioEngine& engine)
    {
        auto slot = std::make_unique<AudioEngine::PluginSlot>(engine.pluginChangeRevision);
        slot->path = "C:\\synthetic-missing\\snapshot.vst3";
        slot->identifier = "synthetic-snapshot"; slot->formatName = "VST3";
        auto plugin = std::make_unique<RateRejectingPlugin>(); auto* result = plugin.get();
        if (slot->runtime.install(std::move(plugin)).failed()) throw std::runtime_error("Synthetic install failed");
        engine.chains[0]->slots.push_back(std::move(slot));
        return result;
    }
    static void renderFeedback(AudioEngine& engine)
    {
        auto& runtime = engine.chains.front()->slots.front()->runtime;
        juce::AudioBuffer<float> buffer(2, 128);
        buffer.clear();
        runtime.process(buffer, 128);
    }
    static void prepareFeedback(AudioEngine& engine) { engine.prepareChains(48000, 128); }
    struct FormatDevice final : juce::AudioIODevice
    {
        FormatDevice(double r, int b) : AudioIODevice("Synthetic format", "Synthetic"), rate(r), block(b) {}
        double rate; int block;
        juce::StringArray getOutputChannelNames() override { return {"L", "R"}; }
        juce::StringArray getInputChannelNames() override { return {"L", "R"}; }
        juce::Array<double> getAvailableSampleRates() override { return {rate}; }
        juce::Array<int> getAvailableBufferSizes() override { return {block}; }
        int getDefaultBufferSize() override { return block; }
        juce::String open(const juce::BigInteger&, const juce::BigInteger&, double, int) override { return {}; }
        void close() override {}
        bool isOpen() override { return true; }
        void start(juce::AudioIODeviceCallback*) override {}
        void stop() override {}
        bool isPlaying() override { return true; }
        juce::String getLastError() override { return {}; }
        int getCurrentBufferSizeSamples() override { return block; }
        double getCurrentSampleRate() override { return rate; }
        int getCurrentBitDepth() override { return 32; }
        juce::BigInteger getActiveOutputChannels() const override { juce::BigInteger bits; bits.setRange(0, 2, true); return bits; }
        juce::BigInteger getActiveInputChannels() const override { return getActiveOutputChannels(); }
        int getOutputLatencyInSamples() override { return 0; }
        int getInputLatencyInSamples() override { return 0; }
    };
    template<class Expect> static void testFormatAdmission(Expect expect)
    {
        AudioEngine engine;
        engine.dspSampleRate = 192000;
        FormatDevice device(32000, 32768);
        engine.bridgeEnabled = true; engine.inputDevice = device.getName(); engine.routes[0].session.store(1);
        for (int index : {0, 1})
        {
            auto& session = *engine.sessions[static_cast<std::size_t>(index)];
            session.capture = index == 0; session.device = device.getName();
            session.audioDeviceAboutToStart(&device);
            expect(session.fault.load() && session.oversizedFormat.load() && !session.running.load(),
                "Production startup rejects oversized source and consumer before running");
            const auto status = index == 0 ? engine.getInputSnapshot() : engine.getRouteSnapshot(0);
            expect(status.state == AudioEngine::EndpointState::error && status.detail.contains("Reduce the device buffer"),
                "Unsupported formats report an actionable error instead of Running or automatic recovery");
            device.rate = 48000; device.block = 128;
            session.audioDeviceAboutToStart(&device);
            expect(!session.fault.load() && !session.oversizedFormat.load() && session.running.load(),
                "Smaller buffers recover from a rejected format without recreating the engine");
            device.rate = 32000; device.block = 32768;
        }
        engine.dspSampleRate = 48000;
        engine.sessions[0]->capture = true;
        engine.sessions[0]->rate.store(32000); engine.sessions[0]->block.store(32768);
        expect(engine.setDspSampleRate(192000).failed() && engine.dspSampleRate == 48000,
            "DSP rate changes reject oversized known device combinations before changing state");
    }
    template<class Expect> static void testChainCapture(Expect expect)
    {
        for (bool running : {false, true}) for (bool fail : {false, true})
        {
            AudioEngine engine;
            auto slot = std::make_unique<AudioEngine::PluginSlot>(engine.pluginChangeRevision);
            slot->path = "C:\\synthetic-missing\\state.vst3";
            slot->identifier = "synthetic-state"; slot->formatName = "VST3";
            auto plugin = std::make_unique<RateRejectingPlugin>(); auto* instance = plugin.get();
            expect(slot->runtime.install(std::move(plugin)).wasOk(), "Install synthetic snapshot FX");
            engine.chains[0]->slots.push_back(std::move(slot));
            auto& session = *engine.sessions[0];
            engine.bridgeEnabled = running; session.registered = running; session.authorized.store(running);
            instance->failState = fail;
            bool snapshotDrained = false;
            instance->onSnapshot = [&] { snapshotDrained = !session.registered && !session.authorized.load(); };
            juce::WaitableEvent locked;
            std::thread callback;
            if (running)
            {
                callback = std::thread([&]
                {
                    const juce::ScopedLock lock(instance->getCallbackLock()); locked.signal();
                    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
                    while (session.authorized.load() && std::chrono::steady_clock::now() < deadline) std::this_thread::yield();
                });
                static_cast<void>(locked.wait(2000.0));
            }
            const auto before = engine.chains[0]->id;
            const auto result = engine.duplicateChain(before, "Copy");
            if (callback.joinable()) callback.join();
            expect(result.wasOk() == !fail && snapshotDrained && engine.isBridgeEnabled() == running,
                "Explicit clone drains busy processing and preserves logical run state on success/failure");
            expect(engine.chains.size() == (fail ? 1u : 2u) && engine.chains[0]->id == before,
                "Clone preserves source; capture failure does not publish a partial chain");
            if (!fail && result.wasOk())
            {
                juce::MemoryBlock state;
                expect(state.fromBase64Encoding(engine.chains[1]->slots[0]->savedStateBase64)
                    && state == juce::MemoryBlock("current-state", 13),
                    "Clone captures current FX state after the drain");
                expect(engine.chains[1]->slots[0]->restoreError.isNotEmpty(),
                    "Missing-plugin clone retains the existing placeholder policy");
            }
        }
    }
    template<class Expect> static void testStoppedFormatChange(Expect expect)
    {
        for (bool changeDevice : {false, true})
        {
            AudioEngine engine; engine.dspSampleRate = 32000;
            engine.setInputDevice("Synthetic old input");
            expect(engine.setInputBufferSize(32768).wasOk(), "Set old stopped input buffer");
            auto& source = *engine.sessions[0]; source.rate.store(32000); source.block.store(32768);
            if (changeDevice) engine.setInputDevice("Synthetic new input");
            else expect(engine.setInputBufferSize(128).wasOk(), "Set replacement input buffer while stopped");
            expect(source.rate.load() == 0 && source.block.load() == 0
                && engine.setDspSampleRate(192000).wasOk() && !engine.isBridgeEnabled(),
                "Stopped device/buffer replacement cannot inherit stale measured-format admission errors");
        }
        AudioEngine engine; engine.dspSampleRate = 32000;
        auto config = engine.getOutputRoute(0); config.device = "Synthetic stopped output"; config.bufferSize = 32768;
        expect(engine.setOutputRoute(0, config).wasOk(), "Configure old stopped output");
        const auto index = engine.routes[0].session.load();
        expect(index > 0, "Stopped independent route has a stable session assignment");
        if (index <= 0) return;
        auto& output = *engine.sessions[static_cast<std::size_t>(index)];
        output.rate.store(32000); output.block.store(32768); config.bufferSize = 128;
        expect(engine.setOutputRoute(0, config).wasOk() && output.rate.load() == 0 && output.block.load() == 0
            && engine.setDspSampleRate(192000).wasOk() && !engine.isBridgeEnabled(),
            "Stopped output buffer replacement discards its stale measured consumer demand");
    }
    template<class Expect> static void testRateRollback(Expect expect)
    {
        AudioEngine engine;
        auto slot = std::make_unique<AudioEngine::PluginSlot>(engine.pluginChangeRevision);
        auto plugin = std::make_unique<RateRejectingPlugin>();
        auto* instance = plugin.get();
        expect(slot->runtime.install(std::move(plugin)).wasOk(), "Synthetic effect installs");
        auto* runtime = &slot->runtime;
        engine.chains.front()->slots.push_back(std::move(slot));
        engine.prepareChains(48000, 128);
        for (const bool bypassed : {false, true})
        {
            runtime->setBypassed(bypassed);
            expect(engine.setDspSampleRate(96000).failed(), "Rejected plugin rate returns failure");
            expect(engine.getDspSampleRate() == 48000 && instance->prepared == 48000
                && !runtime->hasLifecycleFault() && runtime->isBypassed() == bypassed
                && runtime->isActive() && !engine.isBridgeEnabled(),
                "Rate rejection restores format, bypass, activation and stopped state");
        }
        expect(engine.setDspSampleRate(44100).wasOk() && instance->prepared == 44100,
            "Supported rate succeeds after rollback");
        instance->rejectEveryRate = true;
        expect(engine.setDspSampleRate(96000).failed() && engine.getDspSampleRate() == 44100
            && !engine.isBridgeEnabled() && runtime->hasLifecycleFault(),
            "Failed rollback retains previous rate and leaves audio safely stopped");
    }
    template<class Expect> static void testCapturePath(Expect expect, bool benchmark)
    {
        for (int blockSize : {128, 512})
        for (int mode : {0, 2})
        {
            AudioEngine engine;
            auto& session = *engine.sessions[0];
            session.rate.store(48000); session.block.store(blockSize);
            session.authorized.store(true); session.running.store(true);
            session.scratch.setSize(2, blockSize); session.routes = {0};
            session.mappings[0] = {0, 1, false}; session.meters[0].prepare(48000);
            engine.routes[0].session.store(0); engine.routes[0].chain.store(0);
            engine.prepareChains(48000, blockSize);
            engine.inputChannelMode.store(mode);
            engine.inputMeter.prepare(48000); engine.inputPostGainMeter.prepare(48000);
            engine.inputGain.prepare(48000); engine.routes[0].gain.prepare(48000);
            juce::AudioBuffer<float> input(2, blockSize), output(2, blockSize);
            for (int n = 0; n < blockSize; ++n) { input.setSample(0, n, 0.25f); input.setSample(1, n, -0.125f); }
            engine.renderCapture(session, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 2, blockSize);
            const auto right = mode == 0 ? 0.25f : -0.125f;
            expect(output.getSample(0, 0) == 0.25f && output.getSample(1, 0) == right
                && output.getSample(0, blockSize - 1) == 0.25f && output.getSample(1, blockSize - 1) == right,
                "Production native capture/direct output preserves stereo with no added delay");
            if (!benchmark)
            {
                session.routes = {0, 1}; session.mappings[1] = {2, 3, false}; session.meters[1].prepare(48000);
                engine.routes[1].session.store(0); engine.routes[1].chain.store(0); engine.routes[1].enabled.store(true);
                engine.routes[0].gain.setDecibels(-6.0206f); engine.routes[0].gain.prepare(48000);
                engine.routes[1].gain.setDecibels(6.0206f); engine.routes[1].gain.prepare(48000);
                output.setSize(4, blockSize); output.clear();
                engine.renderCapture(session, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 4, blockSize);
                expect(std::abs(output.getSample(0, 0) - 0.125f) < 0.000001f
                    && std::abs(output.getSample(1, 0) - right * 0.5f) < 0.000001f
                    && std::abs(output.getSample(2, 0) - 0.5f) < 0.000001f
                    && std::abs(output.getSample(3, 0) - right * 2.0f) < 0.000001f
                    && engine.chains[0]->buffer.getSample(0, 0) == 0.25f
                    && engine.chains[0]->buffer.getSample(1, blockSize - 1) == right,
                    "Direct same-chain fanout preserves independent gains and the immutable shared signal");
                continue;
            }
            constexpr int iterations = 12000;
            std::array<double, 5> timings;
            for (auto& elapsed : timings)
            {
                const auto start = std::chrono::steady_clock::now();
                for (int n = 0; n < iterations; ++n)
                    engine.renderCapture(session, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 2, blockSize);
                elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count() / iterations;
            }
            std::sort(timings.begin(), timings.end());
            std::cout << "Native production capture, no FX, " << blockSize << " frames, mode " << mode << ": median " << timings[2] << " us/block\n";
        }
    }

    template<class Expect> static void testStartupSlotOrder(Expect expect)
    {
        const juce::File module("C:\\synthetic-missing\\shell.vst3");
        juce::PluginDescription desc;
        desc.fileOrIdentifier = module.getFullPathName();
        desc.name = "Two-Part FX"; desc.pluginFormatName = "VST3";
        desc.uniqueId = -7471293;
        const auto id = desc.createIdentifierString();
        const auto direct = AudioEngine::savedVst3Class(module, id);
        expect(direct && direct->name == desc.name && direct->uniqueId == desc.uniqueId
            && direct->createIdentifierString() == id, "Roundtrip the class, signed UID and path of the saved VST3");
        expect(!AudioEngine::savedVst3Class(module.getSiblingFile("other.vst3"), id)
            && !AudioEngine::savedVst3Class(module, id + "-") && !AudioEngine::savedVst3Class(module, "legacy"),
            "Other paths and unrecognized identifiers use discovery");
        AudioEngine engine;
        auto& chain = *engine.chains.front();
        mic_daw::ChainPreset fixture;
        for (int i = 0; i < 3; ++i)
        {
            const auto text = "test-" + juce::String(i);
            fixture.slots.push_back({"C:\\synthetic-missing\\" + text + ".vst3", text, "VST3",
                juce::MemoryBlock(text.toRawUTF8(), text.getNumBytesAsUTF8()).toBase64Encoding(), true, i == 1});
        }
        AudioEngine::PluginScanCache cache;
        AudioEngine::PendingStartupSlots pending { &chain, true, {}, {} };
        expect(engine.stageSlots(fixture, chain.slots, true, &cache, 0, &pending).wasOk()
            && pending.indices == std::vector<std::size_t>{0, 2} && chain.slots.size() == 3,
            "Only inactive slots of a required startup chain wait; active plugin bypass is ready");
        const auto* active = chain.slots.at(1).get();
        expect(chain.slots[0]->restoreError == "Waiting to preload" && active->restoreError != "Waiting to preload",
            "Active bypassed slot was opened before the inactive slots");
        expect(engine.preloadStartupSlots(pending, cache).wasOk() && chain.slots[1].get() == active,
            "Preload never replaces a slot already serving audio");
        mic_daw::ChainPreset restored;
        expect(engine.captureChainPreset(restored).wasOk() && restored.slots.size() == fixture.slots.size(),
            "Capture the assembled chain after preload");
        for (std::size_t i = 0; i < restored.slots.size(); ++i)
            expect(restored.slots[i].identifier == fixture.slots[i].identifier
                && restored.slots[i].stateBase64 == fixture.slots[i].stateBase64
                && restored.slots[i].bypassed && restored.slots[i].active == fixture.slots[i].active,
                "Mixed slots retain order, bytes, activation and bypass");
    }
    template<class Expect> static void testMonoMeter(Expect expect)
    {
        for (int mode : {0, 1, 2})
        {
            AudioEngine engine;
            auto& capture = *engine.sessions[0];
            capture.rate.store(48000); capture.block.store(128);
            engine.prepareChains(48000, 128); engine.inputChannelMode.store(mode);
            engine.inputGain.prepare(48000); engine.inputMeter.prepare(48000); engine.inputPostGainMeter.prepare(48000);
            mic_daw::RollingRmsMeter reference; reference.prepare(48000);
            std::array<float, 128> mono {}, silent {};
            const float* inputs[] { mode == 1 ? nullptr : mono.data(), mode == 2 ? nullptr : mode == 0 ? silent.data() : mono.data() };
            const float* duplicated[] {mono.data(), mono.data()};
            for (int block = 0; block < 260; ++block)
            {
                float peak = 0;
                for (int n = 0; n < 128; ++n)
                {
                    const float value = block >= 130 ? 0.0f : n == 3 ? std::numeric_limits<float>::quiet_NaN()
                        : n == 4 ? std::numeric_limits<float>::infinity() : n == 5 ? -1.25f
                        : static_cast<float>(std::sin((block * 128 + n) * 0.03) * 0.25);
                    mono[static_cast<std::size_t>(n)] = value;
                    if (std::isfinite(value)) peak = std::max(peak, std::abs(value));
                }
                reference.process(duplicated, 2, 128);
                engine.renderCapture(capture, inputs, 2, nullptr, 0, 128);
                expect(engine.inputRms.load() == reference.level() && engine.inputPeak.take() == peak,
                    "Mono selection/fallback raw RMS and peak exactly match duplicated stereo through nonfinite samples and silence");
            }
            expect(engine.inputRms.load() == 0 && engine.inputRawHeldPeak.peek() == 1.25f && engine.inputRawClip.get(),
                "Mono optimization preserves full-window silence, held peak and clipping history");
        }
    }
    template<class Expect> static void testSleepingChains(Expect expect)
    {
        AudioEngine engine;
        expect(engine.addChain("Second").wasOk(), "Create independent dormant chain");
        std::array<RateRejectingPlugin*, 2> plugins {};
        for (std::size_t c = 0; c < 2; ++c)
        {
            auto slot = std::make_unique<AudioEngine::PluginSlot>(engine.pluginChangeRevision);
            auto plugin = std::make_unique<RateRejectingPlugin>(); plugins[c] = plugin.get();
            expect(slot->runtime.install(std::move(plugin)).wasOk(), "Install counted synthetic FX");
            engine.chains[c]->slots.push_back(std::move(slot));
        }
        auto& capture = *engine.sessions[0];
        capture.rate.store(48000); capture.block.store(128); capture.scratch.setSize(2, 128);
        capture.authorized.store(true); capture.running.store(true); capture.routes = {0};
        capture.mappings[0] = {0, 1, false}; capture.meters[0].prepare(48000);
        auto& independent = *engine.sessions[1];
        independent.rate.store(48000); independent.block.store(128); independent.scratch.setSize(2, 128);
        independent.authorized.store(true); independent.running.store(true); independent.routes = {1, 2};
        independent.mappings[1] = {0, 1, false}; independent.mappings[2] = {2, 3, false};
        independent.meters[1].prepare(48000); independent.meters[2].prepare(48000);
        for (std::size_t r = 0; r < 3; ++r)
        {
            auto& route = engine.routes[r];
            route.config.chainId = engine.chains[r == 2 ? 1 : 0]->id;
            route.config.enabled = r != 2; route.enabled.store(r != 2);
            route.session.store(r == 0 ? 0 : 1); route.chain.store(r == 2 ? 1 : 0);
            route.gain.prepare(48000);
        }
        engine.prepareChains(48000, 128); engine.inputChannelMode.store(2);
        engine.inputGain.prepare(48000); engine.inputMeter.prepare(48000); engine.inputPostGainMeter.prepare(48000);
        juce::AudioBuffer<float> input(2, 128), output(4, 128);
        for (int n = 0; n < 128; ++n) { input.setSample(0, n, 0.25f); input.setSample(1, n, -0.125f); }
        const auto tick = [&]
        {
            capture.lastCallback.store(AudioEngine::nowMs()); output.clear();
            engine.renderCapture(capture, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 4, 128);
        };
        const auto enable = [&](int r, bool value)
        {
            auto config = engine.getOutputRoute(r); config.enabled = value;
            expect(engine.setOutputRoute(r, config).wasOk(), "Toggle output through production setter");
        };
        tick();
        expect(plugins[0]->processCalls == 1 && plugins[1]->processCalls == 0,
            "One shared chain renders once for fanout; unused chain does no FX work");
        enable(0, false); tick();
        expect(plugins[0]->processCalls == 2, "One surviving consumer keeps shared FX running");
        const auto epoch = engine.routes[1].transport.generation(); enable(1, false);
        tick(); tick();
        expect(plugins[0]->processCalls == 2 && plugins[1]->processCalls == 0
            && engine.inputRms.load() > 0 && engine.inputPostGainRms.load() > 0,
            "All outputs off suspends every FX while raw/postgain input meters continue");
        expect(engine.routes[1].transport.generation() != epoch, "Mute invalidates queued audio");
        enable(2, true); tick();
        expect(plugins[0]->processCalls == 2 && plugins[1]->processCalls == 1,
            "Enabling another chain wakes only its existing plugin instance");
        independent.fault.store(true); tick();
        expect(plugins[1]->processCalls == 1, "Failed output session does not consume FX CPU");
        independent.fault.store(false); tick();
        expect(plugins[1]->processCalls == 2, "Recovered output resumes retained FX state");
        independent.authorized.store(false); tick(); independent.authorized.store(true);
        independent.running.store(false); tick(); independent.running.store(true);
        expect(plugins[1]->processCalls == 2, "Unauthorized and stopped outputs leave their chain asleep");
        auto config = engine.getOutputRoute(2); config.chainId = engine.chains[0]->id;
        expect(engine.setOutputRoute(2, config).wasOk(), "Switch independent output to first chain");
        tick();
        expect(plugins[0]->processCalls == 3 && plugins[1]->processCalls == 2,
            "Route reassignment sleeps former chain and wakes new selection");
        expect(engine.chains[0]->slots[0]->runtime.setActive(false).wasOk(), "Inactive FX remains host-disabled");
        enable(0, true); tick();
        expect(plugins[0]->processCalls == 3 && output.getSample(0, 0) == 0.25f,
            "Waking a chain preserves slot activation and dry routing");
        expect(engine.chains[0]->slots[0]->runtime.setActive(true).wasOk(), "Restore FX activation");
        enable(0, false); enable(2, false);
        enable(1, true);
        const auto consume = [&]
        {
            output.clear(); engine.renderSession(independent, output.getArrayOfWritePointers(), 4, 128);
        };
        for (int n = 0; n < 60; ++n) { tick(); consume(); }
        expect(output.getMagnitude(0, 128) > 0.1f, "Production independent consumer primes and emits the test signal");
        mic_daw::ChainPreset preload;
        preload.slots.push_back({ "C:\\synthetic-missing\\preload.vst3", "saved", "VST3",
            juce::MemoryBlock("state", 5).toBase64Encoding(), false, true });
        AudioEngine::PluginScanCache scanCache;
        const auto generation = engine.routes[1].transport.generation();
        const auto activeCalls = plugins[0]->processCalls;
        expect(engine.preloadStartupSlots({engine.chains[1].get(), false, preload, {0}}, scanCache).wasOk(),
            "Preload the unassigned chain while the other chain supplies the independent output");
        tick(); consume();
        expect(plugins[0]->processCalls == activeCalls + 1 && output.getMagnitude(0, 128) > 0.1f
            && engine.routes[1].transport.generation() == generation,
            "Preload publication preserves the active FX instance, queued audio and output signal");
        for (int n = 0; n < 4; ++n) tick(); // Leave identifiable old audio queued.
        enable(1, false);
        const auto callsBeforeMute = plugins[0]->processCalls;
        const auto queuedBeforeMute = engine.routes[1].transport.queued();
        for (int n = 0; n < 5; ++n) { tick(); consume(); }
        expect(output.getMagnitude(0, 128) == 0 && plugins[0]->processCalls == callsBeforeMute
            && engine.routes[1].transport.queued() == queuedBeforeMute,
            "Muted production consumer emits silence and does not render FX or consume its old queue");
        input.clear(); enable(1, true);
        for (int n = 0; n < 60; ++n)
        {
            tick(); consume();
            expect(output.getMagnitude(0, 128) == 0, "Re-enabled independent output cannot replay old queued signal or filter history");
        }
        enable(1, false);
        for (int n = 0; n < 128; ++n) { input.setSample(0, n, 0.25f); input.setSample(1, n, -0.125f); }
        expect(engine.setDspSampleRate(44100).wasOk(), "Prepare mixed-rate sleep/wake case");
        for (int n = 0; n < 7; ++n) tick();
        enable(0, true); tick();
        mic_daw::SampleRateConverter forward, reverse;
        forward.prepare(48000, 44100, 128); reverse.prepare(44100, 48000, 120);
        juce::AudioBuffer<float> dsp(2, 120), expected(2, 128);
        forward.push(input.getReadPointer(0), input.getReadPointer(1), 128);
        const int converted = forward.pull(dsp.getWritePointer(0), dsp.getWritePointer(1), 120);
        reverse.push(dsp.getReadPointer(0), dsp.getReadPointer(1), converted);
        expect(reverse.pull(expected.getWritePointer(0), expected.getWritePointer(1), 128) == 128,
            "Mixed-rate reference fills the complete device block");
        for (int c = 0; c < 2; ++c)
            expect(std::equal(output.getReadPointer(c), output.getReadPointer(c) + 128, expected.getReadPointer(c)),
                "Mixed direct wake realigns input/return phase exactly without an extra queue");
    }
};

struct MainComponentTestAccess
{
    template<class Expect> static void testFxWindowMovement(Expect expect)
    {
        AudioEngineTestAccess::RateRejectingPlugin plugin;
        juce::LookAndFeel_V4 look;
        int closed = 0;
        MainComponent::PluginEditorWindow window(plugin, look, [&] { ++closed; }, [] {});
        expect(!window.receivedEditorInput(), "Opening an FX editor alone does not dirty private state");
        using Control = juce::Component::WindowControlKind;
        const auto caption = window.getTitleBarArea().getCentre().toFloat();
        expect(window.isShowing() && !window.isUsingNativeTitleBar()
            && window.findControlAtPoint(caption) == Control::client,
            "FX caption routes to component dragging rather than the native move loop");
        auto* close = window.getCloseButton();
        expect(close != nullptr && window.findControlAtPoint(close->getBounds().getCentre().toFloat()) == Control::close,
            "FX close remains a window control");
        const auto parent = static_cast<HWND>(window.getWindowHandle());
        const auto child = CreateWindowExW(0, L"STATIC", L"", WS_CHILD, 0, 0, 8, 8, parent, nullptr, nullptr, nullptr);
        expect(child != nullptr, "Create an isolated native FX control");
        if (child != nullptr)
        {
            PostMessageW(child, WM_KEYDOWN, VK_RIGHT, 0);
            juce::MessageManager::getInstance()->runDispatchLoopUntil(40);
            expect(window.receivedEditorInput(), "Native FX control input arms private-state saving");
            DestroyWindow(child);
        }
        // Feed JUCE component mouse events without moving the user's pointer.
        window.removeFromDesktop();
        const auto origin = window.getPosition();
        const auto event = [&](juce::Point<float> at, int mods)
        {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), at,
                juce::ModifierKeys(mods), 0, 0, 0, 0, 0, &window, &window, juce::Time(100),
                caption, juce::Time(99), 1, at != caption);
        };
        const auto left = juce::ModifierKeys::leftButtonModifier;
        juce::Component& component = window;
        component.mouseDown(event(caption, left));
        component.mouseDrag(event(caption + juce::Point<float>{32, 21}, left));
        component.mouseUp(event(caption, 0));
        expect(window.getPosition() == origin + juce::Point<int>{32, 21}, "FX title drag moves its window");
        window.closeButtonPressed();
        juce::MessageManager::getInstance()->runDispatchLoopUntil(25);
        expect(closed == 1 && !window.isVisible(), "FX close hides window and notifies host once");
    }

    template<class Expect> static void testDeferredStartup(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("startup-ui-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated startup fixture");
        juce::PropertiesFile::Options options;
        options.storageFormat = juce::PropertiesFile::storeAsXML;
        options.millisecondsBeforeSaving = -1;
        const auto file = root.getChildFile("test.settings");
        juce::PropertiesFile properties(file, options);
        AudioEngine source;
        expect(source.setInputGainDb(-9).wasOk() && source.saveSettings(properties).wasOk()
            && properties.save(), "Write stopped startup fixture");
        const auto before = file.loadFileAsString();
        {
            MainComponent console;
            console.settings = &properties;
            console.startStartup();
            expect(console.startupState == MainComponent::StartupState::pending
                && !console.bridgeToggle.isVisible() && !console.autoRecoverToggle.isVisible()
                && !console.bridgeToggle.isEnabled() && !console.saveButton.isEnabled()
                && console.saveStatusLabel.getText().contains("Restoring"),
                "Startup displays status and disables edits before deferred restore");
            const auto storedRun = properties.getValue("bridgeEnabled");
            const auto storedRecovery = properties.getValue("autoRecover");
            for (const auto* value : { "1", "true", "0", "false" })
            {
                const bool run = juce::String(value) == "1" || juce::String(value) == "true";
                properties.setValue("bridgeEnabled", value);
                properties.setValue("autoRecover", run ? "false" : "true");
                console.showStartupTransportPreferences();
                expect(console.bridgeToggle.isVisible() && console.bridgeToggle.getToggleState() == run
                    && console.autoRecoverToggle.isVisible() && console.autoRecoverToggle.getToggleState() != run
                    && !console.bridgeToggle.isEnabled() && !console.engine.isBridgeEnabled(),
                    "Loading shows saved choices without starting audio or enabling edits");
            }
            properties.setValue("bridgeEnabled", storedRun);
            properties.setValue("autoRecover", storedRecovery);
            expect(console.prepareToQuit(), "Closing before restore is allowed");
            juce::MessageManager::getInstance()->runDispatchLoopUntil(25);
            expect(console.startupState == MainComponent::StartupState::pending,
                "Queued startup cannot run after the initial console closes");
        }
        expect(file.loadFileAsString() == before, "Closing before restore preserves settings");
        {
            MainComponent console;
            console.settings = &properties;
            console.startStartup();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(25);
            expect(console.startupState == MainComponent::StartupState::ready
                && console.bridgeToggle.isVisible() && !console.bridgeToggle.getToggleState()
                && console.engine.getInputGainDb() == -9.0f && console.saveButton.isEnabled(),
                "Deferred startup restores the fixture and enables edits");
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("startup-ui-") && root.deleteRecursively(), "Remove isolated startup fixture");
    }

    template<class Expect> static void testStartupPreload(Expect expect)
    {
        juce::TemporaryFile temp(".settings");
        juce::PropertiesFile::Options options;
        options.millisecondsBeforeSaving = -1;
        options.doNotSave = true;
        juce::PropertiesFile properties(temp.getFile(), options);
        auto engine = std::make_unique<AudioEngine>();
        mic_daw::SettingsSnapshot snapshot;
        expect(engine->captureSettingsSnapshot(snapshot).wasOk(), "Capture an empty device-free startup");
        mic_daw::RoutingGraph graph;
        expect(mic_daw::decodeRoutingGraph(snapshot.properties["routingGraph"], graph).wasOk(), "Decode startup fixture");
        auto& slots = graph.chains.front().preset.slots;
        const auto state = juce::MemoryBlock("preload", 7).toBase64Encoding();
        slots.push_back({temp.getFile().withFileExtension(".vst3").getFullPathName(), "synthetic", "VST3", state, true, false});
        const auto configure = [&](bool run)
        {
            snapshot.properties.set("bridgeEnabled", run ? "1" : "0");
            snapshot.properties.set("routingGraph", mic_daw::encodeRoutingGraph(graph));
            expect(mic_daw::SettingsSnapshotCodec::applyToProperties(snapshot, properties).wasOk(), "Configure startup preload fixture");
        };
        configure(true);
        int preloads = 0;
        const auto checkPreload = [&]
        {
            ++preloads;
            expect(engine->isBridgeEnabled() && engine->getPluginSlots().front().restoreError == "Waiting to preload",
                "Run starts before remaining FX are opened");
            mic_daw::ChainPreset saved;
            expect(engine->captureChainPreset(saved).wasOk() && saved.slots.size() == 1
                && saved.slots[0].stateBase64 == state && saved.slots[0].bypassed && !saved.slots[0].active,
                "Pending FX retain the saved bytes, activation and bypass");
        };
        bool reportedSlot = false, reportedReady = false;
        expect(engine->restoreSettings(properties, checkPreload, [&](const auto& stage, int done, int total)
        {
            if (stage.startsWith("Loading ")) reportedSlot = done == 0 && total == 1 && preloads == 1;
            if (stage == "Effects ready") reportedReady = done == 1 && total == 1;
        }).wasOk() && preloads == 1 && reportedSlot && reportedReady
            && engine->getPluginSlots().front().restoreError != "Waiting to preload",
            "Remaining FX are preloaded before startup returns, including missing-file handling");
        configure(false);
        expect(engine->restoreSettings(properties, checkPreload).wasOk() && preloads == 1 && !engine->isBridgeEnabled(),
            "Run Off restores everything in one pass without opening audio");
        juce::TemporaryFile invalid(".vst3");
        expect(invalid.getFile().createDirectory().wasOk(), "Create an empty VST bundle for a late failure");
        slots[0].path = invalid.getFile().getFullPathName();
        configure(true);
        expect(engine->restoreSettings(properties, checkPreload).failed() && !engine->isBridgeEnabled() && preloads == 2,
            "Failed late load stops the bridge");
        mic_daw::ChainPreset retained;
        expect(engine->captureChainPreset(retained).wasOk() && retained.slots.size() == 1
            && retained.slots.front().path == slots[0].path && retained.slots.front().stateBase64 == state
            && properties.getValue("routingGraph") == snapshot.properties["routingGraph"],
            "Late failure preserves the saved graph and recovery state");
        expect(invalid.getFile().deleteFile(), "Remove empty test bundle");
    }

    template<class Expect> static void testGlobalPreferences(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("global-prefs-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated global preference fixture");
        juce::PropertiesFile::Options options;
        options.storageFormat = juce::PropertiesFile::storeAsXML;
        options.millisecondsBeforeSaving = -1;
        const auto file = root.getChildFile("MicVstBridge.settings");
        {
            juce::PropertiesFile properties(file, options);
            MainComponent main(true);
            main.settings = &properties;
            auto* effect = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            expect(main.createPreset("First", false).wasOk(), "Create named preset");
            const auto named = main.presetEntries.front().file;
            const auto bytes = named.loadFileAsString();
            for (const auto* key : { "uiTheme", "dspSampleRate", "autoRecover", "bridgeEnabled" })
                expect(!bytes.contains(key), "New named preset omits global values");
            mic_daw::SettingsSnapshot legacy;
            expect(mic_daw::SettingsSnapshotCodec::read(named, legacy).failed(), "Canonical reader still requires complete global transport values");
            expect(main.captureFullSettings(legacy).wasOk(), "Capture historical full preset");
            const auto old = named.getSiblingFile("preset-Old.settings");
            expect(mic_daw::SettingsSnapshotCodec::write(old, legacy).wasOk(), "Write historical preset format");
            main.themeBox.setSelectedId(2, juce::sendNotificationSync);
            main.dspRateBox.setSelectedId(44100, juce::sendNotificationSync);
            effect->setLatencySamples(441);
            expect(main.engine.getPluginSlots().front().reportedLatencySamples == 441,
                "A rate-dependent latency report updates the display");
            main.bridgeToggle.setToggleState(true, juce::dontSendNotification);
            main.bridgeToggle.onClick();
            main.autoRecoverToggle.setToggleState(false, juce::dontSendNotification);
            main.autoRecoverToggle.onClick();
            main.observePluginChanges();
            expect(main.globalPreferenceSave.pending() && !main.presetModified, "Global edits schedule an independent current-settings save");
            main.confirmSettingsLoad(old);
            expect(main.selectedPresetName == "Old" && main.engine.isBridgeEnabled()
                && !main.engine.isAutoRecoverEnabled() && main.engine.getDspSampleRate() == 44100
                && main.currentTheme == mic_daw::UiTheme::light, "Legacy switch preserves unsaved live global values");
            main.confirmSettingsLoad(named);
            expect(!main.presetModified && main.selectedPresetName == "First" && named.loadFileAsString() == bytes
                && main.prepareToQuit(), "Global-only edits switch and close without prompting");
        }
        {
            juce::PropertiesFile properties(file, options);
            AudioEngine restored;
            expect(restored.restoreSettings(properties).wasOk() && restored.isBridgeEnabled()
                && !restored.isAutoRecoverEnabled() && restored.getDspSampleRate() == 44100
                && mic_daw::readUiTheme(properties.getAllProperties()) == mic_daw::UiTheme::light,
                "Restart restores the four latest global preferences after normal exit");
        }
        {
            const auto current = root.getChildFile("independent.settings");
            juce::PropertiesFile properties(current, options);
            auto console = std::make_unique<MainComponent>(true);
            auto& main = *console;
            main.settings = &properties;
            auto* effect = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            const auto changeRun = [&](bool enabled)
            {
                main.bridgeToggle.setToggleState(enabled, juce::dontSendNotification);
                main.bridgeToggle.onClick();
                main.globalPreferenceSave.changed(juce::Time::getMillisecondCounterHiRes() - 6000);
            };
            changeRun(true);
            main.timerCallback();
            expect(current.existsAsFile() && !main.globalPreferenceSave.pending(),
                "First preference save establishes a complete current file");
            mic_daw::SettingsSnapshot committed;
            expect(mic_daw::SettingsSnapshotCodec::read(current, committed).wasOk()
                && committed.properties["bridgeEnabled"] == "1", "First file has the requested Run state");
            int captures = 0;
            effect->onSnapshot = [&] { ++captures; };
            effect->stateText = "unsaved-live-state";
            for (const bool enabled : { false, true })
            {
                const auto before = current.loadFileAsString();
                changeRun(enabled);
                // A real FX state notification re-arms the graph debounce on this tick.
                effect->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
                main.timerCallback();
                juce::PropertiesFile reopened(current, options);
                auto restart = std::make_unique<AudioEngine>();
                expect(restart->restoreSettings(reopened).wasOk() && restart->isBridgeEnabled() == enabled,
                    "Restart sees the latest Run choice even with a continuously dirty FX graph");
                expect(captures == 0 && main.autosave.pending() && !main.globalPreferenceSave.pending()
                    && reopened.getValue("routingGraph") == committed.properties["routingGraph"],
                    "Preference write preserves committed FX bytes without touching live plugin state");
                expect(current.getSiblingFile("independent.settings.bak").loadFileAsString() == before,
                    "Preference save retains the prior canonical generation");
            }
            const auto valid = current.loadFileAsString();
            const auto backup = current.getSiblingFile("independent.settings.bak");
            const auto previousBackup = backup.loadFileAsString();
            expect(current.replaceWithText("invalid"), "Inject unreadable preference baseline");
            changeRun(false);
            main.timerCallback();
            expect(main.globalPreferenceSave.pending() && current.loadFileAsString() == "invalid"
                && backup.loadFileAsString() == previousBackup, "Failed preference save keeps originals and retries");
            expect(current.replaceWithText(valid), "Restore isolated valid baseline");
            main.globalPreferenceSave.retry(juce::Time::getMillisecondCounterHiRes() - 2000);
            main.timerCallback();
            expect(!main.globalPreferenceSave.pending() && !properties.getBoolValue("bridgeEnabled", true),
                "Retry commits the latest preference once the file is readable");
            effect->onSnapshot = {};
        }
        expect(root.isAChildOf(juce::File::getCurrentWorkingDirectory()) && root.getFileName().startsWith("global-prefs-")
            && root.deleteRecursively(), "Remove isolated global preference fixture");
    }

    template<class Expect> static void testChainLibrary(Expect expect)
    {
        MainComponent main(true);
        for (int i = 1; i < AudioEngine::kMaxChains; ++i)
        {
            expect(main.addChainButton.isEnabled(), "UI permits stored chains beyond two");
            main.addChainButton.onClick();
        }
        expect(main.chainBox.getNumItems() == AudioEngine::kMaxChains
            && !main.addChainButton.isEnabled() && !main.duplicateChainButton.isEnabled(),
            "UI selectors and add/duplicate admission agree at the library ceiling");
        main.chainBox.setSelectedItemIndex(8, juce::sendNotificationSync);
        expect(main.engine.getSelectedChainId() == main.displayedChainIds[8], "High-index editor selection uses stable chain ID");
        main.removeChainButton.onClick();
        expect(main.chainBox.getNumItems() == AudioEngine::kMaxChains - 1
            && main.addChainButton.isEnabled() && main.duplicateChainButton.isEnabled(),
            "Removing an unused stored chain re-enables creation and duplication");
        main.duplicateChainButton.onClick();
        expect(main.chainBox.getNumItems() == AudioEngine::kMaxChains && !main.addChainButton.isEnabled(),
            "UI duplication publishes a new selectable stored chain");
    }
    struct ObservedProperties final : juce::PropertiesFile
    {
        using juce::PropertiesFile::PropertiesFile;
        std::function<void()> afterPropertyChange;
        void propertyChanged() override
        {
            juce::PropertiesFile::propertyChanged();
            if (afterPropertyChange) afterPropertyChange();
        }
    };
    template<class Expect> static void testNewAndReselect(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-leave-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create New and reselect fixtures");
        for (const bool creating : { false, true }) for (const int choice : { 0, 1, 2 })
        {
            const auto folder = root.getChildFile(juce::String(creating ? "new-" : "reselect-") + juce::String(choice));
            expect(folder.createDirectory().wasOk(), "Create isolated preset-leave folder");
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            juce::PropertiesFile properties(folder.getChildFile("MicVstBridge.settings"), options);
            MainComponent main(true); main.settings = &properties;
            expect(main.engine.setInputGainDb(-9).wasOk() && main.createPreset("Source", false).wasOk(), "Save source for New or reselect");
            const auto source = main.presetEntries[0].file;
            const auto original = source.loadFileAsString();
            expect(main.engine.setInputGainDb(-6).wasOk(), "Modify source before leaving");
            main.observePluginChanges();
            std::function<void(int)> answer;
            main.presentPresetExitPrompt = [&](const auto&, auto completion) { answer = std::move(completion); };
            int creates = 0;
            if (creating)
            {
                main.settingsFileBusy = main.chooserBusy = true; ++main.settingsFileGeneration;
                main.confirmPresetLeave("creating a new preset", [&](MainComponent::LeaveChoice decision)
                {
                    ++creates;
                    if (decision == MainComponent::LeaveChoice::save) expect(main.saveSelectedPreset().wasOk(), "Save source before New");
                    expect(main.createPreset("Empty", true, decision == MainComponent::LeaveChoice::discard).wasOk(), "New completes after leave decision");
                    main.finishSettingsFileOperation();
                });
            }
            else
            {
                main.presetBox.setSelectedId(1, juce::dontSendNotification);
                main.loadPreset();
            }
            expect(answer && main.chooserBusy, "New and dirty current reselect both ask before leaving");
            answer(choice);
            expect(!main.chooserBusy && !main.settingsFileBusy, "Leave decision releases controls");
            expect(main.selectedPresetName == (creating && choice != 0 ? "Empty" : "Source"), "New Cancel and reselect retain correct association");
            expect(main.engine.getInputGainDb() == (!creating && choice == 2 ? -9.0f : -6.0f),
                "Same-source No restores old bytes; Yes retains freshly saved state; New keeps gain");
            if (choice == 1)
            {
                mic_daw::SettingsSnapshot saved;
                expect(mic_daw::SettingsSnapshotCodec::read(source, saved, mic_daw::SettingsScope::namedPreset).wasOk()
                    && saved.properties["inputGainDb"].getFloatValue() == -6.0f, "Yes updates source before New or same-name reload");
            }
            else expect(source.loadFileAsString() == original, "No and Cancel never update the source named preset");
            if (creating) expect(creates == (choice == 0 ? 0 : 1), "Cancelled New never creates its target");
        }
        {
            const auto folder = root.getChildFile("new-final-veto");
            expect(folder.createDirectory().wasOk(), "Create New final-veto fixture");
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            ObservedProperties properties(folder.getChildFile("MicVstBridge.settings"), options);
            MainComponent main(true); main.settings = &properties;
            auto* plugin = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            expect(main.createPreset("Source", false).wasOk(), "Save source before final New notification");
            bool notified = false;
            properties.afterPropertyChange = [&]
            {
                if (notified || properties.getValue("selectedPresetName") != "Empty") return;
                notified = true; plugin->stateText = "newer-source-after-new-file";
                plugin->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            };
            expect(main.createPreset("Empty", true).failed() && notified && main.selectedPresetName == "Source"
                && main.engine.getPlugin(0) == plugin && main.presetModified, "Late New notification retains live source and reports failure");
            mic_daw::SettingsSnapshot restored;
            expect(mic_daw::SettingsSnapshotCodec::read(properties.getFile(), restored).wasOk()
                && restored.properties["selectedPresetName"] == "Source" && restored.properties["presetModified"] == "1",
                "New final veto restores canonical source association and dirty flag");
            const auto presets = folder.getChildFile("presets");
            expect(!presets.getChildFile("preset-Empty.settings").existsAsFile()
                && presets.getChildFile("deleted").findChildFiles(juce::File::findFiles, true, "preset-Empty.settings").size() == 1,
                "Aborted New archives created target rather than leaving a successful-looking named preset");
            properties.afterPropertyChange = {};
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("preset-leave-") && root.deleteRecursively(), "Remove isolated leave fixtures");
    }
    template<class Expect> static void testPresetSwitching(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-switch-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated preset switch fixtures");
        for (const auto mode : { "cancel", "yes", "no", "clean", "save-failure", "late-change", "invalid-target",
                "yes-checkpoint-late", "clean-checkpoint-late", "no-checkpoint-late", "checkpoint-failure",
                "yes-final-late", "clean-final-late", "no-final-late", "yes-final-late-running" })
        {
            const juce::String kind(mode);
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            const auto file = root.getChildFile(kind).getChildFile("MicVstBridge.settings");
            expect(file.getParentDirectory().createDirectory().wasOk(), "Create isolated switch settings folder");
            ObservedProperties properties(file, options);
            MainComponent main(true); main.settings = &properties;
            expect(main.engine.setInputGainDb(-3).wasOk() && main.createPreset("Target", false).wasOk(), "Create target preset");
            const auto target = main.presetEntries[0].file;
            const bool clean = kind == "clean" || kind.startsWith("clean-") || kind == "checkpoint-failure";
            const bool checkpointLate = kind.contains("checkpoint-late");
            const bool finalLate = kind.contains("final-late");
            const bool feedback = kind == "clean" || kind == "yes";
            auto* plugin = feedback || kind == "late-change" || checkpointLate || finalLate || kind == "checkpoint-failure"
                ? AudioEngineTestAccess::installSnapshotPlugin(main.engine) : nullptr;
            const bool running = kind.endsWith("-running");
            AudioEngineTestAccess::logicalRun(main.engine, running); // no selected devices or streams
            expect(main.engine.setInputGainDb(-9).wasOk() && main.createPreset("Source", false).wasOk(), "Create source preset");
            juce::File source;
            for (const auto& entry : main.presetEntries) if (entry.name == "Source") source = entry.file;
            const auto oldNamed = source.loadFileAsString();
            if (feedback)
            {
                AudioEngineTestAccess::prepareFeedback(main.engine);
                AudioEngineTestAccess::renderFeedback(main.engine);
                plugin->getHostedParameter(0)->setValueNotifyingHost(0.25f);
                main.observePluginChanges();
                expect(!main.presetModified && plugin->processCalls == 1, "Audio feedback alone leaves a named preset clean");
                if (!clean)
                {
                    main.engine.setPluginEditorInteraction(plugin, true);
                    plugin->getHostedParameter(0)->setValueNotifyingHost(0.8f);
                    main.observePluginChanges();
                    main.engine.setPluginEditorInteraction(plugin, false);
                    expect(main.presetModified, "A user edit to the same parameter still marks the preset dirty");
                }
            }
            if (!clean)
            {
                expect(main.engine.setInputGainDb(-6).wasOk(), "Modify current source gain");
                main.observePluginChanges();
            }
            expect(main.saveSettingsNow().wasOk(), "Persist current source association");
            const auto oldCurrent = file.loadFileAsString();
            if (kind == "save-failure") expect(source.replaceWithText("invalid"), "Inject isolated named write failure");
            if (kind == "invalid-target") expect(target.replaceWithText("invalid"), "Inject isolated target read failure");
            int prompts = 0, errors = 0;
            std::function<void(int)> answer;
            main.presentError = [&](const auto&, const auto&) { ++errors; };
            main.presentPresetExitPrompt = [&](const auto& optionsToShow, auto completion)
            {
                ++prompts; answer = std::move(completion);
                expect(optionsToShow.getTitle() == "Save preset before switching?"
                    && optionsToShow.getMessage().contains("Source") && optionsToShow.getNumButtons() == 3
                    && optionsToShow.getButtonText(0) == "Yes" && optionsToShow.getButtonText(1) == "No"
                    && optionsToShow.getButtonText(2) == "Cancel", "Switch question names source and offers Yes No Cancel");
            };
            int reads = 0;
            if (plugin) plugin->afterSnapshot = [&]
            {
                if (feedback) { AudioEngineTestAccess::renderFeedback(main.engine); return; }
                // Save-on-switch now uses the drained checkpoint for the named
                // save, so the first read is also the Yes checkpoint boundary.
                if (kind == "checkpoint-failure" || finalLate || ++reads != 1) return;
                plugin->stateText = "changed-during-switch-save";
                plugin->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            };
            bool notified = false;
            if (finalLate) properties.afterPropertyChange = [&]
            {
                if (notified || properties.getValue("selectedPresetName") != "Target") return;
                notified = true; plugin->stateText = "changed-after-target-write";
                plugin->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            };
            if (kind == "checkpoint-failure") plugin->onSnapshot = [plugin] { plugin->failState = true; };
            const auto select = [&](const juce::String& name)
            {
                for (std::size_t i = 0; i < main.presetEntries.size(); ++i)
                    if (main.presetEntries[i].name == name)
                    { main.presetBox.setSelectedId(static_cast<int>(i + 1), juce::dontSendNotification); break; }
                main.loadPreset();
            };
            select("Target");
            if (!clean && kind != "invalid-target")
            {
                expect(prompts == 1 && answer && main.chooserBusy && main.settingsFileBusy
                    && main.selectedPresetName == "Source" && main.presetBox.getText().startsWith("Source"),
                    "Pending switch preserves source selection and blocks conflicting operations");
                main.loadPreset();
                expect(prompts == 1 && !main.prepareToQuit(), "Repeated switch or close cannot overlap switch question");
                expect(file.loadFileAsString() == oldCurrent, "Unanswered switch does not write current settings");
                answer(kind == "cancel" ? 0 : kind.startsWith("no") ? 2 : 1);
            }
            const bool switched = kind == "yes" || kind.startsWith("no") || kind == "clean";
            expect(!main.chooserBusy && !main.settingsFileBusy && main.selectedPresetName == (switched ? "Target" : "Source"),
                "Switch either commits target or restores source controls");
            expect(main.engine.getInputGainDb() == (switched ? -3.0f : clean ? -9.0f : -6.0f),
                "Cancel or failed save retains current gain; successful switch applies target gain");
            if (kind == "cancel" || kind == "invalid-target" || kind == "save-failure")
                expect(file.loadFileAsString() == oldCurrent, "Cancelled or failed switch retains exact canonical bytes");
            if (kind == "no" || kind == "cancel" || kind == "clean" || kind == "invalid-target")
                expect(source.loadFileAsString() == oldNamed, "No Cancel clean and failed read never overwrite source named preset");
            if (kind == "yes")
            {
                mic_daw::SettingsSnapshot saved;
                expect(mic_daw::SettingsSnapshotCodec::read(source, saved, mic_daw::SettingsScope::namedPreset).wasOk()
                    && saved.properties["inputGainDb"].getFloatValue() == -6.0f,
                    "Yes saves source changes before selecting target");
            }
            if (switched)
                expect(!main.presetModified && file.getParentDirectory().getChildFile("settings-recovery")
                    .findChildFiles(juce::File::findDirectories, false).size() > 0,
                    "Successful switch retains old-state recovery and selects clean target");
            if (kind == "late-change" || (checkpointLate && !switched)) expect(main.presetModified, "Newer changes during save or checkpoint veto switch");
            if (finalLate && !switched)
            {
                mic_daw::SettingsSnapshot restored;
                expect(notified && main.presetModified && main.engine.getPlugin(0) == plugin
                    && mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk()
                    && restored.properties["selectedPresetName"] == "Source"
                    && restored.properties["presetModified"] == "1", "Final-write notification veto restores canonical source and retains live FX");
                mic_daw::DecodedSettingsSnapshot decoded;
                const juce::String newest = "changed-after-target-write";
                const auto expected = juce::MemoryBlock(newest.toRawUTF8(), newest.getNumBytesAsUTF8()).toBase64Encoding();
                expect(mic_daw::SettingsSnapshotCodec::decode(restored, decoded).wasOk()
                    && !decoded.graph.chains[0].preset.slots.empty()
                    && decoded.graph.chains[0].preset.slots[0].stateBase64 == expected
                    && restored.properties["bridgeEnabled"] == (running ? "1" : "0")
                    && main.engine.isBridgeEnabled() == running,
                    "Final veto restores exact newest FX bytes and prior logical Run state without opening devices");
            }
            if (kind == "save-failure" || kind == "invalid-target") expect(errors == 1, "Switch failure reports one useful error");
            if (kind == "clean") expect(prompts == 0, "Clean preset switches immediately without generic confirmation");
            properties.afterPropertyChange = {};
            if (plugin && main.engine.getPlugin(0) == plugin) { plugin->afterSnapshot = {}; plugin->onSnapshot = {}; plugin->failState = false; }
        }
        for (const auto theme : { mic_daw::UiTheme::dark, mic_daw::UiTheme::light })
        {
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            const auto folder = root.getChildFile(theme == mic_daw::UiTheme::dark ? "dark" : "light");
            expect(folder.createDirectory().wasOk(), "Create switch-dialog preview fixture");
            juce::PropertiesFile properties(folder.getChildFile("MicVstBridge.settings"), options);
            MainComponent main(true); main.settings = &properties;
            expect(main.createPreset("Target", false).wasOk() && main.createPreset("Source", false).wasOk(), "Create dialog preview presets");
            main.applyTheme(theme); main.engine.setInputGainDb(-4); main.settingsChanged();
            for (std::size_t i = 0; i < main.presetEntries.size(); ++i)
                if (main.presetEntries[i].name == "Target") main.presetBox.setSelectedId(static_cast<int>(i + 1), juce::dontSendNotification);
            main.loadPreset();
            expect(main.presetExitDialog != nullptr, "Actual production switch question opens in each theme");
            if (main.presetExitDialog)
            {
                const auto preview = main.presetExitDialog->createComponentSnapshot(main.presetExitDialog->getLocalBounds(), true, 1.5f);
                juce::FileOutputStream image(juce::File::getCurrentWorkingDirectory().getChildFile(
                    theme == mic_daw::UiTheme::dark ? "preset-switch-dark.png" : "preset-switch-light.png"));
                expect(image.openedOk() && image.setPosition(0) && image.truncate().wasOk()
                    && juce::PNGImageFormat().writeImageToStream(preview, image), "Render actual English switch question");
                main.presetExitDialog->exitModalState(0);
                juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
                expect(!main.presetExitDialog && !main.chooserBusy && main.selectedPresetName == "Source",
                    "Actual Cancel leaves source preset selected and releases controls");
            }
        }
        expect(root.isAChildOf(juce::File::getCurrentWorkingDirectory()) && root.getFileName().startsWith("preset-switch-")
            && root.deleteRecursively(), "Remove isolated preset switch fixtures");
    }
    template<class Expect> static void testFinalQuitRevisions(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-final-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create final-save revision fixtures");
        for (const bool running : {false, true}) for (const int changedRead : {1, 2}) for (const bool discard : {false, true})
        {
            const auto caseName = juce::String(running ? "running-" : "stopped-") + juce::String(changedRead) + (discard ? "-no" : "-clean");
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            juce::PropertiesFile properties(root.getChildFile(caseName).getChildFile("MicVstBridge.settings"), options);
            MainComponent main(true); main.settings = &properties;
            auto* plugin = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            AudioEngineTestAccess::logicalRun(main.engine, running); // no configured devices or streams
            expect(main.createPreset("Final", false).wasOk() && !main.presetModified, "Prepare clean named final-save fixture");
            int reads = 0;
            plugin->afterSnapshot = [&]
            {
                if (++reads == changedRead)
                {
                    plugin->stateText = "final-new-state";
                    plugin->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
                }
            };
            if (discard)
            {
                std::function<void(int)> answer;
                main.engine.setInputGainDb(-4); main.settingsChanged();
                main.presentPresetExitPrompt = [&](const auto&, auto completion) { answer = std::move(completion); };
                bool allowed = false;
                main.requestApplicationQuit = [&] { allowed = main.prepareToQuit(); };
                expect(!main.prepareToQuit() && answer, "No still requires an explicit user answer");
                answer(2);
                expect(allowed && main.shutdownSnapshotCommitted, "No allows newer final-save changes to remain outside named preset");
            }
            else
            {
                expect(!main.prepareToQuit() && main.presetModified && !main.shuttingDown
                    && !main.shutdownSnapshotCommitted && main.engine.isBridgeEnabled() == running,
                    "A change in either final canonical read vetoes quit and restores prior Run state");
                expect(properties.getBoolValue("presetModified"), "Final-save veto persists dirty association");
                plugin->afterSnapshot = {};
                expect(main.saveSelectedPreset().wasOk() && !main.presetModified, "Save latest state after final-save veto");
                expect(main.prepareToQuit() && main.shutdownSnapshotCommitted,
                    "Stable running quit ignores the global transport stop");
            }
            plugin->afterSnapshot = {};
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("preset-final-") && root.deleteRecursively(), "Remove isolated final-save fixtures");
    }
    template<class Expect> static void testRedundantPresetNotifications(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-notices-" + juce::Uuid().toString());
        juce::PropertiesFile::Options options;
        options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
        for (const auto mode : { 0, 1, 2 })
        {
            auto folder = root.getChildFile(juce::String(mode));
            juce::PropertiesFile properties(folder.getChildFile("test.settings"), options);
            MainComponent main(true); main.settings = &properties;
            expect(main.engine.setInputGainDb(-3).wasOk() && main.createPreset("Target", false).wasOk(), "Create notice target");
            auto* fx = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            expect(main.engine.setInputGainDb(-8).wasOk() && main.createPreset("Source", false).wasOk(), "Create notice source");
            const auto notify = [fx] { fx->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true)); };
            notify();
            fx->afterSnapshot = notify; // many FX announce the same bytes on every state read
            main.engine.setInputGainDb(-4);
            if (mode != 2) main.engine.setInputGainDb(-8);
            main.observePluginChanges();
            if (mode == 0)
            {
                expect(main.prepareToQuit() && !main.presetExitDialog, "Reverted gain and redundant private notifications quit without a prompt");
                continue;
            }
            for (std::size_t i = 0; i < main.presetEntries.size(); ++i)
                if (main.presetEntries[i].name == "Target") main.presetBox.setSelectedId(static_cast<int>(i + 1), juce::sendNotificationAsync);
            main.settingsChanged(); // a queued UI choice must survive a simultaneous dirty-label refresh
            juce::MessageManager::getInstance()->runDispatchLoopUntil(40);
            expect((main.presetExitDialog != nullptr) == (mode == 2), "Only the changed source prompts on switching");
            if (main.presetExitDialog)
            {
                main.presetExitDialog->triggerButtonClick("Yes");
                juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
            }
            expect(main.selectedPresetName == "Target" && main.engine.getInputGainDb() == -3 && !main.presetModified,
                "Actual combo and Yes button finish on the requested target despite repeated identical FX notifications");
            mic_daw::SettingsSnapshot saved;
            expect(mic_daw::SettingsSnapshotCodec::read(folder.getChildFile("presets/preset-Source.settings"), saved, mic_daw::SettingsScope::namedPreset).wasOk()
                && saved.properties["inputGainDb"].getFloatValue() == (mode == 2 ? -4 : -8), "Source named bytes reflect the leave choice");
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory() && root.getFileName().startsWith("preset-notices-")
            && root.deleteRecursively(), "Remove isolated notification fixtures");
    }
    template<class Expect> static void testPresetSaveRevisions(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-revision-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated revision regression fixture");
        for (const bool saveAs : { false, true })
        {
            juce::PropertiesFile::Options options;
            options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
            const auto file = root.getChildFile(saveAs ? "save-as" : "save").getChildFile("MicVstBridge.settings");
            juce::PropertiesFile properties(file, options);
            MainComponent main(true); main.settings = &properties;
            auto* plugin = AudioEngineTestAccess::installSnapshotPlugin(main.engine);
            expect(main.createPreset("Original", false).wasOk() && !main.presetModified, "Stable snapshot starts clean");
            const juce::String target = saveAs ? "Copy" : "Original";
            const auto notifyNewState = [&]
            {
                plugin->stateText = plugin->stateText == "newer-state" ? "latest-state" : "newer-state";
                plugin->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            };
            // Real plugin notification after the bytes were copied, still inside
            // capture. Completion must conservatively retain this newer revision.
            bool armed = true;
            plugin->afterSnapshot = [&] { if (armed) { armed = false; notifyNewState(); } };
            const auto saved = saveAs ? main.createPreset(target, false) : main.saveSelectedPreset();
            plugin->afterSnapshot = {};
            const auto preset = file.getParentDirectory().getChildFile("presets/preset-" + target + ".settings");
            mic_daw::SettingsSnapshot named;
            mic_daw::DecodedSettingsSnapshot decoded;
            juce::MemoryBlock blob;
            expect(saved.wasOk() && main.presetModified && main.presetBox.getText() == target + " *",
                "Save and Save As retain star when FX notifies after copying its state");
            expect(mic_daw::SettingsSnapshotCodec::read(preset, named, mic_daw::SettingsScope::namedPreset).wasOk()
                && mic_daw::SettingsSnapshotCodec::decode(named, decoded, mic_daw::SettingsScope::namedPreset).wasOk(), "Read actual saved revision fixture");
            if (!decoded.graph.chains.empty() && !decoded.graph.chains[0].preset.slots.empty())
                blob.fromBase64Encoding(decoded.graph.chains[0].preset.slots[0].stateBase64);
            expect(juce::String::fromUTF8(static_cast<const char*>(blob.getData()), static_cast<int>(blob.getSize())) == "current-state"
                && plugin->stateText == "newer-state", "Named bytes differ from newer running state in regression");
            main.observePluginChanges();
            expect(main.presetModified, "Observer cannot acknowledge the newer notification as saved");
            expect(main.saveSettingsNow().wasOk() && properties.getBoolValue("presetModified")
                && properties.getValue("selectedPresetName") == target, "Canonical autosave retains dirty association");
            {
                MainComponent reopened(true); reopened.settings = &properties;
                reopened.restorePresetAssociation(); reopened.refreshPresets();
                expect(reopened.presetModified && reopened.selectedPresetName == target, "Restart presentation keeps unsaved named state");
                reopened.settings = nullptr;
            }
            expect(main.saveSelectedPreset().wasOk() && !main.presetModified, "A stable retry saves latest state and clears star");

            // Separate production capture/store/completion phases to inject the
            // exact post-capture, pre-completion interleaving without a timing race.
            const auto revision = main.engine.getPluginChangeRevision();
            mic_daw::SettingsSnapshot captured;
            expect(main.captureFullSettings(captured).wasOk(), "Capture split-phase regression snapshot");
            captured.properties.remove(juce::StringRef("selectedPresetName"));
            captured.properties.remove(juce::StringRef("presetModified"));
            notifyNewState();
            expect(mic_daw::FullPresetStore(preset.getParentDirectory()).update({target, preset}, captured).wasOk(),
                "Persist already-captured bytes after newer notification");
            main.presetSaved(target, revision, captured);
            expect(main.presetModified && main.presetBox.getText().endsWith(" *"), "Completion cannot swallow a post-capture notification");

            int prompts = 0, quits = 0; std::function<void(int)> answer;
            main.presentPresetExitPrompt = [&](const auto&, auto completion) { ++prompts; answer = std::move(completion); };
            main.requestApplicationQuit = [&] { ++quits; };
            int lateSaveErrors = 0;
            main.presentError = [&](const auto& title, const auto&) { if (title == "Could not finish saving") ++lateSaveErrors; };
            expect(!main.prepareToQuit() && prompts == 1, "Newer state still requires exit question");
            armed = true;
            plugin->afterSnapshot = [&] { if (armed) { armed = false; notifyNewState(); } };
            answer(1);
            plugin->afterSnapshot = {};
            expect(lateSaveErrors == 1 && main.presetModified && !main.presetQuitApproved && quits == 0 && !main.shuttingDown,
                "Exit Yes keeps window open if save itself acquires newer changes");
            expect(!main.prepareToQuit() && prompts == 2, "A subsequent close still asks about unsaved state");
            // Also cover the narrow interval after a clean Yes-save and before
            // the application's recursive quit check.
            bool quitAllowed = true;
            main.requestApplicationQuit = [&] { ++quits; notifyNewState(); quitAllowed = main.prepareToQuit(); };
            const auto previousAnswer = answer;
            previousAnswer(1);
            expect(quits == 1 && !quitAllowed && prompts == 3 && main.presetModified && !main.presetQuitApproved,
                "Yes cannot preapprove a notification arriving immediately after successful save");
            answer(0);
            expect(!main.shuttingDown && main.presetModified, "Cancel preserves latest changes after repeated save questions");
            expect(!main.prepareToQuit() && prompts == 4, "Close after Cancel asks again");
            main.requestApplicationQuit = [&] { quitAllowed = main.prepareToQuit(); };
            answer(2);
            expect(quitAllowed && main.shutdownSnapshotCommitted, "Explicit No can still close and preserve current autosave");
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("preset-revision-") && root.deleteRecursively(), "Remove isolated revision regression tree");
    }
    template<class Expect> static void testPresets(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-ui-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated preset UI fixture");
        juce::PropertiesFile::Options options;
        options.storageFormat = juce::PropertiesFile::storeAsXML; options.millisecondsBeforeSaving = -1;
        for (const auto choice : { 0, 1, 2 })
        {
            const auto file = root.getChildFile(juce::String(choice)).getChildFile("MicVstBridge.settings");
            expect(file.getParentDirectory().createDirectory().wasOk(), "Create isolated settings directory");
            {
                juce::PropertiesFile properties(file, options);
                MainComponent main(true); main.settings = &properties;
                expect(main.createPreset("Broadcast", false).wasOk(), "Save As captures actual production full state");
                const auto preset = main.presetEntries[0].file;
                const auto original = preset.loadFileAsString();
                expect(main.saveSettingsNow().wasOk(), "Persist clean named association");
                properties.setValue("presetModified", true);
                main.restorePresetAssociation();
                expect(!main.presetModified, "Clear a stale saved edit flag when named contents match");
                expect(main.engine.setInputGainDb(-9).wasOk(), "Edit current gain");
                main.settingsChanged();
                main.observePluginChanges();
                // Exercise the production debounce save, with only its clock advanced.
                main.autosave.changed(juce::Time::getMillisecondCounterHiRes() - 6000);
                main.timerCallback();
                main.restorePresetAssociation();
                expect(!main.autosave.pending() && main.presetModified && preset.loadFileAsString() == original,
                    "Autosave saves current state without overwriting or clearing dirty named preset");
                int prompts = 0, quitRequests = 0; bool quitAllowed = false;
                std::function<void(int)> answer;
                main.presentPresetExitPrompt = [&](const auto& prompt, auto completion)
                {
                    ++prompts; answer = std::move(completion);
                    expect(prompt.getNumButtons() == 3 && prompt.getButtonText(0) == "Yes"
                        && prompt.getButtonText(1) == "No" && prompt.getButtonText(2) == "Cancel",
                        "Exit question uses Yes / No / Cancel");
                };
                main.requestApplicationQuit = [&] { ++quitRequests; quitAllowed = main.prepareToQuit(); };
                expect(!main.prepareToQuit() && prompts == 1 && answer, "Dirty named preset defers quit for one question");
                expect(!main.prepareToQuit() && prompts == 1, "Repeated close does not duplicate preset question");
                answer(choice);
                if (choice == 0)
                {
                    expect(quitRequests == 0 && !main.shuttingDown && main.presetModified,
                        "Cancel keeps current dirty session open");
                    AudioEngineTestAccess::logicalRun(main.engine, true);
                    expect(!main.prepareToQuit(), "Running session can be questioned again after Cancel");
                    answer(0);
                    expect(main.engine.isBridgeEnabled(), "Cancel does not stop a running bridge");
                    AudioEngineTestAccess::logicalRun(main.engine, false);
                    expect(main.saveSettingsNow().wasOk(), "Keep current changes after cancel");
                }
                else
                {
                    expect(quitRequests == 1 && quitAllowed && main.shutdownSnapshotCommitted,
                        "Yes and No each retry quit only after resolving the question");
                    expect(main.presetModified == (choice == 2), "Only Yes clears named dirty state");
                }
                mic_daw::SettingsSnapshot saved;
                expect(mic_daw::SettingsSnapshotCodec::read(file, saved).wasOk()
                    && saved.properties["selectedPresetName"] == "Broadcast"
                    && saved.properties["presetModified"] == (choice == 1 ? "0" : "1")
                    && saved.properties["inputGainDb"].getFloatValue() == -9,
                    "Canonical state preserves current settings and correct named dirty association");
                expect(mic_daw::SettingsSnapshotCodec::read(preset, saved, mic_daw::SettingsScope::namedPreset).wasOk()
                    && !saved.properties.containsKey("selectedPresetName") && !saved.properties.containsKey("presetModified")
                    && saved.properties["inputGainDb"].getFloatValue() == (choice == 1 ? -9 : 0),
                    "Yes updates named snapshot; Cancel and No leave its original state intact");
                if (choice != 1) expect(preset.loadFileAsString() == original, "No and Cancel preserve exact named preset bytes");
            }
            {
                juce::PropertiesFile properties(file, options);
                MainComponent reopened(true); reopened.settings = &properties;
                reopened.restorePresetAssociation(); reopened.refreshPresets();
                expect(reopened.selectedPresetName == "Broadcast" && reopened.presetModified == (choice != 1),
                    "Restart restores selected preset and unsaved named changes");
                // Do not rewrite the test fixture from this presentation-only reopen.
                reopened.settings = nullptr;
            }
        }
        {
            juce::PropertiesFile properties(root.getChildFile("new/MicVstBridge.settings"), options);
            MainComponent main(true); main.settings = &properties;
            expect(main.engine.addChain("Second chain").wasOk(), "Prepare two chains for New");
            mic_daw::SettingsSnapshot populated;
            expect(main.captureFullSettings(populated).wasOk(), "Capture New fixture");
            mic_daw::DecodedSettingsSnapshot decoded;
            expect(mic_daw::SettingsSnapshotCodec::decode(populated, decoded).wasOk(), "Decode New fixture");
            decoded.graph.chains[0].preset.slots.push_back({ "C:\\synthetic-missing\\example.vst3", "synthetic", "VST3",
                juce::MemoryBlock("synthetic-state", 15).toBase64Encoding(), false, true });
            decoded.graph.chains[1].preset.slots = decoded.graph.chains[0].preset.slots;
            populated.properties.set("routingGraph", mic_daw::encodeRoutingGraph(decoded.graph));
            expect(main.engine.applySettingsSnapshot(populated).wasOk(), "Restore missing-plugin placeholders without real plugin/device access");
            expect(main.engine.setInputGainDb(-6).wasOk(), "Set gain retained by New");
            expect(main.createPreset("Original", false).wasOk(), "Save original chains before New");
            const auto original = main.presetEntries[0].file.loadFileAsString();
            expect(main.createPreset("Empty", true).wasOk() && main.engine.getTotalPluginCount() == 0
                && main.engine.getChains().size() == 2 && main.engine.getInputGainDb() == -6,
                "New empties all FX, retaining chains and explicit gain");
            expect(main.captureFullSettings(populated).wasOk(), "Capture New result");
            mic_daw::DecodedSettingsSnapshot empty;
            expect(mic_daw::SettingsSnapshotCodec::decode(populated, empty).wasOk()
                && empty.graph.routes == decoded.graph.routes && empty.inputDevice == decoded.inputDevice
                && empty.inputBackend == decoded.inputBackend && empty.inputBufferSize == decoded.inputBufferSize
                && empty.dspSampleRate == decoded.dspSampleRate && empty.graph.selectedChainId == decoded.graph.selectedChainId,
                "New preserves endpoint routing, backend, buffers, DSP rate and selected chain");
            expect(main.selectedPresetName == "Empty" && !main.presetModified, "New selects its clean named snapshot");
            mic_daw::FullPresetStore store(properties.getFile().getParentDirectory().getChildFile("presets"));
            for (const auto& entry : store.list()) if (entry.name == "Original")
                expect(entry.file.loadFileAsString() == original, "New never overwrites previous named preset");
            expect(main.createPreset("Empty", true).failed() && main.selectedPresetName == "Empty"
                && main.engine.getChains().size() == 2, "New collision preserves current graph");
            main.engine.setInputGainDb(-5);
            main.settingsChanged();
            for (auto theme : { mic_daw::UiTheme::dark, mic_daw::UiTheme::light })
            {
                main.applyTheme(theme);
                expect(!main.prepareToQuit() && main.presetExitDialog, "Production exit dialog opens in each theme");
                if (main.presetExitDialog)
                {
                    const auto preview = main.presetExitDialog->createComponentSnapshot(main.presetExitDialog->getLocalBounds(), true, 1.5f);
                    juce::FileOutputStream image(juce::File::getCurrentWorkingDirectory().getChildFile(
                        theme == mic_daw::UiTheme::dark ? "preset-exit-dark.png" : "preset-exit-light.png"));
                    expect(image.openedOk() && image.setPosition(0) && image.truncate().wasOk()
                        && juce::PNGImageFormat().writeImageToStream(preview, image), "Render actual English preset exit question");
                    main.presetExitDialog->exitModalState(0);
                    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
                    expect(!main.presetQuitPromptOpen && !main.presetExitDialog && !main.shuttingDown,
                        "Actual Cancel button result dismisses dialog without quitting");
                }
            }
            main.presetModified = false;
            AudioEngineTestAccess::changeRevision(main.engine);
            int prompts = 0; std::function<void(int)> answer;
            main.presentPresetExitPrompt = [&](const auto&, auto completion) { ++prompts; answer = std::move(completion); };
            expect(!main.prepareToQuit() && prompts == 1 && main.presetModified,
                "Last-moment FX revision is observed before exit question");
            answer(0);
            // Corrupt a cached named target. A failed explicit save cannot silently approve exit.
            for (const auto& entry : main.presetEntries) if (entry.name == "Empty") expect(entry.file.replaceWithText("invalid"), "Corrupt isolated save target");
            expect(main.saveSelectedPreset().failed() && main.presetModified && !main.shuttingDown,
                "Failed named save keeps dirty session open");
            expect(!main.prepareToQuit(), "Failed save remains eligible for exit question");
            int errors = 0;
            main.presentError = [&](const auto& title, const auto& detail)
            { ++errors; expect(title == "Could not save preset" && detail.isNotEmpty(), "Save failure presents a useful error"); };
            answer(1);
            expect(errors == 1 && !main.presetQuitApproved && main.presetModified && !main.shuttingDown,
                "Yes with failed save does not approve or request quit");
            main.settingsFileBusy = true;
            expect(!main.prepareToQuit(), "Busy persistence operation cannot race shutdown");
            main.settingsFileBusy = false;
            main.selectedPresetName.clear(); main.presetModified = false;
            expect(main.prepareToQuit(), "Unnamed current autosave closes without a named question");
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("preset-ui-") && root.deleteRecursively(), "Remove isolated preset UI fixture");
    }
};

juce::Component* find(juce::Component& root, const juce::String& id)
{
    if (root.getComponentID() == id) return &root;
    for (auto* child : root.getChildren()) if (auto* result = find(*child, id)) return result;
    return nullptr;
}

int main(int argc, char** argv)
{
    const juce::ScopedJuceInitialiser_GUI gui;
    if (argc > 1 && (juce::String(argv[1]) == "--asio-list" || juce::String(argv[1]) == "--asio-route-probe"
        || juce::String(argv[1]) == "--asio-probe-simulated-hang" || juce::String(argv[1]) == "--asio-activation-probe"
        || juce::String(argv[1]) == "--asio-current-rate-probe")) return AsioRouteProbe::run(argc, argv);
    int failures = 0;
    const auto expect = [&](bool condition, const char* message)
    {
        if (!condition) { ++failures; std::cerr << message << '\n'; }
    };
    AudioEngineTestAccess::testRateRollback(expect);
    PresetRestoreTestAccess::run(expect);
    const bool benchmark = argc > 1 && juce::String(argv[1]) == "--benchmark-capture";
    AudioEngineTestAccess::testCapturePath(expect, benchmark);
    AudioEngineTestAccess::testStartupSlotOrder(expect);
    if (benchmark) return failures ? 1 : 0;
    AudioEngineTestAccess::testSleepingChains(expect);
    ChainLibraryTestAccess::run<AudioEngineTestAccess::RateRejectingPlugin>(expect);
    AudioEngineTestAccess::testFormatAdmission(expect);
    AudioEngineTestAccess::testChainCapture(expect);
    AudioEngineTestAccess::testMonoMeter(expect);
    AudioEngineTestAccess::testStoppedFormatChange(expect);
    MainComponentTestAccess::testPresets(expect);
    MainComponentTestAccess::testFxWindowMovement(expect);
    MainComponentTestAccess::testDeferredStartup(expect);
    MainComponentTestAccess::testStartupPreload(expect);
    MainComponentTestAccess::testGlobalPreferences(expect);
    MainComponentTestAccess::testChainLibrary(expect);
    MainComponentTestAccess::testPresetSaveRevisions(expect);
    MainComponentTestAccess::testFinalQuitRevisions(expect);
    MainComponentTestAccess::testRedundantPresetNotifications(expect);
    MainComponentTestAccess::testPresetSwitching(expect);
    MainComponentTestAccess::testNewAndReselect(expect);
    // Preview skips all user settings and restores no devices/plugins. No stream
    // is started. This renders and operates the actual production component.
    std::array<mic_daw::OutputRouteConfig, mic_daw::maxOutputRoutes> routes;
    routes[0].device = "Synthetic shared device"; routes[0].bufferSize = 128;
    auto candidate = routes[1]; candidate.device = routes[0].device;
    expect(mic_daw::prepareSharedOutputSelection(candidate, 1, routes, 4).wasOk()
        && candidate.channelSelection == 259 && candidate.bufferSize == 128, "Shared output selects free pair and common device period together");
    candidate.channelSelection = 0;
    expect(mic_daw::prepareSharedOutputSelection(candidate, 1, routes, 2).failed(), "Shared device without free channels is rejected");
    expect(routes[0].channelSelection == 0 && routes[0].bufferSize == 128, "Adding output preserves peer assignments");
    {
        AudioEngine stopped;
        mic_daw::SettingsSnapshot snapshot;
        expect(stopped.capturePresetSnapshot(snapshot).wasOk() && !stopped.isBridgeEnabled()
            && snapshot.properties["bridgeEnabled"] == "0", "Explicit capture preserves stopped state without starting devices");
        expect(mic_daw::readUiTheme(snapshot.properties) == mic_daw::UiTheme::dark, "Older settings default to Dark");
        mic_daw::writeUiTheme(snapshot.properties, mic_daw::UiTheme::light);
        juce::PropertySet restored;
        expect(mic_daw::SettingsSnapshotCodec::applyToProperties(snapshot, restored).wasOk()
            && mic_daw::readUiTheme(restored.getAllProperties()) == mic_daw::UiTheme::light,
            "Full settings codec preserves the saved Light theme");
        snapshot.properties.set("uiTheme", "unsupported");
        expect(mic_daw::readUiTheme(snapshot.properties) == mic_daw::UiTheme::dark, "Unknown theme uses readable Dark fallback");
    }
    MainComponent main(true);
    auto* dspRate = dynamic_cast<juce::ComboBox*>(find(main, "dsp-rate"));
    expect(dspRate && dspRate->getSelectedId() == 48000, "A single global DSP rate defaults to 48kHz");
    if (dspRate)
    {
        dspRate->setSelectedId(44100, juce::sendNotificationSync);
        expect(dspRate->getSelectedId() == 44100, "DSP rate is adjustable without selecting or starting a device");
        dspRate->setSelectedId(48000, juce::sendNotificationSync);
    }
    auto* chains = dynamic_cast<juce::ComboBox*>(find(main, "chain-select"));
    auto* add = dynamic_cast<juce::TextButton*>(find(main, "chain-add"));
    auto* duplicate = dynamic_cast<juce::TextButton*>(find(main, "chain-duplicate"));
    auto* remove = dynamic_cast<juce::TextButton*>(find(main, "chain-remove"));
    auto* input = find(main, "input-card");
    auto* output = find(main, "output-card-1");
    auto* optional = find(main, "output-card-2");
    auto* third = find(main, "output-card-3");
    expect(chains && add && duplicate && remove && input && output && optional && third, "Production routing controls exist");
    if (failures) return 1;
    expect(chains->getNumItems() == 1 && !find(main, "output-card-4"), "One input and at most three outputs");
    add->triggerClick();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(chains->getNumItems() == 2 && chains->getSelectedId() == 2, "Add selects independent new chain");
    expect(add->isEnabled() && duplicate->isEnabled(), "Two stored chains leave room for additional chains");
    chains->setSelectedId(1, juce::sendNotificationAsync);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(chains->getSelectedId() == 1, "User can switch back to first chain");
    chains->setSelectedId(2, juce::sendNotificationAsync);
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    remove->triggerClick();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(chains->getNumItems() == 1 && add->isEnabled(), "Unreferenced chain can be removed");
    duplicate->triggerClick();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(chains->getNumItems() == 2 && chains->getText().contains("copy"), "Duplicate creates separate editable chain");
    expect(find(*optional, "add-output")->isVisible() && find(*third, "add-output")->isVisible(), "Optional outputs start as add cards");
    expect(!find(*output, "add-output")->isVisible(), "First output is always configured on main");
    expect(dynamic_cast<juce::ToggleButton*>(find(*output, "enabled"))->getToggleState(), "First output defaults On");
    auto* plus = dynamic_cast<juce::TextButton*>(find(*optional, "add-output"));
    plus->triggerClick(); juce::MessageManager::getInstance()->runDispatchLoopUntil(30);
    expect(!plus->isVisible() && find(*optional, "device")->isVisible(), "Add reveals full output controls without opening a stream");
    auto* gain = dynamic_cast<juce::Slider*>(find(*input, "gain"));
    gain->setValue(-6.0, juce::sendNotificationSync);
    expect(gain->getValue() == -6.0, "Input gain is editable on main");
    {
        struct WheelParent : juce::Component
        {
            int wheels = 0;
            void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails&) override { ++wheels; }
        } parent;
        mic_daw::ClickToAdjustSlider slider;
        parent.addAndMakeVisible(slider);
        slider.setBounds(0, 0, 300, 30);
        slider.setSliderStyle(juce::Slider::LinearHorizontal);
        slider.setRange(-60, 24, 0.1); slider.setValue(-6);
        const auto event = [&](int flags, int time)
        {
            return juce::MouseEvent(juce::Desktop::getInstance().getMainMouseSource(), { 150, 15 },
                juce::ModifierKeys(flags), 0, 0, 0, 0, 0, &slider, &slider, juce::Time(time),
                { 150, 15 }, juce::Time(time), 1, false);
        };
        juce::MouseWheelDetails wheel{}; wheel.deltaY = 0.1f;
        slider.mouseWheelMove(event(0, 100), wheel);
        expect(slider.getValue() == -6 && parent.wheels == 1, "Unclicked gain forwards wheel to page without changing value");
        slider.mouseDown(event(juce::ModifierKeys::leftButtonModifier, 200)); slider.mouseUp(event(0, 210));
        const auto clickedValue = slider.getValue();
        slider.mouseWheelMove(event(0, 300), wheel);
        expect(slider.getValue() > clickedValue && parent.wheels == 1, "Click enables intentional wheel adjustment");
        const auto adjusted = slider.getValue();
        slider.mouseExit(event(0, 400)); slider.mouseWheelMove(event(0, 500), wheel);
        expect(slider.getValue() == adjusted && parent.wheels == 2, "Leaving gain disarms wheel adjustment");
        slider.mouseDown(event(juce::ModifierKeys::leftButtonModifier, 600)); slider.mouseUp(event(0, 610));
        const auto refocused = slider.getValue();
        slider.focusLost(juce::Component::focusChangedDirectly); slider.mouseWheelMove(event(0, 700), wheel);
        expect(slider.getValue() == refocused && parent.wheels == 3, "Focus loss restores page wheel behavior");
    }
    {
        auto* mode = dynamic_cast<juce::ComboBox*>(find(*output, "backend"));
        expect(find(*output, "observe-stability")->isVisible(), "WASAPI exposes stability controls");
        mode->setSelectedId(3, juce::sendNotificationSync);
        expect(!find(*output, "observe-stability")->isVisible() && !find(*output, "apply-suggestion")->isVisible(),
            "ASIO hides stability controls even without an active device");
        mode->setSelectedId(1, juce::sendNotificationSync);
        expect(find(*output, "observe-stability")->isVisible(), "Returning to WASAPI restores stability controls");
    }
    expect(find(main, "preset-select") && find(main, "preset-save") && find(main, "preset-actions"), "Full preset controls exist");
    auto* theme = dynamic_cast<juce::ComboBox*>(find(main, "theme-select"));
    auto* scroll = dynamic_cast<juce::Viewport*>(find(main, "console-scroll"));
    auto* body = find(main, "console-body");
    auto* rack = find(main, "fx-rack");
    expect(theme && scroll && body && rack, "Theme and single console scroll controls exist");
    if (failures) return 1;
    expect(theme->getSelectedId() == 1, "Preview defaults to Dark");
    expect(rack->getParentComponent() == body, "FX rack is direct main scroll content, not a nested viewport");
    for (int i = 1; i <= AudioEngine::kMaxPluginSlots; ++i)
    {
        auto* row = find(main, "fx-slot-" + juce::String(i));
        expect(row && row->getParentComponent() == rack && rack->getLocalBounds().contains(row->getBounds()),
            "Every FX slot is completely laid out in the shared scroll content");
    }
    for (const auto themeId : { 1, 2 })
    {
    theme->setSelectedId(themeId, juce::sendNotificationSync);
    expect((main.findColour(mic_daw::themeTextColourId).getPerceivedBrightness()
        > main.findColour(mic_daw::themePanelColourId).getPerceivedBrightness()) == (themeId == 1),
        "Both themes have contrasting text and panel backgrounds");
    expect(gain->findColour(juce::Slider::trackColourId) != gain->findColour(juce::Slider::backgroundColourId),
        "Gain filled and unfilled track are distinct");
    {
        mic_daw::PeakLevelMeter meter;
        meter.setLookAndFeel(&main.getLookAndFeel());
        meter.setSize(200, 38);
        meter.setLevels(0.01f, 0.5f);
        expect(meter.getTitle() == "Max -6.0 dBFS", "Nonclipping historical peak displays its dBFS value");
        const auto heldImage = meter.createComponentSnapshot(meter.getLocalBounds(), true, 1.0f);
        meter.setLevels(0.01f, 0.0f);
        const auto resetImage = meter.createComponentSnapshot(meter.getLocalBounds(), true, 1.0f);
        bool visibleHeldMarker = false;
        for (int x = 178; x <= 182; ++x)
            visibleHeldMarker = visibleHeldMarker || heldImage.getPixelAt(x, 26) != resetImage.getPixelAt(x, 26);
        expect(visibleHeldMarker, "Recorded peak remains visibly marked beyond the current quiet signal in both themes");
        juce::FileOutputStream meterFile(juce::File::getCurrentWorkingDirectory().getChildFile(
            juce::String("held-peak-") + (themeId == 1 ? "dark.png" : "light.png")));
        expect(meterFile.openedOk() && meterFile.setPosition(0) && meterFile.truncate().wasOk()
            && juce::PNGImageFormat().writeImageToStream(heldImage, meterFile), "Write synthetic nonclipping held peak preview");
        meter.setLookAndFeel(nullptr);
    }
    for (const auto size : { juce::Point<int>(1000, 680), juce::Point<int>(1000, 940), juce::Point<int>(1100, 1180) })
    {
        main.setSize(size.x, size.y);
        scroll->setViewPosition(0, 0);
        const auto* reconnect = find(main, "reconnect-audio");
        const auto* refresh = find(main, "refresh-devices");
        const auto* save = find(main, "preset-save");
        const auto* update = find(main, "preset-actions");
        expect(reconnect->getX() == save->getX() && save->getX() == dspRate->getX()
            && refresh->getX() == update->getX() && update->getX() == theme->getX(),
            "DSP/theme selectors and action/preset buttons share two aligned columns");
        expect(reconnect->getLocalBounds() == save->getLocalBounds() && save->getLocalBounds() == update->getLocalBounds()
            && update->getLocalBounds() == dspRate->getLocalBounds() && dspRate->getLocalBounds() == theme->getLocalBounds(),
            "Top action buttons and selectors share consistent dimensions");
        expect(find(main, "preset-select")->getRight() + 8 == save->getX(),
            "Preset selector meets the action grid with the standard gap");
        for (auto* card : { input, output, optional, third })
        {
            expect(card->getWidth() == input->getWidth() && card->getHeight() == input->getHeight(), "Four cards have identical dimensions");
            expect(find(*card, "level-meter")->getBounds() == find(*input, "level-meter")->getBounds(), "All card meters share exact local geometry");
            expect(find(*card, "clip-reset")->getBounds() == find(*input, "clip-reset")->getBounds(), "All clip indicators align");
            expect(find(*card, "gain")->getBottom() < find(*card, "level-meter")->getY()
                && find(*card, "level-meter")->getY() - find(*card, "gain")->getBottom() <= 6,
                "Gain sits immediately above the peak meter on every card");
            expect(find(*card, "observe-stability")->getY() == find(*card, "buffer")->getBottom() + 5,
                "Stability controls sit directly below device buffer controls");
            for (auto* child : card->getChildren()) if (child->isVisible())
                expect(card->getLocalBounds().contains(child->getBounds()), "Card controls fit bounds");
        }
        for (int i = 0; i < main.getNumChildComponents(); ++i)
            if (auto* child = main.getChildComponent(i); child->isVisible())
                expect(main.getLocalBounds().contains(child->getBounds()), "Main controls fit supported window bounds");
        for (const auto scale : { 1.0f, 1.5f })
        {
            const auto image = main.createComponentSnapshot(main.getLocalBounds(), true, scale);
            const auto filename = "main-routing-" + juce::String(themeId == 1 ? "dark-" : "light-")
                + juce::String(size.x) + "x" + juce::String(size.y) + "-" + juce::String(static_cast<int>(scale * 100)) + ".png";
            juce::FileOutputStream file(juce::File::getCurrentWorkingDirectory().getChildFile(filename));
            expect(file.openedOk() && file.setPosition(0) && file.truncate().wasOk()
                && juce::PNGImageFormat().writeImageToStream(image, file), "Write actual main routing preview");
            const auto bodyImage = body->createComponentSnapshot(body->getLocalBounds(), true, scale);
            juce::FileOutputStream bodyFile(juce::File::getCurrentWorkingDirectory().getChildFile("body-" + filename));
            expect(bodyFile.openedOk() && bodyFile.setPosition(0) && bodyFile.truncate().wasOk()
                && juce::PNGImageFormat().writeImageToStream(bodyImage, bodyFile), "Write complete console including all eight FX slots");
        }
        scroll->setViewPosition(0, rack->getBottom());
        const auto lastSlot = body->getLocalArea(find(main, "fx-slot-8"), find(main, "fx-slot-8")->getLocalBounds());
        expect(scroll->getViewArea().contains(lastSlot), "Last FX slot is reachable through main scrolling");
    }
    }
    std::cout << "Main routing UI failures: " << failures << '\n';
    return failures ? 1 : 0;
}
