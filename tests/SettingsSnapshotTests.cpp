void testFullPresetStore();
#include "SettingsSnapshot.h"

#include <iostream>
#include <stdexcept>

namespace
{
int checks = 0;

void require(bool condition, const char* message)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

struct Fixture
{
    juce::File directory = juce::File::getCurrentWorkingDirectory().getChildFile(
        "settings-tests-" + juce::Uuid().toString());
    std::vector<juce::File> files;
    Fixture() { require(directory.createDirectory().wasOk(), "Create isolated fixture"); }
    ~Fixture()
    {
        for (const auto& file : files)
            static_cast<void>(file.deleteFile());
        static_cast<void>(directory.deleteFile());
    }
    juce::File file(const juce::String& name)
    {
        auto result = directory.getChildFile(name);
        files.push_back(result);
        return result;
    }
};

mic_daw::SettingsSnapshot settings()
{
    mic_daw::SettingsSnapshot snapshot;
    auto& p = snapshot.properties;
    p.set("bridgeEnabled", "1");
    p.set("autoRecover", "0");
    p.set("inputDevice", juce::String(u8"마이크 & Input"));
    p.set("outputDevice", "Virtual output");
    p.set("inputChannelMode", "1");
    p.set("lastPluginDirectory", "C:\\Synthetic\\Effects");
    p.set("vstSearchRoots", "C:\\Synthetic\\Effects\nD:\\More");
    p.set("futurePreference", "Preserve this value <exactly>");
    p.set("pluginRackVersion", "1");
    p.set("pluginRackCount", "2");
    for (int i = 0; i < 2; ++i)
    {
        const auto prefix = "pluginSlot" + juce::String(i);
        p.set(prefix + "Path", "C:\\Synthetic\\Effect" + juce::String(i) + ".vst3");
        p.set(prefix + "Identifier", "synthetic-effect-" + juce::String(i));
        p.set(prefix + "Format", "VST3");
        p.set(prefix + "Bypassed", i == 1 ? "1" : "0");
        p.set(prefix + "Active", i == 1 ? "0" : "1");
        const unsigned char state[] { 0, 127, 255, static_cast<unsigned char>(i) };
        p.set(prefix + "State", juce::MemoryBlock(state, sizeof(state)).toBase64Encoding());
    }
    return snapshot;
}

void testAdaptivePresetComparison()
{
    const auto make = [](int level, bool adaptive = true, int threshold = -8)
    {
        auto snapshot = settings();
        snapshot.properties.set("pluginSlot0Identifier", "VST3-RX 11 Voice De-noise-synthetic");
        auto profile = juce::String("{\"DenoiserZL\" : {\n");
        const auto add = [&](juce::String name, juce::String type, juce::String value)
        {
            profile += "\"" + name + "\" : {\n                        \"Type\" : \"" + type
                + "\",\n                        \"Value\" : " + value + "\n},\n";
        };
        add("Enable Adaptive Learning", "Bool", adaptive ? "true" : "false");
        add("Enable Learning", "Bool", "false");
        add("Threshold Db", "Float", juce::String(threshold));
        for (int i = 0; i < 6; ++i)
            add("Threshold Slider " + juce::String(i), "Float", juce::String(level - i));
        profile = profile.dropLastCharacters(2) + "}}\n";
        juce::MemoryOutputStream packed;
        {
            juce::GZIPCompressorOutputStream deflater(packed);
            deflater.write(profile.toRawUTF8(), profile.getNumBytesAsUTF8());
        }
        juce::MemoryOutputStream component;
        component.writeInt(0x43becb);
        component.writeInt(2);
        component.writeInt(static_cast<int>(packed.getDataSize()) + 4);
        component.writeInt(static_cast<int>(profile.getNumBytesAsUTF8()));
        component.write(packed.getData(), packed.getDataSize());
        const auto xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?> <VST3PluginState><IComponent>"
            + component.getMemoryBlock().toBase64Encoding()
            + "</IComponent><IEditController>0.</IEditController></VST3PluginState>";
        juce::MemoryOutputStream wrapper;
        wrapper.writeInt(0x21324356);
        wrapper.writeInt(static_cast<int>(xml.getNumBytesAsUTF8()));
        wrapper.writeString(xml);
        snapshot.properties.set("pluginSlot0State", wrapper.getMemoryBlock().toBase64Encoding());
        return snapshot;
    };
    const auto same = mic_daw::SettingsSnapshotCodec::sameNamedContents;
    auto saved = make(-85), current = make(-90);
    const auto original = current.properties["pluginSlot0State"];
    require(same(current, saved), "Automatic threshold updates alone are clean after restart");
    require(current.properties["pluginSlot0State"] == original, "Comparison preserves real FX state");
    require(!same(make(-90, false), make(-85, false)), "Manual thresholds are edits");
    require(!same(make(-90, true, -6), saved), "Explicit threshold changes still prompt");
    require(!same(make(-90, false), saved), "Changing adaptive mode still prompts");
    current.properties.set("pluginSlot0Bypassed", "1");
    require(!same(current, saved), "Bypass change alongside learning still prompts");
    current.properties.set("pluginSlot0Bypassed", "0");
    current.properties.set("pluginSlot0Identifier", "other");
    saved.properties.set("pluginSlot0Identifier", "other");
    require(!same(current, saved), "Unknown plugins keep exact comparison");
}

void testRoundtrip(Fixture& fixture)
{
    const auto source = settings();
    const auto file = fixture.file("roundtrip.settings");
    require(mic_daw::SettingsSnapshotCodec::write(file, source).wasOk(), "Write full settings");
    mic_daw::SettingsSnapshot restored;
    require(mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk(), "Read full settings");
    require(restored.properties == source.properties, "Exact full property and binary-state roundtrip");
    mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(restored, decoded).wasOk(), "Decode full settings");
    require(decoded.inputDevice == source.properties["inputDevice"]
        && decoded.outputDevice == "Virtual output" && decoded.inputChannelMode == 1
        && decoded.bridgeEnabled && !decoded.autoRecover, "Device, channel and run preferences");
    require(decoded.chain.slots.size() == 2 && decoded.chain.slots[1].bypassed
        && decoded.chain.slots[0].active && !decoded.chain.slots[1].active,
            "Rack order, independent activation and bypass retained");
    juce::PropertySet properties;
    properties.setValue("obsoletePreference", "remove me");
    require(mic_daw::SettingsSnapshotCodec::applyToProperties(restored, properties).wasOk(),
            "Apply full properties");
    require(!properties.containsKey("obsoletePreference"), "Full import replaces old preferences");
    mic_daw::SettingsSnapshot copied;
    require(mic_daw::SettingsSnapshotCodec::fromProperties(properties, copied).wasOk()
        && copied.properties == source.properties, "PropertySet compatibility and search preferences");
    const auto firstRun = fixture.file("first-run/initial.settings");
    require(mic_daw::SettingsSnapshotCodec::write(firstRun, source).wasOk()
        && mic_daw::SettingsSnapshotCodec::read(firstRun, copied).wasOk(),
        "First-run save creates the missing settings directory");
    static_cast<void>(firstRun.deleteFile());
    static_cast<void>(firstRun.getParentDirectory().deleteFile());
    for (const auto* suffix : { ".bak", ".startup-backup" })
    {
        const auto backup = fixture.file(juce::String("legacy.settings") + suffix);
        require(file.copyFileTo(backup), "Create backup fixture");
        require(mic_daw::SettingsSnapshotCodec::read(backup, copied).wasOk()
            && copied.properties == source.properties, "Read legacy settings backup");
    }
    auto xml = juce::parseXML(file);
    auto* nested = xml->createNewChildElement("VALUE");
    nested->setAttribute("name", "legacyXmlPreference");
    nested->createNewChildElement("DEVICE")->setAttribute("name", "Synthetic");
    require(xml->writeTo(file), "Write legacy nested XML value");
    require(mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk()
        && restored.properties["legacyXmlPreference"].contains("Synthetic"),
        "Nested PropertiesFile values remain compatible");
}

void testDspRatePreferences()
{
    auto snapshot = settings();
    mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).wasOk() && decoded.dspSampleRate == 48000,
        "Older snapshots default to independent 48 kHz DSP");
    for (int rate : mic_daw::dspSampleRates)
    {
        snapshot.properties.set("dspSampleRate", juce::String(rate));
        require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).wasOk() && decoded.dspSampleRate == rate,
            "Every supported global DSP rate roundtrips");
    }
    for (const auto* bad : {"", "0", "48000.0", "048000", "22050", "384000", "-48000", "NaN"})
    {
        snapshot.properties.set("dspSampleRate", bad);
        decoded.dspSampleRate = 96000;
        require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).failed() && decoded.dspSampleRate == 96000,
            "Malformed DSP rate fails without replacing destination state");
    }
}

void testRejectedData(Fixture& fixture)
{
    const auto valid = settings();
    const auto target = fixture.file("protected.settings");
    require(mic_daw::SettingsSnapshotCodec::write(target, valid).wasOk(), "Seed protected file");
    const auto original = target.loadFileAsString();
    const auto reject = [&](const mic_daw::SettingsSnapshot& candidate)
    {
        require(mic_daw::SettingsSnapshotCodec::validate(candidate).failed(), "Reject invalid snapshot");
        require(mic_daw::SettingsSnapshotCodec::write(target, candidate).failed()
            && target.loadFileAsString() == original, "Invalid save preserves original file");
        juce::PropertySet live;
        live.setValue("sentinel", "untouched");
        require(mic_daw::SettingsSnapshotCodec::applyToProperties(candidate, live).failed()
            && live.getValue("sentinel") == "untouched" && live.getAllProperties().size() == 1,
            "Invalid import preserves in-memory properties");
    };
    auto candidate = valid;
    candidate.properties.remove("inputDevice");
    reject(candidate);
    candidate.properties.set("InputDevice", "Wrong case");
    reject(candidate);
    for (const auto* key : { "bridgeEnabled", "autoRecover", "inputChannelMode", "pluginSlot0Active" })
    {
        candidate = valid;
        candidate.properties.set(key, "garbage");
        reject(candidate);
    }
    candidate = valid;
    candidate.properties.set("inputChannelMode", "3");
    reject(candidate);
    candidate = valid;
    candidate.properties.set("pluginRackCount", "9");
    reject(candidate);
    candidate = valid;
    candidate.properties.set("pluginSlot7Path", "C:\\Hidden.vst3");
    reject(candidate);
    candidate = valid;
    candidate.properties.set("pluginSlot0State", "16777217.A");
    reject(candidate);
    candidate = valid;
    candidate.properties.set("pluginSlot1State", "4.A");
    reject(candidate);
    const auto malformed = fixture.file("malformed.settings");
    for (const auto* text : { "<PROPERTIES>", "<MIC_FX_CHAIN version=\"1\" count=\"0\"/>",
             "<PROPERTIES><VALUE name=\"inputDevice\" val=\"a\"/><VALUE name=\"inputDevice\" val=\"b\"/></PROPERTIES>" })
    {
        require(malformed.replaceWithText(text), "Write malformed fixture");
        candidate = valid;
        require(mic_daw::SettingsSnapshotCodec::read(malformed, candidate).failed()
            && candidate.properties == valid.properties, "Read failure leaves destination unchanged");
    }
    const auto chainExtension = fixture.file("wrong.micfxchain");
    require(target.copyFileTo(chainExtension), "Seed mislabeled full file");
    require(mic_daw::SettingsSnapshotCodec::read(chainExtension, candidate).failed(),
            "Reject chain files as full settings");
    require(mic_daw::SettingsSnapshotCodec::write(chainExtension, valid).failed(),
            "Full snapshots require settings extension");
    require(mic_daw::SettingsSnapshotCodec::write(
        target.getChildFile("new.settings"), valid).failed(),
        "Filesystem failure is reported");
}

void testFullTransaction()
{
    const auto source = settings();
    mic_daw::SettingsSnapshot live = source;
    live.properties.set("inputDevice", "Current input");
    const auto original = live;
    int prepareCalls = 0;
    int writeCalls = 0;
    int publications = 0;
    int failSlot = -1;
    bool failWrite = false;
    bool throwPreparation = false;
    const auto apply = [&](const mic_daw::SettingsSnapshot& candidate)
    {
        prepareCalls = 0;
        return mic_daw::stageSettingsSnapshot<int>(candidate,
            [&](const mic_daw::ChainPreset::Slot&, std::unique_ptr<int>& slot)
            {
                if (throwPreparation)
                    throw std::runtime_error("Synthetic plugin preparation failure");
                if (prepareCalls++ == failSlot)
                    return juce::Result::fail("Synthetic missing plugin or preparation failure");
                slot = std::make_unique<int>(prepareCalls);
                return juce::Result::ok();
            },
            [&]
            {
                ++writeCalls;
                return failWrite ? juce::Result::fail("Synthetic disk failure") : juce::Result::ok();
            },
            [&](auto& decoded, auto& slots)
            {
                ++publications;
                require(slots.size() == 2, "Publish receives all prepared objects");
                require(decoded.inputDevice == source.properties["inputDevice"]
                    && decoded.inputChannelMode == 1 && decoded.bridgeEnabled && !decoded.autoRecover,
                    "Publish receives complete configuration");
                require(decoded.chain.slots[0].active && !decoded.chain.slots[1].active
                    && decoded.chain.slots[1].bypassed,
                    "Entire activation and bypass configuration survives staging");
                live = candidate;
            });
    };
    throwPreparation = true;
    require(apply(source).failed() && live.properties == original.properties
        && writeCalls == 0 && publications == 0, "Preparation exception preserves live settings");
    throwPreparation = false;
    for (int slot = 0; slot < 2; ++slot)
    {
        failSlot = slot;
        require(apply(source).failed() && live.properties == original.properties
            && writeCalls == 0 && publications == 0,
            "Missing or invalid plugin at any position preserves full configuration");
    }
    failSlot = -1;
    failWrite = true;
    require(apply(source).failed() && live.properties == original.properties
        && prepareCalls == 2 && writeCalls == 1 && publications == 0,
        "Disk failure after successful preparation still preserves all live configuration");
    failWrite = false;
    auto invalid = source;
    invalid.properties.set("pluginSlot0State", "broken");
    require(apply(invalid).failed() && live.properties == original.properties
        && prepareCalls == 0 && writeCalls == 1 && publications == 0,
        "Malformed state stops before factories and publication");
    invalid = source;
    invalid.properties.set("pluginSlot1Active", "bad");
    require(apply(invalid).failed() && live.properties == original.properties
        && prepareCalls == 0 && writeCalls == 1 && publications == 0,
        "Malformed activation stops before factories, disk write and publication");
    require(apply(source).wasOk() && live.properties == source.properties
        && writeCalls == 2 && publications == 1, "Complete snapshot publishes exactly once after durable write");
}
void testRetiredSettings(Fixture& fixture)
{
    const auto current = settings();
    for (int variant = 0; variant < 4; ++variant)
    {
        auto legacy = current;
        if (variant != 1)
            legacy.properties.set("correctionProfileJson", variant == 2 ? "{broken" : "{\"version\":2}");
        if (variant != 0)
            legacy.properties.set("correctionEnabled", variant == 3 ? "not-a-bool" : "1");
        mic_daw::DecodedSettingsSnapshot decoded;
        require(mic_daw::SettingsSnapshotCodec::decode(legacy, decoded).wasOk()
            && decoded.chain.slots.size() == 2 && decoded.inputChannelMode == 1,
            "Retired malformed/partial fields cannot block live configuration");
        juce::PropertySet destination;
        require(mic_daw::SettingsSnapshotCodec::applyToProperties(legacy, destination).wasOk()
            && !destination.containsKey("correctionProfileJson")
            && !destination.containsKey("correctionEnabled"), "Import drops retired fields");
        require(destination.getValue("futurePreference") == current.properties["futurePreference"],
            "Unrelated future preferences are preserved");
        const auto file = fixture.file("retired-" + juce::String(variant) + ".settings");
        require(mic_daw::SettingsSnapshotCodec::write(file, legacy).wasOk(), "Write migrated settings");
        mic_daw::SettingsSnapshot restored;
        require(mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk()
            && restored.properties == current.properties, "New files contain only active settings");
        require(legacy.properties.containsKey("correctionProfileJson")
            || legacy.properties.containsKey("correctionEnabled"), "Migration does not mutate its source");
        // Read an actual legacy PropertiesFile, not only a new sanitized export.
        juce::XmlElement xml("PROPERTIES");
        for (int i = 0; i < legacy.properties.size(); ++i)
        {
            auto* entry = xml.createNewChildElement("VALUE");
            entry->setAttribute("name", legacy.properties.getAllKeys()[i]);
            entry->setAttribute("val", legacy.properties.getAllValues()[i]);
        }
        require(xml.writeTo(file), "Write old-version fixture");
        const auto originalBytes = file.loadFileAsString();
        require(mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk()
            && restored.properties == current.properties && file.loadFileAsString() == originalBytes,
            "Reading an old profile ignores it without editing the file");
    }
}

void testActivationDefaults()
{
    auto legacy = settings();
    legacy.properties.remove("pluginSlot0Active");
    legacy.properties.remove("pluginSlot1Active");
    mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(legacy, decoded).wasOk()
        && decoded.chain.slots[0].active && decoded.chain.slots[1].active
        && decoded.chain.slots[1].bypassed, "Old settings default active without changing bypass");
    for (const auto* value : { "", "2", "TRUE", "garbage" })
    {
        legacy.properties.set("pluginSlot0Active", value);
        require(mic_daw::SettingsSnapshotCodec::decode(legacy, decoded).failed()
            && decoded.chain.slots[0].active && decoded.chain.slots[1].active,
            "Malformed optional activation flag preserves decoded destination");
    }
}

void testLatencyPreferences(Fixture& fixture)
{
    auto snapshot = settings();
    mic_daw::DecodedSettingsSnapshot decoded;
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).wasOk()
        && decoded.inputBackend == "wasapi" && decoded.outputBackend == "wasapi"
        && decoded.inputBufferSize == 0 && decoded.outputBufferSize == 0
        && decoded.fifoTargetMs == 60 && decoded.outputChannelSelection == 0,
        "Legacy settings retain their audio defaults and automatic output channels");
    require(!decoded.secondaryOutputEnabled && decoded.secondaryOutputDevice.isEmpty()
        && decoded.secondaryOutputBackend == "wasapi-low-latency" && decoded.secondaryOutputBufferSize == 0
        && decoded.secondaryOutputChannelSelection == 0 && decoded.secondaryOutputFifoMs == 20,
        "Legacy settings never enable or automatically assign a second output");
    require(decoded.mainOutputEnabled, "Legacy settings retain main output On");
    snapshot.properties.set("inputBackend", "asio");
    snapshot.properties.set("outputBackend", "wasapi-low-latency");
    snapshot.properties.set("inputBufferSize", "128");
    snapshot.properties.set("outputBufferSize", "480");
    snapshot.properties.set("fifoTargetMs", "15");
    snapshot.properties.set("outputChannelSelection", "259");
    snapshot.properties.set("secondaryOutputEnabled", "1");
    snapshot.properties.set("mainOutputEnabled", "0");
    snapshot.properties.set("secondaryOutputDevice", "Test cable");
    snapshot.properties.set("secondaryOutputBackend", "wasapi");
    snapshot.properties.set("secondaryOutputBufferSize", "256");
    snapshot.properties.set("secondaryOutputChannelSelection", "2");
    snapshot.properties.set("secondaryOutputFifoMs", "30");
    const auto file = fixture.file("latency.settings");
    require(mic_daw::SettingsSnapshotCodec::write(file, snapshot).wasOk(), "Save audio preferences");
    mic_daw::SettingsSnapshot restored;
    require(mic_daw::SettingsSnapshotCodec::read(file, restored).wasOk()
        && mic_daw::SettingsSnapshotCodec::decode(restored, decoded).wasOk()
        && decoded.inputBackend == "asio" && decoded.outputBackend == "wasapi-low-latency"
        && decoded.inputBufferSize == 0 && decoded.outputBufferSize == 480
        && decoded.fifoTargetMs == 15 && decoded.outputChannelSelection == 259,
        "Portable preferences retain output pair and WASAPI but ignore saved ASIO buffer requests");
    require(decoded.secondaryOutputEnabled && decoded.secondaryOutputDevice == "Test cable"
        && decoded.secondaryOutputBackend == "wasapi" && decoded.secondaryOutputBufferSize == 256
        && decoded.secondaryOutputChannelSelection == 2 && decoded.secondaryOutputFifoMs == 30,
        "Portable full settings restore independent second-output preferences exactly");
    require(!decoded.mainOutputEnabled && decoded.secondaryOutputEnabled,
        "Portable full settings retain main Off independently from second On");
    const auto bytes = file.loadFileAsString();
    const auto reject = [&](const char* key, const char* value)
    {
        auto invalid = snapshot;
        invalid.properties.set(key, value);
        decoded.fifoTargetMs = 123;
        require(mic_daw::SettingsSnapshotCodec::decode(invalid, decoded).failed()
            && decoded.fifoTargetMs == 123, "Invalid audio preferences leave decoded destination intact");
        require(mic_daw::SettingsSnapshotCodec::write(file, invalid).failed()
            && file.loadFileAsString() == bytes, "Invalid audio preferences preserve saved bytes");
    };
    for (const auto* value : { "", "ASIO", "unknown" })
        reject("inputBackend", value);
    reject("outputBackend", "exclusive");
    for (const auto* value : { "asio", "exclusive", "", "WASAPI" }) reject("secondaryOutputBackend", value);
    for (const auto* value : { "true", "2", "", "01" }) reject("secondaryOutputEnabled", value);
    for (const auto* value : { "true", "2", "", "01" }) reject("mainOutputEnabled", value);
    for (const auto* value : { "-1", "512", "1.0", "0259", "" }) reject("secondaryOutputChannelSelection", value);
    for (const auto* value : { "4", "201", "NaN", "020" }) reject("secondaryOutputFifoMs", value);
    for (const auto* value : { "-1", "32769", "1.0", "000128" }) reject("secondaryOutputBufferSize", value);
    for (const auto* value : { "-1", "1.0", "32769", "000128", "2147483647" })
        reject("inputBufferSize", value);
    reject("outputBufferSize", "bad");
    for (const auto* value : { "-1", "512", "1.0", "0259", "", "2147483647" })
        reject("outputChannelSelection", value);
    for (const auto* value : { "0", "1", "256", "257", "511" })
    {
        auto boundary = snapshot;
        boundary.properties.set("outputChannelSelection", value);
        require(mic_daw::SettingsSnapshotCodec::decode(boundary, decoded).wasOk()
            && decoded.outputChannelSelection == juce::String(value).getIntValue(),
            "All valid automatic, mono and stereo selection boundaries decode exactly");
    }
    for (const auto* value : { "0", "4", "201", "NaN", "060" })
        reject("fifoTargetMs", value);
    snapshot.properties.set("outputBackend", "asio");
    snapshot.properties.set("outputDevice", snapshot.properties["inputDevice"]);
    require(mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded).wasOk()
        && decoded.inputBufferSize == 0 && decoded.outputBufferSize == 0,
            "Old conflicting ASIO requests are both retired in favor of the driver");
    snapshot.properties.set("outputBufferSize", "0");
    require(mic_daw::SettingsSnapshotCodec::validate(snapshot).wasOk(),
            "Legacy duplex explicit/auto preferences remain importable");
}

} // namespace

int main()
{
    try
    {
        testFullPresetStore();
        testAdaptivePresetComparison();
        Fixture fixture;
        testRoundtrip(fixture);
        testDspRatePreferences();
        testRejectedData(fixture);
        testFullTransaction();
        testRetiredSettings(fixture);
        testLatencyPreferences(fixture);
        testActivationDefaults();
        std::cout << "SettingsSnapshotTests: " << checks << " checks passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "SettingsSnapshotTests failed after " << checks << " checks: " << error.what() << '\n';
        return 1;
    }
}
