# AGENTS.md

Applies to the entire repository. Source code, ABI headers, and executable tests are the authority for behavior. Keep this file concise, stable, and in English.

## Commands (run without asking)
- host-test: `bash tools/tests/test_firmware_host.sh` (never invoke `clang++` directly)
- style-and-arch: `bash tools/check_firmware_style.sh --format-only` (includes `bash tools/check_firmware_architecture.sh`)
- build-function-ev: `python3 tools/firmware.py esp32-p4-function-ev build` (requires ESP-IDF 6.1 `export.sh`)
- guest-p4: `bash tools/build_guest_p4.sh` (requires `WASI_SDK_PATH` and matching MicroPixel `WAMRC`)
- py-test: `python3 -m unittest tools.tests.test_micropixel_cli tools.tests.test_cli_json tools.tests.test_firmware tools.tests.test_font_tools`
- voice-gateway-test: `pytest` (run in `services/voice-gateway`)
- diff-check: `git diff --check`

## Architecture & Boundaries
- Stack: MicroPixel runs C++23 WebAssembly Guests (AOT v6) on ESP-IDF 6.1 + pinned WAMR; active target is `ESP32-P4-Function-EV-Board` (branch `codex/function-ev-board`).
- Dependencies: `Runtime -> Device contracts <- Platform`; `firmware/espressif/main/firmware_app.cpp` is the sole composition root; only one `AppSession` may exist at a time.
- Host/Guest isolation: Guest SDK, apps, and ABI must never depend on ESP-IDF, LVGL, board types, threads, mutexes, syscalls, or hardware. Host independently validates all ABI pointers, lengths, handles, generations, and capacities.
- Memory & real-time safety: Real-time/cross-task Host paths use fixed-capacity structures (no implicit growth or detached tasks). Place large buffers/collections in PSRAM (`PsramString`/`PsramVector`/`PsramMap`/`PsramBuffer`/`MICROPIXEL_EXT_RAM_BSS`), never on task stacks. Exceptions and RTTI are disabled; ISRs only record minimal POD state and wake tasks.
- Hardware & hygiene: Only one serial owner on `/dev/ttyACM0` (check `fuser -v /dev/ttyACM0`); warn the user before speaker audio. Never commit `build/`, `managed_components/`, generated `sdkconfig`, firmware images, secrets, tokens, `.env`, MAC addresses, or raw serial logs.
- Historical hardware handoff & open issues: see `handoff/README.md` (full pre-cleanup record preserved at git tag `handoff-2026-11-13`).

## Ownership & Done
- Protected core directories (do not modify without explicit user confirmation or `@verifier` sign-off; in `/swarm` mode, never edit outside your assigned directory):
  - `guest/abi/` and `firmware/espressif/main/device/contracts/`
  - `firmware/espressif/main/firmware_app.cpp`
  - `firmware/espressif/main/runtime/bundlefs/`
  - `firmware/espressif/main/platform/boards/esp32-p4-function-ev-board/`
  - `firmware/espressif/components/`
- Run all checks affected by your change (`git diff --check` plus relevant commands above) and verify they pass before reporting done. A missing local toolchain is not a build failure, but must be reported explicitly.
- Every finding or conclusion in reports must include repository-relative file paths and exact line numbers.
- Never fabricate data: any unmeasured metric or unrun check must be explicitly labeled `"not measured"`.

## Codex Delegation (Execution Offload)
- Self-contained implementation, refactoring, unit tests, and independent diff reviews may be delegated to local Codex CLI (`codex-cli 0.169.0`) via `.agents/skills/codex-delegate/SKILL.md` (`scripts/run_codex.sh`) or `@codex-worker`.
- Never delegate edits to protected core directories without explicit user approval, nor `/dev/ttyACM0` flashing/serial tasks.
- **Dual-Review & Visual Aesthetic Gate**: After Codex completes implementation and runs `run_codex.sh review`, always perform a second-pass audit in Gemini (main coordinator / `@verifier`) covering architecture boundaries, SRAM/PSRAM budgets, and product spec compliance. For UI/capsule/screen changes, capture live hardware screenshots and run a dedicated Gemini visual aesthetic review & polish pass before declaring completion.
