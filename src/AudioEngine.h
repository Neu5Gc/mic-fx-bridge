#pragma once
#include <JuceHeader.h>
#include "RecoveryState.h"
#include "RmsMeter.h"
#include "PeakAccumulator.h"
#include "SettingsSnapshot.h"
#include "LatencyObservation.h"
#include "ProcessingTiming.h"
#include "PluginActivation.h"
#include "SecondaryOutputTransport.h"
#include "RoutingRender.h"
#include <array>
#include <atomic>
#include <memory>
#include <map>
#include <optional>
#include <functional>
#include <vector>

class AudioEngine final : public juce::ChangeBroadcaster, private juce::Timer
{
public:
    static constexpr int kMaxPluginSlots = 8, kMaxChains = mic_daw::maxRoutingChains, kMaxOutputRoutes = mic_daw::maxOutputRoutes;
    enum class EndpointState
    {
        stopped,
        waiting,
        recovering,
        running,
        error
    };

    struct EndpointSnapshot
    {
        EndpointState state = EndpointState::stopped;
        juce::String desiredDevice;
        juce::String activeDevice;
        juce::String detail;
        double sampleRate = 0.0;
        int bufferSize = 0;
        int retryCount = 0;
    };

    struct MeterSnapshot
    {
        float inputPeak = 0.0f;
        float outputPeak = 0.0f;
        // Linear, uncalibrated RMS: full-scale DC = 1, full-scale sine =
        // sqrt(0.5). Convert with 20*log10(value) for mathematical dBFS RMS.
        float inputRms = 0.0f;
        float outputRms = 0.0f;
        int ringFrames = 0;
        int ringTargetFrames = 0;
        double driftCorrectionPpm = 0.0;
        std::uint64_t underruns = 0;
        std::uint64_t overruns = 0;
        std::uint64_t hardResyncs = 0;
        int pluginLatencySamples = 0;
    };

    struct PluginSlotSnapshot
    {
        juce::String name;
        juce::String path;
        juce::String formatName;
        juce::String restoreError;
        bool available = false;
        bool bypassed = false;
        bool active = true;
        int reportedLatencySamples = 0;
        int effectiveLatencySamples = 0;
    };

    struct LatencySnapshot : mic_daw::LatencyObservation::Snapshot
    {
        double effectiveFifoMs = 0.0;
        int observationSeconds = mic_daw::latencyObservationSeconds;
        juce::String detail;
    };

    using RouteConfig = mic_daw::OutputRouteConfig;
    struct ChainInfo { juce::String id, name; int latencySamples = 0; };
    AudioEngine();
    ~AudioEngine() override;
    std::vector<ChainInfo> getChains() const;
    juce::String getSelectedChainId() const;
    juce::Result selectChain(const juce::String& id);
    juce::Result addChain(const juce::String& name);
    juce::Result duplicateChain(const juce::String& id, const juce::String& name);
    juce::Result renameChain(const juce::String& id, const juce::String& name);
    juce::Result removeChain(const juce::String& id);
    int getTotalPluginCount() const;
    int getDspSampleRate() const noexcept { return dspSampleRate; }
    juce::Result setDspSampleRate(int);
    RouteConfig getOutputRoute(int index) const;
    juce::Result setOutputRoute(int index, const RouteConfig&);
    juce::StringArray getRouteDevices(int index) const;
    juce::StringArray getRouteChannelNames(int index) const;
    juce::Array<int> getRouteBufferSizes(int index) const;
    EndpointSnapshot getRouteSnapshot(int index) const;
    juce::String getRouteDiagnostics(int index) const;
    juce::Result showRouteControlPanel(int index);
    float getRoutePeak(int index) const;
    float getRouteHeldPeak(int index) const;
    float getRouteRms(int index) const;
    float getInputGainDb() const noexcept { return inputGain.decibels(); }
    juce::Result setInputGainDb(float);
    float getInputPostGainPeak() const noexcept { return inputPostGainPeak.take(); }
    float getInputHeldPeak() const noexcept { return inputHeldPeak.peek(); }
    float getInputRawHeldPeak() const noexcept { return inputRawHeldPeak.peek(); }
    float getInputPostGainRms() const noexcept { return inputPostGainRms.load(); }
    bool isInputRawClipped() const noexcept { return inputRawClip.get(); }
    bool isInputPostGainClipped() const noexcept { return inputPostGainClip.get(); }
    bool isInputClipped() const noexcept { return isInputRawClipped() || isInputPostGainClipped(); }
    bool isRouteClipped(int index) const noexcept;
    void resetInputClip() noexcept { inputRawClip.reset(); inputPostGainClip.reset(); inputHeldPeak.reset(); inputRawHeldPeak.reset(); }
    void resetRouteClip(int index) noexcept;
    void setBridgeEnabled(bool);
    bool isBridgeEnabled() const noexcept { return bridgeEnabled; }
    void setAutoRecover(bool value) { autoRecover = value; sendChangeMessage(); }
    bool isAutoRecoverEnabled() const noexcept { return autoRecover; }
    void setInputDevice(const juce::String&);
    const juce::String& getDesiredInputDevice() const noexcept { return inputDevice; }
    const juce::String& getInputBackend() const noexcept { return inputBackend; }
    juce::Result setInputBackend(const juce::String&);
    int getInputBufferSize() const noexcept { return inputBufferSize; }
    juce::Result setInputBufferSize(int);
    juce::Array<int> getInputBufferSizes() const;
    void setInputChannelMode(int);
    int getInputChannelMode() const noexcept { return inputChannelMode.load(); }
    juce::Result showInputControlPanel();
    void refreshDeviceLists();
    juce::StringArray getInputDevices() const;
    juce::String getDefaultInputDevice() const;
    juce::String findPreferredCableOutput() const;
    void retryNow();
    EndpointSnapshot getInputSnapshot() const;
    MeterSnapshot getMeterSnapshot() const noexcept;
    mic_daw::ProcessingTiming::Snapshot getProcessingTiming() const noexcept;
    juce::StringArray getRecentLog() const;
    bool isDuplexAsio() const noexcept;
    double getEffectiveFifoTargetMs() const noexcept;
    juce::Result startLatencyObservation(int route = 0);
    int getObservedRoute() const noexcept { return observedRoute; }
    LatencySnapshot getLatencySnapshot() const;
    juce::Result applyLatencyRecommendation();
    std::uint64_t getPluginChangeRevision() const noexcept { return pluginChangeRevision.load(std::memory_order_acquire); }
    // Only published chains, excluding notifications from a staged target.
    std::uint64_t getCurrentPluginStateRevision() const noexcept;
    static std::uint64_t getStateReadNotifications() noexcept;
    juce::Result loadPlugin(int, const juce::File&);
    void clearPlugin(int);
    void clearAllPlugins();
    bool movePlugin(int, int);
    void setPluginBypassed(int, bool);
    juce::Result setPluginActive(int, bool);
    std::vector<PluginSlotSnapshot> getPluginSlots() const;
    juce::AudioPluginInstance* getPlugin(int) const noexcept;
    void setPluginEditorInteraction(juce::AudioPluginInstance*, bool);
    juce::Result captureChainPreset(mic_daw::ChainPreset&);
    juce::Result applyChainPreset(const mic_daw::ChainPreset&);
    juce::Result captureSettingsSnapshot(mic_daw::SettingsSnapshot&, bool allowBlocking = false, bool compareNamed = false);
    juce::Result capturePresetSnapshot(mic_daw::SettingsSnapshot&, bool compareNamed = false);
    void rememberNamedFx(const mic_daw::SettingsSnapshot&, std::uint64_t revision);
    using RestoreFeedback = std::function<void(const juce::String&, int completed, int total)>;
    juce::Result applySettingsSnapshot(const mic_daw::SettingsSnapshot&, const std::function<juce::Result()>& beforeCommit = {},
        const std::function<juce::Result()>& beforePublish = {}, const RestoreFeedback& = {});
    juce::Result restoreSettings(juce::PropertiesFile&, const std::function<void()>& onPreload = {}, const RestoreFeedback& = {});
    juce::Result saveSettings(juce::PropertiesFile&, bool allowBlocking = false);

    // Compatibility wrappers address route 1/2 only; neither is the render owner.
    void setOutputDevice(const juce::String&);
    const juce::String& getDesiredOutputDevice() const noexcept;
    const juce::String& getOutputBackend() const noexcept;
    juce::Result setOutputBackend(const juce::String&);
    int getOutputBufferSize() const noexcept;
    juce::Result setOutputBufferSize(int);
    juce::Array<int> getOutputBufferSizes() const { return getRouteBufferSizes(0); }
    int getFifoTargetMs() const noexcept;
    juce::Result setFifoTargetMs(int);
    juce::Result showOutputControlPanel() { return showRouteControlPanel(0); }
    int getOutputChannelSelection() const noexcept;
    juce::Result setOutputChannelSelection(int);
    juce::StringArray getOutputChannelNames() const { return getRouteChannelNames(0); }
    bool getMainOutputEnabled() const noexcept;
    void setMainOutputEnabled(bool);
    juce::StringArray getOutputDevices() const { return getRouteDevices(0); }
    EndpointSnapshot getOutputSnapshot() const { return getRouteSnapshot(0); }
    bool getSecondaryOutputEnabled() const noexcept;
    juce::Result setSecondaryOutputEnabled(bool);
    juce::String getSecondaryOutputBackend() const;
    juce::Result setSecondaryOutputBackend(const juce::String&);
    juce::StringArray getSecondaryOutputDevices() const { return getRouteDevices(1); }
    juce::String getDesiredSecondaryOutputDevice() const;
    juce::Result setSecondaryOutputDevice(const juce::String&);
    juce::StringArray getSecondaryOutputChannelNames() const { return getRouteChannelNames(1); }
    int getSecondaryOutputChannelSelection() const noexcept;
    juce::Result setSecondaryOutputChannelSelection(int);
    juce::Array<int> getSecondaryOutputBufferSizes() const { return getRouteBufferSizes(1); }
    int getSecondaryOutputBufferSize() const noexcept;
    juce::Result setSecondaryOutputBufferSize(int);
    int getSecondaryOutputFifoMs() const noexcept;
    juce::Result setSecondaryOutputFifoMs(int);
    EndpointSnapshot getSecondaryOutputSnapshot() const { return getRouteSnapshot(1); }
    juce::String getSecondaryOutputDiagnostics() const { return getRouteDiagnostics(1); }
private:
    friend struct AudioEngineTestAccess;
    friend struct ChainLibraryTestAccess;
    friend struct PresetRestoreTestAccess;
    friend struct AsioRouteProbe;
    class SharedWasapiDeviceManager final : public juce::AudioDeviceManager
    { void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType>&) override; };
    class PluginRuntime final : private juce::AudioProcessorListener
    {
    public:
        explicit PluginRuntime(std::atomic<std::uint64_t>& revision) : changeRevision(revision) {}
        ~PluginRuntime() { clear(); }
        juce::Result install(std::unique_ptr<juce::AudioPluginInstance> newPlugin);
        void clear();
        void prepare(double sampleRate, int maximumBlockSize);
        void release();
        void process(juce::AudioBuffer<float>& buffer, int numSamples) noexcept;
        [[nodiscard]] juce::Result setActive(bool shouldBeActive);
        [[nodiscard]] bool isActive() const noexcept { return active.load(std::memory_order_acquire); }

        void setBypassed(bool shouldBypass) noexcept
        {
            bypassed.store(shouldBypass, std::memory_order_release);
            if (!shouldBypass)
                disabledAfterProcessFault.store(false, std::memory_order_release);
        }
        [[nodiscard]] bool isBypassed() const noexcept { return bypassed.load(); }
        [[nodiscard]] juce::AudioPluginInstance* get() const noexcept { return plugin.get(); }
        [[nodiscard]] bool hasPlugin() const noexcept { return plugin != nullptr; }
        [[nodiscard]] bool consumeFault() noexcept { return faulted.exchange(false); }
        [[nodiscard]] bool hasLifecycleFault() const noexcept
        {
            return lifecycleFaulted.load(std::memory_order_acquire);
        }
        struct PreparationState { bool bypass, lifecycleFault, pendingFault; };
        PreparationState preparationState() const noexcept
        { return { bypassed.load(), lifecycleFaulted.load(), faulted.load() }; }
        void restorePreparationState(PreparationState state) noexcept
        {
            bypassed.store(state.bypass);
            lifecycleFaulted.store(state.lifecycleFault);
            faulted.store(state.pendingFault);
        }
        [[nodiscard]] bool hasExpectedLayout() const;
        [[nodiscard]] int getReportedLatencySamples() const noexcept
        {
            return reportedLatencySamples.load(std::memory_order_relaxed);
        }
        [[nodiscard]] int getEffectiveLatencySamples() const noexcept
        {
            return processingState().effectiveLatency(getReportedLatencySamples());
        }
        std::uint64_t getStateRevision() const noexcept { return stateRevision.load(std::memory_order_acquire); }
        juce::Result captureState(juce::String&, bool blocking);
        inline static thread_local std::uint64_t readNotifications = 0;
        void acceptEditorParameters(bool value) noexcept
        {
            if (editorInteraction.exchange(value) && !value)
                stateRevision.fetch_add(1, std::memory_order_release); // may have private, unreported edits
        }

    private:
        [[nodiscard]] mic_daw::PluginProcessingState processingState() const noexcept
        {
            return { isActive(), processReady.load(std::memory_order_acquire),
                     disabledAfterProcessFault.load(std::memory_order_acquire) };
        }
        void audioProcessorParameterChanged(juce::AudioProcessor*, int index, float) override
        {
            // VST3 forwards processor output parameter queues synchronously from
            // processBlock (meters, learned thresholds, MIDI readbacks).
            // Controllers can also publish learned values later on the UI thread.
            // The plugin editor is the host's only user parameter entry point.
            if (renderingInstance == this || configuringInstance == this || !editorInteraction.load(std::memory_order_acquire)) return;
            if (juce::isPositiveAndBelow(index, static_cast<int>(parameterAffectsState.size()))
                && parameterAffectsState[static_cast<std::size_t>(index)] == 0)
                return;
            noteStateChange();
        }
        void audioProcessorChanged(juce::AudioProcessor*,
                                   const juce::AudioProcessorListener::ChangeDetails& details) override
        {
            if (details.latencyChanged && plugin != nullptr)
                reportedLatencySamples.store(std::max(0, plugin->getLatencySamples()), std::memory_order_relaxed);
            if (configuringInstance != this && renderingInstance != this && (details.programChanged || details.nonParameterStateChanged))
                noteStateChange();
        }
        void noteStateChange() noexcept
        {
            if (readingInstance == this) ++readNotifications;
            stateRevision.fetch_add(1, std::memory_order_release);
            changeRevision.fetch_add(1, std::memory_order_release);
        }
        std::atomic<std::uint64_t>& changeRevision;
        inline static thread_local PluginRuntime* readingInstance = nullptr;
        inline static thread_local PluginRuntime* renderingInstance = nullptr;
        // A vendor may announce private state while the host sets the audio format.
        inline static thread_local PluginRuntime* configuringInstance = nullptr;
        std::atomic<bool> editorInteraction { false };
        std::atomic<std::uint64_t> stateRevision { 0 };
        // Constructed before listener registration, never changed while live.
        std::vector<unsigned char> parameterAffectsState;
        std::unique_ptr<juce::AudioPluginInstance> plugin;
        juce::MidiBuffer midi;
        juce::AudioBuffer<float> dryBuffer;
        std::atomic<bool> bypassed { false };
        std::atomic<bool> active { true };
        std::atomic<bool> faulted { false };
        std::atomic<bool> disabledAfterProcessFault { false };
        std::atomic<bool> lifecycleFaulted { false };
        std::atomic<int> reportedLatencySamples { 0 };
        std::atomic<bool> processReady { false };
        bool releasePending = false;
        int inputChannels = 2;
        int outputChannels = 2;
    };

    struct PluginSlot
    {
        explicit PluginSlot(std::atomic<std::uint64_t>& revision) : runtime(revision) {}
        PluginRuntime runtime;
        juce::String name;
        juce::String path;
        juce::String identifier;
        juce::String formatName;
        // Moves with this slot, so deferred snapshots never use another
        // plugin's old state after a reorder, deletion, or replacement.
        juce::String savedStateBase64;
        juce::String namedStateBase64;
        std::uint64_t namedStateRevision = 0;
        juce::String restoreError;
    };

    struct Chain
    {
        juce::String id, name;
        std::vector<std::unique_ptr<PluginSlot>> slots;
        juce::AudioBuffer<float> buffer;
        mic_daw::SampleRateConverter deviceConverter;
        bool deviceConverterWasUsed = false;
    };
    struct Route
    {
        RouteConfig config;
        mic_daw::SecondaryOutputTransport transport;
        std::atomic<int> session { -1 }, chain { 0 }, fifoMs { 20 };
        std::atomic<bool> enabled { false };
        mutable mic_daw::PeakAccumulator peak;
        mic_daw::PeakAccumulator heldPeak;
        std::atomic<float> rms { 0.0f };
        mic_daw::EndpointGain gain;
        mic_daw::ClipLatch clip;
        juce::StringArray channels;
    };
    struct Session final : juce::AudioIODeviceCallback
    {
        explicit Session(AudioEngine& e, int i) : owner(e), index(i) {}
        AudioEngine& owner;
        int index;
        SharedWasapiDeviceManager manager;
        juce::String key, backend, device, error;
        int bufferRequest = 0;
        std::vector<int> routes;
        bool capture = false, registered = false;
        std::atomic<bool> authorized { false }, running { false }, fault { false };
        std::atomic<bool> oversizedFormat { false };
        std::atomic<double> rate { 0.0 };
        std::atomic<int> block { 0 };
        std::atomic<std::int64_t> lastCallback { 0 };
        std::int64_t retryAt = 0;
        int retries = 0;
        juce::AudioBuffer<float> scratch;
        std::array<mic_daw::PackedOutputRoute, kMaxOutputRoutes> mappings;
        std::array<mic_daw::RollingRmsMeter, kMaxOutputRoutes> meters;
        void audioDeviceIOCallbackWithContext(const float* const*, int, float* const*, int, int,
            const juce::AudioIODeviceCallbackContext&) override;
        void audioDeviceAboutToStart(juce::AudioIODevice*) override;
        void audioDeviceStopped() override;
        void audioDeviceError(const juce::String&) override;
    };
    void reconcileSessions();
    void openSession(Session&);
    void closeSession(Session&);
    void traceDeviceOperation(const Session&, const char* phase, bool entering) const;
    void pauseCapture();
    void resumeCapture();
    void invalidateTransports();
    void timerCallback() override;
    void renderCapture(Session&, const float* const*, int, float* const*, int, int);
    void renderSession(Session&, float* const*, int, int);
    bool sourceReady() const noexcept;
    void updateLatencyObservation();
    mic_daw::TransportCounters transportCounters(bool&) const;
    static std::int64_t nowMs() noexcept;
    juce::AudioIODeviceType* getBackendType(SharedWasapiDeviceManager&, const juce::String&) const;
    juce::String selectBackend(SharedWasapiDeviceManager&, const juce::String&);
    using PluginScanCache = std::map<std::pair<juce::String, juce::String>, juce::OwnedArray<juce::PluginDescription>>;
    static std::optional<juce::PluginDescription> savedVst3Class(const juce::File&, const juce::String& identifier);
    juce::Result discoverPlugin(const juce::File&, const juce::String& identifier, const juce::String& format,
        PluginScanCache*, juce::PluginDescription&, bool& selectedFirst);
    juce::Result createPluginSlot(const juce::File&, const juce::String&, const juce::String&, const juce::String&, bool, std::unique_ptr<PluginSlot>&, PluginScanCache* = nullptr);
    struct PendingStartupSlots
    {
        Chain* chain;
        bool hasEnabledOutput;
        mic_daw::ChainPreset preset;
        std::vector<std::size_t> indices;
    };
    struct RestoreTracker
    {
        const RestoreFeedback& report;
        int completed = 0, total = -1;
        void phase(const juce::String& name) const { if (report) report(name, 0, 0); }
    };
    juce::Result stageSlots(const mic_daw::ChainPreset&, std::vector<std::unique_ptr<PluginSlot>>&, bool preserveMissing,
        PluginScanCache* = nullptr, int fixedBlock = 0, PendingStartupSlots* = nullptr, RestoreTracker* = nullptr);
    std::unique_ptr<PluginSlot> storedSlot(const mic_daw::ChainPreset::Slot&, const juce::String& reason);
    juce::Result stageAndApplyRouting(const mic_daw::SettingsSnapshot&, const std::function<juce::Result()>& beforeCommit,
        const std::function<juce::Result()>& beforePublish, const std::function<void()>& onPreload, const RestoreFeedback&);
    juce::Result preloadStartupSlots(const PendingStartupSlots&, PluginScanCache&, RestoreTracker* = nullptr);
    juce::Result captureSlots(const Chain&, mic_daw::ChainPreset&, bool, bool compareNamed = false);
    Chain* findChain(const juce::String&) const;
    std::vector<std::unique_ptr<PluginSlot>>& selectedSlots();
    const std::vector<std::unique_ptr<PluginSlot>>& selectedSlots() const;
    void prepareChains(double, int);
    void prepareNewChain(Chain&);
    juce::Result captureChainSnapshot(const Chain&, mic_daw::ChainPreset&);
    void addLog(const juce::String&);
    void notifyStateChanged();
    SharedWasapiDeviceManager discoveryManager;
    std::array<std::unique_ptr<Session>, kMaxOutputRoutes + 1> sessions;
    std::array<Route, kMaxOutputRoutes> routes;
    std::atomic<std::uint64_t> pluginChangeRevision { 0 }, audioConfigurationRevision { 0 }, capturedInputFrames { 0 };
    std::vector<std::unique_ptr<Chain>> chains;
    juce::String selectedChainId = "chain-1", inputDevice, inputBackend = "wasapi";
    int inputBufferSize = 0;
    int dspSampleRate = 48000;
    int stagingDspRate = 0;
    std::atomic<bool> captureConversionResetPending { false };
    std::atomic<int> observedRoute { 0 };
    std::atomic<int> inputChannelMode { 0 }, minimumFifoFrames { 131072 };
    bool bridgeEnabled = false, autoRecover = true;
    double preparedRate = 0.0;
    int preparedBlock = 0;
    juce::AudioPluginFormatManager pluginFormats;
    // Opt-in diagnostics only; never called by an audio processing callback.
    std::function<void(const juce::String&)> deviceLifecycleTrace;
    mic_daw::RoutingRender routingRender;
    mic_daw::ProcessingTiming processingTiming;
    mic_daw::LatencyObservation latencyObservation;
    mutable mic_daw::PeakAccumulator inputPeak;
    std::atomic<float> inputRms { 0.0f };
    mic_daw::RollingRmsMeter inputMeter, inputPostGainMeter;
    mic_daw::EndpointGain inputGain;
    mic_daw::ClipLatch inputRawClip, inputPostGainClip;
    mutable mic_daw::PeakAccumulator inputPostGainPeak;
    mic_daw::PeakAccumulator inputHeldPeak, inputRawHeldPeak;
    std::atomic<float> inputPostGainRms { 0.0f };
    juce::AudioBuffer<float> inputGainBuffer;
    mic_daw::SampleRateConverter captureConverter;
    juce::AudioBuffer<float> deviceConvertedBuffer;
    mutable juce::CriticalSection logLock;
    juce::StringArray recentLog;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioEngine)
};
