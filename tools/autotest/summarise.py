#!/usr/bin/env python3
# tools/autotest/summarise.py run.log -- frame-time contributors on ac_africa, steady windows only
import re, sys
f = sys.argv[1]
MAP = sys.argv[2] if len(sys.argv) > 2 else "ac_africa"
mp = ""; P = []; W = []; extra = []
for l in open(f, errors="replace"):
    m = re.match(r"\[ps3gl\] TEX map=(\S+)", l)
    if m and "preview" not in m.group(1) and m.group(1) != "newmap": mp = m.group(1)
    if l.startswith(("ACPS3-SPURAY", "ACPS3-MDLMERGE", "ACPS3-AUTOTEST", "ACPS3-SPUMIX selftest")): extra.append(l.strip()[:160])
    if mp != MAP: continue
    if l.startswith("ACPS3-PASS"):
        d = {k: float(v) for k, v in re.findall(r"(\w+)=([\d.]+)", l)}
        if d.get("srv", 0) < 5: P.append(d)
    elif l.startswith("ACPS3-VTX"):
        m = re.search(r"submit ([\d.]+)ms/f draws (\d+)/f", l)
        if m: extra.append("VTX submit %s ms/f draws %s/f" % m.groups())
    elif l.startswith("ACPS3-WD "):
        m = re.search(r"(\d+)fps", l)
        if m: W.append(int(m.group(1)))
P = P[2:]
for e in extra[-12:]: print(e)
if not P: print("no %s PASS windows" % MAP); sys.exit(0)
keys = sorted({k for p in P for k in p}, key=lambda k: -sum(p.get(k, 0) for p in P))
avg = {k: sum(p.get(k, 0) for p in P) / len(P) for k in keys}
print(MAP + " windows %d  fps %.1f  frame %.2f  busy %.2f" % (len(P), sum(W) / max(1, len(W)), avg.get("frame", 0), avg.get("frame", 0) - avg.get("fwait", 0)))
print(" ".join("%s=%.2f" % (k, avg[k]) for k in keys if avg[k] >= 0.1 and k not in ("ov", "n")))
