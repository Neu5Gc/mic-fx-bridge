#pragma once

#include <JuceHeader.h>

#include "AudioEngine.h"
#include "SettingsSnapshot.h"
#include "DebouncedSave.h"
#include "PluginBrowser.h"
#include "UiText.h"
#include "EndpointCard.h"
#include "FullPresetStore.h"
#include "FxSlotRow.h"
#include "OutputChannelSelector.h"
#include "UiTheme.h"


#include <array>
#include <cstdint>
#include <functional>
#include <memory>

class MainComponent final : public juce::Component,
                            private juce::ChangeListener,
                            private juce::Timer
{
public:
    // Preview is used only by device-free UI validation; it never reads user settings.
    explicit MainComponent(bool previewOnly = false);
    ~MainComponent() override;

    void paint(juce::Graphics& graphics) override;
    void resized() override;
    void startStartup();
    [[nodiscard]] bool prepareToQuit();

private:
    friend struct MainComponentTestAccess;
    class PluginEditorWindow final : public juce::DocumentWindow
    {
    public:
        PluginEditorWindow(juce::AudioPluginInstance& plugin,
                           juce::LookAndFeel& hostLookAndFeel,
                             std::function<void()> closeCallback,
                             std::function<void()> interactionCallback);
        ~PluginEditorWindow() override;
        void closeButtonPressed() override;
        WindowControlKind findControlAtPoint(juce::Point<float>) const override;
        void mouseDown(const juce::MouseEvent&) override;
        bool receivedEditorInput() const;

    private:
        std::function<void()> onClose;
        class InteractionWatch;
        std::unique_ptr<InteractionWatch> interaction;
    };

    using FxSlotRow = mic_daw::FxSlotRow;
    enum class StartupState { pending, restoring, ready };

    void finishStartup();
    void showStartupTransportPreferences();
    void changeListenerCallback(juce::ChangeBroadcaster*) override;
    void timerCallback() override;

    void configureProperties();
    void restorePresetAssociation();
    void configureControls();
    void applyTheme(mic_daw::UiTheme theme);
    void savePreset(bool updating, bool emptyChains = false);
    juce::Result createPreset(const juce::String& name, bool emptyChains, bool discardUnsaved = false);
    enum class LeaveChoice { clean, save, discard };
    juce::Result applyPresetSnapshot(mic_daw::SettingsSnapshot snapshot, const juce::String& name, bool createNew, LeaveChoice choice = LeaveChoice::clean);
    void confirmPresetLeave(const juce::String& action, std::function<void(LeaveChoice)> proceed);
    void verifyPendingPresetEdit();
    void markSelectedPresetItem();
    bool matchesSavedPreset(bool capturePaused, std::uint64_t& verifiedRevision);
    juce::Result saveSelectedPreset();
    void presetSaved(const juce::String& name, std::uint64_t capturedRevision, const mic_daw::SettingsSnapshot&);
    void showPresetActions();
    void renamePreset();
    void deletePreset();
    void askToSavePresetBeforeQuit();
    void refreshPresets(const juce::String& selected = {});
    void loadPreset();
    void confirmSettingsLoad(const juce::File& file);
    void finishSettingsFileOperation();
    [[nodiscard]] juce::Result preserveSettingsBeforeLoad();
    [[nodiscard]] juce::Result captureFullSettings(mic_daw::SettingsSnapshot& snapshot, bool capturePaused = false);
    [[nodiscard]] juce::Result writeCurrentSettings(const mic_daw::SettingsSnapshot& snapshot,
                                                   bool recovering = false);
    void settingsChanged(bool affectsPreset = true);
    void writeGlobalPreferences(juce::StringPairArray&) const;
    [[nodiscard]] juce::Result saveGlobalPreferences();
    void observePluginChanges();
    juce::Result saveSettingsNow(bool manual = false, bool allowBlocking = false);
    [[nodiscard]] juce::Result captureAndSaveCurrentSettings(bool allowBlocking,
                                                            bool restartOnNextLaunch);
    void updateSaveStatus(const juce::String& text, const juce::String& detail, bool failed);
    [[nodiscard]] bool protectSettingsBeforeSave();
    [[nodiscard]] juce::File getLastPluginDirectory() const;
    void rememberPluginDirectory(const juce::File& directory, bool addSearchRoot = false);
    void updateDeviceMenus();
    void updateFromEngine();
    void choosePlugin(int slotIndex);
    void choosePluginFile(int slotIndex);
    void loadPluginIntoSlot(int slotIndex, const juce::File& file);
    void closePluginBrowser();
    void showPluginEditor(int slotIndex);
    void closePluginEditor();
    void removePlugin(int slotIndex);
    void movePlugin(int slotIndex, int destinationIndex);
    void setPluginBypassed(int slotIndex, bool bypassed);
    void setPluginActive(int slotIndex, bool active);
    void renameSelectedChain();
    void acceptChainEdit(const juce::Result& result);
    void showError(const juce::String& title, const juce::String& message);

    [[nodiscard]] static juce::Colour colourForState(AudioEngine::EndpointState state);
    [[nodiscard]] static juce::String describeEndpoint(
        const AudioEngine::EndpointSnapshot& endpoint);

    AudioEngine engine;
    juce::ApplicationProperties appProperties;
    juce::PropertiesFile* settings = nullptr;
    juce::LookAndFeel_V4 lookAndFeel;
    mic_daw::UiTheme currentTheme = mic_daw::UiTheme::dark;
    juce::ComboBox themeBox;
    juce::Label themeLabel { {}, "Theme" };
    juce::ComboBox dspRateBox;
    juce::Label dspRateLabel { {}, "DSP rate" };
    int displayedDspRate = 0;
    bool saveStatusFailed = false;

    juce::Label titleLabel;
    juce::ToggleButton bridgeToggle { mic_daw::uiText(u8"브리지 실행", "Run bridge") };
    juce::ToggleButton autoRecoverToggle { mic_daw::uiText(u8"자동 복구", "Auto-recover") };
    juce::TextButton retryButton { mic_daw::uiText(u8"오디오 다시 연결", "Reconnect audio") };
    juce::TextButton refreshButton { mic_daw::uiText(u8"장치 목록 갱신", "Refresh device list") };
    juce::Component bodyContent;
    juce::Viewport bodyViewport;
    std::array<std::unique_ptr<mic_daw::EndpointCard>, 4> endpointCards;
    juce::ComboBox presetBox;
    juce::Label presetLabel { {}, "Preset" };
    std::vector<mic_daw::FullPresetStore::Entry> presetEntries;
    juce::String selectedPresetName;
    bool presetModified = false;

    juce::GroupComponent pluginGroup { "plugin", mic_daw::uiText(u8"효과 체인", "Effects chain") };
    juce::TextButton browsePluginsButton { mic_daw::uiText(u8"VST 탐색", "Browse VSTs") };
    juce::ComboBox chainBox;
    juce::StringArray displayedChainIds, displayedChainNames;
    juce::String renderedSelectedChain;
    juce::TextButton addChainButton { "Add chain" }, duplicateChainButton { "Duplicate chain" },
        renameChainButton { "Rename chain" }, removeChainButton { "Remove chain" };
    juce::TextButton saveButton { "Save preset" };
    juce::TextButton loadButton { "Preset actions..." };
    juce::Label saveStatusLabel;
    juce::Component rackContent;
    std::array<std::unique_ptr<FxSlotRow>, AudioEngine::kMaxPluginSlots> fxRows;

    juce::GroupComponent diagnosticsGroup { "diagnostics", mic_daw::uiText(u8"상태 및 로그", "Status and log") };
    juce::Label driftLabel;
    juce::TextEditor logView;

    std::unique_ptr<juce::FileChooser> fileChooser;
    std::unique_ptr<PluginBrowserWindow> pluginBrowserWindow;
    std::unique_ptr<PluginEditorWindow> pluginEditorWindow;
    juce::AudioPluginInstance* editedPlugin = nullptr;
    int editedPluginSlot = -1;
    std::uint64_t pluginEditorGeneration = 0;
    std::uint64_t pluginBrowserGeneration = 0;
    std::uint64_t settingsFileGeneration = 0;
    std::uint64_t observedPluginRevision = 0;
    juce::String lastPluginDirectory;
    juce::StringArray pluginSearchRoots;
    juce::String persistenceBlockedReason;
    juce::String startupDiagnostics;
    mic_daw::DebouncedSave autosave;
    mic_daw::DebouncedSave globalPreferenceSave;
    int expectedStartupPluginCount = 0;
    bool startupSettingsProtected = false;
    StartupState startupState;
    bool shuttingDown = false;
    bool shutdownSnapshotCommitted = false;
    bool chooserBusy = false;
    bool settingsFileBusy = false;
    bool updatingControls = false;
    bool presetQuitPromptOpen = false, presetQuitApproved = false;
    std::unique_ptr<juce::AlertWindow> presetExitDialog;
    std::function<void(const juce::MessageBoxOptions&, std::function<void(int)>)> presentPresetExitPrompt;
    std::function<void()> requestApplicationQuit;
    std::function<void(const juce::String&, const juce::String&)> presentError;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainComponent)
};
