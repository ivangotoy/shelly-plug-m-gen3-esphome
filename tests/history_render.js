// Renders work/history.js against a small DOM stub and fake /history.json answers: signed power axis,
// clipped bins marked, load steps listed with times since boot, the minute energy with a missing minute shown as no
// data, one the last clear dropped as cleared with its reason, and a measured zero as 0, hour bars labelled in UTC (the
// autumn DST fold gives two different labels), gaps not zero;
// a 503 on one series (device busy) still requests and renders the later ones and names the failed series.
"use strict";
const fs = require("fs");
const path = require("path");
const src = fs.readFileSync(path.join(__dirname, "..", "work", "history.js"), "utf8");
let passed = 0, failed = 0;
const check = (name, ok, why) => {
  console.log((ok ? "PASS " : "FAIL ") + name + (ok ? "" : ": " + why));
  ok ? passed++ : failed++;
};
const els = {};
const el = (id) => (els[id] = els[id] || { id, innerHTML: "", textContent: "", style: {} });
global.document = {
  getElementById: (id) => (id === "plug-history" ? null : el(id)),
  createElement: () => ({ style: {}, innerHTML: "" }),
  body: { appendChild: () => {} },
};
global.setInterval = () => 0;
const minute = Date.UTC(2026, 11, 19, 10, 2) / 1000;  // 10:02 UTC; 10:01 has no entry, 10:00 a measured zero
const fold = Date.UTC(2026, 9, 25, 0) / 3600000;  // 2026-10-25 00:00 UTC: 03:00 twice in a UTC+2/UTC+3 zone (00:00 and 01:00 UTC)
const answers = {
  power: { series: "power", step_s: 10, uptime_ms: 1000000, items: [[120.0, 5, 0], null, [-40.0, 5, 0], [3276.7, 5, 2], [80.0, 5, 0]],
    steps: [{ seq: 3, ms: 30000, from_w: 100, to_w: 160 }, { seq: 4, ms: 940000, from_w: 160, to_w: -40 }],
    open_utc_s: minute + 60, minutes: [{ utc_s: minute, wh: 0.211, f: 0 }, { utc_s: minute - 120, wh: 0, f: 2 }] },
  hour: { series: "hour", items: [{ k: fold, kwh: 0.1, eur: 0.01, f: 0 }, { k: fold + 1, kwh: 0.2, eur: 0.02, f: 0 },
    { k: fold + 2, kwh: null, eur: null, f: 1 }] },
  day: { series: "day", items: [{ k: 20000, kwh: 1.5, eur: 0.2, f: 2 }] },
  month: { series: "month", items: [{ k: 2026 * 12 + 9, kwh: 30, eur: 4, f: 0 }] },
};
let busy = new Set();  // series the device answers 503 (one history formatter at a time)
let asked = [];
global.fetch = async (url) => {
  const s = new URL(url, "http://plug").searchParams.get("series");
  asked.push(s);
  if (busy.has(s)) return { ok: false, status: 503, json: async () => ({ error: "busy" }) };
  return { ok: true, json: async () => answers[s] };
};
const reset = () => { for (const k in els) { els[k].innerHTML = ""; els[k].textContent = ""; } asked = []; };
// Settles once every chained fetch of load() has run (each await is a microtask, setImmediate runs after them).
const settle = (f) => setImmediate(() => setImmediate(f));
new Function(src)();
setImmediate(() => {
  const pw = el("hist-power").innerHTML, hr = el("hist-hour").innerHTML;
  const csv = (s) => decodeURIComponent((el("hist-" + s).innerHTML.match(/charset=utf-8,([^"]*)"/) || [,""])[1]);
  check("csv_fold_gap", csv("hour") === "utc,kwh,eur,flags,newest\r\n" +
    "2026-10-25T00:00:00.000Z,0.1000,0.0100,0,0\r\n" +
    "2026-10-25T01:00:00.000Z,0.2000,0.0200,0,0\r\n" +
    "2026-10-25T02:00:00.000Z,,,1,1", csv("hour"));
  check("csv_day_month", csv("day").endsWith("2024-10-04,1.5000,0.2000,2,1") &&
    csv("month").endsWith("2026-10,30.0000,4.0000,0,1"), csv("day"));
  const ys = [...pw.matchAll(/[ML]([\d.]+) ([\d.]+)/g)].map((m) => Number(m[2]));
  const zero = Number((pw.match(/y1="([\d.]+)"/) || [])[1]);
  check("history_power_negative_below_zero_line", ys.length === 4 && ys[1] > zero && ys[0] < zero,
    "points " + ys + " zero " + zero);
  check("history_power_min_shown", pw.includes("min -40 W"), "no min label");
  check("history_power_clipped_marked", (pw.match(/<circle/g) || []).length === 1 && pw.includes("1 clipped"), "marks");
  check("history_power_gap_breaks_line", (pw.match(/M/g) || []).length === 2, "expected two segments");
  check("history_hour_labels_utc_distinct_in_fold", hr.includes("00:00 UTC") && hr.includes("01:00 UTC"), "labels");
  check("history_hour_missing_is_gap", hr.includes("no data") && hr.includes("1 without data"), "missing bucket");
  check("history_no_error", el("hist-msg").textContent === "", el("hist-msg").textContent);
  // Load steps: times since the current boot and the age from uptime_ms, so no synced clock is needed.
  check("history_load_steps_listed", pw.includes("#3: 100 W to 160 W, 30 s after boot (16 min 10 s ago)") &&
    pw.includes("#4: 160 W to -40 W, 15 min 40 s after boot (1 min 0 s ago)"), (pw.match(/Load steps.*/) || ["no list"])[0]);
  check("history_minutes_missing_not_zero", pw.includes("Energy per minute (UTC, newest first): 10:02 0.211 Wh, 10:01 no data, " +
    "10:00 0.000 Wh (partial)"), (pw.match(/Energy per minute[^<]*/) || ["no line"])[0]);
  // An hour of measured zeros (and one gap): the measured peak, not the 1 W axis floor.
  answers.power.items = [null, [0, 5, 0], [0, 5, 0]];
  delete answers.power.steps;
  answers.power.minutes = [];
  new Function(src)();
  setImmediate(() => {
    const zp = el("hist-power").innerHTML;
    check("max", zp.includes("max 0.0 W"), (zp.match(/max [^<,]*/) || ["no max"])[0]);
    check("history_no_steps_no_list", !zp.includes("Load steps"), "list without steps");
    check("history_no_minutes_no_line", !zp.includes("Energy per minute"), "line without minutes");
    // A 503 on one series (device busy) must not skip the later ones.
    reset();
    busy = new Set(["power"]);
    new Function(src)();
    settle(() => {
      check("history_503_power_rest_requested", asked.join() === "power,hour,day,month", "asked " + asked.join());
      check("history_503_power_rest_rendered", el("hist-hour").innerHTML.includes("<svg") &&
        el("hist-day").innerHTML.includes("<svg") && el("hist-month").innerHTML.includes("<svg"), "later charts empty");
      check("history_503_power_msg", el("hist-msg").textContent === "History not available: power Error: HTTP 503",
        el("hist-msg").textContent);
      reset();
      busy = new Set(["hour"]);
      // No reading in 08:05: the device keeps 08:03 and 08:04 (dropped 08:02, more than 3 before the open 08:06). The
      // line counts back from the open minute: 08:05 reads no data, the dropped 08:02 is not shown.
      answers.power.open_utc_s = Date.UTC(2026, 11, 19, 8, 6) / 1000;
      answers.power.minutes = [{ utc_s: answers.power.open_utc_s - 120, wh: 0.21, f: 2 },
        { utc_s: answers.power.open_utc_s - 180, wh: 0.84, f: 0 }];
      new Function(src)();
      settle(() => {
        const gp = el("hist-power").innerHTML;
        // Without an open minute there is nothing to count back from: no line, even with an entry.
        answers.power.open_utc_s = null;
        answers.power.minutes = [{ utc_s: Date.UTC(2026, 11, 19, 8, 4) / 1000, wh: 0.21, f: 0 }];
        check("history_minutes_count_back_from_open", gp.includes("Energy per minute (UTC, newest first): 08:05 no data, " +
          "08:04 0.210 Wh (partial), 08:03 0.840 Wh") && !gp.includes("08:02"), (gp.match(/Energy per minute[^<]*/) || ["no line"])[0]);
        check("history_503_hour_rest_requested", asked.join() === "power,hour,day,month", "asked " + asked.join());
        check("history_503_hour_rest_rendered", el("hist-power").innerHTML.includes("<svg") &&
          el("hist-day").innerHTML.includes("<svg") && el("hist-month").innerHTML.includes("<svg") &&
          el("hist-hour").innerHTML === "", "charts");
        check("history_503_hour_msg", el("hist-msg").textContent === "History not available: hour Error: HTTP 503",
          el("hist-msg").textContent);
        reset();
        busy = new Set(["hour", "month"]);
        new Function(src)();
        settle(() => {
          check("history_503_two_msg", el("hist-msg").textContent ===
            "History not available: hour Error: HTTP 503, month Error: HTTP 503", el("hist-msg").textContent);
          check("history_minutes_no_open_no_line", el("hist-power").innerHTML.includes("<svg") &&
            !el("hist-power").innerHTML.includes("Energy per minute"), "line without an open minute");
          busy = new Set();
          reset();
          // A clear records the newest minute it dropped and a mask of the dropped minutes back from it (bit k: k
          // minutes before); only those read "cleared" with the reason, any other minute without an entry "no data".
          // Each case: the answer after the clear as the firmware gives it, and the expected line.
          const at = (h, m) => Date.UTC(2026, 11, 19, h, m) / 1000;
          const cases = [
            // Boot at 09:00:30, a calibration change at 09:00:40: only 09:00 dropped, 08:59 (before the boot) no data.
            ["history_minutes_cleared_only_dropped_after_boot", at(9, 1), [{ utc_s: at(9, 0), wh: 0.05, f: 2 }],
              { utc_s: at(9, 0), mask: 1, why: "calibration" },
              "09:00 0.050 Wh (partial), 08:59 no data, 08:58 no data"],
            // Entries in 09:00 and 09:03, no meter frames in 09:01 and 09:02, a calibration change in 09:03: the gap
            // minutes stay no data, right after the clear and once 09:03 is completed again.
            ["history_minutes_gap_not_cleared_at_clear", at(9, 3), [], { utc_s: at(9, 3), mask: 9, why: "calibration" },
              "09:02 no data, 09:01 no data, 09:00 cleared (calibration change)"],
            ["history_minutes_gap_not_cleared_after", at(9, 4), [{ utc_s: at(9, 3), wh: 0.1, f: 2 }],
              { utc_s: at(9, 3), mask: 9, why: "calibration" }, "09:03 0.100 Wh (partial), 09:02 no data, 09:01 no data"],
            // A step back of 1 h from the open 09:30 (09:27 to 09:30 dropped), no frames in 08:31: the minutes an hour
            // earlier are no data.
            ["history_minutes_clock_step_hour_back", at(8, 33), [{ utc_s: at(8, 32), wh: 0.1, f: 2 }],
              { utc_s: at(9, 30), mask: 15, why: "clock" }, "08:32 0.100 Wh (partial), 08:31 no data, 08:30 no data"],
            // A step back of 32 min from the open 09:32: 08:59 is 33 minutes before the newest dropped one, outside
            // the mask (a shift by 33 must not wrap to 1).
            ["history_minutes_clock_step_mask_bounded", at(9, 2), [{ utc_s: at(9, 0), wh: 0.1, f: 2 }],
              { utc_s: at(9, 32), mask: 15, why: "clock" }, "09:01 no data, 09:00 0.100 Wh (partial), 08:59 no data"],
            // A clear 30 min before the open minute: no minute of the window is behind it, so none reads cleared.
            ["history_minutes_clear_behind_window_not_cleared", at(9, 30), [{ utc_s: at(9, 28), wh: 0.1, f: 2 }],
              { utc_s: at(9, 0), mask: 15, why: "calibration" }, "09:29 no data, 09:28 0.100 Wh (partial), 09:27 no data"],
            // A step back of 2 min from the open 09:30, no frames in 09:29 after it: the dropped 09:29 and 09:27 are
            // cleared beside the new 09:28.
            ["history_minutes_cleared_by_clock_step", at(9, 30), [{ utc_s: at(9, 28), wh: 0.1, f: 2 }],
              { utc_s: at(9, 30), mask: 15, why: "clock" },
              "09:29 cleared (clock step back), 09:28 0.100 Wh (partial), 09:27 cleared (clock step back)"],
            // A calibration change in 09:03 with 09:00 to 09:02 completed: all three dropped, also with no completed
            // minute yet, and beside a measured zero once 09:03 is completed again.
            ["history_minutes_cleared_by_calibration_without_entries", at(9, 3), [],
              { utc_s: at(9, 3), mask: 15, why: "calibration" },
              "09:02 cleared (calibration change), 09:01 cleared (calibration change), 09:00 cleared (calibration change)"],
            ["history_minutes_cleared_beside_measured_zero", at(9, 4), [{ utc_s: at(9, 3), wh: 0, f: 2 }],
              { utc_s: at(9, 3), mask: 15, why: "calibration" },
              "09:03 0.000 Wh (partial), 09:02 cleared (calibration change), 09:01 cleared (calibration change)"],
            // A reason the page does not know: plain "cleared".
            ["history_minutes_cleared_unknown_reason", at(9, 3), [], { utc_s: at(9, 3), mask: 15, why: "other" },
              "09:02 cleared, 09:01 cleared, 09:00 cleared"],
          ];
          const next = (i) => {
            if (i === cases.length) {
              console.log("passed " + passed + " failed " + failed);
              process.exit(failed ? 1 : 0);
            }
            const [name, open, minutes, cleared, want] = cases[i];
            answers.power.open_utc_s = open;
            answers.power.minutes = minutes;
            answers.power.cleared = cleared;
            new Function(src)();
            settle(() => {
              const got = (el("hist-power").innerHTML.match(/Energy per minute[^<]*/) || ["no line"])[0];
              check(name, got === "Energy per minute (UTC, newest first): " + want, got);
              next(i + 1);
            });
          };
          next(0);
        });
      });
    });
  });
});
