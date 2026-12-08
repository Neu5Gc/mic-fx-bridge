#pragma once
#include "ChainPreset.h"
#include "AudioPreferences.h"
#include "EndpointGain.h"
#include <array>
#include <charconv>

namespace mic_daw
{
// Stored chains and output routes are independent limits. Only chains selected
// by enabled, healthy outputs render; same-chain outputs share that work.
inline constexpr int maxRoutingChains = 16, maxOutputRoutes = 3;
inline bool parseEndpointGain(const juce::String& text, float& value)
{
    const auto bytes = text.toStdString();
    float candidate = 0;
    const auto parsed = std::from_chars(bytes.data(), bytes.data() + bytes.size(), candidate);
    if (parsed.ec != std::errc{} || parsed.ptr != bytes.data() + bytes.size() || !validEndpointGain(candidate)) return false;
    value = candidate; return true;
}
struct OutputRouteConfig
{
    juce::String backend = "wasapi", device, chainId = "chain-1";
    int channelSelection = 0, bufferSize = 0, fifoMs = defaultFifoTargetMs;
    bool enabled = false;
    float gainDb = 0.0f;
    bool operator==(const OutputRouteConfig&) const = default;
};
struct RoutingChainPreset { juce::String id, name; ChainPreset preset; };
struct RoutingGraph
{
    std::vector<RoutingChainPreset> chains;
    std::array<OutputRouteConfig, maxOutputRoutes> routes;
    juce::String selectedChainId = "chain-1";
    bool hasEnabledOutputFor(const juce::String& chainId) const
    {
        for (const auto& route : routes)
            if (route.enabled && route.device.isNotEmpty() && route.chainId == chainId) return true;
        return false;
    }
};
inline juce::Result validateRoutingGraph(const RoutingGraph& graph)
{
    const auto bad = [] { return juce::Result::fail("Invalid chain/output graph; existing settings retained."); };
    if (graph.chains.empty() || graph.chains.size() > maxRoutingChains) return bad();
    juce::StringArray ids;
    for (const auto& chain : graph.chains)
    {
        if (chain.id.isEmpty() || chain.id.length() > 80 || !chain.id.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_")
            || ids.contains(chain.id) || chain.name.trim().isEmpty() || chain.name.length() > 80) return bad();
        ids.add(chain.id);
        const auto checked = ChainPresetCodec::validate(chain.preset);
        if (checked.failed()) return checked;
    }
    if (!ids.contains(graph.selectedChainId)) return bad();
    for (const auto& route : graph.routes)
        if (!ids.contains(route.chainId) || !isValidAudioBackend(route.backend.toStdString())
            || route.device.length() > 32767 || !isValidOutputChannelSelection(route.channelSelection)
            || route.bufferSize < 0 || route.bufferSize > maxDeviceBufferSize
            || route.fifoMs < minFifoTargetMs || route.fifoMs > maxFifoTargetMs || !validEndpointGain(route.gainDb)) return bad();
    for (std::size_t a = 0; a < graph.routes.size(); ++a)
        for (std::size_t b = a + 1; b < graph.routes.size(); ++b)
        {
            const auto& x = graph.routes[a]; const auto& y = graph.routes[b];
            if (x.device.isEmpty() || x.device != y.device) continue;
            if (x.backend != y.backend)
            {
                if (x.backend != "asio" && y.backend != "asio") return bad();
                continue;
            }
            if (x.bufferSize != y.bufferSize) return bad();
            const auto rx = resolveOutputChannelRoute(x.channelSelection, 256);
            const auto ry = resolveOutputChannelRoute(y.channelSelection, 256);
            if (rx.first < ry.first + ry.count && ry.first < rx.first + rx.count) return bad();
        }
    return juce::Result::ok();
}
inline juce::String encodeRoutingGraph(const RoutingGraph& graph)
{
    juce::XmlElement xml("ROUTING");
    xml.setAttribute("version", 2); xml.setAttribute("selected", graph.selectedChainId);
    for (const auto& chain : graph.chains)
    {
        auto* c = xml.createNewChildElement("CHAIN");
        c->setAttribute("id", chain.id); c->setAttribute("name", chain.name);
        for (const auto& slot : chain.preset.slots)
        {
            auto* s = c->createNewChildElement("SLOT");
            s->setAttribute("path", slot.path); s->setAttribute("identifier", slot.identifier);
            s->setAttribute("format", slot.formatName); s->setAttribute("state", slot.stateBase64);
            s->setAttribute("active", slot.active ? 1 : 0); s->setAttribute("bypassed", slot.bypassed ? 1 : 0);
        }
    }
    for (const auto& route : graph.routes)
    {
        auto* r = xml.createNewChildElement("OUTPUT");
        r->setAttribute("backend", route.backend); r->setAttribute("device", route.device);
        r->setAttribute("chain", route.chainId); r->setAttribute("channel", route.channelSelection);
        r->setAttribute("buffer", route.bufferSize); r->setAttribute("fifo", route.fifoMs);
        r->setAttribute("enabled", route.enabled ? 1 : 0);
        r->setAttribute("gainDb", static_cast<double>(route.gainDb));
    }
    return xml.toString(juce::XmlElement::TextFormat().singleLine().withoutHeader());
}
inline juce::Result decodeRoutingGraph(const juce::String& text, RoutingGraph& destination)
{
    const auto bad = [] { return juce::Result::fail("Invalid routing schema, chain or output reference."); };
    auto xml = juce::parseXML(text);
    if (!xml || !xml->hasTagName("ROUTING")) return bad();
    const auto legacy = xml->getStringAttribute("version") == "1";
    if (!legacy && xml->getStringAttribute("version") != "2") return bad();
    RoutingGraph candidate; candidate.selectedChainId = xml->getStringAttribute("selected");
    OutputRouteConfig retiredFourth;
    int outputs = 0;
    const auto integer = [](const juce::XmlElement& e, const char* key, int& out)
    {
        auto value = e.getStringAttribute(key);
        if (value.isEmpty() || value.length() > 6 || !value.containsOnly("0123456789")) return false;
        out = value.getIntValue(); return juce::String(out) == value;
    };
    for (const auto* e : xml->getChildIterator())
    {
        if (e->hasTagName("CHAIN"))
        {
            if (candidate.chains.size() >= maxRoutingChains) return bad();
            RoutingChainPreset chain { e->getStringAttribute("id"), e->getStringAttribute("name"), {} };
            for (const auto* s : e->getChildIterator())
            {
                if (!s->hasTagName("SLOT") || s->getNumChildElements() != 0 || chain.preset.slots.size() >= 8) return bad();
                int active = 0, bypassed = 0;
                if (!integer(*s, "active", active) || active > 1 || !integer(*s, "bypassed", bypassed) || bypassed > 1) return bad();
                chain.preset.slots.push_back({ s->getStringAttribute("path"), s->getStringAttribute("identifier"),
                    s->getStringAttribute("format"), s->getStringAttribute("state"), bypassed != 0, active != 0 });
            }
            candidate.chains.push_back(std::move(chain));
        }
        else if (e->hasTagName("OUTPUT"))
        {
            if (outputs >= (legacy ? 4 : maxOutputRoutes) || e->getNumChildElements() != 0) return bad();
            OutputRouteConfig r;
            r.backend = e->getStringAttribute("backend"); r.device = e->getStringAttribute("device"); r.chainId = e->getStringAttribute("chain");
            int enabled = 0;
            if (!integer(*e, "channel", r.channelSelection) || !integer(*e, "buffer", r.bufferSize)
                || !integer(*e, "fifo", r.fifoMs) || !integer(*e, "enabled", enabled) || enabled > 1) return bad();
            r.enabled = enabled != 0;
            if ((!legacy || e->hasAttribute("gainDb")) && !parseEndpointGain(e->getStringAttribute("gainDb"), r.gainDb)) return bad();
            r.bufferSize = deviceBufferRequest(r.backend.toStdString(), r.bufferSize);
            if (outputs < maxOutputRoutes) candidate.routes[static_cast<std::size_t>(outputs)] = r;
            else if (r.device.isNotEmpty())
                return juce::Result::fail("These settings use Output 4. This version supports three outputs. Remove Output 4 in version 0.5.0 before importing; the original settings are retained.");
            else retiredFourth = r;
            ++outputs;
        }
        else return bad();
    }
    if (outputs != (legacy ? 4 : maxOutputRoutes)) return bad();
    if (legacy)
    {
        auto checkedFourth = candidate; checkedFourth.routes.back() = retiredFourth;
        if (validateRoutingGraph(checkedFourth).failed()) return bad();
    }
    auto checked = validateRoutingGraph(candidate);
    if (checked.wasOk()) destination = std::move(candidate);
    return checked;
}
}
