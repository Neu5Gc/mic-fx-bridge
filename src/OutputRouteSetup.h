#pragma once
#include "RoutingGraph.h"

namespace mic_daw
{
// A newly selected shared device must commit channels and its common device
// period together, otherwise overlap validation prevents opening its selector.
inline juce::Result prepareSharedOutputSelection(OutputRouteConfig& candidate, int index,
    const std::array<OutputRouteConfig, maxOutputRoutes>& routes, int availableChannels)
{
    if (candidate.device.isEmpty()) return juce::Result::ok();
    bool shared = false;
    for (int i = 0; i < maxOutputRoutes; ++i)
        if (i != index && routes[static_cast<std::size_t>(i)].device == candidate.device
            && routes[static_cast<std::size_t>(i)].backend == candidate.backend)
        { shared = true; candidate.bufferSize = routes[static_cast<std::size_t>(i)].bufferSize; }
    if (!shared) return juce::Result::ok();
    const auto free = [&](int selection)
    {
        const auto selected = resolveOutputChannelRoute(selection, availableChannels);
        if (!selected.valid()) return false;
        for (int i = 0; i < maxOutputRoutes; ++i)
        {
            const auto& route = routes[static_cast<std::size_t>(i)];
            if (i == index || route.device != candidate.device || route.backend != candidate.backend) continue;
            const auto used = resolveOutputChannelRoute(route.channelSelection, maxOutputChannels);
            if (selected.first < used.first + used.count && used.first < selected.first + selected.count) return false;
        }
        return true;
    };
    if (free(candidate.channelSelection)) return juce::Result::ok();
    for (int first = 0; first + 1 < availableChannels; first += 2)
        if (free(firstStereoOutputSelection + first))
        { candidate.channelSelection = firstStereoOutputSelection + first; return juce::Result::ok(); }
    for (int first = 0; first < availableChannels; ++first)
        if (free(first + 1)) { candidate.channelSelection = first + 1; return juce::Result::ok(); }
    return juce::Result::fail("This device has no known free output channels. Start the existing output to discover its channels, or select another device. Overlapping outputs cannot be mixed.");
}
}
