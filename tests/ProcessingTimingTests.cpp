#include "ProcessingTiming.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <thread>

int main()
{
    int failures = 0, checks = 0;
    const auto expect = [&](bool value, const char* label)
    {
        ++checks;
        if (!value) { ++failures; std::cerr << label << '\n'; }
    };
    mic_daw::ProcessingTiming timing;
    expect(timing.snapshot().callbacks == 0, "No synthetic initial callback");
    // 48 samples at 48kHz = 1ms. Quiet blocks cannot hide an earlier spike.
    timing.publish(1.5, 0.8, 48, 48000.0);
    timing.publish(0.2, 0.1, 48, 48000.0);
    auto state = timing.snapshot();
    expect(state.callbackPeakMs == 1.5 && state.fxPeakMs == 0.8, "Preserve timing peaks");
    expect(state.peakBudgetPercent == 150.0, "Budget uses actual block duration");
    expect(state.overBudget == 1 && state.callbacks == 2, "Count individual slow blocks");
    timing.publish(1.0, 0.9, 48, 48000.0);
    expect(timing.snapshot().overBudget == 1, "Exact budget is not over budget");
    timing.publish(1.0, 0.5, 24, 48000.0);
    expect(timing.snapshot().peakBudgetPercent == 200.0, "Smaller blocks have shorter deadlines");
    expect(timing.snapshot().callbackPeakMs == 1.5 && timing.snapshot().fxPeakMs == 0.9,
           "Peaks are independent, not one callback tuple");
    const auto before = timing.snapshot().callbacks;
    const auto nan = std::numeric_limits<double>::quiet_NaN();
    const auto inf = std::numeric_limits<double>::infinity();
    timing.publish(nan, 0, 48, 48000);
    timing.publish(1, inf, 48, 48000);
    timing.publish(-1, 0, 48, 48000);
    timing.publish(1, -1, 48, 48000);
    timing.publish(1, 2, 48, 48000);
    timing.publish(1, 0, 0, 48000);
    timing.publish(1, 0, 48, 0);
    timing.publish(1, 0, 48, nan);
    timing.publish(1, 0, 48, inf);
    expect(timing.snapshot().callbacks == before, "Invalid inputs ignored");
    timing.reset();
    state = timing.snapshot();
    expect(state.callbackPeakMs == 0 && state.fxPeakMs == 0 && state.peakBudgetPercent == 0
           && state.callbacks == 0 && state.overBudget == 0, "New device lifecycle clears statistics");
    // A UI reader must not consume peaks or contend with the callback writer.
    std::thread writer([&]
    {
        for (int i = 0; i < 100000; ++i)
            timing.publish(0.5, 0.25, 48, 48000);
    });
    for (int i = 0; i < 100000; ++i)
        static_cast<void>(timing.snapshot());
    writer.join();
    state = timing.snapshot();
    expect(state.callbacks == 100000 && state.overBudget == 0 && state.callbackPeakMs == 0.5,
           "Concurrent UI reads preserve callback statistics");
    std::cout << checks << " checks; " << failures << " failures\n";
    return failures == 0 ? 0 : 1;
}
