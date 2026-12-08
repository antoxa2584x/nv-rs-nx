// The Switch's own side of nv-rs (switch/README.md), started by viewer/src/switch.rs once the log
// is open and env.txt is read:
// - the clocks: the docked rates (CPU 1785, GPU 768, memory 1600 MHz) in both modes unless env.txt
//   says otherwise, kept through dock, sleep and HOME, given back at exit; ported from the author's
//   FH2 and FlatOut 2 ports (fh2_switch_relojes.cpp, FO2_DOCK_BOOST) with their rules: a clock
//   manager (sys-clk, Horizon OC) running is left alone unless forced, a rate already at or above
//   the one asked is never lowered, and a clock something else keeps resetting is given up to it;
// - what a test on a console needs in the log: the system at the start (firmware, applet or title
//   takeover, docked, memory), a status line every 10 s (memory, clocks, mode), and on a crash the
//   fault, the registers and a backtrace as offsets into nv-rs.elf (addr2line -e nv-rs.elf).
//
// env.txt's switches (0/1 or MHz; unset = the default):
//   NVRS_SWITCH_BOOST=1             the docked rates in both modes (0: the system's clocks)
//   NVRS_SWITCH_BOOST_DOCKED_ONLY=0 1: boost while docked only, handheld keeps the system's
//   NVRS_SWITCH_CPU_MHZ / NVRS_SWITCH_GPU_MHZ / NVRS_SWITCH_MEM_MHZ
//                                   other rates (the closest the hardware lists, never above;
//                                   at most 1785 / 921.6 / 1600 MHz)
//   NVRS_SWITCH_CLOCK_FORCE=0       1: set the clocks even with sys-clk or Horizon OC running
//   NVRS_SWITCH_STATUS_SECONDS=10   the status line's period (0: none)
#include <stdalign.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

// The clock keeper's and the status line's priority: above the game's threads (libnx's default
// 0x2C). Horizon does not share a core between threads of one priority, so a game thread busy at
// 0x2C kept both from ever running on its core (the first console runs: no status line at all).
// Both sleep nearly all the time.
// 0x20, well above it: Rust's std gives a new thread its spawner's priority, so the game's own
// threads are never above 0x2C (the main thread is raised only after it spawned the game,
// d3d9real/nx_window.rs).
#define NX_WATCHER_PRIORITY 0x20
// And their core: 2, away from core 0, where libnx puts the main thread and every thread made
// without a core of its own.
#define NX_WATCHER_CORE 2

#define LOG(...) (fprintf(stderr, "switch: " __VA_ARGS__), fputc('\n', stderr))

static long env_long(const char *name, long fallback) {
    const char *v = getenv(name);
    if (!v || !*v)
        return fallback;
    return strtol(v, NULL, 10);
}

// ---------------------------------------------------------------------------------------------
// Clocks.

typedef struct {
    const char *name;
    PcvModule mod;
    PcvModuleId id;
    u32 cap_hz, boost_hz;
    u32 want_hz, old_hz;
    _Atomic u32 kept_hz; // what was set and is kept; 0 = given up or never set
    bool open;
    int fights;
    u64 fight_t0;
    ClkrstSession session;
} Clock;

static Clock clocks[3] = {
    {"CPU", PcvModule_CpuBus, PcvModuleId_CpuBus, 1785000000u, 1785000000u},
    {"GPU", PcvModule_GPU, PcvModuleId_GPU, 921600000u, 768000000u},
    {"memory", PcvModule_EMC, PcvModuleId_EMC, 1600000000u, 1600000000u},
};
static int use_clkrst = -1; // 1 clkrst, 0 pcv, -1 not up
static bool docked_only;
static _Atomic bool stopping;
static Thread keeper;
static bool keeper_up;
static AppletHookCookie hook;

static Result clock_read(Clock *c, u32 *hz) {
    return use_clkrst ? clkrstGetClockRate(&c->session, hz) : pcvGetClockRate(c->mod, hz);
}

static Result clock_set(Clock *c, u32 hz) {
    return use_clkrst ? clkrstSetClockRate(&c->session, hz) : pcvSetClockRate(c->mod, hz);
}

// The highest listed rate not above `want` (`want` itself when there is no list).
static u32 clock_pick(Clock *c, u32 want) {
    u32 rates[64], best = 0;
    s32 n = 0;
    PcvClockRatesListType type;
    Result rc = use_clkrst ? clkrstGetPossibleClockRates(&c->session, rates, 64, &type, &n)
                           : pcvGetPossibleClockRates(c->mod, rates, 64, &type, &n);
    if (R_FAILED(rc) || n <= 0 || type != PcvClockRatesListType_Discrete)
        return want;
    for (s32 k = 0; k < n; ++k)
        if (rates[k] <= want && rates[k] > best)
            best = rates[k];
    return best ? best : want;
}

// Whether another process serves `name` (sys-clk's own test: registering it is refused).
static bool service_running(const char *name) {
    Handle h;
    Result rc = smRegisterService(&h, smEncodeName(name), false, 1);
    if (R_SUCCEEDED(rc)) {
        smUnregisterService(smEncodeName(name));
        svcCloseHandle(h);
        return false;
    }
    return rc == MAKERESULT(21, 4); // sm: AlreadyRegistered
}

static bool is_docked(void) { return appletGetOperationMode() == AppletOperationMode_Console; }

// An applet event since the keeper last looked (focus, dock, performance mode, resume).
static _Atomic bool applet_event;

static void on_applet(AppletHookType type, void *param) {
    (void)param;
    if (type == AppletHookType_OnFocusState || type == AppletHookType_OnOperationMode ||
        type == AppletHookType_OnPerformanceMode || type == AppletHookType_OnResume)
        atomic_store(&applet_event, true);
}

// Puts the clocks back after the system resets them (dock/undock, sleep, HOME): every second while
// in focus, every 250 ms for 5 s after an applet event. High priority: busy game threads on its
// core starved it at the lowest (FlatOut 2). It sleeps in 250 ms steps (svcSleepThread): the first
// console runs showed no timed wake-up from waiting on a user event with a timeout.
static void keep_clocks(void *arg) {
    (void)arg;
    unsigned said = 0, fast = 0, step = 0;
    int mode = -1;
    u64 freq = armGetSystemTickFreq();
    while (!atomic_load(&stopping)) {
        svcSleepThread(250000000ll);
        if (atomic_exchange(&applet_event, false))
            fast = 20;
        else if (fast)
            --fast;
        // Slow pace: every fourth step (1 s).
        if (!fast && ++step % 4 != 0)
            continue;
        if (atomic_load(&stopping) || appletGetFocusState() != AppletFocusState_InFocus)
            continue;
        bool docked = is_docked();
        if ((int)docked != mode) {
            mode = docked;
            LOG("clocks: %s, %s", docked ? "docked" : "handheld",
                docked_only && !docked ? "the system's clocks" : "clocks boosted");
        }
        if (docked_only && !docked)
            continue;
        for (int i = 0; i < 3; ++i) {
            Clock *c = &clocks[i];
            u32 kept = atomic_load(&c->kept_hz), hz = 0;
            if (!kept || R_FAILED(clock_read(c, &hz)) || hz == kept)
                continue;
            if (hz > kept) {
                LOG("clocks: %s raised to %u MHz by someone else: left to them", c->name, hz / 1000000u);
                atomic_store(&c->kept_hz, 0);
                continue;
            }
            // The system's resets come with an applet event (fast > 0); one without is another program.
            u64 now = armGetSystemTick();
            if (!fast) {
                if (!c->fights || now - c->fight_t0 > 30 * freq) {
                    c->fights = 0;
                    c->fight_t0 = now;
                }
                if (++c->fights > 5) {
                    LOG("clocks: %s keeps going back to %u MHz: another clock tool runs, left to it", c->name,
                        hz / 1000000u);
                    atomic_store(&c->kept_hz, 0);
                    continue;
                }
            }
            clock_set(c, kept);
            if (said++ < 8)
                LOG("clocks: %s was reset to %u MHz, back to %u MHz", c->name, hz / 1000000u, kept / 1000000u);
        }
    }
}

static u32 asked_hz(long mhz, bool boost, const Clock *c) {
    u64 hz = mhz > 0 ? (u64)mhz * 1000000u : (boost ? c->boost_hz : 0);
    return (u32)(hz > c->cap_hz ? c->cap_hz : hz);
}

static void clocks_start(void) {
    bool boost = env_long("NVRS_SWITCH_BOOST", 1) != 0;
    clocks[0].want_hz = asked_hz(env_long("NVRS_SWITCH_CPU_MHZ", 0), boost, &clocks[0]);
    clocks[1].want_hz = asked_hz(env_long("NVRS_SWITCH_GPU_MHZ", 0), boost, &clocks[1]);
    clocks[2].want_hz = asked_hz(env_long("NVRS_SWITCH_MEM_MHZ", 0), boost, &clocks[2]);
    if (!clocks[0].want_hz && !clocks[1].want_hz && !clocks[2].want_hz) {
        LOG("clocks: the system's (NVRS_SWITCH_BOOST=0)");
        return;
    }
    docked_only = env_long("NVRS_SWITCH_BOOST_DOCKED_ONLY", 0) != 0;
    const char *manager = service_running("hoc:clk") ? "Horizon OC" : service_running("sys:clk") ? "sys-clk" : NULL;
    if (manager && !env_long("NVRS_SWITCH_CLOCK_FORCE", 0)) {
        LOG("clocks: %s is running: clocks left to its profile (NVRS_SWITCH_CLOCK_FORCE=1 overrides)", manager);
        return;
    }
    if (hosversionAtLeast(8, 0, 0) && R_SUCCEEDED(clkrstInitialize()))
        use_clkrst = 1;
    else if (R_SUCCEEDED(pcvInitialize()))
        use_clkrst = 0;
    else {
        LOG("clocks: neither clkrst nor pcv is available: clocks unchanged");
        return;
    }
    bool docked = is_docked();
    for (int i = 0; i < 3; ++i) {
        Clock *c = &clocks[i];
        if (!c->want_hz)
            continue;
        if (use_clkrst) {
            Result rc = clkrstOpenSession(&c->session, c->id, 3);
            if (R_FAILED(rc)) {
                LOG("clocks: %s: no clkrst session (0x%X)", c->name, rc);
                continue;
            }
            c->open = true;
        }
        clock_read(c, &c->old_hz);
        u32 hz = clock_pick(c, c->want_hz);
        if (docked_only && !docked) {
            atomic_store(&c->kept_hz, hz); // the keeper sets it once docked
            LOG("clocks: %s %u MHz now, %u MHz when docked", c->name, c->old_hz / 1000000u, hz / 1000000u);
            continue;
        }
        if (c->old_hz >= hz) {
            LOG("clocks: %s already at %u MHz (asked %u): left alone", c->name, c->old_hz / 1000000u,
                c->want_hz / 1000000u);
            continue;
        }
        Result rc = clock_set(c, hz);
        u32 now = 0;
        clock_read(c, &now);
        if (R_SUCCEEDED(rc))
            atomic_store(&c->kept_hz, now ? now : hz);
        LOG("clocks: %s %u -> %u MHz (asked %u)%s", c->name, c->old_hz / 1000000u, now / 1000000u,
            c->want_hz / 1000000u, R_FAILED(rc) ? " -- refused" : "");
    }
    appletHook(&hook, on_applet, NULL);
    if (R_SUCCEEDED(threadCreate(&keeper, keep_clocks, NULL, NULL, 0x4000, NX_WATCHER_PRIORITY, NX_WATCHER_CORE)) &&
        R_SUCCEEDED(threadStart(&keeper)))
        keeper_up = true;
}

// The clocks as they were before; at exit and on a crash.
static void clocks_stop(void) {
    if (use_clkrst < 0)
        return;
    atomic_store(&stopping, true);
    appletUnhook(&hook);
    if (keeper_up) {
        threadWaitForExit(&keeper);
        threadClose(&keeper);
        keeper_up = false;
    }
    for (int i = 0; i < 3; ++i)
        if (atomic_load(&clocks[i].kept_hz) && clocks[i].old_hz)
            clock_set(&clocks[i], clocks[i].old_hz);
    for (int i = 0; i < 3; ++i)
        if (clocks[i].open)
            clkrstCloseSession(&clocks[i].session);
    if (use_clkrst)
        clkrstExit();
    else
        pcvExit();
    use_clkrst = -1;
    LOG("clocks: given back");
}

// ---------------------------------------------------------------------------------------------
// The log: the system at the start, a status line every few seconds.

static u64 memory_info(InfoType type) {
    u64 v = 0;
    svcGetInfo(&v, type, CUR_PROCESS_HANDLE, 0);
    return v;
}

static const char *applet_name(AppletType t) {
    switch (t) {
    case AppletType_Application:
        return "application (title takeover)";
    case AppletType_SystemApplication:
        return "system application";
    case AppletType_LibraryApplet:
        return "library applet (album: about 400 MB, too little for the game; start it with title takeover)";
    case AppletType_OverlayApplet:
        return "overlay applet";
    case AppletType_SystemApplet:
        return "system applet";
    default:
        return "unknown";
    }
}

static void report_start(void) {
    u32 v = hosversionGet();
    LOG("system %u.%u.%u%s, %s, %s", HOSVER_MAJOR(v), HOSVER_MINOR(v), HOSVER_MICRO(v),
        hosversionIsAtmosphere() ? " (Atmosphere)" : "", applet_name(appletGetAppletType()),
        is_docked() ? "docked" : "handheld");
    LOG("memory: %lu MiB for the program", (unsigned long)(memory_info(InfoType_TotalMemorySize) >> 20));
}

// nx_shim.c: the log, written without the C library (`wait` false: without its lock when busy),
// and how much of it is written.
extern void nx_log_append(const char *ptr, size_t len, bool wait);
extern s64 nx_log_size(void);

static Thread status_thread;
static bool status_up;
static _Atomic bool status_stopping;

// logs/status.log: the status thread's own file, through its own handle, so nothing another
// thread holds (the log's lock, its file) can keep a status line from being written.
static FsFile status_file;
static s64 status_offset;
static _Atomic bool status_file_open;

static void status_write(const char *line, int n) {
    if (n <= 0 || !atomic_load(&status_file_open))
        return;
    if (R_SUCCEEDED(fsFileWrite(&status_file, status_offset, line, (u64)n, FsWriteOption_Flush)))
        status_offset += n;
}

// A status line every `arg` seconds (its first at once), sleeping in 250 ms steps so it ends at
// once when asked. Each line is written first with only what needs no other service (time, the
// count, how far the main log got), then the clocks are read and written on a line of their own:
// a status.log whose lines stop at a clock line says the clock service held the thread.
static void status_loop(void *arg) {
    // The game's progress every second (a stop is placed to the second), the clocks every `arg`.
    u64 every = 4, clocks_every = (u64)(uintptr_t)arg, steps = 0, count = 0;
    u64 start = armGetSystemTick();
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    const char *path = "/switch/nv-rs/logs/status.log";
    if (sd) {
        fsFsDeleteFile(sd, path);
        fsFsCreateFile(sd, path, 0, 0);
    }
    if (!sd || R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Write | FsOpenMode_Append, &status_file))) {
        LOG("status line: logs/status.log could not be made");
        return;
    }
    atomic_store(&status_file_open, true);
    char line[160];
    status_write(line, snprintf(line, sizeof line, "status line every %lu s, on core %u\n",
                                (unsigned long)(uintptr_t)arg, svcGetCurrentProcessorNumber()));
    LOG("status line every %lu s in logs/status.log", (unsigned long)(uintptr_t)arg);
    while (!atomic_load(&status_stopping)) {
        svcSleepThread(250000000ll);
        if (++steps % every != 0 || atomic_load(&status_stopping))
            continue;
        unsigned long secs = (unsigned long)(armTicksToNs(armGetSystemTick() - start) / 1000000000ull);
        status_write(line, snprintf(line, sizeof line, "%lus: status %lu, game.log %ld bytes\n", secs,
                                    (unsigned long)++count, (long)nx_log_size()));
        if (count % clocks_every != 0)
            continue;
        u32 hz[3] = {0, 0, 0};
        if (use_clkrst >= 0)
            for (int i = 0; i < 3; ++i)
                if (clocks[i].open || use_clkrst == 0)
                    clock_read(&clocks[i], &hz[i]);
        status_write(line, snprintf(line, sizeof line, "%lus: CPU %u, GPU %u, memory %u MHz, %s\n", secs,
                                    hz[0] / 1000000u, hz[1] / 1000000u, hz[2] / 1000000u,
                                    is_docked() ? "docked" : "handheld"));
    }
}

static void status_end(void) {
    if (!status_up)
        return;
    atomic_store(&status_stopping, true);
    threadWaitForExit(&status_thread);
    threadClose(&status_thread);
    status_up = false;
}

// ---------------------------------------------------------------------------------------------
// Crashes: the fault and a backtrace into the log, the clocks given back, then the process ends.

extern char __start__[];

// libnx calls this for a CPU exception in any thread (an abort, a bad access), on its own stack.
alignas(16) u8 __nx_exception_stack[0x4000];
u64 __nx_exception_stack_size = sizeof(__nx_exception_stack);
u32 __nx_exception_ignoredebug = 1;

static bool readable(u64 p) { return p >= 0x1000 && (p & 7) == 0; }

// nx_shim.c: the log, written without the C library (and, from here, without waiting for its
// lock, which the crashed thread may hold).
extern void nx_log_append(const char *ptr, size_t len, bool wait);

static void crash_line(const char *fmt, ...) {
    static char line[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if ((size_t)n >= sizeof line)
        n = (int)sizeof line - 1;
    nx_log_append(line, (size_t)n, false);
    // And into status.log, through its own handle: the report survives a main log that cannot
    // be written.
    status_write(line, n);
}

static void crash_backtrace(u64 fp, u64 base) {
    for (int depth = 0; depth < 48 && readable(fp); ++depth) {
        u64 *frame = (u64 *)(uintptr_t)fp;
        u64 next = frame[0], ret = frame[1];
        if (!ret)
            break;
        crash_line("switch:   +0x%lx\n", (unsigned long)(ret - base));
        if (next <= fp)
            break;
        fp = next;
    }
}

static _Atomic unsigned crashes;

void __libnx_exception_handler(ThreadExceptionDump *ctx) {
    // libnx has one exception stack and one register dump for the whole process. A second
    // thread that faults while the first reports (several shader workers hitting one bug) waits
    // here for the first to end the process: ending it at once lost every report of the console
    // runs that stopped 9 s in. One that faults while reporting (the very first console run
    // looped so) ends it.
    unsigned which = atomic_fetch_add(&crashes, 1);
    if (which > 0) {
        if (which > 16)
            svcExitProcess();
        for (;;)
            svcSleepThread(1000000000ll);
    }
    // Out of the shared dump before another thread's fault overwrites it.
    static ThreadExceptionDump first;
    first = *ctx;
    ctx = &first;
    u64 thread = 0;
    svcGetThreadId(&thread, CUR_THREAD_HANDLE);
    u64 base = (u64)(uintptr_t)__start__;
    crash_line("\nswitch: CRASH: exception 0x%x at pc 0x%lx (nv-rs.elf +0x%lx), fault address 0x%lx, esr 0x%x, "
               "thread %lu on core %u\n",
               ctx->error_desc, (unsigned long)ctx->pc.x, (unsigned long)(ctx->pc.x - base),
               (unsigned long)ctx->far.x, ctx->esr, (unsigned long)thread, svcGetCurrentProcessorNumber());
    crash_line("switch: lr 0x%lx (+0x%lx) sp 0x%lx fp 0x%lx; program at 0x%lx\n", (unsigned long)ctx->lr.x,
               (unsigned long)(ctx->lr.x - base), (unsigned long)ctx->sp.x, (unsigned long)ctx->fp.x,
               (unsigned long)base);
    for (int i = 0; i < 29; i += 4)
        crash_line("switch: x%-2d %016lx %016lx %016lx %016lx\n", i, (unsigned long)ctx->cpu_gprs[i].x,
                   (unsigned long)(i + 1 < 29 ? ctx->cpu_gprs[i + 1].x : 0),
                   (unsigned long)(i + 2 < 29 ? ctx->cpu_gprs[i + 2].x : 0),
                   (unsigned long)(i + 3 < 29 ? ctx->cpu_gprs[i + 3].x : 0));
    // The frame records (x29 chain): Rust keeps frame pointers on this target.
    crash_line("switch: backtrace (addr2line -f -C -e nv-rs.elf with these offsets):\n");
    crash_line("switch:   +0x%lx\n", (unsigned long)(ctx->pc.x - base));
    crash_line("switch:   +0x%lx (lr)\n", (unsigned long)(ctx->lr.x - base));
    crash_backtrace(ctx->fp.x, base);
    clocks_stop();
    svcExitProcess();
}

// abort() and _exit() (-Wl,--wrap=abort,--wrap=_exit in the target's link arguments): on libnx
// both end the NRO at once, back to the homebrew loader, which unmaps its code under the threads
// still running; they then fault in the loader's place, and nothing says who ended it (the
// console runs that stopped 5 to 9 s in, with no message, no exit hooks run). Who called is
// written to the log and to status.log, without locks, before the call goes on.
void __real_abort(void) __attribute__((noreturn));
void __real__exit(int code) __attribute__((noreturn));

static void ending(const char *how, int code) {
    u64 base = (u64)(uintptr_t)__start__;
    u64 thread = 0;
    svcGetThreadId(&thread, CUR_THREAD_HANDLE);
    crash_line("\nswitch: %s(%d) on thread %lu: the program ends here, called from (offsets into nv-rs.elf):\n",
               how, code, (unsigned long)thread);
    crash_line("switch:   +0x%lx\n", (unsigned long)((u64)(uintptr_t)__builtin_return_address(1) - base));
    crash_backtrace((u64)(uintptr_t)__builtin_frame_address(1), base);
}

void __wrap_abort(void) {
    ending("abort", 0);
    clocks_stop();
    __real_abort();
}

void __wrap__exit(int code) {
    ending("_exit", code);
    __real__exit(code);
}

// The caller's backtrace into the log as offsets into nv-rs.elf: viewer/src/switch.rs's panic hook.
__attribute__((noinline)) void nx_log_backtrace(void) {
    u64 base = (u64)(uintptr_t)__start__;
    u64 fp = (u64)(uintptr_t)__builtin_frame_address(0);
    fprintf(stderr, "switch: backtrace (addr2line -f -C -e nv-rs.elf with these offsets):\n");
    for (int depth = 0; depth < 48 && readable(fp); ++depth) {
        u64 *frame = (u64 *)(uintptr_t)fp;
        u64 next = frame[0], ret = frame[1];
        if (!ret)
            break;
        fprintf(stderr, "switch:   +0x%lx\n", (unsigned long)(ret - base));
        if (next <= fp)
            break;
        fp = next;
    }
    fflush(stderr);
}

// ---------------------------------------------------------------------------------------------

// nx_pad.c: no rumble left running.
extern void nx_pad_stop(void);

static void at_exit(void) {
    status_end();
    nx_pad_stop();
    clocks_stop();
}

// nx_screen_test.c: env.txt's NVRS_SWITCH_SCREEN_TEST=1.
extern void nx_screen_test(void);
// nx_cores.c: the forwarder's four-core NPDM and the threads' cores.
extern void nx_cores_start(void);

// viewer/src/switch.rs: after the log is open and env.txt read.
void nx_switch_start(void) {
    report_start();
    nx_cores_start();
    if (env_long("NVRS_SWITCH_SCREEN_TEST", 0))
        nx_screen_test();
    clocks_start();
    long seconds = env_long("NVRS_SWITCH_STATUS_SECONDS", 10);
    if (seconds > 0) {
        // Above the game's threads (NX_WATCHER_PRIORITY).
        if (R_SUCCEEDED(threadCreate(&status_thread, status_loop, (void *)(uintptr_t)seconds, NULL, 0x4000, NX_WATCHER_PRIORITY,
                                     NX_WATCHER_CORE)) &&
            R_SUCCEEDED(threadStart(&status_thread)))
            status_up = true;
        else
            LOG("status line: its thread could not start");
    }
    atexit(at_exit);
}
