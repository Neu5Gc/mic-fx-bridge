#include "PluginActivation.h"

#include <array>
#include <iostream>
#include <stdexcept>

namespace
{
int checks = 0;
void require(bool condition, const char* message)
{
    ++checks;
    if (!condition)
        throw std::runtime_error(message);
}

struct FakePlugin
{
    int normalCalls = 0;
    int bypassCalls = 0;
    bool bypassed = false;
    int reported = 0;
    mic_daw::PluginProcessingState state { true, true, false };

    void process(float& sample)
    {
        // The production runtime uses this dispatch around all plugin access,
        // including its native bypass call and channel adaptation.
        mic_daw::dispatchActivePlugin(state, [&]
        {
            if (bypassed)
                ++bypassCalls;
            else
            {
                ++normalCalls;
                sample *= 2.0f;
            }
        });
    }
};

void testDispatchAndChainDelay()
{
    std::array<FakePlugin, 3> chain;
    chain[0].reported = 64;
    chain[1].reported = 1024;
    chain[1].state.active = false;
    chain[2].reported = 128;
    chain[2].bypassed = true;
    float sample = 0.25f;
    int delay = 0;
    for (auto& slot : chain)
    {
        slot.process(sample);
        delay = mic_daw::addPluginLatency(delay, slot.state.effectiveLatency(slot.reported));
    }
    require(sample == 0.5f && chain[0].normalCalls == 1 && chain[2].bypassCalls == 1,
            "Active processing and native bypass remain in ordered chain");
    require(chain[1].normalCalls == 0 && chain[1].bypassCalls == 0 && delay == 192,
            "Inactive slot performs no processing and contributes no reported delay");
    chain[1].bypassed = true;
    chain[1].process(sample);
    require(chain[1].bypassCalls == 0 && sample == 0.5f,
            "Inactive native bypass is also skipped with dry audio unchanged");
    chain[1].state.active = true;
    chain[1].process(sample);
    require(chain[1].bypassCalls == 1 && chain[1].normalCalls == 0
                && chain[1].state.effectiveLatency(chain[1].reported) == 1024,
            "Reactivation preserves bypass preference and reported delay");
    chain[1].reported = 2048;
    chain[1].state.active = false;
    require(chain[1].state.effectiveLatency(chain[1].reported) == 0,
            "Latency notifications cannot add delay to inactive slots");
    chain[1].state.active = true;
    require(chain[1].state.effectiveLatency(chain[1].reported) == 2048,
            "Reactivation uses the latest reported delay");
}

void testUnavailableFaultAndLimits()
{
    require(mic_daw::PluginProcessingState { false, false, false }.canActivate(false),
            "Stopped bridge can retain a new activation preference");
    require(!mic_daw::PluginProcessingState { false, true, true }.canActivate(false),
            "Reactivation cannot silently bypass a processing-fault guard");
    require(!mic_daw::PluginProcessingState { false, false, false }.canActivate(true),
            "Reactivation rejects a failed lifecycle until plugin reload");
    for (const auto state : { mic_daw::PluginProcessingState { true, false, false },
                              mic_daw::PluginProcessingState { true, true, true } })
    {
        bool called = false;
        mic_daw::dispatchActivePlugin(state, [&] { called = true; });
        require(!called && state.effectiveLatency(512) == 0,
                "Unprepared, missing and fault-disabled slots are excluded");
    }
    const mic_daw::PluginProcessingState active { true, true, false };
    require(active.effectiveLatency(-5) == 0, "Malformed negative plugin delay is clamped");
    require(mic_daw::addPluginLatency(std::numeric_limits<int>::max() - 16, 1024)
                == std::numeric_limits<int>::max(), "Chain delay saturates without overflow");
}
} // namespace

int main()
{
    try
    {
        testDispatchAndChainDelay();
        testUnavailableFaultAndLimits();
        std::cout << "PluginActivationTests: " << checks << " checks passed\n";
        return 0;
    }
    catch (const std::exception& error)
    {
        std::cerr << "PluginActivationTests failed: " << error.what() << '\n';
        return 1;
    }
}
