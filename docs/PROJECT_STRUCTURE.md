# Repository structure

The source tree is intentionally separated from investigation notes and
historical copies.

```text
.
├── .github/                 GitHub issue / pull-request templates
├── archive/                 Dated snapshots and superseded documents
├── development/
│   └── handoffs/            Chronological AI-team handoff logs
├── docs/                    Current project documentation
├── include/sre/             Project headers
├── launcher/                Win32 GUI launcher
├── src/                     Runtime, HLE, loader, and renderer sources
├── tests/                   CTest regression programs
├── CMakeLists.txt           Build and test definitions
├── CONTRIBUTING.md          Development and test conventions
├── LICENSE                  Project license
├── README.md                User-facing overview and quick start
└── THIRD_PARTY_NOTICES.txt  Third-party attribution
```

## Canonical versus historical files

- Build and edit the canonical implementation under `src/`, `include/`,
  `tests/`, and `launcher/`.
- Use `docs/STATUS.md` for the latest concise project-state summary.
- Handoff logs under `development/handoffs/` preserve collaboration history;
  they may contain outdated task descriptions.
- Files under `archive/` are dated references and backups. They are not
  compiled or included by CMake.
