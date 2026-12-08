#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>

namespace mic_daw
{
inline constexpr float minimumEndpointGainDb = -60.0f, maximumEndpointGainDb = 24.0f;
inline bool validEndpointGain(float db) noexcept
{ return std::isfinite(db) && db >= minimumEndpointGainDb && db <= maximumEndpointGainDb; }

// Only the endpoint callback owns ramp state. UI publishes a target atomically;
// prepare is called after the previous callback has drained. No allocation or
// limiting occurs here. Stereo channels share exactly the same per-sample gain.
class EndpointGain final
{
public:
    bool setDecibels(float db) noexcept
    {
        if (!validEndpointGain(db)) return false;
        targetDb.store(db, std::memory_order_relaxed); return true;
    }
    float decibels() const noexcept { return targetDb.load(std::memory_order_relaxed); }
    void prepare(double sampleRate) noexcept
    {
        rampSamples = std::max(1, static_cast<int>(sampleRate * 0.01));
        appliedDb = decibels(); current = target = linear(appliedDb); remaining = 0;
    }
    void process(float* left, float* right, int frames) noexcept
    {
        processFrames(frames, [&](int i, float gain) { left[i] *= gain; right[i] *= gain; });
    }
    // One target read and the same ramp progression for an external writer.
    // A suppressed writer must still advance the ramp for the complete block.
    template<typename Write>
    void processFrames(int frames, Write&& write) noexcept
    {
        const auto db = decibels();
        if (db != appliedDb)
        {
            appliedDb = db; target = linear(db); remaining = rampSamples;
            step = (target - current) / static_cast<float>(remaining);
        }
        for (int i = 0; i < frames; ++i)
        {
            if (remaining > 0) { current += step; if (--remaining == 0) current = target; }
            write(i, current);
        }
    }
private:
    static float linear(float db) noexcept { return std::pow(10.0f, db * 0.05f); }
    std::atomic<float> targetDb { 0.0f };
    float appliedDb = 0.0f, current = 1.0f, target = 1.0f, step = 0.0f;
    int remaining = 0, rampSamples = 480;
};

class ClipLatch final
{
public:
    void publish(float peak) noexcept { if (peak >= 1.0f) clipped.store(true, std::memory_order_relaxed); }
    bool get() const noexcept { return clipped.load(std::memory_order_relaxed); }
    void reset() noexcept { clipped.store(false, std::memory_order_relaxed); }
private:
    std::atomic<bool> clipped { false };
};
}
