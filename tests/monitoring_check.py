#!/usr/bin/env python3
"""The rules and the dashboard select only the plug job, only entity names that exist in work/plugm-full.yaml
and are not internal (text values only those the metrics handler exports), metric families the metrics handler writes, each name read from the family of its domain
(esphome_switch_* only for a switch, any exported domain; ids the same; no family of a domain the plug lacks; every entity family selected by name= or id=; no selector without a metric name), ids that exist, select values that are options of that select,
no other label of an entity series, the current-state panels are instant queries (the up gate itself
is evaluated by dashboard_check.py through promtool), and the unpriced energy has its stat panel in kWh and one of
its net change over 15 min, and one panel shows the closing voltage margin.
"""
import json
import re
import sys
from pathlib import Path

import yaml

R = Path(__file__).resolve().parent.parent
Y = (R / "work/plugm-full.yaml").read_text()
names = set(re.findall(r'^\s+(?:-\s+)?name:\s*"([^"]+)"', Y, re.M))
ids = dict(re.findall(r'^\s+(?:-\s+)?name:\s*"([^"]+)"\n\s+id:\s*(\w+)', Y, re.M))
tv = re.search(r"text_values:\s*\[([^\]]*)\]", Y)
text_ok = {n for n, i in ids.items() if tv and i in [x.strip() for x in tv.group(1).split(",")]}
# The metric families the metrics handler writes (literal strings in its source).
families = set(re.findall(r"\besphome_[a-z_]+", (R / "work/components/prometheus/prometheus_handler.cpp").read_text()))
all_ids = set(re.findall(r"^\s+(?:-\s+)?id:\s*(\w+)\s*$", Y, re.M))


class _Loader(yaml.SafeLoader):
    pass


_Loader.add_multi_constructor("!", lambda loader, suffix, node: None)  # !secret, !lambda: values not needed here
options = {s["name"]: set(s.get("options", [])) for s in yaml.load(Y, Loader=_Loader).get("select", [])}
domain = {}  # entity name -> the ESPHome domains it is defined in (sensors nested in a platform included)


id_domain = {}  # entity id -> its domains


def _walk(dom, node):
    if isinstance(node, dict):
        if node.get("internal") is True:
            return  # no series: the metrics handler leaves internal entities out
        if isinstance(node.get("name"), str):
            domain.setdefault(node["name"], set()).add(dom)
        if isinstance(node.get("id"), str):
            id_domain.setdefault(node["id"], set()).add(dom)
        for v in node.values():
            _walk(dom, v)
    elif isinstance(node, list):
        for v in node:
            _walk(dom, v)


_doc = yaml.load(Y, Loader=_Loader)
# Every entity domain the metrics handler exports, longest prefix first (text_sensor before text, datetime before
# date); its family esphome_<domain>_* (update: esphome_update_entity_*).
DOMAINS = ("binary_sensor", "text_sensor", "media_player", "update", "sensor", "switch", "select", "number", "light",
           "fan", "cover", "climate", "lock", "valve", "datetime", "date", "time", "text", "event")
for _dom in DOMAINS + ("button",):
    if _dom in ("date", "time"):
        continue  # top-level time: is the clock (sntp); date and time entities sit under datetime: with a type
    for _item in _doc.get(_dom) or []:
        _walk(_item.get("type", "datetime") if _dom == "datetime" and isinstance(_item, dict) else _dom, _item)
bad = []


def check_expr(where, e, texts=False):
    for sel in re.findall(r"\b(esphome_\w+|up)\{([^}]*)\}", e):
        if 'job="shelly-plug-m-gen3"' not in sel[1]:
            bad.append(f"{where}: {sel[0]} without the job selector")
    for fam in set(re.findall(r"\besphome_\w+", e)) - families:
        bad.append(f"{where}: {fam} is no family the metrics handler writes")
    # Every entity family selects one entity set by name= or id=; a nameless or bare one pulls every entity of
    # its domain (esphome_scrape_complete belongs to no entity).
    for m in re.finditer(r"\b(esphome_\w+)(\{[^}]*\})?", e):
        if m.group(1) != "esphome_scrape_complete" and not re.search(r'\b(name|id)\s*=~?\s*"', m.group(2) or ""):
            bad.append(f"{where}: {m.group(0)} has no name= or id= selector")
    # A selector without a metric name ({job=...}) or a __name__ matcher pulls every family at once.
    if re.search(r"(?<!\w)\{", e) or "__name__" in e:
        bad.append(f"{where}: selector without a metric name (or a __name__ matcher)")
    present = set().union(*domain.values())
    for fam in set(re.findall(r"\besphome_\w+", e)):
        fd = re.match(r"esphome_(%s)_" % "|".join(DOMAINS), fam)
        if fd and fd.group(1) not in present:
            bad.append(f"{where}: {fam}: the plug has no {fd.group(1)} entity")
    for fam, body in re.findall(r"\b(esphome_\w+)\{([^}]*)\}", e):
        labels = re.findall(r'(\w+)\s*(=~|!~|!=|=)\s*"([^"]*)"', body)
        named = [v for k, _, v in labels if k == "name"]
        for k, _op, v in labels:
            alts = v.split("|")
            if k == "name":
                for x in alts:
                    if x not in names:
                        bad.append(f"{where}: name {x!r} is no entity")
                    fd = re.match(r"esphome_(%s)_" % "|".join(DOMAINS), fam)
                    if x in names and (not fd or fd.group(1) not in domain.get(x, set())):
                        bad.append(f"{where}: {x!r} is no {fd.group(1) if fd else fam} entity (it is {sorted(domain.get(x, set()))})")
                    if fam.startswith("esphome_text_sensor") and x not in text_ok:
                        bad.append(f"{where}: text {x!r} is not in text_values")
            elif k == "id":
                bad.extend(f"{where}: id {x!r} is no entity id" for x in alts if x not in all_ids)
                fi = re.match(r"esphome_(%s)_" % "|".join(DOMAINS), fam)
                bad.extend(f"{where}: id {x!r} is no {fi.group(1) if fi else fam} entity" for x in alts
                           if x in all_ids and (not fi or fi.group(1) not in id_domain.get(x, set())))
            elif k == "value" and fam.startswith("esphome_select"):
                opts = options.get(named[0], set()) if len(named) == 1 else set()
                bad.extend(f"{where}: {x!r} is no option of {named}" for x in alts if x not in opts)
            elif k not in ("job", "instance", "unit_id"):
                bad.append(f"{where}: label {k} of {fam} is not checked")


for f in ("shelly-plug-rules.yml", "shelly-plug-inventory.yml"):
    rules = yaml.safe_load((R / "deploy/prometheus" / f).read_text())
    for g in rules["groups"]:
        for r in g["rules"]:
            check_expr(r.get("alert") or r.get("record"), r["expr"])
d = json.loads((R / "deploy/grafana/shelly-plug-dashboard.json").read_text())
for p in d["panels"]:
    for t in p.get("targets", []):
        check_expr(f"panel {p['title']}", t["expr"])
    if p["type"] in ("stat", "table"):
        if not all(t.get("instant") for t in p["targets"]):
            bad.append(f"panel {p['title']}: not an instant query")
# Energy counted without a valid clock has no cost: one stat panel shows it next to the cost, and one its net change
# over 15 min (new unpriced energy apart from an old balance).
def _unpriced(net):
    return [p for p in d["panels"] if p["type"] == "stat" and any(
        'name="Unpriced energy"' in t["expr"] and ("offset 15m" in t["expr"]) == net for t in p.get("targets", []))]
for net, what in ((False, "Unpriced energy"), (True, "Unpriced energy, net 15 min")):
    up = _unpriced(net)
    if len(up) != 1 or up[0].get("fieldConfig", {}).get("defaults", {}).get("unit") != "kwatth":
        bad.append(f"{what}: {len(up)} stat panels, want one in kWh")
# The margin of the last minute's highest voltage to the closing ceiling (the lower of "Voltage limit high" and the
# relay's 240 V), only for minutes with samples.
margin = [p for p in d["panels"] if p["type"] == "timeseries" and any(
    all(x in t["expr"] for x in ('name="Voltage limit high"}, 240)', 'name="Voltage max 1m"', 'name="Voltage samples 1m"} > 0'))
    for t in p.get("targets", []))]
if len(margin) != 1 or margin[0].get("fieldConfig", {}).get("defaults", {}).get("unit") != "volt":
    bad.append(f"closing margin: {len(margin)} panels, want one in V")
var = next((v.get("definition", "") for v in d["templating"]["list"] if v.get("name") == "unit"), "")
if "shelly_plug_expected" not in var:
    bad.append("unit variable is not the inventory")
for b in bad:
    print("FAIL", b)
print("passed" if not bad else f"failed {len(bad)}")
sys.exit(1 if bad else 0)
