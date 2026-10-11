"""Read a third-party plugin's factory presets when it ships them as readable files (Blue Cat's Audio plugins do:
<VST3 folder>\\<plugin> data\\Presets\\Factory Presets\\**\\*.preset, XML with `inputParams p0..pN`).

    python tools/dump_params.py <plugin.vst3> <out.json> [count]      # parameter names in host order (pN = parameter N)
    python tools/read_factory_presets.py <Presets folder> <names.json> [--grep text]

Prints one row per preset with the value of every parameter whose name matches --grep (default: all that differ
from the plugin's default preset). The point is to learn what REAL presets for a use case look like (ratio, attack,
release, makeup...) before writing your own - never guess.
Blue Cat's Dynamics 4 notes: "Up" = the region ABOVE the threshold (p17 threshold, p18 knee, ratio = 1 / p19),
"Down" = below it (expander / gate). Makeup p28, auto-gain p29, dry/wet p30, limiter p31.
Other makers (iZotope, FabFilter...) keep presets in proprietary stores: measure them live with ref_sweep.py instead."""
import glob, json, os, re, sys

def parse(path):
    s = open(path, encoding="utf-8", errors="ignore").read()
    m = re.search(r"<inputParams count=\"\d+\"([^/]*)/>", s)
    return {int(k[1:]): float(v) for k, v in re.findall(r'(p\d+)="([^"]+)"', m.group(1))} if m else {}

if __name__ == "__main__":
    root, names_file = sys.argv[1], sys.argv[2]
    grep = sys.argv[sys.argv.index("--grep") + 1].lower() if "--grep" in sys.argv else None
    names = {i: n for i, n, *_ in json.load(open(names_file))}
    rows = [(os.path.basename(os.path.dirname(f)), os.path.splitext(os.path.basename(f))[0], parse(f)) for f in sorted(glob.glob(os.path.join(root, "**", "*.preset"), recursive=True))]
    default = next((p for c, n, p in rows if n.lower() in ("default", "init")), {})
    keys = sorted({i for c, n, p in rows for i, v in p.items() if (grep and grep in names.get(i, "").lower()) or (not grep and v != default.get(i))})
    print("%-10s %-36s " % ("folder", "preset") + " ".join("%-10s" % names.get(i, "p%d" % i)[:10] for i in keys))
    for c, n, p in rows:
        print("%-10s %-36s " % (c[:10], n[:36]) + " ".join("%-10.2f" % p.get(i, 0.0) for i in keys))
