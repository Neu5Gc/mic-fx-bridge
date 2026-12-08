#pragma once
#include "SettingsSnapshot.h"
#include "SettingsDiskStore.h"
#include <filesystem>

namespace mic_daw
{
// Explicit snapshots only. Canonical autosave never writes into this directory.
class FullPresetStore
{
public:
    explicit FullPresetStore(juce::File folder) : directory(std::move(folder)) {}
    struct Entry { juce::String name; juce::File file; };
    std::vector<Entry> list() const
    {
        std::vector<Entry> result;
        auto files = directory.findChildFiles(juce::File::findFiles, false, "preset-*.settings");
        files.sort();
        for (const auto& file : files)
            result.push_back({ file.getFileNameWithoutExtension().substring(7), file });
        return result;
    }
    static bool validName(const juce::String& name)
    {
        return name.isNotEmpty() && name == name.trim() && name.length() <= 64
            && name.containsOnly("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -_");
    }
    juce::Result create(const juce::String& name, const SettingsSnapshot& snapshot) const
    {
        if (!validName(name)) return juce::Result::fail("Use 1-64 letters, numbers, spaces, - or _ for the preset name.");
        const auto existing = list();
        for (const auto& entry : existing)
            if (entry.name.equalsIgnoreCase(name)) return juce::Result::fail("This preset already exists. Select it and use Save preset, or choose another name.");
        if (existing.size() >= 128) return juce::Result::fail("128 presets already exist. Delete an unused preset before saving another.");
        const auto created = directory.createDirectory();
        if (created.failed()) return created;
        return SettingsSnapshotCodec::write(directory.getChildFile("preset-" + name + ".settings"), snapshot, SettingsScope::namedPreset);
    }
    juce::Result update(const Entry& entry, const SettingsSnapshot& snapshot) const
    {
        const auto valid = SettingsSnapshotCodec::validate(snapshot, SettingsScope::namedPreset);
        if (valid.failed()) return valid;
        if (!isStoreEntry(entry))
            return juce::Result::fail("Preset no longer exists. Save a new preset instead.");
        SettingsSnapshot previous;
        const auto read = SettingsSnapshotCodec::read(entry.file, previous, SettingsScope::namedPreset);
        if (read.failed()) return read;
        juce::MemoryBlock bytes;
        if (entry.file.getSize() > SettingsSnapshotCodec::maxFileBytes || !entry.file.loadFileAsData(bytes))
            return juce::Result::fail("Could not preserve the previous preset.");
        const auto backup = settings_disk_detail::writeBackupAtomically(entry.file.getSiblingFile(entry.file.getFileName() + ".bak"), bytes);
        if (backup.failed()) return backup;
        return SettingsSnapshotCodec::write(entry.file, snapshot, SettingsScope::namedPreset);
    }
    juce::Result rename(const Entry& entry, const juce::String& name) const
    {
        if (!validName(name)) return juce::Result::fail("Use 1-64 letters, numbers, spaces, - or _ for the preset name.");
        if (!isStoreEntry(entry)) return missingEntry();
        if (entry.name == name) return juce::Result::ok();
        const auto destination = directory.getChildFile("preset-" + name + ".settings");
        const auto sourceBackup = backupOf(entry.file);
        const auto destinationBackup = backupOf(destination);
        // Include folders and orphan backups: neither may be overwritten. On
        // Windows, a case-only change aliases the existing source and backup.
        for (const auto& child : directory.findChildFiles(juce::File::findFilesAndDirectories, false))
            if ((child.getFileName().equalsIgnoreCase(destination.getFileName()) && child != entry.file)
                || (child.getFileName().equalsIgnoreCase(destinationBackup.getFileName()) && child != sourceBackup))
                return juce::Result::fail("This preset name or its backup already exists. Choose another name.");

        juce::File archive;
        const auto preserved = preserve(entry, "recovery", archive);
        if (preserved.failed()) return preserved;
        const auto hadBackup = archive.getChildFile(sourceBackup.getFileName()).existsAsFile();
        const auto restore = [&] { return restoreOriginal(entry, archive, hadBackup); };
        // Drain both old names only after exact bytes have a verified recovery
        // copy. This also permits changing only the spelling's letter case.
        if (!entry.file.deleteFile() || (hadBackup && !sourceBackup.deleteFile()))
            return failedOperation("Could not remove the old preset name.", archive, restore());
        auto published = copyVerified(archive.getChildFile(entry.file.getFileName()), destination);
        const bool publishedPreset = published.wasOk();
        bool publishedBackup = false;
        if (published.wasOk() && hadBackup)
        {
            published = copyVerified(archive.getChildFile(sourceBackup.getFileName()), destinationBackup);
            publishedBackup = published.wasOk();
        }
        if (published.failed())
        {
            // Only remove names created by this operation, never a colliding
            // file created by another writer. Original bytes stay in archive.
            bool cleaned = true;
            if (publishedPreset) cleaned = destination.deleteFile();
            if (publishedBackup) cleaned = destinationBackup.deleteFile() && cleaned;
            return failedOperation(published.getErrorMessage()
                                   + (cleaned ? "" : " Could not remove a newly published name."), archive, restore());
        }
        return juce::Result::ok();
    }
    juce::Result remove(const Entry& entry) const
    {
        if (!isStoreEntry(entry)) return missingEntry();
        juce::File archive;
        const auto preserved = preserve(entry, "deleted", archive);
        if (preserved.failed()) return preserved;
        const auto backup = backupOf(entry.file);
        const auto hadBackup = archive.getChildFile(backup.getFileName()).existsAsFile();
        if (!entry.file.deleteFile() || (hadBackup && !backup.deleteFile()))
            return failedOperation("Could not delete the preset.", archive,
                                   restoreOriginal(entry, archive, hadBackup));
        return juce::Result::ok();
    }
private:
    static juce::File backupOf(const juce::File& file)
    {
        return file.getSiblingFile(file.getFileName() + ".bak");
    }
    static juce::Result missingEntry()
    {
        return juce::Result::fail("Preset no longer exists. Save a new preset instead.");
    }
    bool isStoreEntry(const Entry& entry) const
    {
        return validName(entry.name)
            && entry.file.getFullPathName() == directory.getChildFile("preset-" + entry.name + ".settings").getFullPathName()
            && !directory.isSymbolicLink() && !entry.file.isSymbolicLink() && entry.file.existsAsFile();
    }
    static juce::Result copyVerified(const juce::File& source, const juce::File& destination)
    {
        juce::MemoryBlock expected;
        if (!source.existsAsFile() || source.isSymbolicLink()
            || source.getSize() > SettingsSnapshotCodec::maxFileBytes || !source.loadFileAsData(expected))
            return juce::Result::fail("Could not read the preset or backup for preservation.");
        std::error_code error;
        const auto copied = std::filesystem::copy_file(
            std::filesystem::path(source.getFullPathName().toWideCharPointer()),
            std::filesystem::path(destination.getFullPathName().toWideCharPointer()),
            std::filesystem::copy_options::none, error);
        if (!copied || error) return juce::Result::fail("Could not create a preset copy without overwriting an existing file.");
        juce::MemoryBlock actual;
        if (!destination.loadFileAsData(actual) || actual != expected)
        {
            destination.deleteFile();
            return juce::Result::fail("Could not verify the preserved preset bytes.");
        }
        return juce::Result::ok();
    }
    juce::Result preserve(const Entry& entry, const juce::String& category, juce::File& archive) const
    {
        const auto backup = backupOf(entry.file);
        if (backup.exists() && (!backup.existsAsFile() || backup.isSymbolicLink()))
            return juce::Result::fail("The preset backup path is not a regular file.");
        const auto archiveRoot = directory.getChildFile(category);
        if (archiveRoot.isSymbolicLink()) return juce::Result::fail("The preset recovery folder must not be a link.");
        archive = archiveRoot.getChildFile(juce::Uuid().toString());
        const auto created = archive.createDirectory();
        if (created.failed()) return created;
        auto result = copyVerified(entry.file, archive.getChildFile(entry.file.getFileName()));
        if (result.wasOk() && backup.existsAsFile())
            result = copyVerified(backup, archive.getChildFile(backup.getFileName()));
        return result;
    }
    static juce::Result restoreOriginal(const Entry& entry, const juce::File& archive, bool hadBackup)
    {
        const auto restore = [&archive](const juce::File& file)
        {
            const auto original = archive.getChildFile(file.getFileName());
            if (!file.exists()) return copyVerified(original, file);
            juce::MemoryBlock expected, actual;
            if (!original.loadFileAsData(expected) || !file.loadFileAsData(actual) || expected != actual)
                return juce::Result::fail("The old name is occupied by different bytes.");
            return juce::Result::ok();
        };
        auto result = restore(entry.file);
        const auto backup = backupOf(entry.file);
        if (hadBackup)
        {
            const auto restored = restore(backup);
            if (restored.failed()) result = restored;
        }
        return result;
    }
    static juce::Result failedOperation(const juce::String& reason, const juce::File& archive,
                                       const juce::Result& restored)
    {
        return juce::Result::fail(reason + (restored.failed() ? " Restoring the old name also failed." : " The old name was restored.")
                                 + " Recoverable original files: " + archive.getFullPathName());
    }
    juce::File directory;
};
}
