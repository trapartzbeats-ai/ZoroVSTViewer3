# Third-party notices

## YSFX

Zoro VST Viewer uses the YSFX JSFX hosting library and editor components from
Jean Pierre Cimalando, pinned to commit
`8077347ccf4115567aed81400281dca57acbb0cc`:
<https://github.com/jpcima/ysfx>

YSFX is licensed under the Apache License 2.0. The fetched source tree contains
the complete license and notices for its WDL and other bundled components.
YSFX is an independent JSFX implementation and is not REAPER or Cockos code.

The Viewer carries a small compatibility patch at
`patches/ysfx-viewer-compat.patch`, applied to this pinned YSFX revision during
CMake configure. It makes standalone transport handling null-safe, raises the
slider capacity to 256, preserves the existing low-64 C API functions while
adding 4-word internal masks, provides an optional auxiliary sidechain bus,
and displays source slider names. The patch remains subject to the Apache 2.0
license above. JSFX files exceeding 256 sliders, requiring more than one
sidechain bus, or depending on host-specific REAPER APIs may differ from REAPER.
