#pragma once

// Device-free production engine regressions: no plugin scan, settings or audio
// endpoint is opened. Synthetic processors count actual capture render calls.
struct ChainLibraryTestAccess
{
    template<class Plugin, class Expect> static void run(Expect expect)
    {
        AudioEngine engine;
        for (int i = 1; i < AudioEngine::kMaxChains; ++i)
            expect(engine.addChain("Stored " + juce::String(i)).wasOk(), "Create full chain library");
        const auto selected = engine.selectedChainId;
        expect(engine.addChain("Excess").failed() && engine.duplicateChain(selected, "Excess copy").failed()
            && engine.chains.size() == AudioEngine::kMaxChains && engine.selectedChainId == selected,
            "Add and duplicate reject overflow without changing selection/library");
        std::array<Plugin*, AudioEngine::kMaxChains> plugins {};
        for (std::size_t c = 0; c < engine.chains.size(); ++c)
        {
            auto slot = std::make_unique<AudioEngine::PluginSlot>(engine.pluginChangeRevision);
            slot->path = "C:\\synthetic-missing\\library.vst3";
            slot->identifier = "library-" + juce::String(static_cast<int>(c)); slot->formatName = "VST3";
            auto plugin = std::make_unique<Plugin>(); plugins[c] = plugin.get();
            expect(slot->runtime.install(std::move(plugin)).wasOk(), "Install counted library FX");
            engine.chains[c]->slots.push_back(std::move(slot));
        }
        auto& capture = *engine.sessions[0];
        capture.rate.store(48000); capture.block.store(128);
        capture.authorized.store(true); capture.running.store(true); capture.routes = {0, 1, 2};
        const std::array<int, 3> assigned {0, 8, AudioEngine::kMaxChains - 1};
        for (int r = 0; r < 3; ++r)
        {
            auto& route = engine.routes[static_cast<std::size_t>(r)];
            route.config.chainId = engine.chains[static_cast<std::size_t>(assigned[r])]->id;
            route.config.enabled = true; route.enabled.store(true); route.chain.store(assigned[r]); route.session.store(0);
            route.gain.prepare(48000); capture.mappings[r] = {r * 2, r * 2 + 1, false};
        }
        engine.prepareChains(48000, 128); engine.inputChannelMode.store(2);
        engine.inputGain.prepare(48000); engine.inputMeter.prepare(48000); engine.inputPostGainMeter.prepare(48000);
        juce::AudioBuffer<float> input(2, 128), output(6, 128);
        for (int c = 0; c < 2; ++c) for (int n = 0; n < 128; ++n) input.setSample(c, n, c ? -0.125f : 0.25f);
        const auto tick = [&]
        {
            capture.lastCallback.store(AudioEngine::nowMs()); output.clear();
            engine.renderCapture(capture, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 6, 128);
        };
        tick();
        for (int c = 0; c < AudioEngine::kMaxChains; ++c)
            expect(plugins[c]->processCalls == (c == assigned[0] || c == assigned[1] || c == assigned[2] ? 1 : 0),
                "Exactly three selected chains process; stored unused FX stay asleep");
        for (int c = 0; c < 6; ++c)
            expect(output.getSample(c, 64) == (c % 2 ? -0.125f : 0.25f), "All three direct outputs receive their selected chain");
        auto config = engine.getOutputRoute(1); config.chainId = engine.chains[0]->id;
        expect(engine.setOutputRoute(1, config).wasOk(), "Reassign output to shared chain"); tick();
        expect(plugins[0]->processCalls == 2 && plugins[8]->processCalls == 1 && plugins[15]->processCalls == 2,
            "Shared chain renders once and previous output chain sleeps");
        config = engine.getOutputRoute(2); config.enabled = false;
        expect(engine.setOutputRoute(2, config).wasOk(), "Mute high-index chain output"); tick();
        expect(plugins[15]->processCalls == 2, "Disabled high-index consumer freezes its FX");
        capture.fault.store(true); tick(); capture.fault.store(false);
        expect(plugins[0]->processCalls == 3, "Faulted output session leaves all its chains asleep");
        config = engine.getOutputRoute(1); config.chainId = engine.chains[8]->id;
        expect(engine.setOutputRoute(1, config).wasOk(), "Restore middle chain assignment");
        const auto unused = engine.chains[1]->id;
        const auto epoch = engine.routes[1].transport.generation();
        expect(engine.removeChain(unused).wasOk() && engine.routes[0].chain.load() == 0
            && engine.routes[1].chain.load() == 7 && engine.routes[2].chain.load() == 14,
            "Unused chain removal remaps all stable IDs, including disabled output");
        expect(engine.routes[1].transport.generation() != epoch, "Chain removal invalidates old route publications");
        const auto count = engine.chains.size();
        expect(engine.removeChain(engine.getOutputRoute(2).chainId).failed() && engine.chains.size() == count,
            "Disabled output reference still protects its stored chain");
        tick(); expect(plugins[8]->processCalls == 2 && plugins[15]->processCalls == 2,
            "Remapped output resumes its own FX and leaves muted chain asleep");
        expect(engine.duplicateChain(engine.chains[7]->id, "Library copy").wasOk()
            && engine.chains.size() == AudioEngine::kMaxChains, "Duplicate fills available library entry");
        mic_daw::SettingsSnapshot snapshot;
        expect(engine.capturePresetSnapshot(snapshot).wasOk(), "Capture full library preset/autosave payload");
        AudioEngine restored;
        expect(restored.applySettingsSnapshot(snapshot).wasOk() && restored.chains.size() == AudioEngine::kMaxChains
            && restored.selectedChainId == engine.selectedChainId, "Restore full library and editor selection");
        for (std::size_t r = 0; r < engine.routes.size(); ++r)
            expect(restored.routes[r].config.chainId == engine.routes[r].config.chainId
                && restored.chains[static_cast<std::size_t>(restored.routes[r].chain.load())]->id == engine.routes[r].config.chainId,
                "Preset restore preserves every high-index output reference");

        // Added and duplicated chains must own prepared return converters before
        // a mixed-rate same-device route selects them, without restarting audio.
        for (bool duplicate : {false, true})
        {
            AudioEngine mixed; auto& source = *mixed.sessions[0];
            source.rate.store(48000); source.block.store(128); source.authorized.store(true); source.running.store(true);
            source.routes = {0}; source.mappings[0] = {0, 1, false};
            mixed.dspSampleRate = 44100; mixed.prepareChains(48000, 128);
            mixed.inputGain.prepare(44100); mixed.inputMeter.prepare(48000); mixed.inputPostGainMeter.prepare(44100);
            expect((duplicate ? mixed.duplicateChain(mixed.chains[0]->id, "Mixed copy") : mixed.addChain("Mixed new")).wasOk(),
                "Create chain while mixed-rate capture format is prepared");
            auto route = mixed.getOutputRoute(0); route.chainId = mixed.selectedChainId; route.enabled = true;
            mixed.routes[0].session.store(0);
            expect(mixed.setOutputRoute(0, route).wasOk(), "Select new chain for direct mixed-rate output");
            mixed.inputChannelMode.store(2); source.lastCallback.store(AudioEngine::nowMs()); output.clear();
            mixed.renderCapture(source, input.getArrayOfReadPointers(), 2, output.getArrayOfWritePointers(), 6, 128);
            mic_daw::SampleRateConverter forward, reverse; forward.prepare(48000, 44100, 128); reverse.prepare(44100, 48000, 120);
            juce::AudioBuffer<float> dsp(2, 120), reference(2, 128);
            forward.push(input.getReadPointer(0), input.getReadPointer(1), 128);
            const auto n = forward.pull(dsp.getWritePointer(0), dsp.getWritePointer(1), 120);
            reverse.push(dsp.getReadPointer(0), dsp.getReadPointer(1), n);
            expect(reverse.pull(reference.getWritePointer(0), reference.getWritePointer(1), 128) == 128,
                "Reference fills mixed-rate output block");
            for (int c = 0; c < 2; ++c)
                expect(std::equal(reference.getReadPointer(c), reference.getReadPointer(c) + 128, output.getReadPointer(c)),
                    "New/duplicate direct chain matches filtered conversion sample-for-sample");
        }
    }
};
