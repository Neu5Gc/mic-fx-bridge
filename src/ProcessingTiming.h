#pragma once

#include <atomic>
#include <cmath>
#include <cstdint>

namespace mic_daw
{
// One output-callback writer, arbitrary UI readers. Reset only while callbacks
// are stopped. Fields are independent high-water marks, not one block's tuple.
// Wall time includes preemption/lock waits; it is not CPU utilisation or signal delay.
class ProcessingTiming final
{
public:
    struct Snapshot
    {
        double callbackPeakMs = 0.0, fxPeakMs = 0.0, peakBudgetPercent = 0.0;
        std::uint64_t callbacks = 0, overBudget = 0;
    };

    void publish(double callbackMs, double fxMs, int samples, double rate) noexcept
    {
        if (!std::isfinite(callbackMs) || callbackMs < 0.0
            || !std::isfinite(fxMs) || fxMs < 0.0 || fxMs > callbackMs
            || samples <= 0 || !std::isfinite(rate) || rate <= 0.0)
            return;
        const auto budgetMs = 1000.0 * samples / rate;
        const auto percent = 100.0 * (callbackMs / budgetMs);
        if (!std::isfinite(budgetMs) || budgetMs <= 0.0 || !std::isfinite(percent))
            return;
        publishMaximum(callbackPeakMs, callbackMs);
        publishMaximum(fxPeakMs, fxMs);
        publishMaximum(peakBudgetPercent, percent);
        if (callbackMs > budgetMs)
            overBudget.fetch_add(1, std::memory_order_relaxed);
        callbacks.fetch_add(1, std::memory_order_relaxed);
    }

    [[nodiscard]] Snapshot snapshot() const noexcept
    {
        return { callbackPeakMs.load(std::memory_order_relaxed),
                 fxPeakMs.load(std::memory_order_relaxed),
                 peakBudgetPercent.load(std::memory_order_relaxed),
                 callbacks.load(std::memory_order_relaxed),
                 overBudget.load(std::memory_order_relaxed) };
    }

    void reset() noexcept
    {
        callbackPeakMs.store(0.0, std::memory_order_relaxed);
        fxPeakMs.store(0.0, std::memory_order_relaxed);
        peakBudgetPercent.store(0.0, std::memory_order_relaxed);
        callbacks.store(0, std::memory_order_relaxed);
        overBudget.store(0, std::memory_order_relaxed);
    }

private:
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static void publishMaximum(std::atomic<double>& peak, double value) noexcept
    {
        // Single writer; UI only loads. No retry loop on the audio callback.
        if (value > peak.load(std::memory_order_relaxed))
            peak.store(value, std::memory_order_relaxed);
    }
    std::atomic<double> callbackPeakMs { 0.0 }, fxPeakMs { 0.0 }, peakBudgetPercent { 0.0 };
    std::atomic<std::uint64_t> callbacks { 0 }, overBudget { 0 };
};
}
