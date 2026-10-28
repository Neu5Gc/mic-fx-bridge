#pragma once

#include <algorithm>
#include <limits>
#include <utility>

namespace mic_daw
{
// Shared by runtime dispatch and latency accounting. Native bypass is still a
// plugin call; inactive, unavailable and fault-disabled slots are dry skips.
struct PluginProcessingState
{
    bool active = true;
    bool ready = false;
    bool faultDisabled = false;

    [[nodiscard]] bool processesAudio() const noexcept
    {
        return active && ready && !faultDisabled;
    }

    [[nodiscard]] int effectiveLatency(int reported) const noexcept
    {
        return processesAudio() ? std::max(0, reported) : 0;
    }

    [[nodiscard]] bool canActivate(bool lifecycleFault) const noexcept
    {
        // Not-ready alone is normal when the bridge is stopped.
        return !faultDisabled && !lifecycleFault;
    }
};

template <typename Process>
void dispatchActivePlugin(PluginProcessingState state, Process&& process)
{
    if (state.processesAudio())
        std::forward<Process>(process)();
}

[[nodiscard]] inline int addPluginLatency(int total, int contribution) noexcept
{
    return total + std::min(std::max(0, contribution), std::numeric_limits<int>::max() - total);
}
} // namespace mic_daw
