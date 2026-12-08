#pragma once

#include "LatencyPolicy.h"
#include "OutputChannelRouting.h"
#include "SampleRateConverter.h"
#include <juce_core/juce_core.h>

namespace mic_daw
{
struct AudioPreferences
{
    juce::String inputBackend = "wasapi", outputBackend = "wasapi";
    int inputBufferSize = 0, outputBufferSize = 0;
    int dspSampleRate = 48000;
    int outputChannelSelection = 0;
    bool mainOutputEnabled = true;
    int fifoTargetMs = defaultFifoTargetMs;
    bool secondaryOutputEnabled = false;
    juce::String secondaryOutputBackend = "wasapi-low-latency", secondaryOutputDevice;
    int secondaryOutputBufferSize = 0, secondaryOutputChannelSelection = 0;
    int secondaryOutputFifoMs = 20;
};

// Optional new keys preserve pre-0.4.6 files. The same validation guards startup
// and portable imports; malformed preferences never silently replace user data.
inline bool decodeAudioPreferences(const juce::StringPairArray& values, AudioPreferences& destination)
{
    AudioPreferences candidate;
    const auto readBackend = [&](const char* key, juce::String& value)
    {
        if (!values.containsKey(key)) return true;
        value = values[key];
        return isValidAudioBackend(value.toStdString());
    };
    const auto readInteger = [&](const char* key, int minimum, int maximum, int& value)
    {
        if (!values.containsKey(key)) return true;
        const auto text = values[key];
        if (text.isEmpty() || text.length() > 6 || !text.containsOnly("0123456789")) return false;
        value = text.getIntValue();
        return value >= minimum && value <= maximum && juce::String(value) == text;
    };
    if (!readInteger("dspSampleRate", 32000, 192000, candidate.dspSampleRate)
        || !validDspSampleRate(candidate.dspSampleRate)
        || !readBackend("inputBackend", candidate.inputBackend)
        || !readBackend("outputBackend", candidate.outputBackend)
        || !readInteger("inputBufferSize", 0, maxDeviceBufferSize, candidate.inputBufferSize)
        || !readInteger("outputBufferSize", 0, maxDeviceBufferSize, candidate.outputBufferSize)
        || !readInteger("fifoTargetMs", minFifoTargetMs, maxFifoTargetMs, candidate.fifoTargetMs)
        || !readInteger("outputChannelSelection", 0, maxOutputChannelSelection, candidate.outputChannelSelection)
        || !readBackend("secondaryOutputBackend", candidate.secondaryOutputBackend)
        || candidate.secondaryOutputBackend == "asio"
        || !readInteger("secondaryOutputBufferSize", 0, maxDeviceBufferSize, candidate.secondaryOutputBufferSize)
        || !readInteger("secondaryOutputChannelSelection", 0, maxOutputChannelSelection, candidate.secondaryOutputChannelSelection)
        || !readInteger("secondaryOutputFifoMs", minFifoTargetMs, maxFifoTargetMs, candidate.secondaryOutputFifoMs))
        return false;
    if (values.containsKey("mainOutputEnabled"))
    {
        const auto enabled = values["mainOutputEnabled"];
        if (enabled != "0" && enabled != "1") return false;
        candidate.mainOutputEnabled = enabled == "1";
    }
    if (values.containsKey("secondaryOutputEnabled"))
    {
        const auto enabled = values["secondaryOutputEnabled"];
        if (enabled != "0" && enabled != "1") return false;
        candidate.secondaryOutputEnabled = enabled == "1";
    }
    candidate.secondaryOutputDevice = values["secondaryOutputDevice"];
    if (candidate.secondaryOutputDevice.length() > 32767) return false;
    candidate.inputBufferSize = deviceBufferRequest(candidate.inputBackend.toStdString(), candidate.inputBufferSize);
    candidate.outputBufferSize = deviceBufferRequest(candidate.outputBackend.toStdString(), candidate.outputBufferSize);
    destination = std::move(candidate);
    return true;
}
}
