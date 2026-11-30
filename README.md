# Flightcard

A small always-on display that shows the most interesting aircraft flying near
you, plus a clock. It runs on a Raspberry Pi Pico 2 W with a Pimoroni Pico
Display Pack 2.8 and uses the public [adsb.fi](https://adsb.fi) feed over WiFi;
no API key is required. This repository contains the C / FreeRTOS firmware.

## Requirements

- Raspberry Pi Pico 2 W and Pimoroni Pico Display Pack 2.8 (PIM715)
- Micro-USB data cable and a 5 V, ≥ 1 A supply
- CMake 3.13+, Ninja, the Arm GNU toolchain, and Python 3
- [Pico SDK](https://github.com/raspberrypi/pico-sdk) 2.2.0 or 2.3.1
- [FreeRTOS-Kernel](https://github.com/FreeRTOS/FreeRTOS-Kernel) V11.2.0
- [LVGL](https://github.com/lvgl/lvgl) v9.3.0

Clone the dependencies outside this repository:

```bash
git clone --branch 2.3.1 --recurse-submodules --shallow-submodules \
  https://github.com/raspberrypi/pico-sdk.git ~/pico-sdk

git clone --branch V11.2.0 \
  https://github.com/FreeRTOS/FreeRTOS-Kernel.git ~/FreeRTOS-Kernel
git -C ~/FreeRTOS-Kernel submodule update --init --depth 1 \
  portable/ThirdParty/Community-Supported-Ports

git clone --branch v9.3.0 https://github.com/lvgl/lvgl.git ~/lvgl
```

## Build

```bash
cmake -S . -B build -G Ninja \
  -DPICO_SDK_PATH="$HOME/pico-sdk" \
  -DFREERTOS_KERNEL_PATH="$HOME/FreeRTOS-Kernel" \
  -DLVGL_PATH="$HOME/lvgl"

cmake --build build -j 8
```

The result is `build/flightcard.uf2`.

Optional first-boot WiFi and location defaults can be supplied at configure
time with `FC_WIFI_SSID`, `FC_WIFI_PASSWORD`, `FC_HOME_LAT`, `FC_HOME_LON`,
`FC_TIMEZONE`, `FC_RADIUS_KM`, and `FC_MAX_ALT_FT`. Saved CLI settings override
these defaults. Do not share a build directory or UF2 made with real
credentials.

## Flash

1. Hold **BOOTSEL** while plugging in the board.
2. Copy `build/flightcard.uf2` to the `RPI-RP2`/`RP2350` drive, or run:

```bash
picotool load -x build/flightcard.uf2
```

Reflashing preserves the provisioned settings.

## Provision

Connect the board normally and open the USB serial port:

```bash
screen /dev/ttyACM0 115200
```

Then set the WiFi network, location, and options:

```text
set wifi <ssid> <password>
set home <latitude> <longitude>
set tz Europe/London
save
reboot
```

Time zones use IANA names such as `America/New_York`, `Asia/Tokyo`, or
`Australia/Sydney`; fixed offsets such as `UTC+05:30` also work.

Use `help` for all CLI commands and `show` to inspect the current config and
network state. The helper script can provision without putting the password in
shell history:

```bash
python3 tools/provision.py --port /dev/ttyACM0 \
  --lat 40.7128 --lon -74.0060 --tz UTC
```

Use `python3 tools/provision.py --show` to read the config without changing it.

For display testing without WiFi, use `set demo 1`, `save`, `reboot`.

## Controls

- **A / B**: backlight brightness up/down in 0.05 steps (0.05–0.50).
- **X**: toggle the cabin and amber colour palettes.
- **Y**: toggle the on-screen network debug log.

## Tests

```bash
make -C tests run
```

## Data and license

ADS-B data comes from [adsb.fi](https://adsb.fi); type and route enrichment
comes from [adsbdb](https://adsbdb.com). The B612 fonts are licensed under the
SIL Open Font License; see `assets/fonts/OFL.txt`. The firmware is MIT licensed;
see `LICENSE`.
