#pragma once
#include "RoutingGraph.h"
#include <array>
namespace mic_daw
{
struct RoutingSessionSpec
{
    juce::String key, backend, device;
    int buffer = 0;
    bool capture = false;
    std::vector<int> routes;
};
// Production endpoint grouping and stable assignment. Capture owns slot zero;
// one ASIO driver is never opened by multiple sessions, whatever route order.
inline std::array<RoutingSessionSpec, maxOutputRoutes + 1> planRoutingSessions(const juce::String& inputBackend,
    const juce::String& inputDevice, int inputBuffer, const std::array<OutputRouteConfig, maxOutputRoutes>& routes,
    const std::array<juce::String, maxOutputRoutes + 1>& previousKeys)
{
    std::array<RoutingSessionSpec, maxOutputRoutes + 1> result;
    result[0] = {inputBackend + "|" + inputDevice, inputBackend, inputDevice, inputBuffer, true, {}};
    // Reserve every still-needed physical endpoint before allocating new ones.
    for (std::size_t s = 1; s < result.size(); ++s)
        for (const auto& route : routes)
        {
            const auto key = route.backend + "|" + route.device;
            if (!route.device.isEmpty() && previousKeys[s] == key && !(route.backend == "asio" && key == result[0].key))
                result[s] = {key, route.backend, route.device, route.bufferSize, false, {}};
        }
    for (std::size_t r = 0; r < routes.size(); ++r)
    {
        const auto& route = routes[r]; if (route.device.isEmpty()) continue;
        const auto key = route.backend + "|" + route.device;
        int chosen = route.backend == "asio" && key == result[0].key ? 0 : -1;
        for (int s = 1; chosen < 0 && s < maxOutputRoutes + 1; ++s) if (result[static_cast<std::size_t>(s)].key == key) chosen = s;
        for (int s = 1; chosen < 0 && s < maxOutputRoutes + 1; ++s)
            if (result[static_cast<std::size_t>(s)].key.isEmpty())
            { chosen = s; result[static_cast<std::size_t>(s)] = {key, route.backend, route.device, route.bufferSize, false, {}}; }
        if (chosen >= 0) result[static_cast<std::size_t>(chosen)].routes.push_back(static_cast<int>(r));
    }
    return result;
}
// The engine and fake-endpoint tests use this exact publication order. Drain
// every displaced physical session before any new driver instance may open.
template <typename Changed, typename Close, typename Publish, typename Configure, typename Open>
void applyRoutingSessionPlan(const std::array<RoutingSessionSpec, maxOutputRoutes + 1>& plan,
    Changed&& needsChange, Close&& close, Publish&& publishAssignments, Configure&& configure, Open&& open)
{
    std::array<bool, maxOutputRoutes + 1> changed;
    for (std::size_t i = 0; i < plan.size(); ++i) changed[i] = needsChange(i, plan[i]);
    for (std::size_t i = 0; i < plan.size(); ++i) if (changed[i]) close(i);
    publishAssignments();
    for (std::size_t i = 0; i < plan.size(); ++i) if (changed[i]) configure(i, plan[i]);
    for (std::size_t i = 0; i < plan.size(); ++i) open(i);
}}
