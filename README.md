# Icarus

**Icarus** is a Windows desktop-agent prototype combining screen-guided input with bounded, local preference memory.

The native core includes screen capture, input hooks, a HUD, a safety gate, audio diagnostics, and flat-file memory. The interactive model session captures individual screenshots and requests one action at a time. Continuous streaming, general voice transcription, and automatic learning from sessions remain unfinished.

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

## Voice demonstration

```powershell
# Say “type hello Icarus” or “type good morning Icarus” when prompted.
powershell -NoProfile -ExecutionPolicy Bypass -File .\demo\voice.ps1
# Local, synthesized speech through the recognizer for a repeatable proof.
powershell -NoProfile -ExecutionPolicy Bypass -File .\demo\voice.ps1 -Synthetic
```

The Windows desktop speech recognizer maps two phrases to fixed text in an Icarus-owned editor. The native gate handles the actual typing. The PowerShell harness uses the installed English recognizer and is a demonstration path. Audio stays local. The synthetic proof passed on the development machine. Microphone capture opened, but the live recognition attempt and speaker loopback did not recognize a command.

## Model session

```powershell
# Set OPENROUTER_API_KEY in the environment before launching.
.\icarus.exe --vision-smoke
.\icarus.exe --session "Describe the next step to open Calculator"
.\icarus.exe --session-execute "Open Calculator"
.\icarus.exe --remember preferred_browser Edge
.\icarus.exe --recall preferred_browser
```

The session asks for consent before sending desktop screenshots and task text to OpenRouter. Execute mode requests approval for each proposed input and checks the foreground window and screen again. It stops on physical input or a failed check. The configured model is free-tier only. A provider key is required, and the live provider path has not been verified on this machine. `--vision-smoke` uses a synthetic image. The headless self-test also uses synthetic capture pixels. Use `--self-test` on an interactive desktop to check actual GDI capture.
