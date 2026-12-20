// Runs deploy/nginx/plug.js (the LAN page) against a DOM stub and a fetch whose answers the test releases one by
// one: one state read in flight at a time (a slow answer is shown, not dropped by the next poll), a failed read
// (unknown values, no relay colour, the last trip latch kept) whose message the next good read clears, after a
// confirmation the answer of a read started before it is dropped and a fresh one follows, the ON outcome (a lost
// answer or a failure after the POST is unknown, not sent again and kept when the read-back fails; a JSON ok false is a
// refusal; 400, 401, 403, 404, 413, 503, a nonce answer without a JSON refusal or a failure before the POST switched
// nothing), the unknown ON warning is kept by a read of another unit or one with the relay off at the clicked revision
// and replaced by the relay read once a read shows the relay on or another revision, a nonce answer without a nonce
// of 16 hex digits is not posted, "Next OFF", "Last run" and "Since boot" (unknown for a wrong unit, a failed read,
// no diag or null fields; an older index.html without the row still shows the read), the "Since mark" split of the
// current run (page only, GET reads, dropped at a new revision or boot; an older index.html without it still works).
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
const settle = (x, a) => (a instanceof Error ? x.no(a) : x.ok(a));  // a pending fetch answers a, or fails with the Error a
const state = (relay, rev) => ({ unit: "u", boot: "abcd", rev, relay, eligible: !relay, latched: false, cutoff: "",
                                 block: "none", next_on: "now", last: "", power_w: 0, voltage_v: 230, temp_c: 30 });

function page(absent = []) {  // absent: ids the page has not (an older index.html)
  const els = {}, pending = [], timers = {};
  const get = (id) => absent.includes(id) ? null : (els[id] = els[id] || { id, style: {}, textContent: "",
    hidden: false, addEventListener(_e, f) { this.click = f; } });
  vm.runInNewContext(src, {
    location: { pathname: "/u/u/" }, document: { getElementById: get }, encodeURIComponent, Date, Math,
    setInterval: (f, t) => { timers[t] = f; return 0; },
    fetch: (url, opts) => new Promise((ok, no) => pending.push({ url, method: (opts && opts.method) || "GET", ok, no })),
  });
  return { get, pending, poll: () => timers[5000]() };
}

async function main() {
  // A failed read shows the plug unreachable without the relay colour, keeping the last known trip latch; the next
  // good read clears the message and shows the read.
  const err = page();
  err.pending[0].ok(answer({ ...state(false, 2), latched: true })); await flush();
  err.poll(); err.pending[1].no(new Error("offline")); await flush();
  const down = err.get("latched").style.display === "block" && !err.get("relay").className &&
    err.get("relay").textContent === "unknown" && err.get("msg").textContent === "Plug not reachable: offline" &&
    err.get("on").hidden;
  err.poll(); err.pending[2].ok(answer(state(true, 3))); await flush();
  check("poll_recovers", down && !err.get("msg").textContent && err.get("relay").textContent === "ON" &&
    err.get("relay").className === "on" && err.get("latched").style.display === "none",
    JSON.stringify([down, err.get("msg").textContent, err.get("relay").className]));
  // The mark: seconds and Wh of the current run since a chosen reading, kept on the page only (reads stay GET); a new
  // revision or boot drops it.
  const m = page();
  const read = async (rev, elapsed_s, kwh, boot = "abcd") => {
    m.pending.at(-1).ok(answer({ ...state(true, rev), boot,
      current_run: { elapsed_s, kwh, cost_eur: 0, unpriced_kwh: 0 } }));
    await flush();
    m.poll();
    return m.get("delta").textContent;
  };
  await read(3, 20, 1);
  m.get("mark").click?.();
  const gain = await read(3, 80, 1.03);
  const reset = await read(4, 85, 1.04);
  m.get("mark").click?.();
  const booted = await read(4, 100, 1.05, "ef01");
  check("meter_mark", gain === "60 s, about 30 Wh" && reset === "none" && booted === "none" &&
    m.pending.length === 5 && m.pending.every(x => x.method === "GET"), gain);
  // The relay going off or a failed read drops it too, and a click while off sets none.
  const d = page();
  const next = async (a) => {
    settle(d.pending.at(-1), a);
    await flush();
    d.poll();
    return d.get("delta").textContent;
  };
  const run = (on, elapsed_s, kwh) => answer({ ...state(on, 7), boot: "abcd",
    current_run: on ? { elapsed_s, kwh, cost_eur: 0, unpriced_kwh: 0 } : null });
  await next(run(true, 10, 2));
  d.get("mark").click?.();
  const marked = await next(run(true, 40, 2.01));
  const off = await next(run(false));
  d.get("mark").click?.();
  const back = await next(run(true, 50, 2.02));
  d.get("mark").click?.();
  const lost = await next(new Error("offline"));
  const after = await next(run(true, 60, 2.03));
  check("meter_mark_dropped", JSON.stringify([marked, off, back, lost, after]) ===
    JSON.stringify(["30 s, about 10 Wh", "none", "none", "none", "none"]), JSON.stringify([marked, off, back, lost, after]));
  // The controls are in index.html; an older index.html without them still shows the read.
  const older = page(["mark", "delta"]);
  older.pending[0].ok(answer({ ...state(true, 1), current_run: { elapsed_s: 5, kwh: 1, cost_eur: 0, unpriced_kwh: 0 } }));
  await flush();
  const markHtml = fs.readFileSync(path.join(__dirname, "..", "deploy", "nginx", "index.html"), "utf8");
  check("meter_mark_older_page", markHtml.includes('<button id="mark" hidden>') &&
    markHtml.includes('<span id="delta">') && older.get("relay").textContent === "ON",
    older.get("relay").textContent);
  const live = page();
  live.pending[0].ok(answer({ ...state(true, 2), current_run: { elapsed_s: 65, kwh: 0.12,
    cost_eur: 0.014, partial: true, cost_partial: true, unpriced_kwh: 0.01 } }));
  await flush();
  const running = live.get("current").textContent;
  check("current_partial", running === "1 min 5 s, about 0.120 kWh, about 0.014 EUR + " +
    "0.010 kWh without price, started before the restart", running);
  // "Since boot" from diag of the snapshot: the lowest measured task stack (a task not sampled yet is null and left
  // out, a measured 0 kept), unknown for a wrong unit, a failed read, an older firmware without diag and null fields.
  const md = page();
  const diag = { heap_min: 54244, stack_min: { ssh: 12620, httpd: 1492, ping: null }, alloc_failures: 0, prot_gap_max_ms: 1018 };
  const diagAt = async (a) => {  // the answer to the read in flight, then a poll starts the next read
    settle(md.pending[md.pending.length - 1], a);
    await flush();
    md.poll();
    return md.get("diag").textContent;
  };
  const diags = [await diagAt(answer({ ...state(true, 1), diag })),
    await diagAt(answer({ ...state(true, 2), unit: "v", diag })),
    await diagAt(answer({ ...state(true, 3), diag })),
    await diagAt(new Error("offline")),
    await diagAt(answer({ ...state(true, 4), diag: null })),
    await diagAt(answer({ ...state(true, 5), diag: { heap_min: null, stack_min: { ssh: null, ping: null },
      alloc_failures: null, prot_gap_max_ms: null } })),
    await diagAt(answer({ ...state(true, 6), diag: { heap_min: 0, stack_min: { loop: 0, ssh: 12 }, alloc_failures: 3 } })),
    live.get("diag").textContent];
  const fullDiag = "Heap min 54244 B, stack min httpd 1492 B, allocation failures 0, longest check gap 1018 ms";
  check("boot_diag", JSON.stringify(diags) === JSON.stringify([fullDiag, "unknown", fullDiag, "unknown", "unknown",
    "Heap min unknown, stack min unknown, allocation failures unknown, longest check gap unknown",
    "Heap min 0 B, stack min loop 0 B, allocation failures 3, longest check gap unknown", "unknown"]), JSON.stringify(diags));
  // The row is in index.html; an older index.html without it still shows the read.
  const oldPage = page(["diag"]);
  oldPage.pending[0].ok(answer({ ...state(true, 1), diag }));
  await flush();
  const html = fs.readFileSync(path.join(__dirname, "..", "deploy", "nginx", "index.html"), "utf8");
  check("boot_diag_row", html.includes('<span id="diag">') && oldPage.get("relay").textContent === "ON",
    "row " + html.includes('<span id="diag">') + ", older page relay " + oldPage.get("relay").textContent);
  // An older firmware without current_run while on, and the relay off.
  for (const [on, want] of [[true, "unknown"], [false, "none"]]) {
    const q = page();
    q.pending[0].ok(answer(state(on, 2)));
    await flush();
    check("current_" + want, q.get("current").textContent === want, q.get("current").textContent);
  }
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
  nonce.ok(answer({ ok: true, boot: "abcd", nonce: "0000000000000001" }));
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

  // The ON flow up to the confirm answer: OFF on screen, click, a valid nonce, then `confirm` answers as given (an
  // answer object, or an Error the fetch rejects with); the read-back answers `back` (default ON). Returns the page,
  // with the message shown at the confirm answer (before the read-back) in `atAnswer`.
  const onFlow = async (confirm, back) => {
    const q = page();
    q.pending[0].ok(answer(state(false, 1)));
    await flush();
    q.get("on").click();
    await flush();
    q.pending[1].ok(answer({ ok: true, boot: "abcd", nonce: "0000000000000001" }));
    await flush();
    settle(q.pending[2], confirm);
    await flush();
    await flush();
    q.atAnswer = q.get("msg").textContent;
    if (q.pending.length === 4) {
      settle(q.pending[3], back || answer(state(true, 2)));
      await flush();
      await flush();
    }
    return q;
  };
  const posts = (q) => q.pending.filter((x) => x.method === "POST").length;
  const unknownOn = (t) => t.startsWith("ON result unknown") && t.includes("Check the relay and the last decision");
  const noJson = async () => { throw new SyntaxError("Unexpected token"); };

  // A lost answer (502 without a JSON body) after the POST was sent: the plug may have switched on, so the outcome is
  // unknown, not a refusal; the POST is not repeated and the read-back shows the relay.
  let q = await onFlow({ ok: false, status: 502, json: noJson });
  let t = q.atAnswer;
  check("landing_lost_confirm_answer_is_unknown", unknownOn(t) && !t.includes("Refused"), JSON.stringify(t));
  check("landing_lost_confirm_answer_no_second_post", q.pending.length === 4 && posts(q) === 1 &&
        q.get("relay").textContent === "ON", q.pending.length + " fetches, " + posts(q) + " POSTs, relay " +
        q.get("relay").textContent);
  q = await onFlow({ ok: false, status: 504, json: noJson });
  t = q.atAnswer;
  check("landing_confirm_timeout_is_unknown", unknownOn(t) && !t.includes("Refused"), JSON.stringify(t));

  // A transport failure after the POST started: unknown as well.
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."));
  t = q.atAnswer;
  check("landing_confirm_transport_error_is_unknown", unknownOn(t) && posts(q) === 1, JSON.stringify(t));

  // A structured refusal from the plug (409, ok false with a reason) is still a refusal.
  q = await onFlow({ ok: false, status: 409, json: async () => ({ ok: false, decision: 8, relay: false,
                                                                  reason: "voltage too high", rev: 2 }) });
  t = q.get("msg").textContent;
  check("landing_confirm_refusal_shown", t.startsWith("Refused: voltage too high") && posts(q) === 1, JSON.stringify(t));

  // Answers that prove nothing was switched (the adapter or the plug turned the request away before the controller
  // ran: 400, 404, 503 busy) are neither a refusal by the plug nor an unknown outcome.
  q = await onFlow({ ok: false, status: 503, json: noJson });
  t = q.get("msg").textContent;
  check("landing_confirm_busy_not_switched", t.startsWith("Not switched on: HTTP 503") && posts(q) === 1,
        JSON.stringify(t));

  // The read-back after an unknown outcome fails too (the usual case when the network lost the answer): the warning
  // stays on screen with the read error after it.
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."),
                   new TypeError("NetworkError when attempting to fetch resource."));
  t = q.get("msg").textContent;
  check("landing_unknown_on_kept_after_failed_read_back", unknownOn(t) && t.includes("Plug not reachable"),
        JSON.stringify(t));
  q = await onFlow({ ok: false, status: 502, json: noJson }, { ok: false, status: 502, json: noJson });
  t = q.get("msg").textContent;
  check("landing_unknown_on_kept_after_read_back_502", unknownOn(t) && t.includes("Plug not reachable: HTTP 502"),
        JSON.stringify(t));

  // A successful read of another revision (2) after an unknown outcome replaces the warning by the relay it read (on or
  // off); a later failed read shows no warning. A failed read-back keeps it, the next such read replaces it.
  const readAfter = (w) => "Relay is " + w + " now (read after the unknown ON result).";
  q = await onFlow({ ok: false, status: 502, json: noJson });
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_by_read_back_on", t === readAfter("on"), JSON.stringify(t));
  q.poll();
  q.pending[4].ok({ ok: false, status: 502, json: noJson });
  await flush();
  t = q.get("msg").textContent;
  check("landing_unknown_on_gone_after_replacing_read", t === "Plug not reachable: HTTP 502", JSON.stringify(t));
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."), answer(state(false, 2)));
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_by_read_back_off", t === readAfter("off"), JSON.stringify(t));
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."),
                   new TypeError("NetworkError when attempting to fetch resource."));
  q.poll();
  q.pending[4].ok(answer(state(true, 2)));
  await flush();
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_by_later_read", t === readAfter("on") && q.get("relay").textContent === "ON",
        JSON.stringify(t));

  // A read of another unit after a failed read-back shows no relay of this unit: the warning stays.
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."),
                   new TypeError("NetworkError when attempting to fetch resource."));
  q.poll();
  q.pending[4].ok(answer(Object.assign(state(true, 2), { unit: "other" })));
  await flush();
  t = q.get("msg").textContent;
  check("landing_unknown_on_kept_after_other_unit_read", unknownOn(t) && !/Relay is \w+ now/.test(t) &&
        q.get("unit").textContent === "WRONG UNIT other", JSON.stringify(t) + " unit " + q.get("unit").textContent);

  // After a 504 the confirm may still run on the plug: a read with the relay off at the revision of the click (1)
  // keeps the warning; the relay on or another revision replaces it.
  const stillOff = (t) => unknownOn(t) && t.endsWith("Read: relay still off at the revision of the click.") &&
                          !/Relay is \w+ now/.test(t);
  q = await onFlow({ ok: false, status: 504, json: noJson }, answer(state(false, 1)));
  t = q.get("msg").textContent;
  check("landing_unknown_on_kept_relay_off_same_rev", stillOff(t), JSON.stringify(t));
  q.poll();
  q.pending[4].ok(answer(state(false, 3)));
  await flush();
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_rev_changed", t === readAfter("off"), JSON.stringify(t));
  q = await onFlow({ ok: false, status: 504, json: noJson }, answer(state(false, 2)));
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_rev_changed_read_back", t === readAfter("off"), JSON.stringify(t));
  // A restart of the plug after the click: its revision starts again, the nonce died with the old boot.
  q = await onFlow({ ok: false, status: 504, json: noJson }, answer({ ...state(false, 1), boot: "ef01" }));
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_after_plug_restart", t === readAfter("off"), JSON.stringify(t));
  q = await onFlow({ ok: false, status: 504, json: noJson }, answer(state(true, 1)));
  t = q.get("msg").textContent;
  check("landing_unknown_on_replaced_relay_on_same_rev", t === readAfter("on"), JSON.stringify(t));
  // A failed read-back, then a read off at the same revision: the warning with that read, no stale read error.
  q = await onFlow(new TypeError("NetworkError when attempting to fetch resource."),
                   new TypeError("NetworkError when attempting to fetch resource."));
  q.poll();
  q.pending[4].ok(answer(state(false, 1)));
  await flush();
  t = q.get("msg").textContent;
  check("landing_unknown_on_kept_after_failed_then_off_same_rev", stillOff(t) && !t.includes("not reachable"),
        JSON.stringify(t));

  // The other answers that come before the controller ran: nothing switched.
  const notRun = [];
  for (const s of [400, 401, 403, 404, 413]) {
    q = await onFlow({ ok: false, status: s, json: noJson });
    t = q.get("msg").textContent;
    if (!t.startsWith("Not switched on: HTTP " + s) || posts(q) !== 1) notRun.push(s + " " + JSON.stringify(t));
  }
  check("landing_confirm_not_run_codes", notRun.length === 0, notRun.join("; "));

  // 200 or 409 without a JSON object (no JSON, null, an array): not a refusal, the outcome is unknown.
  const odd = [];
  for (const s of [200, 409]) {
    for (const body of [noJson, async () => null, async () => [false]]) {
      q = await onFlow({ ok: s === 200, status: s, json: body });
      t = q.atAnswer;
      if (!unknownOn(t) || posts(q) !== 1) odd.push(s + " " + JSON.stringify(t));
    }
  }
  check("landing_confirm_without_json_object_is_unknown", odd.length === 0, odd.join("; "));

  // A nonce answer without a JSON refusal (lost, busy, login): nothing was sent, not switched on, not "Refused"; a
  // JSON refusal of the nonce is "Refused: <error>".
  const nonceText = async (a) => {
    const n = page();
    n.pending[0].ok(answer(state(false, 1)));
    await flush();
    n.get("on").click();
    await flush();
    n.pending[1].ok(a);
    await flush();
    await flush();
    return { t: n.get("msg").textContent, posts: posts(n) };
  };
  for (const boot of ["ef01", undefined]) {
    const r = await nonceText(answer({ ok: true, nonce: "0000000000000001", rev: 1, boot }));
    check("landing_changed_or_missing_boot_" + boot, r.posts === 0 && r.t.includes("boot"), r.t);
  }
  const nonceBad = [];
  for (const s of [502, 504, 503, 401]) {
    const r = await nonceText({ ok: false, status: s, json: noJson });
    if (!r.t.startsWith("Not switched on: HTTP " + s) || r.posts !== 0) nonceBad.push(s + " " + JSON.stringify(r.t));
  }
  check("landing_nonce_lost_answer_not_refused", nonceBad.length === 0, nonceBad.join("; "));
  const nr = await nonceText({ ok: false, status: 409, json: async () => ({ ok: false, error: "changed", rev: 2 }) });
  check("landing_nonce_refusal_shown", nr.t.startsWith("Refused: changed") && nr.posts === 0, JSON.stringify(nr.t));

  // A nonce answer with ok true but no nonce of 16 hex digits (the plug's format): nothing is posted.
  const nonceOdd = [];
  for (const body of [{ ok: true }, { ok: true, nonce: 1 }, { ok: true, nonce: "" }, { ok: true, nonce: "00000000000001" },
                      { ok: true, nonce: "000000000000000g" }, { ok: true, nonce: "00000000000000012" }]) {
    const r = await nonceText(answer(body));
    if (!r.t.startsWith("Not switched on: bad nonce answer") || r.posts !== 0) nonceOdd.push(JSON.stringify(body) + " " +
                                                                                             JSON.stringify(r.t) + " " + r.posts);
  }
  check("landing_nonce_without_nonce_not_posted", nonceOdd.length === 0, nonceOdd.join("; "));

  // A failure before the POST (the nonce read fails): nothing was sent, so it is no unknown ON.
  q = page();
  q.pending[0].ok(answer(state(false, 1)));
  await flush();
  q.get("on").click();
  await flush();
  q.pending[1].no(new TypeError("NetworkError when attempting to fetch resource."));
  await flush();
  t = q.get("msg").textContent;
  check("landing_nonce_failure_not_unknown_on", t.startsWith("Failed:") && !t.includes("unknown") && posts(q) === 0,
        JSON.stringify(t));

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
        runs[1] === "45 min 30 s, about 1.234 kWh, about 0.185 EUR, ended by timer (#12)" &&
        runs[2] === "45 s, about 0.010 kWh, about 0.000 EUR + 0.010 kWh without price, ended by protection (#3), started before the restart",
        JSON.stringify(runs));
  console.log("passed " + passed + " failed " + failed);
  process.exit(failed ? 1 : 0);
}
main();
