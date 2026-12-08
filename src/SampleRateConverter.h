#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>
#include <stdexcept>

namespace mic_daw
{
inline constexpr std::array<int, 7> dspSampleRates {32000, 44100, 48000, 88200, 96000, 176400, 192000};
inline bool validDspSampleRate(int rate) noexcept
{ return std::find(dspSampleRates.begin(), dspSampleRates.end(), rate) != dspSampleRates.end(); }

// Causal, band-limited fractional interpolation. Tables are prepared off the
// processing callback. A history of taps() source frames is required.
class SampleRateKernel
{
public:
    static void validateRates(double source, double destination)
    {
        if (!std::isfinite(source) || !std::isfinite(destination) || source < 8000 || source > 768000
            || destination < 8000 || destination > 768000) throw std::invalid_argument("Invalid sample rate");
    }
    void prepare(double source, double destination)
    {
        validateRates(source, destination);
        count = std::clamp(64 * static_cast<int>(std::ceil(std::max(1.0, source / destination))), 64, 2048);
        coefficients.resize(static_cast<std::size_t>(count * phases));
        const double cutoff = 0.46 * std::min(1.0, destination / source);
        constexpr double pi = 3.14159265358979323846;
        for (int phase = 0; phase < phases; ++phase)
        {
            const double fraction = static_cast<double>(phase) / phases;
            double sum = 0;
            for (int tap = 0; tap < count; ++tap)
            {
                const double x = tap - (count - 1) * 0.5 + fraction;
                const double sinc = std::abs(x) < 1.0e-12 ? 2 * cutoff : std::sin(2 * pi * cutoff * x) / (pi * x);
                const double window = 0.42 - 0.5 * std::cos(2 * pi * tap / (count - 1))
                    + 0.08 * std::cos(4 * pi * tap / (count - 1));
                coefficients[static_cast<std::size_t>(phase * count + tap)] = static_cast<float>(sinc * window);
                sum += sinc * window;
            }
            for (int tap = 0; tap < count; ++tap)
                coefficients[static_cast<std::size_t>(phase * count + tap)] /= static_cast<float>(sum);
        }
    }
    int taps() const noexcept { return count; }
    double delaySourceFrames() const noexcept { return (count - 1) * 0.5; }
    template <typename Read>
    std::array<float, 2> interpolateStereo(double fraction, Read&& read) const noexcept
    {
        const int phase = std::clamp(static_cast<int>(fraction * phases), 0, phases - 1);
        const auto* weights = coefficients.data() + phase * count;
        // Both channels use the same phase, weights and history location. Read
        // each stereo frame once rather than repeating ring lookup per channel.
        double left = 0, right = 0;
        for (int tap = 0; tap < count; ++tap)
        {
            const auto frame = read(-tap);
            left += weights[tap] * frame.left;
            right += weights[tap] * frame.right;
        }
        return {static_cast<float>(left), static_cast<float>(right)};
    }
private:
    static constexpr int phases = 256;
    int count = 0;
    std::vector<float> coefficients;
};

// One-thread streaming converter. push/pull never allocate. Cumulative phase
// preserves exact long-run duration across arbitrary callback boundaries.
class SampleRateConverter
{
public:
    void prepare(double source, double destination, int maximumInputBlock)
    {
        if (maximumInputBlock <= 0 || maximumInputBlock > 1048576) throw std::invalid_argument("Invalid conversion block");
        SampleRateKernel::validateRates(source, destination);
        ratio = source / destination;
        bypass = source == destination;
        if (!bypass) kernel.prepare(source, destination);
        ring.resize(static_cast<std::size_t>(std::max(32, maximumInputBlock) + (bypass ? 0 : kernel.taps()) + 64));
        reset();
    }
    void reset() noexcept { written = 0; emitted = 0; position = 0; for (auto& frame : ring) frame = {}; }
    void push(const float* left, const float* right, int frames) noexcept
    {
        if (frames <= 0) return;
        auto cursor = static_cast<std::size_t>(written % ring.size());
        for (int n = 0; n < frames; ++n)
        {
            ring[cursor] = {left[n], right[n]};
            if (++cursor == ring.size()) cursor = 0;
        }
        written += frames;
    }
    int pull(float* left, float* right, int capacity) noexcept
    {
        int frames = 0;
        while (frames < capacity && position < static_cast<double>(written) - 1.0e-9)
        {
            const auto index = static_cast<std::int64_t>(std::floor(position + 1.0e-10));
            auto cursor = static_cast<std::size_t>(index % ring.size());
            if (bypass)
            {
                const auto frame = written - index <= static_cast<std::int64_t>(ring.size()) ? ring[cursor] : Frame {};
                left[frames] = frame.left; right[frames] = frame.right;
            }
            else
            {
                const auto oldest = std::max<std::int64_t>(0, written - static_cast<std::int64_t>(ring.size()));
                auto remaining = index - oldest + 1;
                // The causal taps walk backwards in order. One initial modulo
                // and a bounded wrap avoid an integer division for every tap.
                const auto frame = kernel.interpolateStereo(position - index, [&](int)
                {
                    if (--remaining < 0) return Frame {};
                    const auto value = ring[cursor];
                    cursor = cursor == 0 ? ring.size() - 1 : cursor - 1;
                    return value;
                });
                left[frames] = frame[0]; right[frames] = frame[1];
            }
            ++frames; position = static_cast<double>(++emitted) * ratio;
        }
        return frames;
    }
    double delaySeconds(double sourceRate) const noexcept { return bypass ? 0 : kernel.delaySourceFrames() / sourceRate; }
private:
    struct Frame { float left = 0, right = 0; };
    std::vector<Frame> ring;
    SampleRateKernel kernel;
    std::int64_t written = 0;
    std::uint64_t emitted = 0;
    double position = 0, ratio = 1;
    bool bypass = true;
};
}
