# Hooks and crash reports

## Hooks

For game code BLSE does not cover yet, a plugin can hook it through BLSE instead of patching it itself. BLSE checks the code first, keeps a record of every patch (its own and all plugins'), refuses a patch that overlaps another one instead of silently breaking it, and logs each one (`plugin mymod: hooked a function at vampire.dll+0x252290: ok`).

| Function | |
|---|---|
| `hook_function(context, target, expected, size, detour, &original)` | `target` jumps to `detour`. `expected`: the first 5-16 bytes of the target, whole instructions without relative jumps or calls. `original` calls the unhooked code |
| `hook_call(context, call_site, detour, &original)` | Redirects one `call` instruction (`E8 rel32`); `original` is the function it called |
| `hook_pointer(context, slot, detour, &original)` | Replaces a function pointer (a vtable or import entry) |
| `unhook(context, target)` | Undoes the plugin's own patch at that address |
| `find_pattern(context, module, pattern, &address)` | Finds code by bytes with `??` wildcards in a module's code sections: 1 (unique), 0 (not found), 2 (several: use a longer pattern) |

Results: `BLSE_HOOK_OK` (1), `BLSE_HOOK_BYTES_DIFFER` (the code is not what the plugin expects: another build, or another mod's patch), `BLSE_HOOK_CONFLICT` (overlaps a patch of BLSE or another plugin; the log names it), `BLSE_HOOK_INVALID`, `BLSE_HOOK_FAILED`. Main thread only. Hooking the same function twice from one plugin returns the first hook; hooking the same call site or pointer again switches it to the new detour, and `original` is still the game's function. When a plugin declines to load, its patches are undone; when it is disabled after a crash they stay, because the game may be running inside them. Prefer BLSE's events where they exist: functions BLSE hooks (`AcceptInput`, `TakeDamage`, ...) are refused.

```c
typedef void *(__fastcall *OwnerFn)(void *self, void *edx);
static OwnerFn original_owner;
static void *__fastcall owner_detour(void *self, void *edx) { /* ... */ return original_owner(self, edx); }

static const unsigned char expected[6] = {0x8B, 0x81, 0x8C, 0x08, 0x00, 0x00}; /* mov eax,[ecx+88Ch] */
unsigned char *vampire = (unsigned char *)GetModuleHandleW(L"vampire.dll");
if (host->hook_function(host->context, vampire + 0x252290, expected, sizeof expected,
                        (void *)owner_detour, (void **)&original_owner) != BLSE_HOOK_OK) { /* not this build */ }
```

Game DLLs are loaded after plugins: hook them at `blse.level_init` or later, not in `BLSE_PluginLoad`.

## Crash reports name the BLSE function

When a plugin crashes inside a BLSE function it called (in BLSE itself, or in game or Python code run from there), the log says which: `plugin x crashed in its handler for 'blse.game_frame' (inside BLSE's python_exec, which it called): ...`. If that function was running Python, Python's current frame and recursion depth are put back as they were and a pending Python error is cleared, so the interpreter is not left inside code that no longer runs.

## When a plugin crashes

Since b0.5.6, BLSE runs every call into a plugin under a crash guard: `BLSE_PluginLoad`, message handlers, console commands, damage filters and Python functions. If the plugin crashes there (access violation, illegal instruction, division by zero, ...), BLSE:

- logs the crash with the plugin's name, what BLSE was calling and where it crashed, for example `plugin mymod crashed in its handler for 'blse.game_frame': access violation (0xc0000005) writing 0x00000000 at mymod.dll+0x1234`, and prints the same line in the game console;
- disables the plugin: its message handlers, damage filters and Python functions are removed, its console commands answer "not available", and host functions refuse its calls;
- restores its own state (events being delivered, "inside game code" scopes, the running owner), which a crash deep inside a call the plugin made would otherwise leave open;
- lets the game continue. The built-in `blse` command shows how many plugins were disabled.

The DLL stays loaded, because its code may still be in use elsewhere. A crash in `BLSE_PluginLoad` returns the plugin as disabled, and BLSE does not try to load it again.

Limits:
- The crash can leave the plugin's or the game's state half-changed, so the game may misbehave afterwards. The message recommends saving to a new slot and restarting.
- Crashes in the plugin's own threads, in its own hooks of game functions and from stack overflows are not caught, and they still end the game.
- A C++ exception that leaves a callback is treated like a crash and disables the plugin; one from `BLSE_PluginLoad` declines the load instead. Informational exception codes (debugger output, thread naming) are not treated as crashes.

Use the address in the message (`mymod.dll+0x1234`) with your PDB to find the crashing line.

## Crash log

When the game itself crashes, it writes `crash(<date time>).log` in the game folder: the exception, registers, a stack trace (with your plugin's source lines if its PDB is next to it), the game's scope trace and the module list. Since b0.5.8 BLSE adds a `[ BLSE ]` section to it:

```
-----[ BLSE ]-----
BLSE b0.5.8, build vtmb-x86-80d73e74-9d00b2c1-c546f4de-2ce854dd
Crashed on the game's main thread.
Map: sm_hub_1
Mod code running: native plugin 'example_plugin'
BLSE events being delivered (outermost first): blse.game_frame
Plugins:
  example_plugin
Last BLSE log lines:
  ...
```

The game writes this log only for crashes on its main thread. A crash on another thread (for example, one of your plugin's own threads) ends the game without a log.

Since b0.5.25 the BLSE section also has the state at the exception, recorded by BLSE when it was raised: the exception and its module, the registers with what each one points to (`code module+0x...`, `object of class CBaseEntity`, from the object's RTTI, or `text "..."`), the return addresses on the stack, and the objects and text found in the first 0x200 bytes of the stack.

### Crashes the game does not report

The game's crash log only covers its main thread: a crash on any other thread (a thread your plugin started, a sound or loading thread) used to end the game with no log at all. Since b0.5.23 BLSE writes its own report for those, in `Bin\loader\blse\crash-<date>_<time>.log`: the exception (for an access violation: reading, writing or executing which address), the faulting module and offset, and, if that module is a plugin, its name; the registers; the return addresses found on the crashing thread's stack (module and offset; a scan, so some can be stale); the same BLSE section as above; and the loaded modules. A minidump (`.dmp`, for a debugger such as Visual Studio or WinDbg) is written next to it. The newest 10 reports are kept. BLSE then passes the crash on to the filter that was installed before it, so Windows error reporting still sees it.
