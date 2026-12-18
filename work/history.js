// History charts: power of the last hour (10 s means, since reboot), 48 hours, 62 days and 24 months from
// GET /history.json?series=power|hour|day|month, one series at a time. Inline SVG only, no external resources.
// Loaded by web_server js_include on the main page (a section at the end) and by the GET /history page.
// Missing buckets (the plug was off or had no valid time) are gaps, not zero; partial buckets are lighter.
// Hour bars are labelled in UTC (a local label repeats in the autumn DST hour); days and months are local dates.
(() => {
  const page = document.getElementById("plug-history");
  const box = page || document.createElement("section");
  box.style.cssText = "max-width:960px;margin:16px auto;padding:8px 16px;font-family:sans-serif;color:inherit";
  box.innerHTML = '<h2 style="font-size:1.2em">History' + (page ? "" : ' <a href="/history" style="font-size:.7em">(own page)</a>') +
    '</h2><div id="hist-power"></div><div id="hist-hour"></div><div id="hist-day"></div><div id="hist-month"></div>' +
    '<div id="hist-msg" style="font-size:.85em;opacity:.7"></div>';
  if (!page) document.body.appendChild(box);

  const pad2 = (n) => String(n).padStart(2, "0");
  const W = 900, H = 160, TOP = 12, BOTTOM = 20;
  const MISSING = 1, PARTIAL = 2, CLIPPED = 2;

  function head(title, extra) {
    return '<h3 style="font-size:1em;margin:12px 0 4px">' + title + (extra ? ": " + extra : "") + "</h3>";
  }

  function bars(el, title, items, label) {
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
    el.innerHTML = head(title, totK.toFixed(3) + " kWh, " + totE.toFixed(2) + " EUR" + (miss ? ", " + miss + " without data" : "")) +
      '<svg viewBox="0 0 ' + W + " " + H + '" width="100%" role="img">' + svg + "</svg>";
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
    const mins = Math.round((n * d.step_s) / 60);
    el.innerHTML = head("Power, last " + mins + " min (10 s means, since reboot)", "max " + peak.toFixed(1) + " W" +
      (lo < 0 ? ", min " + lo.toFixed(0) + " W" : "") + (clipped ? ", " + clipped + " clipped" : "")) +
      '<svg viewBox="0 0 ' + W + " " + H + '" width="100%" role="img"><line x1="0" x2="' + W + '" y1="' + zero + '" y2="' + zero +
      '" stroke="currentColor" stroke-opacity="0.3"/><path d="' + path +
      '" fill="none" stroke="#3b82f6" stroke-width="1.5"/>' + marks + '<text x="2" y="10" font-size="10" fill="currentColor">' +
      hi.toFixed(0) + ' W</text><text x="2" y="' + (Number(zero) - 2).toFixed(1) + '" font-size="10" fill="currentColor">0 W</text>' +
      (lo < 0 ? '<text x="2" y="' + (H - BOTTOM - 2) + '" font-size="10" fill="currentColor">' + lo.toFixed(0) + " W</text>" : "") +
      "</svg>";
  }

  const get = async (s) => {
    const r = await fetch("/history.json?series=" + s, { cache: "no-store" });
    if (!r.ok) throw new Error("HTTP " + r.status);
    return r.json();
  };

  async function load() {
    const msg = document.getElementById("hist-msg");
    try {
      power(document.getElementById("hist-power"), await get("power"));
      const h = await get("hour");
      bars(document.getElementById("hist-hour"), "Last 48 hours (UTC hours)", h.items,
        (b) => pad2(new Date(b.k * 3600000).getUTCHours()) + ":00 UTC");
      const d = await get("day");
      bars(document.getElementById("hist-day"), "Last 62 days", d.items, (b) => {
        const t = new Date(b.k * 86400000);
        return pad2(t.getUTCDate()) + "." + pad2(t.getUTCMonth() + 1);
      });
      const m = await get("month");
      bars(document.getElementById("hist-month"), "Last 24 months", m.items, (b) => pad2((b.k % 12) + 1) + "." + Math.floor(b.k / 12));
      msg.textContent = h.items.length ? "" : "No history yet: it starts once the time is valid.";
    } catch (e) {
      msg.textContent = "History not available: " + e;
    }
  }
  load();
  setInterval(load, 300000);
})();
