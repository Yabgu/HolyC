# HolyC Project Instructions (`AGENTS.md`)

## Working Rules
- **Orchestrator role:** When working in Antigravity, act strictly as the **high-level architect, planner, reviewer, and verifier**. Do **not** directly edit source code files yourself.
- **Code delegation:** Delegate all code, build-script, and test edits to `codewhale` using `deepseek-flash`:
  ```powershell
  codewhale -C c:\work\HolyC exec --model deepseek-flash --auto "<clear task prompt>"
  ```
- **License:** Keep everything under **The Unlicense** (`UNLICENSE`, public domain). Never add restrictive licenses.
- **Separation:** Keep this repo (`c:\work\HolyC`) 100% independent of TempleOS (`c:\work\TempleOS`). TempleOS `Compiler/*.HC` may be read as a language/semantics reference, never depended on at build or runtime.

## Core Goals
1. **Cross-platform:** Build and run cleanly on both **Windows** (x64 ABI) and **Linux** (SysV x64 ABI), using CMake (`CMakeLists.txt`).
2. **JIT + Interpreter Library (`libholyc`):**
   - Keep the **x86-64 JIT** (executable arena + native emitter).
   - Keep the **interpreter** as a reusable C library alongside the JIT (`hcrt`, `hc_jit`, `hc_interp`, `hc_front`).
   - Differential testing: `run` (JIT) and `interp` (interpreter) must agree on all supported programs.
3. **HolyShell (`holyshell`):** Interactive REPL and script runner built on `libholyc` (supporting both JIT and interpreter modes).
4. **Self-Hosting Bootstrap:**
   - **Stage 0 (C99):** Extend `hcc` / `libholyc` with the HolyC features required to write a compiler (pointers, arrays, `class`/`struct`/`union`, `switch`, preprocessor `#include`/`#define`/`#ifdef`, file/memory builtins).
   - **Stage 1 (HolyC):** Write a clean, portable self-hosting HolyC compiler in HolyC (`.HC`), compiled/JIT'd by Stage 0.
   - **Stage 2 (Self-host):** Stage 1 compiles itself (`Stage 1 -> Stage 2 -> Stage 3` fixed-point verification). From then on, **HolyC compiles HolyC**.

## Verification
- Windows baseline:
  - `pwsh -File hcc\build.ps1`
  - `pwsh -File hcc\run_tests.ps1`
- Never claim tests pass unless run after the final edit.
