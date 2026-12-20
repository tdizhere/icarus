# AGENTS.md — Skydive-OS (Hard-Locked, Keep < 30 Lines)

Per `@poteto` (Lauren Tan, Grok Bot / SpaceXSI): **keep prose tiny; enforce constraints in types, compilers, linters, and tests.**

1. **IRON BUDGET (NON-NEGOTIABLE):** Total project disk **`<= 1 GB`** (code + docs + deps + binaries + logs + caches). Total runtime **`<= 100 MB RAM`**, target **`<= 100 MB VRAM`** (absolute emergency max `500 MB VRAM` *only* if last bottleneck).
2. **ZERO PAID TOOLS:** `$0` new spend. Free tiers / existing tools / OSS reuse only. Never rewrite solved OSS code if a lean free equivalent fits the budget.
3. **MINIMAL FILES:** Do not spawn redundant `.md` docs, logs, or boilerplate. Consolidate into `SPEC.md` and code/tests.
4. **FREE SWARM + 80% ROT GUARD:** Route implementation/critique to `opencode-cli.exe` free models (`deepseek-v4.1-flash-free`, `nemotron-3.5-super-vl-free`) in isolated `--worktree`s; track in `SPEC.md` Agent Registry; summarize & rotate at **80% context**.
5. **MISTAKE → DETERMINISTIC RULE:** Every recurring agent failure graduates to a compiler check, lint rule, or failing→passing test — never prose bloat.
6. **FAIL-CLOSED SAFETY KERNEL:** Enforce in native code (NOT prompts): canonical path allow/deny, Recycle-Bin-only delete, physical-input preemption, double-`Escape` kill-switch, and `intent_id`-bound user confirmation for destructive/financial/outbound/admin actions.
