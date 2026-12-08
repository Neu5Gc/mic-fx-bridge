#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <limits>
#include <vector>

// Compile the exact pinned JUCE method extracted at configure time against a
// small fake driver/container. No audio device, registry or driver instance.
template <class T> struct Array : std::vector<T>
{
    using std::vector<T>::vector;
    bool isEmpty() const { return this->empty(); }
    void add(T value) { this->push_back(value); }
    void addIfNotAlreadyThere(T value) { if (std::find(this->begin(), this->end(), value) == this->end()) add(value); }
    void swapWith(Array& other) { this->swap(other); }
    bool operator!=(const Array& other) const
    { return static_cast<const std::vector<T>&>(*this) != static_cast<const std::vector<T>&>(other); }
};
namespace SampleRateHelpers
{
auto getCommonSampleRates() { return std::array {44100.0,48000.0,88200.0,96000.0,176400.0,192000.0}; }
}
constexpr int ASE_OK = 0;
constexpr int ASE_NotPresent = -1000;
#define JUCE_ASIO_DEBUGGING 0
#define JUCE_ASIO_LOG(...) ((void)0)
struct Driver
{
    std::vector<double> supported {176400.0};
    double current = 48000.0;
    int currentError = ASE_OK;
    int canSampleRate(double rate) { return std::find(supported.begin(),supported.end(),rate) != supported.end() ? ASE_OK : -995; }
    int getSampleRate(double* value) { *value = current; return currentError; }
};
struct RateFixture
{
    Driver* asioObject = nullptr;
    Array<double> sampleRates;
    double getSampleRate() const { double value = 0; if (asioObject) asioObject->getSampleRate(&value); return value; }
#include "GeneratedAsioRateMethod.h"
};
int main()
{
    int failures = 0, checks = 0;
    const auto expect = [&](bool value, const char* message) { ++checks; if (!value) { ++failures; std::cerr << "FAIL " << message << '\n'; } };
    const auto contains = [](const auto& values, double value) { return std::find(values.begin(),values.end(),value) != values.end(); };
    Driver driver; RateFixture fixture {&driver,{}};
    fixture.updateSampleRates();
    expect(contains(fixture.sampleRates,48000.0), "Current 48k remains selectable when capability polling omits it");
    expect(contains(fixture.sampleRates,176400.0), "Advertised rates remain selectable");
    expect(fixture.sampleRates.size() == 2, "No duplicate or fabricated rates");
    driver.current = 96000; fixture.updateSampleRates();
    expect(contains(fixture.sampleRates,96000.0) && !contains(fixture.sampleRates,48000.0), "Refresh replaces stale current rate");
    driver.currentError = -999; fixture.updateSampleRates();
    expect(fixture.sampleRates.size() == 1 && fixture.sampleRates[0] == 176400, "Failed current-rate query is not admitted");
    driver.currentError = ASE_OK;
    for (const double invalid : {0.0,-1.0,0.5,192002.0,std::numeric_limits<double>::quiet_NaN(),std::numeric_limits<double>::infinity()})
    { driver.current = invalid; fixture.updateSampleRates(); expect(fixture.sampleRates.size() == 1, "Invalid current rate is not admitted"); }
    driver.current = 48000; driver.supported = {44100,48000,96000}; fixture.updateSampleRates();
    expect(fixture.sampleRates.size() == 3, "Consistent driver rates unchanged without duplicate current rate");
    driver.supported.clear(); fixture.updateSampleRates();
    expect(fixture.sampleRates.size() == 1 && fixture.sampleRates[0] == 48000, "Current rate remains usable with empty advertised list");
    driver.currentError = -999; fixture.updateSampleRates();
    expect(fixture.sampleRates.empty(), "Empty list plus failed current query is rejected");
    fixture.asioObject = nullptr; fixture.updateSampleRates();
    expect(fixture.sampleRates.empty(), "Absent driver is safe");
    std::cout << checks << " checks, " << failures << " failures\n";
    return failures ? 1 : 0;
}
