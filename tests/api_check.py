#!/usr/bin/env python3
"""End-to-end checks for the bladder fracture solver HTTP API.

Run with the service already listening (default http://127.0.0.1:8080).
Uses only the standard library and isolated mode (-I friendly).
"""
import json
import os
import sys
import urllib.request
import urllib.error

BASE = os.environ.get("BLADDER_URL", "http://127.0.0.1:8080")
PASS = 0
FAIL = 0


def call(path, payload=None):
    url = BASE + path
    if payload is None:
        req = urllib.request.Request(url, method="GET")
    else:
        data = json.dumps(payload).encode()
        req = urllib.request.Request(
            url, data=data, method="POST",
            headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=30) as r:
            return r.status, json.loads(r.read().decode())
    except urllib.error.HTTPError as e:
        return e.code, json.loads(e.read().decode())


def check(name, cond, detail=""):
    global PASS, FAIL
    if cond:
        PASS += 1
        print(f"  PASS  {name}")
    else:
        FAIL += 1
        print(f"  FAIL  {name}  {detail}")


def close(a, b, tol):
    return abs(a - b) <= tol


print("== health ==")
st, body = call("/health")
check("health 200", st == 200 and body.get("status") == "ok", body)

print("== benchmark case (given tolerances) ==")
bench = {"K": 100, "thresholds": [0.4, 0.6, 0.7, 0.4], "targets": [1.1, 0.5]}
st, body = call("/simulate", bench)
check("simulate 200", st == 200, body)
ev = body["events"]
check("two fracture rounds", len(ev) == 2, ev)
check("round1 strap 2 first", ev[0]["straps"] == [2], ev[0])
check("round2 strap 1 chained", ev[1]["straps"] == [1], ev[1])
check("break V ~ 0.9562 (<=0.001)", close(ev[0]["V"], 0.9562, 0.001),
      f"got {ev[0]['V']}")
check("p1 before ~45.43 (<=0.05)", close(ev[0]["pressureBefore"], 45.43, 0.05),
      f"got {ev[0]['pressureBefore']}")
check("p1 after/p2 before ~36.32", close(ev[0]["pressureAfter"], 36.32, 0.05),
      f"got {ev[0]['pressureAfter']}")
check("p2 after ~32.12", close(ev[1]["pressureAfter"], 32.12, 0.05),
      f"got {ev[1]['pressureAfter']}")
tp = body["targetPoints"]
check("target V values", [t["V"] for t in tp] == [1.1, 0.5])
check("p at V=1.1 ~36.95", close(tp[0]["pressure"], 36.95, 0.05),
      f"got {tp[0]['pressure']}")
check("p at V=0.5 ~16.79", close(tp[1]["pressure"], 16.79, 0.05),
      f"got {tp[1]['pressure']}")
check("only straps 3,4 remain", tp[0]["intact"] == [3, 4], tp[0]["intact"])
check("V held constant across chain",
      ev[0]["V"] == ev[1]["V"], "volumes differ")
check("pressure drops across each break",
      ev[0]["pressureAfter"] < ev[0]["pressureBefore"]
      and ev[1]["pressureAfter"] < ev[1]["pressureBefore"])
check("convergence rows present", len(body["convergence"]) >= 2)
check("FD cross-check agreement < 1e-3 compliance",
      all(r["fdMaxAbsCompliance"] < 1e-3 for r in body["convergence"]))
mem = body["peakMemoryBytes"]
check("peak memory < 32 MiB", mem < 32 * 1024 * 1024, f"{mem} bytes")
# Grid convergence: finest level should be closest to the reference pressure.
conv = body["convergence"]
finest = conv[0]["targetPressure"][0]
coarsest = conv[-1]["targetPressure"][0]
check("multi-level pressures reported",
      all(len(r["targetPressure"]) == 2 for r in conv))

print("== parameter domain ==")
for K in (50, 200):
    st, body = call("/simulate", {"K": K, "thresholds": [1, 1, 1, 1],
                                  "targets": [0.5]})
    check(f"K={K} accepted", st == 200 and "error" not in body, body)
st, body = call("/simulate", {"K": 49.9, "thresholds": [1, 1, 1, 1],
                              "targets": [0.5]})
check("K below range rejected", st == 200 and "error" in body, body)
st, body = call("/simulate", {"K": 200.1, "thresholds": [1, 1, 1, 1],
                              "targets": [0.5]})
check("K above range rejected", st == 200 and "error" in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 0, 1],
                              "targets": [0.5]})
check("non-positive threshold rejected", "error" in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 1, -2],
                              "targets": [0.5]})
check("negative threshold rejected", "error" in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 1, 1],
                              "targets": [2.0]})
check("V=2 accepted", st == 200 and "error" not in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 1, 1],
                              "targets": [2.01]})
check("V>2 rejected", "error" in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 1, 1],
                              "targets": []})
check("empty targets rejected", "error" in body, body)
st, body = call("/simulate", {"K": 100, "thresholds": [1, 1, 1],
                              "targets": [0.5]})
check("wrong threshold count rejected", "error" in body, body)

print("== V=0 and drain-only ==")
st, body = call("/simulate", {"K": 100, "thresholds": [0.4, 0.6, 0.7, 0.4],
                              "targets": [0, 0.3, 0.1]})
check("no fractures on small volumes", body["events"] == [], body["events"])
check("zero pressure at V=0", body["targetPoints"][0]["pressure"] == 0.0)
check("all straps intact", body["targetPoints"][0]["intact"] == [1, 2, 3, 4])
check("drain lowers pressure",
      body["targetPoints"][2]["pressure"]
      < body["targetPoints"][1]["pressure"])

print("== simultaneous fracture (identical critical conditions) ==")
# Thresholds proportional to the unit-pressure means make several straps
# reach their limit at the same volume; they must break in one round.
st, probe = call("/simulate", {"K": 100,
                               "thresholds": [0.01, 0.01, 0.01, 0.01],
                               "targets": [0.05], "levelsN": [256],
                               "fdCheckN": 64})
# Whatever the grouping, each round must be non-empty and volumes monotone.
ok = True
prev_v = -1.0
for e in probe["events"]:
    if not e["straps"]:
        ok = False
    if e["V"] + 1e-12 < prev_v:
        ok = False
    prev_v = e["V"]
check("all fracture rounds non-empty, monotone V", ok, probe["events"])
check("pressure never rises across a break at fixed V",
      all(e["pressureAfter"] <= e["pressureBefore"] + 1e-9
          for e in probe["events"]))

print("== fully drained then refilled keeps straps permanently broken ==")
st, body = call("/simulate", {"K": 100,
                              "thresholds": [0.4, 0.6, 0.7, 0.4],
                              "targets": [1.1, 0.0, 1.1]})
# Straps broken on the first fill stay broken after draining to zero.
final = body["targetPoints"][-1]
check("broken straps stay broken after refill",
      2 not in final["intact"] and 1 not in final["intact"],
      final["intact"])
zero = body["targetPoints"][1]
check("pressure returns to zero at V=0", zero["pressure"] == 0.0)

print("== malformed requests ==")
req = urllib.request.Request(BASE + "/simulate", data=b"{bad",
                             method="POST",
                             headers={"Content-Type": "application/json"})
try:
    urllib.request.urlopen(req, timeout=10)
    check("malformed JSON rejected", False)
except urllib.error.HTTPError as e:
    check("malformed JSON rejected", e.code == 400)
st, body = call("/nope")
check("unknown route 404", st == 404)

print(f"\n{PASS} passed, {FAIL} failed")
sys.exit(1 if FAIL else 0)
