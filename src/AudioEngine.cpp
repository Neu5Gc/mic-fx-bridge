#include "AudioEngine.h"
#include "StreamDiagnostics.h"
#include "DeviceManagerSetup.h"
#include "InputChannelRouting.h"
#include "PluginStatePersistence.h"
#include "UiText.h"
#include "RoutingSessionPlan.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace
{
constexpr auto kDeviceScanIntervalMs = 1000;
constexpr auto kPreferredSampleRate = 48000.0;
constexpr auto kFallbackBlockSize = 512;
constexpr auto kOversizedFormatMessage = "Device buffer is too large for the DSP transport. Reduce the device buffer or use closer device/DSP sample rates.";

juce::String endpointStateName(AudioEngine::EndpointState state)
{
    switch (state)
    {
        case AudioEngine::EndpointState::stopped:    return mic_daw::uiText(u8"중지됨", "Stopped");
        case AudioEngine::EndpointState::waiting:    return mic_daw::uiText(u8"장치 대기 중", "Waiting for device");
        case AudioEngine::EndpointState::recovering: return mic_daw::uiText(u8"복구 중", "Recovering");
        case AudioEngine::EndpointState::running:    return mic_daw::uiText(u8"정상", "Running");
        case AudioEngine::EndpointState::error:      return mic_daw::uiText(u8"오류", "Error");
    }

    return mic_daw::uiText(u8"알 수 없음", "Unknown");
}

} // namespace

void AudioEngine::SharedWasapiDeviceManager::createAudioDeviceTypes(
    juce::OwnedArray<juce::AudioIODeviceType>& types)
{
#if JUCE_WINDOWS
    if (auto* wasapi = juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(
            juce::WASAPIDeviceMode::shared))
        types.add(wasapi);
    if (auto* lowLatency = juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(
            juce::WASAPIDeviceMode::sharedLowLatency))
        types.add(lowLatency);
    if (auto* asio = juce::AudioIODeviceType::createAudioIODeviceType_ASIO())
        types.add(asio);
#else
    juce::AudioDeviceManager::createAudioDeviceTypes(types);
#endif
}

//==============================================================================
juce::Result AudioEngine::PluginRuntime::install(
    std::unique_ptr<juce::AudioPluginInstance> newPlugin)
{
    if (newPlugin == nullptr)
        return juce::Result::fail(
            mic_daw::uiText(u8"플러그인 인스턴스를 만들지 못했습니다.",
                            "Could not create the plugin instance."));

    static_cast<void>(newPlugin->disableNonMainBuses());

    constexpr std::array<std::pair<int, int>, 4> preferredLayouts {{
        { 2, 2 }, { 1, 2 }, { 1, 1 }, { 2, 1 }
    }};

    bool layoutConfigured = false;
    for (const auto [candidateInputs, candidateOutputs] : preferredLayouts)
    {
        auto layout = newPlugin->getBusesLayout();
        if (layout.inputBuses.isEmpty() || layout.outputBuses.isEmpty())
            continue;

        for (int bus = 0; bus < layout.inputBuses.size(); ++bus)
            layout.inputBuses.set(bus,
                                  bus == 0
                                      ? juce::AudioChannelSet::canonicalChannelSet(candidateInputs)
                                      : juce::AudioChannelSet::disabled());
        for (int bus = 0; bus < layout.outputBuses.size(); ++bus)
            layout.outputBuses.set(bus,
                                   bus == 0
                                       ? juce::AudioChannelSet::canonicalChannelSet(candidateOutputs)
                                       : juce::AudioChannelSet::disabled());

        if (newPlugin->setBusesLayout(layout)
            && newPlugin->getTotalNumInputChannels() == candidateInputs
            && newPlugin->getTotalNumOutputChannels() == candidateOutputs)
        {
            layoutConfigured = true;
            break;
        }
    }

    if (!layoutConfigured)
        return juce::Result::fail(
            mic_daw::uiText(u8"이 플러그인이 지원하는 mono/stereo 효과 입출력을 협상하지 못했습니다.",
                            "Could not negotiate a supported mono/stereo effect layout with this plugin."));

    const auto inputs = newPlugin->getTotalNumInputChannels();
    const auto outputs = newPlugin->getTotalNumOutputChannels();

    if (inputs < 1 || inputs > 2 || outputs < 1 || outputs > 2)
        return juce::Result::fail(
            mic_daw::uiText(u8"현재 버전은 mono/stereo 오디오 효과만 지원합니다.",
                            "This version supports mono/stereo audio effects only."));

    clear();
    inputChannels = inputs;
    outputChannels = outputs;
    plugin = std::move(newPlugin);
    parameterAffectsState.reserve(static_cast<std::size_t>(plugin->getParameters().size()));
    for (const auto* parameter : plugin->getParameters())
        parameterAffectsState.push_back(static_cast<unsigned char>(
            (static_cast<int>(parameter->getCategory()) >> 16) != 2));
    plugin->addListener(this);
    faulted.store(false);
    disabledAfterProcessFault.store(false);
    lifecycleFaulted.store(false);
    return juce::Result::ok();
}

bool AudioEngine::PluginRuntime::hasExpectedLayout() const
{
    return plugin != nullptr
           && plugin->getTotalNumInputChannels() == inputChannels
           && plugin->getTotalNumOutputChannels() == outputChannels;
}

void AudioEngine::PluginRuntime::clear()
{
    if (plugin != nullptr)
        plugin->removeListener(this);
    release();
    plugin.reset();
    parameterAffectsState.clear();
    inputChannels = 2;
    outputChannels = 2;
    faulted.store(false);
    disabledAfterProcessFault.store(false);
    lifecycleFaulted.store(false);
    reportedLatencySamples.store(0, std::memory_order_relaxed);
    processReady.store(false, std::memory_order_release);
    releasePending = false;
    dryBuffer.setSize(0, 0);
}

void AudioEngine::PluginRuntime::prepare(double sampleRate, int maximumBlockSize)
{
    if (plugin == nullptr || sampleRate <= 0.0 || maximumBlockSize <= 0)
        return;

    processReady.store(false, std::memory_order_release);
    const juce::ScopedLock callbackLock(plugin->getCallbackLock());
    const juce::ScopedValueSetter<PluginRuntime*> configuring(configuringInstance, this);

    if (releasePending)
    {
        try
        {
            plugin->releaseResources();
            releasePending = false;
        }
        catch (...)
        {
            bypassed.store(true, std::memory_order_release);
            lifecycleFaulted.store(true, std::memory_order_release);
            faulted.store(true, std::memory_order_release);
            return;
        }
    }

    try
    {
        dryBuffer.setSize(2, maximumBlockSize, false, false, true);
        releasePending = true;
        plugin->setRateAndBufferSizeDetails(sampleRate, maximumBlockSize);
        plugin->prepareToPlay(sampleRate, maximumBlockSize);
        lifecycleFaulted.store(false, std::memory_order_release);
        processReady.store(true, std::memory_order_release);

        try
        {
            reportedLatencySamples.store(std::max(0, plugin->getLatencySamples()),
                                         std::memory_order_relaxed);
        }
        catch (...)
        {
            reportedLatencySamples.store(0, std::memory_order_relaxed);
        }
    }
    catch (...)
    {
        processReady.store(false, std::memory_order_release);
        if (releasePending)
        {
            try
            {
                plugin->releaseResources();
                releasePending = false;
            }
            catch (...)
            {
                releasePending = true;
            }
        }
        reportedLatencySamples.store(0, std::memory_order_relaxed);
        bypassed.store(true, std::memory_order_release);
        lifecycleFaulted.store(true, std::memory_order_release);
        faulted.store(true, std::memory_order_release);
    }
}

void AudioEngine::PluginRuntime::release()
{
    processReady.store(false, std::memory_order_release);

    if (plugin == nullptr)
    {
        releasePending = false;
        lifecycleFaulted.store(false, std::memory_order_release);
        return;
    }

    const juce::ScopedLock callbackLock(plugin->getCallbackLock());
    const juce::ScopedValueSetter<PluginRuntime*> configuring(configuringInstance, this);
    if (releasePending)
    {
        try
        {
            plugin->releaseResources();
            releasePending = false;
        }
        catch (...)
        {
            faulted.store(true, std::memory_order_release);
            lifecycleFaulted.store(true, std::memory_order_release);
            bypassed.store(true, std::memory_order_release);
            return;
        }
    }

    lifecycleFaulted.store(false, std::memory_order_release);
}

juce::Result AudioEngine::PluginRuntime::setActive(bool shouldBeActive)
{
    // The same lock surrounds processing and lifecycle work. Publish only after
    // draining an in-flight block, and reset buffered audio before reactivation.
    // reset() preserves parameters/state, but third-party tail handling varies.
    if (plugin == nullptr)
    {
        active.store(shouldBeActive, std::memory_order_release);
        return juce::Result::ok();
    }
    const juce::ScopedLock callbackLock(plugin->getCallbackLock());
    if (isActive() == shouldBeActive)
        return juce::Result::ok();
    if (shouldBeActive && !processingState().canActivate(lifecycleFaulted.load(std::memory_order_acquire)))
        return juce::Result::fail(mic_daw::uiText(
            "This plugin was disabled after an error. Replace or reload it before activating."));
    if (shouldBeActive && processReady.load(std::memory_order_acquire))
    {
        try
        {
            plugin->reset();
            reportedLatencySamples.store(std::max(0, plugin->getLatencySamples()), std::memory_order_relaxed);
            midi.clear();
            dryBuffer.clear();
        }
        catch (...)
        {
            return juce::Result::fail(mic_daw::uiText(
                "The plugin could not reset its buffered audio and remains inactive."));
        }
    }
    active.store(shouldBeActive, std::memory_order_release);
    return juce::Result::ok();
}

void AudioEngine::PluginRuntime::process(juce::AudioBuffer<float>& buffer,
                                         int numSamples) noexcept
{
    if (plugin == nullptr || !processingState().processesAudio())
        return;

    const juce::ScopedLock callbackLock(plugin->getCallbackLock());
    mic_daw::dispatchActivePlugin(processingState(), [&]
    {
        for (int channel = 0; channel < std::min(2, buffer.getNumChannels()); ++channel)
            dryBuffer.copyFrom(channel, 0, buffer, channel, 0, numSamples);

        try
        {
            if (plugin->isSuspended())
            {
                buffer.clear(0, numSamples);
                return;
            }

            for (int channel = inputChannels; channel < buffer.getNumChannels(); ++channel)
                buffer.clear(channel, 0, numSamples);

            midi.clear();
            const auto pluginChannels = std::max(inputChannels, outputChannels);
            juce::AudioBuffer<float> pluginBlock(buffer.getArrayOfWritePointers(),
                                                 pluginChannels,
                                                 numSamples);
            const auto bypassing = bypassed.load(std::memory_order_relaxed);
            const juce::ScopedValueSetter<PluginRuntime*> processing(renderingInstance, this);
            if (bypassing)
                plugin->processBlockBypassed(pluginBlock, midi);
            else
                plugin->processBlock(pluginBlock, midi);

            if ((outputChannels == 1 || (bypassing && inputChannels == 1))
                && buffer.getNumChannels() > 1)
                buffer.copyFrom(1, 0, buffer, 0, 0, numSamples);
        }
        catch (...)
        {
            for (int channel = 0; channel < std::min(2, buffer.getNumChannels()); ++channel)
                buffer.copyFrom(channel, 0, dryBuffer, channel, 0, numSamples);
            faulted.store(true, std::memory_order_release);
            disabledAfterProcessFault.store(true, std::memory_order_release);
            bypassed.store(true, std::memory_order_release);
        }
    });
}

//==============================================================================
std::optional<juce::PluginDescription> AudioEngine::savedVst3Class(const juce::File& module, const juce::String& id)
{
    // Pinned JUCE writes VST3-name-pathHash-classHash. Names may contain '-'.
    // Only take this shortcut for identifiers JUCE itself can recreate exactly.
    const int classSep = id.lastIndexOfChar('-');
    const int pathSep = id.substring(0, classSep).lastIndexOfChar('-');
    if (!id.startsWith("VST3-") || pathSep <= 5 || classSep <= pathSep + 1) return {};
    const auto uid = id.substring(classSep + 1);
    if (uid.isEmpty() || uid.length() > 8 || !uid.containsOnly("0123456789abcdef")) return {};
    juce::PluginDescription candidate;
    candidate.pluginFormatName = "VST3";
    candidate.fileOrIdentifier = module.getFullPathName();
    candidate.name = id.substring(5, pathSep);
    candidate.uniqueId = uid.getHexValue32();
    if (candidate.createIdentifierString() != id) return {};
    return candidate;
}

juce::Result AudioEngine::discoverPlugin(
    const juce::File& module,
    const juce::String& preferredIdentifier,
    const juce::String& preferredFormatName,
    PluginScanCache* scanCache, juce::PluginDescription& resultDescription, bool& selectedFirst)
{
    juce::OwnedArray<juce::PluginDescription> localDescriptions;
    const juce::OwnedArray<juce::PluginDescription>* found = nullptr;

    try
    {
        for (int i = 0; i < pluginFormats.getNumFormats(); ++i)
        {
            auto* format = pluginFormats.getFormat(i);
            if (format == nullptr
                || (preferredFormatName.isNotEmpty()
                    && !format->getName().equalsIgnoreCase(preferredFormatName))
                || !format->fileMightContainThisPluginType(module.getFullPathName()))
                continue;

            const auto path = module.getFullPathName();
            auto& descriptions = scanCache != nullptr ? (*scanCache)[{ format->getName(), path }] : localDescriptions;
            if (descriptions.isEmpty()) format->findAllTypesForFile(descriptions, path);
            if (!descriptions.isEmpty())
            {
                found = &descriptions;
                break;
            }
        }
    }
    catch (...)
    {
        return juce::Result::fail(
            mic_daw::uiText(u8"플러그인 모듈을 검사하는 중 예외가 발생했습니다.",
                            "An exception occurred while scanning the plugin module."));
    }

    if (found == nullptr)
        return juce::Result::fail(
            mic_daw::uiText(u8"선택한 경로에서 지원되는 오디오 효과를 찾지 못했습니다.",
                            "No supported audio effect was found at the selected path."));

    auto* selected = (*found)[0];
    if (preferredIdentifier.isNotEmpty())
    {
        selected = nullptr;
        for (auto* description : *found)
        {
            if (description != nullptr
                && description->createIdentifierString() == preferredIdentifier)
            {
                selected = description;
                break;
            }
        }

        if (selected == nullptr)
            return juce::Result::fail(
                mic_daw::uiText(u8"저장된 플러그인 클래스가 이 모듈에서 더 이상 발견되지 않습니다.",
                                "The saved plugin class is no longer present in this module."));
    }

    resultDescription = *selected;
    selectedFirst = found->size() > 1 && preferredIdentifier.isEmpty();
    return juce::Result::ok();
}

juce::Result AudioEngine::createPluginSlot(
    const juce::File& module, const juce::String& preferredIdentifier, const juce::String& preferredFormatName,
    const juce::String& stateBase64, bool bypassed, std::unique_ptr<PluginSlot>& createdSlot, PluginScanCache* scanCache)
{
    if (!module.exists())
        return juce::Result::fail(mic_daw::uiText("The selected plugin module could not be found."));
    juce::String error;
    juce::PluginDescription selected;
    bool selectedFirst = false;
    const auto outputRate = sessions[0]->rate.load();
    const auto outputBlockSize = sessions[0]->block.load();
    const auto sampleRate = static_cast<double>(stagingDspRate > 0 ? stagingDspRate : dspSampleRate);
    const auto blockSize = outputRate > 0 && outputBlockSize > 0
        ? outputRate == sampleRate ? outputBlockSize : static_cast<int>(std::ceil(outputBlockSize * sampleRate / outputRate)) + 2 : kFallbackBlockSize;

    std::unique_ptr<juce::AudioPluginInstance> instance;
    try
    {
        if (preferredFormatName == "VST3")
            if (const auto known = savedVst3Class(module, preferredIdentifier))
            {
                instance = pluginFormats.createPluginInstance(*known, sampleRate, blockSize, error);
                if (instance)
                {
                    selected = instance->getPluginDescription();
                    // Check the actual factory instance before applying any saved bytes.
                    if (selected.createIdentifierString() != preferredIdentifier) instance.reset();
                }
            }
        if (!instance)
        {
            const auto discovered = discoverPlugin(module, preferredIdentifier, preferredFormatName, scanCache, selected, selectedFirst);
            if (discovered.failed()) return discovered;
            error.clear();
            instance = pluginFormats.createPluginInstance(selected, sampleRate, blockSize, error);
        }
    }
    catch (...)
    {
        return juce::Result::fail(
            mic_daw::uiText(u8"플러그인 인스턴스를 만드는 중 예외가 발생했습니다.",
                            "An exception occurred while creating the plugin instance."));
    }

    if (instance == nullptr)
        return juce::Result::fail(
            error.isNotEmpty()
                ? error
                : mic_daw::uiText(u8"플러그인 인스턴스 생성에 실패했습니다.",
                                  "Failed to create the plugin instance."));

    auto newSlot = std::make_unique<PluginSlot>(pluginChangeRevision);
    auto installResult = juce::Result::fail(
        mic_daw::uiText(u8"플러그인 초기화에 실패했습니다.", "Failed to initialize the plugin."));
    try
    {
        installResult = newSlot->runtime.install(std::move(instance));
    }
    catch (...)
    {
        return juce::Result::fail(
            mic_daw::uiText(u8"플러그인 입출력을 초기화하는 중 예외가 발생했습니다.",
                            "An exception occurred while initializing the plugin I/O."));
    }
    if (installResult.failed())
        return installResult;

    if (stateBase64.isNotEmpty())
    {
        juce::MemoryBlock state;
        if (!state.fromBase64Encoding(stateBase64) || state.getSize() == 0
            || state.getSize() > static_cast<std::size_t>(std::numeric_limits<int>::max()))
            return juce::Result::fail(
                mic_daw::uiText(u8"저장된 플러그인 상태 데이터가 비어 있거나 손상되었습니다.",
                                "The saved plugin state data is empty or corrupted."));

        try
        {
            const juce::ScopedLock callbackLock(newSlot->runtime.get()->getCallbackLock());
            newSlot->runtime.get()->setStateInformation(
                state.getData(), static_cast<int>(state.getSize()));
        }
        catch (...)
        {
            return juce::Result::fail(
                mic_daw::uiText(u8"저장된 플러그인 상태를 적용하는 중 예외가 발생했습니다.",
                                "An exception occurred while applying the saved plugin state."));
        }

        // Preserve the successfully applied blob even if this plugin cannot
        // immediately produce another snapshot of its restored state.
        newSlot->savedStateBase64 = stateBase64;
    }

    try
    {
        if (!newSlot->runtime.hasExpectedLayout())
            return juce::Result::fail(
                mic_daw::uiText(u8"플러그인 상태 적용 후 mono/stereo 입출력 구성이 변경되었습니다.",
                                "The mono/stereo I/O layout changed after the plugin state was applied."));

        newSlot->name = newSlot->runtime.get()->getName();
        newSlot->path = module.getFullPathName();
        newSlot->identifier = selected.createIdentifierString();
        newSlot->formatName = selected.pluginFormatName;
    }
    catch (...)
    {
        return juce::Result::fail(
            mic_daw::uiText(u8"플러그인 정보를 확인하는 중 예외가 발생했습니다.",
                            "An exception occurred while reading plugin information."));
    }

    // A restored blob is already validated and retained above. Do not immediately
    // serialize the same plugin again while switching presets. A fresh insertion
    // still needs its first recoverable state before it can replace the old slot.
    if (newSlot->savedStateBase64.isEmpty())
    {
        const auto initialState = mic_daw::capturePluginState(
            *newSlot->runtime.get(), newSlot->savedStateBase64, true);
        if (initialState.failed())
            return juce::Result::fail(
                mic_daw::uiText(u8"플러그인의 초기 설정을 저장할 수 없어 로드하지 않았습니다: ",
                                "The plugin was not loaded because its initial settings could not be saved: ")
                + initialState.getErrorMessage());
    }

    newSlot->runtime.setBypassed(bypassed);
    if (selectedFirst)
        addLog(mic_daw::uiText(u8"여러 클래스 중 첫 번째 효과를 선택했습니다: ",
                               "Selected the first effect among multiple classes: ")
               + newSlot->name);
    createdSlot = std::move(newSlot);
    return juce::Result::ok();
}

juce::AudioIODeviceType* AudioEngine::getBackendType(
    SharedWasapiDeviceManager& manager, const juce::String& backend) const
{
    const auto typeName = backend == "wasapi" ? "Windows Audio"
        : backend == "wasapi-low-latency" ? "Windows Audio (Low Latency Mode)"
        : backend == "asio" ? "ASIO" : "";
    for (auto* type : manager.getAvailableDeviceTypes())
        if (type->getTypeName() == typeName)
            return type;
    return nullptr;
}

juce::String AudioEngine::selectBackend(SharedWasapiDeviceManager& manager,
                                       const juce::String& backend)
{
    auto* type = getBackendType(manager, backend);
    if (type == nullptr)
        return mic_daw::uiText("The selected audio backend is unavailable: ") + backend;
    if (manager.getCurrentAudioDeviceType() == type->getTypeName())
        return {};
    return mic_daw::selectDeviceTypeWithoutOpening(manager, type->getTypeName());
}

std::int64_t AudioEngine::nowMs() noexcept
{
    return static_cast<std::int64_t>(juce::Time::getMillisecondCounterHiRes());
}


AudioEngine::AudioEngine()
{
    pluginFormats.addFormat(std::make_unique<juce::VST3PluginFormat>());
    auto initial = std::make_unique<Chain>(); initial->id = "chain-1"; initial->name = "Chain 1";
    chains.push_back(std::move(initial));
    routes[0].config.enabled = true;
    routes[0].enabled.store(true);
    for (int i = 0; i < kMaxOutputRoutes + 1; ++i)
        sessions[static_cast<std::size_t>(i)] = std::make_unique<Session>(*this, i);
    // Enumerate each session on its first explicit backend selection, and
    // enumerate the independent discovery manager on the first list request.
    startTimer(250);
}
AudioEngine::~AudioEngine()
{
    stopTimer(); bridgeEnabled = false;
    for (auto& session : sessions) closeSession(*session);
    chains.clear();
}
void AudioEngine::invalidateTransports()
{
    for (auto& route : routes) route.transport.invalidate();
    audioConfigurationRevision.fetch_add(1);
}
void AudioEngine::pauseCapture()
{
    auto& s = *sessions[0];
    if (s.registered) { s.authorized.store(false); s.manager.removeAudioCallback(&s); s.registered = false; }
    invalidateTransports();
}
void AudioEngine::resumeCapture()
{
    auto& s = *sessions[0];
    if (bridgeEnabled && s.manager.getCurrentAudioDevice() && !s.registered)
    { s.authorized.store(true); s.registered = true; s.manager.addAudioCallback(&s); }
}
void AudioEngine::closeSession(Session& s)
{
    s.authorized.store(false);
    traceDeviceOperation(s, "callback-remove", true);
    if (s.registered) { s.manager.removeAudioCallback(&s); s.registered = false; }
    traceDeviceOperation(s, "callback-remove", false);
    traceDeviceOperation(s, "device-close", true);
    s.manager.closeAudioDevice(); s.running.store(false);
    traceDeviceOperation(s, "device-close", false);
    for (int index : s.routes) { routes[static_cast<std::size_t>(index)].transport.invalidate(); routes[static_cast<std::size_t>(index)].peak.reset(); }
    if (s.capture) invalidateTransports();
}
void AudioEngine::traceDeviceOperation(const Session& s, const char* phase, bool entering) const
{
    if (!deviceLifecycleTrace) return;
    deviceLifecycleTrace(juce::String(juce::Time::getMillisecondCounterHiRes(), 3)
        + " session=" + juce::String(s.index) + " backend=" + s.backend + " device=" + s.device
        + " phase=" + phase + (entering ? " begin" : " end"));
}
void AudioEngine::prepareChains(double rate, int block)
{
    const auto deviceRate = rate;
    const auto deviceBlock = block;
    rate = dspSampleRate;
    block = deviceRate == rate ? deviceBlock : static_cast<int>(std::ceil(deviceBlock * rate / deviceRate)) + 2;
    captureConverter.prepare(deviceRate, rate, deviceBlock);
    deviceConvertedBuffer.setSize(2, deviceRate == rate ? 0 : deviceBlock, false, true, false);
    inputGainBuffer.setSize(2, block, false, true, false);
    for (auto& chain : chains)
    {
        chain->deviceConverter.prepare(rate, deviceRate, block);
        chain->deviceConverterWasUsed = false;
        chain->buffer.setSize(2, block, false, true, false);
        if (preparedRate != rate || preparedBlock != block)
            for (auto& slot : chain->slots) slot->runtime.prepare(rate, block);
    }
    preparedRate = rate; preparedBlock = block;
    captureConversionResetPending.store(false);
}

juce::Result AudioEngine::setDspSampleRate(int rate)
{
    if (!mic_daw::validDspSampleRate(rate)) return juce::Result::fail("Unsupported DSP sample rate.");
    if (rate == dspSampleRate) return juce::Result::ok();
    const auto running = bridgeEnabled;
    const auto previousRate = dspSampleRate;
    const auto deviceRate = sessions[0]->rate.load();
    const auto deviceBlock = sessions[0]->block.load();
    for (const auto& session : sessions)
    {
        if (session->device.isEmpty()) continue;
        const auto endpointRate = session->rate.load();
        const auto endpointBlock = session->block.load();
        if (endpointRate <= 0 || endpointBlock <= 0) continue;
        const auto supported = session->capture
            ? mic_daw::SecondaryOutputTransport::supportsSourceBlock(endpointRate, endpointBlock, rate)
            : mic_daw::SecondaryOutputTransport::supportsOutputBlock(rate, endpointRate, endpointBlock);
        if (!supported) return juce::Result::fail("Device buffer is too large for this DSP rate. Reduce the device buffer or use closer device/DSP sample rates.");
    }
    std::vector<std::pair<PluginRuntime*, PluginRuntime::PreparationState>> priorStates;
    priorStates.reserve(kMaxChains * kMaxPluginSlots);
    setBridgeEnabled(false);
    for (auto& chain : chains)
        for (auto& slot : chain->slots)
            priorStates.emplace_back(&slot->runtime, slot->runtime.preparationState());
    const auto checkPreparation = [&]
    {
        for (const auto& [runtime, prior] : priorStates)
            if (runtime->hasPlugin() && !prior.lifecycleFault
                && (runtime->hasLifecycleFault() || !runtime->hasExpectedLayout()))
                throw std::runtime_error("Plugin rejected DSP format");
    };
    try
    {
        dspSampleRate = rate;
        prepareChains(deviceRate > 0 ? deviceRate : kPreferredSampleRate, deviceBlock > 0 ? deviceBlock : kFallbackBlockSize);
        checkPreparation();
        setBridgeEnabled(running);
        checkPreparation();
    }
    catch (...)
    {
        setBridgeEnabled(false); dspSampleRate = previousRate; preparedRate = 0; preparedBlock = 0;
        try
        {
            prepareChains(deviceRate > 0 ? deviceRate : kPreferredSampleRate, deviceBlock > 0 ? deviceBlock : kFallbackBlockSize);
            checkPreparation();
            for (const auto& [runtime, prior] : priorStates) runtime->restorePreparationState(prior);
            setBridgeEnabled(running);
            checkPreparation();
        }
        catch (...) { setBridgeEnabled(false); sendChangeMessage(); return juce::Result::fail("Could not restore the previous DSP format. Previous rate retained; audio stopped. Check the FX and restart audio to retry."); }
        sendChangeMessage();
        return juce::Result::fail("Could not prepare the DSP format or an FX rejected it. Previous rate and FX bypass states restored.");
    }
    sendChangeMessage();
    return juce::Result::ok();
}

void AudioEngine::Session::audioDeviceAboutToStart(juce::AudioIODevice* d)
{
    if (!d) return;
    oversizedFormat.store(false);
    rate.store(d->getCurrentSampleRate()); block.store(std::max(1, d->getCurrentBufferSizeSamples()));
    if (!std::isfinite(rate.load()) || rate.load() < 8000 || rate.load() > 768000 || block.load() > 32768)
    { fault.store(true); running.store(false); return; }
    if ((capture && !mic_daw::SecondaryOutputTransport::supportsSourceBlock(rate.load(), block.load(), owner.dspSampleRate))
        || (!capture && !mic_daw::SecondaryOutputTransport::supportsOutputBlock(owner.dspSampleRate, rate.load(), block.load())))
    {
        oversizedFormat.store(true); fault.store(true); running.store(false); return;
    }
    scratch.setSize(2, block.load(), false, true, false);
    const auto active = d->getActiveOutputChannels();
    const auto names = d->getOutputChannelNames();
    bool valid = d->getName() == device;
    for (int index : routes)
    {
        auto& route = owner.routes[static_cast<std::size_t>(index)];
        mappings[static_cast<std::size_t>(index)] = mic_daw::packOutputChannelRoute(
            mic_daw::resolveOutputChannelRoute(route.config.channelSelection, names.size()),
            [&](int channel) { return active[channel]; });
        valid = valid && mappings[static_cast<std::size_t>(index)].valid();
        meters[static_cast<std::size_t>(index)].prepare(rate.load());
        route.gain.prepare(rate.load());
        route.transport.prepare(owner.dspSampleRate, rate.load());
        route.transport.invalidate(); route.rms.store(0); route.peak.reset();
    }
    if (capture)
    {
        owner.prepareChains(rate.load(), block.load());
        owner.inputMeter.prepare(rate.load()); owner.inputPeak.reset(); owner.inputRms.store(0);
        owner.inputGain.prepare(owner.dspSampleRate); owner.inputPostGainMeter.prepare(owner.dspSampleRate);
        owner.inputPostGainPeak.reset(); owner.inputPostGainRms.store(0);
        owner.invalidateTransports(); owner.processingTiming.reset();
    }
    fault.store(!valid); lastCallback.store(AudioEngine::nowMs()); running.store(valid);
}
void AudioEngine::Session::audioDeviceStopped()
{
    running.store(false);
    if (capture) { owner.invalidateTransports(); owner.inputRms.store(0); owner.inputPeak.reset();
        owner.inputPostGainRms.store(0); owner.inputPostGainPeak.reset(); }
    for (int i : routes) { owner.routes[static_cast<std::size_t>(i)].transport.invalidate(); owner.routes[static_cast<std::size_t>(i)].rms.store(0); }
}
void AudioEngine::Session::audioDeviceError(const juce::String&)
{ fault.store(true); audioDeviceStopped(); }
void AudioEngine::Session::audioDeviceIOCallbackWithContext(const float* const* inputs, int inputCount,
    float* const* outputs, int outputCount, int frames, const juce::AudioIODeviceCallbackContext&)
{
    const juce::ScopedNoDenormals noDenormals;
    if (outputs) for (int c = 0; c < outputCount; ++c) if (outputs[c]) juce::FloatVectorOperations::clear(outputs[c], frames);
    lastCallback.store(AudioEngine::nowMs(), std::memory_order_relaxed);
    if (!authorized.load(std::memory_order_acquire) || !running.load() || fault.load() || frames <= 0) return;
    if (capture) owner.renderCapture(*this, inputs, inputCount, outputs, outputCount, frames);
    else owner.renderSession(*this, outputs, outputCount, frames);
}
bool AudioEngine::sourceReady() const noexcept
{
    auto& s = *sessions[0];
    return mic_daw::SecondarySourceHealth { s.authorized.load(), s.running.load(), s.fault.load(), s.rate.load(),
        s.block.load(), s.lastCallback.load() }.ready(nowMs());
}
void AudioEngine::renderCapture(Session& session, const float* const* inputs, int inputCount,
    float* const* outputs, int outputCount, int frames)
{
    const auto start = std::chrono::steady_clock::now();
    const auto input = mic_daw::selectInputChannels(inputs, inputCount, inputChannelMode.load());
    if (!input.hasAudioData()) { inputRms.store(0); inputPeak.reset(); inputPostGainRms.store(0);
        inputPostGainPeak.reset(); captureConversionResetPending.store(true); invalidateTransports(); return; }
    const float* selected[] { input.left, input.right };
    const auto monoInput = input.left == input.right;
    const auto rawPeak = inputMeter.processAndPeak(selected, monoInput ? 1 : 2, frames);
    inputRms.store(inputMeter.level());
    inputPeak.publish(rawPeak); inputRawClip.publish(rawPeak); inputRawHeldPeak.publish(rawPeak);
    capturedInputFrames.fetch_add(static_cast<std::uint64_t>(frames));
    const auto capacity = session.block.load();
    if (capacity <= 0) return;
    const bool nativeRate = session.rate.load() == dspSampleRate;
    double fxMs = 0;
    for (int offset = 0; offset < frames; offset += capacity)
    {
        const auto deviceCount = std::min(capacity, frames - offset);
        int count = 0;
        std::array<bool, kMaxChains> demanded {};
        std::array<bool, kMaxOutputRoutes> emitting {};
        std::array<std::uint64_t, kMaxOutputRoutes> generations;
        for (std::size_t r = 0; r < routes.size(); ++r) generations[r] = routes[r].transport.generation();
        routingRender.render(chains.size(), [&](std::size_t index)
        {
            if (index == 0)
            {
                // Snapshot demand under the render guard. Off/unavailable routes
                // do not keep their plugins or return converters running.
                for (std::size_t r = 0; r < routes.size(); ++r)
                {
                    const auto& route = routes[r];
                    const int target = route.session.load();
                    if (!route.enabled.load() || target < 0) continue;
                    const auto& output = *sessions[static_cast<std::size_t>(target)];
                    emitting[r] = output.authorized.load() && output.running.load() && !output.fault.load();
                    const auto chain = route.chain.load();
                    if (emitting[r] && juce::isPositiveAndBelow(chain, static_cast<int>(chains.size())))
                        demanded[static_cast<std::size_t>(chain)] = true;
                }
                // Only the capture rendering owner may mutate filter histories.
                // A missing input must not replay its old tail when it returns.
                if (captureConversionResetPending.exchange(false))
                {
                    captureConverter.reset();
                    for (auto& current : chains)
                    {
                        current->deviceConverter.reset();
                        current->deviceConverterWasUsed = false;
                    }
                }
                // Shared pre-FX gain is rendered once under the same ownership
                // guard as the chains, even if a driver overlaps callbacks.
                if (nativeRate)
                {
                    count = deviceCount;
                    inputGainBuffer.copyFrom(0, 0, input.left + offset, count);
                    inputGainBuffer.copyFrom(1, 0, input.right + offset, count);
                }
                else
                {
                    captureConverter.push(input.left + offset, input.right + offset, deviceCount);
                    count = captureConverter.pull(inputGainBuffer.getWritePointer(0), inputGainBuffer.getWritePointer(1), preparedBlock);
                }
                inputGain.process(inputGainBuffer.getWritePointer(0), inputGainBuffer.getWritePointer(1), count);
                const auto postPeak = inputPostGainMeter.processAndPeak(inputGainBuffer.getArrayOfReadPointers(), 2, count);
                inputPostGainPeak.publish(postPeak); inputPostGainClip.publish(postPeak); inputHeldPeak.publish(postPeak);
                inputPostGainRms.store(inputPostGainMeter.level());
            }
            if (!demanded[index] || count == 0) return;
            auto& chain = *chains[index];
            juce::AudioBuffer<float> block(chain.buffer.getArrayOfWritePointers(), 2, count);
            block.copyFrom(0, 0, inputGainBuffer.getReadPointer(0), count);
            block.copyFrom(1, 0, inputGainBuffer.getReadPointer(1), count);
            const auto fxStart = std::chrono::steady_clock::now();
            for (auto& slot : chain.slots) slot->runtime.process(block, count);
            fxMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - fxStart).count();
        }, [&](std::size_t chainIndex)
        {
            const auto& buffer = chains[chainIndex]->buffer;
            auto& chain = *chains[chainIndex];
            if (!demanded[chainIndex]) { chain.deviceConverterWasUsed = false; return; }
            bool direct = false;
            for (std::size_t r = 0; r < routes.size(); ++r)
                direct = direct || (emitting[r] && routes[r].chain.load() == static_cast<int>(chainIndex) && routes[r].session.load() == 0);
            if (direct && !nativeRate)
            {
                if (!chain.deviceConverterWasUsed) chain.deviceConverter.reset();
                chain.deviceConverter.push(buffer.getReadPointer(0), buffer.getReadPointer(1), count);
                const auto converted = chain.deviceConverter.pull(deviceConvertedBuffer.getWritePointer(0), deviceConvertedBuffer.getWritePointer(1), deviceCount);
                if (converted < deviceCount) deviceConvertedBuffer.clear(converted, deviceCount - converted);
            }
            chain.deviceConverterWasUsed = direct && !nativeRate;
            for (std::size_t r = 0; r < routes.size(); ++r)
            {
                auto& route = routes[r];
                if (!emitting[r] || route.chain.load() != static_cast<int>(chainIndex)) continue;
                const auto sessionIndex = route.session.load();
                if (sessionIndex == 0)
                {
                    const auto& directBuffer = nativeRate ? buffer : deviceConvertedBuffer;
                    const auto peak = mic_daw::writeOutputChannelRouteWithGain(route.gain, session.mappings[r], directBuffer.getReadPointer(0),
                        directBuffer.getReadPointer(1), outputs, outputCount, offset, deviceCount, route.enabled.load());
                    route.peak.publish(peak); route.clip.publish(peak); route.heldPeak.publish(peak);
                }
                else if (sessionIndex > 0 && sessions[static_cast<std::size_t>(sessionIndex)]->authorized.load())
                    route.transport.push(buffer.getReadPointer(0), buffer.getReadPointer(1), count, dspSampleRate, generations[r]);
            }
        });
    }
    for (int i : session.routes)
    {
        auto& route = routes[static_cast<std::size_t>(i)]; auto mapping = session.mappings[static_cast<std::size_t>(i)];
        const float* channels[] { mapping.left >= 0 && mapping.left < outputCount ? outputs[mapping.left] : nullptr,
            mapping.right >= 0 && mapping.right < outputCount ? outputs[mapping.right] : nullptr };
        auto& meter = session.meters[static_cast<std::size_t>(i)];
        if (route.enabled.load()) meter.process(channels, mapping.mono ? 1 : 2, frames); else meter.reset();
        route.rms.store(meter.level());
    }
    processingTiming.publish(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(),
        fxMs, frames, session.rate.load());
}
void AudioEngine::renderSession(Session& session, float* const* outputs, int outputCount, int frames)
{
    const auto capacity = session.scratch.getNumSamples();
    if (capacity <= 0) return;
    for (int index : session.routes)
    {
        auto& route = routes[static_cast<std::size_t>(index)];
        const auto mapping = session.mappings[static_cast<std::size_t>(index)];
        if (!route.enabled.load())
        {
            route.peak.publish(0); route.rms.store(0); session.meters[static_cast<std::size_t>(index)].reset();
            continue;
        }
        for (int offset = 0; offset < frames; offset += capacity)
        {
            const auto count = std::min(capacity, frames - offset);
            route.transport.render(session.scratch.getWritePointer(0), session.scratch.getWritePointer(1), count,
                session.rate.load(), route.fifoMs.load(), sourceReady());
            route.gain.process(session.scratch.getWritePointer(0), session.scratch.getWritePointer(1), count);
            const auto peak = mic_daw::writeOutputChannelRoute(mapping, session.scratch.getReadPointer(0),
                session.scratch.getReadPointer(1), outputs, outputCount, offset, count, route.enabled.load());
            route.peak.publish(peak); route.clip.publish(peak); route.heldPeak.publish(peak);
            if (index == observedRoute && route.transport.target() > 0)
            {
                auto minimum = minimumFifoFrames.load(); const auto value = route.transport.queued();
                while (value < minimum && !minimumFifoFrames.compare_exchange_weak(minimum, value)) {}
            }
        }
        const float* channels[] { mapping.left >= 0 && mapping.left < outputCount ? outputs[mapping.left] : nullptr,
            mapping.right >= 0 && mapping.right < outputCount ? outputs[mapping.right] : nullptr };
        auto& meter = session.meters[static_cast<std::size_t>(index)];
        if (route.enabled.load()) meter.process(channels, mapping.mono ? 1 : 2, frames); else meter.reset();
        route.rms.store(meter.level());
    }
}

void AudioEngine::reconcileSessions()
{
    std::array<RouteConfig, kMaxOutputRoutes> configs;
    std::array<juce::String, kMaxOutputRoutes + 1> previousKeys;
    for (std::size_t i = 0; i < routes.size(); ++i) configs[i] = routes[i].config;
    for (std::size_t i = 0; i < sessions.size(); ++i) previousKeys[i] = sessions[i]->key;
    const auto wanted = mic_daw::planRoutingSessions(inputBackend, inputDevice, inputBufferSize, configs, previousKeys);
    mic_daw::applyRoutingSessionPlan(wanted,
        [&](std::size_t i, const auto& w) { const auto& s = *sessions[i]; return s.key != w.key || s.bufferRequest != w.buffer || s.routes != w.routes; },
        [&](std::size_t i) { closeSession(*sessions[i]); },
        [&]
        {
            std::array<int, kMaxOutputRoutes> assignment; assignment.fill(-1);
            for (std::size_t i = 0; i < wanted.size(); ++i)
                for (int route : wanted[i].routes) assignment[static_cast<std::size_t>(route)] = static_cast<int>(i);
            for (std::size_t i = 0; i < routes.size(); ++i) routes[i].session.store(assignment[i]);
        },
        [&](std::size_t i, const auto& w)
        {
            auto& s = *sessions[i]; s.key = w.key; s.backend = w.backend; s.device = w.device;
            s.bufferRequest = w.buffer; s.routes = w.routes; s.capture = w.capture; s.error.clear(); s.retries = 0;
            // Observations belong to the drained configuration, not its replacement.
            s.rate.store(0); s.block.store(0);
            s.oversizedFormat.store(false);
        },
        [&](std::size_t i)
        {
            auto& s = *sessions[i];
            if (bridgeEnabled && !s.device.isEmpty() && !s.manager.getCurrentAudioDevice()) openSession(s);
        });
    resumeCapture();
}
void AudioEngine::openSession(Session& s)
{
    if (!bridgeEnabled || s.device.isEmpty()) return;
    s.oversizedFormat.store(false);
    closeSession(s);
    const auto fail = [&](const juce::String& error)
    {
        closeSession(s); s.error = error; ++s.retries;
        if (s.backend == "asio" && s.device.containsIgnoreCase("realtek")
            && (error.containsIgnoreCase("initialis") || error.containsIgnoreCase("initializ")))
            s.error += " Check that a Realtek playback device is the Windows default output, or use WASAPI.";
        s.retryAt = nowMs() + std::min(10000, 500 * (1 << std::min(s.retries, 4)));
        addLog("Audio endpoint: " + s.error);
    };
    traceDeviceOperation(s, "backend-select", true);
    auto error = selectBackend(s.manager, s.backend);
    traceDeviceOperation(s, "backend-select", false);
    if (error.isNotEmpty()) { fail(error); return; }
    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.sampleRate = 0; // Follow the device's current/default supported rate.
    setup.bufferSize = mic_daw::deviceBufferRequest(s.backend.toStdString(), s.bufferRequest);
    setup.useDefaultInputChannels = setup.useDefaultOutputChannels = false;
    if (s.capture) setup.inputDeviceName = s.device;
    if (!s.routes.empty()) setup.outputDeviceName = s.device;
    // ASIO device creation may start/stop dummy buffers during driver discovery.
    traceDeviceOperation(s, "device-discovery", true);
    error = s.manager.setAudioDeviceSetup(setup, false);
    traceDeviceOperation(s, "device-discovery", false);
    auto* device = s.manager.getCurrentAudioDevice();
    if (error.isNotEmpty() || !device) { fail(error.isNotEmpty() ? error : "Selected device unavailable."); return; }
    if (device->getName() != s.device) { fail("The selected device was substituted by the driver; no audio was authorized."); return; }
    const auto channels = device->getOutputChannelNames();
    if (channels.size() > mic_daw::maxOutputChannels) { fail("Output exceeds 256 channels."); return; }
    juce::BigInteger used;
    for (int i : s.routes)
    {
        auto& route = routes[static_cast<std::size_t>(i)]; route.channels = channels;
        const auto mapping = mic_daw::resolveOutputChannelRoute(route.config.channelSelection, channels.size());
        if (!mapping.valid()) { fail("Selected output channels are unavailable."); return; }
        for (int c = mapping.first; c < mapping.first + mapping.count; ++c)
        {
            if (used[c]) { fail("Outputs on one device must use disjoint channels; reassign overlapping routes."); return; }
            used.setBit(c);
        }
    }
    setup.outputChannels = used;
    if (!s.routes.empty() && s.backend != "asio") setup.outputChannels.setRange(0, channels.size(), true);
    if (s.capture) setup.inputChannels.setRange(0, std::min(2, device->getInputChannelNames().size()), true);
    traceDeviceOperation(s, "stream-open", true);
    error = s.manager.setAudioDeviceSetup(setup, true);
    traceDeviceOperation(s, "stream-open", false);
    if (error.isNotEmpty()) { fail(error); return; }
    traceDeviceOperation(s, "callback-add", true);
    s.authorized.store(true); s.registered = true; s.manager.addAudioCallback(&s);
    traceDeviceOperation(s, "callback-add", false);
    if (s.fault.load())
    {
        fail(s.oversizedFormat.load()
            ? kOversizedFormatMessage
            : "The driver did not activate the requested channels."); return;
    }
    s.error.clear(); s.retries = 0; s.retryAt = 0;
    addLog((s.capture ? "Input connected: " : "Output connected: ") + s.device);
}

AudioEngine::RouteConfig AudioEngine::getOutputRoute(int index) const
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) ? routes[static_cast<std::size_t>(index)].config : RouteConfig{}; }
juce::Result AudioEngine::setOutputRoute(int index, const RouteConfig& requested)
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return juce::Result::fail("Invalid output route.");
    auto config = requested;
    config.bufferSize = mic_daw::deviceBufferRequest(config.backend.toStdString(), config.bufferSize);
    if (!findChain(config.chainId) || !mic_daw::isValidAudioBackend(config.backend.toStdString())
        || config.device.length() > 32767 || !mic_daw::isValidOutputChannelSelection(config.channelSelection)
        || config.bufferSize < 0 || config.bufferSize > mic_daw::maxDeviceBufferSize
        || config.fifoMs < mic_daw::minFifoTargetMs || config.fifoMs > mic_daw::maxFifoTargetMs
        || !mic_daw::validEndpointGain(config.gainDb))
        return juce::Result::fail("Invalid output device, chain, channels, buffer or gain.");
    for (int i = 0; i < kMaxOutputRoutes; ++i)
    {
        const auto& other = routes[static_cast<std::size_t>(i)].config;
        if (i == index || config.device.isEmpty() || other.device != config.device) continue;
        if (other.backend != config.backend && (other.backend != "asio" && config.backend != "asio"))
            return juce::Result::fail("Use the same WASAPI mode for routes sharing a device.");
        if (other.backend == config.backend)
        {
            if (other.bufferSize != config.bufferSize) return juce::Result::fail("Routes sharing a device must use the same device buffer.");
            const auto a = mic_daw::resolveOutputChannelRoute(config.channelSelection, 256);
            const auto b = mic_daw::resolveOutputChannelRoute(other.channelSelection, 256);
            if (a.first < b.first + b.count && b.first < a.first + a.count)
                return juce::Result::fail("Routes sharing a device must use different output channels.");
        }
    }
    auto& route = routes[static_cast<std::size_t>(index)];
    const auto previous = route.config;
    if (previous == config) return juce::Result::ok();
    auto withoutGainChange = config; withoutGainChange.gainDb = previous.gainDb;
    if (withoutGainChange == previous)
    {
        route.config.gainDb = config.gainDb; route.gain.setDecibels(config.gainDb);
        notifyStateChanged(); return juce::Result::ok();
    }
    const auto endpointChanged = previous.backend != config.backend || previous.device != config.device
        || previous.channelSelection != config.channelSelection || previous.bufferSize != config.bufferSize;
    // A newly selected direct chain must begin on the same fractional input
    // phase as its return converter. Reattachment resets both together.
    const bool directWake = !previous.enabled && config.enabled && route.session.load() == 0
        && sessions[0]->rate.load() != dspSampleRate
        && std::none_of(routes.begin(), routes.end(), [&](const auto& other)
            { return &other != &route && other.enabled.load() && other.session.load() == 0 && other.config.chainId == config.chainId; });
    const bool directChainChanged = (previous.chainId != config.chainId && route.session.load() == 0) || directWake;
    if (directChainChanged) { pauseCapture(); captureConversionResetPending.store(true); }
    if (endpointChanged)
    {
        const auto oldSession = route.session.load();
        if (oldSession >= 0) closeSession(*sessions[static_cast<std::size_t>(oldSession)]);
    }
    route.config = config;
    route.gain.setDecibels(config.gainDb);
    route.fifoMs.store(config.fifoMs);
    for (std::size_t c = 0; c < chains.size(); ++c) if (chains[c]->id == config.chainId) route.chain.store(static_cast<int>(c));
    if (endpointChanged || previous.chainId != config.chainId || previous.fifoMs != config.fifoMs
        || previous.enabled != config.enabled) route.transport.invalidate();
    // Publish On only after the old queue generation is invalid. A consumer
    // acquiring enabled=true must never observe the previous queued signal.
    route.enabled.store(config.enabled);
    route.peak.reset(); route.rms.store(0);
    if (endpointChanged) { route.channels.clear(); reconcileSessions(); }
    else if (directChainChanged) resumeCapture();
    audioConfigurationRevision.fetch_add(1);
    notifyStateChanged(); return juce::Result::ok();
}
juce::StringArray AudioEngine::getRouteDevices(int index) const
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return {};
    auto* self = const_cast<AudioEngine*>(this);
    if (auto* type = getBackendType(self->discoveryManager, routes[static_cast<std::size_t>(index)].config.backend))
    { return type->getDeviceNames(false); }
    return {};
}
juce::StringArray AudioEngine::getRouteChannelNames(int index) const
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) ? routes[static_cast<std::size_t>(index)].channels : juce::StringArray{}; }
juce::Array<int> AudioEngine::getRouteBufferSizes(int index) const
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return {};
    const auto session = routes[static_cast<std::size_t>(index)].session.load();
    if (session >= 0) if (auto* device = sessions[static_cast<std::size_t>(session)]->manager.getCurrentAudioDevice()) return device->getAvailableBufferSizes();
    return {};
}
AudioEngine::EndpointSnapshot AudioEngine::getRouteSnapshot(int index) const
{
    EndpointSnapshot result;
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return result;
    const auto& route = routes[static_cast<std::size_t>(index)]; result.desiredDevice = route.config.device;
    const auto session = route.session.load();
    if (session >= 0)
    {
        auto& s = *sessions[static_cast<std::size_t>(session)];
        result.sampleRate = s.rate.load(); result.bufferSize = s.block.load(); result.retryCount = s.retries;
        result.detail = s.oversizedFormat.load() ? kOversizedFormatMessage : s.error;
        result.state = !bridgeEnabled ? EndpointState::stopped : s.oversizedFormat.load() ? EndpointState::error
            : s.running.load() && s.authorized.load() && !s.fault.load()
            ? EndpointState::running : autoRecover ? EndpointState::recovering : EndpointState::error;
        if (result.state == EndpointState::running) result.activeDevice = s.device;
    }
    else { result.state = bridgeEnabled ? EndpointState::waiting : EndpointState::stopped; result.detail = "Select an output device."; }
    return result;
}
juce::String AudioEngine::getRouteDiagnostics(int index) const
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return {};
    auto& r = routes[static_cast<std::size_t>(index)];
    if (r.session.load() == 0) return "Shared ASIO callback | internal FIFO bypassed";
    return "FIFO " + juce::String(r.transport.queued()) + " / " + juce::String(r.transport.target())
        + " frames | underrun " + juce::String(r.transport.underrunCount()) + " | overflow " + juce::String(r.transport.overflowCount());
}
float AudioEngine::getRoutePeak(int index) const
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) ? routes[static_cast<std::size_t>(index)].peak.take() : 0; }
float AudioEngine::getRouteHeldPeak(int index) const
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) ? routes[static_cast<std::size_t>(index)].heldPeak.peek() : 0; }
float AudioEngine::getRouteRms(int index) const
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) ? routes[static_cast<std::size_t>(index)].rms.load() : 0; }
juce::Result AudioEngine::setInputGainDb(float value)
{
    if (!mic_daw::validEndpointGain(value)) return juce::Result::fail("Input gain must be between -60 and +24 dB.");
    if (inputGain.decibels() != value) { inputGain.setDecibels(value); notifyStateChanged(); }
    return juce::Result::ok();
}
bool AudioEngine::isRouteClipped(int index) const noexcept
{ return juce::isPositiveAndBelow(index, kMaxOutputRoutes) && routes[static_cast<std::size_t>(index)].clip.get(); }
void AudioEngine::resetRouteClip(int index) noexcept
{ if (juce::isPositiveAndBelow(index, kMaxOutputRoutes)) { routes[static_cast<std::size_t>(index)].clip.reset(); routes[static_cast<std::size_t>(index)].heldPeak.reset(); } }
juce::Result AudioEngine::showRouteControlPanel(int index)
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes)) return juce::Result::fail("Invalid output.");
    auto session = routes[static_cast<std::size_t>(index)].session.load();
    if (session < 0) return juce::Result::fail("Start this output first.");
    auto* device = sessions[static_cast<std::size_t>(session)]->manager.getCurrentAudioDevice();
    if (!device || !device->hasControlPanel()) return juce::Result::fail("This driver has no control panel.");
    device->showControlPanel(); audioConfigurationRevision.fetch_add(1); return juce::Result::ok();
}
void AudioEngine::setBridgeEnabled(bool value)
{
    if (bridgeEnabled == value) return;
    bridgeEnabled = value;
    if (value) reconcileSessions(); else for (auto& s : sessions) closeSession(*s);
    sendChangeMessage();
}
void AudioEngine::setInputDevice(const juce::String& name)
{ if (inputDevice != name) { inputDevice = name; reconcileSessions(); notifyStateChanged(); } }
juce::Result AudioEngine::setInputBackend(const juce::String& value)
{
    if (!mic_daw::isValidAudioBackend(value.toStdString())) return juce::Result::fail("Invalid audio backend.");
    if (inputBackend != value) { inputBackend = value; inputBufferSize = 0; reconcileSessions(); notifyStateChanged(); }
    return juce::Result::ok();
}
juce::Result AudioEngine::setInputBufferSize(int value)
{
    if (value < 0 || value > mic_daw::maxDeviceBufferSize) return juce::Result::fail("Invalid input buffer.");
    value = mic_daw::deviceBufferRequest(inputBackend.toStdString(), value);
    if (inputBufferSize != value) { inputBufferSize = value; reconcileSessions(); notifyStateChanged(); }
    return juce::Result::ok();
}
juce::Array<int> AudioEngine::getInputBufferSizes() const
{ if (auto* device = sessions[0]->manager.getCurrentAudioDevice()) return device->getAvailableBufferSizes(); return {}; }
void AudioEngine::setInputChannelMode(int value)
{
    value = juce::jlimit(0, 2, value);
    if (inputChannelMode.load() == value) return;
    pauseCapture(); inputChannelMode.store(value); resumeCapture(); notifyStateChanged();
}
juce::Result AudioEngine::showInputControlPanel()
{
    auto* device = sessions[0]->manager.getCurrentAudioDevice();
    if (!device || !device->hasControlPanel()) return juce::Result::fail("Start an input with a driver control panel first.");
    device->showControlPanel(); audioConfigurationRevision.fetch_add(1); return juce::Result::ok();
}
juce::StringArray AudioEngine::getInputDevices() const
{
    auto* self = const_cast<AudioEngine*>(this);
    if (auto* type = getBackendType(self->discoveryManager, inputBackend)) { return type->getDeviceNames(true); }
    return {};
}
void AudioEngine::refreshDeviceLists() { for (auto* type : discoveryManager.getAvailableDeviceTypes()) type->scanForDevices(); sendChangeMessage(); }
juce::String AudioEngine::getDefaultInputDevice() const
{
    auto* self = const_cast<AudioEngine*>(this);
    if (auto* type = getBackendType(self->discoveryManager, inputBackend))
    {
        const auto devices = type->getDeviceNames(true);
        const auto index = type->getDefaultDeviceIndex(true);
        return juce::isPositiveAndBelow(index, devices.size()) ? devices[index] : juce::String{};
    }
    return {};
}
juce::String AudioEngine::findPreferredCableOutput() const
{ for (const auto& name : getRouteDevices(0)) if (name.containsIgnoreCase("CABLE Input")) return name; return {}; }
void AudioEngine::retryNow() { for (auto& s : sessions) if (!s->device.isEmpty()) openSession(*s); sendChangeMessage(); }
AudioEngine::EndpointSnapshot AudioEngine::getInputSnapshot() const
{
    EndpointSnapshot result; const auto& s = *sessions[0]; result.desiredDevice = inputDevice;
    result.sampleRate = s.rate.load(); result.bufferSize = s.block.load(); result.retryCount = s.retries;
    result.detail = s.oversizedFormat.load() ? kOversizedFormatMessage : s.error;
    result.state = !bridgeEnabled ? EndpointState::stopped : inputDevice.isEmpty() ? EndpointState::waiting
        : s.oversizedFormat.load() ? EndpointState::error
        : sourceReady() ? EndpointState::running : autoRecover ? EndpointState::recovering : EndpointState::error;
    if (result.state == EndpointState::running) result.activeDevice = inputDevice;
    return result;
}
void AudioEngine::timerCallback()
{
    if (bridgeEnabled)
        for (auto& s : sessions)
        {
            if (s->device.isEmpty()) continue;
            const auto now = nowMs();
            const auto stalled = s->running.load() && now - s->lastCallback.load() > 2000;
            if (s->fault.load() || stalled)
            {
                closeSession(*s); s->error = s->oversizedFormat.load()
                    ? kOversizedFormatMessage
                    : "Audio stream stopped responding.";
                s->retryAt = now + 1000; s->fault.store(false);
            }
            if (autoRecover && !s->oversizedFormat.load() && !s->running.load() && now >= s->retryAt) openSession(*s);
        }
    for (auto& chain : chains) for (auto& slot : chain->slots)
        if (slot->runtime.consumeFault()) addLog("FX processing fault; plugin bypassed: " + slot->name);
    updateLatencyObservation(); sendChangeMessage();
}

AudioEngine::Chain* AudioEngine::findChain(const juce::String& id) const
{ for (auto& c : chains) if (c->id == id) return c.get(); return nullptr; }
std::vector<std::unique_ptr<AudioEngine::PluginSlot>>& AudioEngine::selectedSlots() { return findChain(selectedChainId)->slots; }
const std::vector<std::unique_ptr<AudioEngine::PluginSlot>>& AudioEngine::selectedSlots() const { return findChain(selectedChainId)->slots; }
std::vector<AudioEngine::ChainInfo> AudioEngine::getChains() const
{
    std::vector<ChainInfo> result;
    for (const auto& chain : chains)
    { int latency = 0; for (const auto& slot : chain->slots) latency += slot->runtime.getEffectiveLatencySamples(); result.push_back({chain->id, chain->name, latency}); }
    return result;
}
juce::String AudioEngine::getSelectedChainId() const { return selectedChainId; }
juce::Result AudioEngine::selectChain(const juce::String& id)
{ if (!findChain(id)) return juce::Result::fail("Unknown chain."); selectedChainId = id; notifyStateChanged(); return juce::Result::ok(); }
juce::Result AudioEngine::addChain(const juce::String& name)
{
    if (chains.size() >= kMaxChains || name.trim().isEmpty() || name.length() > 80)
        return juce::Result::fail("Use a name up to 80 characters; at most " + juce::String(kMaxChains) + " chains can be stored.");
    auto chain = std::make_unique<Chain>(); chain->id = juce::Uuid().toString(); chain->name = name.trim();
    prepareNewChain(*chain);
    pauseCapture(); selectedChainId = chain->id; chains.push_back(std::move(chain)); resumeCapture();
    notifyStateChanged(); return juce::Result::ok();
}
juce::Result AudioEngine::duplicateChain(const juce::String& id, const juce::String& name)
{
    const auto* source = findChain(id);
    if (!source || chains.size() >= kMaxChains || name.trim().isEmpty() || name.length() > 80) return juce::Result::fail("Cannot duplicate this chain.");
    mic_daw::ChainPreset preset; auto result = captureChainSnapshot(*source, preset);
    if (result.failed()) return result;
    auto chain = std::make_unique<Chain>(); chain->id = juce::Uuid().toString(); chain->name = name.trim();
    result = stageSlots(preset, chain->slots, true); if (result.failed()) return result;
    prepareNewChain(*chain);
    pauseCapture(); selectedChainId = chain->id; chains.push_back(std::move(chain)); resumeCapture();
    notifyStateChanged(); return juce::Result::ok();
}
juce::Result AudioEngine::renameChain(const juce::String& id, const juce::String& name)
{
    auto* c = findChain(id); if (!c || name.trim().isEmpty() || name.length() > 80) return juce::Result::fail("Invalid chain name.");
    c->name = name.trim(); notifyStateChanged(); return juce::Result::ok();
}
juce::Result AudioEngine::removeChain(const juce::String& id)
{
    if (chains.size() < 2 || !findChain(id)) return juce::Result::fail("Keep at least one chain.");
    for (auto& r : routes) if (r.config.chainId == id) return juce::Result::fail("Assign every output using this chain to another chain first.");
    pauseCapture();
    auto removed = std::find_if(chains.begin(), chains.end(), [&](const auto& c) { return c->id == id; });
    auto retired = std::move(*removed); chains.erase(removed);
    if (selectedChainId == id) selectedChainId = chains[0]->id;
    for (auto& r : routes)
    {
        for (std::size_t c = 0; c < chains.size(); ++c)
            if (chains[c]->id == r.config.chainId) r.chain.store(static_cast<int>(c));
        r.transport.invalidate();
    }
    resumeCapture(); notifyStateChanged(); return juce::Result::ok();
}
void AudioEngine::prepareNewChain(Chain& chain)
{
    if (preparedBlock <= 0) return;
    const auto deviceRate = sessions[0]->rate.load();
    chain.deviceConverter.prepare(dspSampleRate, deviceRate > 0 ? deviceRate : dspSampleRate, preparedBlock);
    chain.buffer.setSize(2, preparedBlock);
}
int AudioEngine::getTotalPluginCount() const { int total = 0; for (auto& c : chains) total += static_cast<int>(c->slots.size()); return total; }
std::unique_ptr<AudioEngine::PluginSlot> AudioEngine::storedSlot(const mic_daw::ChainPreset::Slot& source, const juce::String& reason)
{
    auto slot = std::make_unique<PluginSlot>(pluginChangeRevision);
    slot->name = juce::File(source.path).getFileNameWithoutExtension();
    slot->path = source.path; slot->identifier = source.identifier; slot->formatName = source.formatName;
    slot->savedStateBase64 = source.stateBase64; slot->restoreError = reason;
    slot->runtime.setBypassed(source.bypassed);
    static_cast<void>(slot->runtime.setActive(source.active));
    return slot;
}
juce::Result AudioEngine::stageSlots(const mic_daw::ChainPreset& preset, std::vector<std::unique_ptr<PluginSlot>>& destination,
    bool preserveMissing, PluginScanCache* scanCache, int fixedBlock, PendingStartupSlots* preload, RestoreTracker* tracker)
{
    std::size_t nextIndex = 0;
    return mic_daw::stageChainPreset<PluginSlot>(preset,
        [&](const mic_daw::ChainPreset::Slot& source, std::unique_ptr<PluginSlot>& slot)
        {
            const auto index = nextIndex++;
            if (preload && (!preload->hasEnabledOutput || !source.active))
            {
                preload->indices.push_back(index);
                preload->preset.slots.push_back(source);
                slot = storedSlot(source, "Waiting to preload");
                return juce::Result::ok();
            }
            const juce::File module(source.path);
            if (tracker && tracker->report)
                tracker->report("Loading " + module.getFileNameWithoutExtension(), tracker->completed, tracker->total);
            auto result = createPluginSlot(module, source.identifier, source.formatName, source.stateBase64, source.bypassed, slot, scanCache);
            if (result.failed())
            {
                if (!preserveMissing || juce::File(source.path).exists()) return result;
                slot = storedSlot(source, result.getErrorMessage());
                if (tracker) ++tracker->completed;
                return juce::Result::ok();
            }
            result = slot->runtime.setActive(source.active); if (result.failed()) return result;
            const auto rate = stagingDspRate > 0 ? stagingDspRate : dspSampleRate;
            const auto deviceRate = sessions[0]->rate.load();
            const auto block = deviceRate > 0 ? deviceRate == rate ? sessions[0]->block.load()
                : static_cast<int>(std::ceil(sessions[0]->block.load() * static_cast<double>(rate) / deviceRate)) + 2 : kFallbackBlockSize;
            slot->runtime.prepare(rate, fixedBlock > 0 ? fixedBlock : block);
            if (slot->runtime.hasLifecycleFault() || !slot->runtime.hasExpectedLayout()) return juce::Result::fail("Plugin preparation failed; current chains retained.");
            if (tracker) ++tracker->completed;
            return juce::Result::ok();
        }, [&](auto& staged) { destination.swap(staged); return juce::Result::ok(); });
}
juce::Result AudioEngine::captureChainSnapshot(const Chain& chain, mic_daw::ChainPreset& destination)
{
    return mic_daw::captureWithPausedProcessing([this] { pauseCapture(); },
        [this, &chain, &destination] { return captureSlots(chain, destination, true); },
        [this] { resumeCapture(); });
}
std::uint64_t AudioEngine::getStateReadNotifications() noexcept { return PluginRuntime::readNotifications; }

juce::Result AudioEngine::PluginRuntime::captureState(juce::String& state, bool blocking)
{
    const juce::ScopedValueSetter<PluginRuntime*> reading(readingInstance, this);
    return mic_daw::capturePluginState(*plugin, state, blocking);
}

juce::Result AudioEngine::captureSlots(const Chain& chain, mic_daw::ChainPreset& destination, bool blocking, bool compareNamed)
{
    mic_daw::ChainPreset candidate;
    for (auto& slot : chain.slots)
    {
        mic_daw::ChainPreset::Slot saved {slot->path, slot->identifier, slot->formatName, slot->savedStateBase64,
            slot->runtime.isBypassed(), slot->runtime.isActive()};
        if (compareNamed && slot->namedStateBase64.isNotEmpty() && slot->namedStateRevision == slot->runtime.getStateRevision())
            saved.stateBase64 = slot->namedStateBase64;
        else if (slot->runtime.hasPlugin())
        {
            const auto result = slot->runtime.captureState(saved.stateBase64,
                blocking && (!bridgeEnabled || !sessions[0]->registered));
            if (result.failed()) return result;
        }
        candidate.slots.push_back(std::move(saved));
    }
    const auto checked = mic_daw::ChainPresetCodec::validate(candidate);
    if (checked.wasOk()) destination = std::move(candidate);
    return checked;
}
juce::Result AudioEngine::captureChainPreset(mic_daw::ChainPreset& destination) { return captureSlots(*findChain(selectedChainId), destination, !bridgeEnabled); }
juce::Result AudioEngine::applyChainPreset(const mic_daw::ChainPreset& preset)
{
    std::vector<std::unique_ptr<PluginSlot>> staged;
    auto result = stageSlots(preset, staged, false); if (result.failed()) return result;
    pauseCapture(); selectedSlots().swap(staged); resumeCapture(); notifyStateChanged(); return juce::Result::ok();
}
juce::Result AudioEngine::loadPlugin(int index, const juce::File& file)
{
    auto& slots = selectedSlots();
    if (index < 0 || index > static_cast<int>(slots.size()) || index >= 8) return juce::Result::fail("Invalid FX slot.");
    std::unique_ptr<PluginSlot> slot;
    auto result = createPluginSlot(file, {}, {}, {}, false, slot); if (result.failed()) return result;
    slot->runtime.prepare(dspSampleRate, preparedBlock > 0 ? preparedBlock : kFallbackBlockSize);
    if (slot->runtime.hasLifecycleFault()) return juce::Result::fail("Plugin preparation failed.");
    pauseCapture(); if (index == static_cast<int>(slots.size())) slots.push_back(std::move(slot)); else slots[static_cast<std::size_t>(index)].swap(slot);
    resumeCapture(); notifyStateChanged(); return juce::Result::ok();
}
void AudioEngine::clearPlugin(int index)
{
    auto& slots = selectedSlots(); if (!juce::isPositiveAndBelow(index, static_cast<int>(slots.size()))) return;
    pauseCapture(); auto retired = std::move(slots[static_cast<std::size_t>(index)]); slots.erase(slots.begin() + index);
    resumeCapture(); notifyStateChanged();
}
void AudioEngine::clearAllPlugins()
{ pauseCapture(); std::vector<std::unique_ptr<PluginSlot>> retired; selectedSlots().swap(retired); resumeCapture(); notifyStateChanged(); }
bool AudioEngine::movePlugin(int source, int destination)
{
    auto& slots = selectedSlots(); const int count = static_cast<int>(slots.size());
    if (!juce::isPositiveAndBelow(source, count) || !juce::isPositiveAndBelow(destination, count)) return false;
    pauseCapture(); std::swap(slots[static_cast<std::size_t>(source)], slots[static_cast<std::size_t>(destination)]); resumeCapture(); notifyStateChanged(); return true;
}
void AudioEngine::setPluginBypassed(int index, bool value)
{ auto& slots = selectedSlots(); if (juce::isPositiveAndBelow(index, static_cast<int>(slots.size()))) { slots[static_cast<std::size_t>(index)]->runtime.setBypassed(value); notifyStateChanged(); } }
juce::Result AudioEngine::setPluginActive(int index, bool value)
{
    auto& slots = selectedSlots(); if (!juce::isPositiveAndBelow(index, static_cast<int>(slots.size()))) return juce::Result::fail("Invalid FX slot.");
    auto result = slots[static_cast<std::size_t>(index)]->runtime.setActive(value); if (result.wasOk()) notifyStateChanged(); return result;
}
juce::AudioPluginInstance* AudioEngine::getPlugin(int index) const noexcept
{ auto& slots = selectedSlots(); return juce::isPositiveAndBelow(index, static_cast<int>(slots.size())) ? slots[static_cast<std::size_t>(index)]->runtime.get() : nullptr; }
void AudioEngine::setPluginEditorInteraction(juce::AudioPluginInstance* instance, bool value)
{
    if (instance == nullptr) return;
    for (const auto& chain : chains)
        for (const auto& slot : chain->slots)
            if (slot->runtime.get() == instance)
            {
                slot->runtime.acceptEditorParameters(value);
                return;
            }
}
std::vector<AudioEngine::PluginSlotSnapshot> AudioEngine::getPluginSlots() const
{
    std::vector<PluginSlotSnapshot> result;
    for (const auto& s : selectedSlots()) result.push_back({ s->name, s->path, s->formatName, s->restoreError,
        s->runtime.hasPlugin(), s->runtime.isBypassed(), s->runtime.isActive(), s->runtime.getReportedLatencySamples(), s->runtime.getEffectiveLatencySamples() });
    return result;
}

void AudioEngine::rememberNamedFx(const mic_daw::SettingsSnapshot& snapshot, std::uint64_t revision)
{
    mic_daw::RoutingGraph graph;
    const auto decoded = mic_daw::decodeRoutingGraph(snapshot.properties["routingGraph"], graph);
    for (auto& chain : chains)
    {
        const auto match = std::find_if(graph.chains.begin(), graph.chains.end(), [&](const auto& c) { return c.id == chain->id; });
        for (size_t i = 0; i < chain->slots.size(); ++i)
        {
            auto& slot = *chain->slots[i];
            slot.namedStateBase64.clear();
            if (decoded.failed() || match == graph.chains.end() || i >= match->preset.slots.size()) continue;
            const auto& source = match->preset.slots[i];
            slot.namedStateRevision = slot.runtime.getStateRevision();
            if (source.identifier == slot.identifier && source.path == slot.path && getPluginChangeRevision() == revision)
                slot.namedStateBase64 = source.stateBase64;
        }
    }
}

juce::Result AudioEngine::capturePresetSnapshot(mic_daw::SettingsSnapshot& snapshot, bool compareNamed)
{
    // removeAudioCallback drains the sole FX owner before state reads. Keep the
    // logical Run bridge setting unchanged in the captured snapshot.
    return mic_daw::captureWithPausedProcessing([this] { pauseCapture(); },
        [this, &snapshot, compareNamed] { return captureSettingsSnapshot(snapshot, true, compareNamed); },
        [this] { resumeCapture(); });
}

juce::Result AudioEngine::captureSettingsSnapshot(mic_daw::SettingsSnapshot& snapshot, bool blocking, bool compareNamed)
{
    auto candidate = snapshot; auto& values = candidate.properties;
    const auto names = values.getAllKeys();
    for (const auto& name : names) if (name.startsWith("pluginSlot") || name.startsWith("pluginRack")
        || name == "pluginPath" || name == "pluginState" || name == "pluginIdentifier" || name == "pluginBypassed" || name == "pluginActive") values.remove(juce::StringRef(name));
    values.set("inputDevice", inputDevice); values.set("inputBackend", inputBackend);
    values.set("inputGainDb", juce::String(inputGain.decibels(), 6));
    values.set("dspSampleRate", juce::String(dspSampleRate));
    values.set("inputBufferSize", juce::String(inputBufferSize)); values.set("inputChannelMode", juce::String(inputChannelMode.load()));
    values.set("bridgeEnabled", bridgeEnabled ? "1" : "0"); values.set("autoRecover", autoRecover ? "1" : "0");
    const auto& first = routes[0].config;
    values.set("outputDevice", first.device); values.set("outputBackend", first.backend);
    values.set("outputBufferSize", juce::String(first.bufferSize)); values.set("outputChannelSelection", juce::String(first.channelSelection));
    values.set("fifoTargetMs", juce::String(first.fifoMs)); values.set("mainOutputEnabled", first.enabled ? "1" : "0");
    // Older startup readers ignore rackVersion. A count above their eight-slot
    // limit makes them refuse overwrite. Version 2 reads actual counts only
    // from routingGraph; 16 is a downgrade protection marker, not a rack.
    values.set("pluginRackVersion", "2"); values.set("pluginRackCount", "16");
    values.set("secondaryOutputEnabled", "0"); values.set("secondaryOutputBackend", "wasapi-low-latency");
    values.set("secondaryOutputDevice", ""); values.set("secondaryOutputBufferSize", "0");
    values.set("secondaryOutputChannelSelection", "0"); values.set("secondaryOutputFifoMs", "20");
    mic_daw::RoutingGraph graph; graph.selectedChainId = selectedChainId;
    try
    {
        for (auto& chain : chains)
        {
            mic_daw::RoutingChainPreset saved {chain->id, chain->name, {}};
            const auto result = captureSlots(*chain, saved.preset, blocking, compareNamed); if (result.failed()) return result;
            graph.chains.push_back(std::move(saved));
        }
        for (std::size_t i = 0; i < routes.size(); ++i) graph.routes[i] = routes[i].config;
        const auto checked = mic_daw::validateRoutingGraph(graph); if (checked.failed()) return checked;
        values.set("routingGraph", mic_daw::encodeRoutingGraph(graph)); mic_daw::stripRetiredSettings(values);
        const auto valid = mic_daw::SettingsSnapshotCodec::validate(candidate); if (valid.failed()) return valid;
    }
    catch (...) { return juce::Result::fail("Settings capture failed; existing settings retained."); }
    snapshot = std::move(candidate); return juce::Result::ok();
}
juce::Result AudioEngine::applySettingsSnapshot(const mic_daw::SettingsSnapshot& snapshot, const std::function<juce::Result()>& beforeCommit,
    const std::function<juce::Result()>& beforePublish, const RestoreFeedback& feedback)
{
    return stageAndApplyRouting(snapshot, beforeCommit, beforePublish, {}, feedback);
}

juce::Result AudioEngine::stageAndApplyRouting(const mic_daw::SettingsSnapshot& snapshot,
    const std::function<juce::Result()>& beforeCommit, const std::function<juce::Result()>& beforePublish,
    const std::function<void()>& onPreload, const RestoreFeedback& feedback)
{
    RestoreTracker tracker { feedback };
    std::vector<PendingStartupSlots> remaining;
    PluginScanCache scanCache; // Descriptions live for one restore. Each slot gets its own instance.
    bool commitPaused = false;
    auto publication = juce::Result::ok();
    const auto result = mic_daw::stageRoutingSettings<Chain>(snapshot,
        [&](const mic_daw::RoutingChainPreset& source, std::unique_ptr<Chain>& chain, const mic_daw::DecodedSettingsSnapshot& decoded)
        {
            const juce::ScopedValueSetter<int> stagedRate(stagingDspRate, decoded.dspSampleRate);
            if (tracker.total < 0)
            {
                tracker.total = 0;
                for (const auto& item : decoded.graph.chains) tracker.total += static_cast<int>(item.preset.slots.size());
            }
            chain = std::make_unique<Chain>(); chain->id = source.id; chain->name = source.name;
            PendingStartupSlots pending { chain.get(), decoded.graph.hasEnabledOutputFor(source.id), {}, {} };
            const auto result = stageSlots(source.preset, chain->slots, true, &scanCache, 0,
                onPreload && decoded.bridgeEnabled ? &pending : nullptr, &tracker);
            if (result.failed()) return result;
            if (!pending.indices.empty()) remaining.push_back(std::move(pending));
            if (preparedBlock > 0) chain->buffer.setSize(2, preparedBlock);
            return juce::Result::ok();
        }, [&]
        {
            // Keep the old render owner drained across checkpoint and publication.
            // The caller's checkpoint uses captureSettingsSnapshot(..., true).
            tracker.phase(onPreload ? "Preparing audio devices..." : "Saving current settings...");
            pauseCapture(); commitPaused = true;
            return beforeCommit ? beforeCommit() : juce::Result::ok();
        },
        [&](mic_daw::DecodedSettingsSnapshot& decoded, std::vector<std::unique_ptr<Chain>>& staged)
        {
    const auto oldRun = bridgeEnabled;
    tracker.phase("Applying audio configuration...");
    setBridgeEnabled(false);
    publication = beforePublish ? beforePublish() : juce::Result::ok();
    if (publication.failed()) { setBridgeEnabled(oldRun); return; }
    // Final validation above is the handoff point: no more old-device or file
    // work may occur before the graph swap. Retired FX remain alive until return.
    dspSampleRate = decoded.dspSampleRate;
    preparedRate = 0; preparedBlock = 0;
    chains.swap(staged); selectedChainId = decoded.graph.selectedChainId;
    inputDevice = decoded.inputDevice; inputBackend = decoded.inputBackend; inputBufferSize = decoded.inputBufferSize;
    inputChannelMode.store(decoded.inputChannelMode); autoRecover = decoded.autoRecover;
    inputGain.setDecibels(decoded.inputGainDb);
    for (std::size_t r = 0; r < routes.size(); ++r)
    {
        auto& route = routes[r]; route.config = decoded.graph.routes[r]; route.enabled.store(route.config.enabled);
        route.gain.setDecibels(route.config.gainDb);
        route.fifoMs.store(route.config.fifoMs); route.channels.clear(); route.transport.invalidate();
        for (std::size_t c = 0; c < chains.size(); ++c) if (chains[c]->id == route.config.chainId) route.chain.store(static_cast<int>(c));
    }
    // staged plugins are prepared for the current input format; the next open
    // re-prepares only if the actual capture format differs.
    reconcileSessions(); setBridgeEnabled(decoded.bridgeEnabled); notifyStateChanged();
    tracker.phase("Finishing audio setup...");
        });
    if (commitPaused) resumeCapture();
    if (result.failed() || publication.failed()) return result.failed() ? result : publication;
    if (remaining.empty())
    {
        if (feedback) feedback("Effects ready", tracker.completed, tracker.total);
        return juce::Result::ok();
    }
    // All routes are configured; only slots that cannot process audio are pending.
    // The startup UI stays read-only until every preload returns.
    try
    {
        onPreload();
        for (const auto& pending : remaining)
        {
            const auto loaded = preloadStartupSlots(pending, scanCache, &tracker);
            if (loaded.failed()) { setBridgeEnabled(false); return loaded; }
        }
    }
    catch (...) { setBridgeEnabled(false); return juce::Result::fail("Could not preload the remaining FX chains."); }
    if (feedback) feedback("Effects ready", tracker.completed, tracker.total);
    return juce::Result::ok();
}

juce::Result AudioEngine::preloadStartupSlots(const PendingStartupSlots& pending, PluginScanCache& cache, RestoreTracker* tracker)
{
    auto& callbackLock = sessions[0]->manager.getAudioCallbackLock();
    int block = 0;
    {
        const juce::ScopedLock lock(callbackLock);
        block = preparedBlock > 0 ? preparedBlock : kFallbackBlockSize;
    }
    std::vector<std::unique_ptr<PluginSlot>> loaded;
    const auto result = stageSlots(pending.preset, loaded, true, &cache, block, nullptr, tracker);
    if (result.failed()) return result;
    for (int attempt = 0; attempt < 2; ++attempt)
    {
        {
            // The capture manager also holds this lock during driver format changes.
            // Only swap pointers here. Loading and destruction stay off the callback.
            const juce::ScopedLock lock(callbackLock);
            const auto current = preparedBlock > 0 ? preparedBlock : kFallbackBlockSize;
            if (block == current)
            {
                for (std::size_t i = 0; i < pending.indices.size(); ++i)
                    pending.chain->slots[pending.indices[i]].swap(loaded[i]);
                return juce::Result::ok();
            }
            block = current;
        }
        if (attempt == 0)
            for (auto& slot : loaded)
            {
                slot->runtime.prepare(dspSampleRate, block);
                if (slot->runtime.hasLifecycleFault() || (slot->runtime.hasPlugin() && !slot->runtime.hasExpectedLayout()))
                    return juce::Result::fail("Could not prepare a preloaded effect for the new capture format.");
            }
    }
    return juce::Result::fail("The capture format kept changing during FX preload. Restart to retry.");
}
std::uint64_t AudioEngine::getCurrentPluginStateRevision() const noexcept
{
    std::uint64_t revision = 0;
    for (const auto& chain : chains) for (const auto& slot : chain->slots)
        revision += slot->runtime.getStateRevision();
    return revision;
}
juce::Result AudioEngine::restoreSettings(juce::PropertiesFile& settings, const std::function<void()>& onPreload, const RestoreFeedback& feedback)
{
    if (settings.getAllProperties().size() == 0)
    {
        if (feedback) feedback("Opening audio devices...", 0, 0);
        inputDevice = getDefaultInputDevice();
        routes[0].config.device = findPreferredCableOutput();
        setBridgeEnabled(true);
        return juce::Result::ok();
    }
    mic_daw::SettingsSnapshot snapshot {settings.getAllProperties()};
    const auto started = nowMs();
    auto staged = started;
    std::optional<std::int64_t> preloadStarted;
    const auto result = stageAndApplyRouting(snapshot, [&]
    {
        staged = nowMs();
        return juce::Result::ok();
    }, {}, [&]
    {
        preloadStarted = nowMs();
        if (onPreload) onPreload();
    }, feedback);
    const auto finished = nowMs();
    if (result.failed()) addLog("Settings restore failed: " + result.getErrorMessage());
    else addLog("Startup restore | graph and FX " + juce::String(staged - started)
                + " ms | apply graph and devices " + juce::String(preloadStarted.value_or(finished) - staged) + " ms"
                + (preloadStarted ? " | remaining FX " + juce::String(finished - *preloadStarted) + " ms" : juce::String()));
    return result;
}
juce::Result AudioEngine::saveSettings(juce::PropertiesFile& settings, bool blocking)
{
    mic_daw::SettingsSnapshot snapshot {settings.getAllProperties()};
    const auto captured = captureSettingsSnapshot(snapshot, blocking); if (captured.failed()) return captured;
    return mic_daw::SettingsSnapshotCodec::applyToProperties(snapshot, settings);
}
AudioEngine::MeterSnapshot AudioEngine::getMeterSnapshot() const noexcept
{
    MeterSnapshot result; result.inputPeak = inputPeak.take(); result.inputRms = inputRms.load();
    result.outputPeak = getRoutePeak(0); result.outputRms = getRouteRms(0);
    const auto& transport = routes[0].transport;
    if (routes[0].session.load() != 0)
    {
        result.ringFrames = transport.queued(); result.ringTargetFrames = transport.target();
        result.driftCorrectionPpm = transport.correctionPpm(); result.underruns = transport.underrunCount();
        result.overruns = transport.overflowCount(); result.hardResyncs = transport.resyncCount();
    }
    for (auto& slot : selectedSlots()) result.pluginLatencySamples += slot->runtime.getEffectiveLatencySamples();
    return result;
}
mic_daw::ProcessingTiming::Snapshot AudioEngine::getProcessingTiming() const noexcept { return processingTiming.snapshot(); }
juce::StringArray AudioEngine::getRecentLog() const { const juce::ScopedLock lock(logLock); return recentLog; }
void AudioEngine::addLog(const juce::String& line)
{
    const juce::ScopedLock lock(logLock); recentLog.add(juce::Time::getCurrentTime().formatted("%H:%M:%S") + "  " + line);
    while (recentLog.size() > 100) recentLog.remove(0);
}
void AudioEngine::notifyStateChanged() { pluginChangeRevision.fetch_add(1, std::memory_order_release); sendChangeMessage(); }
bool AudioEngine::isDuplexAsio() const noexcept { return routes[0].session.load() == 0; }
double AudioEngine::getEffectiveFifoTargetMs() const noexcept
{
    if (isDuplexAsio()) return 0;
    const auto rate = static_cast<double>(dspSampleRate);
    return rate > 0 ? routes[0].transport.target() * 1000.0 / rate : routes[0].config.fifoMs;
}
mic_daw::TransportCounters AudioEngine::transportCounters(bool& available) const
{
    const auto& r = routes[static_cast<std::size_t>(observedRoute)];
    mic_daw::TransportCounters result {r.transport.underrunCount(), r.transport.overflowCount(), r.transport.resyncCount(), 0};
    available = true;
    const auto read = [&](int index)
    {
        const auto* d = sessions[static_cast<std::size_t>(index)]->manager.getCurrentAudioDevice();
        const auto count = d ? d->getXRunCount() : -1;
        if (count < 0) available = false; else result.deviceXruns += static_cast<std::uint64_t>(count);
    };
    read(0); const auto s = r.session.load(); if (s > 0) read(s);
    return result;
}
juce::Result AudioEngine::startLatencyObservation(int index)
{
    if (!juce::isPositiveAndBelow(index, kMaxOutputRoutes) || !sourceReady() || getRouteSnapshot(index).state != EndpointState::running)
        return juce::Result::fail("Start the input and selected output before observing stability.");
    observedRoute = index; minimumFifoFrames.store(131072);
    const auto snapshot = getRouteSnapshot(index); auto& r = routes[static_cast<std::size_t>(index)];
    latencyObservation.start(nowMs(), audioConfigurationRevision.load(), getPluginChangeRevision(),
        { r.session.load() == 0, r.config.fifoMs, static_cast<double>(dspSampleRate), snapshot.sampleRate, preparedBlock, snapshot.bufferSize });
    sendChangeMessage(); return juce::Result::ok();
}
void AudioEngine::updateLatencyObservation()
{
    latencyObservation.observeRevisions(audioConfigurationRevision.load(), getPluginChangeRevision());
    if (!latencyObservation.isObserving()) return;
    mic_daw::LatencyObservation::Sample sample; sample.counters = transportCounters(sample.driverXrunsAvailable);
    sample.capturedInputFrames = capturedInputFrames.load(); sample.minimumFifoFrames = minimumFifoFrames.load(); sample.ringCapacity = 131072;
    if (latencyObservation.advance(nowMs(), audioConfigurationRevision.load(), getPluginChangeRevision(), sample)) minimumFifoFrames.store(131072);
}
AudioEngine::LatencySnapshot AudioEngine::getLatencySnapshot() const
{
    LatencySnapshot result;
    static_cast<mic_daw::LatencyObservation::Snapshot&>(result) = latencyObservation.snapshot(audioConfigurationRevision.load(), getPluginChangeRevision());
    const auto& r = routes[static_cast<std::size_t>(observedRoute)];
    result.duplexAsio = r.session.load() == 0;
    const auto rate = static_cast<double>(dspSampleRate);
    result.effectiveFifoMs = result.duplexAsio ? 0 : rate > 0 ? r.transport.target() * 1000.0 / rate : r.config.fifoMs;
    using Detail = mic_daw::LatencyObservation::Detail;
    switch (result.status)
    {
        case Detail::idle: result.detail = "Observe this output before applying a buffer recommendation."; break;
        case Detail::warmingUp: result.detail = "Warming up for 3 seconds, then observing for 30 seconds."; break;
        case Detail::collecting: result.detail = "Observing selected output transport faults and FIFO headroom..."; break;
        case Detail::conditionsChanged: result.detail = "Audio configuration changed. Start a new observation."; break;
        case Detail::noUsableAudio: result.detail = "No usable audio completed this route. Check the input channel and observe again."; break;
        case Detail::staleFx: result.detail = "Later FX activity made the suggestion stale. Observe again."; break;
        case Detail::complete:
            result.detail = result.duplexAsio ? "Shared ASIO bypasses FIFO; driver and FX latency remain. Review reported faults."
                : "Observation complete. A buffer suggestion is an untested next trial; observe again after applying.";
            break;
    }
    if (result.complete && !result.driverXrunsAvailable) result.detail += " Driver underrun reporting is unavailable for an endpoint.";
    return result;
}
juce::Result AudioEngine::applyLatencyRecommendation()
{
    const auto current = getLatencySnapshot();
    if (!current.valid || !current.complete || current.recommendedFifoMs == 0) return juce::Result::fail("No current FIFO recommendation.");
    auto config = getOutputRoute(observedRoute); config.fifoMs = current.recommendedFifoMs; return setOutputRoute(observedRoute, config);
}

void AudioEngine::setOutputDevice(const juce::String& value) { auto c=getOutputRoute(0); c.device=value; const auto result=setOutputRoute(0,c); if(result.failed()) addLog(result.getErrorMessage()); }
const juce::String& AudioEngine::getDesiredOutputDevice() const noexcept { return routes[0].config.device; }
const juce::String& AudioEngine::getOutputBackend() const noexcept { return routes[0].config.backend; }
juce::Result AudioEngine::setOutputBackend(const juce::String& value) { auto c=getOutputRoute(0); c.backend=value; c.bufferSize=0; c.device.clear(); return setOutputRoute(0,c); }
int AudioEngine::getOutputBufferSize() const noexcept { return routes[0].config.bufferSize; }
juce::Result AudioEngine::setOutputBufferSize(int value) { auto c=getOutputRoute(0); c.bufferSize=value; return setOutputRoute(0,c); }
int AudioEngine::getFifoTargetMs() const noexcept { return routes[0].config.fifoMs; }
juce::Result AudioEngine::setFifoTargetMs(int value) { auto c=getOutputRoute(0); c.fifoMs=value; return setOutputRoute(0,c); }
int AudioEngine::getOutputChannelSelection() const noexcept { return routes[0].config.channelSelection; }
juce::Result AudioEngine::setOutputChannelSelection(int value) { auto c=getOutputRoute(0); c.channelSelection=value; return setOutputRoute(0,c); }
bool AudioEngine::getMainOutputEnabled() const noexcept { return routes[0].config.enabled; }
void AudioEngine::setMainOutputEnabled(bool value) { auto c=getOutputRoute(0); c.enabled=value; static_cast<void>(setOutputRoute(0,c)); }
bool AudioEngine::getSecondaryOutputEnabled() const noexcept { return routes[1].config.enabled; }
juce::Result AudioEngine::setSecondaryOutputEnabled(bool value) { auto c=getOutputRoute(1); c.enabled=value; return setOutputRoute(1,c); }
juce::String AudioEngine::getSecondaryOutputBackend() const { return routes[1].config.backend; }
juce::Result AudioEngine::setSecondaryOutputBackend(const juce::String& value) { auto c=getOutputRoute(1); c.backend=value; c.bufferSize=0; c.device.clear(); return setOutputRoute(1,c); }
juce::String AudioEngine::getDesiredSecondaryOutputDevice() const { return routes[1].config.device; }
juce::Result AudioEngine::setSecondaryOutputDevice(const juce::String& value) { auto c=getOutputRoute(1); c.device=value; return setOutputRoute(1,c); }
int AudioEngine::getSecondaryOutputChannelSelection() const noexcept { return routes[1].config.channelSelection; }
juce::Result AudioEngine::setSecondaryOutputChannelSelection(int value) { auto c=getOutputRoute(1); c.channelSelection=value; return setOutputRoute(1,c); }
int AudioEngine::getSecondaryOutputBufferSize() const noexcept { return routes[1].config.bufferSize; }
juce::Result AudioEngine::setSecondaryOutputBufferSize(int value) { auto c=getOutputRoute(1); c.bufferSize=value; return setOutputRoute(1,c); }
int AudioEngine::getSecondaryOutputFifoMs() const noexcept { return routes[1].config.fifoMs; }
juce::Result AudioEngine::setSecondaryOutputFifoMs(int value) { auto c=getOutputRoute(1); c.fifoMs=value; return setOutputRoute(1,c); }
