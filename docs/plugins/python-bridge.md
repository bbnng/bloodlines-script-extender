# Working with the game's Python

## Console commands

```c
static void BLSE_CALL on_heal(int argc, const char* const* argv, const char* args, void* user) {
    /* argv[0] is the command name; args is the text after it as typed */
    host_console_print(host_context, "healing\n");
}
/* in BLSE_PluginLoad: */
host->add_command(host->context, "mymod_heal", "Heals the player.", on_heal, NULL);
```

- Names are 1-63 characters from `[A-Za-z0-9_]`; prefix them with your mod name. `blse_` is reserved.
- `add_command` returns 0 if the name is invalid, already used by the game or another mod. Adding the same name again from the same plugin replaces the handler.
- Commands can be added during `BLSE_PluginLoad` or later; they become usable when the engine console is ready (shortly after plugins load) and stay registered for the rest of the game, including across engine restarts.
- Handlers run on the main thread, from the console or from config files/binds. A plugin that returns 0 from `BLSE_PluginLoad` keeps no working commands.

## Using the game's scripting API

The game's own scripting interface is Python: quests and dialogue use functions such as `FindPlayer()`, `Find(name)`, `FindClass(cls)` and the `G` variables. `python_exec` and `python_eval` give native plugins the same access, with no addresses involved, so they work on any game build:

```c
char humanity[32]; size_t n = 0;
if (host->python_eval(host->context, "FindPlayer().humanity", humanity, sizeof(humanity), &n)) { /* "7" */ }
host->python_exec(host->context, "FindPlayer().HumanityAdd(-1)");
```

- Code runs in `__main__`, like the game's own scripts. Errors print a traceback to the game console and return 0.
- Called from inside game code (an `entity_output` handler), `python_exec` queues the code and returns 2; it runs at the end of the server frame. `python_eval` cannot wait and returns 0 there.
- `G` and level entities exist only while a game is running (after the main menu loads a level).

## Adding Python functions

`add_python_function(context, name, help, fn, user)` (b0.5.7) adds `blse_native.<name>` for game scripts, Python mods and dialogue conditions. Native code can add functions to the game's Python this way:

```c
static int BLSE_CALL bonus(const BLSE_Value* args, int argc, BLSE_Value* result, void* user) {
    if (argc != 1 || args[0].type != BLSE_VALUE_INT) {
        result->type = BLSE_VALUE_STRING; result->s = "expects an int"; result->size = 14;
        return 0;                                   /* raises RuntimeError("mymod_bonus: expects an int") */
    }
    result->type = BLSE_VALUE_INT;
    result->i = args[0].i * 2;
    return 1;
}
host->add_python_function(host->context, "mymod_bonus", "mymod_bonus(n) -> int", bonus, NULL);
```

- Values are `BLSE_VALUE_NONE`, `INT` (`i`), `FLOAT` (`f`) and `STRING` (`s` and `size`, NUL-terminated, may contain NUL bytes). `*result` starts as None. A STRING result is copied when the function returns, so a static or stack buffer is fine.
- Names are Python identifiers of 1-63 characters. Prefix them with your mod name. Adding a name again replaces your earlier function; a name another mod uses is refused (0).
- The function runs on the main thread inside the calling Python code, so `python_exec` and `python_eval` work from it. It may be called from dialogue, so keep it quick.
- Functions survive engine restarts. A plugin that crashes in one is disabled and its functions removed (see below).
