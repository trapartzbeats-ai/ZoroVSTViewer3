"""List a plugin's parameters (host order) with their current text, through the viewer's control port.
    python tools/dump_params.py <plugin.vst3> <out.json> [count]"""
import json, socket, subprocess, sys, time
EXE = r"D:\Projects\ZoroVSTViewer3\build\ZoroVSTViewer3_artefacts\Release\Zoro VST Viewer 3.exe"
PORT = 47661
def call(cmd, **a):
    s = socket.create_connection(("127.0.0.1", PORT), timeout=60)
    s.sendall((json.dumps({"cmd": cmd, "args": a}) + "\n").encode()); b = b""
    while not b.endswith(b"\n"): b += s.recv(1 << 22)
    s.close(); r = json.loads(b); return r.get("result"), r.get("error")
plugin, out = sys.argv[1], sys.argv[2]; limit = int(sys.argv[3]) if len(sys.argv) > 3 else 10000
p = subprocess.Popen([EXE, plugin, "--control=%d" % PORT], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
for _ in range(160):
    try: call("ping"); break
    except OSError: time.sleep(0.25)
time.sleep(3)
rows = []
for i in range(limit):
    r, e = call("parameter", index=i)
    if e: break
    rows.append((i, r["name"], r["text"]))
json.dump(rows, open(out, "w"), indent=0)
for r in rows: print(r)
call("quit"); p.wait(timeout=60)
