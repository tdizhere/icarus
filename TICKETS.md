# TICKETS.md — Skydive-OS Backlog (`EPC -> FTR -> TKT`)

> Aligned with [SPEC.md](SPEC.md) locked 2026-12-20. SpecForge-compatible fields so any skill invoked by the user can execute immediately.
> Hard invariants on **every** ticket: **`<= 1 GB` disk**, **`<= 100 MB` agent RAM**, **`<= 100 MB` VRAM target** (`500 MB` emergency max), **zero database**, **`$0` paid tools**, **minimal files**, **runnable proof artifact required**.

## Current development checkpoint

- `icarus.exe --demo` passed on the Windows desktop using an Icarus-owned editor, GDI capture, HUD and real gated input. It is a fixed local demonstration.
- Native memory, risk routing, bounded recovery and semantic observation modules have passing unit tests. Native free-form dictation feeds the interactive screenshot-to-action session.
- Generated WAV dictation passed. The microphone opened without recognizing speech; live microphone recognition still needs a spoken task. A separate PowerShell phrase demonstration passed with real gated typing.
- Provider smoke tests returned 503, 404, and 429. A 429 now pauses requests until the next UTC day. A complete live provider-driven GUI task remains unverified.
- The interactive voice-to-GUI fixture passed with a generated WAV, local test planner, and real gated input in an Icarus-owned editor. CI compiles the fixture without running it on headless workers.
- WASAPI capture builds. Microphone hardware testing requires an interactive `--mic-check`.
- The C/Rust ABI header compiles. Rust compilation and C-to-Rust linking remain unverified until the GNU toolchain is available.
- CI includes native request-budget checks and 17 headless application stages. Headless capture uses synthetic pixels.

---

## `EPC-001` — Native Safety Kernel & Resource Enforcer (C11)
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `FTR-001` | `EPC-001` | Fail-closed safety gate + 100 MB Job Object | foundation | kernel | std | high | 1/5 | `done` | `62/62 [PASS]` @ `fa248fd`, `35 KB` exe, `5.81 MB` RAM |
| `TKT-001` | `FTR-001` | Contract header `safety_gate.h` | foundation | kernel | std | high | 1/5 | `done` | Committed @ `62b849b` |
| `TKT-002` | `FTR-001` | Zero-heap `safety_gate.c` (`oc-impl-01`) | foundation | kernel | std | high | 1/5 | `done` | `-Wall -Wextra -Werror` exit `0`, 0 heap calls |
| `TKT-003` | `FTR-001` | 12-group adversarial `test_safety.c` (`oc-test-01`) | foundation | kernel | std | med | 1/5 | `done` | `62/62 [PASS]`, `0 [FAIL]` (`ee93500`, `fa248fd`) |
| `TKT-004` | `FTR-001` | Add `JOB_OBJECT_LIMIT_BREAKAWAY_OK` + safe child-app launcher (`CREATE_BREAKAWAY_FROM_JOB`) so Chrome/Camera escape the 100 MB cap | foundation | kernel | std | high | 2/5 | `done` | `64/64 [PASS]`, `43.5 KB` exe, `5.77–6.23 MB` RAM, `parent_in_job=1`, `child_in_job=0` |
| `TKT-005` | `FTR-001` | Add automated budget gate script (`<= 1 GB` disk, zero `sqlite`/`faiss`/`malloc` check in C core, line-count guard on `AGENTS.md`) | foundation | ci | trivial | low | 1/5 | `done` | `check_budget.ps1` exit `0`, negative test exit `1`, `403.86 KB` disk |
| `TKT-006` | `FTR-001` | Optional allowlist config parser hook (draft-and-pause default + future sandbox-folder Recycle-Bin opt-in) | feature | kernel | std | high | 1/5 | `done` | `96/96 [PASS]`, `0` heap, `0` DB (`kernel/allowlist.*`) |

## `EPC-002` — Zero-Copy Perception, Audio & HUD Body (C11 / Win32)
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `FTR-010` | `EPC-002` | `ST-Ring` screen capture + `APL` QPC ledger | foundation | capture | hard | med | 2/5 | `done` | `69/69 [PASS]`, `17.88 MB` RSS, `4.02 MB` static, `0.698 us` APL |
| `TKT-011` | `FTR-010` | Implement fixed-cap 64×64 dirty-rect `ST-Ring` (DXGI Desktop Duplication w/ GDI fallback, MPO/occlusion markers, drop-oldest) | foundation | capture | hard | med | 2/5 | `done` | Included in `69/69 [PASS]` (`perception.{h,c}`) |
| `TKT-012` | `FTR-010` | Implement QPC-only monotonic `APL` ring `(qpc_tick, frame_seq, intent_id, epoch)` | foundation | kernel | std | med | 2/5 | `done` | Strict monotonic check fixed (R-09), `0.698 us` lookup |
| `TKT-013` | `EPC-002` | Low-level `WH_KEYBOARD_LL`/`WH_MOUSE_LL` hook thread (`Ctrl+Space` PTT, physical override preemption, 2×`Esc` kill-switch) | foundation | hooks | hard | high | 1/5 | `done` | Included in `62/62 [PASS]` (`hooks_audio.{h,c}`, `5.85 MB` RAM) |
| `TKT-014` | `EPC-002` | WASAPI mic ring buffer (1 s PCM) + `< 1 MB` energy/ZCR VAD | foundation | audio | std | med | 1/5 | `done` | `32,200 B` static (`31.45 KB`), `62/62 [PASS]` (`test_hooks_audio.exe`) |
| `TKT-015` | `EPC-002` | Layered click-through GDI `GUIDE` HUD overlay (bounding boxes, step callouts, red-dot live-stream indicator, `0 MB` VRAM) | feature | hud | std | low | 2/5 | `done` | `hud/hud.*` verified via `ci/check_budget.ps1` (`476 B` state, `7.31 MB` RSS) |
| `TKT-016` | `EPC-002` | Hybrid action actuator: Win32/CLI fast-launch + UIA tree lookup + `SendInput` cursor/Unicode paste fallback | foundation | actuator | hard | high | 1/5 | `done` | `78/78 [PASS]`, `6.05 MB` RAM (`actuator/actuator.*`, fail-closed) |

## `EPC-003` — Memory-Safe Rust Network, Parser & Router Layer
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `TKT-021` | `EPC-003` | Install Rust `gnu` toolchain globally *outside* 1 GB repo (reuse MSYS2 linker — avoid 4 GB MSVC build tools) & wire C↔Rust ABI smoke test | foundation | build | std | med | 0/5 | `open` | Stripped Rust lib `<= 5 MB` inside repo, total repo disk `<< 1 GB`, C calls Rust fn cleanly |
| `TKT-022` | `EPC-003` | Multi-backend `$0` router crate (cloud free tiers `groq`/`openrouter`, OpenCode CLI `deepseek-v4.1-flash-free`/`nemotron-3.5-super-vl-free`, optional `claude`/`codex` CLIs, automatic fallback) | foundation | net | hard | med | 0/5 | `open` | Mock + 1 live free-tier ping returns strict JSON within timeout; no paid fallback allowed |
| `TKT-023` | `EPC-003` | Always-on session streaming client (dirty-rect delta tiles + audio chunks over persistent socket; untrusted-payload sanitizer + strict schema validation) | foundation | net | hard | high | 0/5 | `open` | Fuzz/malformed JSON tests fail closed; RAM stays `< 30 MB` across 100 frame deltas |
| `TKT-024` | `EPC-003` | Zero-DB flat-file Hermes-style memory module (`memory/prefs.md`, `memory/patterns.md`, capped `<= 5 MB`, bounded in-memory `SkillTrie` — **zero SQLite/FAISS**) | feature | memory | std | low | 0/5 | `open` | Read/write/prune tests verify hard 5 MB cap, preference recall, zero DB deps |

## `EPC-004` — Situational Reasoning Loop & Semantic Recovery
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `TKT-031` | `EPC-004` | Confidence × Risk situational router (execute clear/low-risk, HUD preview or 1-line question when vague, confirm `RED`-lane; no rigid always-ask/never-ask rule) | feature | brain | hard | med | 0/5 | `open` | Unit table covers high/low confidence × Green/Yellow/Red actions |
| `TKT-032` | `EPC-004` | Semantic frame-diff world-state validator (detects deleted/disappeared targets, shifted UI, expired login → immediate re-login flow, CAPTCHA → human `GUIDE` pause; never bypasses CAPTCHAs) | foundation | brain | hard | high | 0/5 | `open` | Replay tests: frame-1 file gone at frame-10 stops hunting; expired login routes to login flow; CAPTCHA pauses in `GUIDE` |
| `TKT-033` | `EPC-004` | Bounded retry controller (max 3 attempts / 15 s per step, alternate visual path, then `GUIDE` takeover overlay) | foundation | brain | std | med | 0/5 | `open` | Deterministic timeout/3-retry test transitions cleanly to `GUIDE` |

## `EPC-005` — v1 End-to-End Acceptance Demos & Budget Audit
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `TKT-041` | `EPC-005` | **v1 Demo A:** Voice command → open YouTube in browser (pure GUI/hybrid launch, zero YouTube API) → search → play | feature | e2e | hard | med | 0/5 | `open` | Recorded log + frame proof; Skydive-OS RSS `<= 100 MB`, VRAM `<= 100 MB`, disk `<= 1 GB` |
| `TKT-042` | `EPC-005` | **v1 Demo B:** Voice command → open Windows Camera → record → stop recording → confirm file saved | feature | e2e | std | med | 0/5 | `open` | Recorded log + saved file proof; instant override & 2×`Esc` verified live |
| `TKT-043` | `EPC-005` | **v1 Audit Gate:** Full RAM/VRAM/disk measurement, 0-DB check, 0-paid-tool check, `@poteto` verification artifacts, mistake→rule graduation | foundation | audit | std | high | 0/5 | `open` | All gates green → v1 sign-off |

## `EPC-006` — v2 Deferred (Signature Autonomous Creator Flow)
| ID | Parent | Title | Tier | Category | Diff | Risk | Attempts | Status | Done Proof |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| `TKT-051` | `EPC-006` | Autonomous "edit this video" planner + executor (transcript silence/retake cuts, hybrid GUI or lean `ffmpeg` if within 1 GB disk, situational preview) | feature | v2 | hard | med | 0/5 | `backlog` | Produces trimmed output + edit plan summary from Camera recording |
| `TKT-052` | `EPC-006` | Browser YouTube Studio draft uploader (title/desc/thumbnail filled; **pauses at `RED`-lane Publish button for `intent_id` confirm**) | feature | v2 | hard | high | 0/5 | `backlog` | Draft staged without auto-publishing unless explicitly confirmed |
| `TKT-053` | `EPC-006` | Optional `<= 500 MB` emergency VRAM local model probe (ONLY if cloud latency blocks product after v1 works) | feature | v2 | hard | med | 0/5 | `backlog` | Benchmarked vs free cloud STT within 500 MB ceiling |
