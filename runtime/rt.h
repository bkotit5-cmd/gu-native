// Runtime-internal declarations.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>

#include "cpu.h"
#include "hitchlog.h"
#include "logwriter.h"
#include "platform.h"

#ifdef _WIN32  // (queued, the log's own thread writes it: runtime/logwriter.c; MHGU_HITCHLOG times the queuing)
#define LOG(...) rt_logf(__VA_ARGS__)
#define FATAL(...) (rt_log_flush(), rt_logf("FATAL: " __VA_ARGS__), rt_fatal_trace())
#else
#define LOG(...) (HITCH_ON ? hitch_logf(__VA_ARGS__) : fprintf(stderr, __VA_ARGS__))  // (MHGU_HITCHLOG: timed)
#define FATAL(...) (fprintf(stderr, "FATAL: " __VA_ARGS__), rt_fatal_trace())
#endif

// ---- guest address space (32-bit; host address = GUEST_BASE + guest address)
// Layout of the process as this runtime's kernel presents it (GetInfo / QueryMemory agree with it). The modules
// sit low in the code region as Horizon loads them; the heap, alias and stack regions follow.
#define MAIN_BASE     0x00200000u
#define SDK_BASE      0x02400000u   // (main's image ends at 0x02347000)
#define HLE_BASE      0x03000000u   // fake addresses of host-implemented functions (16 bytes each)
#define HLE_SIZE      0x00100000u
#define TLS_BASE      0x03100000u   // thread local regions, 0x200 bytes per thread
#define TLS_SIZE      0x00100000u
#define PLUGIN_BASE   0x03200000u   // Forge's primary plugin region (runtime/forge.c)
#define PLUGIN_SIZE   0x00C00000u   // 12 MiB for plugin images and BSS
#define PLUGIN_END    (PLUGIN_BASE + PLUGIN_SIZE)
#define FORGE_THUNKS  PLUGIN_BASE       // 64 KiB: legacy-compatible indirect jump targets for chained Forge hooks
#define FORGE_THUNKS_END (FORGE_THUNKS + 0x00010000u)
#define PLUGIN_LEGACY_END PLUGIN_END    // end of the plugin address range understood by Forge plugins <= 1.0.2.7
#define FORGE_TRAMP   PLUGIN_END    // 1 MiB for original-function trampolines
#define FORGE_STUBS   (FORGE_TRAMP + 0x00100000u) // 1 MiB for Forge's interpreted ARM stubs
#define FORGE_END     (FORGE_STUBS + 0x00100000u)
#define HLE_HEAP      FORGE_END     // host-owned guest memory
#define CODE_END      0x08000000u
#define HLE_HEAP_SIZE 0x04000000u   // 64 MiB, as in the upstream two-region layout
#if PLUGIN_SIZE < 0x00800000u || HLE_HEAP_SIZE < 0x01000000u
#error "guest layout: primary plugin region or HLE heap too small"
#endif
#define HEAP_BASE     0x08000000u   // svcSetHeapSize
#define HEAP_MAX      0xA0000000u   // 2.5 GB
#define ALIAS_BASE    0xA8000000u   // svcMapMemory targets
#define ALIAS_SIZE    0x28000000u
#define STACK_BASE    0xD0000000u   // stack region (main thread stack, mapped thread stacks)
#define STACK_SIZE    0x20000000u
#define PLUGIN2_BASE  0xF0100000u   // fallback Forge plugin region, above the guest stacks
#define PLUGIN2_SIZE  0x08000000u   // 128 MiB
#define PLUGIN2_END   (PLUGIN2_BASE + PLUGIN2_SIZE)
#define GUEST_SPACE   0x100000000ull
#if PLUGIN2_BASE < (STACK_BASE + STACK_SIZE) || PLUGIN2_END > GUEST_SPACE
#error "guest layout: fallback plugin region overlaps another guest range or exceeds guest space"
#endif

// ---- loader.c
typedef struct Module {
    const char *name;
    uint32_t base, size;
    uint32_t text_off, text_size, ro_off, ro_size, data_off, data_size;
    uint32_t dynamic, init, fini, init_array, init_array_sz, fini_array, fini_array_sz;
    uint32_t symtab, strtab, strsz, nsyms;
    uint32_t tls_off, tls_size;  // a plugin that uses __thread: its block in a thread's (from the thread pointer), and its size
    uint32_t bss_size;  // (the end of data_size)
    // A mod's subsdk: the address the game's layout gives it (after main and the subsdks before it, as on the console
    // and in emulators), when it is loaded elsewhere (base); 0: at its own base. See loader_load.
    uint32_t expected;
    const char *mod;  // the mod it comes from (a subsdk), else NULL
} Module;

#define MAX_MODULES 128  // main + sdk + mods' subsdks + Forge plugins
extern Module g_modules[MAX_MODULES];
extern int g_nmodules;
extern uint8_t g_main_build_id[32];  // main's build id, from its NSO header (loader.c)
extern int g_nexefs;  // the code modules of exefs/: main, sdk, then the mods' subsdks (g_modules[0..g_nexefs)); then Forge's
void loader_load(const char *exefs_dir);
// A mod's subsdk not where the game's layout puts it: is addr within slack bytes of the range it expects (an address
// the mod's patches use for it)? *shift: where it is minus where it is expected. false: no such module.
bool loader_moved(uint32_t addr, uint32_t slack, int32_t *shift);
uint32_t loader_find_symbol(const char *name);
// An NRO (a module loaded at run time: Forge plugins) at base, relocated against the loaded modules. NULL if invalid.
Module *loader_load_nro(const char *name, const uint8_t *data, size_t len, uint32_t base);
uint32_t loader_module_symbol(const Module *m, const char *name);  // a symbol this module defines, or 0
// Thread-local data of plugins (-mtp=soft, -ftls-model=initial-exec: R_ARM_TLS_TPOFF32): a thread's block is the 8-byte
// TCB, then each such module's tls_size bytes at its tls_off. The size is 0 when no plugin uses it.
uint32_t loader_tls_block_size(void);
// Thread-local data of plugins (-mtp=soft, -ftls-model=initial-exec: R_ARM_TLS_TPOFF32): every thread's block is the 8-byte
// TCB, then each such module's tls_size bytes at its tls_off. The size is 0 when no plugin uses it.
uint32_t loader_tls_block_size(void);
const char *loader_symbol_at(uint32_t addr, uint32_t *offset);

// ---- dispatch.c
typedef void (*HostFn)(Cpu *c);
void dispatch_init(void);
GuestFn dispatch_lookup(uint32_t addr);
// The entry of the recompiled function whose code holds addr: the nearest entry at or below it (0: none), and the
// next entry above it in *next (0: none, it is the module's last).
uint32_t dispatch_function_at(uint32_t addr, uint32_t *next);
// From now on run the function at entry (its code: [entry, end)) in the interpreter, which reads the code in guest
// memory: for code changed while the game runs (cheats, runtime/cheats.c), which the recompiled function would not
// see. Calls already running finish in recompiled code. 1: done, 0: already interpreted, -1: no function or full
// (8192 functions; the runtime logs the first refusal).
int dispatch_interpret(uint32_t entry, uint32_t end);
int dispatch_interpreted_count(void);
// A jump to pc, inside a function of the game's code but not at its entry (a mod's or a cheat's code jumping back into
// code it did not change, a jump table it changed): that function runs in the interpreter from now on (dispatch_interpret),
// which can start anywhere in it. true: pc is interpreted code now; false: it is in none of the game's functions.
bool dispatch_interpret_inside(uint32_t pc);
uint32_t hle_register(const char *name, HostFn fn);  // returns a fake guest address
HostFn hle_lookup_impl(const char *name);
void hle_override(uint32_t guest_addr, HostFn fn, const char *name);
// Function hooks: calls of the recompiled function at addr run detour (any guest address: recompiled, interpreted or
// host code) instead, with the function's arguments and return address (detour 0 removes the hook). The check sits
// in every function's entry (FN_ENTER, cpu.h). fnhook_call_original runs the function itself; a trampoline address
// (fnhook_add_trampoline) does the same when guest code calls it (original), or runs addr (a hook's predecessor).
bool fnhook_set(uint32_t addr, uint32_t detour);
bool fnhook_set_outer(uint32_t addr, uint32_t detour);  // host layer before mods/plugins
uint32_t fnhook_get(uint32_t addr);
void fnhook_call_next(Cpu *c, uint32_t addr);  // from outer: next hook, or original
void fnhook_call_original(Cpu *c, uint32_t addr);
// Observe final arguments at original entry, including calls through a mod's original trampoline.
bool fnhook_set_observer(uint32_t addr, HostFn observer);
bool fnhook_add_trampoline(uint32_t at, uint32_t addr, bool original);  // false: the table is full
bool fnhook_room(uint32_t addr, bool tramp);  // a hook at addr (with a trampoline) fits in the tables (1024 each)
bool fnhook_diverts(uint32_t addr, uint32_t at);  // interpreted code at `at` must dispatch the hook at `addr`
// A hook that writes over a function's first two words in guest memory (Forge's `ldr pc, [pc, #-4]; .word detour`)
// keeps the words it replaced here (the first time: the originals), so the interpreter runs the function's own code
// when it is interpreted (dispatch_interpret) and the hook's original calls it. fnhook_entry_word: the kept word at
// pc, if pc is one of them.
void fnhook_keep_entry(uint32_t addr, uint32_t w0, uint32_t w1);
bool fnhook_entry_word(uint32_t pc, uint32_t *w);
void rt_fatal_trace(void) __attribute__((noreturn));
// (set by a backend: what the crashing thread was doing there, for the report; async-signal-safe) e.g. exec.c's
// pipeline build in a PowerVR driver
extern void (*rt_fault_note)(void);
void crash_handler_install(void);

// ---- kernel.c
typedef struct KThread KThread;
void kernel_init(void);
KThread *kernel_create_main_thread(uint32_t entry, uint32_t stack_size, int prio);
void kernel_run_main(KThread *t, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3);
uint32_t kernel_current_thread_handle(void);
Cpu *kernel_current_cpu(void);
void kernel_map_region(uint32_t addr, uint32_t size, uint32_t type, uint32_t perm);  // (QueryMemory shows it)
bool kernel_mapped(uint64_t addr, uint32_t size);  // [addr, addr + size) is inside one mapped region

// ---- ipc.c
typedef struct Service Service;
int ipc_handle_request(Cpu *c, uint32_t handle);
uint32_t ipc_connect_named_port(const char *name);

// ---- ui (window loop, runtime/ui.c; host controls, runtime/host_input.c)
struct SDL_Window;
void ui_init(void);                      // SDL and the game window, before the guest starts (the renderer uses it)
int ui_run(void);                        // the host main thread's event loop
struct SDL_Window *ui_window(void);
void ui_toggle_fullscreen(void);         // Alt+Enter: windowed <-> full screen
extern volatile uint64_t g_present_count;  // frames the game presented (the renderer counts them)
union SDL_Event;
void host_input_event(const union SDL_Event *e);
void host_input_update(void);            // recompute the controller state the game reads (each loop pass)
int host_input_busy(void);               // (MHGU_PERF_INPUT_WAKE) something runs by the clock (HIB_*): the loop keeps its pace
enum { HIB_OUTPUT = 1, HIB_PADMAP, HIB_SCRIPT, HIB_PAD, HIB_RUMBLE, HIB_MENU, HIB_TOUCH, HIB_EVENT, HIB_COUNT };
void ui_loop_wake(void);                 // (MHGU_PERF_INPUT_WAKE) any thread: the window loop runs a pass now (a frame, a rumble)
bool host_input_press(const char *button, unsigned frames);  // scripted press from the next frame (UI thread)
bool host_input_real_pad(void);          // a controller in the player's hands is connected (the touch controls' rule; any thread)
bool host_input_keyboard_mouse(void);    // a keyboard and a mouse are connected (a desktop: always; a phone: the settings show
                                         // Keybinds and the mouse's rows then; any thread)
void quickhunt_poll(void);               // (debug) MHGU_QUICKHUNT's presses (runtime/hle/quickhunt.c; UI thread)

// ---- helpers
void guest_call(Cpu *c, uint32_t addr);   // call a guest function (saves / restores lr)
uint32_t guest_sym(const char *name);     // cached loader_find_symbol, fatal if missing
uint32_t hle_alloc(uint32_t size);        // zeroed guest memory owned by the host (never freed): guest address
uint32_t hle_heap_used(void);              // bytes used in the HLE heap
extern const char *g_game_dir;            // folder holding exefs/ and romfs/
extern const char *g_save_dir;            // host folder for save data (services/fs.c; MHGU_SAVE_DIR overrides)
void rt_unwind_point(void);
extern volatile int g_rt_unwind;

// guest strings / pointers
static inline const char *gstr(uint32_t a) { return (const char *)G2H(a); }
