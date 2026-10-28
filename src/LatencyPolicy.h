#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace mic_daw
{
inline constexpr int defaultFifoTargetMs = 60;
inline constexpr int minFifoTargetMs = 5;
inline constexpr int maxFifoTargetMs = 200;
inline constexpr int maxDeviceBufferSize = 32768;
inline constexpr int latencyObservationSeconds = 30;
inline constexpr int latencyWarmupSeconds = 3;

enum class ObservationChange { none, fxActivity, routeChanged };

// Plugin notifications can be continuous (e.g. processor-driven parameters).
// They limit recommendation confidence, but must not abort transport monitoring.
// Audio lifecycle changes still invalidate the transport baseline itself.
inline ObservationChange classifyObservationChange(std::uint64_t initialAudio,
    std::uint64_t currentAudio, std::uint64_t initialFx, std::uint64_t currentFx) noexcept
{
    if (initialAudio != currentAudio)
        return ObservationChange::routeChanged;
    return initialFx != currentFx ? ObservationChange::fxActivity : ObservationChange::none;
}

inline bool isValidAudioBackend(std::string_view backend) noexcept
{
    return backend == "wasapi" || backend == "wasapi-low-latency" || backend == "asio";
}

inline bool isValidFifoTargetMs(int milliseconds) noexcept
{
    return milliseconds >= minFifoTargetMs && milliseconds <= maxFifoTargetMs;
}

inline bool isValidDeviceBufferSize(int samples) noexcept
{
    return samples >= 0 && samples <= maxDeviceBufferSize;
}

// ASIO's driver panel owns its buffer. Never replay a saved host request on
// startup/recovery; zero asks JUCE for the driver's current preferred size.
inline int deviceBufferRequest(std::string_view backend, int requested) noexcept
{
    return backend == "asio" ? 0 : requested;
}

// Keep the legacy lower bound, reserve three quarters of the ring for bursts,
// and bound floating-point input before converting to an integer.
inline std::size_t fifoTargetFrames(double sampleRate, int milliseconds,
                                    std::size_t capacity, int inputBlock = 0,
                                    int outputBlock = 0, double outputRate = 0.0) noexcept
{
    if (!std::isfinite(sampleRate) || sampleRate <= 0.0 || capacity < 8)
        return 0;
    const auto maximum = capacity / 4;
    const auto outputDemand = std::isfinite(outputRate) && outputRate > 0.0 && outputBlock > 0
        ? std::ceil(outputBlock * sampleRate / outputRate * 1.001) + 2.0 : 0.0;
    const auto minimum = std::min(static_cast<double>(maximum), std::max({ 256.0,
        2.0 * std::max(0, inputBlock), 2.0 * outputDemand }));
    const auto duration = std::clamp(milliseconds, minFifoTargetMs, maxFifoTargetMs);
    return static_cast<std::size_t>(std::clamp(sampleRate * (duration / 1000.0),
        minimum, static_cast<double>(maximum)));
}

struct TransportCounters
{
    std::uint64_t underruns = 0, overrunFrames = 0, hardResyncs = 0, deviceXruns = 0;
    [[nodiscard]] bool hasFaults() const noexcept
    {
        return underruns != 0 || overrunFrames != 0 || hardResyncs != 0 || deviceXruns != 0;
    }
};

inline TransportCounters transportDelta(TransportCounters current, TransportCounters baseline) noexcept
{
    const auto delta = [](auto value, auto initial) { return value >= initial ? value - initial : 0; };
    return { delta(current.underruns, baseline.underruns),
             delta(current.overrunFrames, baseline.overrunFrames),
             delta(current.hardResyncs, baseline.hardResyncs),
             delta(current.deviceXruns, baseline.deviceXruns) };
}

// A clean observation supports only the tested target. A larger target after
// FIFO faults is an explicit next trial, never a guarantee of stable audio.
inline int recommendedFifoTargetMs(int testedMs, TransportCounters faults, bool duplex) noexcept
{
    if (duplex || !isValidFifoTargetMs(testedMs))
        return 0;
    if (!faults.hasFaults())
        return testedMs;
    if (faults.underruns == 0 && faults.overrunFrames == 0 && faults.hardResyncs == 0)
        return 0; // Device xruns are not remedied by claiming a larger FIFO.
    return testedMs < maxFifoTargetMs ? std::min(maxFifoTargetMs, testedMs + 10) : 0;
}

inline int lowerFifoTrialMs(int testedMs, int minimumRemainingFrames, double inputRate,
                            int inputBlock, int outputBlock, double outputRate) noexcept
{
    if (!isValidFifoTargetMs(testedMs) || !std::isfinite(inputRate) || inputRate <= 0.0
        || !std::isfinite(outputRate) || outputRate <= 0.0 || inputBlock <= 0 || outputBlock <= 0)
        return testedMs;
    const auto blockMargin = 2.0 * std::max(static_cast<double>(inputBlock),
        outputBlock * inputRate / outputRate);
    const auto spareMs = std::max(0.0, minimumRemainingFrames - blockMargin) * 1000.0 / inputRate;
    const auto reduction = static_cast<int>(std::min(200.0, std::floor(spareMs / 5.0) * 5.0));
    return std::max(minFifoTargetMs, testedMs - reduction);
}
} // namespace mic_daw
