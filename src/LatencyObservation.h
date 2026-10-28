#pragma once

#include "LatencyPolicy.h"

namespace mic_daw
{
// Message-thread state machine. The engine supplies clock/device observations;
// tests use the same transitions without opening audio devices or loading FX.
class LatencyObservation
{
public:
    enum class Detail { idle, warmingUp, collecting, conditionsChanged, noUsableAudio, complete, staleFx };

    struct Snapshot
    {
        bool observing = false, complete = false, valid = false, duplexAsio = false;
        bool driverXrunsAvailable = false, recommendationTested = false;
        bool fxActivityObserved = false;
        double elapsedSeconds = 0.0;
        std::uint64_t underruns = 0, overrunFrames = 0, hardResyncs = 0, deviceXruns = 0;
        int recommendedFifoMs = 0, minimumFifoFrames = 0;
        Detail status = Detail::idle;
    };

    struct Configuration
    {
        bool duplexAsio = false;
        int fifoMs = defaultFifoTargetMs;
        double inputRate = 0.0, outputRate = 0.0;
        int inputBlock = 0, outputBlock = 0;
    };

    struct Sample
    {
        TransportCounters counters;
        bool driverXrunsAvailable = false;
        std::uint64_t capturedInputFrames = 0;
        int minimumFifoFrames = 0, ringCapacity = 0;
    };

    void start(std::int64_t timeMs, std::uint64_t audio, std::uint64_t fx,
               Configuration config) noexcept
    {
        state = {};
        state.observing = state.valid = true;
        state.duplexAsio = config.duplexAsio;
        state.status = Detail::warmingUp;
        configuration = config;
        startMs = timeMs;
        audioRevision = audio;
        fxRevision = fx;
        warmedUp = false;
    }

    void invalidate() noexcept
    {
        if (!state.observing && !state.valid)
            return;
        state.observing = state.valid = state.complete = false;
        state.recommendedFifoMs = 0;
        state.recommendationTested = false;
        state.status = Detail::conditionsChanged;
    }

    void observeRevisions(std::uint64_t audio, std::uint64_t fx) noexcept
    {
        if (!state.valid)
            return;
        const auto change = classifyObservationChange(audioRevision, audio, fxRevision, fx);
        if (change == ObservationChange::routeChanged)
            invalidate();
        else if (change == ObservationChange::fxActivity)
        {
            state.fxActivityObserved = true;
            fxRevision = fx;
            if (state.complete)
            {
                state.recommendedFifoMs = 0;
                state.recommendationTested = false;
                state.status = Detail::staleFx;
            }
        }
    }

    // A revision-checked copy also protects Apply/UI reads before the next timer.
    [[nodiscard]] Snapshot snapshot(std::uint64_t audio, std::uint64_t fx) const noexcept
    {
        auto current = *this;
        current.observeRevisions(audio, fx);
        return current.state;
    }

    [[nodiscard]] bool isObserving() const noexcept { return state.observing; }

    // True only at the warmup/collection boundary: the engine must reset its
    // callback-owned minimum counter then. FX notifications never reset time.
    bool advance(std::int64_t timeMs, std::uint64_t audio, std::uint64_t fx,
                 const Sample& sample) noexcept
    {
        observeRevisions(audio, fx);
        if (!state.observing)
            return false;
        const auto elapsed = std::max(0.0, (timeMs - startMs) / 1000.0);
        if (!warmedUp)
        {
            if (elapsed < latencyWarmupSeconds)
                return false;
            baseline = sample.counters;
            baselineInputFrames = sample.capturedInputFrames;
            state.driverXrunsAvailable = sample.driverXrunsAvailable;
            warmedUp = true;
            startMs = timeMs;
            state.status = Detail::collecting;
            return true;
        }

        const auto faults = transportDelta(sample.counters, baseline);
        state.driverXrunsAvailable = state.driverXrunsAvailable && sample.driverXrunsAvailable;
        state.elapsedSeconds = std::min(elapsed, static_cast<double>(latencyObservationSeconds));
        state.underruns = faults.underruns;
        state.overrunFrames = faults.overrunFrames;
        state.hardResyncs = faults.hardResyncs;
        state.deviceXruns = faults.deviceXruns;
        const auto fifoRendered = sample.minimumFifoFrames < sample.ringCapacity;
        state.minimumFifoFrames = fifoRendered ? sample.minimumFifoFrames : 0;
        if (elapsed < latencyObservationSeconds)
            return false;

        // Digital silence counts as usable transport. No amplitude enters this
        // check; selected-channel capture and (unless duplex) FIFO output must run.
        if (sample.capturedInputFrames == baselineInputFrames
            || (!configuration.duplexAsio && !fifoRendered))
        {
            invalidate();
            state.status = Detail::noUsableAudio;
            return false;
        }

        state.observing = false;
        state.complete = true;
        state.status = Detail::complete;
        auto recommendation = recommendedFifoTargetMs(configuration.fifoMs, faults,
                                                       configuration.duplexAsio);
        if (!faults.hasFaults())
        {
            if (state.fxActivityObserved)
                recommendation = 0;
            else if (!configuration.duplexAsio)
                recommendation = lowerFifoTrialMs(configuration.fifoMs, state.minimumFifoFrames,
                    configuration.inputRate, configuration.inputBlock,
                    configuration.outputBlock, configuration.outputRate);
        }
        state.recommendedFifoMs = recommendation;
        state.recommendationTested = recommendation == configuration.fifoMs
            && !faults.hasFaults() && !state.fxActivityObserved;
        return false;
    }

private:
    Snapshot state;
    Configuration configuration;
    TransportCounters baseline;
    std::int64_t startMs = 0;
    std::uint64_t audioRevision = 0, fxRevision = 0, baselineInputFrames = 0;
    bool warmedUp = false;
};
} // namespace mic_daw
