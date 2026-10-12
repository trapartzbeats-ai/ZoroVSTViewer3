"""Reference study: measure a plugin's loudness/crest/true-peak behaviour LIVE on real music, settings by settings.
usage: ref_sweep.py <tag> <plugin.vst3> <settings.json> [outputDb] [inputDb]
settings.json = [{"label": "...", "set": {"Param Name": normalizedValue, ...}}, ...]
Writes test-runs/ref-<tag>.json. Output is audible at outputDb (default -12), the same slice every time."""
import socket, json, time, subprocess, os, sys, math
EXE = r"D:\Projects\ZoroVSTViewer3\build\ZoroVSTViewer3_artefacts\Release\Zoro VST Viewer 3.exe"
TAG, PLUGIN, SETFILE = sys.argv[1], sys.argv[2], sys.argv[3]
OUTDB = float(sys.argv[4]) if len(sys.argv) > 4 else -12.0
PORT = 47630 + (abs(hash(TAG)) % 20)
POS = 100.0; INDB = float(sys.argv[5]) if len(sys.argv) > 5 else -6.0; TRACK = "6166e07e98fb"   # inputDb 0 = a hot master (peaks at 0 dBFS): use it for limiters
OUT = r"D:\Projects\ZoroVSTViewer3\test-runs"
def call(cmd, **a):
    s = socket.create_connection(("127.0.0.1", PORT), timeout=120)
    s.sendall((json.dumps({"cmd": cmd, "args": a}) + "\n").encode()); b = b""
    while not b.endswith(b"\n"): b += s.recv(1 << 22)
    s.close(); r = json.loads(b); return r.get("result"), r.get("error")
p = subprocess.Popen([EXE, PLUGIN, "--control=%d" % PORT], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(120):
    try: call("ping"); break
    except OSError: time.sleep(0.25)
time.sleep(3)
n = 0
while call("parameter", index=n)[1] is None: n += 1
names = {}
for i in range(n): names[call("parameter", index=i)[0]["name"]] = i
base = [call("parameter", index=i)[0]["value"] for i in range(n)]
settings = json.load(open(SETFILE))
res = {"plugin": PLUGIN, "input": {"slice_s": POS, "input_db": INDB}, "runs": []}
try:
    call("tracks", action="select", id=TRACK, play=False); time.sleep(5)
    call("transport", start=True, outputDb=OUTDB, inputDb=INDB, loop=True, seek=POS); call("transport", play=True); time.sleep(2)
    for st in settings:
        for i in range(n): call("parameter", index=i, value=base[i])
        txt = {}
        for k, v in st["set"].items():
            r = call("parameter", index=names[k], value=v)[0]; txt[k] = r["text"]
        call("transport", seek=POS); time.sleep(1.0); call("play", reset=True); time.sleep(5.0)
        rep = call("state")[0]["report"]
        ent = {"label": st["label"], "set": txt, "lufs_in": rep["input"]["lufs_integrated"], "lufs_out": rep["output"]["lufs_integrated"],
               "gain_lu": rep["output"]["lufs_integrated"] - rep["input"]["lufs_integrated"],
               "crest_in": rep["input"]["crest_db"], "crest_out": rep["output"]["crest_db"],
               "crest_change": rep["output"]["crest_db"] - rep["input"]["crest_db"],
               "peak_out": rep["output"]["peak_db"], "tp_out": rep["output"]["true_peak_db"], "latency": rep["timing"]["latency_samples"]}
        res["runs"].append(ent)
        print("%-34s gain %+5.1f LU  crest %+5.1f dB  peak %+5.1f tp %+5.1f   %s" % (ent["label"], ent["gain_lu"], ent["crest_change"], ent["peak_out"], ent["tp_out"], txt))
finally:
    call("transport", play=False, outputDb=-6.0)
    json.dump(res, open(os.path.join(OUT, "ref-%s.json" % TAG), "w"), indent=1)
    call("quit"); p.wait(timeout=60)
