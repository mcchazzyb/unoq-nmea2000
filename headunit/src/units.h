// Pure parser/selector logic for the head unit. No Arduino/BLE/UI dependency so it
// compiles on a laptop for tests.
#pragma once

#include <cstdint>
#include <map>
#include <string>

namespace headunit {

struct Unit {
    const char* id;
    const char* title;
    const char* prefix;  // readings_text segment prefix
    const char* suffix;  // appended to the value on screen
    bool default_on;
};

// Order is the on-screen page order. Tank values are matched separately because
// any PGN 127505 fluid type maps to one "tank" page.
extern const Unit UNITS[];
extern const int UNIT_COUNT;

struct Readings {
    bool valid = false;   // at least one known value present
    bool stale = false;   // publisher marked the line STALE
    std::map<std::string, std::string> values;  // unit id -> display value
};

// Parse a readings_text line such as
//   "RPM 2664 | Fuel 99% | Batt 12.6V | SOG 5.2kn"
// Unknown/absent fields are omitted, never invented (steering 03).
Readings parseReadings(const std::string& line);

uint16_t defaultMask();
int firstEnabledIndex(uint16_t mask);
int enabledCount(uint16_t mask);

// Distance per litre at the current speed and burn. This is the boat's
// fuel-economy figure; returns NaN when burn is zero/unknown.
float fuelEfficiency(float sog_kn, float burn_lph);

// Parse the first number in a display value such as "2664 rpm" or
// "Fuel 99%". Returns NaN when there is no number (graph gap).
float firstNumber(const std::string& text);

}  // namespace headunit
