# Contributing to SRE-INTEL

SRE-INTEL is an experimental compatibility and software-rendering research
project. Changes should keep its failure reporting honest and preserve the
distinction between a tested subsystem and a working game.

## Before changing code

1. Read [README.md](README.md) and [docs/STATUS.md](docs/STATUS.md).
2. Keep changes focused. Avoid mixing loader, HLE, renderer, and documentation
   changes in one patch unless they are coupled.
3. Do not copy proprietary game executables, archives, textures, or other game
   assets into the repository.
4. Do not mark an unsupported API as successful just to advance startup.
   Return a documented error or an explicit unsupported result.

## Build and test

On the maintained Windows/MinGW configuration:

```cmd
cmake -S . -B build -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build -C Release --output-on-failure
```

Add or update a regression test for behavior changes. Include the exact build
and test commands and their actual output in the change description. Never
report a test as passing unless it was run.

## Debugging and handoffs

- Keep current, concise project state in `docs/STATUS.md`.
- Put chronological collaborator/AI handoff notes in
  `development/handoffs/`.
- Put superseded backups and one-off investigation artifacts in
  `archive/`, with a date and a short explanation.
- The canonical implementation remains in `src/`, `include/`, `tests/`,
  and `launcher/`; do not build from archived copies.

## Pull requests

Explain the problem, the implementation, tests executed, and any known
limitations. Screenshots or logs must be genuine outputs and must not expose
private paths, credentials, or unrelated personal information.
