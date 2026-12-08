#include "../src/OutputChannelRouting.h"
#include "../src/RmsMeter.h"
#include <array>
#include <iostream>
#include <bit>
#include <cstdint>
#include <limits>

namespace
{
int checks = 0, failures = 0;
void expect(bool value, const char* name)
{
    ++checks;
    if (!value) { ++failures; std::cerr << "FAIL: " << name << '\n'; }
}
bool sameBits(float a, float b) { return std::bit_cast<std::uint32_t>(a) == std::bit_cast<std::uint32_t>(b); }
void fusedGainRouting()
{
    using namespace mic_daw;
    std::array<float, 600> left, right;
    for (std::size_t n = 0; n < left.size(); ++n)
    { left[n] = static_cast<float>(std::sin(n * 0.23) * 0.9); right[n] = static_cast<float>(std::cos(n * 0.13) * 0.7); }
    left[0] = -0.0f; right[1] = std::numeric_limits<float>::infinity(); left[2] = std::numeric_limits<float>::quiet_NaN();
    const auto originalLeft = left, originalRight = right;
    for (int scenario = 0; scenario < 7; ++scenario)
    {
        EndpointGain reference, fused; reference.prepare(48000); fused.prepare(48000);
        for (int block = 0; block < 9; ++block)
        {
            const float db[] {0, -12, 6, 0, 24, -60, 0, 6, 0};
            const int sizes[] {0, 17, 128, 512, 31, 600, 127, 480, 128};
            reference.setDecibels(db[block]); fused.setDecibels(db[block]);
            auto scratchLeft = left, scratchRight = right;
            reference.process(scratchLeft.data(), scratchRight.data(), sizes[block]);
            std::array<std::array<float, 640>, 4> expected, actual;
            for (auto& channel : expected) channel.fill(0.125f);
            actual = expected;
            float* expectedOut[] {expected[0].data(), expected[1].data(), expected[2].data(), expected[3].data()};
            float* actualOut[] {actual[0].data(), actual[1].data(), actual[2].data(), actual[3].data()};
            PackedOutputRoute route = scenario % 2 ? PackedOutputRoute {3, -1, true} : PackedOutputRoute {1, 2, false};
            bool enabled = true; int channelCount = 4;
            const bool suppressed = block < 7;
            if (suppressed && scenario == 1) enabled = false;
            if (suppressed && scenario == 2) { expectedOut[2] = nullptr; actualOut[2] = nullptr; }
            if (suppressed && scenario == 3) route = {};
            if (suppressed && scenario == 4) channelCount = 2;
            const bool missingLeft = suppressed && scenario == 5;
            const bool missingRight = suppressed && scenario == 6;
            const auto expectedPeak = writeOutputChannelRoute(route, missingLeft ? nullptr : scratchLeft.data(),
                missingRight ? nullptr : scratchRight.data(), expectedOut, channelCount, 7, sizes[block], enabled);
            const auto actualPeak = writeOutputChannelRouteWithGain(fused, route, missingLeft ? nullptr : left.data(),
                missingRight ? nullptr : right.data(), actualOut, channelCount, 7, sizes[block], enabled);
            expect(sameBits(expectedPeak, actualPeak), "Fused peak matches previous emitted-only NaN/Inf/mono semantics");
            bool equal = true;
            for (std::size_t c = 0; c < actual.size(); ++c) for (std::size_t n = 0; n < actual[c].size(); ++n)
                equal = equal && sameBits(expected[c][n], actual[c][n]);
            expect(equal, "Fused output is bit-exact across ramp retarget, offsets, suppressed routes and recovery");
        }
    }
    bool unchanged = true;
    for (std::size_t n = 0; n < left.size(); ++n)
        unchanged = unchanged && sameBits(left[n], originalLeft[n]) && sameBits(right[n], originalRight[n]);
    expect(unchanged, "Fused route never changes the shared source, including NaN payload and signed zero");
}
}

int main()
{
    using namespace mic_daw;
    fusedGainRouting();
    expect(!resolveOutputChannelRoute(0, 0).valid(), "No channels never resolves");
    expect(resolveOutputChannelRoute(0, 1).count == 1, "Auto supports mono devices");
    expect(resolveOutputChannelRoute(0, 16).first == 0
        && resolveOutputChannelRoute(0, 16).count == 2, "Auto preserves first stereo pair");
    expect(resolveOutputChannelRoute(256, 256).first == 255, "Last mono channel is valid");
    expect(resolveOutputChannelRoute(511, 256).first == 254, "Last stereo pair is valid");
    expect(!resolveOutputChannelRoute(-1, 256).valid()
        && !resolveOutputChannelRoute(512, 256).valid(), "Encoding rejects out of bounds");
    expect(!resolveOutputChannelRoute(17, 16).valid()
        && !resolveOutputChannelRoute(272, 16).valid(), "Unavailable mono or partial pair never falls back");
    const auto pair = resolveOutputChannelRoute(259, 16); // physical 3/4
    const auto packed = packOutputChannelRoute(pair, [](int i) { return i == 2 || i == 3; });
    expect(packed.left == 0 && packed.right == 1 && !packed.mono, "Physical 3/4 packs into callback 0/1");
    const auto extras = packOutputChannelRoute(pair, [](int i) { return i == 0 || i == 2 || i == 3 || i == 7; });
    expect(extras.left == 1 && extras.right == 2, "Actual driver mask extra channels map correctly");
    expect(!packOutputChannelRoute(pair, [](int i) { return i < 3; }).valid(), "Missing right destination fails closed");
    float left[] { 1.0f, -0.5f, 0.25f }, right[] { -1.0f, 0.5f, 0.75f };
    std::array<std::array<float, 5>, 4> samples {};
    float* outputs[] { samples[0].data(), samples[1].data(), samples[2].data(), samples[3].data() };
    expect(writeOutputChannelRoute(extras, left, right, outputs, 4, 1, 3) == 1.0f,
        "Stereo emitted peak includes both sides");
    expect(samples[1][1] == 1.0f && samples[1][3] == 0.25f
        && samples[2][1] == -1.0f && samples[2][3] == 0.75f, "Stereo preserves exact left/right at offset");
    expect(samples[0] == std::array<float, 5>{} && samples[3] == std::array<float, 5>{}
        && samples[1][0] == 0 && samples[2][4] == 0, "Unused channels and block edges remain silent");
    samples = {};
    const auto mono = packOutputChannelRoute(resolveOutputChannelRoute(4, 16), [](int i) { return i == 3; });
    expect(mono.left == 0 && mono.mono, "Physical mono destination packs to zero");
    expect(writeOutputChannelRoute(mono, left, right, outputs, 1, 0, 3) == 0.5f
        && samples[0][0] == 0 && samples[0][1] == 0 && samples[0][2] == 0.5f,
        "Mono is half left plus half right, peak measures emitted average");
    RollingRmsMeter meter;
    meter.prepare(10.0); // exact three-frame window
    const float* emitted[] { outputs[mono.left] };
    meter.process(emitted, 1, 3);
    expect(std::abs(meter.level() - std::sqrt(0.25f / 3.0f)) < 1.0e-6f,
        "Selected emitted mono RMS reflects cancellation and ignores unused padding channels");
    samples = {};
    float* missing[] { samples[0].data(), nullptr };
    expect(writeOutputChannelRoute(packed, left, right, missing, 2, 0, 3) == 0
        && samples[0] == std::array<float, 5>{}, "Null right pointer silences entire stereo route");
    expect(writeOutputChannelRoute(packed, left, right, outputs, 1, 0, 3) == 0
        && samples[0] == std::array<float, 5>{}, "Too few callback channels never partially routes");
    samples = {};
    expect(writeOutputChannelRoute(packed, left, right, outputs, 2, 0, 3, false) == 0
        && samples[0] == std::array<float, 5>{} && samples[1] == std::array<float, 5>{},
        "Main output Off emits silence with zero peak");
    expect(left[0] == 1.0f && right[2] == 0.75f, "Muting main never modifies post-FX source samples");
    float* secondOutputs[] { samples[2].data(), samples[3].data() };
    expect(writeOutputChannelRoute(packed, left, right, secondOutputs, 2, 0, 3) == 1.0f
        && samples[2][0] == 1.0f && samples[3][2] == 0.75f && samples[0][0] == 0,
        "Second output can still emit the original processed source while main is Off");
    left[0] = 0.125f;
    expect(writeOutputChannelRoute(packed, left, right, outputs, 2, 0, 3, true) == 1.0f
        && samples[0][0] == 0.125f, "Main On emits current samples without replaying pre-mute audio");
    samples = {};
    expect(writeOutputChannelRoute(mono, left, right, outputs, 1, 0, 3, false) == 0
        && samples[0] == std::array<float, 5>{}, "Mono main output obeys Off too");
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
