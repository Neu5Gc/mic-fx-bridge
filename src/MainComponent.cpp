#include "MainComponent.h"
#include "MeterReadout.h"
#include "SettingsDiskStore.h"
#include "UiLayout.h"

#include <cmath>
#include <initializer_list>

namespace
{
static_assert(mic_daw::FxSlotRow::maxSlots == AudioEngine::kMaxPluginSlots);
constexpr auto kMargin = 20;
constexpr auto kGap = 12;
constexpr auto kRowHeight = 30;
constexpr auto kFxRowHeight = 34;
constexpr auto kFxRowGap = 4;
constexpr auto kMinDiagnosticsHeight = 150;
constexpr auto kRmsLabelWidth = 142;

void styleSectionLabel(juce::Label& label)
{
    label.setJustificationType(juce::Justification::centredLeft);
}
} // namespace

//==============================================================================
MainComponent::PluginEditorWindow::PluginEditorWindow(
    juce::AudioPluginInstance& plugin,
    juce::LookAndFeel& hostLookAndFeel,
    std::function<void()> closeCallback)
    : juce::DocumentWindow(plugin.getName(),
                           juce::Colour(0xff171d27),
                           juce::DocumentWindow::minimiseButton
                               | juce::DocumentWindow::closeButton),
      onClose(std::move(closeCallback))
{
    juce::AudioProcessorEditor* editor = nullptr;
    if (plugin.hasEditor())
        editor = plugin.createEditorAndMakeActive();
    if (editor == nullptr)
    {
        editor = new juce::GenericAudioProcessorEditor(plugin);
        editor->setLookAndFeel(&hostLookAndFeel);
    }

    setUsingNativeTitleBar(true);
    setContentOwned(editor, true);
    setResizable(editor->isResizable(), false);
    centreWithSize(getWidth(), getHeight());
    setVisible(true);
    toFront(true);
}

MainComponent::PluginEditorWindow::~PluginEditorWindow()
{
    clearContentComponent();
}

void MainComponent::PluginEditorWindow::closeButtonPressed()
{
    setVisible(false);
    auto callback = onClose;
    juce::MessageManager::callAsync([callback = std::move(callback)]
    {
        if (callback)
            callback();
    });
}

//==============================================================================
MainComponent::MainComponent(bool previewOnly)
{
    presentPresetExitPrompt = [this](const juce::MessageBoxOptions& options, std::function<void(int)> complete)
    {
        presetExitDialog = std::make_unique<juce::AlertWindow>(options.getTitle(), options.getMessage(), options.getIconType(), this);
        presetExitDialog->setLookAndFeel(&lookAndFeel);
        presetExitDialog->addButton(options.getButtonText(0), 1, juce::KeyPress(juce::KeyPress::returnKey));
        presetExitDialog->addButton(options.getButtonText(1), 2);
        presetExitDialog->addButton(options.getButtonText(2), 0, juce::KeyPress(juce::KeyPress::escapeKey));
        presetExitDialog->enterModalState(true, juce::ModalCallbackFunction::create(
            [safeThis = juce::Component::SafePointer<MainComponent>(this), complete = std::move(complete)](int choice)
            {
                if (safeThis == nullptr || safeThis->shuttingDown) return;
                safeThis->presetExitDialog->setLookAndFeel(nullptr);
                safeThis->presetExitDialog.reset();
                complete(choice);
            }), false);
    };
    requestApplicationQuit = [] { if (auto* app = juce::JUCEApplicationBase::getInstance()) app->systemRequestedQuit(); };
    presentError = [this](const juce::String& title, const juce::String& message)
    {
        juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon,
            title, message, mic_daw::uiText("OK"), this);
    };
    if (!previewOnly) configureProperties();
    configureControls();
    setLookAndFeel(&lookAndFeel);
    applyTheme(currentTheme);
    engine.addChangeListener(this);

    if (settings != nullptr && persistenceBlockedReason.isEmpty())
    {
        static_cast<void>(protectSettingsBeforeSave());
        const auto restoreResult = engine.restoreSettings(*settings);
        if (restoreResult.failed())
        {
            persistenceBlockedReason = "Settings restore failed; existing settings are protected.\n"
                + restoreResult.getErrorMessage();
            engine.setBridgeEnabled(false);
        }
        const auto restored = engine.getPluginSlots();
        auto availableCount = 0;
        for (const auto& slot : restored)
            availableCount += slot.available ? 1 : 0;

        startupDiagnostics += mic_daw::uiText(u8"\n시작 복원: 저장 ", "\nStartup restore: stored ")
            + juce::String(expectedStartupPluginCount)
            + mic_daw::uiText(u8"개 / 체인 ", " / chain ")
            + juce::String(engine.getTotalPluginCount())
            + mic_daw::uiText(u8"개 / 사용 가능 ", " / available ")
            + juce::String(availableCount) + mic_daw::uiText(u8"개", "");
        if (engine.getTotalPluginCount() != expectedStartupPluginCount)
        {
            persistenceBlockedReason = mic_daw::uiText(
                u8"저장된 효과 수와 복원된 체인 수가 달라 기존 설정 덮어쓰기를 차단했습니다.",
                "The stored effect count does not match the restored chain. Existing settings will not be overwritten.");
            engine.setBridgeEnabled(false);
        }
        else if (startupSettingsProtected && persistenceBlockedReason.isEmpty())
        {
            updateSaveStatus(
                juce::String(expectedStartupPluginCount)
                    + mic_daw::uiText(u8"개 복원 · 자동 저장 준비",
                                      " restored | autosave ready"),
                startupDiagnostics, false);
        }
    }

    if (persistenceBlockedReason.isNotEmpty())
        updateSaveStatus(mic_daw::uiText(u8"저장 차단 · 기존 설정 보호 중",
                                          "Save blocked | protecting existing settings"),
                         persistenceBlockedReason + "\n" + startupDiagnostics, true);

    updateDeviceMenus();
    updateFromEngine();
    autosave.saved();
    observedPluginRevision = engine.getPluginChangeRevision();
    if (!previewOnly) startTimerHz(10);
    if (!previewOnly) refreshPresets();
    setSize(1100, 1180);
}

MainComponent::~MainComponent()
{
    stopTimer();
    shuttingDown = true;
    if (presetExitDialog) presetExitDialog->setLookAndFeel(nullptr);
    presetExitDialog.reset();


    ++pluginBrowserGeneration;
    ++settingsFileGeneration;
    pluginBrowserWindow.reset();
    fileChooser.reset();
    closePluginEditor();
    engine.removeChangeListener(this);
    const auto restartOnNextLaunch = engine.isBridgeEnabled();

    // Preserve a checkpoint before releaseResources as well as the final
    // stopped snapshot. A plugin that throws/returns empty retains its cache.
    if (!shutdownSnapshotCommitted)
        saveSettingsNow(false);
    engine.setBridgeEnabled(false);

    if (settings != nullptr)
    {
        if (!shutdownSnapshotCommitted && persistenceBlockedReason.isEmpty()
            && protectSettingsBeforeSave())
        {
            static_cast<void>(captureAndSaveCurrentSettings(true, restartOnNextLaunch));
        }

        // PropertiesFile's destructor otherwise retries even with its timer
        // disabled, bypassing our backup/restore guards after a failed save.
        settings->setNeedsToBeSaved(false);
    }

    setLookAndFeel(nullptr);
}

bool MainComponent::prepareToQuit()
{
    if (shutdownSnapshotCommitted)
        return true;
    if (!settingsFileBusy && pluginBrowserWindow) closePluginBrowser();
    if (presetQuitPromptOpen || settingsFileBusy || chooserBusy)
        return false;
    // A failed startup read must still be closable without touching its file.
    if (settings == nullptr || persistenceBlockedReason.isNotEmpty())
        return true;
    closePluginEditor();
    observePluginChanges();
    if (selectedPresetName.isNotEmpty() && presetModified && !presetQuitApproved)
    {
        askToSavePresetBeforeQuit();
        return false;
    }
    if (!protectSettingsBeforeSave())
    {
        presetQuitApproved = false;
        showError(mic_daw::uiText(u8"종료 전 저장에 실패했습니다",
                                    "Could not save before exit"),
                  saveStatusLabel.getTooltip());
        return false;
    }

    closePluginEditor();
    const auto revisionBeforeFinalSaves = observedPluginRevision;
    saveSettingsNow();
    const auto restartOnNextLaunch = engine.isBridgeEnabled();
    engine.setBridgeEnabled(false);
    const auto saved = captureAndSaveCurrentSettings(true, restartOnNextLaunch);
    if (saved.failed())
    {
        presetQuitApproved = false;
        engine.setBridgeEnabled(restartOnNextLaunch);
        const auto detail = saved.getErrorMessage();
        updateSaveStatus(mic_daw::uiText(u8"종료 전 저장 실패 · 창 유지",
                                          "Pre-exit save failed | window kept open"),
                         detail, true);
        showError(mic_daw::uiText(u8"종료 전 저장에 실패했습니다",
                                    "Could not save before exit"),
                  detail + mic_daw::uiText(
                               u8"\n최근 설정을 잃지 않도록 창을 유지합니다. 저장 상태를 확인한 뒤 다시 종료하세요.",
                               "\nThe window will stay open to avoid losing recent settings. Check the save status, then exit again."));
        autosave.retry(juce::Time::getMillisecondCounterHiRes());
        return false;
    }

    // setBridgeEnabled(false) emits one configuration revision when Run was on.
    // All other revisions during either canonical capture/release are newer
    // state that a clean named preset may not contain.
    const auto expectedStoppedRevision = revisionBeforeFinalSaves + (restartOnNextLaunch ? 1u : 0u);
    if (!presetQuitApproved && selectedPresetName.isNotEmpty()
        && engine.getPluginChangeRevision() != expectedStoppedRevision)
    {
        engine.setBridgeEnabled(restartOnNextLaunch);
        observePluginChanges();
        settingsChanged();
        saveSettingsNow();
        updateFromEngine();
        updateSaveStatus("Newer changes pending | window kept open",
            "The FX changed during the final save. Save the preset again, or choose No when exiting.", false);
        return false;
    }

    shutdownSnapshotCommitted = true;
    shuttingDown = true;
    stopTimer();
    return true;
}

void MainComponent::askToSavePresetBeforeQuit()
{
    presetQuitPromptOpen = true; settingsFileBusy = chooserBusy = true;
    updateFromEngine();
    auto options = juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
        .withTitle("Save preset before exit?")
        .withMessage("Save changes to '" + selectedPresetName + "' before exiting?\nCurrent settings and FX chains are autosaved separately.")
        .withButton("Yes").withButton("No").withButton("Cancel");
    presentPresetExitPrompt(options, [safeThis = juce::Component::SafePointer<MainComponent>(this)](int choice)
    {
        if (safeThis == nullptr) return;
        safeThis->presetQuitPromptOpen = false;
        safeThis->settingsFileBusy = safeThis->chooserBusy = false;
        safeThis->updateFromEngine();
        if (choice != 1 && choice != 2) return;
        if (choice == 1)
        {
            const auto saved = safeThis->saveSelectedPreset();
            if (saved.failed()) { safeThis->showError("Could not save preset", saved.getErrorMessage()); return; }
            if (safeThis->presetModified) return;
        }
        // Only an explicit No may discard newer named changes. After Yes,
        // prepareToQuit must still observe notifications arriving after save.
        safeThis->presetQuitApproved = choice == 2;
        safeThis->requestApplicationQuit();
    });
}

void MainComponent::configureProperties()
{
    juce::PropertiesFile::Options options;
    options.applicationName = "MicVstBridge";
    options.filenameSuffix = "settings";
    options.folderName = "MicVstBridge";
    options.storageFormat = juce::PropertiesFile::storeAsXML;
    // A rack snapshot updates multiple keys. Only the guarded explicit commit
    // may write it, never a PropertiesFile timer between those updates.
    options.millisecondsBeforeSaving = -1;
    appProperties.setStorageParameters(options);
    settings = appProperties.getUserSettings();
    if (settings == nullptr)
    {
        persistenceBlockedReason = mic_daw::uiText(
            u8"사용자 설정 파일을 열지 못했습니다.",
            "Could not open the user settings file.");
        return;
    }

    startupDiagnostics = mic_daw::uiText(u8"설정 경로: ", "Settings path: ")
                         + settings->getFile().getFullPathName();
    const auto validation = mic_daw::validateStartupSettings(
        *settings, AudioEngine::kMaxPluginSlots, expectedStartupPluginCount);
    if (validation.failed())
        persistenceBlockedReason = validation.getErrorMessage();

    lastPluginDirectory = settings->getValue("lastPluginDirectory");
    pluginSearchRoots = juce::StringArray::fromLines(settings->getValue("vstSearchRoots"));
    pluginSearchRoots.trim();
    pluginSearchRoots.removeEmptyStrings();
    pluginSearchRoots.removeDuplicates(true);
    currentTheme = mic_daw::readUiTheme(settings->getAllProperties());
    restorePresetAssociation();
}

void MainComponent::restorePresetAssociation()
{
    selectedPresetName = settings->getValue("selectedPresetName");
    if (!mic_daw::FullPresetStore::validName(selectedPresetName)) selectedPresetName.clear();
    presetModified = selectedPresetName.isNotEmpty() && settings->getBoolValue("presetModified", false);
}

bool MainComponent::protectSettingsBeforeSave()
{
    if (settings == nullptr || persistenceBlockedReason.isNotEmpty())
        return false;
    if (startupSettingsProtected)
        return true;

    const auto result = mic_daw::protectStartupSettings(*settings);
    startupSettingsProtected = result.wasOk();
    if (result.failed())
        updateSaveStatus(mic_daw::uiText(u8"저장 보류 · 시작 백업 실패",
                                          "Save deferred | startup backup failed"),
                         result.getErrorMessage(), true);
    return startupSettingsProtected;
}

void MainComponent::updateSaveStatus(const juce::String& text,
                                     const juce::String& detail,
                                     bool failed)
{
    saveStatusFailed = failed;
    saveStatusLabel.setText(text, juce::dontSendNotification);
    saveStatusLabel.setTooltip(detail);
    saveStatusLabel.setColour(juce::Label::textColourId,
                              findColour(failed ? mic_daw::themeWarningColourId : mic_daw::themeSuccessColourId));
}

juce::Result MainComponent::saveSettingsNow(bool manual, bool allowBlocking)
{
    autosave.retry(juce::Time::getMillisecondCounterHiRes());
    if (settings == nullptr || persistenceBlockedReason.isNotEmpty()
        || !protectSettingsBeforeSave())
    {
        auto detail = persistenceBlockedReason.isNotEmpty()
                          ? persistenceBlockedReason
                          : saveStatusLabel.getTooltip();
        if (detail.isEmpty())
            detail = mic_daw::uiText(u8"설정 저장소를 사용할 수 없습니다.",
                                      "The settings store is unavailable.");
        if (manual)
            showError(mic_daw::uiText(u8"설정을 저장하지 못했습니다",
                                        "Could not save settings"),
                       detail);
        return juce::Result::fail(detail);
    }

    const auto saved = captureAndSaveCurrentSettings(allowBlocking, engine.isBridgeEnabled());
    if (saved.failed())
    {
        updateSaveStatus(mic_daw::uiText(u8"저장 실패 · 다시 시도 중",
                                          "Save failed | retrying"),
                         saved.getErrorMessage(), true);
        if (manual)
            showError(mic_daw::uiText(u8"설정을 저장하지 못했습니다",
                                        "Could not save settings"),
                      saved.getErrorMessage());
        return saved;
    }

    autosave.saved();
    updateSaveStatus(
        (manual ? mic_daw::uiText(u8"저장 완료 · ", "Saved | ")
                : mic_daw::uiText(u8"자동 저장 완료 · ", "Autosaved | "))
            + juce::String(engine.getTotalPluginCount())
            + mic_daw::uiText(u8"개 · ", " effects | ")
            + juce::Time::getCurrentTime().formatted("%H:%M:%S"),
        settings->getFile().getFullPathName()
            + mic_daw::uiText(u8"\n이전 저장: .bak / 실행 시작 시 체인: .startup-backup",
                              "\nPrevious save: .bak / startup chain: .startup-backup"),
        false);
    return juce::Result::ok();
}

juce::Result MainComponent::captureAndSaveCurrentSettings(bool allowBlocking,
                                                         bool restartOnNextLaunch)
{
    juce::StringPairArray preferences(false);
    preferences.set("lastPluginDirectory", lastPluginDirectory);
    preferences.set("vstSearchRoots", pluginSearchRoots.joinIntoString("\n"));
    preferences.set("bridgeEnabled", restartOnNextLaunch ? "1" : "0");
    preferences.set("selectedPresetName", selectedPresetName);
    preferences.set("presetModified", presetModified ? "1" : "0");
    mic_daw::writeUiTheme(preferences, currentTheme);
    return mic_daw::captureAndSaveSettings(*settings, [&]
    {
        return engine.saveSettings(*settings, allowBlocking);
    }, preferences);
}

void MainComponent::settingsChanged()
{
    if (shuttingDown || persistenceBlockedReason.isNotEmpty())
        return;
    presetModified = selectedPresetName.isNotEmpty();
    if (presetModified) presetBox.setText(selectedPresetName + " *", juce::dontSendNotification);
    autosave.changed(juce::Time::getMillisecondCounterHiRes());
    updateSaveStatus(mic_daw::uiText(u8"변경됨 · 자동 저장 대기", "Changes pending | autosave in 5 seconds"),
                     mic_daw::uiText(u8"마지막 변경 후 5초 동안 추가 변경이 없으면 저장합니다.",
                                     "Saves after five seconds without another change."), false);
}

void MainComponent::observePluginChanges()
{
    const auto revision = engine.getPluginChangeRevision();
    if (revision != observedPluginRevision)
    {
        observedPluginRevision = revision;
        settingsChanged();
    }
}

juce::Result MainComponent::captureFullSettings(mic_daw::SettingsSnapshot& snapshot, bool capturePaused)
{
    if (settings == nullptr)
        return juce::Result::fail(mic_daw::uiText("The settings store is unavailable."));
    snapshot.properties = settings->getAllProperties();
    snapshot.properties.set("lastPluginDirectory", lastPluginDirectory);
    snapshot.properties.set("vstSearchRoots", pluginSearchRoots.joinIntoString("\n"));
    snapshot.properties.set("selectedPresetName", selectedPresetName);
    snapshot.properties.set("presetModified", presetModified ? "1" : "0");
    mic_daw::writeUiTheme(snapshot.properties, currentTheme);
    return capturePaused ? engine.captureSettingsSnapshot(snapshot, true) : engine.capturePresetSnapshot(snapshot);
}

juce::Result MainComponent::writeCurrentSettings(const mic_daw::SettingsSnapshot& snapshot,
                                                 bool recovering)
{
    if (settings == nullptr)
        return juce::Result::fail(mic_daw::uiText("The settings store is unavailable."));
    if (!recovering && (persistenceBlockedReason.isNotEmpty() || !protectSettingsBeforeSave()))
        return juce::Result::fail(persistenceBlockedReason.isNotEmpty()
                                     ? persistenceBlockedReason : saveStatusLabel.getTooltip());
    // A verified full snapshot replaces the canonical file only after its previous
    // valid contents have been backed up. Invalid originals are preserved by the
    // explicit recovery copy made before an import, never rotated over a good .bak.
    const auto target = settings->getFile();
    if (target.existsAsFile())
    {
        juce::MemoryBlock previous;
        if (target.getSize() > 96 * 1024 * 1024 || !target.loadFileAsData(previous))
            return juce::Result::fail(mic_daw::uiText("Could not preserve the current settings file."));
        mic_daw::SettingsSnapshot previousSnapshot;
        if (mic_daw::SettingsSnapshotCodec::read(target, previousSnapshot).wasOk())
        {
            const auto backup = mic_daw::settings_disk_detail::writeBackupAtomically(
                target.getSiblingFile(target.getFileName() + ".bak"), previous);
            if (backup.failed())
                return backup;
        }
    }
    const auto written = mic_daw::SettingsSnapshotCodec::write(target, snapshot);
    if (written.failed())
        return written;
    const auto applied = mic_daw::SettingsSnapshotCodec::applyToProperties(snapshot, *settings);
    if (applied.failed())
        return applied;
    settings->setNeedsToBeSaved(false);
    return juce::Result::ok();
}

void MainComponent::finishSettingsFileOperation()
{
    settingsFileBusy = false;
    chooserBusy = false;
    if (!shuttingDown)
    {
        refreshPresets();
        updateFromEngine();
    }
}

void MainComponent::refreshPresets(const juce::String& selected)
{
    if (settings == nullptr) return;
    mic_daw::FullPresetStore store(settings->getFile().getParentDirectory().getChildFile("presets"));
    presetEntries = store.list();
    presetBox.clear(juce::dontSendNotification);
    for (std::size_t i = 0; i < presetEntries.size(); ++i)
        presetBox.addItem(presetEntries[i].name, static_cast<int>(i + 1));
    if (selected.isNotEmpty()) selectedPresetName = selected;
    bool found = false;
    for (std::size_t i = 0; i < presetEntries.size(); ++i)
        if (presetEntries[i].name == selectedPresetName)
        { presetBox.setSelectedId(static_cast<int>(i + 1), juce::dontSendNotification); found = true; }
    if (!found && selectedPresetName.isNotEmpty())
    {
        selectedPresetName.clear(); presetModified = false;
        autosave.changed(juce::Time::getMillisecondCounterHiRes());
    }
    if (presetModified) presetBox.setText(selectedPresetName + " *", juce::dontSendNotification);
}

void MainComponent::savePreset(bool updating, bool emptyChains)
{
    if (chooserBusy || shuttingDown || settings == nullptr) return;
    if (updating)
    {
        const auto result = saveSelectedPreset();
        if (result.failed()) showError("Could not save preset", result.getErrorMessage());
        return;
    }
    auto* dialog = new juce::AlertWindow(emptyChains ? "New preset" : "Save preset as",
        emptyChains ? "Start with empty FX chains. Keep devices, outputs, buffers and gains. Current settings will be backed up."
                    : "Save all devices, outputs, gains and FX chains. Autosave will not change this snapshot.",
        juce::MessageBoxIconType::NoIcon);
    dialog->setLookAndFeel(&lookAndFeel);
    dialog->addTextEditor("name", {}, "Name");
    dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    chooserBusy = settingsFileBusy = true; updateFromEngine();
    const auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, dialog, emptyChains](int choice)
    {
        if (safeThis == nullptr) return;
        const auto name = dialog->getTextEditorContents("name").trim();
        if (choice != 1) { safeThis->finishSettingsFileOperation(); return; }
        auto create = [safeThis, name, emptyChains](bool discard)
        {
            if (safeThis == nullptr) return;
            const auto result = safeThis->createPreset(name, emptyChains, discard);
            safeThis->finishSettingsFileOperation();
            if (result.failed()) safeThis->showError("Could not save preset", result.getErrorMessage());
        };
        if (emptyChains) safeThis->confirmPresetLeave("creating a new preset", std::move(create));
        else create(false);
    }), true);
}

juce::Result MainComponent::createPreset(const juce::String& name, bool emptyChains, bool discardUnsaved)
{
    if (settings == nullptr || persistenceBlockedReason.isNotEmpty())
        return juce::Result::fail("The settings store is unavailable.");
    if (!mic_daw::FullPresetStore::validName(name))
        return juce::Result::fail("Use 1-64 letters, numbers, spaces, - or _ for the preset name.");
    closePluginBrowser(); closePluginEditor(); observePluginChanges();
    mic_daw::SettingsSnapshot snapshot;
    const auto capturedRevision = engine.getPluginChangeRevision();
    auto result = captureFullSettings(snapshot);
    if (result.failed()) return result;
    snapshot.properties.remove(juce::StringRef("selectedPresetName"));
    snapshot.properties.remove(juce::StringRef("presetModified"));
    if (emptyChains)
    {
        if (!discardUnsaved && selectedPresetName.isNotEmpty()
            && engine.getPluginChangeRevision() != capturedRevision)
        {
            observePluginChanges(); settingsChanged();
            return juce::Result::fail("The current FX changed while creating a preset. Current preset kept. Save it again, or choose No.");
        }
        mic_daw::DecodedSettingsSnapshot decoded;
        result = mic_daw::SettingsSnapshotCodec::decode(snapshot, decoded);
        if (result.failed()) return result;
        for (auto& chain : decoded.graph.chains) chain.preset.slots.clear();
        snapshot.properties.set("routingGraph", mic_daw::encodeRoutingGraph(decoded.graph));
        return applyPresetSnapshot(std::move(snapshot), name, true, discardUnsaved);
    }
    result = mic_daw::FullPresetStore(settings->getFile().getParentDirectory().getChildFile("presets")).create(name, snapshot);
    if (result.wasOk()) presetSaved(name, capturedRevision);
    return result;
}

void MainComponent::presetSaved(const juce::String& name, std::uint64_t capturedRevision)
{
    // The snapshot may already be older than the running plugin after capture
    // resumes. Never acknowledge a notification that its bytes may not contain.
    observedPluginRevision = capturedRevision;
    presetModified = engine.getPluginChangeRevision() != capturedRevision;
    refreshPresets(name);
    autosave.changed(juce::Time::getMillisecondCounterHiRes());
    updateSaveStatus(presetModified ? "Preset saved | newer changes pending" : "Preset saved | " + name,
        "Current settings autosave separately; named presets change only when explicitly saved. Newer FX changes remain unsaved to this preset.", false);
    updateFromEngine();
}

juce::Result MainComponent::saveSelectedPreset()
{
    if (settings == nullptr || persistenceBlockedReason.isNotEmpty()) return juce::Result::fail("The settings store is unavailable.");
    const auto found = std::find_if(presetEntries.begin(), presetEntries.end(),
        [this](const auto& entry) { return entry.name == selectedPresetName; });
    if (found == presetEntries.end()) return juce::Result::fail("Select an existing preset or save a new preset.");
    const auto entry = *found;
    closePluginEditor(); observePluginChanges();
    mic_daw::SettingsSnapshot snapshot;
    const auto capturedRevision = engine.getPluginChangeRevision();
    auto result = captureFullSettings(snapshot);
    snapshot.properties.remove(juce::StringRef("selectedPresetName"));
    snapshot.properties.remove(juce::StringRef("presetModified"));
    if (result.wasOk())
        result = mic_daw::FullPresetStore(settings->getFile().getParentDirectory().getChildFile("presets")).update(entry, snapshot);
    if (result.wasOk()) presetSaved(entry.name, capturedRevision);
    return result;
}

void MainComponent::showPresetActions()
{
    if (chooserBusy || shuttingDown || settings == nullptr) return;
    juce::PopupMenu menu;
    menu.addItem(2, "New preset...");
    menu.addItem(1, "Save As...");
    menu.addSeparator();
    menu.addItem(3, "Rename...", selectedPresetName.isNotEmpty());
    menu.addItem(4, "Delete...", selectedPresetName.isNotEmpty());
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&loadButton),
        [safeThis = juce::Component::SafePointer<MainComponent>(this)](int choice)
        {
            if (safeThis == nullptr) return;
            if (choice == 1) safeThis->savePreset(false);
            else if (choice == 2) safeThis->savePreset(false, true);
            else if (choice == 3) safeThis->renamePreset();
            else if (choice == 4) safeThis->deletePreset();
        });
}

void MainComponent::renamePreset()
{
    if (chooserBusy || shuttingDown || settings == nullptr || selectedPresetName.isEmpty()) return;
    const auto found = std::find_if(presetEntries.begin(), presetEntries.end(),
        [this](const auto& entry) { return entry.name == selectedPresetName; });
    if (found == presetEntries.end()) return;
    const auto entry = *found;
    auto* dialog = new juce::AlertWindow("Rename preset", "Rename the saved preset. Current settings and unsaved changes are kept.", juce::MessageBoxIconType::NoIcon);
    dialog->setLookAndFeel(&lookAndFeel); dialog->addTextEditor("name", entry.name, "Name");
    dialog->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey)); dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    chooserBusy = settingsFileBusy = true; updateFromEngine();
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis = juce::Component::SafePointer<MainComponent>(this), dialog, entry](int choice)
        {
            if (safeThis == nullptr) return;
            const auto name = dialog->getTextEditorContents("name").trim();
            if (choice == 1)
            {
                const auto result = mic_daw::FullPresetStore(safeThis->settings->getFile().getParentDirectory().getChildFile("presets")).rename(entry, name);
                if (result.failed()) safeThis->showError("Could not rename preset", result.getErrorMessage());
                else { safeThis->selectedPresetName = name; safeThis->autosave.changed(juce::Time::getMillisecondCounterHiRes()); }
            }
            safeThis->finishSettingsFileOperation();
        }), true);
}

void MainComponent::deletePreset()
{
    if (chooserBusy || shuttingDown || settings == nullptr || selectedPresetName.isEmpty()) return;
    const auto found = std::find_if(presetEntries.begin(), presetEntries.end(),
        [this](const auto& entry) { return entry.name == selectedPresetName; });
    if (found == presetEntries.end()) return;
    const auto entry = *found;
    chooserBusy = settingsFileBusy = true; updateFromEngine();
    juce::AlertWindow::showOkCancelBox(juce::MessageBoxIconType::QuestionIcon, "Delete preset?",
        "Delete '" + entry.name + "'? Current settings and FX chains are kept. The preset file is archived for recovery.",
        "Delete", "Cancel", this, juce::ModalCallbackFunction::create(
            [safeThis = juce::Component::SafePointer<MainComponent>(this), entry](int choice)
            {
                if (safeThis == nullptr) return;
                if (choice == 1)
                {
                    const auto result = mic_daw::FullPresetStore(safeThis->settings->getFile().getParentDirectory().getChildFile("presets")).remove(entry);
                    if (result.failed()) safeThis->showError("Could not delete preset", result.getErrorMessage());
                    else
                    {
                        safeThis->selectedPresetName.clear(); safeThis->presetModified = false;
                        safeThis->autosave.changed(juce::Time::getMillisecondCounterHiRes());
                    }
                }
                safeThis->finishSettingsFileOperation();
            }));
}

void MainComponent::loadPreset()
{
    if (chooserBusy || shuttingDown || settings == nullptr) return;
    const int index = presetBox.getSelectedId() - 1;
    if (!juce::isPositiveAndBelow(index, static_cast<int>(presetEntries.size()))) return;
    const auto entry = presetEntries[static_cast<std::size_t>(index)];
    // The combo requests a change; selection commits only after a successful load.
    refreshPresets();
    if (entry.name == selectedPresetName && !presetModified
        && engine.getPluginChangeRevision() == observedPluginRevision) return;
    settingsFileBusy = chooserBusy = true;
    ++settingsFileGeneration;
    updateFromEngine();
    confirmSettingsLoad(entry.file);
}

juce::Result MainComponent::preserveSettingsBeforeLoad()
{
    if (settings == nullptr)
        return juce::Result::fail(mic_daw::uiText("The settings store is unavailable."));
    const auto original = settings->getFile();
    const auto directory = original.getParentDirectory().getChildFile("settings-recovery")
        .getChildFile(juce::Time::getCurrentTime().formatted("%Y%m%d-%H%M%S-")
                      + juce::Uuid().toString());
    const auto created = directory.createDirectory();
    if (created.failed())
        return created;
    for (const auto& suffix : { "", ".bak", ".startup-backup" })
    {
        const auto source = original.getSiblingFile(original.getFileName() + suffix);
        if (!source.existsAsFile())
            continue;
        const auto destination = directory.getChildFile(source.getFileName());
        juce::MemoryBlock before, after;
        if (source.getSize() > 96 * 1024 * 1024 || !source.loadFileAsData(before)
            || !destination.replaceWithData(before.getData(), before.getSize())
            || !destination.loadFileAsData(after) || before != after)
            return juce::Result::fail(mic_daw::uiText("Could not preserve the previous settings: ")
                                      + source.getFullPathName());
    }
    return juce::Result::ok();
}

void MainComponent::confirmSettingsLoad(const juce::File& file)
{
    mic_daw::SettingsSnapshot snapshot;
    const auto decoded = mic_daw::SettingsSnapshotCodec::read(file, snapshot);
    if (decoded.failed())
    {
        finishSettingsFileOperation();
        updateSaveStatus(mic_daw::uiText("Could not read settings"), decoded.getErrorMessage(), true);
        showError(mic_daw::uiText("Could not load settings"), decoded.getErrorMessage());
        return;
    }
    snapshot.properties.set("selectedPresetName", file.getFileNameWithoutExtension().substring(7));
    snapshot.properties.set("presetModified", "0");
    const auto name = file.getFileNameWithoutExtension().substring(7);
    confirmPresetLeave("switching", [safeThis = juce::Component::SafePointer<MainComponent>(this),
        file, name, snapshot = std::move(snapshot)](bool discard) mutable
    {
        if (safeThis == nullptr) return;
        // Reselecting the modified current preset can revert it. After Yes,
        // reload its newly saved bytes rather than the pre-question snapshot.
        auto result = juce::Result::ok();
        if (!discard && name == safeThis->selectedPresetName)
            result = mic_daw::SettingsSnapshotCodec::read(file, snapshot);
        if (result.wasOk()) result = safeThis->applyPresetSnapshot(std::move(snapshot), name, false, discard);
        safeThis->finishSettingsFileOperation();
        if (result.failed())
        {
            safeThis->updateSaveStatus("Load failed | current settings kept", result.getErrorMessage(), true);
            safeThis->showError("Could not load settings", result.getErrorMessage());
        }
    });
}

void MainComponent::confirmPresetLeave(const juce::String& action, std::function<void(bool)> proceed)
{
    closePluginBrowser(); closePluginEditor(); observePluginChanges();
    if (selectedPresetName.isEmpty() || !presetModified) { proceed(false); return; }
    const auto generation = settingsFileGeneration;
    const auto options = juce::MessageBoxOptions().withIconType(juce::MessageBoxIconType::QuestionIcon)
        .withTitle("Save preset before " + action + "?")
        .withMessage("Save changes to '" + selectedPresetName + "' before " + action + "?\n"
            "Yes saves this preset. No keeps its saved version. Previous current settings will be backed up.")
        .withButton("Yes").withButton("No").withButton("Cancel");
    presentPresetExitPrompt(options, [safeThis = juce::Component::SafePointer<MainComponent>(this),
        generation, proceed = std::move(proceed)](int choice) mutable
    {
        if (safeThis == nullptr || safeThis->settingsFileGeneration != generation) return;
        if (choice != 1 && choice != 2) { safeThis->finishSettingsFileOperation(); return; }
        if (choice == 1)
        {
            const auto saved = safeThis->saveSelectedPreset();
            safeThis->observePluginChanges();
            if (saved.failed() || safeThis->presetModified)
            {
                safeThis->finishSettingsFileOperation();
                if (saved.failed()) safeThis->showError("Could not save preset", saved.getErrorMessage());
                else safeThis->updateSaveStatus("Newer changes pending | current preset kept",
                    "The FX changed during saving. Save the preset again before switching, or choose No.", false);
                return;
            }
        }
        proceed(choice == 2);
    });
}
juce::Result MainComponent::applyPresetSnapshot(mic_daw::SettingsSnapshot snapshot, const juce::String& name, bool createNew, bool discardUnsaved)
{
    const auto sourceRevision = engine.getCurrentPluginStateRevision();
    closePluginBrowser(); closePluginEditor(); observePluginChanges();
    const bool protectSource = !discardUnsaved && selectedPresetName.isNotEmpty();
    if (protectSource && presetModified)
        return juce::Result::fail("The current preset has newer unsaved changes. Current preset kept. Save it again, or choose No.");
    snapshot.properties.set("selectedPresetName", name);
    snapshot.properties.set("presetModified", "0");
    mic_daw::SettingsSnapshot checkpoint;
    bool createdName = false;
    const auto checkSource = [this, protectSource, sourceRevision]
    {
        if (!protectSource || engine.getCurrentPluginStateRevision() == sourceRevision) return juce::Result::ok();
        observePluginChanges(); settingsChanged();
        return juce::Result::fail("The current FX changed while switching. Current preset kept. Save it again, or choose No to switch.");
    };
    auto result = engine.applySettingsSnapshot(snapshot, [this, &snapshot, &name, createNew, &checkpoint, &createdName, &checkSource]
    {
        // Stage the target first, then checkpoint the old graph with capture
        // drained. Preserve the durable-write-before-publish contract.
        auto saved = juce::Result::ok();
        saved = checkSource();
        if (saved.failed()) return saved;
        if (persistenceBlockedReason.isEmpty())
        {
            saved = captureFullSettings(checkpoint, true);
            if (saved.wasOk()) saved = checkSource();
            if (saved.wasOk()) saved = writeCurrentSettings(checkpoint);
            if (saved.failed()) return saved;
        }
        saved = preserveSettingsBeforeLoad();
        if (saved.failed()) return saved;
        saved = checkSource();
        if (saved.failed()) return saved;
        mic_daw::FullPresetStore store(settings->getFile().getParentDirectory().getChildFile("presets"));
        if (createNew)
        {
            auto named = snapshot;
            named.properties.remove(juce::StringRef("selectedPresetName"));
            named.properties.remove(juce::StringRef("presetModified"));
            saved = store.create(name, named);
            if (saved.failed()) return saved;
            createdName = true;
        }
        saved = writeCurrentSettings(snapshot, true);
        if (saved.failed() && createNew)
        {
            const auto rollback = store.remove({ name, settings->getFile().getParentDirectory()
                .getChildFile("presets").getChildFile("preset-" + name + ".settings") });
            if (rollback.failed()) return juce::Result::fail(saved.getErrorMessage()
                + " The new preset could not be archived: " + rollback.getErrorMessage());
        }
        return saved;
    }, [this, &checkpoint, &createdName, &name, &checkSource]
    {
        // This runs after target disk writes and after the old devices close,
        // immediately before the engine swaps graphs. No slow work follows a
        // successful revision check. A veto must undo the durable target first.
        const auto checked = checkSource();
        if (checked.wasOk()) return checked;
        auto restored = checkpoint;
        const auto captured = engine.captureSettingsSnapshot(restored, true);
        if (captured.failed()) restored = checkpoint;
        restored.properties.set("bridgeEnabled", checkpoint.properties["bridgeEnabled"]);
        restored.properties.set("presetModified", "1");
        const auto rollback = writeCurrentSettings(restored, true);
        auto detail = checked.getErrorMessage();
        if (rollback.failed()) detail += " Canonical rollback failed; preserve settings-recovery before restarting: " + rollback.getErrorMessage();
        if (createdName)
        {
            mic_daw::FullPresetStore store(settings->getFile().getParentDirectory().getChildFile("presets"));
            const auto archived = store.remove({ name, settings->getFile().getParentDirectory()
                .getChildFile("presets").getChildFile("preset-" + name + ".settings") });
            if (archived.failed()) detail += " New preset archival failed: " + archived.getErrorMessage();
        }
        return juce::Result::fail(detail);
    });
    if (result.failed()) return result;
    persistenceBlockedReason.clear();
    startupSettingsProtected = true;
    lastPluginDirectory = settings->getValue("lastPluginDirectory");
    pluginSearchRoots = juce::StringArray::fromLines(settings->getValue("vstSearchRoots"));
    pluginSearchRoots.trim(); pluginSearchRoots.removeEmptyStrings(); pluginSearchRoots.removeDuplicates(true);
    applyTheme(mic_daw::readUiTheme(settings->getAllProperties()));
    observedPluginRevision = engine.getPluginChangeRevision();
    autosave.saved(); presetModified = false;
    refreshPresets(name);
    for (auto& card : endpointCards) card->resetPresentation();
    updateDeviceMenus(); updateFromEngine();
    updateSaveStatus("Loaded | " + name, "Current settings autosave separately from this preset.", false);
    return juce::Result::ok();
}

juce::File MainComponent::getLastPluginDirectory() const
{
    if (juce::File::isAbsolutePath(lastPluginDirectory))
    {
        const juce::File lastDirectory(lastPluginDirectory);
        if (lastDirectory.isDirectory())
            return lastDirectory;
    }

    const auto slots = engine.getPluginSlots();
    for (auto index = slots.size(); index > 0; --index)
        if (juce::File::isAbsolutePath(slots[index - 1].path))
        {
            const auto directory = juce::File(slots[index - 1].path).getParentDirectory();
            if (directory.isDirectory())
                return directory;
        }

    for (const auto& path : PluginBrowserWindow::defaultSearchRoots())
    {
        const juce::File directory(path);
        if (directory.isDirectory())
            return directory;
    }
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
}

void MainComponent::rememberPluginDirectory(const juce::File& directory, bool addSearchRoot)
{
    if (!directory.isDirectory())
        return;
    lastPluginDirectory = directory.getFullPathName();
    if (addSearchRoot && !pluginSearchRoots.contains(lastPluginDirectory, true))
        pluginSearchRoots.add(lastPluginDirectory);

    settingsChanged();
}

void MainComponent::configureControls()
{
    lookAndFeel.setDefaultSansSerifTypefaceName(
        mic_daw::uiText(u8"Malgun Gothic", "Segoe UI"));
    mic_daw::applyUiTheme(lookAndFeel, currentTheme);

    titleLabel.setText("Mic FX Bridge", juce::dontSendNotification);
    chainBox.setTooltip("Edit the selected chain. Outputs sharing it hear all changes.");
    chainBox.setComponentID("chain-select");
    addChainButton.setComponentID("chain-add");
    duplicateChainButton.setComponentID("chain-duplicate");
    removeChainButton.setComponentID("chain-remove");
    duplicateChainButton.setTooltip("Create a separate copy with independent FX settings.");
    removeChainButton.setTooltip("Reassign this chain's outputs before removing it.");
    titleLabel.setFont(juce::Font(juce::FontOptions(28.0f, juce::Font::bold)));

    styleSectionLabel(driftLabel);
    driftLabel.setTooltip(mic_daw::uiText("FX latency sums the reported delay of active, processing-ready plugins. "
        "Inactive plugins add zero. Native Bypass may retain delay. Capture peak includes input conversion and FX; "
        "it excludes independent output callbacks. These processing times are not CPU utilisation or measured end-to-end latency."));
    styleSectionLabel(saveStatusLabel);
    saveStatusLabel.setFont(juce::Font(juce::FontOptions(12.0f)));
    browsePluginsButton.setTooltip(mic_daw::uiText(
        u8"설치 폴더에서 VST 파일을 찾고 이름이나 경로로 검색합니다.",
        "Find VST files in installation folders and search by name or path."));
    saveButton.setTooltip("Save current settings to the selected preset, or create a preset when none is selected.");
    loadButton.setTooltip("New preset, Save As, Rename or Delete. Chain edits autosave in current settings.");
    retryButton.setTooltip(mic_daw::uiText("Close and reopen the selected input and output devices."));
    refreshButton.setTooltip(mic_daw::uiText("Update the available input and output device lists."));
    logView.setMultiLine(true);
    logView.setReadOnly(true);
    logView.setScrollbarsShown(true);
    logView.setCaretVisible(false);
    logView.setFont(juce::Font(juce::FontOptions(14.0f).withName(
        mic_daw::uiText(u8"Malgun Gothic", "Segoe UI"))));

    rackContent.setComponentID("fx-rack");
    themeBox.setComponentID("theme-select");
    themeBox.addItem("Dark", 1); themeBox.addItem("Light", 2);
    themeBox.setTooltip("Appearance is saved with current settings and full presets.");
    themeBox.onChange = [this]
    {
        if (updatingControls) return;
        applyTheme(themeBox.getSelectedId() == 2 ? mic_daw::UiTheme::light : mic_daw::UiTheme::dark);
        settingsChanged();
    };
    dspRateBox.setComponentID("dsp-rate");
    retryButton.setComponentID("reconnect-audio"); refreshButton.setComponentID("refresh-devices");
    bridgeToggle.setComponentID("run-bridge"); autoRecoverToggle.setComponentID("auto-recover");
    for (int rate : mic_daw::dspSampleRates)
        dspRateBox.addItem(juce::String(rate / 1000.0, rate % 1000 == 0 ? 0 : 1) + " kHz", rate);
    dspRateBox.setTooltip("One processing rate for every FX chain. Devices use their own rates; conversion is applied when needed. Changing this briefly pauses audio.");
    dspRateBox.onChange = [this]
    {
        if (updatingControls || dspRateBox.getSelectedId() <= 0) return;
        closePluginEditor();
        const auto result = engine.setDspSampleRate(dspRateBox.getSelectedId());
        displayedDspRate = 0;
        if (result.failed()) showError("DSP sample rate", result.getErrorMessage());
        else settingsChanged();
        updateFromEngine();
    };

    for (auto* component : std::initializer_list<juce::Component*> { &titleLabel, &bridgeToggle, &autoRecoverToggle,
        &retryButton, &refreshButton, &presetLabel, &presetBox, &saveButton, &loadButton, &saveStatusLabel, &bodyViewport, &themeLabel, &themeBox,
        &dspRateLabel, &dspRateBox })
        addAndMakeVisible(component);
    bodyViewport.setViewedComponent(&bodyContent, false);
    bodyViewport.setScrollBarsShown(true, false);
    bodyViewport.setComponentID("console-scroll");
    bodyContent.setComponentID("console-body");
    for (auto* component : std::initializer_list<juce::Component*> { &pluginGroup, &browsePluginsButton, &rackContent,
        &chainBox, &addChainButton, &duplicateChainButton, &renameChainButton, &removeChainButton,
        &diagnosticsGroup, &driftLabel, &logView }) bodyContent.addAndMakeVisible(component);
    for (int i = 0; i < 4; ++i)
    {
        endpointCards[static_cast<std::size_t>(i)] = std::make_unique<mic_daw::EndpointCard>(engine, i - 1,
            [this] { settingsChanged(); updateFromEngine(); }, [this](const juce::String& text) { showError("Audio settings", text); });
        bodyContent.addAndMakeVisible(endpointCards[static_cast<std::size_t>(i)].get());
    }
    presetBox.setComponentID("preset-select"); saveButton.setComponentID("preset-save"); loadButton.setComponentID("preset-actions");
    presetBox.setTextWhenNothingSelected("Current settings (autosaved)");
    presetBox.setTooltip("Switch a saved full configuration. * means changes have not been saved to this preset.");
    presetBox.onChange = [this] { if (!updatingControls) loadPreset(); };

    for (int slotIndex = 0; slotIndex < AudioEngine::kMaxPluginSlots; ++slotIndex)
    {
        auto row = std::make_unique<FxSlotRow>(slotIndex);
        row->setComponentID("fx-slot-" + juce::String(slotIndex + 1));
        row->onLoad = [this](int index) { choosePlugin(index); };
        row->onEdit = [this](int index) { showPluginEditor(index); };
        row->onRemove = [this](int index) { removePlugin(index); };
        row->onMove = [this](int index, int destination) { movePlugin(index, destination); };
        row->onBypass = [this](int index, bool bypassed)
        {
            setPluginBypassed(index, bypassed);
        };
        row->onActive = [this](int index, bool active) { setPluginActive(index, active); };

        rackContent.addAndMakeVisible(row.get());
        fxRows[static_cast<std::size_t>(slotIndex)] = std::move(row);
    }

    bridgeToggle.onClick = [this]
    {
        if (!updatingControls)
        {
            engine.setBridgeEnabled(bridgeToggle.getToggleState());
            settingsChanged();
        }
    };
    autoRecoverToggle.onClick = [this]
    {
        if (!updatingControls)
        {
            engine.setAutoRecover(autoRecoverToggle.getToggleState());
            settingsChanged();
        }
    };
    retryButton.onClick = [this] { engine.retryNow(); };
    refreshButton.onClick = [this]
    {
        engine.refreshDeviceLists();
        updateDeviceMenus();
    };
    browsePluginsButton.onClick = [this]
    {
        choosePlugin(static_cast<int>(engine.getPluginSlots().size()));
    };
    chainBox.onChange = [this]
    {
        if (updatingControls || chooserBusy) return;
        const auto index = chainBox.getSelectedId() - 1;
        if (!juce::isPositiveAndBelow(index, displayedChainIds.size())) return;
        closePluginBrowser(); closePluginEditor();
        renderedSelectedChain.clear();
        const auto selected = engine.selectChain(displayedChainIds[index]);
        if (selected.failed()) showError("FX chain", selected.getErrorMessage());
        else settingsChanged();
        updateFromEngine();
    };
    addChainButton.onClick = [this]
    {
        closePluginBrowser(); closePluginEditor();
        acceptChainEdit(engine.addChain("Chain " + juce::String(static_cast<int>(engine.getChains().size()) + 1)));
    };
    duplicateChainButton.onClick = [this]
    {
        closePluginBrowser(); closePluginEditor();
        acceptChainEdit(engine.duplicateChain(engine.getSelectedChainId(), chainBox.getText() + " copy"));
    };
    renameChainButton.onClick = [this] { renameSelectedChain(); };
    removeChainButton.onClick = [this]
    {
        closePluginBrowser(); closePluginEditor();
        acceptChainEdit(engine.removeChain(engine.getSelectedChainId()));
    };
    saveButton.onClick = [this] { savePreset(selectedPresetName.isNotEmpty()); };
    loadButton.onClick = [this] { showPresetActions(); };
}

void MainComponent::paint(juce::Graphics& graphics)
{
    graphics.fillAll(findColour(mic_daw::themeBackgroundColourId));
}

void MainComponent::applyTheme(mic_daw::UiTheme theme)
{
    currentTheme = theme;
    mic_daw::applyUiTheme(lookAndFeel, theme);
    themeBox.setSelectedId(theme == mic_daw::UiTheme::light ? 2 : 1, juce::dontSendNotification);
    saveStatusLabel.setColour(juce::Label::textColourId, findColour(saveStatusFailed
        ? mic_daw::themeWarningColourId : mic_daw::themeSuccessColourId));
    sendLookAndFeelChange();
    if (pluginBrowserWindow) pluginBrowserWindow->sendLookAndFeelChange();
    repaint();
}

void MainComponent::acceptChainEdit(const juce::Result& result)
{
    if (result.wasOk()) settingsChanged();
    else showError("FX chain", result.getErrorMessage());
    updateFromEngine();
}

void MainComponent::renameSelectedChain()
{
    const auto id = engine.getSelectedChainId();
    auto* dialog = new juce::AlertWindow("Rename chain", "Choose a name for this FX chain.",
                                        juce::MessageBoxIconType::NoIcon);
    dialog->setLookAndFeel(&lookAndFeel);
    dialog->addTextEditor("name", chainBox.getText(), "Name");
    dialog->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    chooserBusy = true;
    updateFromEngine();
    const auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, dialog, id](int result)
    {
        if (safeThis == nullptr) return;
        safeThis->chooserBusy = false;
        if (result == 1)
            safeThis->acceptChainEdit(safeThis->engine.renameChain(id, dialog->getTextEditorContents("name")));
        else safeThis->updateFromEngine();
    }), true);
}

void MainComponent::resized()
{
    auto area = getLocalBounds().reduced(kMargin);
    constexpr int actionWidth = mic_daw::standardButtonWidth * 2 + 8;
    auto header = area.removeFromTop(54);
    auto settings = header.removeFromRight(actionWidth);
    titleLabel.setBounds(header.withTrimmedRight(16));
    auto dsp = settings.removeFromLeft(mic_daw::standardButtonWidth);
    settings.removeFromLeft(8);
    dspRateLabel.setBounds(dsp.removeFromTop(18)); dsp.removeFromTop(4);
    dspRateBox.setBounds(dsp.removeFromTop(mic_daw::standardButtonHeight));
    themeLabel.setBounds(settings.removeFromTop(18)); settings.removeFromTop(4);
    themeBox.setBounds(settings.removeFromTop(mic_daw::standardButtonHeight));
    area.removeFromTop(6);
    const auto placeButton = [](juce::Rectangle<int>& row, juce::Component& button)
    {
        button.setBounds(row.removeFromLeft(mic_daw::standardButtonWidth).withHeight(mic_daw::standardButtonHeight));
        row.removeFromLeft(8);
    };
    auto primary = area.removeFromTop(30);
    auto actions = primary.removeFromRight(actionWidth);
    placeButton(primary, bridgeToggle); placeButton(primary, autoRecoverToggle);
    placeButton(actions, retryButton); placeButton(actions, refreshButton);
    area.removeFromTop(8);
    auto presets = area.removeFromTop(30);
    actions = presets.removeFromRight(actionWidth);
    presetLabel.setBounds(presets.removeFromLeft(55));
    presetBox.setBounds(presets.withTrimmedRight(8));
    placeButton(actions, saveButton); placeButton(actions, loadButton);
    saveStatusLabel.setBounds(area.removeFromTop(22));
    bodyViewport.setBounds(area);
    const int width = bodyViewport.getWidth() - bodyViewport.getScrollBarThickness();
    constexpr int rackHeight = AudioEngine::kMaxPluginSlots * (kFxRowHeight + kFxRowGap) - kFxRowGap;
    constexpr int pluginHeight = 26 + 30 + 8 + 30 + 8 + rackHeight + 16;
    bodyContent.setSize(width, 672 + pluginHeight + kGap + kMinDiagnosticsHeight);
    auto content = bodyContent.getLocalBounds();
    const int cardWidth = (width - kGap) / 2;
    for (int i = 0; i < 4; ++i)
        endpointCards[static_cast<std::size_t>(i)]->setBounds((i % 2) * (cardWidth + kGap), (i / 2) * 336, cardWidth, 324);
    content.removeFromTop(672);
    auto pluginArea = content.removeFromTop(pluginHeight);
    pluginGroup.setBounds(pluginArea);
    auto pluginContent = pluginArea.reduced(14, 0);
    pluginContent.removeFromTop(26);
    pluginContent.removeFromBottom(16);
    auto chainsToolbar = pluginContent.removeFromTop(mic_daw::standardButtonHeight);
    chainBox.setBounds(chainsToolbar.removeFromLeft(chainsToolbar.getWidth() - 4 * (mic_daw::standardButtonWidth + 8)));
    chainsToolbar.removeFromLeft(8);
    placeButton(chainsToolbar, addChainButton); placeButton(chainsToolbar, duplicateChainButton);
    placeButton(chainsToolbar, renameChainButton); placeButton(chainsToolbar, removeChainButton);
    pluginContent.removeFromTop(8);
    auto pluginToolbar = pluginContent.removeFromTop(30);
    browsePluginsButton.setBounds(pluginToolbar.removeFromLeft(mic_daw::standardButtonWidth));
    pluginContent.removeFromTop(8);
    rackContent.setBounds(pluginContent.withHeight(rackHeight));

    auto rackArea = rackContent.getLocalBounds();
    for (auto& rowComponent : fxRows)
    {
        rowComponent->setBounds(rackArea.removeFromTop(kFxRowHeight));
        rackArea.removeFromTop(kFxRowGap);
    }

    content.removeFromTop(kGap);
    diagnosticsGroup.setBounds(content);
    auto diagnosticsContent = content.reduced(16, 20);
    driftLabel.setBounds(diagnosticsContent.removeFromTop(28));
    diagnosticsContent.removeFromTop(6);
    logView.setBounds(diagnosticsContent);
}

void MainComponent::changeListenerCallback(juce::ChangeBroadcaster*)
{
    updateDeviceMenus();
    updateFromEngine();
}

void MainComponent::timerCallback()
{
    const auto meters = engine.getMeterSnapshot();
    for (auto& card : endpointCards) card->updateLevels(meters.inputPeak, meters.inputRms, meters.outputPeak);
    const auto timing = engine.getProcessingTiming();
    driftLabel.setText("FX: " + juce::String(meters.pluginLatencySamples) + " samples | Capture peak "
        + juce::String(timing.callbackPeakMs, 2) + " ms | FX peak " + juce::String(timing.fxPeakMs, 2)
        + " ms | Over-budget blocks " + juce::String(timing.overBudget), juce::dontSendNotification);

    const auto log = startupDiagnostics + "\n" + engine.getRecentLog().joinIntoString("\n");
    if (logView.getText() != log)
    {
        logView.setText(log, false);
        logView.moveCaretToEnd();
    }

    updateFromEngine();
    observePluginChanges();
    if (!shuttingDown && !settingsFileBusy
        && autosave.due(juce::Time::getMillisecondCounterHiRes()))
        saveSettingsNow();
}

void MainComponent::updateDeviceMenus()
{
    for (auto& card : endpointCards) if (card) card->refresh();
}

void MainComponent::updateFromEngine()
{
    const juce::ScopedValueSetter<bool> guard(updatingControls, true);
    const auto controlsEnabled = !settingsFileBusy
                                 && persistenceBlockedReason.isEmpty();
    bridgeToggle.setToggleState(engine.isBridgeEnabled(), juce::dontSendNotification);
    autoRecoverToggle.setToggleState(engine.isAutoRecoverEnabled(), juce::dontSendNotification);
    bridgeToggle.setEnabled(controlsEnabled);
    autoRecoverToggle.setEnabled(controlsEnabled);
    retryButton.setEnabled(controlsEnabled);
    refreshButton.setEnabled(controlsEnabled);
    dspRateBox.setEnabled(controlsEnabled && !chooserBusy);
    const auto dspRate = engine.getDspSampleRate();
    if (!dspRateBox.isPopupActive() && displayedDspRate != dspRate)
    {
        dspRateBox.setSelectedId(dspRate, juce::dontSendNotification);
        displayedDspRate = dspRate;
    }
    for (auto& card : endpointCards) { card->setEnabled(controlsEnabled); card->refresh(); }
    juce::StringArray chainIds, chainNames;
    for (const auto& chain : engine.getChains()) { chainIds.add(chain.id); chainNames.add(chain.name); }
    if (!chainBox.isPopupActive() && (chainIds != displayedChainIds || chainNames != displayedChainNames
        || renderedSelectedChain != engine.getSelectedChainId()))
    {
        chainBox.clear(juce::dontSendNotification);
        chainBox.addItemList(chainNames, 1);
        chainBox.setSelectedId(chainIds.indexOf(engine.getSelectedChainId()) + 1, juce::dontSendNotification);
        displayedChainIds = chainIds; displayedChainNames = chainNames;
        renderedSelectedChain = engine.getSelectedChainId();
    }
    chainBox.setEnabled(controlsEnabled && !chooserBusy);
    addChainButton.setEnabled(controlsEnabled && !chooserBusy && chainIds.size() < 2);
    duplicateChainButton.setEnabled(addChainButton.isEnabled());
    renameChainButton.setEnabled(controlsEnabled && !chooserBusy);
    removeChainButton.setEnabled(controlsEnabled && !chooserBusy && chainIds.size() > 1);
    const auto fileControlsEnabled = !chooserBusy && !shuttingDown;
    saveButton.setEnabled(fileControlsEnabled && persistenceBlockedReason.isEmpty());
    loadButton.setEnabled(fileControlsEnabled && persistenceBlockedReason.isEmpty());
    presetBox.setEnabled(fileControlsEnabled);

    const auto plugins = engine.getPluginSlots();
    const auto pluginCount = juce::jmin(static_cast<int>(plugins.size()),
                                        AudioEngine::kMaxPluginSlots);
    browsePluginsButton.setEnabled(controlsEnabled && !chooserBusy
                                    && pluginCount < AudioEngine::kMaxPluginSlots);

    if (pluginEditorWindow != nullptr && editedPlugin != nullptr)
    {
        auto editorStillValid = false;
        for (int slotIndex = 0; slotIndex < pluginCount; ++slotIndex)
        {
            if (engine.getPlugin(slotIndex) == editedPlugin)
            {
                editedPluginSlot = slotIndex;
                editorStillValid = true;
                break;
            }
        }

        if (!editorStillValid)
            closePluginEditor();
    }

    for (int slotIndex = 0; slotIndex < AudioEngine::kMaxPluginSlots; ++slotIndex)
    {
        const auto* snapshot = slotIndex < pluginCount
                                   ? &plugins[static_cast<std::size_t>(slotIndex)]
                                   : nullptr;
        mic_daw::FxSlotState state;
        if (snapshot != nullptr)
            state = { snapshot->name, snapshot->path, snapshot->formatName, snapshot->restoreError,
                      snapshot->available, snapshot->bypassed, snapshot->active,
                      snapshot->reportedLatencySamples, snapshot->effectiveLatencySamples };
        fxRows[static_cast<std::size_t>(slotIndex)]->update(
            snapshot != nullptr ? &state : nullptr, pluginCount, controlsEnabled && !chooserBusy);
    }
}

void MainComponent::choosePlugin(int slotIndex)
{
    if (chooserBusy || persistenceBlockedReason.isNotEmpty()
        || slotIndex < 0 || slotIndex >= AudioEngine::kMaxPluginSlots)
        return;

    const auto pluginCount = static_cast<int>(engine.getPluginSlots().size());
    if (slotIndex > pluginCount)
        return;

    closePluginEditor();
    chooserBusy = true;
    updateFromEngine();

    const auto generation = ++pluginBrowserGeneration;
    const auto safeThis = juce::Component::SafePointer<MainComponent>(this);
    PluginBrowserWindow::Callbacks callbacks;
    callbacks.onPick = [safeThis, generation, slotIndex](const juce::File& file)
    {
        if (safeThis == nullptr || safeThis->pluginBrowserGeneration != generation)
            return;
        safeThis->closePluginBrowser();
        safeThis->loadPluginIntoSlot(slotIndex, file);
    };
    callbacks.onBrowseFile = [safeThis, generation, slotIndex]
    {
        if (safeThis == nullptr || safeThis->pluginBrowserGeneration != generation)
            return;
        safeThis->closePluginBrowser();
        safeThis->choosePluginFile(slotIndex);
    };
    callbacks.onFolderAdded = [safeThis, generation](const juce::File& folder)
    {
        if (safeThis != nullptr && safeThis->pluginBrowserGeneration == generation)
            safeThis->rememberPluginDirectory(folder, true);
    };
    callbacks.onClose = [safeThis, generation]
    {
        if (safeThis != nullptr && safeThis->pluginBrowserGeneration == generation)
            safeThis->closePluginBrowser();
    };

    pluginBrowserWindow = std::make_unique<PluginBrowserWindow>(
        getLastPluginDirectory(), pluginSearchRoots, std::move(callbacks), &lookAndFeel);
}

void MainComponent::closePluginBrowser()
{
    ++pluginBrowserGeneration;
    pluginBrowserWindow.reset();
    chooserBusy = settingsFileBusy;
    if (!shuttingDown)
    {
        refreshPresets();
        updateFromEngine();
    }
}

void MainComponent::choosePluginFile(int slotIndex)
{
    if (chooserBusy || shuttingDown
        || persistenceBlockedReason.isNotEmpty())
        return;
    chooserBusy = true;
    updateFromEngine();
    const auto generation = ++pluginBrowserGeneration;

    const auto chooserTitle = mic_daw::uiText(
        u8"VST3 효과 모듈을 선택하세요",
        "Select a VST3 effect module");
    constexpr auto chooserPattern = "*.vst3";

    fileChooser = std::make_unique<juce::FileChooser>(
        chooserTitle,
        getLastPluginDirectory(),
        chooserPattern);

    fileChooser->launchAsync(juce::FileBrowserComponent::openMode
                                 | juce::FileBrowserComponent::canSelectFiles
                                 | juce::FileBrowserComponent::canSelectDirectories,
                             [safeThis = juce::Component::SafePointer<MainComponent>(this),
                              slotIndex, generation](const juce::FileChooser& chooser)
    {
        if (safeThis == nullptr || safeThis->pluginBrowserGeneration != generation)
            return;

        const auto file = chooser.getResult();
        safeThis->chooserBusy = false;
        safeThis->updateFromEngine();

        if (file == juce::File{})
            return;

        safeThis->loadPluginIntoSlot(slotIndex, file);
    });
}

void MainComponent::loadPluginIntoSlot(int slotIndex, const juce::File& file)
{
    const auto currentCount = static_cast<int>(engine.getPluginSlots().size());
    if (slotIndex < 0 || slotIndex > currentCount || slotIndex >= AudioEngine::kMaxPluginSlots)
    {
        showError(mic_daw::uiText(u8"플러그인을 불러오지 못했습니다",
                                    "Could not load the plugin"),
                  mic_daw::uiText(
                      u8"선택하는 동안 효과 체인이 변경되었습니다. 다시 시도하세요.",
                      "The effects chain changed while you were selecting a plugin. Try again."));
        return;
    }

    // Remember the location even if loading fails; the change uses the same
    // quiet-period save as other preferences.
    rememberPluginDirectory(file.isDirectory() && !file.hasFileExtension("vst3")
                                ? file : file.getParentDirectory());
    closePluginEditor();
    const auto result = engine.loadPlugin(slotIndex, file);
    if (result.failed())
        showError(mic_daw::uiText(u8"플러그인을 불러오지 못했습니다",
                                    "Could not load the plugin"),
                  result.getErrorMessage());
    else
        settingsChanged();
    updateFromEngine();
}

void MainComponent::showPluginEditor(int slotIndex)
{
    if (chooserBusy || slotIndex < 0 || slotIndex >= AudioEngine::kMaxPluginSlots)
        return;

    auto* plugin = engine.getPlugin(slotIndex);
    if (plugin == nullptr)
        return;

    if (pluginEditorWindow != nullptr && editedPlugin == plugin
        && pluginEditorWindow->isVisible())
    {
        pluginEditorWindow->toFront(true);
        return;
    }

    closePluginEditor();
    plugin = engine.getPlugin(slotIndex);
    if (plugin == nullptr)
        return;

    const auto generation = ++pluginEditorGeneration;
    editedPlugin = plugin;
    editedPluginSlot = slotIndex;
    pluginEditorWindow = std::make_unique<PluginEditorWindow>(
        *plugin, lookAndFeel,
        [safeThis = juce::Component::SafePointer<MainComponent>(this), generation]
        {
            if (safeThis != nullptr
                && safeThis->pluginEditorGeneration == generation)
                safeThis->closePluginEditor();
        });
}

void MainComponent::closePluginEditor()
{
    const auto hadEditor = pluginEditorWindow != nullptr;
    ++pluginEditorGeneration;
    pluginEditorWindow.reset();
    editedPlugin = nullptr;
    editedPluginSlot = -1;
    if (hadEditor && !shuttingDown)
        settingsChanged();
}

void MainComponent::removePlugin(int slotIndex)
{
    if (chooserBusy || updatingControls)
        return;

    closePluginEditor();
    engine.clearPlugin(slotIndex);
    updateFromEngine();
    settingsChanged();
}

void MainComponent::movePlugin(int slotIndex, int destinationIndex)
{
    if (chooserBusy || updatingControls)
        return;

    closePluginEditor();
    if (engine.movePlugin(slotIndex, destinationIndex))
    {
        updateFromEngine();
        settingsChanged();
    }
}

void MainComponent::setPluginBypassed(int slotIndex, bool bypassed)
{
    if (chooserBusy || updatingControls)
        return;

    engine.setPluginBypassed(slotIndex, bypassed);
    updateFromEngine();
    settingsChanged();
}

void MainComponent::setPluginActive(int slotIndex, bool active)
{
    if (chooserBusy || updatingControls)
        return;

    const auto result = engine.setPluginActive(slotIndex, active);
    updateFromEngine();
    if (result.wasOk())
        settingsChanged();
    else
        showError(mic_daw::uiText("Could not activate FX"), result.getErrorMessage());
}

void MainComponent::showError(const juce::String& title, const juce::String& message)
{
    presentError(title, message);
}

juce::Colour MainComponent::colourForState(AudioEngine::EndpointState state)
{
    switch (state)
    {
        case AudioEngine::EndpointState::running:    return juce::Colour(0xff52d98c);
        case AudioEngine::EndpointState::waiting:    return juce::Colour(0xffffc857);
        case AudioEngine::EndpointState::recovering: return juce::Colour(0xff72a7ff);
        case AudioEngine::EndpointState::error:      return juce::Colour(0xffff6b6b);
        case AudioEngine::EndpointState::stopped:    return juce::Colour(0xff8c98aa);
    }

    return juce::Colours::white;
}

juce::String MainComponent::describeEndpoint(const AudioEngine::EndpointSnapshot& endpoint)
{
    auto text = endpoint.detail;
    if (endpoint.state == AudioEngine::EndpointState::running)
    {
        text = mic_daw::uiText(u8"정상 · ", "Running | ")
               + juce::String(endpoint.sampleRate / 1000.0, 1) + " kHz"
               + juce::String(u8" · ") + juce::String(endpoint.bufferSize) + " samples";
    }
    else if (endpoint.retryCount > 0)
    {
        text += mic_daw::uiText(u8" · 재시도 ", " | retry ")
                + juce::String(endpoint.retryCount) + mic_daw::uiText(u8"회", "");
    }

    return text;
}
