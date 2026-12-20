# SPEC.md — Skydive-OS (Locked Post-`/grill-me` Single Source of Truth)

## Current product direction

OpenAI Skydive is the interaction baseline. Hermes informs local preferences and
reusable procedures. The locked architecture below includes planned capabilities.
The current Windows prototype has a native control panel, one-shot local dictation, a screenshot planner,
guide/execute modes, a pointer HUD, interrupt hooks and bounded free-model requests.
Direct app requests for Chrome, Edge, Spotify, Calculator, Notepad and Paint use
verified local launch or activation without a model or pointer movement.
Direct click requests use Windows UI Automation to locate a unique visible control
in the foreground window, recheck it before input, and review unfamiliar actions.

Release priorities are live voice and steering, continuous screen updates, reliable
multi-step execution with verified outcomes, and selective approval for sensitive
actions. The current planner supports four steps and conservatively asks for
unverified actions. Continuous streaming and general autonomous navigation remain
unfinished. Measure end-to-end task success and latency before expanding memory.

## 1. Non-Negotiable Iron Laws
| Constraint | Hard Limit | Enforcement |
| :--- | :--- | :--- |
| **Total project storage** | **`<= 1 GB`** (code, docs, deps, binaries, logs, memory, models) | Build-time size gate; logs `<= 5 MB`; flat memory `<= 5 MB` |
| **Runtime RAM** | **`<= 100 MB`** across **Skydive-OS agent processes ONLY** (driven user apps like Chrome/Camera/games use normal OS RAM) | Win32 Job Object (`JOB_OBJECT_LIMIT_PROCESS_MEMORY`) + `BREAKAWAY_OK` so launched user apps never inherit the cap |
| **Runtime VRAM** | **`<= 100 MB` target** (**`500 MB` emergency worst-case** *only* if whole app works & tiny local model is last bottleneck) | Default near `0 MB` (cloud streaming + GDI HUD) keeps full headroom; DXGI/NVML probe verifies ceiling |
| **No Database** | **ZERO SQLite / FAISS / vector DB / external DB services** | Bounded flat markdown/text memory files (Hermes/`brainmaxxing`-style) + fixed in-memory `SkillTrie` |
| **Spend & File Sprawl** | **`$0` new paid tools**, minimal files, reuse OSS first | Free tiers / installed CLIs only (`opencode`, `groq`, `openrouter`, etc.) |
| **Autonomous Safety** | Fail-closed native kernel, never prompt-only | C11 `safety_gate()` + 62/62 verified adversarial checks (`fa248fd`) |

## 2. Locked `/grill-me` Product & Architecture Decisions (2026-12-20)
| # | Branch | Locked Decision |
| :--- | :--- | :--- |
| 1 | **RAM Boundary** | `<= 100 MB` caps **Skydive-OS agent processes only**; driven apps (Chrome, Camera, editors, games) use normal Windows RAM (`CREATE_BREAKAWAY_FROM_JOB`) |
| 2 | **v1 Definition of Done** | Live voice → screen vision → `GUIDE` overlay + `EXECUTE` GUI on **any app** (e.g., YouTube browser search & play) **+** Camera record/stop proof (auto-edit + YouTube draft upload = **v2**) |
| 3 | **Execution Purity** | **Hybrid generality:** zero bespoke SaaS APIs/MCPs; pure GUI always works, allowing fast local Win32/CLI shortcuts (launch apps, `ffmpeg` in v2) when faster & safer |
| 4 | **Irreversible Autonomy** | Draft-and-pause by default (`RED`-lane `intent_id` confirm) **+** future user-toggled per-app allowlist for trusted low-stakes actions (e.g., sandbox Recycle-Bin delete) |
| 5 | **Cloud & Streaming** | **Always-on continuous stream during open app sessions** (dirty-rect `ST-Ring` tiles save bandwidth/quota; visible live indicator; 2×`Esc` cuts instantly) |
| 6 | **Language Split** | **Hybrid from day one:** zero-heap **C11** (Win32 hooks, Job Object, `safety_gate`, capture, HUD, `SendInput`) + **Rust** (`gnu` target globally *outside* 1 GB repo, stripped lib inside) for untrusted HTTP/WS/JSON/protocol parsing |
| 7 | **Voice Input (v1)** | Push-to-talk / toggle hotkey (`Ctrl+Space`) + `< 1 MB` local VAD + free-tier streaming STT |
| 8 | **Situational Reasoning** | Dynamic **confidence × risk** routing (no fixed rule): execute when clear/safe, quick HUD preview or 1-line question when ambiguous, try→recover/ask when surprised; persist preferences in flat markdown memory |
| 9 | **Semantic Recovery** | Frame-diff **world-state validator** (detect deleted files, shifted UI, expired login/CAPTCHA — e.g., re-login instead of asking *why* it expired; never bypass CAPTCHAs); max **3 retries / 15 s**, then pause in `GUIDE` mode |
| 10 | **Compute / Release Routing** | Any available zero-new-spend backend: cloud free tiers, local tiny ops, and CLI tools (`opencode`, `claude`, `codex` when installed) |

## 3. Ground-Truth Host Facts (Scanned 2026-12-20)
- **Host:** Win 11 Home | i5-11320H (4C/8T) | **7.79 GB RAM (~2.19 GB free)** | GTX 1650 (4 GB VRAM) | 84.5 GB free disk
- **Available ($0):** `gcc/g++ 15.2.0` (`msys64\ucrt64\bin`), `python 3.12.1`, `node v20.11.0`, `git`, `codegraph`, `winget`, `opencode-cli.exe v2.5.1` (`%LOCALAPPDATA%\Programs\@opencode-aidesktop\resources\opencode-cli.exe`, NOT on PATH; 10 free models incl. `deepseek-v4.1-flash-free` & `nemotron-3.5-super-vl-free`). Key *names* present (values unread): `OPENROUTER_API_KEY`, `GROQ_API_KEY`, `EXPLABS_API_KEY`.
- **Landmines:** `torch 2.5.1+cpu` (`cuda: False`); `rustc`/`cargo`, `ollama`, `ffmpeg`, `codex`, `claude`, `gemini`, `dxcam` not installed on PATH.

## 4. Core Architecture & `@poteto` Laws
- **Native Body (C11, `< 2 MB` exe, `~10–30 MB` RAM, `<= 100 MB` VRAM):** `safety_gate` (done, `5.81 MB` test RSS) + `ST-Ring` (64×64 dirty-rect tiles, MPO/occlusion markers, drop-oldest) + `APL` (QPC-only monotonic epoch ledger) + WASAPI + `< 1 MB` VAD + GDI click-through `GUIDE` HUD + Win32/UIA/`SendInput` + `WH_MOUSE_LL`/`WH_KEYBOARD_LL` preemption & 2×`Esc` kill-switch.
- **Parser/Net Layer (Rust `cdylib`/staticlib, `<= 5 MB` stripped):** HTTP/2 + WebSocket streaming client, JSON/schema validator, untrusted-payload sanitizer, and flat-file Hermes-style memory parser (`memory/*.md`, capped `<= 5 MB`, **no database**).
- **`@poteto` Laws:** Inverse Trust Pyramid (types/compiler/tests > prose); mistake → deterministic rule; proof artifacts required; isolated `--worktree` workers; rotate/summarize at **80% context**.

## 5. Subagent Registry (Live — 80% Context-Rot Tracked)
| ID | Runner | Model | Mission | Status | Proof / Cost |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `codex-voice-01` | Codex subagents | inherited | Fixture, session binding, quota audit, CI/docs | `DONE` | Interactive fixture passed with local planner; CI green |
| `oc-voice-review` | OpenCode worktrees | DeepSeek Flash / Nemotron VL free | Session and quota review | `STOPPED` | Both returned free-limit 429; no paid fallback |
| `ag-res-01` | Antigravity `self` | `flash` | Research Lauren Tan (`@poteto`, Grok Bot / SpaceXSI) | `DONE` | Verified Inverse Trust Pyramid, `noodle`, `brainmaxxing` |
| `ag-res-02` | Antigravity `self` | `flash` | Research OpenAI Skydive (Dec 14, 2026) | `DONE` | Verified WebRTC stream, Guide/Execute, override, 2×`Esc` |
| `oc-arch-01` | OpenCode (`ses_d6c9ada58ffeI6uJ6Ups8MkloA`) | `opencode/deepseek-v4.1-flash-free` | Critique `ST-Ring` & `APL` | `DONE` | `$0` · `2.98s` · caught MPO/occlusion, QPC-only, drop-oldest |
| `oc-impl-01` | OpenCode (`ses_d6c955db3ffewrddDD06qOMoe1`, `wt-impl`) | `opencode/deepseek-v4.1-flash-free` | Implement zero-heap `safety_gate.c` | `DONE` | `$0` · `14,073 B` · `0` heap · `-Werror` exit `0` |
| `oc-test-01` | OpenCode (`ses_d6c952922ffex5oDPolOZkOo2I`, `wt-tests`) | `opencode/deepseek-v4.1-flash-free` | Implement 12-group `test_safety.c` | `DONE` | `$0` · **62/62 `[PASS]`** (`TEST_EXIT=0`; claimed 68, R-06) · `35 KB` exe · **`5.81 MB` RAM** |
| `sw-budget-ci` | Swarm `budget-ci` | `gemini-helium-xhigh` | `check_budget.ps1` (`TKT-005`) | `DONE` | Gates 1–6 PASS, negative test exit `1`, `403.86 KB` disk |
| `sw-breakaway` | Swarm `kernel-breakaway` | `gemini-helium-xhigh` | `launcher.{h,c}` + `test_launcher.c` (`TKT-004`) | `DONE` | **64/64 `[PASS]`**, `43.5 KB` exe, `5.77–6.23 MB` RAM, child escapes Job |
| `sw-perception` | Swarm `st-ring-apl` | `gemini-helium-xhigh` | `perception.{h,c}` + `test_perception.c` (`TKT-011/012`) | `DONE` | **69/69 `[PASS]`**, `43.0 KB` exe, `17.88 MB` RSS, `0.698 us` APL lookup |
| `sw-hooks` | Swarm `hooks-audio` | `gemini-helium-xhigh` | `hooks_audio.{h,c}` + `test_hooks_audio.c` (`TKT-013/014`) | `DONE` | **62/62 `[PASS]`**, `39.0 KB` exe, `5.85 MB` RAM, `31.45 KB` static |
| `sw-github` | Swarm `github-setup` | `gemini-helium-xhigh` | `.github/workflows/ci.yml` + `gh` check | `DONE` | `ci.yml` written; `gh` CLI missing (needs user install/login) |
| `sw-verifier` | Swarm `verifier` | `gemini-helium-xhigh` | Independent `-Werror` audit & stdout proof | `DONE` | Caught 2 real bugs (#13), re-verified **257/257 `[PASS]`** (#16) |
| `oc-orch-01` | OpenCode (`ses_d6c5799a0ffeHE7TPv3Nnsjfz1`) | `opencode/deepseek-v4.1-flash-free` | Wave 2 orchestration & model-map plan | `DONE` | `$0` · ordered `TKT-006 → TKT-015 → TKT-016 → MAIN-LOOP` |
| `oc-allowlist-01` | OpenCode (`ses_d6c52a8ebffeVqNf4psZiN3Ugj`, `wt-allowlist`) | `opencode/deepseek-v4.1-flash-free` | `kernel/allowlist.{h,c}` + tests (`TKT-006`) | `DONE` | `$0` · **96/96 `[PASS]`**, `0` heap, `0` DB |
| `oc-hud-01` | OpenCode (`ses_d6c526ff0ffeI2zEG4ZIyMiCd0`, `wt-hud`) | `opencode/nemotron-3.5-super-vl-free` | `hud/hud.{h,c}` (`TKT-015`) | `KILLED` | Stalled >5m28s; killed & replaced (R-10) |
| `oc-hud-02` | OpenCode (`ses_d6c4afcdefferr52l7bAQavB84`, `wt-hud2`) | `opencode/deepseek-v4.1-flash-free` | `hud/hud.{h,c}` + tests (`TKT-015`) | `DONE` | `$0` · `476 B` state, `7.31 MB` RSS, click-through GDI |
| `oc-actuator-01` | OpenCode (`ses_d6c521b6fffeJnVfY9k2fNfGp2`, `wt-actuator`) | `opencode/deepseek-v4.1-flash-free` | `actuator/actuator.{h,c}` + tests (`TKT-016`) | `DONE` | `$0` · **78/78 `[PASS]`**, `6.05 MB` RAM, fail-closed gate |

## 6. Mistake → Rule Log
| ID | Mistake | Deterministic Rule |
| :--- | :--- | :--- |
| `R-01` | Assumed `opencode` on `PATH` | Resolve `%LOCALAPPDATA%\Programs\@opencode-aidesktop\resources\opencode-cli.exe` |
| `R-02` | Recursive `AppData`/`ProgramFiles` scan hung | Target exact dirs or cap depth |
| `R-03` | Assumed `torch` uses GTX 1650 | Probe CUDA; `torch 2.5.1+cpu` is CPU-only |
| `R-04` | Split docs into 3 `.md` files | Keep minimal files (`AGENTS.md`, `SPEC.md`, `TICKETS.md`) |
| `R-05` | `opencode-cli run` hung silently | Always run `"" \| opencode-cli.exe run --standalone --format json` (no `--print-logs`) |
| `R-06` | Trusted worker's "68 checks" over runner stdout (62) | Parse counts/exit codes directly from executed binary stdout |
| `R-07` | Proposed SQLite/FAISS before `/grill-me` | **Banned.** Enforce zero-DB check in `check_budget.ps1` |
| `R-08` | Detached child inherited parent stdout pipe (`launcher.c` 5.9/5.11) | Use `DETACHED_PROCESS` + `STARTF_USESTDHANDLES` NULL; regression-tested |
| `R-09` | `apl_invalidate_epoch` allowed `new_epoch == current_epoch` (5.14) | Enforce strict `new_epoch <= current_epoch` reject; regression-tested |
| `R-10` | `nemotron-3.5-super-vl-free` stalled >5m on pure C11 generation | Route pure C11 code-gen to `deepseek-v4.1-flash-free`; kill stalled workers promptly |
