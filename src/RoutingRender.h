#pragma once
#include <atomic>
#include <cstddef>

namespace mic_daw
{
// The production capture callback is the sole rendering owner. The caller gates
// each chain by active-consumer demand; input metering can continue while idle.
// Endpoint callbacks only consume published audio.
// The guard rejects a stale/overlapping capture invocation rather than entering
// a plugin twice. No callback waits, allocates or takes a bridge-owned mutex.
class RoutingRender final
{
public:
    template <typename RenderChain, typename PublishChain>
    bool render(std::size_t chainCount, RenderChain&& renderChain, PublishChain&& publishChain) noexcept
    {
        if (rendering.test_and_set(std::memory_order_acquire)) return false;
        for (std::size_t chain = 0; chain < chainCount; ++chain)
        {
            renderChain(chain);
            publishChain(chain);
        }
        rendering.clear(std::memory_order_release);
        return true;
    }
private:
    std::atomic_flag rendering = ATOMIC_FLAG_INIT;
};
}
