#pragma once

#include "ChainPreset.h"
#include "LegacySettings.h"
#include "AudioPreferences.h"
#include "RoutingGraph.h"
#include <charconv>
#include <cmath>

namespace mic_daw
{
// A full portable copy of the canonical PropertiesFile, including preferences
// owned by the UI. This is deliberately distinct from a chain-only preset.
struct SettingsSnapshot
{
    juce::StringPairArray properties { false };
};

struct DecodedSettingsSnapshot : AudioPreferences
{
    juce::String inputDevice;
    juce::String outputDevice;
    int inputChannelMode = 0;
    float inputGainDb = 0.0f;
    bool bridgeEnabled = true;
    bool autoRecover = true;
    ChainPreset chain;
    RoutingGraph graph;
};

enum class SettingsScope { current, namedPreset };

class SettingsSnapshotCodec final
{
public:
    static constexpr juce::int64 maxFileBytes = ChainPresetCodec::maxFileBytes;

    [[nodiscard]] static bool sameNamedContents(const SettingsSnapshot& current, const SettingsSnapshot& named)
    {
        DecodedSettingsSnapshot a, b;
        if (decode(current, a, SettingsScope::namedPreset).failed() || decode(named, b, SettingsScope::namedPreset).failed())
            return false;
        if (a.inputBackend != b.inputBackend || a.inputDevice != b.inputDevice || a.inputChannelMode != b.inputChannelMode
            || a.inputGainDb != b.inputGainDb || a.inputBufferSize != b.inputBufferSize
            || a.graph.routes != b.graph.routes || a.graph.chains.size() != b.graph.chains.size()) return false;
        for (std::size_t i = 0; i < a.graph.chains.size(); ++i)
        {
            auto& left = a.graph.chains[i];
            const auto& right = b.graph.chains[i];
            if (left.id != right.id || left.name != right.name || left.preset.slots.size() != right.preset.slots.size())
                return false;
            // Only adjust the decoded comparison copy. All stored FX bytes and
            // the exact equality used by imports and saves stay untouched.
            for (std::size_t j = 0; j < left.preset.slots.size(); ++j)
            {
                auto& x = left.preset.slots[j];
                const auto& y = right.preset.slots[j];
                if (x.stateBase64 == y.stateBase64 || x.identifier != y.identifier
                    || !x.identifier.startsWith("VST3-RX 11 Voice De-noise-")) continue;
                const auto reference = adaptiveProfileKey(y.stateBase64);
                if (!reference.empty() && reference == adaptiveProfileKey(x.stateBase64))
                    x.stateBase64 = y.stateBase64;
            }
            if (!ChainPresetCodec::equal(left.preset, right.preset)) return false;
        }
        return true;
    }

    [[nodiscard]] static juce::Result decode(const SettingsSnapshot& snapshot,
                                            DecodedSettingsSnapshot& destination,
                                            SettingsScope scope = SettingsScope::current)
    {
        const auto& values = snapshot.properties;
        if (values.size() > 256)
            return invalid();
        juce::int64 totalBytes = 0;
        for (int i = 0; i < values.size(); ++i)
        {
            const auto& key = values.getAllKeys()[i];
            if (key.isEmpty() || key.length() > 256)
                return invalid();
            totalBytes += static_cast<juce::int64>(values.getAllValues()[i].getNumBytesAsUTF8());
            if (totalBytes > maxFileBytes)
                return invalid();
        }

        DecodedSettingsSnapshot candidate;
        if (!values.containsKey("inputDevice") || !values.containsKey("outputDevice")
            || (scope == SettingsScope::current && !parseBool(values["bridgeEnabled"], candidate.bridgeEnabled))
            || (scope == SettingsScope::current && !parseBool(values["autoRecover"], candidate.autoRecover))
            || !parseInt(values["inputChannelMode"], 2, candidate.inputChannelMode))
            return invalid();
        candidate.inputDevice = values["inputDevice"];
        candidate.outputDevice = values["outputDevice"];
        if (values.containsKey("inputGainDb") && !parseEndpointGain(values["inputGainDb"], candidate.inputGainDb)) return invalid();
        if (candidate.inputDevice.length() > 32767 || candidate.outputDevice.length() > 32767)
            return invalid();

        if (!decodeAudioPreferences(values, candidate))
            return invalid();

        int count = 0;
        const auto rack = values.containsKey("pluginRackCount");
        if (values["pluginRackVersion"] == "2")
        {
            if (!values.containsKey("routingGraph") || values["pluginRackCount"] != "16") return invalid();
        }
        else if (rack)
        {
            if (values["pluginRackVersion"] != "1"
                || !parseInt(values["pluginRackCount"], ChainPresetCodec::maxSlots, count))
                return invalid();
        }
        else if (values["pluginPath"].isNotEmpty())
            count = 1;
        else if (values.containsKey("pluginRackVersion"))
            return invalid();
        // Pre-rack settings with no plugin are also valid full settings.
        for (const auto& name : values.getAllKeys())
        {
            if (!name.startsWith("pluginSlot"))
                continue;
            bool known = false;
            for (int index = 0; index < count && rack; ++index)
                for (const auto* suffix : { "Path", "Identifier", "Format", "State", "Bypassed", "Active" })
                    known = known || name == "pluginSlot" + juce::String(index) + suffix;
            if (!known)
                return invalid();
        }
        for (int index = 0; index < count; ++index)
        {
            const auto prefix = rack ? "pluginSlot" + juce::String(index) : juce::String("plugin");
            ChainPreset::Slot slot;
            slot.path = values[prefix + "Path"];
            slot.identifier = values[prefix + "Identifier"];
            slot.formatName = rack ? values[prefix + "Format"] : juce::String("VST3");
            slot.stateBase64 = values[prefix + "State"];
            if (!parseBool(values[prefix + "Bypassed"], slot.bypassed))
                return invalid();
            if (values.containsKey(prefix + "Active")
                && !parseBool(values[prefix + "Active"], slot.active))
                return invalid();
            candidate.chain.slots.push_back(std::move(slot));
        }
        const auto checked = ChainPresetCodec::validate(candidate.chain);
        if (checked.failed())
            return checked;
        if (values.containsKey("routingGraph"))
        {
            const auto routing = decodeRoutingGraph(values["routingGraph"], candidate.graph);
            if (routing.failed()) return routing;
        }
        else
        {
            candidate.graph.chains.push_back({ "chain-1", "Chain 1", candidate.chain });
            auto& first = candidate.graph.routes[0];
            first = { candidate.outputBackend, candidate.outputDevice, "chain-1", candidate.outputChannelSelection,
                candidate.outputBufferSize, candidate.fifoTargetMs, candidate.mainOutputEnabled };
            candidate.graph.routes[1] = { candidate.secondaryOutputBackend, candidate.secondaryOutputDevice, "chain-1",
                candidate.secondaryOutputChannelSelection, candidate.secondaryOutputBufferSize,
                candidate.secondaryOutputFifoMs, candidate.secondaryOutputEnabled };
            const auto graphChecked = validateRoutingGraph(candidate.graph);
            if (graphChecked.failed()) return graphChecked;
        }
        destination = std::move(candidate);
        return juce::Result::ok();
    }

    [[nodiscard]] static juce::Result validate(const SettingsSnapshot& snapshot, SettingsScope scope = SettingsScope::current)
    {
        DecodedSettingsSnapshot ignored;
        return decode(snapshot, ignored, scope);
    }

    [[nodiscard]] static juce::Result fromProperties(const juce::PropertySet& source,
                                                    SettingsSnapshot& destination)
    {
        const juce::ScopedLock lock(source.getLock());
        juce::PropertySet copy(source);
        SettingsSnapshot candidate { copy.getAllProperties() };
        stripRetiredSettings(candidate.properties);
        const auto result = validate(candidate);
        if (result.wasOk())
            destination = std::move(candidate);
        return result;
    }

    [[nodiscard]] static juce::Result applyToProperties(const SettingsSnapshot& snapshot,
                                                       juce::PropertySet& destination)
    {
        const auto result = validate(snapshot);
        if (result.failed())
            return result;
        const juce::ScopedLock lock(destination.getLock());
        destination.clear();
        for (int i = 0; i < snapshot.properties.size(); ++i)
            if (!isRetiredSetting(snapshot.properties.getAllKeys()[i]))
                destination.setValue(snapshot.properties.getAllKeys()[i],
                                     snapshot.properties.getAllValues()[i]);
        return juce::Result::ok();
    }

    [[nodiscard]] static juce::Result read(const juce::File& file, SettingsSnapshot& destination,
                                           SettingsScope scope = SettingsScope::current)
    {
        // Never interpret a chain export as complete settings, even if renamed
        // file contents happen to look like a legacy PropertiesFile.
        if (file.hasFileExtension("micfxchain"))
            return invalid();
        juce::FileInputStream stream(file);
        const auto length = stream.getTotalLength();
        if (!stream.openedOk() || length <= 0 || length > maxFileBytes)
            return juce::Result::fail(mic_daw::uiText("The settings file cannot be read or exceeds the size limit."));
        juce::MemoryBlock contents;
        if (stream.readIntoMemoryBlock(contents, static_cast<std::size_t>(length))
                != static_cast<std::size_t>(length) || stream.getStatus().failed())
            return invalid();
        const auto xml = juce::parseXML(juce::String::createStringFromData(
            contents.getData(), static_cast<int>(contents.getSize())));
        if (xml == nullptr || !xml->hasTagName("PROPERTIES") || xml->getNumChildElements() > 256)
            return invalid();
        SettingsSnapshot candidate;
        for (const auto* entry : xml->getChildIterator())
        {
            const auto name = entry->getStringAttribute("name");
            if (!entry->hasTagName("VALUE") || name.isEmpty()
                || candidate.properties.containsKey(name) || entry->getNumChildElements() > 1
                || (!entry->hasAttribute("val") && entry->getFirstChildElement() == nullptr)
                || (entry->getFirstChildElement() != nullptr && entry->hasAttribute("val")))
                return invalid();
            const auto value = entry->getFirstChildElement() != nullptr
                ? entry->getFirstChildElement()->toString(
                    juce::XmlElement::TextFormat().singleLine().withoutHeader())
                : entry->getStringAttribute("val");
            candidate.properties.set(name, value);
        }
        if (scope == SettingsScope::namedPreset) stripGlobalSettings(candidate.properties);
        const auto checked = validate(candidate, scope);
        if (checked.wasOk())
        {
            stripRetiredSettings(candidate.properties);
            destination = std::move(candidate);
        }
        return checked;
    }

    [[nodiscard]] static juce::Result write(const juce::File& file, const SettingsSnapshot& snapshot,
                                            SettingsScope scope = SettingsScope::current)
    {
        SettingsSnapshot cleaned = snapshot;
        if (scope == SettingsScope::namedPreset) stripGlobalSettings(cleaned.properties);
        const auto checked = validate(cleaned, scope);
        if (checked.failed())
            return checked;
        if (!file.hasFileExtension("settings") || file.isDirectory())
            return juce::Result::fail(mic_daw::uiText("Choose a file with the .settings extension."));
        if (file.getParentDirectory().createDirectory().failed())
            return writeFailed();
        stripRetiredSettings(cleaned.properties);
        juce::XmlElement xml("PROPERTIES");
        for (int i = 0; i < cleaned.properties.size(); ++i)
        {
            auto* entry = xml.createNewChildElement("VALUE");
            entry->setAttribute("name", cleaned.properties.getAllKeys()[i]);
            entry->setAttribute("val", cleaned.properties.getAllValues()[i]);
        }
        const auto text = xml.toString();
        if (text.getNumBytesAsUTF8() > static_cast<std::size_t>(maxFileBytes))
            return writeFailed();
        juce::TemporaryFile temporary(file);
        {
            juce::FileOutputStream output(temporary.getFile());
            if (!output.openedOk() || !output.write(text.toRawUTF8(), text.getNumBytesAsUTF8()))
                return writeFailed();
            output.flush();
            if (output.getStatus().failed())
                return writeFailed();
        }
        SettingsSnapshot verified;
        if (read(temporary.getFile(), verified, scope).failed()
            || verified.properties != cleaned.properties
            || !temporary.overwriteTargetFileWithTemporary())
            return writeFailed();
        return juce::Result::ok();
    }

private:
    // RX 11 serialises its six continuously learned noise levels even with
    // the editor closed. Recognise only the observed adaptive layout. Unknown
    // formats fall back to byte comparison. No plugin calls or audio-thread work.
    static std::string adaptiveProfileKey(const juce::String& state)
    {
        constexpr int limit = 32768;
        juce::MemoryBlock blob;
        const auto unpack = [&](const juce::String& text)
        {
            const auto size = text.upToFirstOccurrenceOf(".", false, false);
            if (size.length() > 5 || !size.containsOnly("0123456789")
                || !juce::isPositiveAndBelow(size.getIntValue(), limit)) return false;
            blob.reset();
            return blob.fromBase64Encoding(text) && blob.toBase64Encoding() == text;
        };
        if (state.length() > limit || !unpack(state) || blob.getSize() < 9) return {};
        const auto* data = static_cast<const char*>(blob.getData());
        const int xmlBytes = static_cast<int>(blob.getSize()) - 9;
        if (std::memcmp(data, "VC2!", 4) != 0 || juce::ByteOrder::littleEndianInt(data + 4) != static_cast<unsigned>(xmlBytes)
            || data[8 + xmlBytes] != 0 || !std::all_of(data + 8, data + 8 + xmlBytes,
                [](char ch) { return ch >= ' ' && ch <= '~'; })) return {};
        const auto xml = juce::String::fromUTF8(data + 8, xmlBytes);
        const juce::String prefix = "<?xml version=\"1.0\" encoding=\"UTF-8\"?> <VST3PluginState><IComponent>";
        const juce::String suffix = "</IComponent><IEditController>0.</IEditController></VST3PluginState>";
        if (!xml.startsWith(prefix) || !xml.endsWith(suffix)
            || !unpack(xml.substring(prefix.length(), xml.length() - suffix.length())) || blob.getSize() <= 16) return {};
        juce::MemoryInputStream component(blob, false);
        if (component.readInt() != 0x43becb || component.readInt() != 2
            || component.readInt() != static_cast<int>(blob.getSize()) - 12) return {};
        const int length = component.readInt();
        if (length < 1 || length > limit) return {};
        juce::GZIPDecompressorInputStream stream(component);
        std::string key(static_cast<std::size_t>(length) + 1, '\0');
        if (stream.read(key.data(), length + 1) != length) return {};
        key.resize(static_cast<std::size_t>(length));

        // Keep the manual threshold, mode, amount and every other byte exact.
        const std::string indent = "\n                        ";
        const auto field = [&](const std::string& name, const std::string& type)
        {
            return "\"" + name + "\" : {" + indent + "\"Type\" : \"" + type + "\"," + indent + "\"Value\" : ";
        };
        auto pos = key.find("\"DenoiserZL\" : {");
        pos = key.find(field("Enable Adaptive Learning", "Bool") + "true\n", pos);
        pos = key.find(field("Enable Learning", "Bool") + "false\n", pos);
        for (int i = 0; i < 6; ++i)
        {
            const auto slider = field("Threshold Slider " + std::to_string(i), "Float");
            pos = key.find(slider, pos);
            if (pos == std::string::npos) return {};
            pos += slider.size();
            const auto end = key.find('\n', pos);
            if (end == std::string::npos) return {};
            double level = 0;
            const auto parsed = std::from_chars(key.data() + pos, key.data() + end, level);
            if (parsed.ec != std::errc{} || parsed.ptr != key.data() + end || !std::isfinite(level)) return {};
            key.erase(pos, end - pos);
        }
        return key;
    }

    static void stripGlobalSettings(juce::StringPairArray& values)
    {
        for (const auto* key : { "uiTheme", "dspSampleRate", "bridgeEnabled", "autoRecover", "selectedPresetName", "presetModified" })
            values.remove(juce::StringRef(key));
    }
    static juce::Result invalid()
    {
        return juce::Result::fail(mic_daw::uiText("This is not a valid full settings file. The current settings are retained."));
    }
    static juce::Result writeFailed()
    {
        return juce::Result::fail(mic_daw::uiText("The settings file could not be saved safely. The existing file is retained."));
    }
    static bool parseBool(const juce::String& text, bool& value)
    {
        if (text != "0" && text != "1" && text != "false" && text != "true")
            return false;
        value = text == "1" || text == "true";
        return true;
    }
    static bool parseInt(const juce::String& text, int maximum, int& value)
    {
        if (text.isEmpty() || text.length() > 2 || !text.containsOnly("0123456789"))
            return false;
        value = text.getIntValue();
        return value <= maximum && juce::String(value) == text;
    }
};

// Preparation and durable write are both fallible. The publication callback is
// only reached after they succeed; it must not report a rollback after publishing.
// This same orchestration is used by AudioEngine and injectable failure tests.
template <typename RuntimeSlot, typename SlotFactory, typename BeforeCommit, typename Publish>
[[nodiscard]] juce::Result stageSettingsSnapshot(
    const SettingsSnapshot& snapshot, SlotFactory&& slotFactory,
    BeforeCommit&& beforeCommit, Publish&& publish)
{
    DecodedSettingsSnapshot decoded;
    std::vector<std::unique_ptr<RuntimeSlot>> slots;
    try
    {
        const auto checked = SettingsSnapshotCodec::decode(snapshot, decoded);
        if (checked.failed())
            return checked;
        const auto staged = stageChainPreset<RuntimeSlot>(decoded.chain,
            std::forward<SlotFactory>(slotFactory),
            [&](auto& candidates)
            {
                slots.swap(candidates);
                return juce::Result::ok();
            });
        if (staged.failed())
            return staged;
        const auto durable = beforeCommit();
        if (durable.failed())
            return durable;
    }
    catch (...)
    {
        return juce::Result::fail(mic_daw::uiText("Settings preparation failed; the current settings are retained."));
    }
    publish(decoded, slots);
    return juce::Result::ok();
}
// Transaction used by the live multi-chain engine and injected failure tests.
// No graph is published before all chains and the durable write succeed.
template <typename ChainRuntime, typename Factory, typename BeforeCommit, typename Publish>
juce::Result stageRoutingSettings(const SettingsSnapshot& snapshot, Factory&& factory,
    BeforeCommit&& beforeCommit, Publish&& publish)
{
    DecodedSettingsSnapshot decoded;
    std::vector<std::unique_ptr<ChainRuntime>> chains;
    try
    {
        auto result = SettingsSnapshotCodec::decode(snapshot, decoded);
        if (result.failed()) return result;
        for (const auto& source : decoded.graph.chains)
        {
            std::unique_ptr<ChainRuntime> chain;
            result = factory(source, chain, decoded);
            if (result.failed()) return result;
            if (!chain) return juce::Result::fail("A chain could not be prepared.");
            chains.push_back(std::move(chain));
        }
        result = beforeCommit();
        if (result.failed()) return result;
    }
    catch (...) { return juce::Result::fail("Routing settings preparation failed; current graph retained."); }
    publish(decoded, chains);
    return juce::Result::ok();
}
} // namespace mic_daw
