#pragma once
#include "AudioEngine.h"
#include <iostream>
#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <juce_audio_devices/native/asio/iasiodrv.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
namespace juce { extern HWND juce_messageWindowHandle; } // pinned JUCE's ASIO init window
#endif

// Opt-in only. Default CTest never opens hardware or enters this path.
// No settings, presets, FX or recordings; outputs stay silent even when open.
struct AsioRouteProbe
{
    static inline std::atomic<std::uint64_t> nativeCallbacks {0};
    static inline std::atomic<IASIO*> nativeDriver {nullptr};
    static inline ASIOBufferInfo nativeBuffers[4] {};
    static inline int nativeCount = 0;
    static inline int nativeFrames = 0;
    static inline int nativeBytes[4] {};
    static inline bool nativeOutputReady = false;
    static void nativeSwitch(long index, ASIOBool)
    {
        auto* driver = nativeDriver.load(std::memory_order_acquire);
        if (!driver || index < 0 || index > 1) return;
        for (int channel = 0; channel < nativeCount; ++channel)
            if (!nativeBuffers[channel].isInput && nativeBuffers[channel].buffers[index])
                std::memset(nativeBuffers[channel].buffers[index], 0, static_cast<std::size_t>(nativeFrames * nativeBytes[channel]));
        nativeCallbacks.fetch_add(1);
        if (nativeOutputReady) driver->outputReady();
    }
    static void nativeRateChanged(ASIOSampleRate) {}
    static long nativeMessage(long selector, long value, void*, double*)
    {
        if (selector == kAsioEngineVersion) return 2;
        if (selector == kAsioSelectorSupported) return value == kAsioEngineVersion ? 1 : 0;
        return 0;
    }
    static bool runNativeOutput(IASIO& driver, bool duplex, const std::function<void(const juce::String&)>& write)
    {
        long inputs = 0, outputs = 0, minimum = 0, maximum = 0, preferred = 0, granularity = 0;
        if (driver.getChannels(&inputs, &outputs) != ASE_OK || outputs < 2 || (duplex && inputs < 2)
            || driver.getBufferSize(&minimum, &maximum, &preferred, &granularity) != ASE_OK
            || preferred <= 0 || preferred > 32768) { write("NATIVE invalid channels/buffer"); return false; }
        nativeFrames = static_cast<int>(preferred); nativeCallbacks.store(0);
        nativeCount = duplex ? 4 : 2;
        nativeOutputReady = driver.outputReady() == ASE_OK;
        for (int channel = 0; channel < nativeCount; ++channel)
        {
            const bool isInput = duplex && channel < 2;
            ASIOChannelInfo info {}; info.channel = channel % 2; info.isInput = isInput ? 1 : 0;
            if (driver.getChannelInfo(&info) != ASE_OK) return false;
            switch (info.type)
            {
                case ASIOSTInt16LSB: case ASIOSTInt16MSB: nativeBytes[channel] = 2; break;
                case ASIOSTInt24LSB: case ASIOSTInt24MSB: nativeBytes[channel] = 3; break;
                case ASIOSTInt32LSB: case ASIOSTInt32MSB: case ASIOSTFloat32LSB: case ASIOSTFloat32MSB:
                case ASIOSTInt32LSB16: case ASIOSTInt32LSB18: case ASIOSTInt32LSB20: case ASIOSTInt32LSB24:
                case ASIOSTInt32MSB16: case ASIOSTInt32MSB18: case ASIOSTInt32MSB20: case ASIOSTInt32MSB24:
                    nativeBytes[channel] = 4; break;
                case ASIOSTFloat64LSB: case ASIOSTFloat64MSB: nativeBytes[channel] = 8; break;
                default: write("NATIVE unsupported sample format"); return false;
            }
            nativeBuffers[channel] = {}; nativeBuffers[channel].channelNum = channel % 2;
            nativeBuffers[channel].isInput = isInput ? 1 : 0;
        }
        ASIOCallbacks callbacks {nativeSwitch,nativeRateChanged,nativeMessage,nullptr};
        write("NATIVE createBuffers begin | current rate unchanged | " + juce::String(duplex ? "duplex" : "output only") + " | " + juce::String(preferred) + " frames");
        const auto created = driver.createBuffers(nativeBuffers, nativeCount, preferred, &callbacks);
        write("NATIVE createBuffers end result=" + juce::String::toHexString(static_cast<int>(created)));
        if (created != ASE_OK) return false;
        for (int channel = 0; channel < nativeCount; ++channel) for (int index = 0; index < 2; ++index)
            if (!nativeBuffers[channel].isInput && nativeBuffers[channel].buffers[index])
                std::memset(nativeBuffers[channel].buffers[index], 0, static_cast<std::size_t>(nativeFrames * nativeBytes[channel]));
        nativeDriver.store(&driver, std::memory_order_release);
        write("NATIVE start begin"); const auto started = driver.start();
        write("NATIVE start end result=" + juce::String::toHexString(static_cast<int>(started)));
        bool advancing = true;
        for (int tick = 0; tick < 8; ++tick)
        {
            const auto before = nativeCallbacks.load();
            juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
            advancing = advancing && nativeCallbacks.load() > before;
        }
        write("NATIVE callbacks=" + juce::String(nativeCallbacks.load()) + " continuously advancing=" + juce::String(advancing ? 1 : 0));
        write("NATIVE stop begin"); const auto stopped = driver.stop();
        write("NATIVE stop end result=" + juce::String::toHexString(static_cast<int>(stopped)));
        nativeDriver.store(nullptr, std::memory_order_release);
        write("NATIVE dispose begin"); const auto disposed = driver.disposeBuffers();
        write("NATIVE dispose end result=" + juce::String::toHexString(static_cast<int>(disposed)));
        return started == ASE_OK && advancing && stopped == ASE_OK && disposed == ASE_OK;
    }
    struct TraceLogger final : juce::Logger
    {
        explicit TraceLogger(std::function<void(const juce::String&)> sinkIn)
            : sink(std::move(sinkIn)), previous(juce::Logger::getCurrentLogger())
        { juce::Logger::setCurrentLogger(this); }
        ~TraceLogger() override { juce::Logger::setCurrentLogger(previous); }
        void logMessage(const juce::String& message) override { sink("JUCE " + message); }
        std::function<void(const juce::String&)> sink;
        juce::Logger* previous = nullptr;
    };
    static int run(int argc, char** argv)
    {
        // Windows narrow main arguments use the active code page, not UTF-8.
        // Read the native command line so localized endpoint names stay exact.
        juce::StringArray arguments;
#if JUCE_WINDOWS
        int wideCount = 0;
        if (auto** wide = CommandLineToArgvW(GetCommandLineW(), &wideCount))
        {
            arguments = juce::StringArray(wide, wideCount);
            LocalFree(wide);
        }
#else
        arguments = juce::StringArray(argv, argc);
#endif
        juce::ignoreUnused(argv);
        if (arguments.size() != argc || argc < 2) return 2;
        const auto mode = arguments[1];
        if (mode == "--asio-list")
        {
            AudioEngine engine;
            if (engine.setInputBackend("asio").failed()) return 2;
            for (const auto& name : engine.getInputDevices()) std::cout << name << '\n';
            return 0;
        }
        const bool simulated = mode == "--asio-probe-simulated-hang";
        if ((!simulated && argc != 7) || (simulated && argc != 3)) return 2;
        const juce::File traceFile(arguments[simulated ? 2 : 6]);
        if (traceFile.exists()) return 3; // retain every previous trace
        juce::FileOutputStream trace(traceFile);
        if (!trace.openedOk()) return 3;
        juce::CriticalSection traceLock;
        const auto write = [&](const juce::String& line)
        {
            const juce::ScopedLock lock(traceLock);
            trace.writeText(line + "\n", false, false, nullptr); trace.flush();
            std::cout << line << std::endl;
        };
        TraceLogger logger(write); // outlives the engine, restores any old logger
        write("PROBE begin | explicit devices only | no settings, FX, recordings or audible output");
        if (simulated)
        {
            juce::Logger::writeToLog("synthetic logger marker");
            write("SIMULATED vendor-call begin"); juce::Thread::sleep(60000); return 0;
        }
        const auto input = arguments[2], monitor = arguments[3], backend = arguments[4], output = arguments[5];
        if (mode == "--asio-activation-probe" || mode == "--asio-current-rate-probe")
        {
            const auto clsidText = juce::WindowsRegistry::getValue("HKEY_LOCAL_MACHINE\\SOFTWARE\\ASIO\\" + input + "\\CLSID");
            CLSID clsid {};
            if (FAILED(CLSIDFromString(clsidText.toWideCharPointer(), &clsid))) { write("INVALID registered ASIO class"); return 2; }
            const auto apartment = CoInitialize(nullptr);
            write("COM initialize HRESULT=" + juce::String::toHexString(static_cast<int>(apartment)));
            IMMDeviceEnumerator* enumerator = nullptr;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                           __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator))))
            {
                IMMDevice* endpoint = nullptr;
                if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &endpoint)))
                {
                    IPropertyStore* properties = nullptr;
                    if (SUCCEEDED(endpoint->OpenPropertyStore(STGM_READ, &properties)))
                    {
                        const PROPERTYKEY friendlyName {{0xa45c254e,0xdf1c,0x4efd,{0x80,0x20,0x67,0xd1,0x46,0xa8,0x50,0xe0}},14};
                        PROPVARIANT value {};
                        if (SUCCEEDED(properties->GetValue(friendlyName, &value)) && value.vt == VT_LPWSTR)
                            write("Windows default console output: " + juce::String(value.pwszVal));
                        PropVariantClear(&value); properties->Release();
                    }
                    endpoint->Release();
                }
                enumerator->Release();
            }
            IUnknown* object = nullptr;
            write("STEP ASIO CoCreateInstance begin");
            const auto result = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, clsid, reinterpret_cast<void**>(&object));
            write("STEP ASIO CoCreateInstance end HRESULT=" + juce::String::toHexString(static_cast<int>(result)));
            bool initialized = false;
            if (object)
            {
                auto* driver = static_cast<IASIO*>(object);
                write("ASIO system window valid=" + juce::String(IsWindow(juce::juce_messageWindowHandle) ? 1 : 0));
                auto** vtable = *reinterpret_cast<void***>(driver);
                HMODULE module = nullptr;
                if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                      reinterpret_cast<LPCWSTR>(vtable[3]), &module))
                    write("ASIO init RVA=" + juce::String::toHexString(reinterpret_cast<juce::uint64>(vtable[3]) - reinterpret_cast<juce::uint64>(module)));
                write("STEP ASIO init begin"); SetLastError(ERROR_SUCCESS);
                initialized = driver->init(juce::juce_messageWindowHandle) > 0;
                const auto lastError = GetLastError();
                write("STEP ASIO init end initialized=" + juce::String(initialized ? 1 : 0));
                write("ASIO init thread LastError=" + juce::String(lastError)); // clue only, not an ASIO error contract
                char message[512] {}; driver->getErrorMessage(message); message[511] = 0;
                write("ASIO error: " + juce::String::fromUTF8(message));
                if (initialized)
                {
                    char name[512] {}; driver->getDriverName(name);
                    ASIOSampleRate current = 0; const auto rateResult = driver->getSampleRate(&current);
                    write("ASIO current rate=" + juce::String(current) + " result=" + juce::String::toHexString(static_cast<int>(rateResult)));
                    if (mode == "--asio-current-rate-probe") initialized = runNativeOutput(*driver, monitor != "-", write);
                    else for (const double rate : {44100.0,48000.0,88200.0,96000.0,176400.0,192000.0})
                            write("ASIO can rate=" + juce::String(rate) + " result=" + juce::String::toHexString(static_cast<int>(driver->canSampleRate(rate))));
                }
                write("STEP ASIO Release begin"); object->Release(); write("STEP ASIO Release end");
            }
            if (SUCCEEDED(apartment)) CoUninitialize();
            return result == S_OK && initialized ? 0 : 4;
        }
        AudioEngine engine; // destroyed before trace
        engine.deviceLifecycleTrace = write;
        engine.setAutoRecover(false);
        if (engine.setInputBackend("asio").failed() || !engine.getInputDevices().contains(input))
        { write("INVALID input ASIO driver"); return 2; }
        engine.setInputDevice(input);
        const bool duplex = monitor != "-";
        if (duplex)
        {
            if (monitor != input) { write("INVALID monitor must use the input driver"); return 2; }
            auto config = engine.getOutputRoute(0); config.backend = "asio"; config.device = input; config.enabled = false;
            const auto result = engine.setOutputRoute(0, config);
            if (result.failed()) { write("INVALID monitor: " + result.getErrorMessage()); return 2; }
        }
        write("STEP input-start begin"); engine.setBridgeEnabled(true); write("STEP input-start end");
        juce::MessageManager::getInstance()->runDispatchLoopUntil(350);
        const auto inputBefore = engine.capturedInputFrames.load();
        write("INPUT frames=" + juce::String(inputBefore));
        if (engine.getInputSnapshot().state != AudioEngine::EndpointState::running || inputBefore == 0)
        { write("FAIL input did not become healthy: " + engine.getInputSnapshot().detail); engine.setBridgeEnabled(false); return 4; }
        const int routeIndex = duplex ? 1 : 0;
        std::int64_t outputCallbackBefore = 0;
        if (backend != "none")
        {
            auto config = engine.getOutputRoute(routeIndex); config.backend = backend; config.enabled = false;
            auto result = engine.setOutputRoute(routeIndex, config);
            if (result.failed() || !engine.getRouteDevices(routeIndex).contains(output))
            {
                write("INVALID output device/backend: " + output);
                for (const auto& name : engine.getRouteDevices(routeIndex)) write("AVAILABLE output: " + name);
                engine.setBridgeEnabled(false); return 2;
            }
            config.device = output;
            write("STEP additional-output-select begin");
            result = engine.setOutputRoute(routeIndex, config);
            write("STEP additional-output-select end | " + (result.wasOk() ? juce::String("ok") : result.getErrorMessage()));
            const auto session = engine.routes[static_cast<std::size_t>(routeIndex)].session.load();
            if (session >= 0) outputCallbackBefore = engine.sessions[static_cast<std::size_t>(session)]->lastCallback.load();
        }
        bool continuousInput = true, continuousOutput = true;
        auto previousFrames = engine.capturedInputFrames.load();
        auto previousOutputCallback = outputCallbackBefore;
        for (int n = 0; n < 8; ++n)
        {
            juce::MessageManager::getInstance()->runDispatchLoopUntil(250);
            const auto frames = engine.capturedInputFrames.load();
            continuousInput = continuousInput && frames > previousFrames;
            previousFrames = frames;
            const auto outputSession = engine.routes[static_cast<std::size_t>(routeIndex)].session.load();
            if (backend != "none")
            {
                const auto callback = outputSession >= 0 ? engine.sessions[static_cast<std::size_t>(outputSession)]->lastCallback.load() : 0;
                continuousOutput = continuousOutput && callback > previousOutputCallback;
                previousOutputCallback = callback;
            }
            write("OBSERVE inputFrames=" + juce::String(frames));
        }
        const auto inputHealthy = engine.getInputSnapshot().state == AudioEngine::EndpointState::running
            && engine.capturedInputFrames.load() > inputBefore && continuousInput;
        const auto session = engine.routes[static_cast<std::size_t>(routeIndex)].session.load();
        const auto outputCallbackAfter = session >= 0 ? engine.sessions[static_cast<std::size_t>(session)]->lastCallback.load() : 0;
        const auto outputHealthy = backend == "none" || (engine.getRouteSnapshot(routeIndex).state == AudioEngine::EndpointState::running
            && outputCallbackAfter > outputCallbackBefore && continuousOutput);
        write("OUTPUT callback time before=" + juce::String(outputCallbackBefore) + " after=" + juce::String(outputCallbackAfter));
        if (backend != "none") write("OUTPUT detail: " + engine.getRouteSnapshot(routeIndex).detail);
        write("HEALTH input=" + juce::String(inputHealthy ? 1 : 0) + " output=" + juce::String(outputHealthy ? 1 : 0));
        write("STEP stop-all begin"); engine.setBridgeEnabled(false); write("STEP stop-all end");
        write(inputHealthy && outputHealthy ? "PROBE PASS" : "PROBE FAIL");
        return inputHealthy && outputHealthy ? 0 : 4;
    }
};
