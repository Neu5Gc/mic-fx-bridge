#pragma once

#include <algorithm>
#include <cmath>
#include "EndpointGain.h"

namespace mic_daw
{
inline constexpr int maxOutputChannels = 256;
inline constexpr int firstStereoOutputSelection = 257;
inline constexpr int maxOutputChannelSelection = 511;

inline bool isValidOutputChannelSelection(int selection) noexcept
{
    return selection >= 0 && selection <= maxOutputChannelSelection;
}

struct OutputChannelRoute
{
    int first = -1;
    int count = 0;
    [[nodiscard]] bool valid() const noexcept { return count > 0; }
};

inline OutputChannelRoute resolveOutputChannelRoute(int selection, int available) noexcept
{
    available = std::clamp(available, 0, maxOutputChannels);
    if (!isValidOutputChannelSelection(selection) || available == 0) return {};
    if (selection == 0) return { 0, std::min(2, available) };
    const auto mono = selection < firstStereoOutputSelection;
    const auto first = mono ? selection - 1 : selection - firstStereoOutputSelection;
    const auto count = mono ? 1 : 2;
    return first + count <= available ? OutputChannelRoute { first, count } : OutputChannelRoute {};
}

struct PackedOutputRoute
{
    int left = -1, right = -1;
    bool mono = false;
    [[nodiscard]] bool valid() const noexcept { return left >= 0 && (mono || right >= 0); }
};

// JUCE ASIO/WASAPI pack enabled physical channels in ascending order. Resolve
// against the actual active mask after opening; never guess or fall back.
template <typename IsActive>
PackedOutputRoute packOutputChannelRoute(OutputChannelRoute route, IsActive isActive) noexcept
{
    if (!route.valid()) return {};
    PackedOutputRoute result;
    result.mono = route.count == 1;
    int packed = 0;
    for (int physical = 0; physical < maxOutputChannels; ++physical)
    {
        if (!isActive(physical)) continue;
        if (physical == route.first) result.left = packed;
        if (physical == route.first + 1 && !result.mono) result.right = packed;
        ++packed;
    }
    return result.valid() ? result : PackedOutputRoute {};
}

// Caller clears the complete output block first. Returns peak of emitted data;
// a missing destination suppresses the whole route, including its other side.
inline bool canWriteOutputChannelRoute(PackedOutputRoute route, const float* left, const float* right,
    float* const* outputs, int channelCount, bool enabled) noexcept
{
    return enabled && route.valid() && outputs != nullptr && left != nullptr && right != nullptr
        && route.left < channelCount && outputs[route.left] != nullptr
        && (route.mono || (route.right < channelCount && outputs[route.right] != nullptr));
}
inline float writeOutputChannelRoute(PackedOutputRoute route, const float* left, const float* right,
    float* const* outputs, int channelCount, int offset, int frames, bool enabled = true) noexcept
{
    if (!canWriteOutputChannelRoute(route, left, right, outputs, channelCount, enabled)) return 0.0f;
    float peak = 0.0f;
    for (int i = 0; i < frames; ++i)
    {
        const auto value = route.mono ? 0.5f * left[i] + 0.5f * right[i] : left[i];
        outputs[route.left][offset + i] = value;
        peak = std::max(peak, std::abs(value));
        if (!route.mono)
        {
            outputs[route.right][offset + i] = right[i];
            peak = std::max(peak, std::abs(right[i]));
        }
    }
    return peak;
}

// Capture-owned shared chain buffers stay immutable. Gain multiplication rounds
// before mono averaging, exactly as the previous scratch/process/write sequence.
inline float writeOutputChannelRouteWithGain(EndpointGain& gain, PackedOutputRoute route,
    const float* left, const float* right, float* const* outputs, int channelCount,
    int offset, int frames, bool enabled = true) noexcept
{
    if (!canWriteOutputChannelRoute(route, left, right, outputs, channelCount, enabled))
    {
        gain.processFrames(frames, [](int, float) {});
        return 0.0f;
    }
    float peak = 0.0f;
    gain.processFrames(frames, [&](int i, float scale)
    {
        const float scaledLeft = left[i] * scale, scaledRight = right[i] * scale;
        const auto value = route.mono ? 0.5f * scaledLeft + 0.5f * scaledRight : scaledLeft;
        outputs[route.left][offset + i] = value;
        peak = std::max(peak, std::abs(value));
        if (!route.mono)
        {
            outputs[route.right][offset + i] = scaledRight;
            peak = std::max(peak, std::abs(scaledRight));
        }
    });
    return peak;
}
}
