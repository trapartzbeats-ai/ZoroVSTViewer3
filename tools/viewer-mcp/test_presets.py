import json, os, socket, sys, time

PORT = 47615
AUDIO = r"D:\Projects\ZoroVSTViewer\audit-stress\loud_middle.mp3"
OUT = r"D:\Projects\ZoroVSTViewer\preset-test"

def call(cmd, **args):
    s = socket.create_connection(("127.0.0.1", PORT), timeout=60)
    s.sendall((json.dumps({"cmd": cmd, "args": args}) + "\n").encode())
    buf = b""
    while not buf.endswith(b"\n"):
        c = s.recv(1 << 16)
        if not c: break
        buf += c
    s.close()
    r = json.loads(buf.decode() or "{}")
    if not r.get("ok"):
        raise RuntimeError(r.get("error", "viewer error"))
    return r.get("result")

rows = call("library_list", openDrawer=False)["rows"]
all_results = []
for path in sorted({r["path"] for r in rows}):
    name = os.path.splitext(os.path.basename(path))[0]
    try:
        call("open_plugin", plugin=path); time.sleep(1.2)
        info = call("preset")
        presets = info.get("names", [])
        if not presets:
            print(f"{name}: no presets exposed, skipping"); continue
        outdir = os.path.join(OUT, name); os.makedirs(outdir, exist_ok=True)
        mets = []
        for i, pname in enumerate(presets):
            call("preset", index=i)
            call("play", source="file", file=AUDIO, inputDb=0, outputDb=0, reset=True, running=True)
            time.sleep(4.0)
            st = call("state")
            call("play", running=False)
            out = st["report"]["output"]
            met = {"preset": pname, "rms_db": round(out["rms_db"], 2),
                   "lufs": round(out["lufs_integrated"], 2),
                   "true_peak": round(out["true_peak_db"], 2),
                   "crest": round(out["crest_db"], 2),
                   "findings": len(st["report"].get("findings", []))}
            mets.append(met)
        unique = len({(m["rms_db"], m["lufs"]) for m in mets})
        result = {"plugin": name, "program_count": len(presets), "distinct_outputs": unique, "presets": mets}
        all_results.append(result)
        status = "OK" if unique > 1 else "STATIC"
        print(f"{status} {name}: {len(presets)} presets, {unique} distinct output signatures")
        os.makedirs(outdir, exist_ok=True)
        with open(os.path.join(outdir, "presets.json"), "w") as f:
            json.dump(result, f, indent=1)
    except Exception as e:
        print(f"ERROR {name}: {e}")

with open(os.path.join(OUT, "summary.json"), "w") as f:
    json.dump(all_results, f, indent=1)
print("done")
