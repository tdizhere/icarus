# Icarus

**Icarus** is a Windows desktop-agent prototype combining screen-guided input with bounded, local preference memory.

The native core includes screen capture, input hooks, a HUD, a safety gate, local Windows speech dictation, and flat-file memory. The interactive model session captures individual screenshots and requests one action at a time. Continuous streaming and automatic learning from sessions remain unfinished.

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

## Voice-to-GUI prototype

```powershell
.\icarus.exe --key-setup       # Enter a rotated OpenRouter key at the hidden prompt.
.\icarus.exe --voice-preview   # Check local dictation without network access.
.\icarus.exe --voice-guide     # Dictate a task and preview the next step.
.\icarus.exe --voice-execute   # Dictate a task and approve each proposed input.
```

Say a task such as “Open the calculator application.” Confirm the recognized task, then consent to sharing the primary desktop screenshot. Focus the target window within five seconds. Close private windows and notifications first. Free providers may log screenshots and task text. Move the mouse or press Escape to stop. Each proposed input requires approval.

`--key-setup` stores the key in the current user’s Windows Credential Manager. An existing `OPENROUTER_API_KEY` environment variable takes precedence. Never place keys in source files or command arguments. Rotate any key shared in chat.

The prototype permits at most four requests per session, one every five seconds, and twelve per UTC day across launches from the same installation. A 429 pauses requests until the next UTC day. `--pause-vision-today` also pauses them. There are no application retries or paid fallbacks. `ICARUS_VISION_MODEL` can select an allowlisted free model. Availability varies by provider. The default is `google/gemma-4-31b-it:free`.

## Local voice proof

```powershell
# Say “type hello Icarus” or “type good morning Icarus” when prompted.
powershell -NoProfile -ExecutionPolicy Bypass -File .\demo\voice.ps1
# Local, synthesized speech through the recognizer for a repeatable proof.
powershell -NoProfile -ExecutionPolicy Bypass -File .\demo\voice.ps1 -Synthetic
```

The PowerShell demonstration maps two phrases to fixed text in an Icarus-owned editor. The native `--voice-execute` path accepts free-form dictation. Both use installed Windows speech recognition. Audio stays local. Generated WAV dictation passed on the development machine. A microphone test opened successfully without recognizing speech.

## Model session

```powershell
# Requires the stored key or OPENROUTER_API_KEY.
.\icarus.exe --vision-smoke
.\icarus.exe --session "Describe the next step to open Calculator"
.\icarus.exe --session-execute "Open Calculator"
.\icarus.exe --remember preferred_browser Edge
.\icarus.exe --recall preferred_browser
```

The session asks for consent before sending desktop screenshots and task text to OpenRouter. Execute mode requests approval for each proposed input and checks the foreground window and screen again. It stops on physical input or a failed check. `--vision-smoke` uses a synthetic image and consumes one request. Live tests encountered provider errors and rate limiting, so a complete live model-driven GUI run remains unverified. The headless self-test uses synthetic pixels. Use `--self-test` on an interactive desktop to check actual GDI capture.
