#include "SecondaryOutputTransport.h"
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <limits>
#include <thread>

namespace
{
int checks = 0, failures = 0;
void expect(bool value, const char* label)
{
    ++checks;
    if (!value) { ++failures; std::cerr << "FAIL: " << label << '\n'; }
}
using Transport = mic_daw::SecondaryOutputTransport;
using Block = std::array<float, 128>;
void pushBlocks(Transport& transport, int blocks, float value = 1.0f, double rate = 48000.0)
{
    Block left, right;
    left.fill(value); right.fill(-value);
    for (int i = 0; i < blocks; ++i)
        transport.push(left.data(), right.data(), 128, rate, transport.generation());
}
void synchronize(Transport& transport)
{
    Block left, right;
    transport.render(left.data(), right.data(), 128, 48000, 20, false);
}
bool silent(const Block& block)
{ for (auto sample : block) if (sample != 0.0f) return false; return true; }

void lifecycle()
{
    Transport transport;
    Block left, right;
    synchronize(transport);
    expect(!transport.render(left.data(), right.data(), 128, 48000, 20, true)
        && silent(left) && silent(right), "Empty transport is silent before priming");
    pushBlocks(transport, 10);
    expect(transport.render(left.data(), right.data(), 128, 48000, 20, true)
        && left[0] > 0 && left[0] < left[127] && left[127] < 1.0f && right[127] == -left[127],
        "Stereo survives priming with bounded recovery fade, not abrupt full scale");
    for (int i = 0; i < 8; ++i)
    {
        pushBlocks(transport, 1);
        transport.render(left.data(), right.data(), 128, 48000, 20, true);
    }
    expect(std::abs(left[127] - 1.0f) < 0.0001f && right[127] == -left[127],
        "Recovery fade reaches unity without changing normal stereo gain");
    const auto old = transport.generation();
    transport.invalidate();
    expect(!transport.push(left.data(), right.data(), 128, 48000, old),
        "Late publication captured before source/rack/route reset is rejected");
    expect(!transport.render(left.data(), right.data(), 128, 48000, 20, true) && silent(left),
        "Route reset discards queued old-generation audio");
    pushBlocks(transport, 10, -0.5f);
    expect(transport.render(left.data(), right.data(), 128, 48000, 20, true)
        && left[127] < 0 && right[127] > 0, "Reconnected source cannot replay previous positive samples");
    expect(!transport.render(left.data(), right.data(), 128, 48000, 20, false)
        && silent(left) && transport.queued() == 0, "Disabled or lost source flushes the second output only");
    expect(!transport.render(left.data(), right.data(), 128, 48000, 20, true) && silent(left),
        "Re-enabling without new source samples cannot replay buffered audio");
    pushBlocks(transport, 10);
    for (int i = 0; i < 20; ++i) transport.render(left.data(), right.data(), 128, 48000, 20, true);
    expect(transport.underrunCount() == 1 && silent(left), "Starvation counts once and stays silent until reprime");
    expect(!transport.push(left.data(), right.data(), 128, std::numeric_limits<double>::quiet_NaN(), transport.generation()),
        "Invalid source rate cannot enter transport");
    expect(!transport.render(left.data(), right.data(), 128, 0, 20, true) && silent(left),
        "Invalid output rate remains silent");
}

void overflow()
{
    Transport transport(1024);
    Block left, right;
    synchronize(transport);
    pushBlocks(transport, 8);
    const auto old = transport.generation();
    pushBlocks(transport, 1);
    expect(transport.overflowCount() == 128 && transport.generation() != old,
        "Overflow is bounded and invalidates backlog without producer moving consumer cursor");
    expect(!transport.render(left.data(), right.data(), 128, 48000, 5, true) && silent(left),
        "Overflow recovery drops stale backlog rather than replaying delayed speech");
    pushBlocks(transport, 4);
    expect(transport.render(left.data(), right.data(), 128, 48000, 5, true),
        "Ring recovers after overflow without corrupting cursor distance");
    Transport stalled;
    synchronize(stalled);
    pushBlocks(stalled, 70);
    expect(stalled.render(left.data(), right.data(), 128, 48000, 20, true)
        && stalled.resyncCount() == 1 && stalled.queued() < 1000,
        "Scheduling stall backlog is bounded by consumer resync");
}

void simulate(double sourceRate, double outputRate, double drift)
{
    Transport transport;
    transport.prepare(sourceRate, outputRate);
    synchronize(transport);
    Block left, right;
    std::array<float, 256> sourceLeft, sourceRight;
    sourceLeft.fill(0.25f); sourceRight.fill(-0.25f);
    double pending = 0.0;
    int rendered = 0;
    bool stereoGood = true;
    for (int i = 0; i < 22000; ++i) // About a minute, covering many ring wraps.
    {
        pending += 128.0 * sourceRate / outputRate * (1.0 + drift);
        const auto count = static_cast<int>(pending);
        pending -= count;
        transport.push(sourceLeft.data(), sourceRight.data(), count, sourceRate, transport.generation());
        if (transport.render(left.data(), right.data(), 128, outputRate, 20, true))
        {
            ++rendered;
            for (int n = 0; n < 128; ++n)
                stereoGood = stereoGood && std::isfinite(left[n]) && left[n] >= 0.0f
                    && left[n] <= 0.25001f && right[n] == -left[n];
        }
    }
    expect(rendered > 21900 && transport.underrunCount() == 0 && transport.overflowCount() == 0
        && transport.resyncCount() == 0 && stereoGood,
        "Long differing-rate/clock-drift run remains bounded with paired samples and no transport faults");
    expect(std::abs(transport.correctionPpm()) <= 5000.0 && transport.queued() > 0
        && transport.queued() < transport.target() * 2,
        "Clock matching stays within correction and queue limits");
    if (drift != 0.0)
        expect(transport.correctionPpm() * drift > 0,
            "Clock correction moves in the direction of actual source clock drift");
}

void concurrent()
{
    Transport transport(8192);
    std::atomic<bool> done { false }, valid { true };
    std::atomic<bool> consumerReady { false }, overlapReady { false }, stressStart { false };
    std::atomic<int> renders { 0 };
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    const auto waitFor = [&](const std::atomic<bool>& flag)
    {
        while (!flag.load(std::memory_order_acquire))
        {
            if (std::chrono::steady_clock::now() > deadline) { valid.store(false); return false; }
            std::this_thread::yield();
        }
        return true;
    };
    std::thread producer([&]
    {
        Block left, right;
        left.fill(0.75f); right.fill(-0.75f);
        if (!waitFor(consumerReady)) { done.store(true); return; }
        // Establish a real successful render while producer remains alive,
        // before introducing reset/overflow stress. No scheduler-speed assumption.
        while (renders.load() == 0)
        {
            if (std::chrono::steady_clock::now() > deadline) { valid.store(false); done.store(true); return; }
            transport.push(left.data(), right.data(), 128, 48000, transport.generation());
            std::this_thread::yield();
        }
        overlapReady.store(true, std::memory_order_release);
        if (!waitFor(stressStart)) { done.store(true); return; }
        for (int i = 0; i < 30000; ++i)
        {
            const auto token = transport.generation();
            transport.push(left.data(), right.data(), 128, 48000, token);
            if (i % 17 == 0) std::this_thread::yield();
        }
        done.store(true, std::memory_order_release);
    });
    std::thread consumer([&]
    {
        Block left, right;
        transport.render(left.data(), right.data(), 128, 48000, 5, false);
        consumerReady.store(true, std::memory_order_release);
        do
        {
            if (transport.render(left.data(), right.data(), 128, 48000, 5, true)) ++renders;
            for (int n = 0; n < 128; ++n)
                if (!std::isfinite(left[n]) || left[n] < 0 || left[n] > 0.75001f || right[n] != -left[n]) valid.store(false);
        } while (!done.load(std::memory_order_acquire));
    });
    // Control invalidates while both audio threads are live; neither cursor is reset.
    const auto overlap = waitFor(overlapReady);
    stressStart.store(true, std::memory_order_release);
    if (overlap)
        for (int i = 0; i < 200; ++i) { transport.invalidate(); std::this_thread::yield(); }
    producer.join(); consumer.join();
    expect(valid.load() && renders.load() > 0, "Concurrent producer/consumer/control invalidation preserves sample pairs and ring integrity");
    transport.invalidate();
    Block left, right;
    expect(!transport.render(left.data(), right.data(), 128, 48000, 5, true) && silent(left),
        "Final source stop after concurrent activity cannot replay audio");
}

void antiAlias()
{
    Transport transport;
    transport.prepare(96000, 48000);
    synchronize(transport);
    std::array<float, 256> input {};
    Block left {}, right {};
    double square = 0; int measured = 0;
    for (int block = 0; block < 300; ++block)
    {
        for (int n = 0; n < 256; ++n)
            input[n] = static_cast<float>(std::sin(6.283185307179586 * 30000 * (block * 256 + n) / 96000));
        transport.push(input.data(), input.data(), 256, 96000, transport.generation());
        if (transport.render(left.data(), right.data(), 128, 48000, 20, true) && block > 30)
            for (float sample : left) { square += sample * sample; ++measured; }
    }
    expect(measured > 20000 && std::sqrt(square / std::max(1, measured)) < 0.00071,
        "Production independent-output conversion suppresses above-Nyquist alias by at least 60 dB");
}
}

int main()
{
    using Transport = mic_daw::SecondaryOutputTransport;
    expect(!Transport::supportsSourceBlock(32000, 32768, 192000)
        && !Transport::supportsSourceBlock(44100, 32768, 192000),
        "Oversized converted capture blocks are rejected before publication");
    expect(!Transport::supportsOutputBlock(192000, 32000, 32768),
        "Consumer demand exceeding FIFO priming capacity is rejected");
    expect(Transport::supportsSourceBlock(48000, 32768, 48000)
        && Transport::supportsOutputBlock(48000, 48000, 32768),
        "Large native-rate blocks retain room for the two-block minimum");
    expect(Transport::supportsSourceBlock(32000, 5461, 192000)
        && !Transport::supportsSourceBlock(32000, 5462, 192000),
        "Producer admission includes conversion phase margin at the capacity boundary");
    for (int dsp : mic_daw::dspSampleRates)
        for (double device : {8000.0, 44100.0, 48000.0, 192000.0, 768000.0})
            expect(Transport::supportsSourceBlock(device, 128, dsp)
                && Transport::supportsOutputBlock(dsp, device, 128),
                "Ordinary small buffers support every DSP rate and device-rate extreme");
    lifecycle(); overflow();
    simulate(48000, 48000, 0.0002);
    simulate(48000, 48000, -0.0002);
    simulate(44100, 48000, 0.00015);
    simulate(48000, 44100, -0.00015);
    concurrent(); antiAlias();
    mic_daw::SecondarySourceHealth health { true, true, false, 48000, 128, 1000 };
    expect(health.ready(1001) && !health.ready(1251), "Stalled primary heartbeat mutes second before device recovery timeout");
    health.error = true;
    expect(!health.ready(1001), "Primary callback error immediately prevents secondary source use");
    health.error = false; health.authorized = false;
    expect(!health.ready(1001), "Unexpected primary fallback is never a secondary source");
    health.authorized = true; health.running = false;
    expect(!health.ready(1001), "Stopped primary invalidates readiness independently of device selection");
    health.running = true; health.rate = std::numeric_limits<double>::infinity();
    expect(!health.ready(1001), "Invalid infinite device rate is never a ready source");
    health.rate = 48000; health.block = 0;
    expect(!health.ready(1001), "Zero-size device configuration is never a ready source");
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
