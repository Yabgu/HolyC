# Session Handoff — Standalone HolyC

**Origin:** Extracted from `c:\work\TempleOS\HolyC` (fork `Yabgu/TempleOS`, branch `develop`) into standalone repo `c:\work\HolyC` (`main` branch, uncommitted initial files).

## Decisions Agreed With User
- **Spelling:** **HolyC** and **HolyShell** (one `l`).
- **License:** **The Unlicense** (`UNLICENSE`).
- **Workflow:** Antigravity handles high-level architecture/coordination only (no direct code edits); all implementation is delegated to `codewhale -C c:\work\HolyC exec --model deepseek-flash --auto`.
- **Bootstrap Language:** C99 for Stage 0 (`hcc` already exists and works), then self-host in HolyC (Stage 1 -> Stage 2).
- **Stage 1 Strategy:** Clean, portable self-hosting HolyC compiler written in HolyC (using `c:\work\TempleOS\Compiler\*.HC` only as read-only language reference).
- **Must-Keep Features:**
  - x86-64 **JIT** (Windows + Linux)
  - Embeddable **interpreter library**
  - **HolyShell** (interactive REPL/shell)

## Current State (Verified)
- `c:\work\HolyC` initialized with `git init -b main` (no commits yet).
- Copied: `hcc/`, `spike/`, `docs/`, `README.md`, `.gitignore`.
- Added: `UNLICENSE`, `AGENTS.md`, `docs/SESSION_HANDOFF.md`.
- Build: `pwsh -File c:\work\HolyC\hcc\build.ps1` -> **exit 0** (`hcc.exe` built with MSVC).
- Tests: `pwsh -File c:\work\HolyC\hcc\run_tests.ps1` -> **34 passed, 0 failed**.
  - Note: The 35th check in `run_tests.ps1` (`..\..\Compiler\CMisc.HC`) is currently skipped because `Compiler/` is not in `c:\work\HolyC`.

## Next Milestones (Ready to Execute via `codewhale`)
1. **Repo & Cross-Platform Build:** Fix the skipped `CMisc.HC` lex test (use an in-repo fixture), add `CMakeLists.txt` for Windows + Linux (MSVC/Clang/GCC), and make the initial git commit.
2. **Modularize `libholyc` + `HolyShell`:** Split `hcc/hcc.c` into `hcrt`, `hc_jit`, `hc_interp`, `hc_front`, `hcc` CLI, and `holyshell` REPL.
3. **Linux SysV ABI Support:** Verify/complete Linux x86-64 JIT ABI (`rdi, rsi, rdx, rcx` + `mmap`) and CMake build.
4. **Stage 0 Language Features:** Add pointers, arrays, `class`/`struct`, `switch`, and preprocessor (`#include`, `#define`, `#ifdef`).
5. **Stage 1 & Stage 2 Self-Hosting:** Write the HolyC compiler in HolyC, compile it with Stage 0, and verify Stage 1 compiles itself.
