#include <juce_audio_basics/juce_audio_basics.h>

#include <xmmintrin.h>
#include <iostream>
#include <limits>

int main()
{
    int checks = 0, failures = 0;
    const auto expect = [&](bool condition, const char* message)
    {
        ++checks;
        if (!condition) { ++failures; std::cerr << message << '\n'; }
    };
    // The app targets Windows x64. Restore the caller's entire control register,
    // including rounding mode and exception flags, not just the denormal bits.
    const auto original = _mm_getcsr();
    juce::FloatVectorOperations::disableDenormalisedNumberSupport(false);
    const auto before = _mm_getcsr();
    {
        const juce::ScopedNoDenormals outer;
        expect(juce::FloatVectorOperations::areDenormalsDisabled(), "Callback flushes subnormal arithmetic");
        const auto outerState = _mm_getcsr();
        {
            const juce::ScopedNoDenormals inner;
            expect(juce::FloatVectorOperations::areDenormalsDisabled(), "Duplex nested guard remains enabled");
        }
        expect(_mm_getcsr() == outerState, "Nested callback restores outer control state");
        volatile float tiny = std::numeric_limits<float>::min();
        volatile float half = 0.5f;
        const auto result = _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(tiny), _mm_set_ss(half)));
        expect(result == 0.0f, "A subnormal DSP tail is flushed to zero");
        const auto normal = _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(0.25f), _mm_set_ss(0.5f)));
        expect(normal == 0.125f, "Ordinary audio samples keep the same arithmetic result");
    }
    expect(_mm_getcsr() == before, "Callback restores original floating-point environment");
    _mm_setcsr(original);
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
