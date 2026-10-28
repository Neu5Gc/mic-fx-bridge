#include "SampleRateConverter.h"
#include "SecondaryOutputTransport.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <vector>

// Optional production-helper timing harness. Results are observations, never a
// timing pass/fail gate. Build with the same optimized compiler before/after.
namespace
{
using Clock = std::chrono::steady_clock;
constexpr int repetitions = 7, blocks = 2048, warmup = 32;
volatile double checksum = 0;
struct Timing { double microseconds = 0; int successful = 0; };

template <typename Run>
void measure(const char* name, int source, int target, int block, Run&& run)
{
    std::array<double, repetitions> elapsed {};
    int successful = 0;
    for (int repeat = 0; repeat < repetitions; ++repeat)
    {
        const auto timing = run();
        elapsed[static_cast<std::size_t>(repeat)] = timing.microseconds;
        successful += timing.successful;
    }
    std::sort(elapsed.begin(), elapsed.end());
    const double median = elapsed[repetitions / 2];
    std::cout << name << ',' << source << ',' << target << ',' << block << ','
        << median / blocks << ',' << median * 1000 / (blocks * block) << ','
        << elapsed.front() / blocks << ',' << elapsed.back() / blocks << ','
        << successful << '\n';
}

Timing converter(int source, int target, int block)
{
    mic_daw::SampleRateConverter converter;
    converter.prepare(source, target, block);
    std::vector<float> input(static_cast<std::size_t>(block));
    for (int n = 0; n < block; ++n) input[n] = static_cast<float>(std::sin(n * 0.07) * 0.5);
    const int capacity = static_cast<int>(std::ceil(block * static_cast<double>(target) / source)) + 2;
    std::vector<float> left(static_cast<std::size_t>(capacity)), right(left.size());
    auto tick = [&]
    {
        converter.push(input.data(), input.data(), block);
        const int count = converter.pull(left.data(), right.data(), capacity);
        checksum = checksum + left[count - 1] + right[count / 2];
        return count;
    };
    for (int n = 0; n < warmup; ++n) tick();
    const auto start = Clock::now();
    for (int n = 0; n < blocks; ++n) tick();
    return { std::chrono::duration<double, std::micro>(Clock::now() - start).count(), blocks };
}

Timing transport(int source, int target, int block)
{
    mic_daw::SecondaryOutputTransport transport;
    transport.prepare(source, target);
    const int maximum = static_cast<int>(std::ceil(block * static_cast<double>(source) / target)) + 1;
    std::vector<float> input(static_cast<std::size_t>(maximum)), left(static_cast<std::size_t>(block)), right(left.size());
    for (int n = 0; n < maximum; ++n) input[n] = static_cast<float>(std::sin(n * 0.07) * 0.5);
    transport.render(left.data(), right.data(), block, target, 20, false);
    double pending = 0;
    auto tick = [&]
    {
        pending += block * static_cast<double>(source) / target;
        const int count = static_cast<int>(pending); pending -= count;
        transport.push(input.data(), input.data(), count, source, transport.generation());
        const bool rendered = transport.render(left.data(), right.data(), block, target, 20, true);
        checksum = checksum + left.back() + right[right.size() / 2];
        return rendered ? 1 : 0;
    };
    for (int n = 0; n < warmup; ++n) tick();
    const auto start = Clock::now();
    int rendered = 0;
    for (int n = 0; n < blocks; ++n) rendered += tick();
    return { std::chrono::duration<double, std::micro>(Clock::now() - start).count(), rendered };
}

void preparation(int source, int target)
{
    std::array<double, repetitions> elapsed {};
    for (auto& duration : elapsed)
    {
        mic_daw::SampleRateConverter converter;
        const auto start = Clock::now();
        converter.prepare(source, target, 512);
        duration = std::chrono::duration<double, std::micro>(Clock::now() - start).count();
        checksum = checksum + converter.delaySeconds(source);
    }
    std::sort(elapsed.begin(), elapsed.end());
    std::cout << "prepare_us," << source << ',' << target << ",512," << elapsed[repetitions / 2] << '\n';
}
}

int main()
{
    std::cout << std::fixed << std::setprecision(4)
        << "kind,source,target,block,median_us_per_callback,median_ns_per_block_frame,min_us,max_us,successful_blocks\n";
    for (int block : {128, 512})
    {
        for (const auto rates : {std::array<int, 2>{48000, 48000}, {44100, 48000}, {96000, 48000}, {48000, 96000}})
            measure("converter", rates[0], rates[1], block, [&] { return converter(rates[0], rates[1], block); });
        for (const auto rates : {std::array<int, 2>{48000, 48000}, {44100, 48000}, {96000, 48000}})
            measure("transport", rates[0], rates[1], block, [&] { return transport(rates[0], rates[1], block); });
    }
    preparation(48000, 48000); preparation(44100, 48000); preparation(96000, 48000);
    std::cout << "checksum," << checksum << '\n';
}
