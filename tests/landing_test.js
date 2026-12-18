// Runs deploy/nginx/plug.js (the LAN page) against a DOM stub and a fetch whose answers the test releases one by
// one: one state read in flight at a time (a slow answer is shown, not dropped by the next poll), after a
// confirmation the answer of a read started before it is dropped and a fresh one follows, "Next OFF" and "Last run".
"use strict";
const vm = require("vm");
const fs = require("fs");
const path = require("path");
const src = fs.readFileSync(path.join(__dirname, "..", "deploy", "nginx", "plug.js"), "utf8");
let passed = 0, failed = 0;
const check = (name, ok, why) => {
  console.log((ok ? "PASS " : "FAIL ") + name + (ok ? "" : ": " + why));
  ok ? passed++ : failed++;
};
const flush = () => new Promise((r) => setImmediate(r));
const answer = (j) => ({ ok: true, status: 200, json: async () => j });
const state = (relay, rev) => ({ unit: "u", boot: "abcd", rev, relay, eligible: !relay, latched: false, cutoff: "",
                                 block: "none", next_on: "now", last: "", power_w: 0, voltage_v: 230, temp_c: 30 });

function page() {
  const els = {}, pending = [], timers = {};
  const get = (id) => (els[id] = els[id] || { id, style: {}, textContent: "", hidden: false,
                                              addEventListener(_e, f) { this.click = f; } });
  vm.runInNewContext(src, {
    location: { pathname: "/u/u/" }, document: { getElementById: get }, encodeURIComponent, Date, Math,
    setInterval: (f, t) => { timers[t] = f; return 0; },
    fetch: (url) => new Promise((ok) => pending.push({ url, ok })),
  });
  return { get, pending, poll: () => timers[5000]() };
}

async function main() {
  // An answer slower than the 5 s poll: the next poll does not start a second read, the answer is shown.
  let p = page();
  p.poll();
  check("landing_one_read", p.pending.length === 1, p.pending.length + " reads in flight");
  p.pending[0].ok(answer(state(true, 5)));
  await flush();
  check("landing_slow_answer_shown", p.get("relay").textContent === "ON", "relay " + p.get("relay").textContent);
  p.poll();
  check("landing_next_poll", p.pending.length === 2, p.pending.length + " reads");

  // A confirmation while a read is in flight: that read's answer is dropped, a fresh read follows at once.
  p = page();
  p.pending[0].ok(answer(state(false, 1)));
  await flush();
  p.poll();
  p.get("on").click();
  await flush();
  const nonce = p.pending.find((x) => x.url.includes("nonce?"));
  nonce.ok(answer({ ok: true, nonce: "0000000000000001" }));
  await flush();
  p.pending.find((x) => x.url.includes("confirm?")).ok(answer({ ok: true, decision: 7 }));
  await flush();
  p.pending[1].ok(answer(state(false, 1)));
  await flush();
  const fresh = p.pending.filter((x) => x.url.endsWith("state.json"));
  check("landing_fresh_read_after_confirm", fresh.length === 3, fresh.length + " state reads");
  if (fresh.length === 3) {
    fresh[2].ok(answer(state(true, 2)));
    await flush();
  }
  check("landing_confirm_shows_on", p.get("relay").textContent === "ON", "relay " + p.get("relay").textContent);

  // "Next OFF" from off_in_ms of the snapshot: a number is the time left at the read, 0 is due, null is none.
  const offText = async (v) => {
    const q = page();
    q.pending[0].ok(answer(Object.assign(state(v !== null, 3), { off_in_ms: v })));
    await flush();
    return q.get("off").textContent;
  };
  const shown = [await offText(250000), await offText(0), await offText(null), await offText(3723000)];
  check("landing_next_off", shown[0] === "in 4 min 10 s (at the read)" && shown[1] === "due now" &&
        shown[2] === "none" && shown[3] === "in 1 h 02 min 03 s (at the read)", JSON.stringify(shown));

  // "Last run" from last_run of the snapshot.
  const runText = async (v) => {
    const q = page();
    q.pending[0].ok(answer(Object.assign(state(false, 4), { last_run: v })));
    await flush();
    return q.get("run").textContent;
  };
  const runs = [await runText(null),
    await runText({ elapsed_s: 2730, kwh: 1.234, cost_eur: 0.185, unpriced_kwh: 0, cost_partial: false, partial: false,
                    end: "timer", decision: 12 }),
    await runText({ elapsed_s: 45, kwh: 0.01, cost_eur: 0, unpriced_kwh: 0.01, cost_partial: true, partial: true,
                    end: "protection", decision: 3 })];
  check("landing_last_run", runs[0] === "none since the restart" &&
        runs[1] === "45 min 30 s, 1.234 kWh, 0.185 EUR, ended by timer (#12)" &&
        runs[2] === "45 s, 0.010 kWh, 0.000 EUR + 0.010 kWh without price, ended by protection (#3), started before the restart",
        JSON.stringify(runs));
  console.log("passed " + passed + " failed " + failed);
  process.exit(failed ? 1 : 0);
}
main();
