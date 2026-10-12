"""Full one-plugin test in Zoro VST Viewer 3, on REAL audio.

    python tools/plugin_fulltest.py <plugin.vst3> [--track ID] [--out DIR] [--partner PLUGIN.vst3]
                                    [--input-db -6] [--output-db -6] [--slice 100] [--stress 25] [--dna-presets]

What it does (every step is logged to <out>/full-test.json, screenshots go to <out>):
  1. audio     : starts the engine, plays the test track through the plugin, checks that signal really arrives
  2. parameters: every parameter to 0 / 0.5 / 1 and back (finite? reads back? restored?)
  3. presets   : each factory program on the SAME slice of the track - level change, crest change, spectrum
                 shape vs program 0 and vs every other program, parameters changed, repeatability.
                 --dna-presets adds a DNA measurement (threshold, ratio, 1 kHz gain, THD, latency) per program.
  4. stress    : rapid program switching, switching + random knob slams, user-preset morphing, randomize,
                 all while the audio plays; chain health (NaN / blow-ups / exceptions), xruns, safety trips.
  5. wiring    : --partner inserted in parallel, bypass / wet / gain / remove, wires checked.
  6. DNA       : the plugin at its current (default) settings.
Output level is restored to <output-db> at the end and the viewer is closed. Test presets it saved are
reported (and recycled with --cleanup).
Facts learned the hard way: the engine must be STARTED (transport start) or nothing is processed; the viewer
does not echo outputDb back; `play reset` clears the stats window; DNA needs the plugin PATH or "focused"."""
import argparse, json, math, os, random, socket, subprocess, sys, time

EXE = r"D:\Projects\ZoroVSTViewer3\build\ZoroVSTViewer3_artefacts\Release\Zoro VST Viewer 3.exe"
DEFAULT_TRACK = "6166e07e98fb"        # SICKO MODE, split into sections (see the viewer's tracks.json)

ap = argparse.ArgumentParser()
ap.add_argument("plugin"); ap.add_argument("--track", default=DEFAULT_TRACK); ap.add_argument("--out")
ap.add_argument("--partner"); ap.add_argument("--input-db", type=float, default=-6.0); ap.add_argument("--output-db", type=float, default=-6.0)
ap.add_argument("--slice", type=float, default=100.0); ap.add_argument("--stress", type=float, default=25.0)
ap.add_argument("--dna-presets", action="store_true"); ap.add_argument("--lra-seconds", type=float, default=0.0, help="play each program this long and record the loudness range (LU) in / out: the right metric for levellers and slow gain riding (crest cannot see them)"); ap.add_argument("--cleanup", action="store_true")
ap.add_argument("--port", type=int, default=47660)
A = ap.parse_args()
NAME = os.path.splitext(os.path.basename(A.plugin))[0]
OUT = A.out or os.path.join(r"D:\Projects\ZoroVSTViewer3\test-runs", NAME.replace(" ", "-") + "-" + time.strftime("%Y-%m-%d"))
os.makedirs(OUT, exist_ok=True)
LOG = {"plugin": A.plugin, "args": vars(A), "problems": []}
random.seed(7)

def call(cmd, **a):
    s = socket.create_connection(("127.0.0.1", A.port), timeout=300)
    s.sendall((json.dumps({"cmd": cmd, "args": a}) + "\n").encode()); b = b""
    while not b.endswith(b"\n"): b += s.recv(1 << 22)
    s.close(); r = json.loads(b); return r.get("result"), r.get("error")

def problem(text): LOG["problems"].append(text); print("PROBLEM:", text)
def shot(name): call("screenshot", path=os.path.join(OUT, name + ".png"))
def transport(**a): return call("transport", **a)[0]
def health():
    r, _ = call("chain"); nodes = r["nodes"]
    return {"nonFinite": sum(x["nonFinite"] for x in nodes), "blowups": sum(x["blowups"] for x in nodes),
            "threw": any(x["threw"] for x in nodes), "cpu": max(x["cpuPct"] for x in nodes)}

p = subprocess.Popen([EXE, A.plugin, "--control=%d" % A.port], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(160):
    try: call("ping"); break
    except OSError: time.sleep(0.25)
time.sleep(2.5)
saved_presets = []
try:
    # ---- parameters inventory ---------------------------------------------------------------------------------
    n = 0
    while call("parameter", index=n)[1] is None: n += 1
    pnames = [call("parameter", index=i)[0]["name"] for i in range(n)]
    base = [call("parameter", index=i)[0]["value"] for i in range(n)]
    LOG["param_names"] = pnames
    prog = call("preset")[0]; names = prog["names"] if prog else []
    LOG["programs"] = names
    print("plugin %s: %d parameters, %d programs" % (NAME, n, len(names)))

    # ---- 1. real audio -----------------------------------------------------------------------------------------
    call("tracks", action="select", id=A.track, play=False); time.sleep(6)
    transport(start=True, outputDb=A.output_db, inputDb=A.input_db, loop=True, seek=A.slice); transport(play=True); time.sleep(3)
    t = transport()
    LOG["audio"] = {k: t[k] for k in ("running", "playing", "inLufsS", "outLufsS", "outPeakDb", "xruns", "chainLatency")}
    print("audio:", LOG["audio"])
    if not (t["running"] and t["playing"] and t["inLufsS"] > -60): problem("no real audio reached the plugin")
    shot("01-playing")

    # ---- 2. parameters ---------------------------------------------------------------------------------------------
    bad = []
    for i in range(n):
        if pnames[i].lower() in ("bypass", "global bypass"): continue
        for v in (0.0, 0.5, 1.0):
            r, e = call("parameter", index=i, value=v)
            if e or r is None or not math.isfinite(r["value"]): bad.append((pnames[i], v, e or "non-finite"))
            elif abs(r["value"] - v) > 0.02: bad.append((pnames[i], v, "read back %.3f" % r["value"]))
        call("parameter", index=i, value=base[i])
    LOG["param_sweep_problems"] = bad
    for b in bad: problem("parameter sweep: %s" % (b,))
    shot("02-after-param-sweep")

    # ---- 3. programs on the same slice ---------------------------------------------------------------------------
    def read_params(): return [call("parameter", index=i)[0]["value"] for i in range(n)]
    audit = []; ref = None
    for pi, nm in enumerate(names):
        call("preset", index=str(pi)); transport(seek=A.slice); time.sleep(0.8)
        call("play", reset=True); time.sleep(max(4.0, A.lra_seconds))
        st = call("state")[0]["report"]; prm = read_params()
        rec = {"index": pi, "name": nm, "params": prm,
               "gain_lu": st["output"]["lufs_integrated"] - st["input"]["lufs_integrated"],
               "crest_change": st["output"]["crest_db"] - st["input"]["crest_db"],
               "out_lufs": st["output"]["lufs_integrated"], "peak": st["output"]["peak_db"], "true_peak": st["output"]["true_peak_db"],
               "spectrum": st["spectrum_third_octave"]["output_db"], "latency": st["timing"]["latency_samples"],
               "nonfinite": st["output"]["non_finite_samples"],
               "lra_in": st["input"].get("loudness_range_lu"), "lra_out": st["output"].get("loudness_range_lu")}
        if ref is None: ref = rec
        rec["params_changed_vs_first"] = sum(1 for a, b in zip(prm, ref["params"]) if abs(a - b) > 0.02)
        call("preset", index=str((pi + 1) % len(names))); call("preset", index=str(pi))
        rec["live_state"] = nm.strip().lower() == "current"      # a "Current" slot is the live state, not a preset: it cannot be reloaded
        rec["repeatable"] = all(abs(a - b) < 1e-4 for a, b in zip(prm, read_params()))
        if not rec["repeatable"] and not rec["live_state"]: problem("program %s is not repeatable" % nm)
        if rec["nonfinite"]: problem("program %s produced non-finite samples" % nm)
        if args_dna := A.dna_presets:
            r, e = call("dna", action="run", plugin="focused")
            if r: rec["dna"] = {k: r[k] for k in ("threshold_db", "ratio", "gain_1k_db", "thd_pct", "even_odd_db", "latency_measured", "latency_reported", "noise_floor_db")}
        audit.append(rec)
        print("  %2d %-34s gain %+5.1f LU  crest %+5.1f dB  changed %2d  %s" % (pi, nm, rec["gain_lu"], rec["crest_change"], rec["params_changed_vs_first"], "" if "dna" not in rec else rec["dna"]))
    for r in audit:                                    # spectrum SHAPE distance (level removed) to every other program
        r["shape_vs"] = []
        for o in audit:
            off = sum(x - y for x, y in zip(r["spectrum"], o["spectrum"])) / len(r["spectrum"])
            r["shape_vs"].append(round(math.sqrt(sum((x - y - off) ** 2 for x, y in zip(r["spectrum"], o["spectrum"])) / len(r["spectrum"])), 2))
    LOG["audit"] = audit
    if audit:
        gains = [r["gain_lu"] for r in audit]
        LOG["program_level_spread_lu"] = max(gains) - min(gains)
        twins = [(a["name"], b["name"]) for i, a in enumerate(audit) for b in audit[i + 1:]
                 if abs(a["gain_lu"] - b["gain_lu"]) < 0.3 and abs(a["crest_change"] - b["crest_change"]) < 0.3 and a["shape_vs"][b["index"]] < 0.3]
        LOG["program_twins"] = twins
        # IDENTICAL SETTINGS are a real problem (a preset that is only a name). Sounding the same on this track is only a warning:
        # level / crest / spectrum shape cannot see differences in release or timing (Zoro Limiter's Hard Edge vs Transparent Peak).
        keep = [i for i, nm in enumerate(pnames) if nm.lower() != "program"]
        # (the live "Current" slot is skipped: it holds whatever state the plugin was in, which is often one of the programs)
        same = [(a["name"], b["name"]) for i, a in enumerate(audit) for b in audit[i + 1:]
                if not a.get("live_state") and not b.get("live_state") and all(abs(a["params"][k] - b["params"][k]) < 1e-3 for k in keep)]
        for a in audit:
            if a.get("live_state"):
                for b in audit:
                    if b is not a and all(abs(a["params"][k] - b["params"][k]) < 1e-3 for k in keep):
                        LOG.setdefault("notes", []).append("the plugin's start-up state equals the program '%s'" % b["name"])
        LOG["program_identical_settings"] = same
        for tw in same: problem("programs have IDENTICAL settings (a preset that is only a name): %s / %s" % tw)
        LOG["warnings"] = ["programs sound the same on this track (check timing / release by ear or a recovery test): %s / %s" % tw for tw in twins if tw not in same]
        for w in LOG["warnings"]: print("WARNING:", w)
    for i in range(n): call("parameter", index=i, value=base[i])
    shot("03-programs-done")

    # ---- 4. stress, under audio ---------------------------------------------------------------------------------------
    def phase(label, seconds, fn):
        x0 = transport()["xruns"]; ops = errs = 0; t0 = time.time()
        while time.time() - t0 < seconds:
            _, e = fn(); ops += 1; errs += 1 if e else 0
        h = health(); tr = transport()
        r = {"ops": ops, "errors": errs, "xruns_added": tr["xruns"] - x0, "health": h, "safetyTripped": tr["safetyTripped"], "outPeakDb": tr["outPeakDb"]}
        LOG.setdefault("stress", {})[label] = r; print("stress %-14s %s" % (label, r)); shot("04-stress-" + label)
        if errs or h["nonFinite"] or h["blowups"] or h["threw"] or tr["safetyTripped"]: problem("stress %s: %s" % (label, r))
    if names:
        phase("rapid-switch", A.stress, lambda: (time.sleep(random.choice((0, .005, .02))), call("preset", index=str(random.randrange(len(names)))))[1])
    def slam():
        if names and random.random() < 0.35: return call("preset", index=str(random.randrange(len(names))))
        i = random.randrange(n)
        if pnames[i].lower() in ("bypass", "global bypass"): return None, None
        return call("parameter", index=i, value=random.choice((0.0, 1.0, random.random())))
    phase("switch-and-slam", A.stress, slam)
    if len(names) >= 2:
        call("preset", index="0"); fa = call("presets", action="save", name="TESTA-fulltest", tags="test")[0]["file"]
        call("preset", index=str(len(names) - 1)); fb = call("presets", action="save", name="TESTB-fulltest", tags="test")[0]["file"]
        saved_presets += [fa, fb]; steps = iter([k / 100.0 for _ in range(3) for k in list(range(0, 101, 2)) + list(range(100, -1, -2))])
        def morph():
            try: return call("presets", action="morph", a=fa, b=fb, t=next(steps))
            except StopIteration: raise
        try: phase("morph", 600, morph)
        except StopIteration:
            h = health(); LOG.setdefault("stress", {})["morph"] = {"health": h}
            if h["nonFinite"] or h["blowups"] or h["threw"]: problem("stress morph: %s" % h)
    rr = []
    for amt in (0.1, 0.3, 0.6, 1.0):
        for _ in range(12): rr.append(call("presets", action="randomize", amount=amt)[1]); time.sleep(0.15)
    h = health(); LOG["stress"]["randomize"] = {"errors": sum(1 for x in rr if x), "health": h}
    if h["nonFinite"] or h["blowups"] or h["threw"]: problem("stress randomize: %s" % h)
    for i in range(n): call("parameter", index=i, value=base[i])
    call("preset", index="0")

    # ---- 5. wiring -----------------------------------------------------------------------------------------------------
    if A.partner:
        r0, _ = call("chain"); n0 = len(r0["nodes"])
        r, e = call("chain", action="parallel", plugin=A.partner)
        if e or len(r["nodes"]) != n0 + 1: problem("could not insert the partner plugin in parallel: %s" % e)
        else:
            nid = int(r["nodes"][-1]["id"]); shot("05-chain-parallel")
            for lab, kw in (("bypass", dict(bypass=True)), ("unbypass", dict(bypass=False)), ("wet 50%", dict(wet=0.5)), ("wet 100%", dict(wet=1.0)), ("gain +3", dict(gainDb=3.0)), ("gain 0", dict(gainDb=0.0))):
                rr_, ee = call("chain", action="set", node=nid, **kw)
                if ee: problem("chain set %s: %s" % (lab, ee))
            LOG["wires_parallel"] = call("chain")[0]["wires"]
            r, e = call("chain", action="remove", node=nid)
            if e or len(r["nodes"]) != n0: problem("chain remove failed: %s" % e)
        shot("06-chain-final")

    # ---- 6. DNA at current settings ---------------------------------------------------------------------------------------
    r, e = call("dna", action="run", plugin="focused")
    if r: LOG["dna"] = {k: r[k] for k in r if k not in ("freq_hz", "response_db", "level_in", "level_out")}; shot("07-dna")
    else: problem("DNA failed: %s" % e)
finally:
    try:
        transport(play=False, outputDb=A.output_db)
        st = call("state")[0]
        LOG["output_gain_after"] = st["report"]["run"]["output_gain_db"] if st else None
    except Exception as ex: LOG["final_error"] = str(ex)
    LOG["test_presets_saved"] = saved_presets
    if A.cleanup and saved_presets:
        for f in saved_presets:
            subprocess.run(["powershell.exe", "-NoProfile", "-Command",
                            "Add-Type -AssemblyName Microsoft.VisualBasic; [Microsoft.VisualBasic.FileIO.FileSystem]::DeleteFile('%s','OnlyErrorDialogs','SendToRecycleBin')" % f.replace("'", "''")])
    json.dump(LOG, open(os.path.join(OUT, "full-test.json"), "w"), indent=1, default=str)
    try: call("quit"); p.wait(timeout=60)
    except Exception: pass
print("\n=== %d problem(s) ===" % len(LOG["problems"]))
for x in LOG["problems"]: print(" -", x)
print("log:", os.path.join(OUT, "full-test.json"))
