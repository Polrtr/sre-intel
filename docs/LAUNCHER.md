# SRE-INTEL Launcher

`SRE-INTEL.exe` is the graphical launcher of SRE-INTEL. It is a native Win32
application (C++17, MinGW) with a dark, minimal interface, and it drives the
real SRE-INTEL runtime -- never an external `larp.exe`.

## Build

The launcher is part of the main CMake project (Windows only):

```powershell
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

The executable is `build/SRE-INTEL.exe`.

## What it does

- Shows **SRE-INTEL** and its status **EXPERIMENTAL**.
- Lets you pick `game_scarlett_master.exe` with a file dialog.
- Offers two run modes in one Start button:
  - **Load mode** (default): calls the runtime in-process -- initialises the
    CPU-only software device, loads and prepares the title PE, prints the real
    statistics (sections, relocations, IAT binding) and shuts down. The entry
    point is **not** executed in this mode.
  - **Execute entry point** (checkbox): spawns the SRE-INTEL CLI
    (`sre-intel-cli.exe --execute-entry ...`) so a crash in the title cannot
    take the launcher down, and streams its real output into the log pane.
- CPU-only is selectable (on by default): no physical GPU adapter is ever
  created.
- Errors and exit codes from the runtime are shown verbatim; the launcher
  never pretends the game started when the runtime fails.

## What it does not do

- It does not render a game frame by itself.
- It does not hide runtime failures or substitute test frames.
- It does not use a physical GPU.

## Configuration files

None. Arguments are passed to the runtime; logs are shown in the window and
the runtime's diagnostic files (`sre-alloc-events.log`,
`sre-memory-guard.log`, `sre-crash-heaps.log`, `sre-heap-creators.log`) are
written to the working directory when the corresponding instrumentation runs.
