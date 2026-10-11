import json, os, socket, sys, time

PORT = 47615
BASE = r"D:\Projects\ZoroVSTViewer\audit-run"
AUDIO = r"D:\Programs\Image-Line\FL Studio\Projects\exskimo 3\Southern Girls\Southern Girls_3.mp3"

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

def main():
    lib = call("library_list", openDrawer=False)
    rows = lib["rows"]
    print(f"{len(rows)} plugins")
    results = []
    for i, row in enumerate(rows):
        name = row["name"]
        outdir = os.path.join(BASE, f"{i+1:02d}_" + "".join(c if c.isalnum() or c in " -_" else "_" for c in name))
        os.makedirs(outdir, exist_ok=True)
        try:
            call("open_plugin", plugin=row["path"])
            time.sleep(1.0)
            call("tab", index=4)  # Audit tab
            call("play", source="file", file=AUDIO, inputDb=-12, outputDb=-6, reset=True, running=True)
            time.sleep(8.0)
            st = call("state")
            call("play", running=False)
            call("save_report", dir=outdir)
            findings = st.get("findings", [])
            verdict = "FAIL" if any(f.get("level") == "FAIL" for f in findings) else ("WARN" if any(f.get("level") == "WARN" for f in findings) else "PASS")
            results.append({"name": name, "verdict": verdict, "findings": len(findings), "outdir": outdir})
            print(f"[{i+1}/{len(rows)}] {name}: {verdict} ({len(findings)} findings)")
        except Exception as e:
            results.append({"name": name, "verdict": "ERROR", "error": str(e), "outdir": outdir})
            print(f"[{i+1}/{len(rows)}] {name}: ERROR {e}")
    with open(os.path.join(BASE, "summary.json"), "w") as f:
        json.dump(results, f, indent=1)
    print("SUMMARY:", json.dumps({r["name"]: r["verdict"] for r in results}, indent=1))

if __name__ == "__main__":
    main()
