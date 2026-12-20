// History charts: power of the last hour (10 s means, since reboot), 48 hours, 62 days and 24 months from
// GET /history.json?series=power|hour|day|month, one series at a time, and the last load steps and the energy of the
// last completed minutes and the highest 15 min mean of the power bins (power answer) and the last 7 closed days
// against the 7 before them (day answer) as text. Inline SVG only, no external resources.
// Loaded by web_server js_include on the main page (a section at the end) and by the GET /history page.
// Missing buckets (the plug was off or had no valid time) are gaps, not zero; partial buckets are lighter. A minute
// without energy data reads "no data", or "cleared" with the reason when the last clear of the minute log dropped it
// (it is in that clear's mask).
// Hour bars are labelled in UTC (a local label repeats in the autumn DST hour); days and months are local dates.
// Each bar chart links a CSV of its rows (hour keys as UTC ISO time, days and months local; an empty cell is no data;
// flags as in the answer: 1 missing, 2 partial, 4 calibration or baseline change; newest 1 for the last bucket).
(() => {
  const page = document.getElementById("plug-history");
  const box = page || document.createElement("section");
  box.style.cssText = "max-width:960px;margin:16px auto;padding:8px 16px;font-family:sans-serif;color:inherit";
  box.innerHTML = '<h2 style="font-size:1.2em">History' + (page ? "" : ' <a href="/history" style="font-size:.7em">(own page)</a>') +
    '</h2><div id="hist-power"></div><div id="hist-hour"></div><div id="hist-day"></div><div id="hist-month"></div>' +
    '<div id="hist-msg" style="font-size:.85em;opacity:.7"></div>';
  if (!page) document.body.appendChild(box);

  const pad2 = (n) => String(n).padStart(2, "0");
  const fixed = (x, d) => {  // x with d decimals; a value that rounds to zero prints without a minus sign
    const t = x.toFixed(d);
    return Number(t) === 0 ? t.replace("-", "") : t;
  };
  const W = 900, H = 160, TOP = 12, BOTTOM = 20;
  const MISSING = 1, PARTIAL = 2, CLIPPED = 2;

  function head(title, extra) {
    return '<h3 style="font-size:1em;margin:12px 0 4px">' + title + (extra ? ": " + extra : "") + "</h3>";
  }

  function bars(el, title, items, label, series) {
    const known = items.filter((b) => b.kwh !== null);
    const totK = known.reduce((a, b) => a + b.kwh, 0);
    const totE = known.reduce((a, b) => a + b.eur, 0);
    const miss = items.length - known.length;
    const max = Math.max(0.001, ...known.map((b) => b.kwh));
    const bw = items.length ? W / items.length : W;
    let svg = "";
    items.forEach((b, i) => {
      const x = i * bw;
      if (b.kwh === null) {
        svg += '<rect x="' + (x + 1).toFixed(1) + '" y="' + (H - BOTTOM - 3) + '" width="' + Math.max(1, bw - 2).toFixed(1) +
          '" height="3" fill="#9ca3af"><title>' + label(b) + ": no data</title></rect>";
      } else {
        const bh = (b.kwh / max) * (H - TOP - BOTTOM);
        const tip = label(b) + ": " + b.kwh.toFixed(3) + " kWh, " + b.eur.toFixed(3) + " EUR" + (b.f & PARTIAL ? " (partial)" : "");
        svg += '<rect x="' + (x + 1).toFixed(1) + '" y="' + (H - BOTTOM - bh).toFixed(1) + '" width="' + Math.max(1, bw - 2).toFixed(1) +
          '" height="' + bh.toFixed(1) + '" fill="#3b82f6"' + (b.f & PARTIAL ? ' fill-opacity="0.5"' : "") + "><title>" + tip + "</title></rect>";
      }
      const step = Math.ceil(items.length / 12);
      if (i % step === 0) {
        svg += '<text x="' + (x + bw / 2).toFixed(1) + '" y="' + (H - 5) + '" font-size="10" text-anchor="middle" fill="currentColor">' +
          label(b) + "</text>";
      }
    });
    svg += '<text x="2" y="10" font-size="10" fill="currentColor">' + max.toFixed(3) + " kWh</text>";
    const rows = items.map((b, i) => {
      const t = series === "hour" ? new Date(b.k * 3600000).toISOString() :
        series === "day" ? new Date(b.k * 86400000).toISOString().slice(0, 10) :
        Math.floor(b.k / 12) + "-" + pad2(b.k % 12 + 1);
      const n = (v) => v == null ? "" : v.toFixed(4);
      return [t, n(b.kwh), n(b.eur), b.f, Number(i === items.length - 1)].join(",");
    });
    const csv = [series === "hour" ? "utc,kwh,eur,flags,newest" : "local,kwh,eur,flags,newest", ...rows].join("\r\n");
    const link = '<a download="plug-' + series + '.csv" href="data:text/csv;charset=utf-8,' + encodeURIComponent(csv) + '">CSV</a>';
    el.innerHTML = head(title, totK.toFixed(3) + " kWh, " + totE.toFixed(2) + " EUR" + (miss ? ", " + miss + " without data" : "")) +
      '<svg viewBox="0 0 ' + W + " " + H + '" width="100%" role="img">' + svg + "</svg>" + link;
    // Days: the last 7 closed days minus the 7 before them, from 14 days in a row before the newest row (open, or
    // stale), none partial, flagged or without data; the stored cost, not repriced at today's tariff.
    if (series === "day") {
      const days = items.slice(-15, -1);
      const ok = days.length === 14 && days.every((b, i) => b.f === 0 && b.k > 0 &&
        b.k === items[items.length - 1].k - 14 + i && Number.isFinite(b.kwh) && Number.isFinite(b.eur));
      const delta = (k) => days.reduce((sum, b, i) => sum + (i < 7 ? -b[k] : b[k]), 0);
      el.innerHTML += "<div>Last 7 closed days minus previous 7 " + (ok ?
        fixed(delta("kwh"), 3) + " kWh, " + fixed(delta("eur"), 2) + " EUR" : "incomplete") + "</div>";
    }
  }

  // Power line: one point per 10 s bin, broken at missing bins. Signed axis (negative watts below the zero line);
  // clipped bins (mean beyond the 16-bit range) get a red mark.
  function power(el, d) {
    const n = d.items.length;
    const vals = d.items.filter((p) => p !== null).map((p) => p[0]);
    if (!vals.length) {
      el.innerHTML = head("Power, last hour (since reboot)", "no data yet");
      return;
    }
    // The axis keeps at least 1 W of height; the header shows the measured peak.
    const peak = Math.max(...vals), hi = Math.max(1, peak), lo = Math.min(0, ...vals);
    const span = hi - lo, h = H - TOP - BOTTOM;
    const yOf = (w) => H - BOTTOM - ((w - lo) / span) * h;
    const dx = W / Math.max(1, n - 1);
    let path = "", marks = "", pen = false, clipped = 0;
    d.items.forEach((p, i) => {
      if (p === null) {
        pen = false;
        return;
      }
      const x = (i * dx).toFixed(1), y = yOf(p[0]).toFixed(1);
      path += (pen ? "L" : "M") + x + " " + y;
      pen = true;
      if (p[2] & CLIPPED) {
        clipped++;
        marks += '<circle cx="' + x + '" cy="' + y + '" r="2" fill="#dc2626"><title>clipped</title></circle>';
      }
    });
    const zero = yOf(0).toFixed(1);
    // The highest 15 min mean: 90 bins of 10 s in a row, each with at least 4 of the nominal 5 readings and no flag (a
    // gap, a clipped, sparse or non-finite bin starts the window again); integer tenths of a watt, the sign kept, the
    // latest of equal peaks, its end counted back from the newest closed bin. For comparing loads, no billing or
    // protection role.
    let run = 0, sum = 0, best = -Infinity, end = 0;
    for (let i = 0; d.step_s === 10 && i < n; i++) {
      const b = d.items[i];
      if (!b || b[2] !== 0 || !(b[1] >= 4) || !Number.isFinite(b[0])) {
        run = sum = 0;
        continue;
      }
      sum += Math.round(b[0] * 10);
      if (++run > 90) sum -= Math.round(d.items[i - 90][0] * 10);
      if (run >= 90 && sum >= best) { best = sum; end = i; }
    }
    const demand = best === -Infinity ? "insufficient data" :
      fixed(best / 900, 1) + " W, ending " + (n - 1 - end) * 10 + " s before the last bin closed";
    const mins = Math.round((n * d.step_s) / 60);
    // Load steps: times since the plug's current boot and their age from its uptime, valid without a synced clock.
    const dur = (ms) => {
      const s = Math.max(0, Math.round(ms / 1000));
      if (s >= 3600) return Math.floor(s / 3600) + " h " + Math.floor((s % 3600) / 60) + " min";
      return s >= 60 ? Math.floor(s / 60) + " min " + (s % 60) + " s" : s + " s";
    };
    const steps = (d.steps || []).map((e) => "<li>#" + e.seq + ": " + e.from_w + " W to " + e.to_w + " W, " + dur(e.ms) +
      " after boot (" + dur(d.uptime_ms - e.ms) + " ago)</li>").join("");
    // Minute energy: the three completed minutes before the open one; a minute without an entry had no data (not 0),
    // or was cleared when the last clear dropped it: k minutes before its newest dropped minute with bit k of the mask
    // set (k 0 to 3; the check comes first, as a shift count wraps at 32).
    const em = d.minutes || [], cl = d.cleared || null;
    const why = !cl ? "" : cl.why === "calibration" ? "cleared (calibration change)" :
      cl.why === "clock" ? "cleared (clock step back)" : "cleared";
    const dropped = (t) => {
      const k = (cl.utc_s - t) / 60;
      return Number.isInteger(k) && k >= 0 && k <= 3 && ((cl.mask >> k) & 1) === 1;
    };
    let cleared = 0;
    const minute = (i) => {
      const t = d.open_utc_s - 60 * (i + 1), m = em.find((x) => x.utc_s === t), c = !m && cl && dropped(t);
      if (c) cleared++;
      return new Date(t * 1000).toISOString().slice(11, 16) + " " +
        (m ? m.wh.toFixed(3) + " Wh" + (m.f & 2 ? " (partial)" : "") : c ? why : "no data");
    };
    const line = d.open_utc_s != null ? [0, 1, 2].map(minute).join(", ") : "";
    const energy = (em.length || cleared) && d.open_utc_s != null ? '<div style="font-size:.85em">Energy per minute (UTC, newest first): ' +
      line + "</div>" : "";
    el.innerHTML = head("Power, last " + mins + " min (10 s means, since reboot)", "max " + peak.toFixed(1) + " W" +
      (lo < 0 ? ", min " + lo.toFixed(Number.isInteger(lo) ? 0 : 1) + " W" : "") + (clipped ? ", " + clipped + " clipped" : "")) +
      '<svg viewBox="0 0 ' + W + " " + H + '" width="100%" role="img"><line x1="0" x2="' + W + '" y1="' + zero + '" y2="' + zero +
      '" stroke="currentColor" stroke-opacity="0.3"/><path d="' + path +
      '" fill="none" stroke="#3b82f6" stroke-width="1.5"/>' + marks + '<text x="2" y="10" font-size="10" fill="currentColor">' +
      hi.toFixed(0) + ' W</text><text x="2" y="' + (Number(zero) - 2).toFixed(1) + '" font-size="10" fill="currentColor">0 W</text>' +
      (lo < 0 ? '<text x="2" y="' + (H - BOTTOM - 2) + '" font-size="10" fill="currentColor">' + lo.toFixed(Number.isInteger(lo) ? 0 : 1) + " W</text>" : "") +
      "</svg>" + (steps ? '<div style="font-size:.85em">Load steps (at least 25 W, since boot):<ul style="margin:2px 0">' +
      steps + "</ul></div>" : "") + energy +
      "<div>Highest 15 min mean (at least 4 samples per bin) " + demand + "</div>";
  }

  const get = async (s) => {
    const r = await fetch("/history.json?series=" + s, { cache: "no-store" });
    if (!r.ok) throw new Error("HTTP " + r.status);
    return r.json();
  };

  // Each series on its own: a failed one (503 while the device formats another answer) does not skip the rest.
  // Still sequential, the device serves one history answer at a time.
  async function load() {
    const msg = document.getElementById("hist-msg");
    const failed = [];
    let h = null;
    const one = async (s, show) => {
      try {
        show(await get(s));
      } catch (e) {
        failed.push(s + " " + e);
      }
    };
    await one("power", (d) => power(document.getElementById("hist-power"), d));
    await one("hour", (d) => {
      bars(document.getElementById("hist-hour"), "Last 48 hours (UTC hours)", d.items,
        (b) => pad2(new Date(b.k * 3600000).getUTCHours()) + ":00 UTC", "hour");
      h = d;
    });
    await one("day", (d) => bars(document.getElementById("hist-day"), "Last 62 days", d.items, (b) => {
      const t = new Date(b.k * 86400000);
      return pad2(t.getUTCDate()) + "." + pad2(t.getUTCMonth() + 1);
    }, "day"));
    await one("month", (d) => bars(document.getElementById("hist-month"), "Last 24 months", d.items,
      (b) => pad2((b.k % 12) + 1) + "." + Math.floor(b.k / 12), "month"));
    if (failed.length) msg.textContent = "History not available: " + failed.join(", ");
    else msg.textContent = h.items.length ? "" : "No history yet: it starts once the time is valid.";
  }
  load();
  setInterval(load, 300000);
})();
