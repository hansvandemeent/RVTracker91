# Version history

One entry per released version, added when the project owner provides its
description; ordinary commits do not bump the version.

## 1.0.0

First documented release of the RVTracker91 firmware.

- nRF9160: BME680 environment readings (armed: 0.5 °C, 5 % humidity or 2 %
  pressure change, otherwise once per hour or after a button press),
  ADXL362 movement detection with `SENSITIVITY 1-10`, GNSS fixes in a
  five-minute cycle with movement- and fence-triggered fixes, and HTTPS
  webhook uplinks with trimmed JSON payloads (`t`/`h`/`p`/`b`,
  `lat`/`lon`, `a`, `m`).
- nRF52840: USB CDC and BLE terminal as one shared console, live and stored
  log (296 KB flash ring) behind the `DEBUGLOG` gate, and arming by BLE tag
  name or by the identity of a paired phone, up to four phones.
- LTE network time keeps both chips' log stamps in step; dates are logged
  after a reboot and at midnight, times otherwise.
- Status LED dark in the armed and disarmed state alike, errors bright red;
  a short button press forces an environment and location send and shows the
  indication until both are delivered.
- Terminal commands for `APN`, `WEBHOOK`, `FENCE`, `TAG`, `SENSITIVITY`,
  `DEBUGLOG`, `GPS` simulation, `PAIR`, `LOG`, `CLEARLOG` and `SAVE`; see
  `SETTINGS.md`.
- Home Assistant webhook automation and sensor templates in
  `home-assistant/rvtracker.yaml`.

## 1.1.0

- nRF9160: the BME680 is sampled every fifteen minutes instead of five; a
  sample that stays within the bounds is logged as `Environment within
  limits` (delivered only with `DEBUGLOG 1`), and a fix that lands outside
  the learned fence logs its distance from the centre like an inside fix.
- nRF52840: the quiet-mode gate delivers the outside-the-fence fix notes
  alongside the inside ones.
- README: a Home Assistant section with a dashboard screenshot; see
  `home-assistant/rvtracker.yaml`.
