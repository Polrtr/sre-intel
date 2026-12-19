# SRE-INTEL Launcher

`SRE-INTEL.exe` is the graphical launcher of SRE-INTEL. It is a native Win32
application (C++17, MinGW) and uses the project's own runtime.

## Build

The launcher is part of the main CMake project and is built on Windows:

```cmd
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
```

The executable is `build/SRE-INTEL.exe`.

## What it does

- Displays the **SRE-INTEL / EXPERIMENTAL** identity.
- Lets the user select `game_scarlett_master.exe` with a file dialog.
- Provides a load path that initializes the software runtime and prepares the
  title image without claiming that the game has started.
- Provides controlled entry-point execution through the separate CLI process,
  so a title crash does not directly take down the GUI launcher.
- Enables CPU-only mode by default.
- Shows real runtime output and errors; it does not substitute fake success.

## What it does not do

- It does not make GTA VI playable.
- It does not itself produce a real in-game frame.
- It does not guarantee successful title startup.
- It does not create a physical GPU device.

The launcher is a diagnostic front end for an experimental runtime, not a
finished game launcher.
