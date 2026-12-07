// The Switch's controllers for the game's XInput (crates/engine-platform/src/xinput/horizon.rs):
// one player's controls, as libnx's pad reads them (the console's own Joy-Con in handheld mode,
// or player 1's Pro Controller or pair of Joy-Con), and their HD rumble. The game is one player's,
// so it is one pad: player 1 and the handheld controls read together (`padInitializeDefault`).
//
// The game's thread calls these through its XInputGetState and XInputSetState, one call at a time
// (the engine's pad source is behind its state), so the pad needs no lock.
#include <stdbool.h>
#include <string.h>
#include <switch.h>

// What horizon.rs reads: the buttons (HidNpadButton bits), the two sticks (-32767 to 32767, right
// and up positive) and whether the pad is connected.
typedef struct {
    u64 buttons;
    s32 left_x, left_y, right_x, right_y;
    bool connected;
} NxPad;

static PadState pad;
static bool pad_up;
// After the software keyboard: no buttons read until every one is let go (nx_keyboard).
static bool swallow;

// The rumble: the vibration devices of the three ways one player holds the controls (a Pro
// Controller, two Joy-Con apart, the two on the console), each two (left and right), made the
// first time they are needed.
typedef struct {
    HidNpadIdType id;
    HidNpadStyleTag style;
    HidVibrationDeviceHandle handles[2];
    bool tried, made;
} Motors;

static Motors motors[] = {
    {HidNpadIdType_Handheld, HidNpadStyleTag_NpadHandheld},
    {HidNpadIdType_No1, HidNpadStyleTag_NpadFullKey},
    {HidNpadIdType_No1, HidNpadStyleTag_NpadJoyDual},
};
// The motors last sent a rumble and its speeds (XInput's 0 to 65535), so the same rumble is not
// sent again every frame, and a rumble left running on a pad no longer used is stopped.
static Motors *rumbling;
static u16 sent_left, sent_right;

static void pad_start(void) {
    if (pad_up)
        return;
    // One player, every standard way of holding the controls.
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    padInitializeDefault(&pad);
    pad_up = true;
}

// The controls set up at the program's start, given up to a second to show as connected: Horizon
// reports them only a few reads after padConfigureInput, and the game asks once, as its interface
// starts (InterfaceManager::Initialize), whether a pad is there. Asked first by that question, the
// pad answered "not connected": the menus' &xbox; stayed 0 and they showed keys ("E) Take All").
// Whether it is connected.
bool nx_pad_start_wait(void) {
    pad_start();
    for (int i = 0; i < 60; i++) {
        padUpdate(&pad);
        if (padIsConnected(&pad))
            return true;
        svcSleepThread(16666667ll);
    }
    return false;
}

// One reading of the controls into `out`.
void nx_pad_read(NxPad *out) {
    pad_start();
    padUpdate(&pad);
    memset(out, 0, sizeof *out);
    out->connected = padIsConnected(&pad);
    if (!out->connected)
        return;
    out->buttons = padGetButtons(&pad);
    if (swallow) {
        swallow = out->buttons != 0;
        out->buttons = 0;
    }
    HidAnalogStickState l = padGetStickPos(&pad, 0), r = padGetStickPos(&pad, 1);
    out->left_x = l.x;
    out->left_y = l.y;
    out->right_x = r.x;
    out->right_y = r.y;
}

// The motors of the way the controls are held now, or none (a single Joy-Con, nothing connected).
static Motors *motors_now(void) {
    HidNpadIdType id = padIsHandheld(&pad) ? HidNpadIdType_Handheld : HidNpadIdType_No1;
    u32 styles = hidGetNpadStyleSet(id);
    for (size_t i = 0; i < sizeof motors / sizeof motors[0]; i++) {
        Motors *m = &motors[i];
        if (m->id != id || !(styles & m->style))
            continue;
        if (!m->tried) {
            m->tried = true;
            m->made = R_SUCCEEDED(hidInitializeVibrationDevices(m->handles, 2, m->id, m->style));
        }
        return m->made ? m : NULL;
    }
    return NULL;
}

static void send(Motors *m, u16 left, u16 right) {
    // XInput's left motor is the strong, low one, its right the weak, high one: HD rumble's low
    // and high bands at their usual frequencies (160 and 320 Hz), the same on both sides.
    HidVibrationValue v = {
        .amp_low = left / 65535.0f,
        .freq_low = 160.0f,
        .amp_high = right / 65535.0f,
        .freq_high = 320.0f,
    };
    HidVibrationValue values[2] = {v, v};
    hidSendVibrationValues(m->handles, values, 2);
}

// XInputSetState's two motor speeds; false when no pad can rumble.
bool nx_pad_rumble(u16 left, u16 right) {
    pad_start();
    Motors *m = motors_now();
    if (rumbling && rumbling != m)
        send(rumbling, 0, 0);
    if (!m) {
        rumbling = NULL;
        return false;
    }
    if (m != rumbling || left != sent_left || right != sent_right)
        send(m, left, right);
    rumbling = m;
    sent_left = left;
    sent_right = right;
    return true;
}

// At the end of the run: no rumble left running.
void nx_pad_stop(void) {
    if (rumbling)
        send(rumbling, 0, 0);
    rumbling = NULL;
}

// ---------------------------------------------------------------------------------------------
// The system's software keyboard (crates/engine-platform/src/switch_keyboard.rs), for the game's
// text boxes and the console: the header (the game's prompt), the starting text and the longest
// text, all UTF-8. Answers 1 with the text in `out`, 0 when the player cancelled or the keyboard
// could not open. It shows over the game and holds the calling thread until it closes. The
// buttons that closed it are still held when it is gone: the pad reads nothing until they are all
// let go, so the A that confirmed the text is not the game's A too.

int nx_keyboard(const char *header, const char *initial, u32 max_len, char *out, size_t out_len) {
    SwkbdConfig kbd;
    if (R_FAILED(swkbdCreate(&kbd, 0)))
        return 0;
    swkbdConfigMakePresetDefault(&kbd);
    swkbdConfigSetHeaderText(&kbd, header);
    swkbdConfigSetInitialText(&kbd, initial);
    swkbdConfigSetStringLenMax(&kbd, max_len);
    memset(out, 0, out_len);
    Result rc = swkbdShow(&kbd, out, out_len);
    swkbdClose(&kbd);
    swallow = true;
    return R_SUCCEEDED(rc) ? 1 : 0;
}
