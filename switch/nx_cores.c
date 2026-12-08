// Which cores nv-rs's threads run on (switch/README.md, "Speed"), started by nx_switch_start.
//
// Four cores: an application gets cores 0-2 (core 3 is the system's). Started from the release's
// forwarder (its program id, NVRS_SWITCH_FORWARDER_ID), nv-rs writes a four-core NPDM for it
// (nx_npdm.h) to sdmc:/atmosphere/contents/<id>/exefs/main.npdm, Atmosphère's ExeFS file
// replacement: from the forwarder's next start the process has all four (FNV-NX's and
// NetherSX2_nx's four-core mode, CypherNoodle/FNV-NX sdk/src/core/threading_switch.cpp). A game
// started through title takeover runs under the game's id, and nothing is written.
//
// The threads, once the cores are known:
// - the game's thread (nv-game, the one the frame waits on) alone on a core of its own, the
//   others kept off it: the kernel round-robins a core's threads of one priority (0x3B) every
//   10 ms, and the render, finishing and decoder threads took turns with it;
// - with four cores, the sound output on core 3 (the system's threads take about half of it:
//   FNV-NX's measure). The submit and finishing threads starved there on the first console run
//   (2026-12-08: encoders finished in 140-160 ms in slow frames), where FNV-NX's Banjo gained from
//   its command submission on that core (+6.4 % fps); they stay on the others;
// - every other thread on the cores left, each preferring the next in turn (nx_shim.c).
// A thread is placed by its name when it starts (qos::thread_started, crates/qos).
//
// env.txt's switches:
//   NVRS_SWITCH_FOUR_CORES=1        the forwarder's four-core NPDM written (0: removed, when it is
//                                   the one written here; three cores from its next start)
//   NVRS_SWITCH_FORWARDER_ID=019AEBCDE7C20000
//                                   the forwarder's program id (16 hex digits; empty: never write)
//   NVRS_SWITCH_GAME_CORE           the game thread's own core (default 0 with four cores; -1, the
//                                   default with three: shared with the others)
//   NVRS_SWITCH_THREAD_CORES        threads' cores by name, NAME_PREFIX=MASK,... (bits 0-3 the
//                                   cores; the process's only). Default with four cores:
//                                   "nv sound out=0x8"
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>

#include "nx_npdm.h"

#define LOG(...) (fprintf(stderr, "switch: " __VA_ARGS__), fputc('\n', stderr))

// The forwarder the releases ship (switch/README.md).
#define NX_FORWARDER_ID "019AEBCDE7C20000"
// The default named placements with four cores.
#define NX_FOUR_CORE_THREADS "nv sound out=0x8"
#define NX_NAMED_MAX 16

// The process's cores, the game thread's core (-1: none of its own), and the cores every thread
// not named takes: before nx_cores_start, an application's three.
static _Atomic unsigned process_mask = 0x7;
static _Atomic int game_core = -1;
static _Atomic unsigned others_mask = 0x7;

struct named {
    char prefix[32];
    unsigned mask;
};
static struct named named[NX_NAMED_MAX];
static int named_count;

static const char *env_or(const char *name, const char *fallback) {
    const char *v = getenv(name);
    return v ? v : fallback;
}

// "PREFIX=MASK,PREFIX=MASK": the masks within the process's cores, entries without one dropped.
static void parse_named(const char *spec, unsigned within) {
    named_count = 0;
    while (*spec && named_count < NX_NAMED_MAX) {
        const char *end = strchr(spec, ',');
        size_t len = end ? (size_t)(end - spec) : strlen(spec);
        const char *eq = memchr(spec, '=', len);
        if (eq && eq > spec && (size_t)(eq - spec) < sizeof named[0].prefix) {
            unsigned mask = (unsigned)strtoul(eq + 1, NULL, 0) & within;
            if (mask) {
                struct named *n = &named[named_count++];
                memcpy(n->prefix, spec, (size_t)(eq - spec));
                n->prefix[eq - spec] = 0;
                n->mask = mask;
            }
        }
        spec += len + (end ? 1 : 0);
    }
}

// The calling thread on `mask`, preferring its lowest core.
static bool place_current(unsigned mask) {
    return mask && R_SUCCEEDED(svcSetThreadCoreMask(CUR_THREAD_HANDLE, __builtin_ctz(mask), mask));
}

// --- the forwarder's NPDM ---------------------------------------------------------------------

// What is at `path`: 1 our NPDM, 0 nothing, -1 another file.
static int npdm_there(FsFileSystem *sd, const char *path, const u8 *ours) {
    FsFile f;
    if (R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Read, &f)))
        return 0;
    static u8 have[NX_NPDM_SIZE + 1];
    u64 read = 0;
    Result rc = fsFileRead(&f, 0, have, sizeof have, FsReadOption_None, &read);
    fsFileClose(&f);
    return R_SUCCEEDED(rc) && read == NX_NPDM_SIZE && memcmp(have, ours, NX_NPDM_SIZE) == 0 ? 1 : -1;
}

static void forwarder_npdm(void) {
    const char *id_text = env_or("NVRS_SWITCH_FORWARDER_ID", NX_FORWARDER_ID);
    u64 want = strtoull(id_text, NULL, 16), program = 0;
    if (!want || R_FAILED(svcGetInfo(&program, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0)) || program != want) {
        LOG("four cores: running as %016lX, not the forwarder %s: its NPDM left alone", (unsigned long)program,
            *id_text ? id_text : "(none)");
        return;
    }
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd)
        return;
    static u8 ours[NX_NPDM_SIZE];
    nx_four_core_npdm(program, ours);
    char dir[80], path[96];
    snprintf(dir, sizeof dir, "/atmosphere/contents/%016lX/exefs", (unsigned long)program);
    snprintf(path, sizeof path, "%s/main.npdm", dir);
    int there = npdm_there(sd, path, ours);
    if (!strtol(env_or("NVRS_SWITCH_FOUR_CORES", "1"), NULL, 10)) {
        // Off: only the file written here goes; another is someone's own.
        if (there == 1)
            LOG("four cores: off, %s %s (three cores from the forwarder's next start)", path,
                R_SUCCEEDED(fsFsDeleteFile(sd, path)) ? "removed" : "could NOT be removed");
        return;
    }
    if (there == 1) {
        LOG("four cores: the forwarder's NPDM in place (%s)", path);
        return;
    }
    if (there == -1)
        LOG("four cores: another NPDM at %s, replaced", path);
    char part[64];
    snprintf(part, sizeof part, "/atmosphere/contents/%016lX", (unsigned long)program);
    fsFsCreateDirectory(sd, "/atmosphere");
    fsFsCreateDirectory(sd, "/atmosphere/contents");
    fsFsCreateDirectory(sd, part);
    fsFsCreateDirectory(sd, dir);
    fsFsDeleteFile(sd, path);
    FsFile f;
    bool ok = R_SUCCEEDED(fsFsCreateFile(sd, path, NX_NPDM_SIZE, 0)) &&
              R_SUCCEEDED(fsFsOpenFile(sd, path, FsOpenMode_Write, &f));
    if (ok) {
        ok = R_SUCCEEDED(fsFileWrite(&f, 0, ours, NX_NPDM_SIZE, FsWriteOption_Flush));
        fsFileClose(&f);
    }
    if (ok)
        LOG("four cores: the forwarder's NPDM written (%s): all four from its next start", path);
    else
        LOG("four cores: the forwarder's NPDM could NOT be written (%s)", path);
}

// --- the threads ------------------------------------------------------------------------------

void nx_cores_start(void) {
    forwarder_npdm();
    u64 mask = 0;
    if (R_FAILED(svcGetInfo(&mask, InfoType_CoreMask, CUR_PROCESS_HANDLE, 0)) || !(mask & 0xF))
        mask = 0x7;
    unsigned process = (unsigned)mask & 0xF;
    bool four = __builtin_popcount(process) >= 4;
    // Core 3 only for the threads named to it: the system's threads use it too.
    unsigned app = four ? process & ~0x8u : process;
    long core = strtol(env_or("NVRS_SWITCH_GAME_CORE", four ? "0" : "-1"), NULL, 10);
    unsigned others = app;
    if (core >= 0 && core < 4 && (process & (1u << core)) && (app & ~(1u << core)))
        others = app & ~(1u << core);
    else
        core = -1;
    parse_named(env_or("NVRS_SWITCH_THREAD_CORES", four ? NX_FOUR_CORE_THREADS : ""), process);
    atomic_store(&process_mask, process);
    atomic_store(&game_core, (int)core);
    atomic_store(&others_mask, others);
    // This (main) thread handles HOME and sleeps: off the game's core too.
    if (core >= 0)
        place_current(others);
    char game[16] = "any of them";
    if (core >= 0)
        snprintf(game, sizeof game, "core %ld alone", core);
    LOG("cores: the process has 0x%X; the game thread on %s, other threads on 0x%X, %d named placement%s",
        process, game, others, named_count, named_count == 1 ? "" : "s");
    for (int i = 0; i < named_count; ++i)
        LOG("cores:   \"%s...\" on 0x%X", named[i].prefix, named[i].mask);
}

// A new thread (nx_shim.c, before its start routine): the cores of the threads not named, each
// new one preferring the next of them in turn (libnx starts every thread on core 0).
void nx_cores_new_thread(void) {
    static _Atomic unsigned next;
    unsigned mask = atomic_load(&others_mask), turn = atomic_fetch_add(&next, 1) % __builtin_popcount(mask);
    int core = 0;
    for (unsigned left = mask;; left &= left - 1) {
        core = __builtin_ctz(left);
        if (turn-- == 0)
            break;
    }
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, core, mask);
}

// A thread of the port's naming itself (qos::thread_started): the game's thread on its core, a
// named one on its cores; the others keep nx_cores_new_thread's.
void nx_thread_named(const char *name, size_t len) {
    int core = atomic_load(&game_core);
    if (core >= 0 && len == 7 && memcmp(name, "nv-game", 7) == 0) {
        place_current(1u << core);
        return;
    }
    for (int i = 0; i < named_count; ++i) {
        size_t n = strlen(named[i].prefix);
        if (n <= len && memcmp(name, named[i].prefix, n) == 0) {
            place_current(named[i].mask);
            return;
        }
    }
}
