// Renders work/history.js against a small DOM stub and fake /history.json answers: signed power axis,
// clipped bins marked, hour bars labelled in UTC (the autumn DST fold gives two different labels), gaps not zero.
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
const fold = Date.UTC(2026, 9, 25, 0) / 3600000;  // 2026-10-25 00:00 UTC: 03:00 twice in a UTC+2/UTC+3 zone (00:00 and 01:00 UTC)
const answers = {
  power: { series: "power", step_s: 10, items: [[120.0, 5, 0], null, [-40.0, 5, 0], [3276.7, 5, 2], [80.0, 5, 0]] },
  hour: { series: "hour", items: [{ k: fold, kwh: 0.1, eur: 0.01, f: 0 }, { k: fold + 1, kwh: 0.2, eur: 0.02, f: 0 },
    { k: fold + 2, kwh: null, eur: null, f: 1 }] },
  day: { series: "day", items: [{ k: 20000, kwh: 1.5, eur: 0.2, f: 2 }] },
  month: { series: "month", items: [{ k: 2026 * 12 + 9, kwh: 30, eur: 4, f: 0 }] },
};
global.fetch = async (url) => {
  const s = new URL(url, "http://plug").searchParams.get("series");
  return { ok: true, json: async () => answers[s] };
};
new Function(src)();
setImmediate(() => {
  const pw = el("hist-power").innerHTML, hr = el("hist-hour").innerHTML;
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
  // An hour of measured zeros (and one gap): the measured peak, not the 1 W axis floor.
  answers.power.items = [null, [0, 5, 0], [0, 5, 0]];
  new Function(src)();
  setImmediate(() => {
    const zp = el("hist-power").innerHTML;
    check("max", zp.includes("max 0.0 W"), (zp.match(/max [^<,]*/) || ["no max"])[0]);
    console.log("passed " + passed + " failed " + failed);
    process.exit(failed ? 1 : 0);
  });
});
