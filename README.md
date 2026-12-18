# Shelly Plug M Gen3 ESPHome firmware (S3PL-30110EU, ESP32-C3, BL0942)

- Main repository: [git.digtvbg.com/ivangotoy/shelly-plug-m-gen3-esphome](https://git.digtvbg.com/ivangotoy/shelly-plug-m-gen3-esphome)
- Read-only mirror: [github.com/ivangotoy/shelly-plug-m-gen3-esphome](https://github.com/ivangotoy/shelly-plug-m-gen3-esphome)

Open-source ESPHome firmware that replaces Shelly OS on the **Shelly Plug M Gen3** (model **S3PL-30110EU**), converted over Wi-Fi
without opening the plug. It runs fully local: no Shelly Cloud, no Home Assistant needed. One image for every plug, with per-unit
keys and logins provisioned over the encrypted API; web page with login, Prometheus metrics, SSH console, power, current,
voltage and temperature cut-offs, Gotify alerts, two daily schedules and a sun schedule, timers, energy and cost totals, history
on the plug, a network guard, and host tests for the logic and the scripts.

> [!CAUTION]
> ## Read this before you flash: going back to stock is hard
>
> - **One way over Wi-Fi.** The conversion replaces Shelly's bootloader. After that, Shelly's own update path no longer answers,
>   and pushing Shelly's firmware back over the network does not work
>   ([free-shelly-ota, Way back](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/devices/PlugMG3.md#way-back)).
> - **The only way back is UART.** You must **open the plug's case**, **solder wires to its internal UART pads**
>   (3.3 V, GND, TX, RX, and the boot pin), power it from a 3.3 V USB-UART adapter, and write Shelly's firmware with `esptool`
>   ([Way back to Shelly firmware](#way-back-to-shelly-firmware)).
> - **Never connect a UART adapter while the plug is in a mains socket.** Mains voltage inside the plug can kill you and
>   destroys the adapter and the PC.
> - **You lose Shelly's commercial features:** the Shelly app, Shelly Cloud and remote access through it, Shelly's graphs,
>   Matter, Shelly scenes and scripts, Shelly's own firmware updates and support. Treat the warranty as gone.
> - **The cut-offs are firmware, not a certified safety device.** Do not rely on them as your only protection against overload
>   or overheating.
> - **The plug stays locked until you provision it.** After the conversion its web page has a random login nobody knows, its
>   API and OTA are closed, and every switch-on is refused ("not commissioned") until you give it its unit key and logins
>   ([step 7](#7-provision-the-unit)). Keep the unit file and `work/secrets.yaml` private: they open the plug.
> - **The web page uses HTTP Digest over plain HTTP.** Logins are not sent in clear, but the traffic is not encrypted (API and
>   OTA are, with the unit key). Keep the plug on a network you trust or behind a firewall.
> - You do this at your own risk. The authors are not liable for damaged devices, fires, lost warranty or anything else
>   (see [LICENSE](LICENSE)).


## Contents

- [What you get](#what-you-get)
- [What you lose](#what-you-lose)
- [Hardware](#hardware)
- [Convert from stock Shelly firmware](#convert-from-stock-shelly-firmware)
- [Updates after the conversion](#updates-after-the-conversion)
- [Recovery](#recovery)
- [Using the plug](#using-the-plug)
- [LAN landing page and monitoring (optional)](#lan-landing-page-and-monitoring-optional)
- [Secrets](#secrets)
- [Tests](#tests)
- [Way back to Shelly firmware](#way-back-to-shelly-firmware)
- [FAQ](#faq)
- [Repository layout](#repository-layout)
- [Credits and licence](#credits-and-licence)


## What you get

- One image for every Plug M Gen3: nothing unit-specific is compiled in. The node name and hostname come from the MAC (`plugmg3-<last 6 hex digits>`, friendly name "Shelly Plug M Gen3 <same>"); the plug that ran an earlier image keeps `plugmg3`, "Shelly Plug M Gen3", its entity names and saved values. The unit key, web login, SSH login, SSH keys, access point password and Gotify token of each unit are provisioned over the encrypted API and kept in its NVS (see [Convert, step 7](#7-provision-the-unit)). "Unit ID" shows the name, "Commissioned" whether the unit has its key and web login; until then every switch-on is refused ("not commissioned"). A unit without its key keeps its API closed; one short press of the button with the relay off opens it for 5 min for the first key (enrollment). A later change of the key over the API is kept only under maintenance (relay off, nothing pending, no storage fault); otherwise the plug puts the approved key back at once and sends the alert "unit key change refused" (ESPHome's key action has no hook, so the change is undone, not refused). "Plug alias" (20 characters) names the unit in its alerts.
- Relay: one controller in `work/plug_logic.h` decides every request (web, API, SSH, button, schedules, timers, protection, standby off, voltage recovery) and is the only writer of GPIO0. A switch-on is checked against the latest trusted readings (the switch-on gate): two trusted meter readings in a row (from 10 s after boot, at most 5 s apart, not stuck, same calibration), the newest at most 5 s old, a valid temperature at most 15 s old, power, current and temperature below their current limits, the voltage inside the voltage limits and not above 240 V (the relay's rated switching voltage: above 240 V every switch-on is refused, also when "Voltage limit high" is higher). An accepted switch-on saves the wanted state, checks the gate again and only then closes the relay; when the save fails the relay stays open ("record save failed"). A switch-off or a trip acts at once and never waits for flash, network or an alert; if its save fails, the record is written again every 10 s and "Storage fault" and "Block reason" show it. A refused switch-on does not touch the relay. "Last request" shows the decision number and what asked for what with the answer (a request by hand names the client when it is known: "user (SSH)", "user (LAN page)"; the web page and the API share one switch and show "user"), "Block reason" what stops a switch-on by hand now (also a storage fault or a start the restart rule did not restore), "Next eligible ON" when one can pass, "Last trip" the saved last cut-off. The last 16 decisions, each with V, A, W, temperature (null when unknown), number and time, are JSON at `GET /decisions` and in the SSH command `events`. The readings before a trip: the last 16 meter frames (V, A, signed W, temperature, whether the frame was trusted and the temperature valid), frozen when a trip has opened the relay (a trip for missing meter readings adds a gap record), are JSON at `GET /trip_trace` (`dt_ms` counts back from the trip; before a trip the running frames, `frozen` false). RAM only (lost at a restart), kept until "Reset trip"; a later trip without a reset (after a voltage recovery) keeps the first one.
- Manual stop: a switch-off by hand (web, API, SSH, button) is saved; schedules, timers, the power-on state and voltage recovery cannot switch the relay on until an accepted switch-on by hand. Arming a timer does not clear it. "Manual stop" shows it.
- Relay after a restart. After a real loss of mains (power-on reset) "Power-on state" applies: Last state, On, or Off (the default). After an upload a relay that is on stays on through the restart: right before it the plug holds the relay pin's level (pad hold of GPIO0, only then and only with the relay on), and at boot it drives the pin to that state first and then releases the hold. No switching cycle is counted. An uncommissioned unit, a latched trip or a manual stop is not kept on: the relay opens at boot and the hold is released. The meter fault cut-off counts from boot (no meter reading for 5 s or no temperature for 15 s trips and latches it); overload, voltage and temperature act once the readings are trusted again (the meter reads every 2 s, the NTC first within 5 s); readings that are fresh but still not trusted after 30 s open the relay ("inputs not ready within 30 s after the upload restart"). A timed, scheduled or auto-off run is not kept: its end is lost, so the relay opens at boot as after any other restart. After any other software restart (provisioning, SSH or button restart) the relay goes back to the state it had just before the restart, but only when no trip is latched, there is no manual stop, the unit is commissioned and the switch-on gate passes with fresh readings. After a crash, any watchdog, a brownout or power glitch, a CPU lockup or any other or unknown reset the relay stays off until you switch it on, so a fault that repeats cannot switch the load on and off: when "Power-on state" would have switched it back on, the manual stop is set (saved), so no schedule, timer or later power return switches it on before a switch-on by hand; a crash while it was off changes nothing. In safe mode the relay is off (any hold released first). A reset during a timed run, a scheduled run or a power cycle leaves it off (alert "interrupted"). A schedule ON that finds the relay already on makes the run a scheduled one, saved at once (a failed save keeps the relay on, shows the storage fault and is written again). A switch-on at boot is tried once, when the switch-on gate passes and "Minimum off time" has passed; it is dropped after 60 s. A failed save never creates a switch-on. When the saved relay record is missing or damaged at boot, the relay stays off, the manual stop is set and the alert "relay record lost" is sent.
- Button (GPIO7, internal pull-up, click on release): a short press toggles; a short press while the relay is off with any start pending (power-on, timed ON, power cycle return, voltage recovery) cancels them all and sets the manual stop. On a unit without its key a short press with the relay off opens the enrollment window (5 min). Released after 3 to 6 s it restarts the plug, unless "Button restart lock" is on or a storage fault is shown. "Button ON lock" stops the button from switching the relay on (it still switches off).
- Maintenance: provisioning (`apply_unit`), settings import and calibration changes need the relay off, nothing pending and no storage fault (provisioning also the unit key; a trip whose save failed would be lost by the restart, so they wait until the retry saved it). Uploads need the unit key, no storage fault and nothing pending; the relay may be on (it stays on through the restart, see Relay after a restart). The upload blocks the main loop while it runs, so no cut-off acts during the transfer. An image older than the relay hold never releases a held pin: uploaded with the relay on it would keep the relay on with no cut-off until the power is removed. `upload.sh` therefore sends an image with the relay on only when it has the hold (the relay counts as on when the switch or the relay field of `/state.json` is not a clean off); the plug cannot tell, so an upload by hand with plain `esphome upload` of an older image needs the relay off. Nothing in the scripts switches the relay. A restart by hand (the "Restart" button, the button held 3 to 6 s, SSH `restart`) is refused on a storage fault; the relay may be on. A record saved by an older image with "Service hold" on is ignored: the unit boots and works as usual. "Minimum off time" (0 to 600 s, 0 = off): no switch-on sooner after a switch-off, also after boot. "Power cycle once": relay off for "Cycle off time" (1 s to 24 h, default 10 s, not shorter than the minimum off time), then on again; refused during a timed or scheduled run; any stop, cut-off or "Cancel pending ON" cancels the return. "Identify": the LED blinks magenta for 15 s.
- Timers: "Auto-off after" in minutes (0 = off) counts from each accepted switch-on; the value at the switch-on applies to that run, a later change acts from the next switch-on. One-shot timer: "Timer action" (Timed ON while off, Timed OFF while on), "Timer minutes" (1 to 1440), "Timer start" and "Timer cancel"; "Timer" shows the earliest deadline that opens the relay (timer, auto-off or scheduled stop) with the time left, else a timed ON or a power cycle return. Timed ON is refused under manual stop, a latched trip, an active cut-off, an update, a unit not commissioned, or another start pending; when it runs out every gate is checked again. A restart cancels a timer.
- Meter: voltage, current, power, frequency, energy since restart, apparent power and signed power factor, internal temperature (NTC on GPIO1; a voltage near the ADC rails or a failed read counts as no reading and makes the last one invalid for a switch-on). A reading is fresh for 5 s (meter) and 15 s (temperature); "Inputs", "Meter sample age", "Temperature sample age" and "Meter gaps" show it. The meter readings of the first 10 s after boot are not trusted: they count for no cut-off, power alert, peak or sag/surge counter. 30 readings in a row with the same voltage, current and power (counted from the first; a gap starts again) count as a stuck meter. A calibration or temperature offset change makes the last readings invalid for a switch-on.
- Calibration, per unit, saved on the plug: "Voltage gain", "Current gain", "Power gain" (0.90 to 1.10; the energy pulses use the power gain) and "Temperature offset" (-10 to 10 °C). Changes only with the relay off, nothing pending and no storage fault; out-of-range or damaged saved values fall back to the defaults (1, 1, 1, 0). "Reset calibration" restores the defaults. A change marks the open history buckets, so the appliance health baseline starts again.
- LED, one renderer, first match wins: update (static cyan), cut-off, latched trip or storage fault (red, slow blink, also in night mode), identify (magenta, fast blink), relay off and no network (blue blink on the fallback access point, short red blink without Wi-Fi), night mode (off between "Night start" and "Night end", time pickers, default 22:00 to 07:00; the hours of the earlier image are taken over once), relay on (load colour: green at 0 %, yellow at 50 %, red at 100 % of the power limit; white while the power is unknown). The SSH command `led` and a change of the "LED" entity by hand stay until the picture changes.
- Cut-offs: relay off when |power| reaches the power limit or the current reaches the current limit on a trusted meter reading (at once, no time curve: a switch-on surge above the limit trips too), when voltage or temperature stays over a limit for 2 s and on a second reading (voltage a second meter reading, temperature a second NTC reading, read every 10 s), and on a meter fault (no fresh meter reading for more than 5 s, a stuck meter, or no valid temperature for more than 15 s, also right after boot). Checked on every meter reading and every second; a time limit is checked when a reading or the 1 s tick comes, not in between.
  - Power limit: 100 to 3000 W, default 3000 W. Current limit: 0.5 to 13 A, default 13 A. Shelly rates the Plug M Gen3 13 A, 3000 W for resistive loads, 240 V maximum switching voltage (https://kb.shelly.cloud/knowledge-base/shelly-plug-m-gen3); the relay never closes above 240 V (see Relay), while the voltage cut-off of a closed relay uses "Voltage limit high".
  - Temperature limit: 40 to 95 °C, default 95 °C. Shelly publishes no trip temperature for this model; 95 °C is this image's choice for the internal NTC.
  - Voltage limit high: 230 to 253 V, default 253 V. Voltage limit low: 180 to 225 V, default 207 V (230 V +10 % / -10 %). The relay also does not close while the voltage is outside these limits or above 240 V.
  - A saved value outside a new range is clamped to the nearest end at boot and saved again (the log says so).
  - Pairs are checked: "Voltage limit low" below "Voltage limit high", "Done idle power" below "Done running power", "Voltage sag threshold" below "Voltage surge threshold". A value that breaks its pair is refused and not saved; the old value stays. A settings import checks the final pairs of the whole file.
  - Trip latch: a cut-off of a switched-on relay latches, also across restarts ("Trip latched"). Nothing switches the relay on while latched, also not a switch-on by hand. "Reset trip" clears it only with the relay off, the inputs ready, no active cut-off, the voltage inside the limits and the temperature at least 10 °C below its limit, and only when the cleared latch is saved (a failed save keeps it latched); the reset also sets the manual stop, so switching on is a separate request by hand afterwards. A cut-off while the relay is off cancels a pending return. Every trip stays latched until you clear it, with one exception: the voltage auto recovery below.
  - Voltage auto recovery (off by default): a trip caused only by over- or undervoltage (no other cause in the same trip) of a run without an end (no timed OFF, auto-off or scheduled run: a trip ends such a run and stays latched), with the option on at the trip and still on, switches the relay on again once the meter has shown a voltage at least 5 V inside the limits for 30 s without a gap and the whole switch-on gate passes; the latch is cleared in the same saved record that allows the switch-on (a failed save keeps it latched and off). Any switch-off in between, a manual stop or a cause other than voltage cancels it; the trip then stays latched until "Reset trip".
- Gotify alerts over verified HTTPS, the app token in the `X-Gotify-Key` header: on every cut-off ("Relay off", or "Relay was off" when it already was), when power crosses the alert threshold (0 W switches that alert off), voltage recovered, standby off, appliance done, expected load absent, budget, load detected while off, negative power, network lost and back, interrupted timed run or power cycle, at 8000 switching cycles, and one boot alert per start (reset reason, build, OTA image state, relay after boot, last checkpoint). Alerts are queued (8) and sent by an own task, retried after 10 s, 60 s and 5 min (or the server's Retry-After) on a network error, 408, 429 or 5xx; a redirect is not followed. A status alert with the title of one still queued replaces its text (the newer state wins, the place stays); trip alerts are never merged, and the 80 % and 100 % budget alerts are separate. Every text ends with the event time, the boot id and the alert number. Gotify priority: 8 for a cut-off or fault (overload, overheating, overvoltage, undervoltage, meter fault, load detected while off), 7 for a lost saved record ("relay record lost", "checkpoint parts differ"), 4 for every other alert. A 2xx answer counts as delivered only with a message id in the top-level JSON, else as unconfirmed. "Alerts queued", "Alerts dropped", "Alerts unconfirmed" and "Oldest alert age" show the queue; SSH `alerts` lists it. Cut-off alerts open this unit's landing page on the server when tapped (`gotify_action_url` + `u/<unit>/`, see [LAN landing page and monitoring](#lan-landing-page-and-monitoring-optional)); no credential is in the link.
- Schedules: two daily schedules ("Schedule on time", "Schedule off time", days: every day, Mon-Fri or Sat-Sun, enable switch) and a sun schedule (relay on at sunset, off at sunrise, each with an offset of -120 to 120 min; at the `latitude` and `longitude` of the `sun:` block in `work/plugm-full.yaml`, 0.0 and 0.0 until you set your own; one offset for both). Changes on the page act only after "Apply schedule", which checks the whole set, saves it and refuses an invalid one ("Schedule state"). A failed save applies nothing and writes the schedule in use again ("not applied: save failed"); when that fails too, "save failed: verify schedule after restart". Local time from NTP (`ntp_server` first, then two pool servers), in the `timezone` of the `time:` block (UTC until you set your own); the schedules act only after a time sync in this boot. The days are the days of the on time: an off time after midnight belongs to the day before. All slots make one list of events by minute (a sun on time rounded up, a sun off time down); each event acts once, in time order, and manual changes in between stay; on the same minute the off wins. "Next schedule event" shows the next two from the same list, each at the minute it acts, and "clock not synced" until the first time sync of this boot. A clock step back or the repeated DST hour replays nothing; an on time in the missing spring hour is skipped, an off time there runs at 04:00. After boot, a resume or a schedule change, missed on times are skipped (no catch-up); a missed off time is still applied. A scheduled switch-on needs a later off time of any slot that ends the run (a sun schedule with sunset on and sunrise off switched off is refused: "no end"); the run also gets a stop by the monotonic clock at the earliest such off time, so a lost or wrong clock cannot drop the off. All schedule switches are off by default.
- Standby off (off by default): relay off and a Gotify alert once |power| stays below the standby threshold (5 W) for the standby delay (10 min) with the relay on.
- Appliance done alert (off by default): after a run (power above 20 W for at least 60 s) and then 3 min below 3 W, one Gotify alert with the run minutes and the kWh of the run. No alert when the relay went off or the meter stopped during the run.
- Expected load alert (off by default): one alert when the relay is on and the load stays below "Expected load threshold" for "Expected load delay" minutes. Never switches. The plug learns the lowest draw of each run that had the load (after 60 s start-up, contiguous readings, at least the delay long; a continuous load in 6 h segments) and keeps the last 5; from 3 runs on the threshold is the larger of the set one and half their median ("Learned load"); with fewer runs only the set threshold counts. "Relearn appliance" clears it.
- Appliance health alert (off by default): once a day the plug compares the last two completed days with the mean of the 7 complete days before them (days with a gap, a partial day or a calibration change do not count, and a missing day breaks the run of days). One alert when both days are above the mean by more than "Health threshold" (default 30 %) and by more than "Health floor" (default 0.2 kWh); it arms again after 2 normal days. Silent until 9 comparable days exist; "Appliance health" says what it waits for. "Relearn appliance" starts a new baseline (without a valid date: from the first day after the time is known).
- "Load detected while off": on, with an alert, when the meter shows more than 5 W or 0.05 A for 10 s while the relay has been off for more than 13 s (stuck relay contact).
- Energy from the meter's pulse counter, checkpointed every 5 min when it changed and on a clean restart, also across the counter wrap at 3528 kWh: energy total, today, yesterday, this month, last month, peak power today and its time, peak temperature today. A checkpoint counts only when every part (totals, extra values, open history buckets, power quality record) is in flash; "Last checkpoint" and "Checkpoint age" show the last complete one, and a failed part is written again at the next one. A checkpoint starts only when the NVS has room for all its parts plus the reserve; totals and extra values carry one save number, a new one for every attempt, and totals and extra values of different attempts found at boot mark the open buckets partial (alert "checkpoint parts differ"). Cost in EUR: cost total, cost today, cost this month, price now. Energy is put into its day and month before it is added; energy without a valid clock (or after a clock step back) gets no price and no date and is counted in "Unpriced energy". "Monthly budget" (0 = off): one alert at 80 % and one at 100 % of the month's cost. When one step crosses both, both alerts are sent. When the history shows the month only partly covered (the plug had no data for part of it), the alert says the real cost can be higher. Day and night price are adjustable; "Two-tariff meter" off charges everything at the day price. Night hours by date: 1 Nov - 31 Mar 22:00-06:00, 1 Apr - 31 Oct 23:00-07:00. Both prices start at 0: set your tariff on the page.
- Power quality: voltage min and max of the last minute with the sample count, sag and surge counters (thresholds 207 V and 253 V, 2 V hysteresis), kept across restarts (saved with the 5 min checkpoint, not on each edge; a failed save is tried again); a sag or surge in progress at a restart is not counted twice.
- Running totals: uptime, total runtime, relay on time, load run time (above "Done running power"), switching cycles. The times are counted by the elapsed monotonic time; a gap of more than 5 s between ticks adds no relay or load time.
- History on the plug: power of the last hour (10 s means, since boot), 48 hours, 62 days and 24 months of kWh and EUR. Closed buckets are saved one per slot with a check value, the open ones with each 5 min checkpoint. A slot is written only when the NVS has room for it plus the reserve of 32 free entries. A bucket the plug did not run through is missing, not zero; a missing bucket that gets data becomes partial; the first one after a boot is partial. "History coverage" and "Missing intervals" show it. Charts (signed power axis with clipped bins marked; hour bars labelled in UTC so the repeated autumn hour stays distinct, days and months by local date) at the bottom of the web page and on `GET /history` (`work/history.js`), JSON at `GET /history.json?series=power|hour|day|month`, SSH command `history` (last 24 hours and 14 days). The history of the previous image is converted once (its zero buckets become missing); the conversion is marked done only when every slot was written.
- Network observer (off while "Watchdog target" is empty, the default): one ping per 30 s to the target IPv4; after "Watchdog fails" (5) failed pings in a row one alert "network lost", on the first answer one alert "network back". It never switches the relay. 5 min grace after boot; "Watchdog pause" stops it.
- "Network mode": Off, Shared AP monitor (default: the observer above, alerts only) or Separate modem (the plug powers the modem). In Separate modem mode the network guard pings the LAN control host ("Watchdog target"), "Modem address", "Probe 1" and "Probe 2" in turn every 30 s. The four addresses must be distinct unicast IPv4 addresses in plain a.b.c.d form (no 0.x, 127.x, multicast or broadcast); otherwise the guard does not run. Each ping gives an answer, a timeout or unknown (the ping could not be sent, or no ping result came within 4 s); a round with an unknown result does not count and starts the qualification again, and so does a gap of more than 45 s, a pause or a change of a target, the mode or the permission. The guard arms only after all four answered for 5 min, both probes included. Probes down with the modem up: alert "internet down" only. Modem and probes down with the LAN host up for 10 min (at least 20 rounds), the clock valid and "Network cycle permission" on: one power cycle of "Modem off time" (10 to 300 s, default 30 s, refused when "Minimum off time" is longer) per incident, through the relay controller (latch, timers, a timed or scheduled run and a running power cycle refuse it). The attempt is saved and read back before the relay opens; when that fails there is no cycle. The used attempt is saved with the record, so after a restart the guard still needs 10 min of answers before the next incident can cycle. At most 2 cycles in 24 h, then a lockout until "Reset network lockout" ("Network lockout"); the reset keeps attempts younger than 24 h counted. A missing or damaged attempt record (also the first boot of a unit that never saved one) and attempt times later than the clock also stop cycling: press "Reset network lockout" once. "Network guard" shows the mode, whether it is armed, the round, the four last results, the attempts in 24 h and the last refusal. 5 min grace after boot and 3 min after a cycle.
- Diagnostics: "Inputs", "Clock", "Last time sync", "Last checkpoint", "Checkpoint age", "Firmware build" (with the OTA image state and the first 16 hex digits of the ELF hash; `/state.json` has all 64), "Partition layout" (the table in flash: label@offset+size:type/subtype/flags per entry), "Unit ID", "Update check", "Boot kind" (0 power-on, 1 software restart, 2 crash, watchdog, brownout or other), "Trip count", "Network lost count", "Modem cycles", "Storage fault", "Start pending", "Checkpoint failed" (the last checkpoint attempt was skipped or a part was not saved), "NVS used entries", "NVS free entries" (history slots are not written below 32 free entries, so the control records keep their room), "Reset reason", "IP address", "ESPHome version", "Wi-Fi signal", "Wi-Fi channel", "Free heap", "Largest free block", "Loop time", "Longest loop" and "Lowest task stack" (since boot; the stack of the loop, SSH, web server, alert and ping tasks each in `/state.json`). `/state.json` also has `off_in_ms` (milliseconds to the earliest armed OFF of the running relay: auto-off, timed OFF or scheduled stop; 0 = due, null = none; not part of the revision), `last_run` (the receipt of the last completed run since the restart, null before one: `elapsed_s`, `kwh`, `cost_eur`, `unpriced_kwh` with `cost_partial` when part of the energy had no price, `partial` for a run kept on through the upload restart, `end` (what switched it off) and `decision`; kept in RAM only, energy up to the OFF decision), the MAC, the running app slot, the longest time between two protection checks, the slowest relay record save and the count of failed memory allocations since boot.
- No restart without an API client or without Wi-Fi (API and Wi-Fi reboot_timeout 0s): the plug runs without Home Assistant and keeps protecting the load when the network is gone.
- Safe-mode boot: after repeated failed boots the plug starts in safe mode, drives the relay pin off at once and still takes an upload over the air, only on port 3232 encrypted with its saved unit key (a unit without a key refuses it; the fallback access point's web upload is refused, as in a normal boot). Its fallback access point keeps the unit's own password; the fleet one stays on a unit without its own and on a unit that has no stored Wi-Fi network (its access point starts before the unit's password can be applied). OTA rollback is off: the bootloader on the plug was built without rollback support, so the setting would do nothing.
- Update self-check: after every committed upload (also of the same build) the plug checks within 5 min that trusted meter readings and a fresh temperature arrive, Wi-Fi is up, the unit key is set, and the unit is commissioned and has no storage fault, without a restart in between (the relay state does not count). A restart planned by `apply_unit` during the check keeps the time already used: the 5 min window does not start again. A unit flashed by serial (no update check record) shows "none" (state 0) until its first upload; a lost or damaged record gives "none" as well, which `verify.sh` never takes as a pass. The result is saved before it is shown; a pass after the 5 min is a failure. "Update check" and "Update check state" (1 running, 2 passed, 3 failed) show the result; `scripts/verify.sh` reads it (see [Recovery](#recovery)).
- Settings export and import: `GET /settings.json` gives the settings as JSON (format `shelly-plug-settings`, version 1, the unit name). `POST /settings?apply=0` with such a file (at most 4096 bytes, sent as `Content-Type: application/json`, else 415; strict JSON: no duplicate or unknown keys, no trailing data, addresses as a.b.c.d unicast IPv4) checks it, lists the changes and answers a `check` digest; `apply=1&check=<digest>` applies exactly that: the same file against the same current values (else 409, check again), every value checked first, only with the relay off, no start pending and no storage fault (else 409), then reads them back; when a value does not take, all values go back to the ones before (500). A file of another unit (its `unit` is not this unit's name) needs `from=<that unit>` on both requests, so a copy between units is always on purpose. Not in the file: relay state, logins and keys, calibration, the safety limits (power, current, temperature, voltage, minimum off time, voltage auto recovery), counters, timers, latches, the alias and the network cycle permission. Schedules act after "Apply schedule" as usual.
  The web login comes from the unit file through a pipe (`unitfile.py curl`, read by `curl -K`), so the password is never on the command line (ps, shell history):
  ```bash
  UF=work/units/<unit>.yaml
  curl --digest -K <(python3 scripts/unitfile.py curl "$UF") http://PLUG/settings.json > settings.json
  curl --digest -K <(python3 scripts/unitfile.py curl "$UF") -H 'Content-Type: application/json' --data-binary @settings.json 'http://PLUG/settings?apply=0'
  curl --digest -K <(python3 scripts/unitfile.py curl "$UF") -H 'Content-Type: application/json' --data-binary @settings.json 'http://PLUG/settings?apply=1&check=<digest from the check>'
  ```
- Access: web page on port 80 (entities in groups: control, protection, schedules, timers, energy and cost, network, diagnostics, settings), Prometheus metrics at `/metrics` (numbers; of the texts only "Firmware build", "Unit ID", "Update check" and "Appliance health"; ends with `esphome_scrape_complete 1`), `/history`, `/history.json`, `/decisions` and `/trip_trace`, `/state.json` (one bounded snapshot: unit, boot, revision, relay, latches, cut-offs, block reason, readings, update check, diagnostics), `/settings.json`, `/settings`, `/nonce` and `/confirm` (exact arguments only), all behind HTTP Digest login (the unit's web login; a unit without one makes a random one it does not show). No upload through the web page or the fallback access point's portal: `POST /update` answers 403 in every boot mode (the portal only sets Wi-Fi). ESPHome API on port 6053, encrypted with the unit key; closed on a unit without a key except in the enrollment window. OTA on port 3232, encrypted with the same key, only with nothing pending (the relay may be on); a unit without a key refuses every upload, also in safe mode.
- SSH console on port 22, with the unit's SSH login and public keys (no login before they are provisioned; the host key is provisioned or made on the plug once and kept; a failed read never makes a new one): `help`, `status` (relay, meter, uptime, heap and the texts "Last request", "Block reason", "Last trip", "Inputs", "Clock", "Next schedule event", "Watchdog status", from a snapshot the main loop makes every second), `events`, `alerts`, `history`, `relay on|off|toggle` and `led on|off|toggle` (handed to the main loop, through the relay controller; the answer waits at most 2 s; an ON is refused when a switch-off came after it was typed, and an ON the loop did not take within the 2 s is withdrawn and answered "(refused)", so it never runs later), `heap`, `tasks` (at most 24 tasks), `restart` (answers "restarting", or "restart refused: storage fault"). A client that does not read is dropped after 30 s; it never holds up the main loop.


## What you lose

| Stock Shelly OS | This firmware |
| --- | --- |
| Shelly app, Shelly Cloud, remote access | none; local network only (use your own VPN for remote access) |
| Graphs and history in the app | history on the plug (last hour, 48 hours, 62 days, 24 months; `/history`), longer with Prometheus/Grafana |
| Matter | none |
| Shelly scenes, scripts, webhooks, MQTT | not included (ESPHome can add MQTT if you edit the YAML) |
| Shelly firmware updates and support | you build and update it yourself |
| Schedules: many timers, weekdays | two daily schedules (every day, Mon-Fri or Sat-Sun), a sun schedule, auto-off and timed runs |
| Easy reset to factory firmware | only over UART, see the caution box above |

ESPHome cannot provide the Shelly app, Shelly Cloud or Matter.


## Hardware

| Part | Value |
| --- | --- |
| Model | Shelly Plug M Gen3, S3PL-30110EU |
| SoC | ESP32-C3 (ESP-Shelly-C38F), 8 MB flash |
| Relay | GPIO0 |
| Button | GPIO7 (active low, internal pull-up) |
| Power meter | BL0942 on UART: ESP TX GPIO4, ESP RX GPIO5, **4800 baud** in this YAML (see below) |
| BL0942 CF/ZX | GPIO3 |
| NTC | GPIO1 (ADC1_CH1), 10 kΩ at 25 °C, B 3950 |
| RGB LED | red GPIO18, green GPIO10, blue GPIO19, active low |
| Flash layout | Shelly 2.2.0 table at `0x10000`, app slots `0x300000` (`work/PlugMG3-stock-2.2.0.csv`) |

The pin map comes from [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/devices/PlugMG3.md).
free-shelly-ota lists the BL0942 at 9600 baud; this YAML uses 4800. If your meter stays silent, a power-cycle first, then try
`baud_rate: 9600` in `work/plugm-full.yaml`. A silent meter is a meter fault after 30 s, and the relay cannot be switched on
while it lasts.


## Convert from stock Shelly firmware

The conversion uses [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota) (Apache-2.0): it packs the ESPHome build
into a Shelly-style OTA package that the stock firmware installs like a normal update. No soldering is needed for this direction.

### 1. Before you start

- [ ] The plug runs **Shelly's own firmware**, not ESPHome yet.
- [ ] Its firmware is **2.2.0 or later** (Shelly app or web page: Settings, Firmware). This repository uses the 2.2.0 flash layout
      (app slots `0x300000`). See [Which firmware is on the plug](#which-firmware-is-on-the-plug) if it is older.
- [ ] You know its IP address (Shelly app or your router), or the PC is joined to the plug's own access point (the default
      address of `send`).
- [ ] The plug can reach the PC: same network, TCP port 8000 on the PC not blocked by a firewall (the plug downloads the package
      from the PC).
- [ ] A Linux PC with Docker, `git`, bash, Python 3.10+ with PyYAML, `curl`, `flock`, `ssh`, `ssh-keygen` and `openssl` (the
      build runs ESPHome `2026.12.1` in Docker; the first build downloads the toolchain). The scripts support Linux.
- [ ] You have read the caution box at the top. A 3.3 V USB-UART adapter at hand is your only way back if something fails.

There is no network backup of Shelly's flash. A full backup needs UART (`esptool read-flash`, see
[Way back to Shelly firmware](#way-back-to-shelly-firmware)).

#### Which firmware is on the plug

| Firmware | What to do |
| --- | --- |
| 2.2.0 or later | Go on with step 2. |
| older (1.8.99, 2.0.x, 2.1.0) | Update to the current stable firmware in the Shelly app or web page, or send Shelly's own package with free-shelly-ota: `python3 ota.py fetch PlugMG3 --insecure`, then `python3 ota.py restore PlugMG3 --ip <plug IP>`. If the plug still reports the old version, wait until it has run for more than about 130 s and run `restore` again. Check the version before step 2. |

**Never send this package to a plug on firmware older than 2.2.0** (the old layout has smaller app slots). `send` refuses it;
do not override that with `--force`. On a plug with the old layout, a mismatched package can replace the bootloader without
writing an app.

### 2. Get the sources

```bash
git clone https://github.com/oxynatOr/free-shelly-ota.git
git clone <URL of this repository> shelly-plug-m-gen3-esphome
python3 -m venv venv && . venv/bin/activate
pip install -r free-shelly-ota/requirements.txt
```

Keep both folders side by side.

### 3. Configure

```bash
cd shelly-plug-m-gen3-esphome
cp work/secrets.yaml.example work/secrets.yaml
chmod 600 work/secrets.yaml
```

Fill in every key in `work/secrets.yaml` (comments in the example explain each one). It holds the fleet values only, the same
for every plug: the fallback access point password, the Gotify URL (without a token) and its CA, the landing page address and
the NTP server. Nothing unit-specific goes into the image (see [Secrets](#secrets)).

Then edit `work/plugm-full.yaml`:

- `timezone:` in the `time:` block: your tz database name, for example `America/New_York` (schedules, night mode, the night
  tariff and the daily and monthly totals use it; UTC until you set it);
- `latitude:` and `longitude:` in the `sun:` block: your location for the sun schedule (0.0 and 0.0 until you set them).

The image contains no Wi-Fi credentials; you enter them on the plug after the conversion (step 6). The BL0942 references in the
YAML were measured on one unit by free-shelly-ota contributors; each plug has its own calibration on its page ("Voltage gain",
"Current gain", "Power gain", "Temperature offset") to match a known meter.

### 4. Build the conversion package

```bash
(cd ../free-shelly-ota && python3 ota.py fetch PlugMG3 --insecure)   # Shelly's official package, kept in free-shelly-ota/fw/
python3 ../free-shelly-ota/ota.py build PlugMG3 --compile work/plugm-full.yaml --tag first --image ghcr.io/esphome/esphome:2026.12.1
```

- `--insecure` is needed because Shelly's update server uses a private CA; the hash in the download URL still guards the file.
- The package lands in `free-shelly-ota/out/` as `PlugMG3-firmware.ota-<date>-first.zip`.
- `build` checks the image against your `secrets.yaml` and warns with the names of the secrets it finds inside. That warning is
  expected here: **the ZIP contains your fleet values (the fallback access point password among them) in plain text. Do not
  share, upload or commit it.**
- `scripts/build.sh` is for the updates after the conversion: it builds only the ESPHome app image, no Shelly package.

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

`EFUSE write error bit[...]` lines in the log do not by themselves mean a failure: the line in row 3 decides. `--log-file` keeps
the whole run in `logs/` for a report. Shelly's settings and Wi-Fi are gone after the flash.

### 6. First start

If no access point appears after a power cycle, only UART helps.

With no Wi-Fi saved, ESPHome opens its fallback access point about 90 seconds after boot (ESPHome's default `ap_timeout`).

1. Join the Wi-Fi network **`plugmg3-<mac6>`** (the last 6 hex digits of the plug's MAC; `PlugMG3-fallback` in safe mode) with
   the fleet `ap_password` from your secrets.
2. The captive portal opens (or browse to the portal address ESPHome shows); choose your Wi-Fi and enter its password. The
   portal only sets Wi-Fi: it takes no firmware upload.
3. The plug joins your network with the hostname `plugmg3-<mac6>`; find its IP in your router. Its web page asks for a login
   that does not exist yet: provision it first (step 7).
4. If the relay or LED does not react after step 7, unplug the plug, wait at least 30 seconds and plug it in again: after the
   conversion the relay and LED can stay dead until such a power-off, while Wi-Fi and the meter already work.

### 7. Provision the unit

The image carries no unit secret. Each plug gets its own unit file and is provisioned once over the encrypted API, by hand.

1. Make `work/units/plugmg3-<mac6>.yaml` from `work/units.example.yaml` (mode 0600; `work/units/` is ignored by git): a new
   key (`openssl rand -base64 32`), web login, SSH login, SSH public keys, an SSH host key (`ssh-keygen -t ed25519 -N "" -f key`,
   or `""` to let the plug make its own), the access point password, the Gotify token and optionally the MAC. Check it:
   `python3 -I scripts/unitfile.py check work/units/plugmg3-<mac6>.yaml`. Provision on a network where only the PC and the plug
   talk.
2. Press the plug's button once (short press) with the relay off: the API takes a first key for 5 min (enrollment).
3. Run `UNIT=plugmg3-<mac6> PLUG_IP=<plug IP> PLUG_JUMP=<ssh host> scripts/provision.sh --enroll` (`PLUG_JUMP=localhost` when
   the PC reaches the plug itself). It sets the key, reconnects with it, checks that the relay is off, sends the values and
   applies them; the plug restarts and comes back commissioned.
4. Set the calibration on the unit if its meter needs it, import the settings of another unit if wanted (`/settings`). From then
   on updates go through `scripts/upload.sh` (next section).

`scripts/provision.sh` runs `scripts/provision.py` (in the ESPHome image) through a tunnel to the API port; by hand only. It connects with the unit key only (never another key), sends `set_web_login`, `set_ssh_login`, `set_ssh_authorized_keys`, `set_ssh_host_key`, `set_ap_password`, `set_gotify_token` and `apply_unit`; each answers success or the reason, and one refusal stops the run. The setters need the unit key and the same maintenance state as `apply_unit`. They only stage the values; `apply_unit` writes them as one set, and staged values that were not applied are dropped at the next restart (so `--no-apply` leaves the unit as it was). The set (web, SSH and access point logins, SSH keys, host key, Gotify token) lives in one of two credential banks in the unit's NVS namespace (`cred_a`, `cred_b`), and a small checked selector (`cred_sel`) names the bank in use. `apply_unit` merges the staged values (removals included) into the set in use, writes the whole new set into the other bank, reads it back and only then switches the selector; the old bank stays. A power loss at any point leaves the old set or the new one, never a mix. Before the write it checks that the bank, the selector and the reserve of 32 free NVS entries fit; if not, or if the write or read-back fails, nothing is applied ("staged values not committed"), the set in use stays and the relay is not touched. Normal boot and safe mode (the access point password) read the set through the same reader, which writes nothing: a selector that is not valid takes the valid bank of the higher generation, a selected bank that is not readable takes the other bank, and with no valid bank the unit reads the per-key values of earlier images (the legacy keys `web_user`, `web_pass`, `ssh_user`, `ssh_pass`, `ssh_keys`, `ssh_hk`, `ap_pass`, `gotify`); the boot log names the source and what was wrong. The legacy keys are the fallback and are never written or removed by this image: after the first bank apply they are stale (they keep the values from before it). An older image in the other app slot reads only them, so after going back to it the unit has the logins from before the first bank apply; and an apply made by such an older image changes only the legacy keys, which this image ignores while its banks are valid. The API key keeps its own guard. `apply_unit` needs the relay off, nothing pending and no storage fault, and restarts the plug 1 s after its answer. After it the plug must come back with a new boot (an uptime shorter than both the uptime before and the time since the apply), "Commissioned" on and "Unit ID" the name (and the MAC of the unit file when given), within 120 s; the script refuses to apply when it cannot read the uptime first. A commissioned unit is left alone unless `--force`. `--clear-key` asks the plug to take the key off, only for the unit's MAC with the relay off, no storage fault and no start pending (checked by the script from "Relay", "Storage fault" and "Start pending"; an image without "Start pending" is refused; outside maintenance the plug's key guard puts the key back, see What the image has); it prints "clear request accepted, final key state unverified".

### Troubleshooting

| What you see | What to do |
| --- | --- |
| `send` refuses: update target slot is not 0 | `python3 ota.py restore PlugMG3 --ip <plug IP>`, wait 2 min, `--dry-run` again. |
| `Not committed` | The plug started less than about 2 min ago. Keep it powered, wait, run `send` again. |
| The plug never downloads the ZIP | Firewall on the PC (port 8000), PC and plug on different networks, or a wrong `--host`. |
| `send` refuses the layout | The plug runs firmware older than 2.2.0: update it first (table above). |
| No `plugmg3-<mac6>` access point after the flash | Power-off for 30 s. Still nothing: UART shows what runs (115200 baud). |
| The web page asks for a login you never set | The unit is not provisioned yet: step 7. |
| `provision.sh --enroll` is refused | Press the button once with the relay off, then run it within 5 min. |
| Relay or LED dead, everything else works | Power-off for 30 s. |
| Switch-on refused, "not commissioned" | The unit has no key or web login yet: step 7. |
| Voltage, current or power differ from a known meter | Set "Voltage gain", "Current gain", "Power gain" on the unit's page (relay off). |
| Meter values are NaN, relay will not switch on (meter fault) | Power-off for 30 s. Still NaN: try `baud_rate: 9600` for the BL0942 (this YAML uses 4800, upstream lists 9600). |

More cases: [free-shelly-ota Troubleshooting](https://github.com/oxynatOr/free-shelly-ota/blob/main/docs/troubleshooting.md).


## Updates after the conversion

Later builds go straight over ESPHome OTA on port 3232, encrypted with the unit key; no Shelly package is involved. `upload.sh`
does not compile: run `build.sh` first.

All scripts run on the PC (Linux with Docker, bash, python3 with PyYAML, curl, flock, ssh), inside the repository, one at a time (a lock in `~/.cache`; the ports, the build cache and `out/` are shared). Between an upload and its verification a lease (`~/.cache/shelly-plug-ota.lease`, a token in `out/lease.token`, 15 min) keeps other runs out; `verify.sh` of the same `out/` continues under it and ends it. Unknown arguments are refused.

```bash
scripts/build.sh                                           # compiles, freezes out/firmware.ota.bin and out/image.txt (sha256, size, ELF hash)
UNIT=<unit> PLUG_IP=<plug IP> PLUG_JUMP=<ssh host> scripts/upload.sh   # preflight, then the upload of exactly those bytes
UNIT=<unit> PLUG_IP=<plug IP> PLUG_JUMP=<ssh host> scripts/verify.sh   # checks the unit runs them; keeps them as the unit's last verified image
```

`build.sh` needs `work/secrets.yaml` and Docker (the ESPHome image), no unit file and no jump host. It builds the ESPHome app image only (no package, bootloader or partition table), checks the upload gate in the generated source (`tests/generated_gate.py`, read only, no network; a failure stops the build), prints the stack report (`tests/stack_report.py`, read only, no network) and copies the image out of the build cache at once; `upload.sh` and `verify.sh` take the run lock first and refuse when the bytes changed since (`upload.sh` without `--file` also without `out/image.txt`). `upload.sh` reads `work/units/$UNIT.yaml`, opens an SSH tunnel through the jump host (owned by its control socket, strict host key check, fails when a port is in use) and checks, read only, with the unit's Digest login: "Unit ID" is `$UNIT`, the relay state (unknown refuses; on: only an image with the relay hold, `plugcheck.py holdsafe`), "Partition layout" is the one of `work/PlugMG3-stock-2.2.0.csv`, and the MAC of the unit file (when given) is the plug's MAC in `/state.json`; it records the running app slot in the receipt. Any doubt refuses. The relay may be on. The plug checks again before it takes the upload (the unit key, nothing pending). An older image without the relay hold refuses an upload with the relay on: switch the relay off by hand for that one upload. The upload is encrypted with the unit key (`ESPHOME_OTA_KEY` in the environment). The result is `not_started`, `started_unknown` (the transfer began, its end is not confirmed) or `committed`, in `out/receipt.json`. No provisioning runs here. `PLUG_IP` (the plug's address) and `PLUG_JUMP` (an SSH host that reaches the plug, `localhost` when the PC reaches it itself; key login and a known host key, the scripts run ssh with `BatchMode` and strict host key checking) have no defaults and must be set; `UNIT` defaults to `plugmg3`; `ESPHOME_IMAGE` overrides the pinned ESPHome image. The stack report: `components/stack_usage` builds the project sources with `-fstack-usage` (GCC writes one `.su` file per translation unit; the option is a report only), and the report prints the frame in bytes and its qualifiers of the web handlers (settings, history, decisions, Prometheus, the login guard), `get_header_to`, `web_job_`, the JSON builders and the SSH console commands, then the 15 largest frames, with names only (no paths, no source). A dynamic frame (no compile-time bound) is flagged. The web server task stack is the `config.stack_size` of the generated `web_server_idf.cpp` (4512 B in ESPHome 2026.12.1; there is no sdkconfig option for it); a frame on that task larger than the stack minus 1500 B fails the build, and so do missing frames of the three handlers or a missing stack size. A function that was inlined has no line of its own.

`out/receipt.json` records the run without credentials: revision, image sha256, size and ELF hash, unit, transfer result, check result, boot id. `verify.sh` keeps a copy of it next to the unit's last verified image.


## Recovery

- `scripts/verify.sh` after every committed upload, within one 7 min deadline: "Unit ID" is the unit name first; then `/state.json` of the plug: the same unit, all 64 hex digits of the ELF hash of `out/firmware.ota.bin`, commissioned (the relay may be on), "Update check state" 2; `/metrics` with the login complete (end marker, required samples valid) and 401 without; a second `/state.json` 2 s later with the same boot and a higher uptime (a curl error after an HTTP code counts as no answer); "Partition layout" equal to `work/PlugMG3-stock-2.2.0.csv` (label, offset, size, type, subtype, flags), checked right after the identity and before any recovery; the MAC of the unit file; the app slot differs from the one before the upload. On a pass the image, its record and the receipt go into a new generation directory `$LAST_GOOD_DIR/<unit>/gen/<time>-<sha12>/` (default `~/shelly-plug-firmware`) and the link `$LAST_GOOD_DIR/<unit>/current` is switched to it by one rename, so the image and its record always change together; older generations are removed. A flat `last-good.bin`/`last-good.json` of an older layout is still used when no `current` exists.
- On any failure there is no automatic upload, with one exception: when the new image is positively identified (right unit, its ELF hash) and its self-check failed (state 3), `verify.sh` uploads the unit's last verified image once (its record must match it), under the same gates as any upload (with the relay on, a last verified image older than the relay hold is refused), and checks it with its own self-check: its full ELF hash in a slot other than the one the recovery upload's preflight saw (`recovery=verified` in the receipt); an older image (no `/state.json`) only when it answers as the unit with that layout text (`verified_legacy`); else `unverified`. The run still fails. Wrong unit, no answer, incomplete metrics, a timeout, a layout difference, an uncertain transfer (`ROLLBACK=0`) or no kept image: no upload, the plug stays as it is for you to look at.
- No OTA image answers (crash loop): after repeated failed boots ESPHome starts in safe mode: the relay pin is driven off, and it takes an upload encrypted with the saved unit key: `scripts/upload.sh --file <last good image> --recovery` by hand (the file must be inside the repo, e.g. `out/`; `--recovery` skips the web preflight, which safe mode cannot answer). A unit without a key in safe mode takes no upload.
- No network at all: power cycle the plug; without Wi-Fi it opens the fallback access point (Wi-Fi setup only, no upload).
- The bootloader has no rollback (see Safe-mode boot), so the recovery is always a new upload.


## Using the plug

- **Web page:** `http://<plug IP>/` with the unit's web login (HTTP Digest) shows every sensor, switch, limit, schedule and the
  history charts.
- **Metrics:** `http://<plug IP>/metrics` for Prometheus, behind the same Digest login. Prometheus has no Digest client: use the
  adapter in [LAN landing page and monitoring](#lan-landing-page-and-monitoring-optional), or scrape through another proxy that
  answers the Digest challenge.
- **State and history:** `/state.json`, `/history`, `/history.json`, `/decisions`, `/settings.json` (all behind the login).
- **SSH:** `ssh <ssh_username>@<plug IP>` with the unit's SSH login or key, then `status`.
- **Alerts:** `gotify_url` in `work/secrets.yaml` is the Gotify message endpoint without a token; each unit's token is
  provisioned from its unit file and sent in the `X-Gotify-Key` header.
- **Home Assistant or ioBroker:** optional, through the ESPHome API on port 6053 with the unit key.
- **Moving the plug to another Wi-Fi:** without its saved network the plug opens its fallback access point (`plugmg3-<mac6>`,
  the unit's own `ap_password`) after about 90 s.


## LAN landing page and monitoring (optional)

These are examples for a Linux server on your LAN with nginx, Prometheus and Grafana; the plug works without them. Replace the
documentation addresses and the unit names with your own.

An nginx server on your LAN serves `https://<server>:8443/u/<unit>/` (the vhost uses the documentation address `192.0.2.10`, port `8443` and the LAN `192.0.2.0/24`: put in your own; LAN and localhost only, an owner login, only this Host name): the page of one unit. It reads `/state.json` of that unit once per refresh (every 5 s, never two at a time, older answers ignored) and shows the unit, relay, "Next OFF" (the time left to the armed auto-off, timed OFF or scheduled stop at the read, from `off_in_ms`), power, voltage, temperature, active cut-offs, "Block reason", "Next eligible ON", "Last request", "Last run" (from `last_run`), the read age and an On button. The button shows only when the plug says a switch-on by hand would pass now (not while on, latched or cut off). The click asks the plug for a single-use confirmation of the revision shown (`GET nonce?action=on&rev=N`, 60 s); the plug refuses when anything changed (relay, latch, cut-off, timer, limits, a decision), then `POST confirm?action=on&nonce=...` switches on after every gate is checked again and answers with the decision number. Only ON goes through this page; switch off on the plug's own page. Pages are not cached and cannot be framed; a POST from another origin is refused.

nginx has no Digest client, so the requests it lets through go to a small adapter (`deploy/nginx/shelly-plug-digest.py`, systemd unit `shelly-plug-digest.service`) on a Unix socket only the nginx workers (group `shelly-plug`) can open. The adapter allows only the exact routes (`state.json`, `nonce` and `confirm` for ON, `metrics`), no body, no redirects, 4 requests at a time, bounded time and size; before a nonce or a confirm it reads the plug's `/state.json` and refuses when the plug does not answer as that unit. It answers the plug's fresh Digest challenge for every request. Its units file has one line per unit `name http://ip username:password` (the unit's web login) in `/etc/shelly-plug/units` (root, mode 0600, not in git); after a change, restart the service.

Prometheus has no Digest client, so the vhost has a loopback-only adapter as well: one target per unit, `http://127.0.0.1:8444/u/<unit>/metrics` (`deploy/prometheus/shelly-plug-scrape.yml`, labels `instance` and `unit_id`). A plug that does not answer gives 502 or 504 (target down), never an old answer.

Files: `deploy/nginx/shelly-plug.vhost` goes to `/etc/nginx/sites-enabled/`, `deploy/nginx/index.html` and `deploy/nginx/plug.js` to `/var/www/shelly-plug/`, `deploy/nginx/shelly-plug-digest.py` to `/usr/local/lib/shelly-plug/`, `deploy/nginx/shelly-plug-digest.service` to `/etc/systemd/system/`. `deploy/prometheus/shelly-plug-rules.yml` and `shelly-plug-inventory.yml` go to the Prometheus rules, the job of `shelly-plug-scrape.yml` under `scrape_configs`. The rules are per unit and scoped to the job: not scraped, incomplete scrape, expected unit without a target, latched trip, active cut-off by cause, trips, load while off, lost, unconfirmed or stuck alerts, meter or temperature not usable, crash restart, repeated restarts, failed or stuck update check, not commissioned, NVS low and reserve, storage fault, stale or failed checkpoint, network lost, modem cycled, network lockout. `deploy/grafana/shelly-plug-dashboard.json` is the Grafana dashboard: unit picker from the inventory, reachability, current state only while the unit is scraped (else unknown), power, voltage, current, temperature, energy, unpriced energy (counted without a valid clock, so without cost) and its net change over 15 min (above 0: new unpriced energy; below 0: a counter reset), the minimum closing margin of the last minute (the lower of "Voltage limit high" and 240 V minus "Voltage max 1m", minutes with samples only; below 0 a switch-on would have been refused), approximate event rates, Wi-Fi, sample ages, heap, loop and stack, status texts. The secret `gotify_action_url` is the landing page address.


## Secrets

`work/secrets.yaml` holds the fleet values only (fallback access point password, Gotify URL and CA, landing page address, NTP server). Each unit has its own file `work/units/<name>.yaml` (`work/units.example.yaml`): unit key, web login, SSH login, SSH keys and host key, access point password, Gotify token, optionally the MAC. Neither is in git; keep mode 0600. The unit file is read strictly: every key once, exact strings (quote them), no unknown key, each value as the plug checks it, a 32-byte base64 key that is not all zero.
The image in `out/` carries only the fleet values (the fallback access point password in plain text); no unit secret is in the image.


## Tests

```bash
bash tests/run.sh
```

Needs g++ (C++17), node, python3 with PyYAML, and promtool (on PATH, or the local image `prom/prometheus:v3.7.3`), plus the local ESPHome image for the metrics upstream check; a missing tool fails the run. It runs:
- `tests/test_logic.cpp` against `work/plug_logic.h` (relay controller, protection, input readiness and limits, schedules with DST, alerts, energy, history, power quality, LED, identity, calibration, settings checks, strict JSON, query checks, appliance health and load learning, nonce, network guard, update self-check; plus reproduction cases against the old logic in `tests/old_logic.h` and `tests/old_overload.h`);
- further programs: `tests/glue_test.py` (the glue of `work/glue/` with fake ESPHome parts), `tests/import_cases.py` (settings import, also against the real ArduinoJson when `ARDUINOJSON_SRC` is set), `tests/ops.py` (scripts and rules shape), `tests/plug-rules-test.yml` (promtool);
- `tests/scripts_test.py` (upload, verify, recovery and the unit file against a fake plug), `tests/adapter_test.py` (the Digest adapter routes), `tests/ota_gate_test.py` (the fallback access point's web upload is refused in a normal boot and in safe mode), `tests/provision_store.cpp` (the credential banks against a simulated NVS that loses power before every write, commit, selector update and cleanup step: both readers see the whole old or the whole new set, deletes included; bad selector, unreadable bank, full namespace, legacy-only boot without a write, upgrade from the legacy keys, legacy keys untouched, staged values that cannot be read or are invalid), `tests/ext_glue.py` (functions of `work/plug_ext.h` outside `work/glue/`: schedule apply, checkpoint, calibration gate, `off_in_ms`, the next event text, alert priority), `tests/landing_test.js` (the LAN page: one read in flight, "Next OFF", "Last run"), `tests/trip_trace.cpp` (the readings before a trip: ring, stale frame, negative power, the relay opens before the freeze, frozen contents kept, gap record only for missing frames, reset, failed save, bounded JSON, at most 512 B), `tests/generated_gate.py` (the upload gate check of the generated source, against its fixture), `tests/stack_report.py` (the build's stack report, against synthetic frames: one over the limit, a missing handler, no frames and no stack size must fail), `tests/plug-rules-units-test.yml` and `tests/monitoring_check.py` (rules and dashboard against two units, the entity names and ids, the select options, the unpriced energy panels and the closing margin panel; an internal entity is refused), `tests/dashboard_check.py` (every dashboard query run by promtool: data while the unit is scraped, no current state while it is not; a group_left() copy and an ungated copy must fail);
- static checks of `work/`: GPIO0 is written in one function only, the Relay switch goes through the controller, the restarts by hand go through the storage fault check, the entity names of `tests/kept_names.txt` and the main ids still exist, the history format is version 1, `history.js` parses, the YAML uses fleet secrets only and no API key.
It prints one line per test and `passed N failed M`; a failed test, a child program that crashes or exits nonzero, or a missing tool gives exit code 1. Build output goes to a new directory under `${TMPDIR:-out}/plug-tests`, removed at the end.


## Way back to Shelly firmware

There is no way back over the network: once ESPHome's bootloader runs, free-shelly-ota's `restore` gets no answer, and Shelly's
app image pushed through ESPHome OTA stops with `no valid boot state!` and restarts in a loop. This image also refuses any upload
that is not encrypted with the unit key, and it has no partition access. The only route is UART, done by hand; free-shelly-ota
documents it with Shelly's 2.0.1 package (factory data intact).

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

## FAQ

**Can I go back to Shelly firmware?** Only over UART: open the plug, solder to its UART pads, write Shelly's firmware with
`esptool`. Not over Wi-Fi. See [Way back to Shelly firmware](#way-back-to-shelly-firmware).

**Does it work with the Shelly app or Shelly Cloud?** No. Everything is local.

**Do I need Home Assistant?** No. The plug runs standalone: web page, metrics, SSH, schedules and Gotify work without it. It can
still join Home Assistant through the ESPHome API with the unit key if you want.

**Why did my ESPHome plug restart every 15 minutes?** ESPHome's `api:` reboots the device after 15 min without an API client.
This firmware sets `reboot_timeout: 0s` for the API and for Wi-Fi.

**Why does the BL0942 read NaN?** Usually the baud rate: this YAML uses 4800, free-shelly-ota lists 9600. Try the other one.

**Does it work on the Shelly Plug S Gen3 or other models?** No. Pins and flash layout are specific to the Plug M Gen3.
free-shelly-ota lists other devices.

**Where is a ready-made binary?** There is none: the image embeds your fleet values (`work/secrets.yaml`). Build it yourself.
The unit keys and logins are never in the image; they are provisioned per plug.

**Why is the web page locked after the conversion?** A unit without its web login makes a random one it does not show, so the
page stays closed until you provision it ([step 7](#7-provision-the-unit)).


## Repository layout

- `work/plugm-full.yaml`: the ESPHome configuration.
- `work/plug_logic.h`: relay controller, protection, schedule resolver, alert queue, energy accounting, LED renderer, strict JSON and query checks; plain C++17 without ESPHome, built and run by the host tests.
- `work/plug_ext.h` and `work/glue/*.h`: ESPHome glue around `plug_logic.h`: meter input, alert sender, history (`/history`, `/history.json`), decision log (`/decisions`), readings before a trip (`/trip_trace`), `/state.json`, settings, network guard, status texts, SSH read commands; the YAML calls into it. The function groups in `work/glue/` are compiled by the image and by the host tests alike.
- `work/history.js`: history charts on the web page and on `/history`.
- `work/components/ssh_console/`: the SSH console component.
- `work/components/ota_key_required/`: holds the OTA and API loops until the unit key and maintenance allow them.
- `work/components/prometheus/`: the metrics handler, a changed copy of ESPHome 2026.12.1's, under ESPHome's GPLv3 licence for C++ (see Credits and licence) (`UPSTREAM.sha256`: the upstream files it was made from; `tests/run.sh` fails when the build image has others).
- `deploy/nginx/`: LAN landing page per unit and Prometheus scrape adapter for a server on your LAN (vhost, `index.html` and `plug.js`, Digest login adapter `shelly-plug-digest.py` with its systemd unit).
- `deploy/prometheus/`: alert rules, the unit inventory and the scrape job; `deploy/grafana/shelly-plug-dashboard.json`: dashboard.
- `work/PlugMG3-stock-2.2.0.csv`: Shelly 2.2.0 partition table the build uses.
- `work/secrets.yaml.example`: the fleet keys `work/secrets.yaml` must contain; `work/units.example.yaml`: the unit file.
- `scripts/build.sh`, `scripts/upload.sh`, `scripts/verify.sh`, `scripts/provision.sh` (`provision.py`): build, flash, check after the flash, provision. `scripts/common.sh`, `scripts/unitfile.py` (the one strict unit file reader) and `scripts/plugcheck.py` (image, JSON, metrics, layout and receipt checks) are shared by them.
- `tests/`: host tests (see Tests).
- `LICENSE`, `LICENSES/`: licence texts (see Credits and licence).


## Credits and licence

- This repository: [MIT](LICENSE), except:
  - `work/PlugMG3-stock-2.2.0.csv`, copied from free-shelly-ota under the [Apache License 2.0](LICENSES/Apache-2.0.txt) (its
    notice: [LICENSES/free-shelly-ota-NOTICE.txt](LICENSES/free-shelly-ota-NOTICE.txt));
  - `work/components/prometheus/`, derived from ESPHome's `prometheus` component (ESPHome 2026.12.1; `UPSTREAM.sha256` pins the
    originals) and under ESPHome's licence: its C++ files (`prometheus_handler.h`, `prometheus_handler.cpp`) under the
    [GNU GPL v3](LICENSES/GPL-3.0.txt), its Python file (`__init__.py`) under ESPHome's MIT licence.
- [free-shelly-ota](https://github.com/oxynatOr/free-shelly-ota) (Apache-2.0): conversion tool, PlugMG3 profile, pin map,
  partition table, BL0942 calibration references (issue #122).
- [ESPHome](https://esphome.io) (MIT for Python, GPLv3 for C++) and [libssh](https://www.libssh.org) (LGPL-2.1, pulled as the
  ESP-IDF component `david-cermak/libssh`).
- Shelly is a trademark of Shelly Group. This project is not affiliated with or endorsed by Shelly.
