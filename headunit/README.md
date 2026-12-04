# T-Display-S3 head unit

Read-only BLE cockpit display for the UNO Q. It subscribes to the
`readings_text` characteristic (A2DA) and shows one selected quantity per
page. It never writes to the boat's CAN bus, or to any BLE characteristic.

## Controls

| Action | Result |
|---|---|
| Short press left (GPIO0 / BOOT) | Previous page / graph metric |
| Short press right (GPIO14 / user) | Next page / graph metric |
| Hold right | Toggle graph mode |
| Hold left (normal pages) | Enter unit selection |
| In selection: short left/right | Move cursor |
| In selection: hold right | Toggle the highlighted unit |
| In selection: hold left | Save and return |

Graph mode plots the last two minutes of RPM, coolant, fuel level, fuel
burn (L/h), range and fuel efficiency (nm/L). Fuel burn, remaining litres, endurance and
range come from the UNO Q's derived fuel summary and are appended to the
`readings_text` feed, so the display does not need the Web API.

The chosen units persist in the display's NVS flash. BLE bonds persist on
both the display (NimBLE NVS) and the UNO Q (BlueZ), so the first connection
pairs without a prompt and later connections reconnect without one.

Do not hold GPIO0 while powering or resetting the board: it is the ESP32-S3
boot-strapping pin and would enter download mode.

## Build and flash

```sh
python3 -m venv ~/.venvs/pio
~/.venvs/pio/bin/pip install platformio
~/.venvs/pio/bin/pio run -d headunit
~/.venvs/pio/bin/pio run -d headunit -t upload --upload-port /dev/cu.usbmodem21101
```

Host-side parser/selection checks:

```sh
sh headunit/test/run.sh
```

The Arduino-ESP32 platform is pinned to 2.0.9 (PlatformIO espressif32 6.3.2)
because LilyGO's wiki warns that TFT_eSPI breaks above Arduino-ESP32 2.0.14.
