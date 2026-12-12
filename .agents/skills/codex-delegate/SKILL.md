---
name: codex-delegate
description: >-
  Delegate bounded coding, refactoring, unit test authoring, read-only codebase audits, and
  independent diff reviews to local Codex CLI (`codex exec` / `codex exec review`), keeping verbose
  tool logs out of Antigravity's main context window.
---

# Codex Delegate (`codex-cli 0.169.0`)

Use this skill when a self-contained implementation, refactor, test-writing, or diff-review task can be offloaded to the local Codex CLI to save Antigravity tokens and keep the main conversation KV cache clean.

## Routing: When to Delegate vs. Keep in Antigravity

| Task Type | Action | Mode / Effort |
|---|---|---|
| Trivial edit (<30 lines, 1 file) | **Do directly in Antigravity** (Hydrogen) | — |
| Ambiguous product/architecture design | **Keep in Antigravity** (`/grill-me`, plan mode) | — |
| Hardware flashing, `/dev/ttyACM0`, speaker audio | **Keep in Antigravity** (`AGENTS.md` hardware hygiene) | — |
| Protected core dirs without user approval | **Do NOT delegate** | — |
| Multi-file feature / refactor / unit tests | **Delegate to Codex** | `implement --effort medium` |
| Follow-up fix in the same Codex task | **Continue same thread** (avoids cold start) | `resume --effort medium` |
| Deep read-only log/code audit | **Delegate to Codex** | `audit --effort high` |
| Independent diff review before commit | **Delegate to Codex** | `review --effort high` |

## Task Brief Template (Pass to Codex)

Keep prompts explicit, self-contained, and bounded:

```text
Goal: <concrete deliverable and acceptance criteria>
Allowed paths: <exact directories/files Codex may edit>
Protected redlines (DO NOT TOUCH): guest/abi/, firmware/espressif/main/device/contracts/, firmware/espressif/main/firmware_app.cpp, firmware/espressif/main/runtime/bundlefs/, firmware/espressif/main/platform/boards/esp32-p4-function-ev-board/, firmware/espressif/components/
Required checks: <exact commands from AGENTS.md, e.g. git diff --check, clang-format, pytest>
Output constraints: Reply concisely with changed file paths + line numbers, exact check outputs, and any unrun checks marked "not measured".
```

## Wrapper Invocations

All invocations save raw Codex logs under `/tmp/codex-delegate-*.log` and print only the final summary (`-o`) plus `git status --short` / `git diff --stat` and protected-path warnings:

- **Implement code / tests** (`workspace-write` sandbox):
  ```bash
  bash .agents/skills/codex-delegate/scripts/run_codex.sh implement --effort medium -- "<brief>"
  ```
- **Resume last Codex session for follow-up fixes**:
  ```bash
  bash .agents/skills/codex-delegate/scripts/run_codex.sh resume --effort medium -- "<follow-up fix>"
  ```
- **Read-only audit** (`read-only` sandbox, `--ephemeral`):
  ```bash
  bash .agents/skills/codex-delegate/scripts/run_codex.sh audit --effort high -- "<audit brief>"
  ```
- **Independent uncommitted diff review** (`--ephemeral`):
  ```bash
  bash .agents/skills/codex-delegate/scripts/run_codex.sh review --effort high
  ```
  (Pass `--base <branch>` to review branch commits against a base branch.)

## Mandatory Post-Check in Antigravity

1. Inspect `[PROTECTED-PATH-WARNING]`, `=== GIT DIFF STAT ===`, and `=== CODEX SUMMARY ===`.
2. **Dual-Review Gate**: After Codex finishes `implement` and runs `run_codex.sh review`, Gemini (coordinator / `@verifier`) must perform a second-pass review of the diff, architecture rules, and SRAM/PSRAM impact.
3. **Visual Aesthetic Gate (UI changes)**: For screens, overlays, or floating capsules, capture live board screenshots via `tools/micropixel screenshot` and perform a Gemini visual aesthetic review and polish pass before finalizing.
