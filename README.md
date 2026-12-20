# Icarus

**Icarus** is an ultra-lean, real-time **voice-and-vision desktop agent** that sees your screen, drives any Windows application or browser without requiring bespoke app APIs, and **learns your preferences and recurring workflows** over time—all inside strict hardware budgets.

It bridges two ideas into one compact system:
- **Real-time multimodal computer use:** Always-on delta screen capture during active sessions, push-to-talk audio with lightweight local VAD, on-screen `GUIDE` overlays (highlights, pointers, live-stream indicator), and `EXECUTE` GUI control with instant physical mouse/keyboard preemption and a double-`Escape` kill-switch.
- **Self-improving, learnable agency (zero database):** As you interact and correct it, Icarus records durable preferences, task patterns, and reusable skills in bounded plain-text markdown files (`memory/`, capped `<= 5 MB`) plus an in-memory prefix trie—promoting repeated multi-step workflows into fast deterministic shortcuts without SQLite, vector databases, or bloat.

## Hard Engineering Limits
| Constraint | Ceiling | Enforcement |
| :--- | :--- | :--- |
| **Total storage** | `<= 1 GB` | `ci/check_budget.ps1` Gate 1 |
| **Agent runtime RAM** | `<= 100 MB` (driven user apps use normal OS RAM) | Win32 Job Object + `CREATE_BREAKAWAY_FROM_JOB` |
| **Runtime VRAM** | `<= 100 MB` target (`500 MB` emergency ceiling) | Cloud-streamed vision/reasoning + GDI HUD |
| **Database** | **Zero** (no SQLite, FAISS, vector DB) | `ci/check_budget.ps1` Gate 4 + flat `memory/*.md` |
| **Paid tools** | `$0` new spend | Free tiers & existing local toolchains only |
| **Safety** | Fail-closed native C11 kernel | `kernel/safety_gate.c` (unbypassable by LLMs) |

## Domain-Driven Structure
```text
icarus/
├── README.md                    # Overview, limits, & quick start
├── AGENTS.md                    # < 30-line agent contract (Inverse Trust Pyramid)
├── SPEC.md                      # Architecture, Iron Laws, Registry, & Mistake->Rule log
├── TICKETS.md                   # EPIC -> FEATURE -> TASK backlog
├── .github/workflows/ci.yml     # GitHub Actions CI/CD (windows-latest + MSYS2 GCC)
├── ci/check_budget.ps1          # Automated disk, zero-heap, zero-DB, & TDD gate
├── kernel/                      # safety_gate.{h,c} + breakaway launcher.{h,c}
├── perception/                  # 64x64 dirty-rect ST-Ring + QPC monotonic APL ledger
├── hooks_audio/                 # LL keyboard/mouse hooks, PTT, 2xEsc, 32 KB PCM VAD
├── memory/                      # Flat-file learnable preferences & patterns (<= 5 MB)
└── tests/
    ├── safety/test_safety.c
    ├── launcher/test_launcher.c
    ├── perception/test_perception.c
    └── hooks_audio/test_hooks_audio.c
```

## Verify Locally (Windows + MSYS2 UCRT64 GCC)
```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\ci\check_budget.ps1
```

The gate builds `icarus.exe`. Run `.\icarus.exe --demo` to open a controlled
test window and observe real typing through the safety gate and HUD. Moving
the mouse or pressing a key stops the demo. `--live-check` exercises desktop
capture and hooks for up to 10 seconds. `--mic-check` opens the microphone
for five seconds and processes audio locally. These diagnostics do not send
screen or audio data to a provider.

The model-driven session and network transport are still in development.
The headless self-test uses synthetic capture pixels. Use `--self-test` on
an interactive desktop to check actual GDI capture.
