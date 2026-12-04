// T-Display-S3 head unit: bonded BLE client for the UNO Q's read-only
// readings_text characteristic, with a two-button unit selector.
//
// Controls (after boot; do not hold GPIO0 during reset):
//   short LEFT/RIGHT  previous / next page
//   hold RIGHT        enter unit selection
//   in selection: short LEFT/RIGHT move, hold RIGHT toggles a unit,
//                 hold LEFT saves and exits.
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <Preferences.h>
#include <TFT_eSPI.h>

#include <cmath>
#include <string>

#include "units.h"

namespace {

constexpr int PIN_LEFT = 0;    // BOOT button
constexpr int PIN_RIGHT = 14;  // user button
constexpr uint32_t LONG_PRESS_MS = 800;
constexpr uint32_t STALE_AFTER_MS = 5000;
constexpr uint32_t SCAN_INTERVAL_MS = 5000;
constexpr int HISTORY_LEN = 120;  // 2 minutes at the 1 Hz readings_text rate
constexpr int GRAPH_METRIC_COUNT = 6;

const char* const TARGET_NAME = "unoq-nmea2000";
const char* const SERVICE_UUID = "0000a2d0-0000-1000-8000-00805f9b34fb";
const char* const TEXT_UUID = "0000a2da-0000-1000-8000-00805f9b34fb";
const char* const GRAPH_IDS[GRAPH_METRIC_COUNT] = {"rpm", "coolant", "tank", "burn", "range", "efficiency"};
const char* const GRAPH_TITLES[GRAPH_METRIC_COUNT] = {
    "RPM HISTORY", "COOLANT HISTORY", "FUEL LEVEL HISTORY", "FUEL BURN HISTORY", "RANGE",
    "FUEL EFFICIENCY"};

TFT_eSPI tft;
TFT_eSprite screen(&tft);
Preferences prefs;

headunit::Readings readings;
uint16_t enabled_mask = 0;
int page = 0;
bool setup_mode = false;
bool graph_mode = false;
int graph_metric = 0;
int setup_cursor = 0;

float history[GRAPH_METRIC_COUNT][HISTORY_LEN];
int history_head = 0;
int history_count = 0;
float last_sog_kn = NAN;

uint32_t last_rx_ms = 0;
bool rx_seen = false;
uint32_t last_attempt_ms = 0;
String peer_address;

// --- BLE -------------------------------------------------------------------

enum LinkState { LINK_OFFLINE, LINK_SEARCHING, LINK_CONNECTING, LINK_SECURING, LINK_READY };
volatile LinkState link_state = LINK_OFFLINE;
volatile bool connected = false;

NimBLEClient* client = nullptr;
NimBLERemoteCharacteristic* text_char = nullptr;

portMUX_TYPE rx_mux = portMUX_INITIALIZER_UNLOCKED;
std::string rx_line;
bool rx_pending = false;

void queueLine(const std::string& line) {
    portENTER_CRITICAL(&rx_mux);
    rx_line = line;
    rx_pending = true;
    portEXIT_CRITICAL(&rx_mux);
}

bool takeLine(std::string& out) {
    bool fresh = false;
    portENTER_CRITICAL(&rx_mux);
    if (rx_pending) {
        out = rx_line;
        rx_pending = false;
        fresh = true;
    }
    portEXIT_CRITICAL(&rx_mux);
    return fresh;
}

void onTextNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t length, bool) {
    queueLine(std::string(reinterpret_cast<const char*>(data), length));
}

class SecurityCallbacks : public NimBLESecurityCallbacks {
    uint32_t onPassKeyRequest() override { return 0; }
    void onPassKeyNotify(uint32_t) override {}
    bool onSecurityRequest() override { return true; }
    bool onConfirmPIN(uint32_t) override { return true; }

    void onAuthenticationComplete(ble_gap_conn_desc* desc) override {
        const bool encrypted = desc->sec_state.encrypted;
        const bool bonded = desc->sec_state.bonded;
        Serial.printf("BLE auth: encrypted=%d bonded=%d\n", encrypted, bonded);
        if (!encrypted) link_state = LINK_CONNECTING;
    }
};

class ClientCallbacks : public NimBLEClientCallbacks {
    void onConnect(NimBLEClient*) override { connected = true; }
    void onDisconnect(NimBLEClient*) override {
        connected = false;
        text_char = nullptr;
        link_state = LINK_OFFLINE;
        Serial.println("BLE disconnected");
    }
};

bool found_target = false;
NimBLEAddress found_address;

class ScanCallbacks : public NimBLEAdvertisedDeviceCallbacks {
    void onResult(NimBLEAdvertisedDevice* device) override {
        if (device->getName() == TARGET_NAME) {
            found_target = true;
            found_address = device->getAddress();
        }
    }
};

SecurityCallbacks security_callbacks;
ClientCallbacks client_callbacks;
ScanCallbacks scan_callbacks;

void savePeer() {
    if (peer_address.length() == 0) return;
    prefs.putString("peer", peer_address);
    prefs.putUChar("peerType", client->getPeerAddress().getType());
}

bool connectAndSubscribe(const NimBLEAddress& address) {
    if (!client) {
        client = NimBLEDevice::createClient();
        client->setClientCallbacks(&client_callbacks);
        client->setConnectTimeout(5);
    }

    link_state = LINK_CONNECTING;
    Serial.printf("BLE connecting to %s\n", address.toString().c_str());
    if (!client->connect(address)) {
        Serial.printf("BLE connect failed (%d)\n", client->getLastError());
        link_state = LINK_OFFLINE;
        return false;
    }

    link_state = LINK_SECURING;
    // First call bonds with automatic confirmation. Later calls re-encrypt
    // from the LTK stored in NVS, so there is no prompt again.
    const bool secured = client->secureConnection();
    Serial.printf("BLE secureConnection=%d bonded=%d\n", secured, NimBLEDevice::getNumBonds());

    NimBLERemoteService* service = client->getService(SERVICE_UUID);
    if (!service) {
        Serial.println("BLE service A2D0 not found");
        client->disconnect();
        return false;
    }
    text_char = service->getCharacteristic(TEXT_UUID);
    if (!text_char) {
        Serial.println("BLE readings_text A2DA not found");
        client->disconnect();
        return false;
    }
    if (!text_char->subscribe(true, onTextNotify)) {
        Serial.println("BLE subscribe failed");
        client->disconnect();
        return false;
    }

    NimBLEAttValue value = text_char->readValue();
    if (value.length() > 0) {
        queueLine(std::string(reinterpret_cast<const char*>(value.data()), value.length()));
    }

    peer_address = client->getPeerAddress().toString().c_str();
    savePeer();
    link_state = LINK_READY;
    Serial.printf("BLE ready, peer %s\n", peer_address.c_str());
    return true;
}

void tryConnect() {
    last_attempt_ms = millis();

    // First try the remembered bonded peer directly. Fall back to a name scan.
    if (prefs.isKey("peer")) {
        const String saved = prefs.getString("peer", "");
        const uint8_t type = prefs.getUChar("peerType", BLE_ADDR_PUBLIC);
        if (saved.length() > 0 && connectAndSubscribe(NimBLEAddress(saved.c_str(), type))) return;
    }

    link_state = LINK_SEARCHING;
    found_target = false;
    NimBLEScan* scan = NimBLEDevice::getScan();
    scan->setAdvertisedDeviceCallbacks(&scan_callbacks, false);
    scan->setActiveScan(true);
    scan->setInterval(100);
    scan->setWindow(99);
    scan->start(2, false);
    scan->clearResults();
    if (found_target) connectAndSubscribe(found_address);
    else link_state = LINK_OFFLINE;
}

// --- Buttons ---------------------------------------------------------------

enum ButtonEvent { BUTTON_NONE, BUTTON_SHORT, BUTTON_LONG };

struct Button {
    int pin;
    bool last_raw = HIGH;
    bool stable = HIGH;
    uint32_t changed_ms = 0;
    uint32_t pressed_ms = 0;
    bool long_fired = false;

    explicit Button(int button_pin) : pin(button_pin) {}

    ButtonEvent poll() {
        const bool raw = digitalRead(pin);
        const uint32_t now = millis();
        if (raw != last_raw) {
            last_raw = raw;
            changed_ms = now;
        }
        if (raw != stable && now - changed_ms >= 25) {
            stable = raw;
            if (stable == LOW) {
                pressed_ms = now;
                long_fired = false;
            } else if (!long_fired) {
                return BUTTON_SHORT;
            }
        }
        if (stable == LOW && !long_fired && now - pressed_ms >= LONG_PRESS_MS) {
            long_fired = true;
            return BUTTON_LONG;
        }
        return BUTTON_NONE;
    }
};

Button left_button{PIN_LEFT};
Button right_button{PIN_RIGHT};

// --- UI --------------------------------------------------------------------

int totalPages() { return headunit::enabledCount(enabled_mask) + 1; }  // + setup page
bool isSetupPage() { return page == totalPages() - 1; }

int pageUnitIndex() {
    if (isSetupPage()) return -1;
    int seen = -1;
    for (int i = 0; i < headunit::UNIT_COUNT; ++i) {
        if (enabled_mask & (1u << i)) {
            ++seen;
            if (seen == page) return i;
        }
    }
    return -1;
}

void normalizePage() {
    const int count = totalPages();
    if (page >= count) page = count - 1;
    if (page < 0) page = 0;
}

void saveUnits() { prefs.putUShort("units", enabled_mask); }

bool rawMetric(const char* id, float& out) {
    const auto it = readings.values.find(id);
    if (it == readings.values.end()) return false;
    out = headunit::firstNumber(it->second);
    return !std::isnan(out);
}

// Range uses the live engine burn and the last non-zero speed. At rest the
// current-speed range is zero, which is useless as a planning figure, so we
// keep the last speed and label it on screen. This is a display-only
// derivation; the platform's own fuel summary keeps its raw formula.
bool metricValue(int metric, float& out) {
    if (metric == 4) {
        float fuel = 0, burn = 0;
        if (rawMetric("fuelleft", fuel) && rawMetric("burn", burn) && burn > 0.05f &&
            !std::isnan(last_sog_kn)) {
            out = fuel / burn * last_sog_kn;
            return true;
        }
        return rawMetric("range", out);  // fallback before the first fix
    }
    if (metric == 5) {
        float sog = 0, burn = 0;
        if (rawMetric("sog", sog) && rawMetric("burn", burn)) {
            out = headunit::fuelEfficiency(sog, burn);
            return !std::isnan(out);
        }
        return false;
    }
    return rawMetric(GRAPH_IDS[metric], out);
}

void recordHistory() {
    float sog = NAN;
    if (!readings.stale && rawMetric("sog", sog) && sog > 0.1f) last_sog_kn = sog;

    for (int m = 0; m < GRAPH_METRIC_COUNT; ++m) {
        float value = NAN;
        if (!readings.stale) metricValue(m, value);
        history[m][history_head] = value;
    }
    history_head = (history_head + 1) % HISTORY_LEN;
    if (history_count < HISTORY_LEN) ++history_count;
}

void drawCentered(const String& text, int y, int font, uint16_t color) {
    screen.setTextDatum(TC_DATUM);
    screen.setTextColor(color);
    screen.drawString(text, 160, y, font);
}

void drawStatus() {
    const bool stale = rx_seen && (readings.stale || millis() - last_rx_ms > STALE_AFTER_MS);
    const char* label = "NO LINK";
    uint16_t color = TFT_RED;
    if (link_state == LINK_SEARCHING) { label = "SEARCHING"; color = TFT_YELLOW; }
    else if (link_state == LINK_CONNECTING || link_state == LINK_SECURING) { label = "PAIRING"; color = TFT_YELLOW; }
    else if (link_state == LINK_READY) {
        if (!rx_seen) { label = "WAITING"; color = TFT_YELLOW; }
        else if (stale) { label = "STALE"; color = TFT_ORANGE; }
        else { label = "LIVE"; color = TFT_GREEN; }
    }
    screen.setTextDatum(TR_DATUM);
    screen.setTextColor(color);
    screen.drawString(label, 314, 5, 2);
}

void drawSetupList() {
    screen.fillSprite(TFT_BLACK);
    drawCentered("SELECT UNITS", 8, 4, TFT_CYAN);

    // 11 units do not fit on a 170px screen: show a scrolling 7-row window
    // that follows the cursor instead of drawing past the bottom.
    constexpr int rows = 7;
    int first = setup_cursor - rows / 2;
    if (first < 0) first = 0;
    if (first > headunit::UNIT_COUNT - rows) first = headunit::UNIT_COUNT - rows;

    for (int row = 0; row < rows; ++row) {
        const int i = first + row;
        if (i >= headunit::UNIT_COUNT) break;
        const int y = 40 + row * 16;
        const bool selected = i == setup_cursor;
        if (selected) screen.fillRect(0, y - 1, 320, 16, TFT_CYAN);
        const bool on = enabled_mask & (1u << i);
        screen.setTextDatum(TL_DATUM);
        screen.setTextColor(selected ? TFT_BLACK : TFT_WHITE);
        screen.drawString(on ? "[x]" : "[ ]", 8, y, 2);
        screen.drawString(headunit::UNITS[i].title, 48, y, 2);
    }
    screen.setTextColor(TFT_LIGHTGREY);
    if (first > 0) screen.drawString("^", 310, 40, 1);
    if (first + rows < headunit::UNIT_COUNT) screen.drawString("v", 310, 136, 1);
    screen.setTextDatum(BL_DATUM);
    screen.drawString(String(setup_cursor + 1) + "/" + String(headunit::UNIT_COUNT), 6, 168, 1);
    drawCentered("L/R move   hold R toggle   hold L save", 158, 1, TFT_LIGHTGREY);
}

void drawSetupInfo() {
    screen.fillSprite(TFT_BLACK);
    drawCentered("UNIT SETUP", 18, 4, TFT_CYAN);
    drawCentered(String(headunit::enabledCount(enabled_mask)) + " of " +
                     String(headunit::UNIT_COUNT) + " units shown",
                 52, 2, TFT_WHITE);
    drawCentered("Hold LEFT to choose which", 82, 2, TFT_LIGHTGREY);
    drawCentered("units appear on screen.", 100, 2, TFT_LIGHTGREY);
    drawCentered("Short LEFT/RIGHT scrolls.", 124, 2, TFT_LIGHTGREY);
    drawCentered("Hold RIGHT for graphs.", 142, 2, TFT_LIGHTGREY);
}

void drawUnitPage(int unit_index) {
    screen.fillSprite(TFT_BLACK);
    if (unit_index < 0) {
        drawCentered("NO UNITS SELECTED", 50, 4, TFT_YELLOW);
        drawCentered("Hold LEFT to choose units", 90, 2, TFT_LIGHTGREY);
        return;
    }

    const headunit::Unit& unit = headunit::UNITS[unit_index];
    const auto it = readings.values.find(unit.id);
    const bool present = rx_seen && it != readings.values.end();
    const bool stale = rx_seen && (readings.stale || millis() - last_rx_ms > STALE_AFTER_MS);

    drawCentered(unit.title, 32, 4, TFT_CYAN);
    if (!present) {
        drawCentered("--", 76, 6, TFT_DARKGREY);
        drawCentered(rx_seen ? "not in this data" : "waiting for boat data", 126, 2, TFT_LIGHTGREY);
        return;
    }

    const String value = it->second.c_str();
    const int font = value.length() <= 10 ? 6 : (value.length() <= 20 ? 4 : 2);
    drawCentered(value, font == 6 ? 72 : 82, font, stale ? TFT_DARKGREY : TFT_WHITE);
    if (stale) drawCentered("LAST KNOWN VALUE", 126, 2, TFT_ORANGE);
}

void drawGraph() {
    screen.fillSprite(TFT_BLACK);
    drawCentered(GRAPH_TITLES[graph_metric], 26, 4, TFT_CYAN);

    const bool stale = rx_seen && (readings.stale || millis() - last_rx_ms > STALE_AFTER_MS);
    String current_text = "--";
    bool present = false;
    if (rx_seen) {
        if (graph_metric == 4 || graph_metric == 5) {
            float value = 0;
            if (metricValue(graph_metric, value)) {
                current_text = graph_metric == 4 ? String(value, 1) + "nm"
                                                 : String(value, 2) + "nm/L";
                present = true;
            }
        } else {
            const auto current = readings.values.find(GRAPH_IDS[graph_metric]);
            if (current != readings.values.end()) {
                current_text = current->second.c_str();
                present = true;
            }
        }
    }
    drawCentered(current_text, 54, 4, stale ? TFT_DARKGREY : TFT_WHITE);
    if (graph_metric == 4 && present && !std::isnan(last_sog_kn)) {
        float sog = NAN;
        const bool moving = rawMetric("sog", sog) && sog > 0.1f;
        drawCentered(String("at ") + String(last_sog_kn, 1) + "kn" + (moving ? "" : " (last)"),
                     74, 1, TFT_LIGHTGREY);
    }

    constexpr int gx = 40, gy = 86, gw = 272, gh = 58;
    screen.drawRect(gx, gy, gw, gh, TFT_DARKGREY);
    if (history_count == 0) {
        drawCentered("collecting data...", 108, 2, TFT_LIGHTGREY);
        return;
    }

    float min_v = INFINITY;
    float max_v = -INFINITY;
    int valid = 0;
    for (int i = 0; i < history_count; ++i) {
        const int index = (history_head - history_count + i + HISTORY_LEN) % HISTORY_LEN;
        const float value = history[graph_metric][index];
        if (std::isnan(value)) continue;
        min_v = std::min(min_v, value);
        max_v = std::max(max_v, value);
        ++valid;
    }
    if (valid == 0) {
        drawCentered("no data for this metric", 108, 2, TFT_LIGHTGREY);
        return;
    }
    if (graph_metric == 2) {  // fuel level is a percentage
        min_v = 0;
        max_v = 100;
    } else if (min_v == max_v) {
        min_v -= 1;
        max_v += 1;
    } else {
        const float pad = (max_v - min_v) * 0.1f;
        min_v -= pad;
        max_v += pad;
    }

    screen.setTextDatum(TL_DATUM);
    screen.setTextColor(TFT_LIGHTGREY);
    screen.drawString(String(max_v, 1), 0, gy, 1);
    screen.drawString(String(min_v, 1), 0, gy + gh - 8, 1);

    int prev_x = 0, prev_y = 0;
    bool have_prev = false;
    for (int i = 0; i < history_count; ++i) {
        const int index = (history_head - history_count + i + HISTORY_LEN) % HISTORY_LEN;
        const float value = history[graph_metric][index];
        if (std::isnan(value)) {
            have_prev = false;
            continue;
        }
        const int x = gx + (history_count == 1 ? gw / 2 : i * gw / (history_count - 1));
        const int y = gy + gh - 1 -
                      static_cast<int>((value - min_v) / (max_v - min_v) * (gh - 2));
        if (have_prev) screen.drawLine(prev_x, prev_y, x, y, TFT_GREEN);
        else screen.fillCircle(x, y, 2, TFT_GREEN);
        prev_x = x;
        prev_y = y;
        have_prev = true;
    }
}

void drawPage() {
    normalizePage();
    const int total = totalPages();

    screen.setTextDatum(TL_DATUM);
    screen.setTextColor(TFT_WHITE);
    screen.drawString("NMEA 2000", 6, 5, 2);
    drawStatus();

    if (setup_mode) {
        drawSetupList();
    } else if (graph_mode) {
        drawGraph();
    } else if (isSetupPage()) {
        drawSetupInfo();
    } else {
        drawUnitPage(pageUnitIndex());
    }

    screen.setTextColor(TFT_LIGHTGREY);
    screen.setTextDatum(BL_DATUM);
    if (graph_mode) {
        screen.drawString(String(graph_metric + 1) + "/" + String(GRAPH_METRIC_COUNT), 6, 168, 1);
    } else if (!setup_mode) {
        screen.drawString(String(page + 1) + "/" + String(total), 6, 168, 1);
    }
    screen.setTextDatum(BR_DATUM);
    screen.drawString(setup_mode ? "hold L save" : (graph_mode ? "hold R exit" : "hold R graph"),
                      314, 168, 1);
    screen.pushSprite(0, 0);
}

}  // namespace

void setup() {
    Serial.begin(115200);
    pinMode(15, OUTPUT);  // display power; required on battery/external supply
    digitalWrite(15, HIGH);
    pinMode(PIN_LEFT, INPUT_PULLUP);
    pinMode(PIN_RIGHT, INPUT_PULLUP);

    tft.init();
    tft.setRotation(1);
    screen.setColorDepth(16);
    screen.createSprite(320, 170);
    screen.fillSprite(TFT_BLACK);
    drawCentered("Starting...", 70, 4, TFT_WHITE);
    screen.pushSprite(0, 0);

    prefs.begin("headunit", false);
    enabled_mask = prefs.getUShort("units", headunit::defaultMask());
    const uint16_t valid_bits = (1u << headunit::UNIT_COUNT) - 1;
    if (enabled_mask & ~valid_bits) enabled_mask = headunit::defaultMask();
    peer_address = prefs.getString("peer", "");

    NimBLEDevice::init("unoq-headunit");
    // Match the UNO Q's BlueZ agent: DisplayYesNo + automatic confirmation.
    // That produces an authenticated bond, which is what the UNO Q asks for
    // on reconnect. No passkey or button press is needed on either device.
    NimBLEDevice::setSecurityAuth(true, true, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_DISPLAY_YESNO);
    NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
    NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
    NimBLEDevice::setSecurityCallbacks(&security_callbacks);
    NimBLEDevice::setMTU(185);
#ifdef HEADUNIT_CLEAR_BONDS
    NimBLEDevice::deleteAllBonds();
#endif

    Serial.printf("headunit ready, units mask=0x%02x, bonds=%d, self=%s\n", enabled_mask,
                  NimBLEDevice::getNumBonds(), NimBLEDevice::getAddress().toString().c_str());
}

void loop() {
    const uint32_t now = millis();

    std::string line;
    if (takeLine(line)) {
        readings = headunit::parseReadings(line);
        rx_seen = true;
        last_rx_ms = now;
        recordHistory();
        Serial.printf("RX: %s\n", line.c_str());
    }

    if (!connected && link_state != LINK_SEARCHING && link_state != LINK_CONNECTING &&
        link_state != LINK_SECURING && now - last_attempt_ms >= SCAN_INTERVAL_MS) {
        tryConnect();
    }

    const ButtonEvent left = left_button.poll();
    const ButtonEvent right = right_button.poll();

    if (left != BUTTON_NONE) {
        Serial.printf("LEFT %s\n", left == BUTTON_SHORT ? "short" : "long");
    }
    if (right != BUTTON_NONE) {
        Serial.printf("RIGHT %s\n", right == BUTTON_SHORT ? "short" : "long");
    }

    if (setup_mode) {
        if (left == BUTTON_SHORT) {
            setup_cursor = (setup_cursor + headunit::UNIT_COUNT - 1) % headunit::UNIT_COUNT;
        } else if (right == BUTTON_SHORT) {
            setup_cursor = (setup_cursor + 1) % headunit::UNIT_COUNT;
        } else if (right == BUTTON_LONG) {
            enabled_mask ^= static_cast<uint16_t>(1u << setup_cursor);
            saveUnits();
        } else if (left == BUTTON_LONG) {
            setup_mode = false;
            normalizePage();
        }
    } else if (graph_mode) {
        if (left == BUTTON_SHORT) {
            graph_metric = (graph_metric + GRAPH_METRIC_COUNT - 1) % GRAPH_METRIC_COUNT;
        } else if (right == BUTTON_SHORT) {
            graph_metric = (graph_metric + 1) % GRAPH_METRIC_COUNT;
        } else if (right == BUTTON_LONG) {
            graph_mode = false;
        }
    } else if (left == BUTTON_SHORT) {
        const int total = totalPages();
        page = (page + total - 1) % total;
    } else if (right == BUTTON_SHORT) {
        page = (page + 1) % totalPages();
    } else if (right == BUTTON_LONG) {
        graph_mode = true;
    } else if (left == BUTTON_LONG) {
        setup_mode = true;
        setup_cursor = pageUnitIndex();
        if (setup_cursor < 0) setup_cursor = 0;
    }

    static uint32_t last_draw_ms = 0;
    if (now - last_draw_ms >= 100) {
        last_draw_ms = now;
        drawPage();
    }

    static int last_page = -1;
    static bool last_setup = false;
    static bool last_graph = false;
    static int last_metric = -1;
    static uint16_t last_mask = 0;
    if (page != last_page || setup_mode != last_setup || graph_mode != last_graph ||
        graph_metric != last_metric || enabled_mask != last_mask) {
        last_page = page;
        last_setup = setup_mode;
        last_graph = graph_mode;
        last_metric = graph_metric;
        last_mask = enabled_mask;
        Serial.printf("UI page=%d setup=%d graph=%d metric=%d cursor=%d mask=0x%02x\n", page,
                      setup_mode, graph_mode, graph_metric, setup_cursor, enabled_mask);
    }
    delay(5);
}
