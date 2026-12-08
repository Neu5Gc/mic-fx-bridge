#pragma once

#include "AudioEngine.h"

#include <initializer_list>
#include <memory>
#include <stdexcept>

// Drive the real factory through an in-process format. The .synthetic file is
// only an existence token; no external module, device or personal setting loads.
struct PresetRestoreTestAccess
{
    struct State
    {
        int reads = 0, writes = 0;
        bool emptyRead = false, throwRead = false, throwWrite = false, changeLayout = false;
        juce::MemoryBlock received;
    };

    struct Plugin final : juce::AudioPluginInstance
    {
        explicit Plugin(std::shared_ptr<State> stateToUse)
            : AudioPluginInstance(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true)), state(std::move(stateToUse)) {}

        std::shared_ptr<State> state;
        const juce::String getName() const override { return "Synthetic preset restore"; }
        void fillInPluginDescription(juce::PluginDescription&) const override {}
        void prepareToPlay(double, int) override {}
        void releaseResources() override {}
        void processBlock(juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}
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
        bool isBusesLayoutSupported(const BusesLayout& layout) const override
        {
            return layout.inputBuses.size() == 1 && layout.outputBuses.size() == 1
                && layout.getMainInputChannels() >= 1 && layout.getMainInputChannels() <= 2
                && layout.getMainOutputChannels() >= 1 && layout.getMainOutputChannels() <= 2;
        }
        void getStateInformation(juce::MemoryBlock& destination) override
        {
            ++state->reads;
            if (state->throwRead) throw std::runtime_error("Synthetic state read failure");
            if (!state->emptyRead)
            {
                const char initial[] = "fresh-state";
                destination.append(initial, sizeof(initial));
            }
        }
        void setStateInformation(const void* data, int bytes) override
        {
            ++state->writes;
            if (state->throwWrite) throw std::runtime_error("Synthetic state restore failure");
            state->received = juce::MemoryBlock(data, static_cast<std::size_t>(bytes));
            if (state->changeLayout)
            {
                auto layout = getBusesLayout();
                layout.inputBuses.set(0, juce::AudioChannelSet::mono());
                layout.outputBuses.set(0, juce::AudioChannelSet::mono());
                if (!setBusesLayout(layout)) throw std::runtime_error("Synthetic layout setup failed");
            }
        }
    };

    struct Format final : juce::AudioPluginFormat
    {
        int scans = 0;
        std::shared_ptr<State> next = std::make_shared<State>();
        juce::String getName() const override { return "Synthetic"; }
        void findAllTypesForFile(juce::OwnedArray<juce::PluginDescription>& found, const juce::String& path) override
        {
            ++scans;
            auto description = std::make_unique<juce::PluginDescription>();
            description->name = "Synthetic preset restore";
            description->pluginFormatName = getName();
            description->fileOrIdentifier = path;
            description->uniqueId = 0x1234;
            description->numInputChannels = description->numOutputChannels = 2;
            found.add(description.release());
        }
        bool fileMightContainThisPluginType(const juce::String& path) override { return path.endsWith(".synthetic"); }
        juce::String getNameOfPluginFromIdentifier(const juce::String&) override { return "Synthetic preset restore"; }
        bool pluginNeedsRescanning(const juce::PluginDescription&) override { return false; }
        bool doesPluginStillExist(const juce::PluginDescription& description) override
        { return juce::File(description.fileOrIdentifier).existsAsFile(); }
        bool canScanForPlugins() const override { return true; }
        bool isTrivialToScan() const override { return true; }
        juce::StringArray searchPathsForPlugins(const juce::FileSearchPath&, bool, bool) override { return {}; }
        juce::FileSearchPath getDefaultLocationsToSearch() override { return {}; }
        bool requiresUnblockedMessageThreadDuringCreation(const juce::PluginDescription&) const override { return false; }
        void createPluginInstance(const juce::PluginDescription&, double, int, PluginCreationCallback completion) override
        { completion(std::make_unique<Plugin>(next), {}); }
    };

    template<class Expect> static void run(Expect expect)
    {
        const auto root = juce::File::getCurrentWorkingDirectory().getChildFile("preset-restore-" + juce::Uuid().toString());
        expect(root.createDirectory().wasOk(), "Create isolated factory restore fixture");
        const auto module = root.getChildFile("effect.synthetic");
        expect(module.replaceWithText("synthetic file token"), "Create module existence token without loading external code");
        {
            AudioEngine engine;
            auto format = std::make_unique<Format>();
            auto* factory = format.get();
            engine.pluginFormats.addFormat(std::move(format));
            std::unique_ptr<AudioEngine::PluginSlot> slot;
            const unsigned char stateBytes[] { 0, 1, 255, 0, 42, 9 };
            const juce::MemoryBlock state(stateBytes, sizeof(stateBytes));
            const auto encoded = state.toBase64Encoding();
            const auto load = [&](const juce::String& saved, bool bypass = false)
            { return engine.createPluginSlot(module, {}, "Synthetic", saved, bypass, slot); };

            expect(load({}).wasOk() && slot != nullptr, "Fresh insertion succeeds through production factory");
            expect(factory->next->reads == 1 && factory->next->writes == 0 && slot->savedStateBase64.isNotEmpty(),
                "Fresh insertion captures one recoverable state before publication");
            auto* previous = slot.get();
            const auto previousBlob = slot->savedStateBase64;
            for (const bool throws : { false, true })
            {
                factory->next = std::make_shared<State>();
                factory->next->emptyRead = !throws;
                factory->next->throwRead = throws;
                expect(load({}).failed() && slot.get() == previous && slot->savedStateBase64 == previousBlob,
                    "Empty or throwing fresh state read preserves the prior published slot and recovery bytes");
                expect(factory->next->reads == 1, "Fresh insertion cannot skip its required initial state read");
            }

            factory->next = std::make_shared<State>();
            factory->next->throwRead = true; // Any redundant serialization would throw.
            expect(load(encoded, true).wasOk() && slot.get() != previous,
                "Restored effect publishes without immediately reading its state again");
            expect(factory->next->reads == 0 && factory->next->writes == 1 && factory->next->received == state
                && slot->savedStateBase64 == encoded, "Restored binary blob is applied once and retained byte-for-byte with zero state reads");
            expect(slot->runtime.isBypassed() && slot->runtime.isActive() && slot->runtime.hasExpectedLayout(),
                "Restored host bypass, default activation and stereo layout remain intact");
            expect(slot->runtime.setActive(false).wasOk() && !slot->runtime.isActive()
                && slot->runtime.isBypassed() && slot->savedStateBase64 == encoded,
                "Inactive toggle preserves restored blob and independent bypass state");
            previous = slot.get();
            for (const int failure : { 0, 1, 2 })
            {
                factory->next = std::make_shared<State>();
                factory->next->throwWrite = failure == 1;
                factory->next->changeLayout = failure == 2;
                expect(load(failure == 0 ? "0." : encoded).failed() && slot.get() == previous
                    && slot->savedStateBase64 == encoded && !slot->runtime.isActive() && slot->runtime.isBypassed(),
                    "Invalid, rejected or layout-changing restore preserves the prior slot, saved data and host flags");
                expect(factory->next->reads == 0, "Failed restore never serializes or publishes an unverified plugin");
            }
            const auto globalBefore = engine.getPluginChangeRevision();
            slot->runtime.get()->updateHostDisplay(juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            expect(engine.getCurrentPluginStateRevision() == 0 && engine.getPluginChangeRevision() != globalBefore,
                "Unpublished target notifications are excluded from current-graph revision");
            engine.chains[0]->slots.push_back(std::move(slot));
            const auto sourceBefore = engine.getCurrentPluginStateRevision();
            engine.chains[0]->slots[0]->runtime.get()->updateHostDisplay(
                juce::AudioProcessorListener::ChangeDetails().withNonParameterStateChanged(true));
            expect(engine.getCurrentPluginStateRevision() == sourceBefore + 1,
                "Published source notification advances its independently guarded revision");

            factory->next = std::make_shared<State>();
            for (int pass = 0; pass < 2; ++pass)
            {
                AudioEngine::PluginScanCache descriptions;
                std::unique_ptr<AudioEngine::PluginSlot> first, second;
                const auto scansBefore = factory->scans;
                expect(engine.createPluginSlot(module, {}, "Synthetic", encoded, false, first, &descriptions).wasOk()
                    && engine.createPluginSlot(module, first->identifier, "Synthetic", encoded, true, second, &descriptions).wasOk()
                    && factory->scans == scansBefore + 1, "Repeated module is scanned once within each restore");
                expect(first && second && first->runtime.get() != second->runtime.get()
                    && !first->runtime.isBypassed() && second->runtime.isBypassed(), "Slots retain separate instances and flags");
                expect(engine.createPluginSlot(module, "missing-class", "Synthetic", encoded, false, second, &descriptions).failed()
                    && factory->scans == scansBefore + 1, "Cached discovery still validates the requested class");
            }
        }
        expect(root.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
            && root.getFileName().startsWith("preset-restore-") && root.deleteRecursively(),
            "Remove only isolated synthetic restore fixture");
    }
};
