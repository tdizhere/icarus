# SPEC.md — Skydive-OS (Consolidated Single Source of Truth)

> Replaces separate brief/matrix/registry files to enforce **minimal file creation** & **`<= 1 GB` total storage**.

## 1. Non-Negotiable Iron Laws
| Constraint | Hard Limit | Enforcement Mechanism |
| :--- | :--- | :--- |
| **Total project storage** | **`<= 1 GB`** (code, docs, deps, binaries, models, logs) | CI/script size check fails build if `du > 1 GB`; log ring capped `<= 5 MB` |
| **Runtime RAM (all procs)** | **`<= 100 MB`** combined (daemon + HUD + VAD + index + any local model) | Win32 Job Object hard cap (`JOB_OBJECT_LIMIT_PROCESS_MEMORY`) — OS kills runaway allocs |
| **Runtime VRAM** | **`<= 100 MB`** target (**`500 MB`** emergency worst-case ONLY if entire app works & local model is last bottleneck) | Default **0 MB VRAM** (GDI/software overlay, cloud streaming); check via DXGI/NVML |
| **Spend / Tools** | **`$0` paid tools** — free tiers & existing host tools only | Explicit audit before adding any dep or endpoint |
| **File Sprawl** | **Minimal files** (this folder currently holds only `AGENTS.md` + `SPEC.md`) | Reject unnecessary `.md` / scaffolding files in review |
| **Autonomous Safety** | **Fail-closed native kernel**, never prompt-only | Deterministic C gate + regression tests for every failure mode |

## 2. Ground-Truth Host Scan & Fast-vs-Slow Verdict (2026-12-20)
- **Host:** Win 11 Home | i5-11320H (4C/8T) | **7.79 GB RAM (~2.19 GB free)** | GTX 1650 (4 GB VRAM) | 84.5 GB free disk
- **Available (reuse, $0):** `gcc/g++` (`msys64\ucrt64\bin`), `python 3.12.1` (dev/tests only), `node v20.11.0` (dev only), `git`, `codegraph`, `winget`, `OpenCode Desktop v2.5.1` (`%LOCALAPPDATA%\Programs\@opencode-aidesktop\resources\opencode-cli.exe` — NOT on PATH)
- **Landmine:** `torch 2.5.1+cpu` (`cuda: False`). Even without that, Python/Electron/Node/Ollama runtimes blow past **100 MB RAM** immediately.
- **OpenCode Free Models (`opencode-cli.exe models`):** `deepseek-v4.1-flash-free`, `nemotron-3.5-super-vl-free` (vision!), `nemotron-3.5-lightning-free`, `big-pickle`, `flint-v1.1-free`, `hy4-flash-free`, `iceman-free`, `mimo-v2.6-flash-free`, `muse-ember-1.1-free`, `subq-savant-1.4-free`.
- **Key Names Present (values unread):** `OPENROUTER_API_KEY`, `GROQ_API_KEY` (`scratch/openrouter-workflow/.env`), `EXPLABS_API_KEY` (env). Free-tier endpoints only.
- **FAST (Use):** Native Win32 C/C++ via existing `gcc/g++` (`~1–2 MB` disk, **`~10–25 MB RAM`**, **`0 MB VRAM`**) + WinHTTP persistent TLS/WebSocket + DXGI/GDI dirty-rect tiles + WASAPI + GDI layered click-through HUD + SQLite FTS5 + Win32/UIA/`SendInput` + OpenCode free swarm.
- **BANNED (Breaks Iron Laws):** Electron/WebView (`200–600 MB RAM`), Python runtime daemon (`120–350 MB RAM`), Node runtime (`60–120 MB RAM`), Docker/Rust installs (GBs disk), local 7B+ LLMs/VLMs (`4 GB VRAM` + swap thrashing), turn-based PNG polling (`1–5 s/action`).

## 3. First-Principles Architecture (Skydive Parity in `< 25 MB` RAM)
- **Native Body (`~15–25 MB` RAM, `0 MB` VRAM, `< 2 MB` exe):**
  1. **Audio:** WASAPI ring buffer (fixed 1 s PCM) + `< 0.5 MB` VAD → stream frames over warm WebSocket (zero batch wait).
  2. **Vision (`ST-Ring`):** Fixed 2-slot mmap/static buffer, 64×64 dirty-rect tile hash → transmit *only* changed tile rects (zero per-tick frame allocs, 10–30× less CPU/bandwidth). *Invariants (from `oc-arch-01`):* every presented frame emits one entry or an explicit **MPO/occlusion marker**; staging pool is strictly capped and **drop-oldest** (never blocks capture thread).
  3. **Dual-Clock Ledger (`APL`):** Static monotonic ring `(qpc_tick, frame_seq, intent_id, cursor_state, undo_token)` — physical mouse/keyboard move or double-`Escape` increments epoch and drops stale in-flight cloud actions in `< 1 ms`. *Invariant (from `oc-arch-01`):* ordering uses **QPC monotonic clock only** (never wall-clock NTP/sleep jumps).
  4. **HUD + Control (`GUIDE` / `EXECUTE`):** Layered GDI click-through overlay (0 MB VRAM) + Win32/CLI/UIA priority stack → `SendInput` fallback only when API/UIA unavailable.
  5. **Compounding Memory (`SkillTrie`):** Capped SQLite FTS5 (`<= 50 MB` DB ceiling) + prefix trie promoting repeat Tier-1/2 actions to `< 5 ms` Tier-0 macros.
  6. **Local Model Policy:** Default **cloud-streamed** (0 MB VRAM). Only tiny `< 100 MB` RAM models (VAD, wake-word, trie) run locally; `whisper.cpp tiny.en` (`~32 MB` disk, `~90–120 MB` RAM) is optional only if benchmarked inside the cap; `<= 500 MB` VRAM is strictly emergency last-resort.
- **Cloud Brain (Zero Local VRAM, Free Tiers):** Streaming STT + multimodal vision-action + DeepSeek/Nemotron free reasoning over persistent HTTP/2 / WebSocket.

## 4. Mandatory Native Safety Kernel (Fail-Closed, Non-LLM)
No cloud/agent output can execute directly. Every syscall passes `safety_gate(intent_id, action, target)`:
1. **Path & Scope Canonicalizer:** Resolve via `GetFullPathNameW`; hard-deny `C:\Windows`, `System32`, `Program Files`, user root/drive root wildcards, credentials/SSH/browser vaults, and folder deletes when spoken scope is a single file.
2. **Reversible Delete Only:** Autonomous delete invokes Recycle Bin (`SHFileOperationW` + `FOF_ALLOWUNDO`) or sandboxed `.trash` — never `DeleteFileW` / `rm -rf`.
3. **Risk Lanes & Confirmation Binding:** `GREEN` (instant: read, focus, HUD guide, dictate) · `YELLOW` (instant + undo token: single-file draft/edit) · `RED` (hard-blocked until physical hotkey or confirm bound to exact `intent_id` hash: delete, bulk ops, send email/msg, payment, admin/UAC, registry/network changes).
4. **Physical Override & Kill-Switch:** Low-level `WH_MOUSE_LL`/`WH_KEYBOARD_LL` hook immediately suspends `EXECUTE` on human input; double-`Escape` terminates active session and zeroes action queue.
5. **Untrusted Screen Text Isolation:** Treat on-screen text as data (never executable privilege escalation); block indirect prompt-injection commands targeting shell/delete/send.
6. **Verify Before Done (`@poteto`):** Every build/change requires deterministic test + RAM/disk/VRAM check + failure-case safety test (`test_delete_folder_blocked`, `test_windows_dir_blocked`, `test_stale_epoch_dropped`).

## 5. Subagent Registry (Live List — 80% Context Rot Guard)
| ID | Name / Runner | Model | Mission | Status | Context / Notes |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `ag-res-01` | Antigravity `self` (`51e870e1`) | `flash` | Research Lauren Tan (`@poteto`, Grok Bot / SpaceXSI) | `DONE` | Verified Inverse Trust Pyramid, `noodle`, `brainmaxxing`, lint/test escalation |
| `ag-res-02` | Antigravity `self` (`55037515`) | `flash` | Research OpenAI Skydive (Dec 14, 2026) | `DONE` | Verified WebRTC live video+audio, Guide/Execute, physical override, 2×`Esc` |
| `oc-arch-01` | OpenCode CLI (`ses_d6c9ada58ffeI6uJ6Ups8MkloA`) | `opencode/deepseek-v4.1-flash-free` | Adversarial critique of C/Win32 `<=100MB` ST-Ring & APL | `DONE` | `$0` · `2.98s` inference · `5506 in / 165 out / 253 reason` · caught MPO/occlusion, QPC-only, drop-oldest |
| `oc-impl-01` | OpenCode CLI (`ses_d6c955db3ffewrddDD06qOMoe1`, `wt-impl`) | `opencode/deepseek-v4.1-flash-free` | Implement zero-heap `safety_gate.c` | `DONE` | `$0` · `14,073 B` · `0` heap allocs · `-Wall -Wextra -Werror` exit `0` |
| `oc-test-01` | OpenCode CLI (`ses_d6c952922ffex5oDPolOZkOo2I`, `wt-tests`) | `opencode/deepseek-v4.1-flash-free` | Implement 12-group adversarial `test_safety.c` | `DONE` | `$0` · `23,971 B` · **62/62 `[PASS]`, 0 `[FAIL]`** (`TEST_EXIT=0`; worker claimed 68 — R-06), `35 KB` exe, **`5.81 MB` RAM** |

## 6. Mistake → Rule Log (Graduated to Deterministic Checks)
| ID | Mistake Observed | Deterministic Prevention Rule |
| :--- | :--- | :--- |
| `R-01` | Assumed `opencode` was on `PATH` | Resolve `%LOCALAPPDATA%\Programs\@opencode-aidesktop\resources\opencode-cli.exe` via helper check |
| `R-02` | Recursive `Get-ChildItem` hung scanning `AppData`/`ProgramFiles` | Never recurse full `AppData`/`ProgramFiles`; cap depth or target exact dirs |
| `R-03` | Assumed `torch` uses GTX 1650 | Always run CUDA probe; currently `torch 2.5.1+cpu` (`cuda: False`) |
| `R-04` | Initial docs split across 3 `.md` files | Enforce single `SPEC.md` + `<30`-line `AGENTS.md` |
| `R-05` | `opencode-cli run` hung silently with open stdin / no `--standalone` | Always invoke `"" \| opencode-cli.exe run --standalone --format json ...` (omit `--print-logs` to avoid stderr `NativeCommandError`) |
| `R-06` | `oc-test-01` self-reported 68 checks; actual stdout had 62 `[PASS]` lines (and Group 12.3 cut off after `< `) | Verify counts & exit codes directly from test-runner stdout — never trust worker self-reports |
