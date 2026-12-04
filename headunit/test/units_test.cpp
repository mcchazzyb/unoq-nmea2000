// Host-side checks for the head unit parser and unit selection.
#include <cassert>
#include <cmath>
#include <iostream>

#include "units.h"

int main() {
    using namespace headunit;

    Readings r = parseReadings(
        "RPM 2664 | Fuel 99% | Batt 12.6V | SOG 5.2kn | Wind 12.1kn | Burn 16.3L/h | FuelLeft 89L | Range 42.0nm");
    assert(r.valid);
    assert(!r.stale);
    assert(r.values["rpm"] == "2664 rpm");
    assert(r.values["tank"] == "Fuel 99%");
    assert(r.values["batt"] == "12.6V");
    assert(r.values["sog"] == "5.2kn");
    assert(r.values["wind"] == "12.1kn");
    assert(r.values["burn"] == "16.3L/h");
    assert(r.values["fuelleft"] == "89L");
    assert(r.values["range"] == "42.0nm");
    assert(r.values.find("depth") == r.values.end());

    Readings stale = parseReadings("STALE | RPM 0 | Fresh water 80% | Fuel 55%");
    assert(stale.valid);
    assert(stale.stale);
    assert(stale.values["rpm"] == "0 rpm");
    assert(stale.values["tank"] == "Fresh water 80% / Fuel 55%");

    Readings empty = parseReadings("(no data yet)");
    assert(!empty.valid);
    assert(empty.values.empty());
    Readings stale_empty = parseReadings("STALE (no data)");
    assert(stale_empty.stale);
    assert(!stale_empty.valid);

    assert(UNIT_COUNT == 11);
    const uint16_t defaults = defaultMask();
    assert(enabledCount(defaults) == 4);
    assert(firstEnabledIndex(defaults) == 0);
    assert(firstEnabledIndex(0) == -1);

    assert(firstNumber("2664 rpm") == 2664.0f);
    assert(firstNumber("Fuel 99%") == 99.0f);
    assert(firstNumber("16.3L/h") == 16.3f);
    assert(std::isnan(firstNumber("no data")));

    const float efficiency = fuelEfficiency(8.0f, 8.8f);
    assert(efficiency > 0.90f && efficiency < 0.92f);
    assert(std::isnan(fuelEfficiency(8.0f, 0.0f)));
    assert(std::isnan(fuelEfficiency(NAN, 5.0f)));

    std::cout << "headunit parser checks passed\n";
    return 0;
}
