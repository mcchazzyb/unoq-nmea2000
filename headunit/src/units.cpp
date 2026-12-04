#include "units.h"

#include <cerrno>
#include <cmath>
#include <cstdlib>

namespace headunit {

const Unit UNITS[] = {
    {"rpm", "ENGINE RPM", "RPM ", " rpm", true},
    {"coolant", "COOLANT", "Coolant ", "", false},
    {"tank", "TANK LEVEL", "", "", true},  // special: any fluid type
    {"batt", "BATTERY", "Batt ", "", true},
    {"sog", "SPEED OVER GROUND", "SOG ", "", true},
    {"depth", "DEPTH", "Depth ", "", false},
    {"wind", "WIND SPEED", "Wind ", "", false},
    {"burn", "FUEL BURN", "Burn ", "", false},
    {"fuelleft", "FUEL REMAINING", "FuelLeft ", "", false},
    {"endurance", "ENDURANCE", "Endurance ", "", false},
    {"range", "RANGE", "Range ", "", false},
};
const int UNIT_COUNT = sizeof(UNITS) / sizeof(UNITS[0]);

namespace {
const char* const TANK_PREFIXES[] = {
    "Fuel ", "Fresh water ", "Grey water ", "Live well ", "Oil ", "Black water ",
};

bool startsWith(const std::string& s, const char* prefix) {
    const std::string p(prefix);
    return s.size() >= p.size() && s.compare(0, p.size(), p) == 0;
}

std::string trim(const std::string& s) {
    const char* ws = " \t\r\n";
    const size_t begin = s.find_first_not_of(ws);
    if (begin == std::string::npos) return "";
    const size_t end = s.find_last_not_of(ws);
    return s.substr(begin, end - begin + 1);
}
}  // namespace

uint16_t defaultMask() {
    uint16_t mask = 0;
    for (int i = 0; i < UNIT_COUNT; ++i) {
        if (UNITS[i].default_on) mask |= static_cast<uint16_t>(1u << i);
    }
    return mask;
}

int enabledCount(uint16_t mask) {
    int n = 0;
    for (int i = 0; i < UNIT_COUNT; ++i) {
        if (mask & (1u << i)) ++n;
    }
    return n;
}

int firstEnabledIndex(uint16_t mask) {
    for (int i = 0; i < UNIT_COUNT; ++i) {
        if (mask & (1u << i)) return i;
    }
    return -1;
}

float fuelEfficiency(float sog_kn, float burn_lph) {
    if (std::isnan(sog_kn) || std::isnan(burn_lph) || sog_kn < 0 || burn_lph <= 0.05f) {
        return NAN;
    }
    return sog_kn / burn_lph;
}

float firstNumber(const std::string& text) {
    for (size_t i = 0; i < text.size(); ++i) {
        const char c = text[i];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.') {
            char* end = nullptr;
            const double value = std::strtod(text.c_str() + i, &end);
            if (end != text.c_str() + i) return static_cast<float>(value);
            return NAN;
        }
    }
    return NAN;
}

Readings parseReadings(const std::string& line) {
    Readings out;
    if (line.empty()) return out;

    std::string rest = line;
    if (startsWith(rest, "STALE")) {
        out.stale = true;
        rest = trim(rest.substr(5));
        if (startsWith(rest, "|")) rest = trim(rest.substr(1));
    }
    if (rest.empty() || rest == "(no data)" || rest == "(no data yet)") return out;

    // Split on " | ". A value itself never contains that separator.
    size_t start = 0;
    while (start <= rest.size()) {
        size_t sep = rest.find(" | ", start);
        std::string segment = trim(rest.substr(start, sep == std::string::npos ? sep : sep - start));
        if (!segment.empty()) {
            bool matched = false;
            for (int i = 0; i < UNIT_COUNT; ++i) {
                if (UNITS[i].prefix[0] == '\0') continue;  // tank handled below
                if (startsWith(segment, UNITS[i].prefix)) {
                    const std::string value = trim(segment.substr(std::string(UNITS[i].prefix).size()));
                    if (!value.empty()) {
                        out.values[UNITS[i].id] = value + UNITS[i].suffix;
                        out.valid = true;
                    }
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                for (const char* prefix : TANK_PREFIXES) {
                    if (startsWith(segment, prefix)) {
                        // Keep the fluid name: "Fuel 99%" is clearer than a bare number
                        // when more than one tank type is present.
                        const std::string prior = out.values["tank"];
                        out.values["tank"] = prior.empty() ? segment : prior + " / " + segment;
                        out.valid = true;
                        break;
                    }
                }
            }
        }
        if (sep == std::string::npos) break;
        start = sep + 3;
    }
    return out;
}

}  // namespace headunit
