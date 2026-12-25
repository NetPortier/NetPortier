# NetPortier

[Français](README.fr.md)

**Choose which devices at home have internet, and for how long.** NetPortier is
a small ESP32 box that controls a FRITZ!Box: each device is either always open,
or cut off and opened on request. A parent opens access from their phone or
hands out a ticket (a code and a QR code); when the time is up, the internet is
cut off again automatically. An unknown device is cut off by default. The local
network stays reachable.

**To install it, you don't need to read any further**: the
[project website](https://netportier.github.io/NetPortier/) guides you step by
step, from your browser, in English, French, Dutch and German. The rest of this
page is for people who want to modify NetPortier.

> **Status: trial version.** The rules, the FRITZ!Box client and the web pages
> are tested against a simulated FRITZ!Box. Wi-Fi, HTTPS, device recognition and
> available memory have not yet been measured on a real board. The minimum
> rights needed by the FRITZ!Box account are still to be confirmed.

## The model

| Group (label on the board's pages) | Internet |
|---|---|
| Child (« Enfant ») | cut off, unless opened by a ticket or a parent |
| Trusted (« Confiance ») | never touched |
| Unknown (« Inconnu »), everything else | cut off, unless opened by a ticket or a parent |
| Infrastructure (router, board, protected IPs) | never cut off |

- A device is recognised by its MAC address, which is resolved to an IP address
  at the moment of acting.
- Cutting off means `DisallowWANAccessByIP` (TR-064). The board reads the
  router's state again every minute, and whenever an access expires, and
  corrects only the differences.
- A new board starts in **observation mode**: it writes nothing to the router
  until you press « Activer le filtrage » (turn filtering on).
- A ticket works once; its time starts when it is used. Five wrong codes are
  allowed per device per quarter of an hour, thirty in total.

## Building and testing

Boards: `esp32dev` and `esp32s3` (4 MB of flash), with
[PlatformIO](https://platformio.org). `esp32c3` is described but has never been
compiled.

```bash
pio run -e esp32dev -t upload -t monitor   # build, install, read the console
./test/run.sh                              # tests on Mac or Linux, no board or router needed
SAN=thread ./test/run.sh                   # concurrent access
python3 scripts/build_site.py              # full website in _site/
```

| Folder | Role |
|---|---|
| `src/core/` | all of NetPortier's logic, in portable C++ |
| `src/esp/` | Wi-Fi, HTTP and HTTPS, certificate, ARP table, first-time setup |
| `assets/` | style, script and images for the board's pages |
| `site/` | public website, one folder per language; `scripts/build_site.py` assembles it and checks that the translations share the same structure |
| `animation/` | the Blender scene behind the home page video, and the script that renders it |
| `test/` | fake FRITZ!Box and tests |

Code comments and commit messages are in French.

## Known limitations

- The board's pages are in French only; the website quotes their buttons and
  translates them.
- The board is called `netportier` on the network: change its name in the
  settings if another machine already uses it.
- No notification is sent to the parent. The certificate is self-signed, so the
  browser shows a warning; a recognised certificate can be pasted into the
  settings.
- The Wi-Fi and router passwords are stored in clear text in flash; the parent's
  password is hashed.
- Only one NetPortier per router: two would undo each other's changes. The same
  goes for Vesper, the Python version this project comes from.
- Unplugging the board freezes the router's state, including any open access.
- A MAC address can be copied; 4G and 5G bypass the router.

## Third-party components

[Arduino-ESP32](https://github.com/espressif/arduino-esp32),
[ArduinoJson](https://arduinojson.org),
[ESP Web Tools](https://github.com/esphome/esp-web-tools) (Apache-2.0, copied
into `site/vendor/`), Bricolage Grotesque and Atkinson Hyperlegible fonts
(licences in `site/fonts/`).

## Licence

NetPortier is distributed under the [GPL-3.0 licence](LICENSE). Third-party
components keep their own.
