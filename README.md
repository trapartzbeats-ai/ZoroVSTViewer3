# Zoro VST Viewer 3

Version 3 of the Zoro VST Viewer. It lives in its own folder, builds its own executable
(`build/ZoroVSTViewer3_artefacts/Release/Zoro VST Viewer 3.exe`) and keeps its data in
`%APPDATA%\ZoroVSTViewer3`, so Zoro VST Viewer 2.5 (`D:\Projects\ZoroVSTViewer`) is untouched and
both can run side by side. On first launch v3 copies the 2.5 plugin library and previews.

## What is new in 3.0 (phase 1: engine)

**One audio engine for the whole session.** v2.5 built a new engine and audio device for every
plugin, so loading another plugin threw the song away. v3 has one engine that owns the device,
the source, the chain and the output stage; opening another plugin only swaps what is inside the
chain, so the song keeps playing.

**Test tracks.** A song is decoded into memory once (resampled to the device rate with a windowed
sinc), with a waveform overview, integrated loudness and true peak. `Save as test track` copies it
into `%APPDATA%\ZoroVSTViewer3\TestTracks`, so it never has to be loaded again. The track, position,
loop, source and levels are restored on the next launch. Loop points crossfade; play / pause fade.
`Normalize to -18 LUFS` plays every track at the same loudness.

**Chain graph (node system engine).** Plugins run inside a `juce::AudioProcessorGraph` (automatic
delay compensation; parallel paths are summed). Each node wraps its plugin with a crash / NaN /
blow-up guard, a latency-aligned crossfaded bypass, wet/dry, gain, mute, CPU and peak meters, and an
RMT Node core (LUFS / true peak, trim, mono, and the optional RMT link so the node appears in an RMT
Master). Chains save and load as `.zchain` JSON (plugins and their state). The canvas UI comes in
phase 2; the control port drives it now (`chain` command).

**Output stage.** A/B against the dry signal delayed by the chain latency (crossfaded), optional
loudness match for that A/B, monitor modes (stereo / mono / side / L / R / swap), and a 0 dBFS
monitor safety limiter (meters and reports are taken before it). Audio device settings are saved.

**Plugin library.** Vendor, version and VST3 sub-categories come from each bundle's
`moduleinfo.json` (no plugin load). Favourites, tags and open counts are saved. Previews: no disk
checks while painting, decoding on worker threads, a small JPEG card per preview for fast loading,
and two captures at a time. Search uses cached text.

**Presets (Preset Builder back end).** User presets per plugin (`.zpreset`: full state + parameter
snapshot + name, tags, notes, rating), morph between two presets, randomize around the current sound
with locked parameters, and VST3 `.vstpreset` export / import.

**Fixes.** Captures no longer move the mouse to the corner of the screen (v2.5 called
`SetCursorPos(0, 0)` before every screenshot and in every background preview capture); preview
capture windows never take focus; the window grows to fit a larger plugin opened from the drawer;
the spectrum advances in one place (it used to scroll faster with more views open); the analysis
ring no longer overflows after ~12 hours; the spectrogram scroll is a single memmove; the recorder
tap is thread-safe; the device dialog no longer starts and stops audio; legacy tools (test tone,
audits, runtime proof) borrow the plugin from the live chain instead of processing it from two
threads.

**Control port additions** (`--control[=port]`): `transport`, `tracks`, `chain`, `presets`, `quit`.

Build: `cmake -S . -B build -G "Visual Studio 17 2022" -A x64 -DCMAKE_BUILD_TYPE=Release`, then
`cmake --build build --config Release --target ZoroVSTViewer3`. The RMT Node core is taken from
`D:\Projects\OurPlugins\Shared` when present (`-DZORO_VIEWER_RMT=OFF` builds without it).

## What is new in 3.0 (phase 2: new UI)

The window is now a shell with four sections (Ctrl+1..4) around the kept library drawer:

- **STUDIO** - the plugin editor with every v2.5 tab (Info, Parameters, Diagnose, State, Audit, Play).
- **CHAIN** - the node canvas. INPUT (test track / signal + its sidechain feed), plugin nodes, OUTPUT.
  Drag output to input to wire (the lower input on a node is its sidechain); drop plugins from the
  drawer onto a node (replace) or empty space (append); double-click a node to open it in the Studio.
  Nodes show a live meter, latency, CPU and loudness, with bypass / mute / listen / RMT link buttons;
  right-click for load / replace, wet-dry, mono, add series or parallel, remove. SERIES, PARALLEL,
  ARRANGE, SAVE / LOAD (.zchain in %APPDATA%\ZoroVSTViewer3\chains) and RESET on the toolbar.
- **GRID** - every plugin as a preview card: search, filter (favourites, recently opened, effects,
  instruments, JSFX, your own plugins), vendor, sort, card size; click to open, star to favourite,
  right-click to add to the chain.
- **PRESETS** - the Preset Builder for the focused plugin: your presets + factory programs, save new /
  update / delete, .vstpreset export / import, name / tags / author / notes / rating, A/B snapshots,
  morph A to B, randomize (respecting locked parameters), undoable history, and a parameter list where
  you lock, drag or reset each parameter and see what changed against A.

The top bar has the sections, live chips (LUFS-S, peak, CPU, chain latency) and audio power / device.
The transport bar has play / pause / rewind / loop, the source, the test-track picker (save, remove),
a waveform (click to seek, shift-drag to set a loop region, drag its edges, double-click to clear, drop a
file on it), A/B, MATCH, NORM, monitor mode, output level and meters. Space plays / pauses.

New palette and vector icons. A crash writes a stack trace to %APPDATA%\ZoroVSTViewer3\crash-logs.

## What is new in 3.0 (phase 3: Blind Shootout and Plugin DNA)

**SHOOTOUT (Ctrl+5).** Add 2-4 contenders - the Studio plugin with its current settings, one of its
presets or factory programs, or any plugin from the library - and press START. Every contender plays
the test track at the same time (the chain is bypassed meanwhile and the top bar shows SHOOTOUT LIVE),
time-aligned to the slowest one and, with "Match loudness", trimmed to the input's loudness, so the
louder plugin cannot win by being louder. Pads A-D (keys 1-4) switch with a 15 ms crossfade, DRY (key 0)
is the untouched signal. "Blind" shuffles the letters and hides the names; rate each letter with stars,
then REVEAL. ABX: NEW TRIAL hides A or B behind X (key x); answer "X is A / X is B"; the binomial p-value
says how likely your score is from guessing (p < 0.05 = you really hear a difference). SAVE RESULT keeps
ratings and the ABX score in %APPDATA%\ZoroVSTViewer3\shootouts (double-click a history row to open it).

**DNA (Ctrl+6).** ANALYSE STUDIO PLUGIN measures a copy of the focused plugin with its current settings,
ANALYSE FROM LIBRARY any plugin at its defaults - on a background thread, on their own instance, so
playback never changes. Measured at 48 kHz: frequency response (1/6-octave stepped sines at -18 dBFS,
whole-cycle Goertzel), static dynamics (1 kHz, -60..0 dBFS: threshold and ratio), harmonics H2-H10 at
-12 dBFS (THD, even vs odd), impulse latency (measured vs reported) and tail, stereo width from a mono
source and L-to-R crosstalk, noise floor and CPU. The card turns that into traits ("Compresses ~2:1 above
-21 dBFS", "THD 0.26% (odd-order, edgy)", "2.3 s tail", "Reports 0 smp latency but measures 4"...).
Ctrl-click saved DNA to overlay up to four; SIMILAR ranks all saved DNA against the one shown; PNG
exports the card. DNA lives in %APPDATA%\ZoroVSTViewer3\dna.

Control port: `shootout` (add / start / select / stop) and `dna` (run / similar / overlay / export).

---

The rest of this file is the v2.5 documentation; it still applies to v3.

## Zoro VST Viewer 2.5 documentation

A Windows JUCE host for loading VST3 plugins, inspecting parameters and state,
running a basic signal diagnosis, and capturing visual proof from the live
plugin editor.

The Viewer also opens `.jsfx` source files directly using the pinned YSFX JSFX
runtime. Pass the source path as the first argument or add it in the library
drawer. The Viewer compatibility patch supports up to 256 slider slots and
exposes declared controls with their source names. It also maps a stereo main
input plus an optional mono or stereo auxiliary sidechain bus. Files requiring
more than 256 sliders, additional audio buses, or host-specific REAPER APIs may
behave differently. See `THIRD_PARTY_NOTICES.md` for attribution and patch notes.

For a headless load and audio check, use `--no-window --diagnose`; add
`--json-report=<path>` to save parameter and diagnosis results. `--play-render=<dir>`
runs an offline test signal through the effect and records audio analysis. An
offline render is not a real-time CPU or DAW compatibility pass. The Dynamics
Ultimate v7.4.0 Viewer test report is saved at
`D:\Projects\OurPlugins\output\pdf\Dynamics-Ultimate-v7.4.0-Viewer-Full-Test-Report.pdf`.

## Build

Requirements: Visual Studio 2022 Build Tools, CMake 3.24+, and JUCE. The JUCE
path defaults to `C:/Users/User/Code/JUCE` and can be overridden with
`-DJUCE_PATH=<path>`.

```powershell
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --target ZoroVSTViewer
```

The executable is written to
`build/ZoroVSTViewer_artefacts/Release/Zoro VST Viewer.exe`.

## Workshop

Launch without arguments to open the plugin library. `SCAN FOLDER` discovers
VST3 file and directory bundles on a worker thread. `ADD PLUGIN` registers one
bundle. The library is stored under the current user's application-data folder.

## CLI and visual proof

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' `
  'C:\Program Files\Common Files\VST3\Example.vst3' `
  '--screenshot=D:\proof\example.png'
```

Snapshot output contains only the loaded plugin editor canvas. A sibling
`example.png.proof.json` records the VST3 path, dimensions, capture method,
timestamp, viewer version, and whether visual-content validation passed. Blank
captures fail and return a nonzero exit code. Native or GPU-backed Windows
editors use a real host-window capture fallback when JUCE's component render is
blank.

Runtime proof captures `default`, `bypass-on`, and `preview-signal` states:

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' `
  'C:\Program Files\Common Files\VST3\Example.vst3' `
  '--no-window' '--runtime-proof=D:\proof-run'
```

Visual proof necessarily creates a visible, automatically controlled host
window; it closes when capture finishes. Reports are written beneath
`D:\proof-run\reports\runtimeproof`.

## QA Studio full audit

The full audit combines plugin/viewer SHA-256 identity, parameter metadata,
duplicate-name/ID checks, state round-trip drift, DSP torture signals, bypass
level matching, preset/parameter slamming, the Hermes
`zoro-vst-layout-combo-pack` containment and spacing audit, runtime screenshots,
a state-difference image, scorecard, certification files, and an HTML gallery.
Version 2.1 also adds a 20-combination sample-rate/block-size matrix, channel
layout probes, impulse latency verification, responsive capability reporting,
host discovery, severity filters, fix packets, regression comparisons, and
persistent per-plugin history.

Version 2.2 upgrades the combo-pack proof to a complete five-layer box audit.
The overlay renders gray full containers, blue containers, pink sub-containers,
green module containers, and yellow components inside the white canvas. Its
JSON sidecar records every layer's color, box count, and provenance. Native VST
editors that do not expose semantic container roles remain honestly marked for
manual review instead of receiving an inferred structural PASS.

Version 2.3 adds named JSON layout contracts, per-layer gallery isolation,
box and violation labels, overlap/overflow/parent/grid/gap validation, geometry
regression overlays, persistent per-plugin contracts, and actual responsive
size probes. A declared contract can earn semantic PASS or FAIL; an automatic
baseline remains `MANUAL_STANDARD_REQUIRED` until it is reviewed and declared.

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' `
  'C:\Program Files\Common Files\VST3\Example.vst3' `
  '--isolated-audit=D:\proof\example-audit' `
  '--layout-contract=D:\contracts\Example.layout.json'
```

Contracts use absolute plugin-canvas coordinates and five named inner levels:
`full_container`, `container`, `sub_container`, `module_container`, and
`component`. Every box declares `id`, `parent`, `x`, `y`, `width`, and `height`;
layout parents may also declare `orientation` and `expected_gap`. The included
[`contracts/CymaticsVoxity.layout.json`](contracts/CymaticsVoxity.layout.json)
is a complete six-section example with 31 named components.

## Visual contract editor

Version 2.4 adds an interactive five-layer contract editor. Open a loaded
plugin's Audit tab and choose `OPEN BOX CONTRACT EDITOR`, or launch it directly:

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' `
  'C:\Program Files\Common Files\VST3\Example.vst3' '--box-editor'
```

The editor displays a live plugin snapshot beneath the contract. Click the
smallest box under the pointer, drag to move it, or drag its lower-right handle
to resize. Geometry snaps to the 2px grid. The inspector edits box IDs, levels,
parents, and exact coordinates; renaming a parent updates its children.

Layer toggles isolate full containers, containers, sub-containers, modules, and
components. `ADD CHILD` follows hierarchy order, `DELETE TREE` removes a box and
its descendants, and `SUGGEST CONTROLS` analyzes visual activity inside the
selected module to propose component lanes. Suggestions remain drafts until
reviewed.

`SAVE DRAFT` writes `layout-contract.draft.json`. `APPROVE & SAVE` is disabled
while structural errors exist, writes the stable `layout-contract.json`, and
creates a timestamped copy under `contract-versions`. Every save also records
`box-editor-proof.png` and its proof JSON in the plugin's persistent log folder.
`REVERT` restores the contract as it was when the editor opened.

For automated UI evidence:

```powershell
ZoroVSTViewer.exe Example.vst3 --box-editor-proof=D:\proof\box-editor.png
ZoroVSTViewer.exe --layout-contract=Example.layout.json `
  --render-contract-editor=D:\proof\synthetic-editor.png
```

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' `
  'C:\Program Files\Common Files\VST3\Example.vst3' `
  '--isolated-audit=D:\proof\example-audit'
```

`--isolated-audit` runs the plugin audit in a child process so a crashing or
hung plugin cannot take down the parent audit controller. Exit code `2` means
the audit found a failing gate; `3` means a required standard could only be
reviewed manually. Worker crash/timeout evidence is written to
`reports/isolation.json`.

## Persistent plugin logs

Every completed full audit is copied to:

```text
%APPDATA%/ZoroVSTViewer/plugin-logs/<stable-plugin-key>/runs/<timestamp>/
```

Each plugin directory contains `audit-log.jsonl`, `latest_summary.json`, and an
interactive `history.html`. The dashboard's `OPEN PLUGIN HISTORY` button opens
that history directly. The default retention is 20 runs. Create an empty
`.pinned` file inside a run directory to exempt that run from automatic cleanup.
Binary hashes remain recorded per run, so history survives plugin upgrades or
path changes while still detecting the exact binary that was tested.

When a VST3 bundle exposes multiple processors, select one with
`--description-index=<n>`; the full description inventory and selected index are
saved in `identity.json`.

For all options, run `Zoro VST Viewer.exe --help`.

## Test and package

```powershell
ctest --test-dir build -C Release --output-on-failure
cpack --config build/CPackConfig.cmake -C Release
```

`tests/verify_cli.ps1` performs the real-plugin report, state, invalid-path, and
visual-proof checks. A pinned-JUCE Windows CI workflow builds, tests, packages,
and uploads the ZIP artifact.

## Playback, analysis and recording (v2.5)

The **Play** tab hosts the plugin on a real audio device. Sources: built-in test
signals (sine, log sweep, pink, white, impulse train, drum loop, mixed), audio
files (WAV/AIFF/FLAC/MP3/OGG with loop and rewind), live input, and a MIDI
keyboard / device input / MIDI arpeggio for instruments. Input and output level
trims, a host-bypass A/B switch and a sidechain feed are included. Output is
protected by a safety mute (non-finite samples or above +12 dBFS).

`OPEN ANALYZER` shows input vs output: L/R meters, peak, true peak, RMS, crest,
LUFS momentary/short/integrated (BS.1770-4), correlation, DC, clip and NaN counters,
plugin CPU and latency, spectrum, spectrogram, scope and an in-vs-out transfer curve.
`Save report` writes `playback-report.json` (every stat, 1/3-octave spectrum, transfer
curve and automated findings) and `playback-analysis.png`.

Headless, device-free render for automation:

```powershell
& '.\build\ZoroVSTViewer_artefacts\Release\Zoro VST Viewer.exe' 'C:\...\Example.vst3' `
  --no-window --play-render=D:\proof\play --play-signal=drums --play-seconds=10 --play-input-db=-12
```

Exit code is 1 if a `FAIL` finding is raised (NaN/Inf, silent output, exception, +12 dBFS).

`RECORD VIDEO` captures only the chosen window (viewer, plugin editor, or analyzer)
plus the plugin's output audio to MP4 using the Tempo stack (`tempo-capture --region`
piped into `tempo-encode --stream`). Binaries are found via `TEMPO_DIR`, then
`D:\Projects\Tempo\target\release`. Recordings go to `Documents\Zoro VST Viewer\recordings`.
Keep the window in place while recording (the region is fixed at start).

### v2.5 UI redesign

The whole viewer uses a dark pro-audio theme (`Source/Theme.h`). A header bar shows the
plugin identity with live CPU / peak / LUFS-S / audio-state chips and an `ANALYZER` toggle that
docks the analyzer under the plugin editor (the window grows to fit; `POP OUT` opens it in its own
window). The analyzer adds loudness range (LRA), peak-to-loudness ratio (PLR), stereo side ratio,
a vectorscope and tonal balance (low/mid/high) next to the meters, spectrum, spectrogram, scope and
transfer curve, and switches to a compact layout when docked. The Info tab lists identity, buses,
MIDI, a parameter breakdown, latency and format; the Parameters tab has a filter box.

Headless UI proof: `--no-window --ui-snapshot=<png> [--ui-tab=0..5] [--ui-no-dock]
--play-signal=drums --play-seconds=8` renders the whole viewer after an offline playback run.

### Plugin library drawer (v2.5)

A collapsible drawer on the left (`LIBRARY` button in the header, or Ctrl+P) lists every known VST3.
Type in the search box to filter by name, vendor or folder (Up/Down + Enter load the highlighted plugin),
or pick one folder in the filter dropdown. Under `SOURCE FOLDERS` you choose where plugins come from:
`+ Folder` adds and scans a folder, `Find VST3 folders` adds the standard install locations, `+ Plugin`
adds a single file, the checkbox disables a folder without forgetting it, `x` removes it (and its plugins),
and `Rescan` refreshes every enabled folder on a background thread. The list is stored in
`%APPDATA%\ZoroVSTViewer\library.json`. Loading a plugin from the drawer swaps it into the same window.
Launching with a plugin path also opens inside this shell (drawer collapsed); scripted modes
(`--screenshot`, `--runtime-proof`, `--box-editor`, `--exit-after`) keep the plain window.

## Plugin previews (v2.5)
The library drawer shows a UI thumbnail of each plugin's editor. Thumbnails are captured in the background by a child
process (`ZoroVSTViewer <plugin> --thumbnail=<png> --preview-signal`, window kept off-screen) and cached in
`%APPDATA%\ZoroVSTViewer\thumbs`. Hover a row for a larger preview; right-click for Regenerate / Show in folder;
toggle "Auto-capture previews" in the drawer. Failed captures are remembered (.failed) until you regenerate.
