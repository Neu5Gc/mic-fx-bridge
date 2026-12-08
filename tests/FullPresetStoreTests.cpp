#include "FullPresetStore.h"
#include <stdexcept>

void testFullPresetStore()
{
    const auto expect = [](bool condition, const char* why) { if (!condition) throw std::runtime_error(why); };
    const auto folder = juce::File::getCurrentWorkingDirectory().getChildFile("preset-tests-" + juce::Uuid().toString());
    mic_daw::FullPresetStore store(folder);
    mic_daw::SettingsSnapshot snapshot;
    auto& p = snapshot.properties;
    p.set("inputDevice", "Synthetic input"); p.set("outputDevice", "Synthetic output");
    p.set("inputChannelMode", "0"); p.set("bridgeEnabled", "1"); p.set("autoRecover", "1");
    p.set("pluginRackVersion", "1"); p.set("pluginRackCount", "0"); p.set("inputGainDb", "-6.0");
    expect(store.list().empty(), "No presets on first run");
    expect(store.create("../escape", snapshot).failed(), "Preset path traversal rejected");
    expect(!folder.exists(), "Invalid name must not create folder");
    expect(store.create("Broadcast", snapshot).wasOk(), "Create full preset");
    const auto entries = store.list();
    expect(entries.size() == 1 && entries[0].name == "Broadcast", "Preset list identifies saved snapshot");
    const auto original = entries[0].file.loadFileAsString();
    p.set("inputGainDb", "4.0");
    expect(store.create("broadcast", snapshot).failed(), "Duplicate names do not overwrite snapshots");
    expect(entries[0].file.loadFileAsString() == original, "Collision preserves original preset");
    expect(store.update(entries[0], snapshot).wasOk(), "Explicit update succeeds");
    const auto backup = entries[0].file.getSiblingFile(entries[0].file.getFileName() + ".bak");
    mic_daw::SettingsSnapshot restored;
    expect(mic_daw::SettingsSnapshotCodec::read(backup, restored, mic_daw::SettingsScope::namedPreset).wasOk() && restored.properties["inputGainDb"] == "-6.0", "Update preserves previous full snapshot");
    const auto updated = entries[0].file.loadFileAsString();
    p.set("inputGainDb", "NaN");
    expect(store.update(entries[0], snapshot).failed(), "Invalid updated state refused");
    expect(entries[0].file.loadFileAsString() == updated, "Failed update retains current preset");
    expect(store.update({ "Broadcast", folder.getSiblingFile("unexpected.settings") }, snapshot).failed(), "Update target must stay in store");
    p.set("inputGainDb", "4.0");
    expect(store.rename(entries[0], "../escape").failed(), "Rename traversal rejected");
    expect(store.rename({ "Broadcast", folder.getSiblingFile("preset-Broadcast.settings") }, "Elsewhere").failed(), "Rename outside store rejected");
    expect(store.remove({ "Broadcast", folder.getSiblingFile("preset-Broadcast.settings") }).failed(), "Remove outside store rejected");
    expect(store.remove({ "../Broadcast", entries[0].file }).failed(), "Remove invalid entry name rejected");
    expect(entries[0].file.loadFileAsString() == updated && backup.loadFileAsString() == original, "Rejected management preserves both generations");

    expect(store.create("Other", snapshot).wasOk(), "Create a collision fixture");
    expect(store.rename(entries[0], "oTHER").failed(), "Rename collision is case insensitive");
    expect(entries[0].file.loadFileAsString() == updated, "Collision retains original preset");
    const auto orphanBackup = folder.getChildFile("preset-Orphan.settings.bak");
    expect(orphanBackup.replaceWithText("orphan backup"), "Create orphan backup fixture");
    expect(store.rename(entries[0], "Orphan").failed() && orphanBackup.loadFileAsString() == "orphan backup", "Rename cannot overwrite an orphan backup");
    const auto blockedName = folder.getChildFile("preset-Blocked.settings");
    expect(blockedName.createDirectory().wasOk(), "Create folder collision fixture");
    expect(store.rename(entries[0], "Blocked").failed() && blockedName.isDirectory(), "Rename cannot overwrite a folder");

    expect(store.rename(entries[0], "broadcast").wasOk(), "Case-only rename succeeds");
    const auto find = [&store](const juce::String& name)
    {
        for (const auto& entry : store.list()) if (entry.name == name) return entry;
        throw std::runtime_error("Expected preset is missing");
    };
    const auto lower = find("broadcast");
    expect(lower.file.getFileName() == "preset-broadcast.settings" && lower.file.loadFileAsString() == updated,
           "Case-only rename publishes requested spelling and exact state");
    expect(lower.file.getSiblingFile(lower.file.getFileName() + ".bak").loadFileAsString() == original, "Case-only rename retains previous generation");
    expect(store.rename(lower, "Podcast").wasOk(), "Rename to a distinct name succeeds");
    const auto podcast = find("Podcast");
    expect(podcast.file.loadFileAsString() == updated && !lower.file.exists(), "Rename transfers exact state and removes old name");
    expect(store.update(lower, snapshot).failed() && store.remove(lower).failed(), "Stale management entries fail safely");
    const auto archives = folder.getChildFile("recovery").findChildFiles(juce::File::findDirectories, false);
    expect(archives.size() == 2, "Both renames preserve isolated recovery archives");
    for (const auto& archive : archives)
    {
        const auto files = archive.findChildFiles(juce::File::findFiles, false);
        expect(files.size() == 2, "Rename archive preserves preset and backup");
    }

    // Canonical autosave is a separate sibling and is never a CRUD target.
    const auto canonical = folder.getChildFile("MicVstBridge.settings");
    expect(canonical.replaceWithText("current canonical settings"), "Create isolated canonical fixture");
    expect(store.remove(podcast).wasOk(), "Delete preset succeeds");
    expect(!podcast.file.exists() && store.list().size() == 1, "Deleted preset disappears from list only");
    expect(canonical.loadFileAsString() == "current canonical settings", "Delete preserves canonical current state");
    const auto deleted = folder.getChildFile("deleted").findChildFiles(juce::File::findDirectories, false);
    expect(deleted.size() == 1, "Delete uses isolated recoverable archive");
    expect(deleted[0].getChildFile(podcast.file.getFileName()).loadFileAsString() == updated,
           "Deleted preset preserves exact latest bytes");
    expect(deleted[0].getChildFile(podcast.file.getFileName() + ".bak").loadFileAsString() == original,
           "Deleted preset preserves exact previous bytes");
    expect(store.create("Podcast", snapshot).wasOk(), "Deleted name can be reused without overwriting archive");
    expect(deleted[0].getChildFile(podcast.file.getFileName()).loadFileAsString() == updated, "Reused name preserves deleted generation");

    const auto failedFolder = folder.getChildFile("failed-store");
    mic_daw::FullPresetStore failedStore(failedFolder);
    expect(failedStore.create("Keep", snapshot).wasOk(), "Create failed archive fixture");
    const auto keep = failedStore.list()[0];
    const auto keepBytes = keep.file.loadFileAsString();
    expect(failedFolder.getChildFile("recovery").replaceWithText("blocked"), "Block recovery directory");
    expect(failedStore.rename(keep, "New").failed() && keep.file.loadFileAsString() == keepBytes,
           "Failed archive creation leaves original preset untouched");
    expect(failedFolder.getChildFile("deleted").replaceWithText("blocked"), "Block deleted directory");
    expect(failedStore.remove(keep).failed() && keep.file.loadFileAsString() == keepBytes,
           "Failed deletion archive leaves original preset untouched");
    expect(folder.getParentDirectory() == juce::File::getCurrentWorkingDirectory()
           && folder.getFileName().startsWith("preset-tests-") && folder.deleteRecursively(), "Remove isolated fixture tree");
}
