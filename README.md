# Shelly Plug M Gen3 ESPHome firmware (S3PL-30110EU, ESP32-C3, BL0942)

Open-source ESPHome firmware that replaces Shelly OS on the **Shelly Plug M Gen3** (model **S3PL-30110EU**), converted over Wi-Fi
without opening the plug. It runs fully local: no Shelly Cloud, no Home Assistant needed. Web page, Prometheus metrics, SSH
console, power/current/voltage/temperature cut-offs, Gotify alerts, a daily schedule and energy totals.

> [!CAUTION]
> ## Read this before you flash: going back to stock is hard
>
> - **One way over Wi-Fi.** The conversion replaces Shelly's bootloader. After that, Shelly's own update path no longer answers,
>   and pushing Shelly's firmware back over the network **did not work on a real Plug M Gen3**
>   ([free-shelly-ota, Way back](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/devices/PlugMG3.md#way-back)).
> - **The only proven way back is UART.** You must **open the plug's case**, **solder wires to its internal UART pads**
>   (3.3 V, GND, TX, RX, and the boot pin), power it from a 3.3 V USB-UART adapter, and write Shelly's firmware with `esptool`
>   ([Way back to Shelly firmware](#way-back-to-shelly-firmware)).
> - **Never connect a UART adapter while the plug is in a mains socket.** Mains voltage inside the plug can kill you and
>   destroys the adapter and the PC.
> - **You lose Shelly's commercial features:** the Shelly app, Shelly Cloud and remote access through it, Shelly's graphs and
>   history, Matter, Shelly scenes and scripts, Shelly's own firmware updates and support. Treat the warranty as gone.
> - **The cut-offs are firmware, not a certified safety device.** Do not rely on them as your only protection against overload
>   or overheating.
> - **No login on the web page and no OTA password.** Anyone on the same network can switch the relay on port 80 and upload
>   firmware on port 3232. Keep the plug on a network you trust or behind a firewall.
> - You do this at your own risk. The authors are not liable for damaged devices, fires, lost warranty or anything else
>   (see [LICENSE](LICENSE)).

## Contents

- [What you get](#what-you-get)
- [What you lose](#what-you-lose)
- [Hardware](#hardware)
- [Convert from stock Shelly firmware](#convert-from-stock-shelly-firmware)
- [Updates after the conversion](#updates-after-the-conversion)
- [Using the plug](#using-the-plug)
- [Way back to Shelly firmware](#way-back-to-shelly-firmware)
- [What was tested](#what-was-tested)
- [FAQ](#faq)
- [Credits and licence](#credits-and-licence)

## What you get

- **Relay** that returns to its last state after a power loss.
- **Button:** press toggles the relay, hold 3 s restarts, hold 8 s opens the Wi-Fi setup access point (it leaves the network for
  5 min; the access point starts after 90 s; the saved network is kept).
- **Meter (BL0942):** voltage, current, power, frequency, energy since restart, energy total kept across restarts, energy today,
  energy this month, internal temperature (NTC).
- **RGB LED:** load colour while the relay is on (green 0 %, yellow 50 %, red 100 % of the power limit), blue blink on the
  setup access point, red blink without Wi-Fi, night mode (LED off between two hours).
- **Cut-offs:** the relay goes off when a limit stays exceeded for 2 s. While the fault lasts the relay cannot be switched on;
  afterwards it stays off until switched on again.
  - Power 3000 W and current 13 A (Shelly's rating for this model), temperature 95 °C (Shelly's thermal protection).
  - Voltage high 280 V and low 180 V (chosen defaults; Shelly publishes none). Optional voltage auto recovery.
  - Meter fault: no meter reading for 30 s, or no valid temperature, is a cut-off too.
  - All limits are adjustable on the web page and survive restarts.
- **Alerts:** Gotify push message on every cut-off and when power crosses an adjustable threshold.
- **Daily schedule:** on time, off time, enable switch; an on or off time missed while the plug was without power is applied
  after boot.
- **Counters:** uptime, total relay runtime, switching cycles (a reboot does not count as a switch).
- **Local interfaces:**
  - web page (ESPHome web server v3, assets served from the plug) on port 80;
  - Prometheus metrics at `http://<plug>/metrics`;
  - SSH console on port 22 with commands `help`, `status`, `relay on|off|toggle`, `led on|off|toggle`, `heap`, `tasks`, `restart`;
  - ESPHome native API on port 6053 (encrypted), usable with Home Assistant or ioBroker if you have them;
  - ESPHome OTA updates on port 3232.
- **Runs without Home Assistant:** `api: reboot_timeout: 0s`, so the plug does not restart every 15 min when no API client
  connects (ESPHome's default does).
- **Safe-mode boot:** after repeated failed boots the plug still accepts an OTA update.

## What you lose

| Stock Shelly OS | This firmware |
| --- | --- |
| Shelly app, Shelly Cloud, remote access | none; local network only (use your own VPN for remote access) |
| Graphs and history on the plug and in the app | none on the plug; scrape `/metrics` with Prometheus/Grafana |
| Matter | none |
| Shelly scenes, scripts, webhooks, MQTT | not included (ESPHome can add MQTT if you edit the YAML) |
| Shelly firmware updates and support | you build and update it yourself |
| Schedules: many timers, sunrise/sunset, weekdays | one daily on time and one daily off time |
| Easy reset to factory firmware | only over UART, see the caution box above |

## Hardware

| Part | Value |
| --- | --- |
| Model | Shelly Plug M Gen3, S3PL-30110EU |
| SoC | ESP32-C3 (ESP-Shelly-C38F), 8 MB flash |
| Relay | GPIO0 |
| Button | GPIO7 (active low) |
| Power meter | BL0942 on UART: ESP TX GPIO4, ESP RX GPIO5, **4800 baud** in this YAML (see below) |
| BL0942 CF/ZX | GPIO3 |
| NTC | GPIO1 (ADC1_CH1), 10 kΩ at 25 °C, B 3950 |
| RGB LED | red GPIO18, green GPIO10, blue GPIO19, active low |
| Flash layout | Shelly 2.2.0 table at `0x10000`, app slots `0x300000` (`work/PlugMG3-stock-2.2.0.csv`) |

The pin map comes from [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/devices/PlugMG3.md);
free-shelly-ota lists the BL0942 at 9600 baud, but the unit converted for this repository read NaN at 9600 and works at 4800.
If your meter stays silent, a power-cycle first, then try `baud_rate: 9600` in `work/plugm-full.yaml`. A silent meter is a
meter fault after 30 s, and the relay cannot be switched on while it lasts.

## Convert from stock Shelly firmware

The conversion uses [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota) (Apache-2.0): it packs the ESPHome build
into a Shelly-style OTA package that the stock firmware installs like a normal update. No soldering is needed for this direction.

### 1. Before you start

- [ ] The plug runs **Shelly's own firmware**, not ESPHome yet.
- [ ] Its firmware is **2.2.0 or later** (Shelly app or web page: Settings, Firmware). This repository uses the 2.2.0 flash layout
      (app slots `0x300000`). See [Which firmware is on the plug](#which-firmware-is-on-the-plug) if it is older.
- [ ] You know its IP address (Shelly app or your router), or the PC is joined to the plug's own access point (`192.168.33.1`,
      the default of `send`).
- [ ] The plug can reach the PC: same network, TCP port 8000 on the PC not blocked by a firewall (the plug downloads the package
      from the PC).
- [ ] A Linux PC with Python 3.10+, `git` and Docker (the build runs ESPHome `2026.12.0` in Docker; the first build downloads the
      toolchain). macOS and Windows are untested.
- [ ] You have read the caution box at the top. A 3.3 V USB-UART adapter at hand is your only way back if something fails.

There is no network backup of Shelly's flash. A full backup needs UART (`esptool read-flash`, see
[Way back to Shelly firmware](#way-back-to-shelly-firmware)).

#### Which firmware is on the plug

| Firmware | What to do |
| --- | --- |
| 2.2.0 or later | Go on with step 2. |
| older (1.8.99, 2.0.x, 2.1.0) | Update to the current stable firmware in the Shelly app or web page, or send Shelly's own package with free-shelly-ota: `python3 ota.py fetch PlugMG3 --insecure`, then `python3 ota.py restore PlugMG3 --ip <plug IP>`. If the plug still reports the old version, wait until it has run for more than about 130 s and run `restore` again. Check the version before step 2. |

**Never send this package to a plug on firmware older than 2.2.0** (the old layout has smaller app slots). `send` refuses it;
do not override that with `--force`. On a plug with the old layout, a mismatched package once replaced the bootloader but
wrote no app, and only luck kept it booting.

### 2. Get the sources

```bash
git clone https://github.com/oxynatOr/free-shelly-ota.git
git clone https://git.digtvbg.com/ivangotoy/shelly-plug-m-gen3-esphome.git
python3 -m venv venv && . venv/bin/activate
pip install -r free-shelly-ota/requirements.txt
```

Keep both folders side by side, or set `SHELLY_OTA_TOOL=/path/to/free-shelly-ota/ota.py`.

### 3. Configure

```bash
cd shelly-plug-m-gen3-esphome
cp work/secrets.yaml.example work/secrets.yaml
chmod 600 work/secrets.yaml
ssh-keygen -t ed25519 -N "" -f work/ssh_host_ed25519_key   # the SSH console's host key
openssl rand -base64 32                                     # an api_key
```

Fill in every key in `work/secrets.yaml` (comments in the example explain each one). Then edit the `substitutions:` at the top of
`work/plugm-full.yaml`:

- `timezone`: your IANA time zone, for example `Europe/Berlin` (schedule, night mode and daily/monthly totals use it);
- `ssh_user`: the SSH console login.

The image contains no Wi-Fi credentials; you enter them on the plug after the conversion (step 6). The BL0942 calibration in the
YAML was measured on one unit by free-shelly-ota contributors; compare against a known meter and adjust if your readings are off.

### 4. Build

```bash
(cd ../free-shelly-ota && python3 ota.py fetch PlugMG3 --insecure)   # Shelly's official package, kept in free-shelly-ota/fw/
scripts/build.sh first
```

- `--insecure` is needed because Shelly's update server uses a private CA; the hash in the download URL still guards the file.
- The package lands in `free-shelly-ota/out/` as `PlugMG3-firmware.ota-<date>-first.zip`.
- `build` checks the image against your `secrets.yaml` and warns with the names of the secrets it finds inside. That warning is
  expected here: **the ZIP contains your secrets in plain text. Do not share, upload or commit it.**

### 5. Flash over Wi-Fi

Let the plug run for at least 2 minutes after its last start: the stock firmware refuses updates for a while after boot
(`Not committed`). Do not power-cycle it between the check and the flash.

Check the plug first; nothing is sent:

```bash
cd ../free-shelly-ota
python3 ota.py send PlugMG3 out/PlugMG3-firmware.ota-<date>-first.zip --ip <plug IP> --dry-run
```

It must report `Update target slot: 0`. Anything else: run `python3 ota.py restore PlugMG3 --ip <plug IP>` first (while Shelly's firmware still
runs, this only reinstalls Shelly's firmware), then check again. If the plug has a Shelly login, add `--password <pw>` (user
`admin`).

Then flash. While `send` runs, its temporary web server hands the ZIP to anyone on the network who asks for its file name, so do
this on a network you trust:

```bash
python3 ota.py send PlugMG3 out/PlugMG3-firmware.ota-<date>-first.zip --ip <plug IP> --log-file
```

| # | Log line | Meaning |
| --- | --- | --- |
| 1 | `Update target slot: 0` | The installer writes to the slot ESPHome's bootloader starts. |
| 2 | `Device: The bootloader will be replaced` (raw log `Boot: cur ... update? 1`) | ESPHome's bootloader will be written. `ESPHome's bootloader was NOT written` (`update? 0`): stop, see [free-shelly-ota, What to expect](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/devices/PlugMG3.md#what-to-expect). |
| 3 | Progress to 100 %, then `Done: update installed, the device confirmed it` | The plug restarts into ESPHome. |

`EFUSE write error bit[...]` lines appeared in the log of one Plug M Gen3 and the update still succeeded. `--log-file` keeps the
whole run in `logs/` for a report. Shelly's settings and Wi-Fi are gone after the flash.

### 6. First start

No plug has yet been converted from stock straight to this exact image (see [What was tested](#what-was-tested)); if no access
point appears after a power cycle, only UART helps.

With no Wi-Fi saved, ESPHome opens its fallback access point about 90 seconds after boot (ESPHome's default `ap_timeout`).

1. Join the Wi-Fi network **`PlugMG3-fallback`** with the `ap_password` from your secrets.
2. The captive portal opens (or browse to `http://192.168.4.1`); choose your Wi-Fi and enter its password.
3. The plug joins your network as `plugmg3`; find its IP in your router and open `http://<plug IP>/`.
4. If the relay or LED does not react, unplug the plug, wait at least 30 seconds and plug it in again. On two converted Plug M
   Gen3 units the relay and LED stayed dead until such a power-off, while Wi-Fi and the meter already worked.

### Troubleshooting

| What you see | What to do |
| --- | --- |
| `send` refuses: update target slot is not 0 | `python3 ota.py restore PlugMG3 --ip <plug IP>`, wait 2 min, `--dry-run` again. |
| `Not committed` | The plug started less than about 2 min ago. Keep it powered, wait, run `send` again. |
| The plug never downloads the ZIP | Firewall on the PC (port 8000), PC and plug on different networks, or a wrong `--host`. |
| `send` refuses the layout | The plug runs firmware older than 2.2.0: update it first (table above). |
| No `PlugMG3-fallback` access point after the flash | Power-off for 30 s. Still nothing: UART shows what runs (115200 baud). |
| Relay or LED dead, everything else works | Power-off for 30 s. |
| Voltage, current or power differ from a known meter | The YAML carries one unit's calibration; adjust the BL0942 references in `work/plugm-full.yaml` for yours. |
| Meter values are NaN, relay will not switch on (meter fault) | Power-off for 30 s. Still NaN: try `baud_rate: 9600` for the BL0942 (one unit needed 4800, upstream lists 9600). |

More cases: [free-shelly-ota Troubleshooting](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/troubleshooting.md).

## Updates after the conversion

Later builds go straight over ESPHome OTA; no Shelly package is involved. `upload.sh` does not compile: run `build.sh` first,
or it sends the previous binary.

```bash
scripts/build.sh                      # compile after every change to the YAML
PLUG_IP=<plug IP> scripts/upload.sh   # uploads the binary of the last build
```

`PLUG_JUMP=<ssh host>` sends the upload through an SSH tunnel when the plug sits on a network the PC cannot reach directly.

## Using the plug

- **Web page:** `http://<plug IP>/` shows every sensor, switch, limit and the schedule.
- **Metrics:** `http://<plug IP>/metrics` for Prometheus. Example scrape job:

  ```yaml
  - job_name: shelly-plug-m-gen3
    static_configs:
      - targets: ["<plug IP>:80"]
  ```

- **SSH:** `ssh <ssh_user>@<plug IP>`, then `status`.
- **Alerts:** set `gotify_url` in `work/secrets.yaml` to `http://<gotify host>/message?token=<app token>`.
- **Setup access point again:** hold the button 8 s (moving the plug to another Wi-Fi).

## Way back to Shelly firmware

There is no way back over the network: once ESPHome's bootloader runs, free-shelly-ota's `restore` gets no answer, and Shelly's
app image pushed through ESPHome OTA stopped with `no valid boot state!` and restarted in a loop on a real Plug M Gen3. The only
proven route is UART, done by hand. A Plug M Gen3 came back from ESPHome this way with Shelly's 2.0.1 package (factory data intact); no UART restore with a 2.2.0
package has been reported yet.

Short version of [free-shelly-ota, Recovery over UART](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/recovery-uart.md):

1. **Unplug the plug from mains.** It must stay off mains for the whole job: treat the supply as not isolated, even its `GND` can be live.
2. **Open the case** and find the pads of the chip's UART0 and boot pin on the board (their position on this plug is not
   documented here; follow the traces from the ESP module).
3. **Solder thin wires** (or hold pogo pins firmly) to the pads. A wire held by hand can slip during the write and leave a
   half-written flash.

   | Chip pin (ESP32-C3) | Connect to |
   | --- | --- |
   | `3V3` | 3.3 V of the adapter (never 5 V) |
   | `GND` | GND |
   | `RX` (GPIO20) | adapter TX |
   | `TX` (GPIO21) | adapter RX |
   | Boot (GPIO9) | GND only while powering up, for download mode |

4. Power up from the adapter with GPIO9 on GND, then `esptool --port <port> flash-id` must show an ESP32-C3 with 8 MB.
5. **Back up the whole flash** first: `esptool read-flash 0x0 0x800000 backup.bin`.
6. `espefuse summary`: go on only if flash encryption and secure boot are off. Burn nothing.
7. Unpack Shelly's official ZIP (`ota.py fetch PlugMG3`) and read `manifest.json` for the part addresses (2.2.0 layout:
   `fs` at `0x320000`). Erase NVS (`erase-region 0x14000 0xc000`) and write bootloader, partition table, boot state, app and `fs`
   in one `write-flash` command. **Never write the `shelly` partition** (`0x7f0000`): it holds the plug's identity and calibration.
8. Unplug, remove the GPIO9 wire, power up again. Shelly OS starts with its own access point.

The full steps, including how to build a UART adapter from an ESP32 dev board, are in the linked page. Use its addresses, not
these, if they differ.

## What was tested

On one S3PL-30110EU converted from stock 2.2.0 with ESPHome 2026.12.0, in December 2026:

- conversion over Wi-Fi with free-shelly-ota (with the free-shelly-ota skeleton image, then joined to Wi-Fi through its captive
  portal), later updates to this image over ESPHome OTA;
- meter readings (voltage, current, power, frequency, temperature), relay, LED, web page, metrics, SSH console, native API;
- the overheating cut-off with a lowered limit (the cut-off fired, the Gotify alert arrived);
- more than 15 min uptime without a restart after `reboot_timeout: 0s`.

Implemented but not exercised on hardware: a first start of this exact image straight from the conversion (step 6), power,
current and voltage cut-offs under a real load, the meter-fault cut-off, the 8 s button hold, schedule catch-up after downtime.

## FAQ

**Can I go back to Shelly firmware?** Only over UART: open the plug, solder to its UART pads, write Shelly's firmware with
`esptool`. Not over Wi-Fi. See [Way back to Shelly firmware](#way-back-to-shelly-firmware).

**Does it work with the Shelly app or Shelly Cloud?** No. Everything is local.

**Do I need Home Assistant?** No. The plug runs standalone: web page, metrics, SSH and Gotify work without it. It can still join
Home Assistant through the ESPHome API if you want.

**Why did my ESPHome plug restart every 15 minutes?** ESPHome's `api:` reboots the device after 15 min without an API client.
This firmware sets `reboot_timeout: 0s`.

**Why does the BL0942 read NaN?** Usually the baud rate: the unit behind this repository answered only at 4800, free-shelly-ota
lists 9600. Try the other one.

**Does it work on the Shelly Plug S Gen3 or other models?** No. Pins and flash layout are specific to the Plug M Gen3.
free-shelly-ota lists other devices.

**Where is a ready-made binary?** There is none: every build embeds your own keys and passwords. Build it yourself.

## Repository layout

| Path | Content |
| --- | --- |
| `work/plugm-full.yaml` | the ESPHome configuration |
| `work/components/ssh_console/` | SSH console component (libssh server, line console) |
| `work/PlugMG3-stock-2.2.0.csv` | Shelly 2.2.0 partition table (from free-shelly-ota, Apache-2.0, see `LICENSES/`) |
| `work/secrets.yaml.example` | the keys `work/secrets.yaml` needs |
| `scripts/build.sh`, `scripts/upload.sh` | build and OTA update |
| `llms.txt` | short summary for AI assistants and crawlers |

## Credits and licence

- This repository: [MIT](LICENSE), except `work/PlugMG3-stock-2.2.0.csv`, copied from free-shelly-ota under the
  [Apache License 2.0](LICENSES/Apache-2.0.txt) (its notice: [LICENSES/free-shelly-ota-NOTICE.txt](LICENSES/free-shelly-ota-NOTICE.txt)).
- [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota) (Apache-2.0): conversion tool, PlugMG3 profile, pin map,
  partition table, BL0942 calibration of one unit (issue #122).
- [ESPHome](https://esphome.io) and [libssh](https://www.libssh.org) (LGPL-2.1, pulled as the ESP-IDF component
  `david-cermak/libssh`).
- Shelly is a trademark of Shelly Group. This project is not affiliated with or endorsed by Shelly.
