#ifndef BLSE_CONSOLE_H
#define BLSE_CONSOLE_H
// Console commands registered by plugins and Python scripts.
//
// The engine keeps console commands as a linked list of ConCommandBase objects. BLSE supplies
// its own objects with the same layout and virtual-method order as the game's ConCommand
// (as found in engine.dll and vampire.dll) and registers them
// through the engine's ICvar interface ("VEngineCvar001"). The engine runs a command by calling
// its Dispatch method; arguments come from IVEngineServer ("VEngineServer014"). Everything is
// located with CreateInterface, so no build-specific addresses are used.
#include "message_bus.h"
#include <windows.h>
#include <memory>
#include <string>
#include <vector>
namespace blse {
class ConsoleRegistry;

// Layout-compatible with the engine's ConCommand. Never destroyed while the engine can see it.
class EngineCommand {
public:
    explicit EngineCommand(ConsoleRegistry* registry) : registry_(registry) {}
    EngineCommand(const EngineCommand&) = delete;
    EngineCommand& operator=(const EngineCommand&) = delete;
    // Virtual methods in the engine's slot order. Only is_command (1), autocomplete (4),
    // can_autocomplete (5) and dispatch (6) are called by the engine; the others exist so the
    // table has the expected shape and do nothing.
    virtual void* slot0_destroy(unsigned flags);
    virtual bool is_command() const;
    virtual void slot2_create(const char* name, const char* help, int flags);
    virtual void slot3_init();
    virtual int autocomplete(const char* partial, char (*suggestions)[64]);
    virtual bool can_autocomplete();
    virtual void dispatch();
    virtual void slot7_create(const char* name, void* callback, const char* help, int flags, void* completion);

    // Engine-visible fields (ConCommandBase, then ConCommand).
    EngineCommand* parent = this; // the engine reads name/flags/registered through this
    EngineCommand* next = nullptr;
    bool registered = false;
    const char* name = nullptr;
    const char* help = "";
    int flags = 0;
    void* callback = nullptr;     // unused: dispatch is overridden
    void* completion = nullptr;
    bool has_completion = false;

    // BLSE data (not seen by the engine).
    ConsoleRegistry* registry_;
    std::size_t index = 0;
};

// What the registry needs from the engine. EngineConsole is the real implementation;
// tests provide a fake.
class ConsoleEngine {
public:
    virtual ~ConsoleEngine() = default;
    virtual bool contains(const EngineCommand* command) = 0; // the object is in the engine's list
    virtual bool name_taken(const char* name) = 0;           // any command or variable has this name
    virtual bool add(EngineCommand* command) = 0;            // registers; true if it is now listed
    // Arguments of the command being executed: argv[0] is the command name.
    virtual void arguments(std::vector<const char*>& argv, const char*& args) = 0;
    virtual void print(const char* text) = 0;
    // b0.5.41: queues a command line (run by the engine at its next command pass). False if unavailable.
    virtual bool execute(const char* line) { (void)line; return false; }
};

struct CommandArgs {
    int argc;
    const char* const* argv; // argv[0] is the command name
    const char* args;        // everything after the name, as typed
};
typedef void (*CommandHandler)(void* user, const CommandArgs& args);

enum class AddCommand { ok, invalid_name, name_taken, owned_by_other };
const char* describe(AddCommand result);

// Command names: 1..63 characters from [A-Za-z0-9_]; must not start with "blse_" unless owned
// by BLSE itself (owner 0).
bool valid_command_name(const char* name, Owner owner);

class ConsoleRegistry {
public:
    explicit ConsoleRegistry(DWORD main_thread, void (*log)(const char*)) : thread_(main_thread), log_(log) {}
    ConsoleRegistry(const ConsoleRegistry&) = delete;
    ConsoleRegistry& operator=(const ConsoleRegistry&) = delete;
    // Uses `engine` from now on (it must outlive the registry or be replaced), and registers every
    // command it does not list yet. Called once per engine start; nullptr detaches.
    void attach(ConsoleEngine* engine);
    bool attached() const { return engine_ != nullptr; }
    // Adds a command, or replaces the handler of a command the same owner added before (also
    // after an engine restart). Before attach() the command is kept and registered on attach.
    AddCommand add(Owner owner, const char* name, const char* help, CommandHandler handler, void* user);
    // Detaches every handler of `owner`; its commands stay registered and report that they are
    // unavailable until the owner adds them again. Used for Python after an engine restart.
    void clear_handlers(Owner owner);
    std::size_t size() const { return entries_.size(); }
    // Prints to the console (and nowhere else if no engine is attached).
    void print(const char* text);
    // Runs a console command line, as typed in the console (b0.5.41): 1-1023 characters without line
    // breaks; queued, the engine runs it before the next frame. Main thread; false if not attached.
    bool execute(const char* line);
    // Called by EngineCommand::dispatch.
    void dispatch(const EngineCommand& command);
    // 0.7.2: runs a registered command by name and argument string (used in the world process for
    // commands forwarded from the game window's console). Runs inside MirroredScope; if `captured`
    // is non-null, output sent through print() during the handler is appended to it too.
    bool run(const char* name, const char* args, std::string* captured = nullptr);
    // Names of registered commands, for the built-in `blse` command.
    std::vector<std::string> names() const;
private:
    struct Entry {
        Owner owner;
        std::string name, help;
        CommandHandler handler;
        void* user;
        std::unique_ptr<EngineCommand> object;
    };
    bool register_entry(Entry& entry);
    DWORD thread_;
    void (*log_)(const char*);
    ConsoleEngine* engine_ = nullptr;
    std::string* capture_ = nullptr;
    std::vector<std::unique_ptr<Entry>> entries_;
};

// The real engine binding. bind() validates the interfaces before anything is called.
class EngineConsole final : public ConsoleEngine {
public:
    // Returns nullptr and a reason on failure.
    static EngineConsole* bind(HMODULE engine_dll, const char** reason);
    bool contains(const EngineCommand* command) override;
    bool name_taken(const char* name) override;
    bool add(EngineCommand* command) override;
    void arguments(std::vector<const char*>& argv, const char*& args) override;
    void print(const char* text) override;
    bool execute(const char* line) override;
private:
    EngineConsole() = default;
    struct Base; // engine view of a list entry
    const Base* first();
    void* cvar_ = nullptr;
    void* server_ = nullptr;
    void (__cdecl* msg_)(const char*, ...) = nullptr;
};
}
#endif
