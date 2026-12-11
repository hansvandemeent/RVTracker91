# Development notes

How the RVTracker91 application was built: the working method, the hardware
involved, the way things were tested, and how the errors were found. See
`SETTINGS.md` for what the device does and how to operate it.

## What was built

Two firmware applications for one Thingy:91 board:

- **nRF9160** — the sensing and uplink side: BME680 environment readings,
  ADXL362 movement detection, the user button, GNSS fixes, the LTE modem, the
  HTTPS webhook client, the RGB status LED, and the NVS store for the settings.
- **nRF52840** — the user and connectivity side: the USB CDC terminal, the BLE
  link (pairing, log streaming, terminal input, arming by tag proximity), the
  296 KB stored log, and the accelerometer sensitivity setting (stored here,
  applied on the nRF9160).

The two talk over a small line-based UART protocol (`CFG1|`, `LOG|`, `GPS|`,
`SENS|`, `PRESENCE|`, `CLOCK|`). A few modules in `shared/` (wall clock, log
timestamps, wire format) are compiled for both chips.

## Hardware layout

One Thingy:91 board, two firmware applications, and the flows between them
and the outside world:

![Hardware layout](hardware-layout.png)

The inter-chip line protocol on uart0, one text frame per line:

| Frame | Direction | Meaning |
|---|---|---|
| `CFG1\|<id>\|<apn>\|<webhook>\|<fence>` | 52 → 91 | staged settings; validated and saved in NVS |
| `CFGA\|<id>\|<result>` | 91 → 52 | save acknowledgement, the `SAVE` reply |
| `CFGERR` | 91 → 52 | a frame could not be parsed |
| `CFGM\|<apn>\|<webhook>\|<fence>` | 91 → 52 | current settings, the reply to `CFGGET` |
| `CFGGET` | 52 → 91 | ask for the current settings; also sent periodically to re-sync |
| `GPS\|<lat>\|<lon>` / `GPS\|` | 52 → 91 | position simulation on and off |
| `SENS\|<level>` | 52 → 91 | accelerometer sensitivity |
| `PRESENCE\|1\|0` | 52 → 91 | tag or phone seen; drives the armed state |
| `LOG\|<line>` | 52 → 91 | the nRF52840's own log lines |
| `CLOCK\|<secs>\|<tz>` | 91 → 52 | LTE network time, keeps both chips' stamps in step |

The second link, uart1, is one-way: it carries the nRF9160's Zephyr console.
Every log line the nRF9160 produces — its own, and the nRF52840's lines
re-logged with a chip prefix — leaves over this link and reaches the
forwarder on the nRF52840, which fans it out to the three sinks: the USB
live view, the stored log, and the BLE stream. Flashes travel a separate
path: the on-board J-Link OB probe reaches either chip, selected by the SW2
switch.

## Methods

**Iterative on-hardware development.** The main loop was: change a small piece,
build, flash, exercise the feature through the terminal, read the log, repeat.
Features landed one at a time, each as its own git commit, and every change was
verified on the real device before the next one started. There is no simulation
layer; the hardware is the test bench.

**One command interpreter, two transports.** USB and BLE input both feed the
same command ring and the same command thread, guarded by a mutex, so a
command typed over BLE behaves exactly like one typed over USB and both
terminals see the same echo and replies.

**A log pipeline built for diagnosis.** Both chips' logs converge in the
forwarder on the nRF52840 and go to three sinks: the live USB view, the flash
ring store, and the BLE stream. Each sink has its own drop policy (drop-oldest,
never blocking), so a stalled or absent reader cannot take the device down.
The `DEBUGLOG` gate decides between full output and only the lines that
explain an uplink decision; the stored log survives resets, which is what makes
post-mortem debugging possible at all.

**A state machine for the modem.** GNSS and LTE never run at the same time;
the phases (`MODEM_INIT` ... `GNSS_END`, `LTE_START` ... `LTE_END`) advance one
step per loop pass and everything that is due rides along with the next open
session. A forced-location mechanism (button press, hourly refresh, movement)
overrides the normal cycle timing.

**Network time, not a real-time clock.** The board has no battery-backed
clock, so date/time comes from the LTE network (`AT+CCLK?`) once per session
and is advanced by uptime between connections.

## The user's part

The loop was a division of labour between the device owner and the coding
agent (Vibe). The agent wrote the code, traced root causes through the
sources, built, flashed on request and kept the documentation in step. The
user's part was everything the agent cannot reach:

- **Setting direction** — which feature matters next and the concrete
  behaviour: five-minute GNSS cycles, the 0.5 °C and 5% humidity thresholds,
  movement triggering a GNSS fix, trimming the payloads.
- **Hands on the hardware** — flipping SW2 to the chip being flashed,
  reconnecting the probe when it drops off the bus, pressing the button,
  shaking or carrying the tracker, bringing the BLE tag close or taking it
  away, and confirming the flash actions on the host.
- **Running the real-world scenarios** — pairing from the iPad, watching the
  status LED, testing the BLE terminal from a phone, and adapting the Home
  Assistant side to each payload change.
- **Observing and reporting** — reading the terminal and the stored log and
  reporting symptoms verbatim. Most faults in the table below were found
  because an exact log excerpt or an odd behaviour was reported as seen,
  without interpretation.
- **Deciding** — which change is wanted, when to commit, when to flash, and
  whether what the device now does matches what it should do.

## Hardware needed

- Thingy:91 (nRF9160 + nRF52840), micro-USB cable
- Host computer (macOS)
- SEGGER J-Link — the Thingy:91 has an on-board J-Link OB debugger; `west
  flash` reaches both chips through it, selected by the probe's serial number
  and the SW2 switch. An external J-Link can replace it.
- SIM card with an LTE-M/NB-IoT data plan (for GNSS network time and uplinks)
- A Find My style BLE tag whose advertised name is used for arming
- A phone with a BLE terminal app (nRF Connect or Bluefruit Connect) for
  pairing, log streaming and terminal input away from the desk
- A webhook receiver — Home Assistant with a template is what this was tested
  against

## Software tools

Vibe set the environment up end to end: the Nordic Connect SDK, the bundled
toolchains, `nrfutil` and the SEGGER J-Link driver software were downloaded
and installed by the agent, so the host went from a bare machine to a working
build-and-flash setup without manual installation steps. The tools involved:

- **nRF Connect SDK v3.4.2** — Zephyr RTOS, drivers, modem and GNSS
  libraries; the whole build is based on it
- **west** — the SDK meta-tool; `west flash` drives the J-Link
- **ninja** — incremental builds in the `nrf91/build` and `nrf52/build`
  directories
- **Zephyr SDK toolchain** (bundled with the SDK toolchain) — compiler and
  linker
- **nRF Util (`nrfutil`)** — performs the actual programming, verification
  and reset over the J-Link
- **SEGGER J-Link software** — the driver layer `nrfutil` uses to talk to
  the debugger
- **nRF Connect for Desktop (Programmer)** — GUI alternative for flashing
  and full chip erases
- **A serial terminal with DTR control** (e.g. screen, minicom, or the
  VS Code serial monitor) — the USB console only opens with DTR asserted
- **git** — one commit per feature

## Building and flashing

Two separate build directories, one per chip:

```
cd nrf91/build && ninja        # incremental build, nRF9160
cd nrf52/build && ninja        # incremental build, nRF52840
west flash -d <build dir> --domain nrf91   # or nrf52
```

Flashing needs the SW2 switch set to the chip being flashed; a
`WrongFamily` error from the probe means the switch is on the other side. The
probe can also drop off the bus entirely — unplug and reconnect, then retry.
Flashing one chip does not erase the settings or the stored log of the other;
a full chip erase does.

## Testing

There is no host-side unit test framework; testing is on-hardware and manual,
but everything needed for it is exposed as a terminal command:

- `HELP` and `SHOW` to see state; `DEBUGLOG 1` for full logging, `LOG` and
  `CLEARLOG` for the stored log across resets.
- `GPS <lat> <lon>` simulates a position, so location uplinks, the fence and
  the Home Assistant side can be tested without moving or waiting for a GNSS
  fix.
- `SENSITIVITY 1-10` plus a walk or a shake tests movement detection end to
  end; `FENCE` plus the GPS simulation tests geofence violations without
  travel.
- `PAIR` plus the phone tests the whole BLE chain: pairing window, passkey,
  log streaming, and commands typed from the phone.
- The webhook side is verified from Home Assistant: the payload shape, the
  sensor updates, and the HTTP 2xx reply the device logs as
  `Webhook accepted`.
- Timing behaviour (five-minute cycles, hourly sends, cooldowns) is checked by
  reading the log: every send decision and every skip is logged with a
  timestamp, and LTE network time keeps the stamps comparable between chips.

## How errors were found

The log is the primary instrument. A fault is first reproduced through the
console commands, then the code path is read end to end until the cause shows
up, then the fix is verified by re-running the same scenario. Some real
examples from this development:

| Symptom | Found via | Root cause | Fix |
|---|---|---|---|
| LTE uplink failed with "environment out of bounds" | alert line in the log | unvalidated sensor sample | bounds guard before sending |
| Red LED stayed lit after a successful send | observation plus log sequence | error flag only ever set, never cleared | clear on webhook success |
| Passkey never visible | silent pairing | quiet log mode filtered it out | `BLE pairing` added to the reason markers |
| `BLE security request failed: -12` | log on every connect attempt | stale bond slots blocked new pairing | more bond slots plus overwrite-oldest |
| Keystrokes lost during long replies | `usb_cdc_acm: Ring buffer full` warning | 256-byte input ring too small | 4 KB ring |
| Timestamps stuck at device uptime | constant offset between the two chips' stamps | network time never parsed | widened the `+CCLK?` parser, made the sync warning visible |
| Passkey glued to the previous line | merged line in the log stream | the quiet-mode gate delivered lines without a linefeed | gate emits `\r\n` after each delivered line |
| `CLEARLOG` reported failure while the log was erased | command reply did not match reality | return code mishandling | fixed the reported result |
| Corrupted stored lines after byte drops | torn lines in `LOG` output | partial lines kept after ring-buffer drops | keep forwarded lines intact, drop cleanly |

Two patterns kept recurring: buffer sizes that are fine at a desk but too small
under radio bursts, and filters that hid exactly the lines needed to debug
themselves. The countermeasures — generous rings with explicit drop policies
and a visible log line for every decision — are the reason later faults could
be diagnosed from the log alone.

## What can be done better

- **Host-side unit tests.** The pure logic — wire-format and fence parsing,
  JSON building, the log gate — is portable C and could run on the host in
  seconds; today everything is exercised on hardware only.
- **A scripted smoke test.** The console commands already cover every
  subsystem; a serial-driven script could run the checklist after each flash
  instead of by hand, one command per feature and a check of the reply.
- **Build identification.** The running firmware carries no version; a git
  hash logged at boot would make "what is flashed" unambiguous.
- **Power measurement.** The GNSS/LTE duty cycle was tuned by behaviour, not
  by numbers; a profiling run with a power analyser (e.g. PPK2) would show
  what the five-minute cycle really costs and whether it is right for battery
  life.
- **Structured events instead of marker matching.** The quiet-mode gate
  decides by substring search over log lines; explicit log attributes would
  be more robust — twice an important line was invisible because its marker
  was missing.
- **Clock fallback.** When the network does not broadcast time, the stamps
  stay on device uptime; an SNTP fallback or a `SETTIME` command is still
  open.
