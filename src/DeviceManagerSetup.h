#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include "OutputChannelRouting.h"

namespace mic_daw
{
// initialise(2, 0, nullptr, false) still opens the system's default input.
// Zero channels initialise enumeration only; restore the chosen endpoint first.
inline juce::String initialiseWithoutOpeningDevice(juce::AudioDeviceManager& manager)
{
    return manager.initialise(0, 0, nullptr, false);
}

// setCurrentAudioDeviceType restores that backend's previous device or opens
// its default. An empty, explicit XML setup switches type without either side
// effect. Verify the type first because JUCE otherwise falls back to a type.
inline juce::String selectDeviceTypeWithoutOpening(
    juce::AudioDeviceManager& manager, const juce::String& typeName)
{
    bool found = false;
    for (auto* type : manager.getAvailableDeviceTypes())
        found = found || type->getTypeName() == typeName;
    if (!found)
        return "The selected audio backend is unavailable.";
    juce::XmlElement setup("DEVICESETUP");
    setup.setAttribute("deviceType", typeName);
    setup.setAttribute("audioDeviceInChans", "0");
    setup.setAttribute("audioDeviceOutChans", "0");
    return manager.initialise(0, 0, &setup, false);
}

inline juce::AudioDeviceManager::AudioDeviceSetup makeInputDeviceSetup(
    const juce::String& name, double sampleRate, int bufferSize = 0)
{
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.inputDeviceName = name;
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;
    setup.useDefaultInputChannels = false;
    setup.useDefaultOutputChannels = false;
    setup.inputChannels.setRange(0, 2, true);
    return setup;
}

inline juce::AudioDeviceManager::AudioDeviceSetup makeOutputDeviceSetup(
    const juce::String& name, double sampleRate, int bufferSize = 0,
    OutputChannelRoute route = { 0, 2 })
{
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = name;
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;
    setup.useDefaultInputChannels = false;
    setup.useDefaultOutputChannels = false;
    if (route.valid()) setup.outputChannels.setRange(route.first, route.count, true);
    return setup;
}

inline juce::AudioDeviceManager::AudioDeviceSetup makeDuplexDeviceSetup(
    const juce::String& name, double sampleRate, int bufferSize = 0,
    OutputChannelRoute route = { 0, 2 })
{
    auto setup = makeInputDeviceSetup(name, sampleRate, bufferSize);
    setup.outputDeviceName = name;
    if (route.valid()) setup.outputChannels.setRange(route.first, route.count, true);
    return setup;
}

// Instantiate the named device for channel discovery but never open a stream.
// Duplex must keep both names so the next open reuses the same ASIO instance.
inline juce::String prepareOutputChannelSetup(juce::AudioDeviceManager& manager,
    const juce::String& name, bool duplex, double rate, int bufferSize, int selection,
    juce::StringArray& names, juce::AudioDeviceManager::AudioDeviceSetup& destination,
    bool activateAllOutputs = false)
{
    auto setup = makeOutputDeviceSetup(name, rate, bufferSize, {});
    if (duplex) setup.inputDeviceName = name;
    auto error = manager.setAudioDeviceSetup(setup, false);
    if (error.isNotEmpty()) return error;
    auto* device = manager.getCurrentAudioDevice();
    if (device == nullptr) return "The selected output device is unavailable.";
    names = device->getOutputChannelNames();
    if (names.size() > maxOutputChannels)
    {
        names.clear();
        return "The output device exceeds the supported 256 channels.";
    }
    const auto route = resolveOutputChannelRoute(selection, names.size());
    if (!route.valid()) return "The selected output channel is unavailable. Choose Auto or another channel.";
    destination = duplex ? makeDuplexDeviceSetup(name, rate, bufferSize, route)
                         : makeOutputDeviceSetup(name, rate, bufferSize, route);
    // WASAPI writes only active interleaved slots; open all advertised channels
    // so the callback explicitly silences every unused physical destination.
    if (activateAllOutputs) destination.outputChannels.setRange(0, names.size(), true);
    return {};
}
} // namespace mic_daw
