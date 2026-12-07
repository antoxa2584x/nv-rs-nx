// The Switch's sound output for the game's mixer (crates/ds-mix/src/sound_out.rs, `mod device`
// for horizon): libnx's audout, the system's 48 kHz stereo of 16-bit samples, fed a few short
// buffers at a time by the mixer's thread. One thread opens it, fills it and closes it.
#include <malloc.h>
#include <stdbool.h>
#include <string.h>
#include <switch.h>

// Buffers of 1024 frames (21 ms), four of them queued: about 85 ms ahead of the speakers, enough
// for a frame of the game's that takes long, little enough for the sounds to keep to the picture.
#define NX_AUDIO_BUFFERS 4
#define NX_AUDIO_FRAMES 1024
#define NX_AUDIO_BYTES (NX_AUDIO_FRAMES * 2 * sizeof(s16))

static AudioOutBuffer buffers[NX_AUDIO_BUFFERS];
static AudioOutBuffer *free_buffers[NX_AUDIO_BUFFERS];
static int free_count;
static AudioOutBuffer *filling;
static s16 *memory;
static bool opened, started;

void nx_audio_close(void);

// Opens the output: true with its rate and channels, false when there is none.
bool nx_audio_open(u32 *rate, u32 *channels) {
    if (R_FAILED(audoutInitialize()))
        return false;
    opened = true;
    memory = memalign(0x1000, NX_AUDIO_BYTES * NX_AUDIO_BUFFERS);
    if (!memory || audoutGetChannelCount() != 2 || R_FAILED(audoutStartAudioOut())) {
        nx_audio_close();
        return false;
    }
    started = true;
    memset(memory, 0, NX_AUDIO_BYTES * NX_AUDIO_BUFFERS);
    for (int i = 0; i < NX_AUDIO_BUFFERS; i++) {
        buffers[i] = (AudioOutBuffer){
            .buffer = (u8 *)memory + i * NX_AUDIO_BYTES,
            .buffer_size = NX_AUDIO_BYTES,
            .data_size = NX_AUDIO_BYTES,
        };
        free_buffers[i] = &buffers[i];
    }
    free_count = NX_AUDIO_BUFFERS;
    *rate = audoutGetSampleRate();
    *channels = 2;
    return true;
}

// The next buffer to fill, interleaved stereo, `*frames` frames; waits up to `timeout_ns` for the
// system to give one back, and answers null when none came back in time.
s16 *nx_audio_next(u32 *frames, u64 timeout_ns) {
    if (!free_count) {
        AudioOutBuffer *released = NULL;
        u32 count = 0;
        if (R_FAILED(audoutWaitPlayFinish(&released, &count, timeout_ns)) || !released || !count)
            return NULL;
        free_buffers[free_count++] = released;
    }
    filling = free_buffers[--free_count];
    *frames = NX_AUDIO_FRAMES;
    return filling->buffer;
}

// Queues the buffer filled.
void nx_audio_submit(void) {
    if (!filling)
        return;
    armDCacheFlush(filling->buffer, filling->buffer_size);
    if (R_FAILED(audoutAppendAudioOutBuffer(filling)))
        free_buffers[free_count++] = filling;
    filling = NULL;
}

void nx_audio_close(void) {
    if (started)
        audoutStopAudioOut();
    if (opened)
        audoutExit();
    free(memory);
    memory = NULL;
    filling = NULL;
    free_count = 0;
    opened = started = false;
}

// The sound thread's priority: above the game's threads (0x3B), so that a busy game never keeps
// the speakers waiting; it mixes about a millisecond every 21 and waits the rest.
void nx_audio_thread_priority(void) {
    svcSetThreadPriority(CUR_THREAD_HANDLE, 0x2C);
}
