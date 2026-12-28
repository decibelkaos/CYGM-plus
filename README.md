# CYGM+

CYGM+ is the 3.5-inch version of [CYGM](https://github.com/decibelkaos/CYGM): a glucose display for the
desk or the bedside, with a larger, sharper and smoother touch screen, a speaker that talks, and a
battery that lasts a working day. It reads what your CGM system already shares (Dexcom Share,
LibreLinkUp or Nightscout) and shows it, with alarms.

**Status: beta.** The current build is on the [releases page](https://github.com/decibelkaos/CYGM-plus/releases).
What it is, what it costs and how to build one: [cygm.me/plus](https://cygm.me/plus/).

**CYGM+ is an experimental secondary display.** It is not FDA-cleared and has not
been clinically validated. Do not use it to make treatment decisions, and keep your usual way of getting
alarms.

## The two devices

| | CYGM | CYGM+ |
|---|---|---|
| Screen | 2.8-inch, 320x240 | 3.5-inch, 480x320 |
| Board | JC2432W328C (ESP32, no PSRAM) | JC3248W535C (ESP32-S3, 16 MB flash, 8 MB PSRAM) |
| Firmware | [decibelkaos/CYGM](https://github.com/decibelkaos/CYGM), versions 1.x | this repository, versions 2.x |
| Status | released | beta |
| Install | browser installer at cygm.me | tester page, then updates over Wi-Fi |

The two share the idea, the look and the alarm rules. They do not share firmware: CYGM+ is a new code
base built around a strict split between a core that owns data, alarms and storage, and a screen layer
that only draws.

## Hardware

| Part | Detail |
|---|---|
| Board | Guition JC3248W535C: 3.5-inch 480x320 capacitive touch display on an ESP32-S3, with a battery charger and a mono class-D amplifier on board |
| Battery | 3.7 V 3000 mAh lithium cell on the 2-pin 1.25 mm JST battery socket (the same cell CYGM uses). About ten hours from a full charge at full brightness with Wi-Fi on |
| Speaker | 25x40 mm, 4 ohm, 3 W, on the 2-pin 1.25 mm JST speaker socket |

**Mind the two sockets.** The battery and the speaker use the same size of plug. The battery goes only in
the battery socket; a battery on the speaker socket destroys the amplifier.

The button on the back belongs to the charger chip, not to the processor: it switches a powered-off board
on, and the firmware cannot see it. The board's own reset and boot keys are not reachable in a case.
The pin map is in [main/board_config.h](main/board_config.h).

## What it does

- **Glucose at a glance.** A large value with its change, a trend arrow, the age of the reading and a
  chart, from Dexcom Share, LibreLinkUp or Nightscout. A second home layout adds a weather card for
  your place.
- **Alarms.** Urgent low (always on), low, high, urgent high, predicted low and no data, with quiet
  hours, snooze, escalation and a choice of sounds. A silent or switched-off alarm is always named in
  words on the screen.
- **Spoken weather.** Tap the weather card and the unit says the time, the date, the conditions and the
  forecast in a natural voice.
- **Settings on the device.** A first-run wizard (Wi-Fi, place, glucose service, units, alarms) and a
  Settings area: tiles for each alarm, large minus and plus keys, or tap a number and type it. The
  on-screen keyboard drops shift after one letter, locks capitals on a double tap, and shows the key
  under your finger in a preview bubble.
- **Updates over Wi-Fi.** The unit looks for a new version shortly after it starts and then once a day,
  and installs only when you hold Install on the Update page. A failed update changes nothing, and a
  new version that does not start properly is rolled back at the next restart.
- **Battery.** A percent that follows a measured discharge curve, a bolt while a computer is charging
  it, and a battery-only log that survives a flat battery.
- **Restart and Power off.** Restart is under Settings, System. Power off is the power icon at the top
  right of Settings: hold the red button for two seconds. Tap the screen twice to switch it on again.
  Alarms do not sound while it is off.
- **A boot animation** in the glucose zone colours.

## Install and update

Install over USB from [cygm.me/plus](https://cygm.me/plus/) (Chrome or Edge on a computer). That first install erases the unit. From build 2.0.16 on, every later version arrives over
Wi-Fi and keeps your Wi-Fi, sign-in, settings and alarms: Settings, System, Update, Check now, hold
Install. Beta builds are found only when "Beta versions" is on and you check by hand; the daily check
offers only the regular channel.

A unit checks in with cygm.me every few minutes so it can be counted: a random id it made up for itself,
the firmware version, the device model and, if you set a weather place, that city. Nothing in it names
you. Details are on the site's privacy page.

## Build and flash

You need [ESP-IDF 5.5.2](https://docs.espressif.com/projects/esp-idf/en/v5.5.2/esp32s3/get-started/). From an
ESP-IDF terminal, in this folder:

```
idf.py -D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;tools/release.defaults" build
idf.py -p PORT flash
python -m esptool --chip esp32s3 -p PORT write_flash 0x840000 voice/voice_bank.bin
```

`PORT` is the board's serial port. The last line writes the voice clips for the spoken weather to their
own partition; it is needed once. The firmware version is set in one place, `main/version.h`.

## What is where

| | |
|---|---|
| `main/core/` | data, alarms, settings, history, updates. It never draws |
| `main/net/` | Wi-Fi, the glucose services, weather, place search |
| `main/ui/` | the screens. They only read what the core publishes in `main/model/` |
| `main/audio/`, `voice/` | alarm sounds, and the spoken-weather clips |
| `sdkconfig.defaults`, `partitions.csv` | the build settings and the flash layout |

This repository carries the firmware source, one snapshot per release. Some comments name files under
`docs/`, `tools/` and `tests/` that belong to the bench and are not part of it.

## Contributing

Issues and pull requests are welcome. **Never post a password, a token, a Nightscout address or a serial log
that contains one.** Every push and pull request here is scanned for credentials.

## Known limits

- Update images are not signed, and flash encryption is off: someone holding the unit can read the saved
  Wi-Fi and sign-in details out of it. Install only from cygm.me.
- Power off is a deep sleep: the charger keeps the sleeping board supplied, so the battery still drains
  slowly while the unit is off. No firmware can change that on this board.
- The back button cannot be read by the firmware. A power button that the unit reacts to would need one
  wire from that button to a spare header pin.
- An update download runs at about 22 KB/s, so a full image takes about a minute and a half.

## Licences

CYGM+ is under the [MIT License](LICENSE).

`main/panel.c` follows the frame-transport design of the TouchDeck project (MIT). The panel driver is
Espressif's `esp_lcd_axs15231b` (Apache-2.0), and the init table is the board vendor's.
`main/fonts/font_glucose_200.c` is a 200 px Montserrat Medium digit font (SIL Open Font License).
The voice clips were made with a public-domain voice; [voice/MANIFEST.json](voice/MANIFEST.json) names it.

Developed by Carl Brothers / DigitalKaos.
