/* s3ePointer, s3eKeyboard, s3eAccelerometer.
 *
 * The game only imports the callback-registration side of s3ePointer, so
 * touches are delivered as events: each s3eDeviceYield samples the
 * platform and calls the registered callbacks for every change.
 *
 * s3ePointerCallback: 0 BUTTON_EVENT, 1 MOTION_EVENT, 2 TOUCH_EVENT,
 * 3 TOUCH_MOTION_EVENT. Event structs as in s3ePointer.h.
 *
 * Supercow accepts touches for movement, jump, look-down and pause. Detect
 * the source of the input before turning physical controls into touches.
 */
#include "s3e/s3e_internal.h"
#include "platform/platform.h"
#include "loader/s3e_loader.h"

#include <stdio.h>
#include <string.h>

typedef struct { int32_t button, pressed, x, y; } s3ePointerEvent;
typedef struct { int32_t x, y; } s3ePointerMotionEvent;
typedef struct { uint32_t id, pressed; int32_t x, y; } s3ePointerTouchEvent;
typedef struct { uint32_t id; int32_t x, y; } s3ePointerTouchMotionEvent;
typedef struct { int32_t key, pressed; } s3eKeyboardEvent;

static struct { s3eCallback fn; void *ud; } s_ptr_cb[4], s_key_cb[2];
static sf_input s_prev;
static uint8_t s_keys[256];   /* no Vita button is a key any more: all zero */

static void fire(s3eCallback fn, void *ud, void *ev)
{
    if (fn)
        fn(ev, ud);
}

static int find_touch(const sf_input *in, int id)
{
    int i;
    for (i = 0; i < in->touch_count; i++)
        if (in->touch[i].id == id)
            return i;
    return -1;
}

/* --- virtual touches ------------------------------------------------------ */

#define CONTROLS_VERSION 6
#define CONTROLS_COMPATIBLE 2
/* The game clears 120 bytes for ten (x,y,down) records. Its touch and
 * motion handlers index those records directly with id * 12. */
#define SC_TOUCH_SLOTS 10
#define VPAD_ID 256   /* Vita touch IDs are unsigned bytes */
#define CURSOR_ID (VPAD_ID + 5)   /* distinct from real fingers and the gameplay pad */
static int s_joy_x = 137, s_joy_y = 405, s_joy_r = 65, s_deadzone = 40;

static int s_touch_controls;   /* legacy atlas option, independent of Supercow */
static int s_cheats = 1;       /* cheats panel and unlimited energy (patches.c) */
static int s_remove_online = 1; /* no online pop-ups (quests.c) */

static void ensure_controls(void);

int sf_touch_controls_shown(void)
{
    ensure_controls();
    return s_touch_controls;
}

int sf_option_cheats(void)
{
    ensure_controls();
    return s_cheats;
}

int sf_option_remove_online(void)
{
    ensure_controls();
    return s_remove_online;
}

static void controls_path(char *path, size_t n)
{
    snprintf(path, n, "%s/controls.txt", sf_data_dir);
}

static void save_controls(void)
{
    char path[300];
    FILE *f;

    controls_path(path, sizeof(path));
    if (!(f = fopen(path, "w")))
        return;
    fprintf(f, "# Supercow Vita controls (960x544)\n"
               "# See config.txt for auto_controls and hide_arrows. SELECT changes FPS.\n"
               "version = %d\n"
               "# The fourth value is the left stick deadzone (0-127).\n"
               "joystick = %d %d %d %d\n"
               "# Legacy compatibility options\n"
               "touch_controls = %d\ncheats = %d\nremove_online = %d\n",
            CONTROLS_VERSION, s_joy_x, s_joy_y, s_joy_r, s_deadzone,
            s_touch_controls, s_cheats, s_remove_online);
    fclose(f);
}

/* Keep compatible legacy controls files as-is, including custom entries. */
static void load_controls(void)
{
    char path[300], line[128];
    FILE *f;
    int x, y, version = 0;

    controls_path(path, sizeof(path));
    if ((f = fopen(path, "r"))) {
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, " version = %d", &x) == 1)
                version = x;
        rewind(f);
    }
    if (!f || version < CONTROLS_COMPATIBLE) {
        if (f)
            fclose(f);
        save_controls();
        LOGI("controls: wrote defaults to %s", path);
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        int r, dz;
        if (line[0] == '#')
            continue;
        if (sscanf(line, " touch_controls = %d", &x) == 1) {
            s_touch_controls = x != 0;
            continue;
        }
        /* Before version 4 cheats were off unless asked for. */
        if (sscanf(line, " cheats = %d", &x) == 1) {
            if (version >= 4)
                s_cheats = x != 0;
            continue;
        }
        if (sscanf(line, " remove_online = %d", &x) == 1) {
            s_remove_online = x != 0;
            continue;
        }
        if (sscanf(line, " joystick = %d %d %d %d", &x, &y, &r, &dz) == 4) {
            s_joy_x = x; s_joy_y = y; s_joy_r = r; s_deadzone = dz < 0 ? 0 : dz > 127 ? 127 : dz;
            continue;
        }
    }
    fclose(f);
    LOGI("controls: loaded %s (deadzone=%d)", path, s_deadzone);
}

/* Loaded on first use: s3eFileOpen asks whether to hide the controls'
 * textures before the first input poll. */
static void ensure_controls(void)
{
    static int loaded;
    if (!loaded) {
        loaded = 1;
        load_controls();
    }
}

static void add_touch(sf_input *in, int id, int x, int y)
{
    if (in->touch_count < SC_TOUCH_SLOTS && in->touch_count < SF_MAX_TOUCH) {
        in->touch[in->touch_count].id = id;
        in->touch[in->touch_count].x = x;
        in->touch[in->touch_count].y = y;
        in->touch_count++;
    }
}

extern void sc_toggle_fps(void);
extern void sc_ime_poll(void);
extern int sc_ime_is_active(void);

int sc_controls_hidden;
static int sc_stick_dir;

/* Only a fresh press or a deliberate drag changes modes. A held pad must
 * not undo the first tap, and a stationary finger must not undo a button. */
static void sc_input_source(const sf_input *in)
{
    static int ready, auto_mode;
    static sf_input fingers;
    int dir = sc_stick_dir, release = s_deadzone * 3 / 4;
    int touch = 0, physical, was_hidden;

    if (!ready) {
        auto_mode = sc_get_auto_controls();
        sc_controls_hidden = sc_get_hide_arrows();
        LOGI("SC_HUD: auto=%d hidden=%d", auto_mode, sc_controls_hidden);
        ready = 1;
    }
    if (in->lx < -s_deadzone) dir = -1;
    else if (in->lx > s_deadzone) dir = 1;
    else if (dir * in->lx <= release) dir = 0;
    physical = (dir && dir != sc_stick_dir) ||
               (in->buttons & ~s_prev.buttons & ~SF_BTN_SELECT);
    sc_stick_dir = dir;
    if (!auto_mode) return;

    for (int i = 0; i < in->touch_count; ++i) {
        int j = find_touch(&fingers, in->touch[i].id);
        if (j < 0) { touch = 1; break; }
        int dx = in->touch[i].x - fingers.touch[j].x;
        int dy = in->touch[i].y - fingers.touch[j].y;
        if (dx * dx + dy * dy >= 64) { touch = 1; break; }
    }
    /* Keep a reference point across polls so slow drags also count. */
    if (touch || physical || fingers.touch_count != in->touch_count)
        fingers = *in;

    was_hidden = sc_controls_hidden;
    if (touch) sc_controls_hidden = 0;
    else if (physical) sc_controls_hidden = 1;
    if (was_hidden != sc_controls_hidden)
        LOGI("SC_HUD: %s", sc_controls_hidden ? "pad -> hidden" : "touch -> shown");
}

static void add_virtual_touches(sf_input *in, int block_cross)
{
    uint32_t b = in->buttons;
    int dir = sc_stick_dir;
    if (b & (SF_BTN_LEFT | SF_BTN_RIGHT))
        dir = !!(b & SF_BTN_RIGHT) - !!(b & SF_BTN_LEFT);
    if (dir < 0) add_touch(in, VPAD_ID,     65, 375);
    if (dir > 0) add_touch(in, VPAD_ID + 1, 165, 375);
    if (b & (SF_BTN_DOWN | SF_BTN_SQUARE)) add_touch(in, VPAD_ID + 4, 495, 520);
    if ((b & SF_BTN_CROSS) && !block_cross) add_touch(in, VPAD_ID + 2, 895, 365);
    if (b & SF_BTN_START) add_touch(in, VPAD_ID + 3, 905,  52);
}

/* Hardware IDs describe contacts, not game slots. Keep the same slot
 * until release, even if Vita reorders two fingers. The game registers
 * both callback families but consumes touch events. Sending an extra
 * mouse button event would also throttle its queue to one click/frame. */
static unsigned s_slots[SF_MAX_TOUCH];

static void dispatch_touches(const sf_input *in)
{
    unsigned slots[SF_MAX_TOUCH], used = 0;
    int prev[SF_MAX_TOUCH];
    for (int i = 0; i < in->touch_count; ++i) {
        prev[i] = find_touch(&s_prev, in->touch[i].id);
        if (prev[i] >= 0) {
            slots[i] = s_slots[prev[i]];
            used |= 1u << slots[i];
        }
    }
    /* A new tap may reuse a slot only after its previous up event. */
    for (int i = 0; i < s_prev.touch_count; ++i) {
        if (used & (1u << s_slots[i])) continue;
        s3ePointerTouchEvent ev = { s_slots[i], 0, s_prev.touch[i].x, s_prev.touch[i].y };
        s3ePointerEvent bev = { 1, 0, ev.x, ev.y };
        if (s_ptr_cb[2].fn) fire(s_ptr_cb[2].fn, s_ptr_cb[2].ud, &ev);
        else if (!s_slots[i]) fire(s_ptr_cb[0].fn, s_ptr_cb[0].ud, &bev);
    }
    for (int i = 0; i < in->touch_count; ++i) {
        int j = prev[i];
        if (j < 0) {
            unsigned slot = 0;
            /* The source list has at most SC_TOUCH_SLOTS unique IDs. */
            while (used & (1u << slot)) ++slot;
            slots[i] = slot;
            used |= 1u << slot;
            s3ePointerTouchEvent ev = { slot, 1, in->touch[i].x, in->touch[i].y };
            s3ePointerEvent bev = { 1, 1, ev.x, ev.y };
            if (s_ptr_cb[2].fn) fire(s_ptr_cb[2].fn, s_ptr_cb[2].ud, &ev);
            else if (!slot) fire(s_ptr_cb[0].fn, s_ptr_cb[0].ud, &bev);
        } else if (s_prev.touch[j].x != in->touch[i].x || s_prev.touch[j].y != in->touch[i].y) {
            s3ePointerTouchMotionEvent ev = { slots[i], in->touch[i].x, in->touch[i].y };
            s3ePointerMotionEvent mev = { ev.x, ev.y };
            if (s_ptr_cb[2].fn) fire(s_ptr_cb[3].fn, s_ptr_cb[3].ud, &ev);
            else if (!slots[i]) fire(s_ptr_cb[1].fn, s_ptr_cb[1].ud, &mev);
        }
    }
    memcpy(s_slots, slots, in->touch_count * sizeof(slots[0]));
}

/* The registered s3e key handler queues key 1, mapped to Escape (27)
 * by the game's input pump. Use both edges, once per physical press. */
int sc_input_escape(void)
{
    if (!s_key_cb[0].fn) return 0;
    s3eKeyboardEvent ev = { 1, 1 };
    fire(s_key_cb[0].fn, s_key_cb[0].ud, &ev);
    ev.pressed = 0;
    fire(s_key_cb[0].fn, s_key_cb[0].ud, &ev);
    return 1;
}

void sf_input_poll(void)
{
    static uint32_t ignore_buttons;
    static int ignore_touch, polling;
    static uint32_t seen_guard;
    extern volatile uint32_t sc_qguard_hits;
    sf_input in;
    int x = 0, y = 0;

    /* A callback may yield before we commit the current sample. */
    if (polling) return;
    polling = 1;
    ensure_controls();
    sf_plat_input(&in);
    /* Filter repeated hardware reports before reserving game slots. */
    int n = 0;
    for (int i = 0; i < in.touch_count && n < SC_TOUCH_SLOTS; ++i) {
        int j = 0;
        while (j < n && in.touch[j].id != in.touch[i].id) ++j;
        if (j == n) in.touch[n++] = in.touch[i];
    }
    in.touch_count = n;
#if !SF_RELEASE
    static unsigned polls, touch_polls, pad_polls, changes;
    static uint64_t next_report;
    ++polls;
    if (in.touch_count) ++touch_polls;
    if (in.buttons || in.lx > s_deadzone || in.lx < -s_deadzone) ++pad_polls;
#endif
    int ime = sc_ime_is_active();
    if (ime) {
        sc_ime_poll();
        /* The system may swallow the press but expose the held button
         * after the dialog closes. Wait for release before accepting it. */
        ignore_buttons = ~0u;
        ignore_touch = 1;
        memset(&in, 0, sizeof(in));
        sc_stick_dir = 0;
        sc_cursor_suspend();
        sc_menu_suspend();
    } else {
        ignore_buttons &= in.buttons;
        in.buttons &= ~ignore_buttons;
        if (!in.touch_count) ignore_touch = 0;
        if (ignore_touch) in.touch_count = 0;
    }
    sc_input_source(&in);
    if (!ime) {
        uint32_t raw_buttons = in.buttons;
        uint32_t pressed = in.buttons & ~s_prev.buttons;
        int flags = sc_menu_input(&in, pressed, s_deadzone, &x, &y);
        if (!(flags & SC_MENU_INPUT)) add_virtual_touches(&in, flags & SC_BLOCK_CROSS);
        if (flags & SC_CURSOR_PRESS) add_touch(&in, CURSOR_ID, x, y);
        in.buttons = raw_buttons;
    }
    if ((in.buttons & SF_BTN_SELECT) && !(s_prev.buttons & SF_BTN_SELECT)) {
        sc_toggle_fps();
    }

    /* The queue guard may have discarded a press. End held contacts
     * before sampling them again, keeping SELECT and mode edges intact. */
    if (seen_guard != sc_qguard_hits) {
        seen_guard = sc_qguard_hits;
        in.touch_count = 0;
    }
#if !SF_RELEASE
    if (in.touch_count != s_prev.touch_count || in.buttons != s_prev.buttons ||
        memcmp(in.touch, s_prev.touch, in.touch_count * sizeof(in.touch[0]))) ++changes;
    uint64_t now = sf_plat_time_us();
    if (now >= next_report) {
        unsigned mask = 0;
        for (int k = 0; k < 4; ++k) if (s_ptr_cb[k].fn) mask |= 1u << k;
        LOGI("SC_INPUT: polls=%u touch=%u pad=%u changes=%u active=%d cb=%x ime=%d guard=%u",
             polls, touch_polls, pad_polls, changes, in.touch_count, mask, ime, (unsigned)seen_guard);
        polls = touch_polls = pad_polls = changes = 0;
        next_report = now + 5000000;
    }
#endif
    dispatch_touches(&in);
    s_prev = in;
    polling = 0;
}

static int32_t sf_s3ePointerRegister(uint32_t id, s3eCallback fn, void *ud)
{
    LOGI("s3ePointerRegister(%u)", (unsigned)id);
    if (id >= 4)
        return S3E_RESULT_ERROR;
    s_ptr_cb[id].fn = fn;
    s_ptr_cb[id].ud = ud;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3ePointerUnRegister(uint32_t id, s3eCallback fn)
{
    if (id < 4 && s_ptr_cb[id].fn == fn)
        s_ptr_cb[id].fn = NULL;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3ePointerUpdate(void) { return S3E_RESULT_SUCCESS; }

/* s3ePointerProperty (libs3e_android.so): 0 AVAILABLE = 1, 1 = 0,
 * 2/3 TYPE/STYLUS_TYPE = 2 (touch), 4 MULTI_TOUCH_AVAILABLE. */
static int32_t sf_s3ePointerGetInt(uint32_t prop)
{
    switch (prop) {
    case 0: return 1;
    case 1: return 0;
    case 2: case 3: return 2;
    case 4: return 1;
    default:
        LOGI("s3ePointerGetInt(%u) -> 0", (unsigned)prop);
        return 0;
    }
}

static int32_t sf_s3ePointerSetInt(uint32_t prop, int32_t v) { return S3E_RESULT_SUCCESS; }

static int32_t sf_s3eKeyboardRegister(uint32_t id, s3eCallback fn, void *ud)
{
    if (id >= 2)
        return S3E_RESULT_ERROR;
    s_key_cb[id].fn = fn;
    s_key_cb[id].ud = ud;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eKeyboardUnRegister(uint32_t id, s3eCallback fn)
{
    if (id < 2 && s_key_cb[id].fn == fn)
        s_key_cb[id].fn = NULL;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eKeyboardUpdate(void) { return S3E_RESULT_SUCCESS; }
static int32_t sf_s3eKeyboardGetState(int32_t key) { return key >= 0 && key < 256 ? s_keys[key] : 0; }

#include <psp2/ime_dialog.h>
#include <psp2/common_dialog.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

static int sc_ime_active = 0;
int sc_ime_is_active(void) { return sc_ime_active; }
static uint16_t sc_ime_buf[64];
static uint16_t sc_ime_title[] = { 'N','a','m','e', 0 };
static uint16_t sc_ime_init[]  = { 0 };

static void sc_ime_open(void)
{
    SceImeDialogParam param;
    if (sc_ime_active) return;
    sceImeDialogParamInit(&param);
    param.supportedLanguages = 0;
    param.languagesForced = SCE_FALSE;
    param.type = SCE_IME_TYPE_DEFAULT;
    param.option = 0;
    param.title = sc_ime_title;
    param.maxTextLength = 16;
    param.initialText = sc_ime_init;
    param.inputTextBuffer = sc_ime_buf;
    memset(sc_ime_buf, 0, sizeof(sc_ime_buf));
    if (sceImeDialogInit(&param) >= 0) {
        sc_ime_active = 1;
        LOGI("IME: opened");
    } else {
        LOGW("IME: sceImeDialogInit failed");
    }
}

void sc_ime_poll(void)
{
    SceCommonDialogStatus st;
    if (!sc_ime_active) return;
    st = sceImeDialogGetStatus();
    if (st == SCE_COMMON_DIALOG_STATUS_NONE) {
        /* A cancelled system dialog can already have been dismissed. */
        sc_ime_active = 0;
        LOGW("IME: dialog disappeared");
        return;
    }
    if (st == SCE_COMMON_DIALOG_STATUS_FINISHED) {
        SceImeDialogResult res;
        memset(&res, 0, sizeof(res));
        sceImeDialogGetResult(&res);
        if (res.button == SCE_IME_DIALOG_BUTTON_ENTER) {
            int i;
            if (s_key_cb[1].fn) {
                s3eKeyboardEvent ev;
                LOGI("IME: cb0=%p cb1=%p", (void*)s_key_cb[0].fn, (void*)s_key_cb[1].fn);
                if (s_key_cb[0].fn) {
                    for (i = 0; i < 16; i++) {
                        ev.key = 3; ev.pressed = 1; s_key_cb[0].fn(&ev, s_key_cb[0].ud);
                        ev.pressed = 0; s_key_cb[0].fn(&ev, s_key_cb[0].ud);
                    }
                }
                for (i = 0; i < 16 && sc_ime_buf[i]; i++) {
                    ev.key = (int32_t)sc_ime_buf[i];
                    ev.pressed = 1;
                    s_key_cb[1].fn(&ev, s_key_cb[1].ud);
                }
                ev.key = 13; ev.pressed = 1;
                s_key_cb[1].fn(&ev, s_key_cb[1].ud);
            }
            LOGI("IME: submitted");
        }
        sceImeDialogTerm();
        sc_ime_active = 0;
    }
}

static int32_t sf_s3eKeyboardSetInt(uint32_t prop, int32_t v) { LOGI("KeyboardSetInt(%u, %d)", prop, v); if (v) sc_ime_open(); return S3E_RESULT_SUCCESS; }

/* No motion sensor on a PSTV and tilt makes no sense for a fighting game:
 * report the accelerometer as unavailable. */
static int32_t sf_s3eAccelerometerStart(void) { return S3E_RESULT_ERROR; }
static int32_t sf_s3eAccelerometerStop(void) { return S3E_RESULT_SUCCESS; }
static int32_t sf_s3eAccelerometerGetX(void) { return 0; }
static int32_t sf_s3eAccelerometerGetY(void) { return 0; }
static int32_t sf_s3eAccelerometerGetZ(void) { return -1000; }

const sf_export sf_exports_input[] = {
    { "s3ePointerRegister", (void *)sf_s3ePointerRegister },
    { "s3ePointerUnRegister", (void *)sf_s3ePointerUnRegister },
    { "s3ePointerUpdate", (void *)sf_s3ePointerUpdate },
    { "s3ePointerGetInt", (void *)sf_s3ePointerGetInt },
    { "s3ePointerSetInt", (void *)sf_s3ePointerSetInt },
    { "s3eKeyboardRegister", (void *)sf_s3eKeyboardRegister },
    { "s3eKeyboardUnRegister", (void *)sf_s3eKeyboardUnRegister },
    { "s3eKeyboardUpdate", (void *)sf_s3eKeyboardUpdate },
    { "s3eKeyboardGetState", (void *)sf_s3eKeyboardGetState },
    { "s3eKeyboardSetInt", (void *)sf_s3eKeyboardSetInt },
    { "s3eAccelerometerStart", (void *)sf_s3eAccelerometerStart },
    { "s3eAccelerometerStop", (void *)sf_s3eAccelerometerStop },
    { "s3eAccelerometerGetX", (void *)sf_s3eAccelerometerGetX },
    { "s3eAccelerometerGetY", (void *)sf_s3eAccelerometerGetY },
    { "s3eAccelerometerGetZ", (void *)sf_s3eAccelerometerGetZ },
    { NULL, NULL }
};
