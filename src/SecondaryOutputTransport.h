#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <vector>
#include "SampleRateConverter.h"

namespace mic_daw
{
struct SecondarySourceHealth
{
    bool authorized = false, running = false, error = false;
    double rate = 0.0;
    int block = 0;
    std::int64_t lastCallbackMs = 0;
    [[nodiscard]] bool ready(std::int64_t now) const noexcept
    {
        const auto allowance = std::isfinite(rate) && rate > 0.0
            ? std::max(250.0, 3000.0 * std::max(0, block) / rate) : 250.0;
        return authorized && running && !error && std::isfinite(rate) && rate > 0.0 && block > 0
            && now >= lastCallbackMs && now - lastCallbackMs <= allowance;
    }
};

// One primary audio producer, one secondary audio consumer. The control thread
// may invalidate a generation, but never changes either thread's ring cursor.
// Tagged frames reject a publication already in flight during a route change.
class SecondaryOutputTransport final
{
public:
    static constexpr std::size_t defaultCapacity = 131072;
    // Admission is checked before callbacks start. One producer block must fit
    // in the quarter left above the largest consumer priming target.
    static bool supportsSourceBlock(double deviceRate, int deviceBlock, double dspRate) noexcept
    {
        if (!validRate(deviceRate) || !validRate(dspRate) || deviceBlock <= 0) return false;
        const auto maximum = deviceRate == dspRate ? static_cast<double>(deviceBlock)
            : std::ceil(deviceBlock * dspRate / deviceRate) + 2.0;
        return maximum <= defaultCapacity / 4;
    }
    static bool supportsOutputBlock(double dspRate, double deviceRate, int deviceBlock) noexcept
    {
        if (!validRate(deviceRate) || !validRate(dspRate) || deviceBlock <= 0) return false;
        const auto maximum = std::ceil(deviceBlock * dspRate / deviceRate * 1.005) + 2.0;
        return 2.0 * maximum + 4.0 <= defaultCapacity * 3 / 4;
    }

    explicit SecondaryOutputTransport(std::size_t capacity = defaultCapacity)
        : frames(std::max<std::size_t>(capacity, 32)) { prepare(48000, 48000); }

    // Called with the consumer callback stopped. The producer only accesses
    // frames/atomics and does not access this consumer-owned filter state.
    void prepare(double source, double output)
    {
        kernel.prepare(source, output);
        history.fill({}); historyCount = 0;
    }

    [[nodiscard]] std::uint64_t generation() const noexcept
    { return epoch.load(std::memory_order_acquire); }
    void invalidate() noexcept { epoch.fetch_add(1, std::memory_order_acq_rel); }

    bool push(const float* left, const float* right, int count, double rate,
              std::uint64_t token) noexcept
    {
        if (left == nullptr || right == nullptr || count <= 0 || !validRate(rate)
            || token != generation()) return false;
        const auto write = written.load(std::memory_order_relaxed);
        const auto read = consumed.load(std::memory_order_acquire);
        if (static_cast<std::uint64_t>(count) > frames.size() - (write - read))
        {
            overflowFrames.fetch_add(static_cast<std::uint64_t>(count), std::memory_order_relaxed);
            invalidate(); // Consumer discards the stale backlog; producer never moves its cursor.
            return false;
        }
        auto cursor = static_cast<std::size_t>(write % frames.size());
        for (int i = 0; i < count; ++i)
        {
            frames[cursor] = { left[i], right[i], token };
            if (++cursor == frames.size()) cursor = 0;
        }
        sourceRate.store(rate, std::memory_order_relaxed);
        sourceBlock.store(count, std::memory_order_relaxed);
        written.store(write + static_cast<std::uint64_t>(count), std::memory_order_release);
        return token == generation();
    }

    // Consumer only. Outputs always initialized, including start, loss and invalid formats.
    bool render(float* left, float* right, int count, double outputRate,
                int targetMs, bool sourceAllowed) noexcept
    {
        if (left == nullptr || right == nullptr || count <= 0) return false;
        std::fill_n(left, count, 0.0f);
        std::fill_n(right, count, 0.0f);
        const auto token = generation();
        auto read = consumed.load(std::memory_order_relaxed);
        const auto write = written.load(std::memory_order_acquire);
        if (!sourceAllowed || token != consumerEpoch)
        {
            consumed.store(write, std::memory_order_release);
            consumerEpoch = token;
            primed = false;
            position = 0.0;
            historyCount = 0;
            fade = 0.0f;
            correction.store(0.0, std::memory_order_relaxed);
            occupancy.store(0, std::memory_order_relaxed);
            return false;
        }
        // Old in-flight producer frames may arrive after the flush above.
        while (read < write && frames[read % frames.size()].epoch != token) ++read;
        consumed.store(read, std::memory_order_release);
        const auto rate = sourceRate.load(std::memory_order_relaxed);
        if (!validRate(rate) || !validRate(outputRate)) return false;
        const auto nominal = rate / outputRate;
        const auto minimum = std::max(2.0 * sourceBlock.load(std::memory_order_relaxed),
                                      2.0 * std::ceil(count * nominal) + 4.0);
        const auto target = std::min(static_cast<double>(frames.size() * 3 / 4),
            std::max(minimum, rate * std::clamp(targetMs, 5, 200) / 1000.0));
        targetFrames.store(static_cast<int>(target), std::memory_order_relaxed);
        auto available = write - read;
        occupancy.store(static_cast<int>(available), std::memory_order_relaxed);
        if (!primed)
        {
            if (available < static_cast<std::uint64_t>(std::ceil(target))) return false;
            primed = true;
        }
        // Bound accumulated delay after a scheduling stall. Only the consumer drops.
        if (available > static_cast<std::uint64_t>(target + rate * 0.1))
        {
            const auto drop = available - static_cast<std::uint64_t>(std::ceil(target));
            read += drop;
            available -= drop;
            consumed.store(read, std::memory_order_release);
            position = 0.0;
            historyCount = 0;
            fade = 0.0f;
            resyncs.fetch_add(1, std::memory_order_relaxed);
        }
        const auto desired = std::clamp((static_cast<double>(available) - target) / std::max(1.0, target) * 0.002,
                                        -0.005, 0.005);
        const auto adjusted = correction.load(std::memory_order_relaxed) * 0.98 + desired * 0.02;
        correction.store(adjusted, std::memory_order_relaxed);
        const auto ratio = nominal * (1.0 + adjusted);
        const auto required = std::max(
            static_cast<std::uint64_t>(std::floor(position + (count - 1) * ratio)) + 2,
            static_cast<std::uint64_t>(std::ceil(position + count * ratio)) + 1);
        if (available < required)
        {
            consumed.store(write, std::memory_order_release);
            primed = false;
            position = 0.0;
            historyCount = 0;
            fade = 0.0f;
            underruns.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const auto first = frames[read % frames.size()];
        const auto fadeStep = static_cast<float>(1.0 / (outputRate * 0.02));
        for (int i = 0; i < count; ++i)
        {
            const auto index = static_cast<std::uint64_t>(position);
            auto cursor = static_cast<std::size_t>((read + index) % frames.size());
            const auto& a = frames[cursor];
            const auto& b = frames[cursor + 1 == frames.size() ? 0 : cursor + 1];
            if (a.epoch != token || b.epoch != token)
            {
                std::fill_n(left, count, 0.0f);
                std::fill_n(right, count, 0.0f);
                consumed.store(write, std::memory_order_release);
                primed = false;
                position = 0.0;
                historyCount = 0;
                fade = 0.0f;
                return false;
            }
            const auto fraction = position - index;
            // Walk queued frames, then the consumer-owned saved history. This
            // shares each lookup between channels without reading freed entries.
            auto queuedHistory = index + 1;
            auto past = historyCount;
            const auto frame = kernel.interpolateStereo(fraction, [&](int)
            {
                if (queuedHistory > 0)
                {
                    --queuedHistory;
                    const auto value = frames[cursor];
                    cursor = cursor == 0 ? frames.size() - 1 : cursor - 1;
                    return value;
                }
                if (past > 0) return history[static_cast<std::size_t>(--past)];
                return first;
            });
            fade = std::min(1.0f, fade + fadeStep);
            left[i] = frame[0] * fade;
            right[i] = frame[1] * fade;
            position += ratio;
        }
        const auto used = static_cast<std::uint64_t>(position);
        // Preserve only the past frames the causal filter will need after the
        // producer is allowed to reuse consumed ring entries.
        const int keep = kernel.taps();
        for (int n = 0; n < keep; ++n)
        {
            const auto offset = static_cast<std::int64_t>(used) - keep + n;
            if (offset >= 0) historyScratch[static_cast<std::size_t>(n)] = frames[(read + static_cast<std::uint64_t>(offset)) % frames.size()];
            else if (-offset <= historyCount) historyScratch[static_cast<std::size_t>(n)] = history[static_cast<std::size_t>(historyCount + offset)];
            else historyScratch[static_cast<std::size_t>(n)] = frames[read % frames.size()];
        }
        std::copy_n(historyScratch.begin(), keep, history.begin()); historyCount = keep;
        position -= used;
        consumed.store(read + used, std::memory_order_release);
        occupancy.store(static_cast<int>(available - used), std::memory_order_relaxed);
        if (token != generation())
        {
            std::fill_n(left, count, 0.0f);
            std::fill_n(right, count, 0.0f);
            return false;
        }
        return true;
    }

    [[nodiscard]] int queued() const noexcept { return occupancy.load(std::memory_order_relaxed); }
    [[nodiscard]] int target() const noexcept { return targetFrames.load(std::memory_order_relaxed); }
    [[nodiscard]] double correctionPpm() const noexcept { return correction.load(std::memory_order_relaxed) * 1.0e6; }
    [[nodiscard]] std::uint64_t underrunCount() const noexcept { return underruns.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t overflowCount() const noexcept { return overflowFrames.load(std::memory_order_relaxed); }
    [[nodiscard]] std::uint64_t resyncCount() const noexcept { return resyncs.load(std::memory_order_relaxed); }

private:
    static bool validRate(double rate) noexcept
    { return std::isfinite(rate) && rate >= 8000.0 && rate <= 768000.0; }
    struct Frame { float left = 0.0f, right = 0.0f; std::uint64_t epoch = 0; };
    std::vector<Frame> frames;
    std::atomic<std::uint64_t> written { 0 }, consumed { 0 }, epoch { 1 };
    std::atomic<double> sourceRate { 0.0 }, correction { 0.0 };
    std::atomic<int> sourceBlock { 0 }, occupancy { 0 }, targetFrames { 0 };
    std::atomic<std::uint64_t> underruns { 0 }, overflowFrames { 0 }, resyncs { 0 };
    std::uint64_t consumerEpoch = 0;
    double position = 0.0;
    float fade = 0.0f;
    bool primed = false;
    SampleRateKernel kernel;
    std::array<Frame, 2048> history {}, historyScratch {};
    int historyCount = 0;
};
}
