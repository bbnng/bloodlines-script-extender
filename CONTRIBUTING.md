# Contributing to BLSE

Contributions are welcome via pull requests — bug fixes, engine primitives, compatibility fixes, tests, and documentation improvements. Because BLSE hooks raw x86 game binaries and exposes a stable C ABI to other mods, every change is reviewed strictly against the philosophy and technical rules below.

AI-assisted contributions are welcome, provided you have personally tested every change you submit. Because BLSE involves x86 reverse engineering, binary hooks, and a strict C ABI, please stick to top-tier models (e.g. Astra, Fable, Opus 5.6, or Neon. DeepSeek 4.1 Flash may also be adequate for smaller changes) rather than weaker models that tend to produce subtle hook or ABI bugs.

---

## Design Philosophy: What Belongs in BLSE

BLSE is modelled on the Skyrim Script Extender (SKSE): a **thin, neutral shared layer** between the game and mods.

**On its own, BLSE changes nothing in the game.** Every feature must be opt-in and invisible until a mod asks for it.

### What belongs in BLSE
- **Generic engine primitives** that Python scripts or standalone plugins cannot do safely on their own (reading/writing engine state, exposing game events, hooking shared engine entry points).
- **Shared arbitration between mods** so several mods can coexist without fighting over the same game resource (for example: HUD part hide masks, key blocks, cursor requests, time scale, backdrops, prop highlights).
- **Crash isolation, diagnostics, and compatibility** with the Unofficial Patch, its loader, and major engine mods (such as Memory Limit Expansion's split mode).
- **Bug fixes to BLSE itself, unit tests, and documentation.**

### What does NOT belong in BLSE
- **Gameplay changes or game bug fixes.** BLSE is a script extender, not a gameplay mod or patch; fixes to VTMB itself belong in the Unofficial Patch or standalone fix mods.
- **Mod-specific logic or assets.** Never hardcode another mod's file paths, materials, colors, UI layouts, or custom behaviors inside BLSE. If a mod needs an engine hook, expose a generic API and let the mod pass its own parameters.
- **High-level frameworks or opinionated UX** that a mod can already build in Python or a C++ plugin on top of existing BLSE primitives.
- **Duplicate ways to do the same thing** unless there is a clear compatibility or safety reason.

When in doubt, ask: *"Could two completely different mods use this primitive for different purposes?"* If the answer is no, it probably belongs in a mod rather than BLSE.

---

## Technical Requirements

All code PRs must follow these rules:

### 1. Stable C Plugin ABI (`include/blse_api.h`)
- `BLSE_HostAPI` is **strictly append-only**. Never reorder, rename, change the signature of, or remove existing function pointers.
- Never change the layout or size of existing public structs.
- Every new struct passed across the ABI must start with `uint32_t struct_size` and validate `struct_size >= sizeof(...)` on the host side.
- Add `offsetof` / `sizeof` layout checks in `tests/unit_tests.cpp` for every new `BLSE_HostAPI` field and struct.

### 2. Safe Hooking and Reverse Engineering
- **Byte-check every hook and patch site** against the analyzed game DLL before writing anything. If bytes differ (unknown build or another mod already patched the site), do not patch — log once and disable only that feature.
- **Register every patch** in `patch_registry` (`InlineHook` or `claim_internal_patch`) so overlapping hooks are detected and logged cleanly.
- **Guard game memory access and engine calls with SEH** (`__try` / `__except`). A bad pointer or unexpected state must never take down the game.
- **Never commit game binaries or patched DLLs.** State clearly in your PR description whether addresses are IDA VAs or RVAs (`VA - image base`) and which DLL/build they were verified against.

### 3. Owner Tracking, Crash Cleanup, and `_restart`
- **Owner-scoped state:** Anything a plugin or script turns on (hooks, key blocks, HUD hides, overlays, backdrops, cursors, console/transition overrides) must be tracked per `Owner` and cleaned up automatically in `PluginManager::releases()` if the plugin unloads or crashes (and reset for Python on script reload). A crashing mod must never leave the player soft-locked.
- **Engine restart safety (`_restart`):** `client.dll`, `engine.dll`, `GameUI.dll`, `MaterialSystem.dll`, and `vgui2.dll` can be unloaded and reloaded (often at the **same** base address). Reset cached pointers/vtable state on restart and verify hooks are actually in place (`InlineHook::in_place()` / live byte check) before assuming a module is still hooked.
- **Thread safety:** Enforce `main_thread` checks on game-touching functions.

### 4. Process Split Compatibility (Memory Limit Expansion)
- BLSE supports Memory Limit Expansion's two-process split (`BLSE_SPLIT_WORLD` and `BLSE_SPLIT_SCREEN`).
- Window/client-only features (HUD overlay, menus, input, D3D9, `client.dll` queries) must be refused in `BLSE_SPLIT_WORLD` (`split_refuse_window_feature` / `refuse_world_input`), or explicitly bridged across the split link if world-process mods need them.

### 5. Python 2.1 Compatibility
- VTMB embeds **Python 2.1** (`vampire_python21.dll`).
- Any Python code in `docs/` or `examples/` must be valid Python 2.1 (for example: no `enumerate()`, no `with`, no f-strings, no `set()`, no `True`/`False` where Python 2.1 expects `1`/`0`).

### 6. Build, Tests, and Documentation
- Run `build.cmd` before opening a PR:
  ```bat
  build.cmd
  ```
- The build must compile with **zero `/W4` warnings** and pass all offline test suites.
- Add offline unit tests in `tests/unit_tests.cpp` (or the matching test file) for pure logic, validation, owner cleanup, and ABI layout.
- Update `docs/` (`docs/plugins/`, `docs/python/`) for any user-visible or modder-visible addition or behavior change.

---

## Submitting a Pull Request

1. Fork the repository and create a focused branch (one logical change per PR).
2. Run `build.cmd` and verify zero warnings and all tests passing.
3. Test in-game on the Unofficial Patch whenever your change touches hooks, rendering, input, or engine memory.
4. In your PR description, include:
   - What problem it solves and why it belongs in BLSE.
   - Which game DLLs/RVAs were verified (if applicable).
   - What you tested (offline tests + in-game verification).

## License

By contributing, you agree that your contributions will be licensed under the project's [MIT License](LICENSE).
