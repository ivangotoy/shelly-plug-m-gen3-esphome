#!/usr/bin/env python3
"""Dashboard queries against real Prometheus (promtool), offline.

Writes a promtool rule test file for deploy/grafana/shelly-plug-dashboard.json (or the file given with --dashboard):
every series a target selects is fed for one unit, then
  case A (unit scraped, up 1): every target returns at least one sample (parse errors and empty results fail);
  case B (unit not scraped, up 0): every current-state target (stat and table panels except Reachable and Scrape age)
  returns nothing, and Reachable still returns.
--mutate group_left|ungate breaks the first gated target the way the shipped bug did (group_left() on "and") or drops
its up gate; tests/run.sh expects promtool to fail on both, so this check cannot pass without evaluating anything.
Exit 1 when a target keeps a template variable, has no expr, or the dashboard has no targets.
"""
import argparse
import json
import re
import sys
from pathlib import Path

R = Path(__file__).resolve().parent.parent
JOB = "shelly-plug-m-gen3"
UNIT = "u1"
UNGATED = ("Reachable", "Scrape age")
GATE = re.compile(r"\s+and\s+on\([^)]*\)\s+\(up\{[^}]*\}\s*==\s*1\)")

ap = argparse.ArgumentParser()
ap.add_argument("out", help="promtool test file to write")
ap.add_argument("--dashboard", default=str(R / "deploy/grafana/shelly-plug-dashboard.json"))
ap.add_argument("--mutate", choices=("group_left", "ungate"))
a = ap.parse_args()

d = json.loads(Path(a.dashboard).read_text())
targets = []
for p in d["panels"]:
    for t in p.get("targets", []):
        e = t.get("expr")
        if not e:
            sys.exit(f"panel {p['title']} {t.get('refId')}: no expr")
        e = e.replace("${unit:regex}", ".*").replace("${unit}", ".*").replace("$unit", ".*")
        if "$" in e:
            sys.exit(f"panel {p['title']} {t.get('refId')}: template variable left in {e!r}")
        state = p["type"] in ("stat", "table") and p["title"] not in UNGATED
        targets.append({"where": f"{p['title']} {t.get('refId')}", "expr": e, "state": state,
                        "reach": p["title"] == "Reachable"})
if not targets:
    sys.exit("no targets")

if a.mutate:
    gated = [t for t in targets if t["state"] and GATE.search(t["expr"])]
    if not gated:
        sys.exit("nothing to mutate: no gated current-state target")
    t = gated[0]
    if a.mutate == "group_left":
        t["expr"] = t["expr"].replace(" and on(job, instance) (", " and on(job, instance) group_left() (", 1)
    else:
        t["expr"] = GATE.sub("", t["expr"], count=1)

# Input series: every family{...name=...} a target selects, each name alternative, for one unit.
series = set()
for t in targets:
    for fam, body in re.findall(r"\b(esphome_\w+)\{([^}]*)\}", t["expr"]):
        m = re.search(r'\bname\s*=~?\s*"([^"]*)"', body)
        for n in (m.group(1).split("|") if m else [None]):
            series.add((fam, n))


def inputs(up):
    out = [{"series": f'up{{job="{JOB}",instance="{UNIT}",unit_id="{UNIT}"}}', "values": f"{up}+0x180"},
           {"series": f'shelly_plug_expected{{job="{JOB}",unit_id="{UNIT}"}}', "values": "1+0x180"}]
    for fam, n in sorted(series, key=str):
        name = f',name="{n}"' if n is not None else ""
        out.append({"series": f'{fam}{{job="{JOB}",instance="{UNIT}",unit_id="{UNIT}"{name}}}',
                    "values": "1+1x180"})
    return out


EVAL = "150m"  # after the 1h windows of increase() are full
case_a = [{"expr": f"count({t['expr']}) > bool 0", "eval_time": EVAL, "exp_samples": [{"value": 1}]}
          for t in targets]
case_b = []
for t in targets:
    if t["state"]:
        case_b.append({"expr": t["expr"], "eval_time": EVAL, "exp_samples": []})
    elif t["reach"]:
        case_b.append({"expr": f"count({t['expr']}) > bool 0", "eval_time": EVAL, "exp_samples": [{"value": 1}]})
if not any(t["state"] for t in targets):
    sys.exit("no current-state targets")

doc = {"evaluation_interval": "1m", "tests": [
    {"name": "dashboard_scraped", "interval": "1m", "input_series": inputs(1), "promql_expr_test": case_a},
    {"name": "dashboard_not_scraped", "interval": "1m", "input_series": inputs(0), "promql_expr_test": case_b},
]}
Path(a.out).write_text(json.dumps(doc, indent=1) + "\n")  # JSON is valid YAML
print(f"targets {len(targets)} state {sum(t['state'] for t in targets)} series {len(series)}"
      + (f" mutated {a.mutate}" if a.mutate else ""))
