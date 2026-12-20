// Landing page of one unit (/u/<unit>/): one /state.json read per refresh, one read in flight at a time (a
// poll waits for a slow answer), answers of reads started before a confirmation ignored and read again. The ON button asks the plug for a confirmation of the revision shown only when pressed; the plug
// refuses it if anything changed (relay, latch, cut-off, timer, limits, decisions) and checks every gate again. A lost
// answer to the ON shows an unknown outcome, never a refusal.
"use strict";
const unit = (location.pathname.match(/^\/u\/([a-z0-9][a-z0-9-]{0,30})\/$/) || [])[1];
const base = "/u/" + unit + "/";
const $ = (id) => document.getElementById(id);
const msg = (t) => { $("msg").textContent = t; };
const num = (v, d, u) => (typeof v === "number" ? v.toFixed(d) + " " + u : "unknown");
function span(t) {  // seconds as "1 h 02 min 03 s", "4 min 10 s" or "10 s"
  const h = Math.floor(t / 3600), m = Math.floor((t % 3600) / 60), s = t % 60;
  const p2 = (x) => String(x).padStart(2, "0");
  return h ? h + " h " + p2(m) + " min " + p2(s) + " s" : m ? m + " min " + s + " s" : s + " s";
}
// off_in_ms of the snapshot: the time left at the read ("Read" shows its age), 0 = due, null = no OFF armed.
function offText(v) {
  if (v === null) return "none";
  if (typeof v !== "number") return "unknown";
  if (v === 0) return "due now";
  return "in " + span(Math.ceil(v / 1000)) + " (at the read)";
}
// last_run of the snapshot: the receipt of the last completed run since the plug's restart. Energy and cost are the
// difference of the meter readings at the ON and the OFF, so they are approximate.
function energyText(r) {
  return span(r.elapsed_s) + ", about " + r.kwh.toFixed(3) + " kWh, about " + r.cost_eur.toFixed(3) + " EUR" +
    (r.cost_partial ? " + " + r.unpriced_kwh.toFixed(3) + " kWh without price" : "");
}
function runText(r) {
  if (r === null) return "none since the restart";
  if (!r || typeof r.elapsed_s !== "number") return "unknown";
  return energyText(r) + ", ended by " + r.end + " (#" + r.decision + ")" +
    (r.partial ? ", started before the restart" : "");
}
// The run in progress (relay on); an older firmware without current_run shows "unknown".
function currentText(s) {
  if (!s.relay) return "none";
  const r = s.current_run;
  if (!r || typeof r.elapsed_s !== "number") return "unknown";
  return energyText(r) + (r.partial ? ", started before the restart" : "");
}
// "Since mark": seconds and Wh of the current run from a reading the user picked. Kept on this page only (no request
// to the plug); dropped when the relay is off, the boot or revision changes, the run goes back or a read fails.
let mark = null;
function splitReading(s, start = false) {
  const button = $("mark"), out = $("delta");
  if (!button || !out) return;
  const r = s && s.unit === unit && s.relay && s.current_run;
  button.hidden = !r || !Number.isFinite(r.kwh) || !Number.isFinite(r.elapsed_s) ||
    !s.boot || !Number.isInteger(s.rev);
  if (button.hidden || (mark && (mark.boot !== s.boot || mark.rev !== s.rev ||
      r.kwh < mark.kwh || r.elapsed_s < mark.t))) mark = null;
  if (start && !button.hidden) mark = { boot: s.boot, rev: s.rev, t: r.elapsed_s, kwh: r.kwh };
  out.textContent = mark ? (r.elapsed_s - mark.t) + " s, about " +
    Math.round(1000 * (r.kwh - mark.kwh)) + " Wh" : "none";
}
let shown = null;      // the snapshot on screen
let readSeq = 0;       // newest read started
let busy = false;      // a confirmation is in progress: no refresh
let reading = false;   // a state read is in flight: a poll waits for it (a slow answer is not dropped)
let readAt = 0;
let unknownOn = "";    // the warning of an ON with an unknown outcome: kept in front of a failed read until a read of
                       // this unit shows the relay on, another boot or a revision other than the clicked one (the warning is
                       // replaced by the relay read) or the next click; the confirm may still run on the plug
let clickedRev = null; // the revision on screen at the click
let clickedBoot = null; // and its boot (the revision starts again at a restart; a nonce never outlives its boot)

async function getJson(path) {
  const r = await fetch(base + path, { cache: "no-store", credentials: "same-origin" });
  let j = null;
  try { j = await r.json(); } catch (e) {}
  return { ok: r.ok, status: r.status, j };
}
// diag of the snapshot: lowest values since the plug's boot, shown as read, never an alarm. A task whose stack was not
// sampled yet is null and left out (a measured 0 is kept); an older firmware without diag shows "unknown".
function diagText(d) {
  if (!d) return "unknown";
  const stacks = Object.entries(d.stack_min || {}).filter(([, v]) => Number.isFinite(v));
  const low = stacks.sort((a, b) => a[1] - b[1])[0];
  return "Heap min " + num(d.heap_min, 0, "B") + ", stack min " + (low ? low[0] + " " + low[1] + " B" : "unknown") +
    ", allocation failures " + (typeof d.alloc_failures === "number" ? d.alloc_failures : "unknown") +
    ", longest check gap " + num(d.prot_gap_max_ms, 0, "ms");
}

function render(s) {
  if ($("diag")) $("diag").textContent = diagText(s && s.unit === unit ? s.diag : null);  // an older index.html has no row
  const on = $("on");
  splitReading(s);
  if (!s || s.unit !== unit) {
    shown = null;
    on.hidden = true;
    for (const id of ["relay", "off", "current", "run", "power", "voltage", "temperature", "cutoff", "block", "next", "last"]) $(id).textContent = "unknown";
    $("relay").className = "";  // no on/off colour for an unknown relay; the trip latch banner keeps the last read
    $("unit").textContent = s ? "WRONG UNIT " + s.unit : "unknown";
    return;
  }
  shown = s;
  $("unit").textContent = s.unit + " (boot " + s.boot + ", revision " + s.rev + ")";
  $("relay").textContent = s.relay ? "ON" : "OFF";
  $("relay").className = s.relay ? "on" : "off";
  $("off").textContent = offText(s.off_in_ms);
  $("current").textContent = currentText(s);
  $("run").textContent = runText(s.last_run);
  $("power").textContent = num(s.power_w, 1, "W");
  $("voltage").textContent = num(s.voltage_v, 1, "V");
  $("temperature").textContent = num(s.temp_c, 1, "C");
  $("cutoff").textContent = s.cutoff || "none";
  $("block").textContent = s.block;
  $("next").textContent = s.next_on;
  $("last").textContent = s.last;
  $("latched").style.display = s.latched ? "block" : "none";
  on.hidden = !s.eligible || s.relay || s.latched || !!s.cutoff;
}

async function refresh() {
  if (busy || reading) return;
  reading = true;
  const mine = ++readSeq;
  try {
    const r = await getJson("state.json");
    if (mine !== readSeq || busy) return;  // an older answer, or a confirmation started meanwhile
    if (!r.ok || !r.j) throw new Error("HTTP " + r.status);
    readAt = Date.now();
    render(r.j);
    if ($("msg").textContent.startsWith("Plug not reachable: ")) msg("");  // the read error alone, never an ON warning
    if (unknownOn && shown) {
      if (shown.relay || shown.boot !== clickedBoot || shown.rev !== clickedRev) {
        unknownOn = "";
        msg("Relay is " + (shown.relay ? "on" : "off") + " now (read after the unknown ON result).");
      } else {
        msg(unknownOn + "Read: relay still off at the revision of the click.");
      }
    }
  } catch (e) {
    if (mine !== readSeq) return;
    render(null);
    msg(unknownOn + "Plug not reachable: " + e.message);
  } finally {
    reading = false;
    if (mine !== readSeq && !busy) refresh();  // a confirmation ended while this read was in flight: read again
  }
}

function tickAge() {
  $("age").textContent = readAt ? Math.round((Date.now() - readAt) / 1000) + " s ago" : "never";
  if (readAt && Date.now() - readAt > 15000) { $("on").hidden = true; }
}

// The confirm answer: 200 with ok true is the ON, a JSON body with ok false a refusal (the plug's 409: nonce or a gate;
// the adapter's 409: the plug does not answer as this unit). 400, 401, 403, 404, 413 and 503 without one come from
// nginx, the adapter or the plug before the controller ran (503: busy, the job never started), so nothing switched.
// Anything else (502, 504, no JSON body, a failure after the POST started) may hide an accepted ON: the outcome is
// unknown and the POST is never repeated; the read-back after it shows the relay. The warning stays (also after a
// failed read-back) until a read shows the relay on or a revision other than the clicked one: after a 504 the confirm
// may still run on the plug, so the relay off at the clicked revision proves nothing yet. A nonce answer without a JSON ok false, or with ok true but no nonce of 16 hex digits
// (the plug sends %016 PRIx64), is "not switched on" (nothing was sent yet).
const NOT_RUN = [400, 401, 403, 404, 413, 503];
const UNKNOWN_ON = "ON result unknown: ";

async function switchOn() {
  if (busy || !shown) return;
  busy = true;
  readSeq++;  // answers of reads started before the click are ignored
  const on = $("on");
  on.disabled = true;
  let sent = false;  // the confirm POST has started: from here a lost answer may hide an accepted ON
  unknownOn = "";
  clickedRev = shown.rev;
  clickedBoot = shown.boot;
  try {
    msg("Asking the plug...");
    const n = await getJson("nonce?action=on&rev=" + encodeURIComponent(shown.rev));
    if (!n.ok || !n.j || n.j.ok !== true) {
      const j = n.j && typeof n.j === "object" && n.j.ok === false ? n.j : null;
      msg((j ? "Refused: " + (j.reason || j.error || "HTTP " + n.status) : "Not switched on: HTTP " + n.status) +
          ". The page shows the current state again.");
      return;
    }
    if (typeof n.j.nonce !== "string" || !/^[0-9a-fA-F]{16}$/.test(n.j.nonce)) {
      msg("Not switched on: bad nonce answer. The page shows the current state again.");
      return;
    }
    if (typeof clickedBoot !== "string" || !/^[0-9a-f]{4}$/.test(clickedBoot) || n.j.boot !== clickedBoot) {
      msg("Not switched on: boot changed or missing. Check the refreshed state.");
      return;
    }
    msg("Switching on...");
    sent = true;
    const r = await fetch(base + "confirm?action=on&nonce=" + encodeURIComponent(n.j.nonce),
                          { method: "POST", cache: "no-store", credentials: "same-origin" });
    let a = null;
    try { a = await r.json(); } catch (e) {}
    if (!a || typeof a !== "object") a = null;
    if (r.ok && a && a.ok === true) msg("Relay is on (decision #" + a.decision + ").");
    else if (a && a.ok === false) msg("Refused: " + (a.reason || a.error || "HTTP " + r.status));
    else if (NOT_RUN.includes(r.status)) msg("Not switched on: HTTP " + r.status + ". The page shows the current state again.");
    else msg(unknownOn = UNKNOWN_ON + "HTTP " + r.status + ". Check the relay and the last decision. ");
  } catch (e) {
    if (sent) msg(unknownOn = UNKNOWN_ON + e.message + ". Check the relay and the last decision. ");
    else msg("Failed: " + e.message);
  } finally {
    on.disabled = false;
    busy = false;
    refresh();
  }
}

if (!unit) {
  msg("No unit in the address: open the link of a plug alert.");
} else {
  $("title").textContent = "Shelly Plug M Gen3 " + unit;
  if ($("mark")) $("mark").addEventListener("click", () => splitReading(shown, true));
  $("on").addEventListener("click", switchOn);
  refresh();
  setInterval(refresh, 5000);
  setInterval(tickAge, 1000);
}
