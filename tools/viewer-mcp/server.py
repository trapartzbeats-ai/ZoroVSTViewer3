#!/usr/bin/env python3
"""Zoro VST Viewer MCP adapter (stdio, no dependencies).

Start the viewer with  --control  (default port 47615), then register this server in
your Claude desktop MCP settings. Env: ZORO_VIEWER_PORT overrides the port.
"""
import json, os, socket, sys

PORT = int(os.environ.get("ZORO_VIEWER_PORT", "47615"))

def viewer(cmd, **args):
    try:
        s = socket.create_connection(("127.0.0.1", PORT), timeout=40)
    except OSError as e:
        raise RuntimeError(f"Viewer control port {PORT} not reachable ({e}). Start the viewer with --control.")
    with s:
        s.sendall((json.dumps({"cmd": cmd, "args": args}) + "\n").encode())
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = s.recv(1 << 16)
            if not chunk: break
            buf += chunk
    r = json.loads(buf.decode() or "{}")
    if not r.get("ok"): raise RuntimeError(r.get("error", "viewer error"))
    return r.get("result")

def obj(props, req=()):
    return {"type": "object", "properties": props, "required": list(req)}

S, N, B = {"type": "string"}, {"type": "number"}, {"type": "boolean"}
TOOLS = {
 "viewer_ping":        ("Check the viewer is running; returns version and loaded plugin.", obj({}), lambda a: viewer("ping")),
 "viewer_library":     ("List/search plugins in the drawer. Optional search text (tokens match name/folder/vendor).", obj({"search": S, "limit": N, "openDrawer": B}), lambda a: viewer("library_list", **a)),
 "viewer_add_folder":  ("Add a folder of VST3s to the library and scan it.", obj({"path": S}, ["path"]), lambda a: viewer("library_add_folder", **a)),
 "viewer_open_plugin": ("Load a plugin by name, partial name or full .vst3 path.", obj({"plugin": S}, ["plugin"]), lambda a: viewer("open_plugin", **a)),
 "viewer_play":        ("Configure and start/stop playback. source: signal|file|live|silence; signal: sine|sweep|pink|white|impulse|drums|mixed; freq Hz; inputDb/outputDb; sidechain/midi/bypass booleans; file path; reset stats; running true/false.",
                        obj({"source": S, "signal": S, "freq": N, "inputDb": N, "outputDb": N, "sidechain": B, "midi": B, "bypass": B, "file": S, "reset": B, "running": B}),
                        lambda a: viewer("play", **a)),
 "viewer_state":       ("Live analysis report: levels, LUFS, true peak, spectrum summary, findings (PASS/WARN/FAIL).", obj({}), lambda a: viewer("state")),
 "viewer_tab":         ("Show a tab: 0 Info,1 Parameters,2 Diagnose,3 State,4 Audit,5 Play.", obj({"index": N}, ["index"]), lambda a: viewer("tab", **a)),
 "viewer_dock":        ("Open/close the bottom analyzer dock.", obj({"open": B}, ["open"]), lambda a: viewer("dock", **a)),
 "viewer_drawer":      ("Open/close the plugin drawer.", obj({"open": B}, ["open"]), lambda a: viewer("drawer", **a)),
 "viewer_save_report": ("Write playback-report.json + analysis PNG to a folder on the viewer's machine.", obj({"dir": S}), lambda a: viewer("save_report", **a)),
}

def screenshot(a):
    r = viewer("screenshot", **({"path": a["path"]} if a.get("path") else {}))
    meta = {k: r[k] for k in ("width", "height", "path") if r.get(k)}
    return [{"type": "image", "data": r["png_base64"], "mimeType": "image/png"}, {"type": "text", "text": json.dumps(meta)}]
TOOLS["viewer_screenshot"] = ("Screenshot the viewer window (includes the plugin editor). Optional path also saves the PNG on the viewer's machine.", obj({"path": S}), screenshot)

def reply(i, result=None, error=None):
    m = {"jsonrpc": "2.0", "id": i}
    m["error" if error else "result"] = error or result
    sys.stdout.write(json.dumps(m) + "\n"); sys.stdout.flush()

def main():
    for line in sys.stdin:
        line = line.strip()
        if not line: continue
        try: m = json.loads(line)
        except ValueError: continue
        method, i = m.get("method"), m.get("id")
        if method == "initialize":
            reply(i, {"protocolVersion": m.get("params", {}).get("protocolVersion", "2024-11-05"),
                      "capabilities": {"tools": {}}, "serverInfo": {"name": "zoro-viewer", "version": "1.0.0"}})
        elif method == "tools/list":
            reply(i, {"tools": [{"name": n, "description": d, "inputSchema": s} for n, (d, s, _) in TOOLS.items()]})
        elif method == "tools/call":
            p = m.get("params", {}); name = p.get("name")
            if name not in TOOLS: reply(i, error={"code": -32602, "message": f"unknown tool {name}"}); continue
            try:
                out = TOOLS[name][2](p.get("arguments") or {})
                content = out if isinstance(out, list) else [{"type": "text", "text": json.dumps(out, indent=1)}]
                reply(i, {"content": content})
            except Exception as e:
                reply(i, {"content": [{"type": "text", "text": str(e)}], "isError": True})
        elif method == "ping": reply(i, {})
        # notifications (no id) are ignored

if __name__ == "__main__":
    main()
