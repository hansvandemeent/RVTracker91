# Device settings

Open the USB CDC serial port of the nRF52840 (enable DTR) and type commands,
pressing Enter after each. Every command also works in a paired BLE terminal
(see [Log over Bluetooth](#log-over-bluetooth)). Settings must use printable
ASCII. Saving requires a valid webhook URL; the APN and fence are optional.

## Commands

`HELP` lists these commands and `SHOW` prints the current settings.

- `APN <apn>` — stages the access point name. `APN` without a value clears
  the staged APN so the network default is used.
- `WEBHOOK <url>` — stages the webhook URL; a value is required.
- `FENCE <lat> <lon> <radius>` — stages the geofence in degrees and metres,
  for example `FENCE 52.1 5.1 200`. `FENCE` without values clears the staged
  fence.
- `SAVE` — validates the staged APN, webhook and fence and saves them on the
  nRF9160.
- `TAG <name>` — stores the advertised name of the BLE tag that keeps the
  tracker disarmed, for example `TAG FnR 6ATAG72R`. `TAG` without a value
  stops scanning and leaves the tracker armed.
- `SENSITIVITY 1-10` — sets how easily the movement sensor reacts: 1 reacts
  to large movements and shocks only, 10 to little movements.
- `DEBUGLOG 1` / `DEBUGLOG 0` — chooses whether every log line is delivered
  or only the LTE send decisions and warnings; 0 is the default.
- `GPS <lat> <lon>` — simulates the position in degrees so the tracker
  uplinks it without a GNSS search. Bare `GPS` stops the simulation and
  searches again.
- `PAIR` — opens the BLE pairing window for a limited time.
- `LOG` — prints the stored log lines, oldest first.
- `CLEARLOG` — erases the stored log.

`TAG`, `SENSITIVITY`, `DEBUGLOG` and `GPS` take effect immediately and are
stored on the nRF52840; `SAVE` is not needed for them. The staged `APN`,
`WEBHOOK` and `FENCE` values are only stored after `SAVE`.

## Saving and storage

The commands run on the nRF52840 and forward changes over the UART link. The
nRF9160 acknowledges a save after writing the settings to NVS in its internal
flash. `SAVE` reports a timeout if it cannot confirm the save; in that case
run `SHOW` to check the staged fields. Settings survive normal resets and
ordinary application flashing, but a full erase removes them. Settings saved
before the webhook change are discarded at first boot and must be entered
again. The nRF9160 application can retrieve them with `config_store_get()` in
`nrf91/src/config_store.h`.

An APN change reconnects the modem; webhook changes are used on the next
sample. After saving an APN or webhook, LTE starts in the background. The
modem APN is read back after it is configured, and its registration and cell
changes are logged.

## Webhook URL

The webhook URL must have the form `https://host/path`, optionally
`https://host:port/path`. The host uses letters, digits, dots and hyphens; the
path starts with `/` and cannot contain spaces or control characters. The
uplink uses HTTPS with certificate verification against the Let's Encrypt root
certificates (ISRG Root X1 and X2), which the application provisions into the
modem on first boot.

## Arming by BLE proximity

The tracker arms and disarms by BLE tag proximity. While the tag set with
`TAG <name>` is seen in nearby advertisements the tracker is disarmed, and
once no advertisement has been seen for 30 seconds it arms again. Letter case
is ignored when matching. Find My style tags advertise every few seconds, so
a nearby tag is usually registered within seconds. The name is stored on the
nRF52840, survives resets, and takes effect immediately; `SHOW` displays it.

A paired phone works as a second presence source. When a phone pairs during
the `PAIR` window, the tracker remembers its pairing identity address; `SHOW`
lists every known phone as `Phone`. Afterwards the tracker treats an
advertisement from any of those phones like a tag sighting and stays disarmed
while it is seen. Several phones can be paired, each during its own `PAIR`
window; the tracker remembers up to four. The phone
never has to connect: its background advertisements carry a rotating address,
but the tracker resolves them against the stored bond. Be aware that iOS
advertises mainly while the screen is on; a phone in a pocket with the screen
off does not keep the tracker disarmed. Keeping a BLE terminal app connected
to the tracker always counts as presence.

## Log

All log lines from both processors are stored in a dedicated 296 KB flash
partition on the nRF52840, in the armed and the disarmed state alike. The ring
keeps roughly the last 1250 lines and survives resets and ordinary application
flashing. `LOG` prints the stored lines, oldest first, and `CLEARLOG` erases
the stored log; both run at once, the live log keeps streaming while `LOG`
prints.

`DEBUGLOG 1` delivers every log line to the terminal and the stored log;
`DEBUGLOG 0` (the default) delivers only the lines that explain an LTE send
decision and the skipped-send warnings. The choice survives resets and `SHOW`
displays it.

Log timestamps come from the LTE network: the modem reads the date and time
after it registers and again on every further LTE connection, and the log
shows it once it has synced. The date is logged with the first entry after a
reboot and when the day rolls over at midnight; every other entry shows the
time only. Before the first LTE connection the timestamps show the uptime
wrapped into a 24 hour clock. On the nRF91 the timestamp is followed by `[A]`
or `[D]`, the current armed or disarmed state.

## Log over Bluetooth

The live log also streams over Bluetooth: the tracker advertises the Nordic
UART Service, and a paired phone that subscribes to its TX characteristic
receives the same lines the USB terminal gets, following the `DEBUGLOG`
choice. Pair first (open the window with `PAIR`), then connect with a BLE
terminal app such as nRF Connect or Bluefruit Connect and subscribe to the
log characteristic. Commands typed in a BLE terminal run like the USB ones:
both terminals are one shared console, echoes and replies appear on both. If
the phone falls behind, the oldest lines are dropped on the air; the stored
log keeps everything.

## Environment readings

The nRF91 samples BME680 temperature, relative humidity and pressure every
five minutes. While armed, it queues all three readings when one of the
following changes relative to the last successfully delivered readings:

- temperature by at least 0.5 °C
- relative humidity by at least 5 percentage points
- pressure by at least 2%

While armed, the readings are also queued at least one hour after the last
successful environmental upload, and after a short button press. When
disarmed, readings are sent only after a short button press. Failed uploads
remain pending and are retried after 30 seconds, and the comparison baseline
changes only after the webhook accepts the readings. The baseline and pending
readings are held in RAM and are lost on reset.

## Uplink payloads

Once LTE is registered and a webhook URL has been saved, the readings are
posted as JSON over HTTPS. The payload kind is recognizable by its fields:

* `{"t":21.4,"h":44,"p":101260,"b":3.85}` — environment: temperature in
  degrees Celsius with one decimal, relative humidity in whole percent, air
  pressure in whole pascals, battery voltage in volts. `t` is always
  present; `h`, `p` and `b` only when measured.
* `{"lat":52.0905,"lon":5.1214}` — location
* `{"a":1}` — armed (1) or disarmed (0)
* `{"m":1}` — movement detected

Home Assistant accepts any JSON body on a webhook trigger; an automation can
read the fields with `trigger.json`. A ready-made configuration for the
sensors, including the automation that feeds them, lives in
`home-assistant/rvtracker.yaml`; the automation's webhook id is kept in
`home-assistant/secrets.yaml`, which is not committed, and must match the
path of the saved URL. A webhook POST only succeeds with an HTTP
2xx response. LTE registration or GNSS acquisition can delay an upload.

## Movement

The nRF91 watches the ADXL362 accelerometer and compares consecutive readings
roughly once per second. When the change between two readings exceeds the
movement threshold set with `SENSITIVITY`, the tracker logs
`Movement detected` and latches a moved flag until the acceleration goes
quiet again. While armed, the flag is uplinked as `{"type":"m","m":1}` at
once; a continued movement is not re-sent until the acceleration has been
quiet in between, and after a moved uplink the next movement-triggered send
waits five minutes. While armed, movement also triggers an immediate GNSS fix
attempt instead of waiting out the five-minute cycle; the fence and change
filters still decide whether the resulting location is sent. Every detected
movement is logged, including bursts the five-minute cooldown skips; a button
press still delivers a latched movement right away. While disarmed the
uplink is skipped with a warning and the flag is delivered with the next
button-press send.

## GNSS and LTE cycle

The modem alternates between GNSS acquisition and LTE uploads; they are not
active together. Each cycle attempts a GNSS fix and then opens a short LTE
session when something is due to send; a cycle with nothing to send skips the
session and the modem stays off the network until the next send, state
change, or movement alert. GNSS attempts start at least five minutes apart.
The first fix has a 180-second timeout and later attempts have a 60-second
timeout, adjustable with `CONFIG_APP_GNSS_FIRST_FIX_TIMEOUT` and
`CONFIG_APP_GNSS_FIX_TIMEOUT`.

The environment upload goes first, then the device attempts a GNSS fix and
sends the location; the location travels in the same LTE session when a fix
is already in hand, otherwise in a second session. While armed, environment
and location are sent:

- at least once per hour, bypassing the change filters
- after a short button press, bypassing the change filters
- when the fix is outside the fence saved with `FENCE`; the position is
  re-checked every five minutes
- without a fence, when the fix is more than 100 metres from the last
  delivered location (`CONFIG_APP_GNSS_LOCATION_CHANGE_FILTER=y`, the
  default)

While disarmed, both are sent only after a short button press; timed sends
and the five-minute forced retry are skipped, and a warning is logged when a
timed send is skipped. A button press during an ongoing GNSS search aborts
the search, sends the measurements first, and restarts the search afterwards.
An armed or disarmed change re-checks the position and takes a fresh sensor
reading immediately. A missing fix or LTE connection can delay reports; while
armed, a forced update that cannot get a fix is retried every five minutes.
The location baseline is lost on reset.

## Status LED

The RGB status LED stays dark and shows no activity, in the armed and the
disarmed state alike, so the tracker does not reveal LTE or GNSS work; errors
still show bright red. A short button press sends the environment and
location immediately and keeps the LED bright until both have been delivered
to the webhook.
