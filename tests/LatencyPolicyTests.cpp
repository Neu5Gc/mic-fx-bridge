#include "../src/LatencyPolicy.h"
#include "../src/LatencyObservation.h"

#include <iostream>
#include <limits>

namespace
{
int checks = 0, failures = 0;
void expect(bool condition, const char* description)
{
    ++checks;
    if (!condition) { ++failures; std::cerr << "FAIL: " << description << '\n'; }
}
}

int main()
{
    using namespace mic_daw;
    const LatencyObservation::Configuration config { false, 60, 48000, 48000, 480, 480 };
    const LatencyObservation::Sample baseline { { 5, 10, 2, 1 }, true, 100, 2000, 131072 };
    auto transported = baseline;
    transported.capturedInputFrames += 48000;
    LatencyObservation observation;
    observation.start(0, 3, 10, config);
    auto state = observation.snapshot(3, 11);
    expect(state.observing && state.valid && state.fxActivityObserved,
           "FX notification immediately after Start does not cancel the visible observation");
    bool warmupKeptRunning = true;
    for (int tick = 1; tick < 12; ++tick)
    {
        const auto resetMinimum = observation.advance(tick * 250, 3, 10 + tick, baseline);
        state = observation.snapshot(3, 10 + tick);
        warmupKeptRunning = warmupKeptRunning && !resetMinimum && state.observing
            && state.status == LatencyObservation::Detail::warmingUp;
    }
    expect(warmupKeptRunning, "repeated warmup FX notifications neither cancel nor prematurely start collection");
    expect(observation.advance(3000, 3, 22, baseline),
           "warmup completes at three seconds despite continuous FX notifications");
    bool collectionKeptRunning = true;
    for (int tick = 1; tick < 120; ++tick)
    {
        const auto resetMinimum = observation.advance(3000 + tick * 250, 3, 22 + tick, transported);
        state = observation.snapshot(3, 22 + tick);
        collectionKeptRunning = collectionKeptRunning && !resetMinimum && state.observing
            && state.elapsedSeconds == tick * 0.25;
    }
    expect(collectionKeptRunning, "repeated collection FX notifications preserve elapsed time without rewarming");
    observation.advance(33000, 3, 142, transported);
    state = observation.snapshot(3, 142);
    expect(state.complete && state.valid && !state.observing && state.elapsedSeconds == 30,
           "continuous FX notifications allow the full observation to finish");
    expect(state.fxActivityObserved && state.recommendedFifoMs == 0 && !state.recommendationTested,
           "FX activity withholds both smaller-buffer and unchanged-setting validation");
    expect(state.underruns == 0 && state.overrunFrames == 0 && state.hardResyncs == 0 && state.deviceXruns == 0,
           "pre-collection lifetime faults are excluded from the completed report");

    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(33000, 3, 10, transported);
    state = observation.snapshot(3, 10);
    expect(state.complete && state.valid && state.recommendedFifoMs == 40 && !state.recommendationTested,
           "unchanged clean transport retains a smaller untested trial recommendation");
    state = observation.snapshot(3, 11);
    expect(state.complete && state.valid && state.recommendedFifoMs == 0 && state.elapsedSeconds == 30
        && state.status == LatencyObservation::Detail::staleFx,
           "post-completion FX activity immediately rejects stale Apply while retaining report before timer");
    observation.observeRevisions(3, 11);
    expect(observation.snapshot(3, 11).recommendedFifoMs == 0,
           "timer preserves stale recommendation rejection after consuming the revision");

    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    auto lowHeadroom = transported;
    lowHeadroom.minimumFifoFrames = 500;
    observation.advance(33000, 3, 10, lowHeadroom);
    state = observation.snapshot(3, 10);
    expect(state.complete && state.recommendedFifoMs == 60 && state.recommendationTested,
           "clean fixed conditions with no spare headroom retain observed current-setting result");
    state = observation.snapshot(4, 10);
    expect(!state.valid && !state.complete && state.recommendedFifoMs == 0,
           "post-completion route change cancels the previously tested recommendation");
    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(33000, 3, 11, lowHeadroom);
    state = observation.snapshot(3, 11);
    expect(state.complete && state.recommendedFifoMs == 0 && !state.recommendationTested,
           "FX activity also withholds tested-current-setting claim when no smaller trial is possible");

    observation.start(0, 3, 10, config);
    state = observation.snapshot(4, 11);
    expect(!state.valid && !state.observing, "route change cancels UI snapshot even during warmup and FX activity");
    observation.advance(250, 4, 11, baseline);
    expect(!observation.isObserving(), "route cancellation persists in production state");
    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(8000, 4, 11, transported);
    expect(!observation.snapshot(4, 11).valid, "route change cancels collection before recommendation");
    observation.start(0, 3, 10, config);
    observation.invalidate();
    expect(!observation.snapshot(3, 10).valid && !observation.isObserving(),
           "explicit engine route/chain/bypass invalidation cancels observation without revision changes");

    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(33000, 3, 10, baseline);
    state = observation.snapshot(3, 10);
    expect(!state.valid && !state.complete && state.status == LatencyObservation::Detail::noUsableAudio,
           "no selected-channel capture invalidates an otherwise fault-free run");
    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    auto notRendered = transported;
    notRendered.minimumFifoFrames = notRendered.ringCapacity;
    observation.advance(33000, 3, 10, notRendered);
    expect(!observation.snapshot(3, 10).valid,
           "capture without FIFO output cannot validate an independent route");
    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(33000, 3, 10, transported);
    expect(observation.snapshot(3, 10).valid,
           "transported silent frames are valid without any nonzero-amplitude prerequisite");
    auto duplexConfig = config;
    duplexConfig.duplexAsio = true;
    observation.start(0, 3, 10, duplexConfig);
    observation.advance(3000, 3, 10, baseline);
    observation.advance(33000, 3, 10, notRendered);
    state = observation.snapshot(3, 10);
    expect(state.valid && state.complete && state.recommendedFifoMs == 0,
           "duplex transport completes without FIFO activity and offers no unused FIFO recommendation");

    observation.start(0, 3, 10, config);
    observation.advance(3000, 3, 10, baseline);
    auto faulted = transported;
    faulted.counters.underruns += 2;
    faulted.counters.overrunFrames += 32;
    faulted.driverXrunsAvailable = false;
    observation.advance(15000, 3, 11, faulted);
    observation.advance(33000, 3, 12, faulted);
    state = observation.snapshot(3, 12);
    expect(state.complete && state.underruns == 2 && state.overrunFrames == 32
        && !state.driverXrunsAvailable && state.recommendedFifoMs == 70 && !state.recommendationTested,
           "FX activity preserves transport fault counts and conservative larger untested trial");
    state = observation.snapshot(3, 13);
    expect(state.complete && state.underruns == 2 && state.overrunFrames == 32 && state.recommendedFifoMs == 0,
           "later FX change withholds fault recommendation but retains measured faults");
    expect(fifoTargetFrames(48000.0, 60, 131072) == 2880, "legacy target is 60 ms at 48 kHz");
    expect(fifoTargetFrames(48000.0, 5, 131072) == 256, "legacy minimum is retained without block information");
    expect(fifoTargetFrames(48000.0, 5, 131072, 512, 480, 48000.0) == 1024,
           "short requested target reserves two capture blocks");
    expect(fifoTargetFrames(96000.0, 5, 131072, 64, 512, 48000.0) >= 2054,
           "output demand accounts for rate ratio, interpolation and positive drift");
    expect(fifoTargetFrames(768000.0, 200, 131072, 64, 64, 768000.0) == 32768,
           "high sample rate cannot overflow bounded ring target");
    expect(fifoTargetFrames(std::numeric_limits<double>::infinity(), 60, 131072) == 0,
           "infinite sample rate is rejected before integer conversion");
    expect(fifoTargetFrames(std::numeric_limits<double>::quiet_NaN(), 60, 131072) == 0,
           "NaN sample rate is rejected");
    expect(fifoTargetFrames(-1, 60, 131072) == 0 && fifoTargetFrames(48000, 60, 4) == 0,
           "invalid rate and undersized ring do not produce unsafe targets");
    expect(fifoTargetFrames(48000, 200, 1024, 2048, 2048, 48000) == 256,
           "block floor stays bounded for an undersized synthetic ring");
    expect(isValidAudioBackend("asio") && isValidAudioBackend("wasapi-low-latency")
           && !isValidAudioBackend("ASIO") && !isValidAudioBackend("unknown"), "backend names are explicit");
    expect(isValidFifoTargetMs(5) && isValidFifoTargetMs(200) && !isValidFifoTargetMs(0)
           && !isValidFifoTargetMs(201), "FIFO preference limits");
    expect(isValidDeviceBufferSize(0) && isValidDeviceBufferSize(32768)
           && !isValidDeviceBufferSize(-1) && !isValidDeviceBufferSize(32769), "device preference limits");

    const auto delta = transportDelta({ 9, 200, 4, 3 }, { 7, 150, 3, 2 });
    expect(delta.underruns == 2 && delta.overrunFrames == 50 && delta.hardResyncs == 1
           && delta.deviceXruns == 1, "observation uses counter deltas, not lifetime failures");
    expect(!transportDelta({ 1, 0, 0, 0 }, { 10, 20, 30, 40 }).hasFaults(),
           "counter reset never becomes unsigned overflow");
    expect(recommendedFifoTargetMs(60, {}, false) == 60, "clean evidence only validates tested target");
    expect(recommendedFifoTargetMs(60, { 1, 0, 0, 0 }, false) == 70, "FIFO fault suggests larger next trial");
    expect(recommendedFifoTargetMs(200, { 1, 0, 0, 0 }, false) == 0, "maximum FIFO offers no false fix");
    expect(recommendedFifoTargetMs(60, { 0, 0, 0, 1 }, false) == 0,
           "driver xrun alone does not claim FIFO will fix it");
    expect(recommendedFifoTargetMs(60, {}, true) == 0, "duplex does not recommend an unused FIFO");
    expect(lowerFifoTrialMs(60, 2000, 48000, 480, 480, 48000) == 40,
           "lower trial conservatively rounds spare headroom down and keeps two blocks");
    expect(lowerFifoTrialMs(60, 500, 48000, 480, 480, 48000) == 60,
           "no reduction when measured headroom is below safety margin");
    expect(lowerFifoTrialMs(60, 2000, 96000, 64, 512, 48000) == 60,
           "different rate output block keeps its larger input-frame safety margin");
    expect(lowerFifoTrialMs(5, 100000, 48000, 64, 64, 48000) == 5,
           "lower trial respects configured minimum");
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
