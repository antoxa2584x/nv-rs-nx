// What nv-rs needs from C on the Switch (Horizon, devkitA64's newlib and libnx) that the C library
// does not give: compiled by viewer/build.rs for the horizon target only, and linked as an object.
// switch/README.md says why each part is here.
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iosupport.h>
#include <sys/types.h>
#include <unistd.h>
#include <switch.h>

// Rust's std: HashMap keys (getrandom), from libnx's CSPRNG.
ssize_t getrandom(void *buf, size_t len, unsigned int flags) {
    (void)flags;
    randomGet(buf, len);
    return (ssize_t)len;
}

// Rust's std: the page size and the processor count. An application gets cores 0 to 2 (core 3 is
// the system's).
long sysconf(int name) {
    switch (name) {
    case _SC_PAGESIZE:
        return 0x1000;
    case _SC_NPROCESSORS_ONLN:
    case _SC_NPROCESSORS_CONF:
        return 3;
#ifdef _SC_THREAD_STACK_MIN
    case _SC_THREAD_STACK_MIN:
        return 0x4000;
#endif
    default:
        errno = EINVAL;
        return -1;
    }
}

// Rust's std: FileExt::read_at. newlib on the Switch has no pread: the file's position moved,
// read, and put back, under one lock so two callers do not interleave (a read through the same
// file at the same time from elsewhere could still see the moved position).
static pthread_mutex_t nx_pread_lock = PTHREAD_MUTEX_INITIALIZER;

ssize_t pread(int fd, void *buf, size_t count, off_t offset) {
    pthread_mutex_lock(&nx_pread_lock);
    off_t was = lseek(fd, 0, SEEK_CUR);
    ssize_t r = -1;
    if (was >= 0 && lseek(fd, offset, SEEK_SET) == offset) {
        r = read(fd, buf, count);
        int saved = errno;
        lseek(fd, was, SEEK_SET);
        errno = saved;
    }
    pthread_mutex_unlock(&nx_pread_lock);
    return r;
}

// mod-install's lock on its folders: one program runs at a time on the Switch, so every lock is
// granted.
int flock(int fd, int operation) {
    (void)fd;
    (void)operation;
    return 0;
}

// Rust's thread-locals. LLVM reads the thread pointer from TPIDR_EL0 (it has no -mtp=soft), while
// libnx keeps it in each thread's ThreadVars and hands it out through __aarch64_read_tp (what
// devkitA64's GCC calls), leaving TPIDR_EL0 at 0: Rust's thread-locals would land near address 0.
// TPIDR_EL0 is writable at EL0 and saved per thread by the kernel, so each thread that runs Rust
// code gets libnx's thread pointer there: the main thread before main (libnx has set its TLS up by
// the time constructors run), and every pthread before its start routine (pthread_create wrapped:
// -Wl,--wrap=pthread_create in the target's link arguments). Rust code must not run on a thread
// libnx's threadCreate made directly.
extern void *__aarch64_read_tp(void);

static inline void nx_set_rust_tp(void) {
    void *tp = __aarch64_read_tp();
    __asm__ volatile("msr tpidr_el0, %0" ::"r"(tp));
}

__attribute__((constructor(101))) static void nx_main_thread_tp(void) { nx_set_rust_tp(); }

struct nx_start {
    void *(*start)(void *);
    void *arg;
};

// The cores an application's threads may run on: 0, 1 and 2 (core 3 is the system's).
#define NX_APP_CORES 0x7
// The priority the kernel round-robins on cores 0 to 2 (its preemption priority there).
#define NX_SLICED_PRIORITY 0x3B

static void *nx_thread_entry(void *p) {
    struct nx_start s = *(struct nx_start *)p;
    free(p);
    nx_set_rust_tp();
    // libnx starts every thread on the process's default core (0), and Horizon does not share a
    // core between threads of one priority: the game's real threads, the render thread and NVK's
    // all queued on core 0 behind whichever was busy. Each new thread prefers the next core in
    // turn and may run on any of the three.
    static _Atomic unsigned next_core;
    unsigned core = atomic_fetch_add(&next_core, 1) % 3;
    svcSetThreadCoreMask(CUR_THREAD_HANDLE, (s32)core, NX_APP_CORES);
    // And the one priority the kernel time-slices on the application's cores (59, 0x3B: its
    // threads take turns every 10 ms). At any other priority a thread runs until it blocks:
    // busy threads (the start's shader preparation) kept a thread they displaced, holding the
    // log's lock, from ever running again, and the whole program stood still behind it. The
    // main thread and the watchers (nx_switch.c) stay above.
    svcSetThreadPriority(CUR_THREAD_HANDLE, NX_SLICED_PRIORITY);
    return s.start(s.arg);
}

int __real_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*start)(void *), void *arg);

// Detached threads (pthread_detach: Rust's std on every JoinHandle dropped). newlib forwards the
// detach to __syscall_thread_detach, which libnx does not have: the detach failed (ENOTSUP) and each
// detached thread that ended kept its kernel thread, its stack (2 MiB, Rust's default) and libnx's
// record of it for ever. Every sound stream starts a decoder thread (vorbisfile.rs), so after a few
// minutes of play (voices, music) threadCreate refused and the next stream stopped the game (ENOMEM).
// A thread cannot free the stack it runs on, so a detached thread still running waits in this list:
// each detach and each new thread closes those that have ended since, as pthread_join would.
// libnx's record of a pthread (newlib.c): its Thread, then the start routine's answer.
struct __pthread_t {
    Thread thr;
    void *rc;
};
extern void __libnx_free(void *p);

struct nx_detached {
    struct __pthread_t *thread;
    struct nx_detached *next;
};
static Mutex nx_detached_lock;
static struct nx_detached *nx_detached;

static bool nx_thread_ended(struct __pthread_t *t) {
    return R_SUCCEEDED(svcWaitSynchronizationSingle(t->thr.handle, 0));
}

static void nx_thread_free(struct __pthread_t *t) {
    threadClose(&t->thr);
    __libnx_free(t);
}

// Closes the detached threads that have ended.
static void nx_reap_detached(void) {
    mutexLock(&nx_detached_lock);
    for (struct nx_detached **at = &nx_detached; *at;) {
        struct nx_detached *d = *at;
        if (nx_thread_ended(d->thread)) {
            *at = d->next;
            nx_thread_free(d->thread);
            free(d);
        } else {
            at = &d->next;
        }
    }
    mutexUnlock(&nx_detached_lock);
}

int __syscall_thread_detach(struct __pthread_t *t) {
    if (!t)
        return EINVAL;
    nx_reap_detached();
    if (nx_thread_ended(t)) {
        nx_thread_free(t);
        return 0;
    }
    struct nx_detached *d = malloc(sizeof *d);
    if (!d)
        return ENOMEM;
    d->thread = t;
    mutexLock(&nx_detached_lock);
    d->next = nx_detached;
    nx_detached = d;
    mutexUnlock(&nx_detached_lock);
    return 0;
}

int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *attr, void *(*start)(void *), void *arg) {
    nx_reap_detached();
    struct nx_start *s = malloc(sizeof *s);
    if (!s)
        return EAGAIN;
    s->start = start;
    s->arg = arg;
    int r = __real_pthread_create(t, attr, nx_thread_entry, s);
    if (r != 0)
        free(s);
    return r;
}

// The program's output (standard output and error) into a file: an NRO has no terminal. Written
// through libnx's file system calls on the SD card's file system directly, not through a C file:
// the first console run lost its log (and then its crash report) when the C library's descriptor
// behind the log file stopped leading to the SD card, a write then calling a null write function
// (see `__wrap_close`).
//
// A write goes into a buffer, which a thread of its own writes to the file every 100 ms, flushed:
// written by the thread that printed, each piece of a line (Rust's standard error is not buffered:
// a formatted line comes in many pieces) cost a flushed write to the SD card, and the render thread
// stood still for 300 ms on every 600th frame, where the drawing side prints its report. The log
// is still complete up to a crash: the crash handler writes the buffer out before its report, and
// the end of the program writes it out (atexit).
#define NX_LOG_BUFFER (256 * 1024)
// The writer's priority and core: nx_switch.c's watchers' (it sleeps nearly all the time).
#define NX_LOG_WRITER_PRIORITY 0x20
#define NX_LOG_WRITER_CORE 2
static FsFile nx_log_file;
static bool nx_log_open;
static s64 nx_log_offset;
// The file and its offset (held while writing to it), and the buffer: the file's taken first.
static Mutex nx_log_file_lock;
static Mutex nx_log_lock;
static char nx_log_buffer[NX_LOG_BUFFER];
static size_t nx_log_pending;
// What the buffer held, written out with the buffer's lock let go (another thread prints meanwhile).
static char nx_log_out[NX_LOG_BUFFER];
static Thread nx_log_writer;
// No writer thread (it could not start): each write to the file at once.
static bool nx_log_direct;

static void nx_log_write_file(const char *ptr, size_t len) {
    if (len && R_SUCCEEDED(fsFileWrite(&nx_log_file, nx_log_offset, ptr, len, FsWriteOption_Flush)))
        nx_log_offset += (s64)len;
}

// The buffer to the file; the file's lock held.
static void nx_log_drain(void) {
    mutexLock(&nx_log_lock);
    size_t n = nx_log_pending;
    memcpy(nx_log_out, nx_log_buffer, n);
    nx_log_pending = 0;
    mutexUnlock(&nx_log_lock);
    nx_log_write_file(nx_log_out, n);
}

// Everything printed so far into the file (the writer thread, the end of the program).
void nx_log_flush(void) {
    if (!nx_log_open)
        return;
    mutexLock(&nx_log_file_lock);
    nx_log_drain();
    mutexUnlock(&nx_log_file_lock);
}

static void nx_log_writer_loop(void *arg) {
    (void)arg;
    for (;;) {
        svcSleepThread(100000000ll);
        nx_log_flush();
    }
}

// Appends to the log. The crash handler (nx_switch.c) calls it with `wait` false: the buffer and
// its piece go to the file at once, the locks taken only if free (the crashed thread may hold one).
void nx_log_append(const char *ptr, size_t len, bool wait) {
    if (!nx_log_open || !len)
        return;
    if (!wait) {
        bool file = mutexTryLock(&nx_log_file_lock);
        if (mutexTryLock(&nx_log_lock)) {
            nx_log_write_file(nx_log_buffer, nx_log_pending);
            nx_log_pending = 0;
            mutexUnlock(&nx_log_lock);
        }
        nx_log_write_file(ptr, len);
        if (file)
            mutexUnlock(&nx_log_file_lock);
        return;
    }
    if (nx_log_direct) {
        mutexLock(&nx_log_file_lock);
        nx_log_write_file(ptr, len);
        mutexUnlock(&nx_log_file_lock);
        return;
    }
    for (;;) {
        mutexLock(&nx_log_lock);
        if (nx_log_pending + len <= NX_LOG_BUFFER) {
            memcpy(nx_log_buffer + nx_log_pending, ptr, len);
            nx_log_pending += len;
            mutexUnlock(&nx_log_lock);
            return;
        }
        mutexUnlock(&nx_log_lock);
        // Full: written out here. A piece over half the buffer goes to the file itself, after it.
        if (len > NX_LOG_BUFFER / 2) {
            mutexLock(&nx_log_file_lock);
            nx_log_drain();
            nx_log_write_file(ptr, len);
            mutexUnlock(&nx_log_file_lock);
            return;
        }
        nx_log_flush();
    }
}

// How much of the log is printed (the status line's measure of the game's progress).
s64 nx_log_size(void) { return nx_log_offset + (s64)nx_log_pending; }

static ssize_t nx_log_write(struct _reent *r, void *fd, const char *ptr, size_t len) {
    (void)r;
    (void)fd;
    nx_log_append(ptr, len, true);
    return (ssize_t)len;
}

static const devoptab_t nx_log_device = {
    .name = "nvrslog",
    .write_r = nx_log_write,
};

// Standard output and error go to `path` on the SD card (a path without the device) from now on;
// 0, or -1 when it cannot be made.
int nx_log_to(const char *path) {
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    if (!sd)
        return -1;
    fsFsDeleteFile(sd, path);
    if (R_FAILED(fsFsCreateFile(sd, path, 0, 0)) ||
        R_FAILED(fsFsOpenFile(sd, path, FsOpenMode_Write | FsOpenMode_Append, &nx_log_file)))
        return -1;
    mutexInit(&nx_log_file_lock);
    mutexInit(&nx_log_lock);
    nx_log_offset = 0;
    nx_log_pending = 0;
    nx_log_open = true;
    devoptab_list[STD_OUT] = &nx_log_device;
    devoptab_list[STD_ERR] = &nx_log_device;
    // Registered first, so run last: after nx_switch.c's own end lines.
    atexit(nx_log_flush);
    if (R_FAILED(threadCreate(&nx_log_writer, nx_log_writer_loop, NULL, NULL, 0x4000, NX_LOG_WRITER_PRIORITY,
                              NX_LOG_WRITER_CORE)) ||
        R_FAILED(threadStart(&nx_log_writer))) {
        // No writer: every write straight to the file, as before.
        nx_log_direct = true;
        fprintf(stderr, "switch: the log's writer thread could not start: every write to the SD card at once\n");
    }
    return 0;
}

// Every close() in the program (-Wl,--wrap=close: Rust's std, Mesa's NVK, the C runtime's callers)
// passes here: the standard descriptors are never closed (the log hangs on them), and each close
// of a descriptor that is not open is said with its caller, so a component closing descriptors it
// does not own is named in the log.
int __real_close(int fd);
extern void nx_log_backtrace(void);

int __wrap_close(int fd) {
    if (fd >= 0 && fd <= 2) {
        fprintf(stderr, "switch: close(%d) of a standard descriptor refused, from:\n", fd);
        nx_log_backtrace();
        return 0;
    }
    int r = __real_close(fd);
    if (r != 0) {
        int saved = errno;
        fprintf(stderr, "switch: close(%d) of a descriptor not open (errno %d), from:\n", fd, saved);
        nx_log_backtrace();
        errno = saved;
    }
    return r;
}

// Mesa's static NVK (libvulkan.a) links its NVIDIA CUBIN reader, which uses libelf; devkitPro has
// no libelf and that path never runs on the Switch. Answers that make a caller give up.
unsigned int elf_version(unsigned int v) { (void)v; return 0; }
void *elf_memory(char *image, size_t size) { (void)image; (void)size; return NULL; }
int elf_end(void *elf) { (void)elf; return 0; }
int elf_kind(void *elf) { (void)elf; return 0; }
void *elf64_getehdr(void *elf) { (void)elf; return NULL; }
void *elf64_getshdr(void *scn) { (void)scn; return NULL; }
void *elf_getscn(void *elf, size_t idx) { (void)elf; (void)idx; return NULL; }
void *elf_nextscn(void *elf, void *scn) { (void)elf; (void)scn; return NULL; }
void *elf_getdata(void *scn, void *data) { (void)scn; (void)data; return NULL; }
int elf_getshdrstrndx(void *elf, size_t *dst) { (void)elf; if (dst) *dst = 0; return -1; }
char *elf_strptr(void *elf, size_t sec, size_t off) { (void)elf; (void)sec; (void)off; return NULL; }
int elf_errno(void) { return 0; }
const char *elf_errmsg(int err) { (void)err; return "no libelf on the Switch"; }
