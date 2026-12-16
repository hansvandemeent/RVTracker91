# RVTracker for Thingy:91

This repository contains two independently built applications for the original
Nordic Thingy:91. The nRF9160 reads sensors and posts readings as JSON to a
configurable HTTPS webhook over LTE. The nRF52840 runs the Bluetooth LE presence
service, forwards the nRF9160 logs to its USB CDC serial port, and hosts a
terminal for configuration commands.

## Repository layout

- `nrf91/`: nRF9160 tracker application, board overlay, and its sysbuild
  settings.
- `nrf52/`: nRF52840 companion application, board configuration, and its
  bootloader settings.
- `shared/`: the UART configuration protocol shared by both applications.

![Block diagram of the Thingy:91: the nRF52840 with USB CDC, BLE and the
stored log, the nRF9160 with the sensors, GNSS and LTE, the uart0 data link
and uart1 console link between them, and the HTTPS
webhook.](docs/hardware-layout.png)

The nRF9160 exchanges configuration, presence, and log messages with the
nRF52840 on UART0 at 115200 baud. The nRF9160 also sends its logs over UART1;
the nRF52840 forwards that output to its USB CDC serial port. The nRF52840
sends its own logs to the nRF9160 over UART0, which re-logs them on its
console, so one USB serial port shows logs from both chips. Enable DTR in the
serial terminal; messages sent while the terminal is disconnected may be lost.

## Terminal commands

The USB CDC serial port accepts newline-terminated commands (press Enter after
each command). `docs/SETTINGS.md` describes every command in detail.

- `HELP`: list the commands.
- `SHOW`: print the current settings.
- `APN <value>`: stage the LTE access point name; `APN` without a value
  uses the network default.
- `WEBHOOK <url>`: stage the HTTPS webhook URL; see `docs/SETTINGS.md` for the
  accepted format.
- `FENCE <radius>`: stage the geofence radius in metres; the fence centre
  is learned from the tracker's own fixes. `FENCE` without a value clears
  the fence.
- `TAG <name>`: store the advertised name of the BLE tag that keeps the
  tracker disarmed; `TAG` without a value stops scanning.
- `FORCEARM 1|0`: force the armed state; Bluetooth switches off while
  forced and presence reports cannot disarm the tracker. Bare `FORCEARM`
  shows the current state.
- `GPS <lat> <lon>`: simulate the position in degrees, replacing the GNSS
  search; the simulated position follows the same send rules as a fix. Bare
  `GPS` stops the simulation.
- `DEBUGLOG 1|0`: deliver every log line when 1; when 0 only the LTE send
  reasons, skipped-send warnings and inside-the-fence fix notes.
- `SENSITIVITY 1-10`: movement threshold; 1 large movements and shocks,
  10 little movements.
- `SAVE`: validate the staged settings and save them on the nRF9160. The
  command reports whether the nRF9160 confirmed the write to its flash.
- `PAIR`: allow a new Bluetooth LE device to pair for a limited time (60
  seconds by default). The six-digit pairing passkey is shown in the log.
- `LOG`: print the stored log lines, oldest first.
- `CLEARLOG`: erase the stored log lines.

Settings are stored in the nRF9160's internal flash and survive normal resets
and ordinary application flashing.

## Status lights

The Thingy:91 RGB LED and user button are connected to the nRF9160. The LED
stays dark during normal operation, armed and disarmed alike. A short button
press requests an environmental sample and shows the current indication
brightly until the readings and the location have been delivered to the
webhook. Errors always show bright red. The indications:

- Red: error.
- Solid green: idle.
- Blinking yellow: connecting to LTE.
- Solid yellow: LTE connected.
- Blinking white: GNSS searching.
- Solid white: GNSS fix.

LTE-connected and GNSS-fix indications remain visible for at least two
seconds even if the modem moves on. GNSS acquisition alternates with LTE
uploads; see `docs/SETTINGS.md` for timing.

## Home Assistant

`home-assistant/rvtracker.yaml` holds a ready-made configuration: an
automation that receives the tracker's webhook POSTs and re-fires them as
events, and template sensors for temperature, relative humidity, pressure,
battery voltage, location, armed state and movement. The automation's
webhook id lives in `home-assistant/secrets.yaml`, which is not committed,
and must match the path of the saved URL (see `docs/SETTINGS.md` for the payload
formats). A dashboard built on those sensors shows the route on a map with
a replay slider next to the current readings:

![Home Assistant dashboard for the tracker: a map of a route from Breukelen
to Maarssendorp with numbered fixes and a 26 hour replay slider, tiles for
the armed status (Forced), 23.6 °C temperature, 54 % relative humidity,
1020 hPa pressure and a 4.4 V battery, and a footer counting 38 points over
18.6 km from Tuesday 09:04 to Wednesday 08:39.](docs/Home%20Assistant%20screen.png)

The map is `home-assistant/trail-card.js`, a custom Lovelace card ("Trail
card") that shows the location history of an entity with latitude and
longitude attributes, such as the `RVTracker Location` sensor. It draws the
trail on OpenStreetMap tiles from blue (oldest) to red (newest), with
arrows for the direction of travel and a numbered dot per fix; the popup of
a dot shows the time and, reverse-geocoded from OpenStreetMap, the street
and city. The slider on the card picks how many hours of history to draw,
up to `max_hours`, and the line below reports the point count, the total
distance and the period. Fixes less accurate than `max_accuracy` (100 m by
default) are skipped, as are points closer than `min_distance` (25 m by
default) to the previous one. Install it as a JavaScript module resource:
copy the file to `config/www/` and point a dashboard resource at
`/local/trail-card.js`. The card ships a visual editor for its options
(`entity`, `hours`, `max_hours`, `min_distance`, `max_accuracy`, `height`,
`geocode`, `font_size`, `show_info`).

## Boot and ownership

The two chips are flashed independently with an external debug probe; set the
Thingy:91 SWD selection switch (SW2) to the chip being programmed before
connecting the probe.

- **nRF9160:** MCUboot verifies and loads TF-M and the signed non-secure
  application. The modem library requires the `thingy91/nrf9160/ns` target.
  MCUboot uses the board's default 420 KiB internal slots; the device settings
  live in a 8 KiB sector at the end of the internal flash. The SDK example
  signing keys are for development, not production security.
- **nRF52840:** MCUboot uses the board's default internal slots. Replacing the
  factory connectivity bridge firmware removes the USB-to-SWD bridge, so
  program both chips with an external debug probe. The nRF52840 can still be
  reflashed over USB through its MCUboot serial bootloader.

Do not enable SPI3 on both chips: on the Thingy:91 it is wired to the
accelerometers on the nRF9160 side. The nRF9160 application does not use the
SPI bus unless an accelerometer is enabled with
`CONFIG_APP_SENSOR_ACCELEROMETER`.

The nRF9160 owns the shared peripherals it needs: the RGB LED (PWM0), the user
button, the BME680 (I2C2), and both UARTs. UART0 carries inter-chip control
messages and nRF52 logs to the nRF9160; UART1 carries nRF9160 log output back
to the nRF52840 for USB CDC forwarding.

The nRF52840 advertises a BLE service as `rvtracker91`. To enroll a phone, send
`PAIR` on the terminal, then connect from a BLE app on the phone and enter
the six-digit pairing passkey shown in the device log. Only an authenticated
connection from a bonded device disarms the tracker. Pairing new devices is
rejected outside the pairing window. A dedicated iPhone app is still needed
for reliable background reconnection; iPhone Bluetooth Settings is not a
general BLE scanner.

The tracker starts armed and returns to armed when the trusted connection is
lost, or when nRF52 presence reports stop. State changes are logged and queued
for the webhook as an `armed` JSON field: `A` armed, `D` disarmed, `F` force
armed. The queue is held in RAM
and has 32 entries, so a reset or a full queue can lose undelivered changes.

## Build and flash

The working baseline was built with nRF Connect SDK 3.4.x and its matching
toolchain. From the repository root, in an SDK toolchain environment:

```
west build --sysbuild -b thingy91/nrf52840 -d nrf52/build nrf52
west build --sysbuild -b thingy91/nrf9160/ns -d nrf91/build nrf91
```

Select the corresponding chip on the debugger (SW2) before each flash. For a
previously provisioned device, flash the application and bootloader domains
without rewriting UICR provisioning. For example:

```
west flash -d nrf52/build --domain mcuboot
west flash -d nrf52/build --domain nrf52

west flash -d nrf91/build --domain mcuboot
west flash -d nrf91/build --domain nrf91
```

For a freshly erased device, the relevant first-stage bootloader must also be
flashed. A normal page erase cannot replace existing UICR provisioning on the
nRF9160; a recovery/full erase clears user flash and UICR, so only use it when
reprovisioning is intended. The nRF52 and nRF91 builds must be flashed to
their respective chips, never as one combined flash.
