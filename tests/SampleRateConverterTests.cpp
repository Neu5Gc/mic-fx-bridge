#include "SampleRateConverter.h"
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <vector>

namespace
{
int checks = 0;
void require(bool value, const char* message)
{ ++checks; if (!value) throw std::runtime_error(message); }

void stream(double source, double target)
{
    mic_daw::SampleRateConverter forward, reverse;
    forward.prepare(source, target, 511);
    reverse.prepare(target, source, 4096);
    std::array<float, 511> left {}, right {};
    std::array<float, 4096> convertedLeft {}, convertedRight {}, restoredLeft {}, restoredRight {};
    std::uint64_t inputFrames = 0, dspFrames = 0;
    for (int iteration = 0; iteration < 2000; ++iteration)
    {
        const int count = 1 + iteration * 137 % 511;
        for (int n = 0; n < count; ++n) { left[n] = static_cast<float>((inputFrames + n) % 127) / 254; right[n] = -left[n]; }
        forward.push(left.data(), right.data(), count);
        const int converted = forward.pull(convertedLeft.data(), convertedRight.data(), 4096);
        dspFrames += converted; inputFrames += count;
        reverse.push(convertedLeft.data(), convertedRight.data(), converted);
        require(reverse.pull(restoredLeft.data(), restoredRight.data(), count) == count,
            "Reciprocal shared-device conversion always supplies the exact callback frame count");
        for (int n = 0; n < count; ++n)
        {
            require(std::isfinite(restoredLeft[n]) && restoredRight[n] == -restoredLeft[n], "Finite paired stereo survives variable blocks");
            if (source == target) require(restoredLeft[n] == left[n], "Native-rate path is bit-exact with zero converter latency");
        }
    }
    require(dspFrames == static_cast<std::uint64_t>(std::ceil(inputFrames * target / source - 1.0e-8)),
        "Long-run DSP frame accounting does not accumulate per-block rounding");
    forward.reset();
    left.fill(0); right.fill(0);
    forward.push(left.data(), right.data(), 511);
    const int count = forward.pull(convertedLeft.data(), convertedRight.data(), 4096);
    for (int n = 0; n < count; ++n) require(convertedLeft[n] == 0 && convertedRight[n] == 0, "Reset cannot replay old audio");
}

double tone(double source, double target, double frequency)
{
    mic_daw::SampleRateConverter converter;
    converter.prepare(source, target, 256);
    std::array<float, 256> input {};
    std::array<float, 2048> output {}, right {};
    double square = 0; int measured = 0; std::uint64_t offset = 0;
    for (int block = 0; block < 160; ++block)
    {
        for (int n = 0; n < 256; ++n) input[n] = static_cast<float>(std::sin(6.283185307179586 * frequency * (offset + n) / source));
        offset += 256;
        converter.push(input.data(), input.data(), 256);
        const int count = converter.pull(output.data(), right.data(), 2048);
        if (block > 8) for (int n = 0; n < count; ++n) { square += output[n] * output[n]; ++measured; }
    }
    return std::sqrt(square / measured);
}

void impulse()
{
    mic_daw::SampleRateConverter converter;
    converter.prepare(96000, 48000, 512);
    std::array<float, 512> input {}, left {}, right {};
    input[0] = 1; converter.push(input.data(), input.data(), 512);
    const int count = converter.pull(left.data(), right.data(), 512);
    int peak = 0;
    for (int n = 1; n < count; ++n) if (std::abs(left[n]) > std::abs(left[peak])) peak = n;
    require(std::abs(peak / 48000.0 - converter.delaySeconds(96000)) <= 1.0 / 48000,
        "Impulse latency agrees with the declared causal filter delay");
}

std::vector<std::array<float, 2>> partitioned(double source, double target, bool variable)
{
    mic_daw::SampleRateConverter converter;
    converter.prepare(source, target, 511);
    std::array<float, 511> left {}, right {};
    std::array<float, 127> outputLeft {}, outputRight {};
    std::vector<std::array<float, 2>> output;
    int offset = 0, iteration = 0;
    while (offset < 18000)
    {
        const int count = std::min(18000 - offset, variable ? 1 + iteration++ * 137 % 511 : 511);
        for (int n = 0; n < count; ++n)
        {
            left[n] = static_cast<float>(std::sin((offset + n) * 0.013));
            right[n] = static_cast<float>(std::cos((offset + n) * 0.031) * 0.37);
        }
        converter.push(left.data(), right.data(), count);
        int converted = 0;
        do
        {
            converted = converter.pull(outputLeft.data(), outputRight.data(), static_cast<int>(outputLeft.size()));
            for (int n = 0; n < converted; ++n) output.push_back({outputLeft[n], outputRight[n]});
        } while (converted != 0);
        offset += count;
    }
    return output;
}

void partitioning()
{
    for (const auto rates : {std::array<double, 2>{48000, 48000}, {44100, 48000}, {96000, 48000}, {32000, 192000}})
        require(partitioned(rates[0], rates[1], false) == partitioned(rates[0], rates[1], true),
            "Independent stereo samples and phase are identical across ring wraps, callback partitions and partial pulls");
}

void spectralMatrix()
{
    double largestPassbandError = 0, largestAlias = 0;
    for (int source : mic_daw::dspSampleRates)
        for (int target : mic_daw::dspSampleRates)
        {
            for (double frequency : {1000.0, 0.3 * std::min(source, target)})
            {
                const double error = std::abs(tone(source, target, frequency) - std::sqrt(0.5));
                largestPassbandError = std::max(largestPassbandError, error);
                require(error < 0.004, "Every supported rate pair preserves low/mid passband RMS");
            }
            if (source > target)
            {
                const double alias = tone(source, target, (source + target) * 0.25);
                largestAlias = std::max(largestAlias, alias);
                require(alias < 0.00071, "Every downsampling pair rejects a tone above target Nyquist by at least 60dB");
            }
        }
    std::cout << "49-pair spectral matrix: max RMS error " << largestPassbandError
        << ", max alias RMS " << largestAlias << '\n';
}
}
int main()
{
    try
    {
        for (const auto rates : {std::array<double, 2>{48000, 48000}, {44100, 48000}, {48000, 44100}, {96000, 48000}, {192000, 32000}, {32000, 192000}})
            stream(rates[0], rates[1]);
        impulse();
        partitioning();
        spectralMatrix();
        for (double invalid : {0.0, -1.0, 7999.0, 768001.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
        {
            for (const auto rates : {std::array<double, 2>{invalid, 48000}, {48000, invalid}, {invalid, invalid}})
            {
                bool rejected = false;
                try { mic_daw::SampleRateConverter converter; converter.prepare(rates[0], rates[1], 128); }
                catch (const std::invalid_argument&) { rejected = true; }
                require(rejected, "Invalid device rates are rejected, including the native-rate preparation shortcut");
            }
        }
        const auto pass = tone(96000, 48000, 1000);
        const auto alias = tone(96000, 48000, 30000);
        require(std::abs(pass - std::sqrt(0.5)) < 0.003, "Passband sine amplitude is preserved");
        require(alias < 0.00071, "Above-Nyquist tone is suppressed by at least 60 dB relative to full-scale sine");
        std::cout << checks << " checks passed; passband RMS " << pass << ", alias RMS " << alias << '\n';
        return 0;
    }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
