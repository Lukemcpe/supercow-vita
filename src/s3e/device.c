#include <psp2/kernel/processmgr.h>
#include <psp2/apputil.h>
#include <psp2/system_param.h>
/* s3eDevice, s3eTimer, s3eDebug, s3eConfig, s3eSurface, s3eGL and s3eExt.
 * Enum values come from Marmalade's own headers (preserved in preprocessed
 * .ii files of open-source extensions) or from decompiling
 * libs3e_android.so with REA; see docs/RE_NOTES.md.
 */
#include "s3e/s3e_internal.h"
#include "platform/platform.h"

#include <ctype.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* --- timing ------------------------------------------------------------ */

static uint64_t s_t0;

uint64_t sf_time_ms(void)
{
    return (sf_plat_time_us() - s_t0) / 1000;
}

static uint64_t sf_s3eTimerGetMs(void) { return sf_time_ms(); }
static uint64_t sf_s3eTimerGetUST(void) { return sf_time_ms(); }

/* Wall-clock ms. It has to tick every millisecond, not every second: the
 * game's gettimeofday (0x4a78c660) is this split into seconds and
 * (ms % 1000) * 1000 us, and cocos2d times every action with it. With
 * time(NULL) * 1000 the actions saw a 0 s step most frames and a 1 s step
 * once a second, so menus, dialogs and the bodyguard line-up moved in
 * jumps. The seconds come from the clock once; the rest from the
 * monotonic timer. */
static uint64_t sf_s3eTimerGetUTC(void)
{
    static int64_t offset;
    if (!offset)
        offset = (int64_t)time(NULL) * 1000 - (int64_t)sf_time_ms();
    return (uint64_t)((int64_t)sf_time_ms() + offset);
}

static int64_t sf_s3eTimerGetLocaltimeOffset(void)
{
    return 0;
}

/* One-shot timers, dispatched from s3eDeviceYield like Marmalade does. */
#define MAX_TIMERS 32
static struct { uint64_t due; s3eCallback fn; void *ud; } s_timers[MAX_TIMERS];

static int32_t sf_s3eTimerCancelTimer(s3eCallback fn, void *ud)
{
    int i;
    for (i = 0; i < MAX_TIMERS; i++)
        if (s_timers[i].fn == fn && s_timers[i].ud == ud)
            s_timers[i].fn = NULL;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eTimerSetTimer(uint32_t ms, s3eCallback fn, void *ud)
{
    int i;
    if (!fn)
        return S3E_RESULT_ERROR;
    sf_s3eTimerCancelTimer(fn, ud);
    for (i = 0; i < MAX_TIMERS; i++) {
        if (!s_timers[i].fn) {
            s_timers[i].due = sf_time_ms() + ms;
            s_timers[i].fn = fn;
            s_timers[i].ud = ud;
            return S3E_RESULT_SUCCESS;
        }
    }
    LOGE("s3eTimerSetTimer: out of timers");
    return S3E_RESULT_ERROR;
}

static void run_timers(void)
{
    uint64_t now = sf_time_ms();
    int i;
    for (i = 0; i < MAX_TIMERS; i++) {
        if (s_timers[i].fn && s_timers[i].due <= now) {
            s3eCallback fn = s_timers[i].fn;
            void *ud = s_timers[i].ud;
            s_timers[i].fn = NULL;
            fn(NULL, ud);
        }
    }
}

/* --- device ------------------------------------------------------------ */

static int s_quit;
static struct { s3eCallback fn; void *ud; } s_dev_cb[32];

int sf_quit_requested(void) { return s_quit; }

/* Marmalade delivers every callback (input, timers) on the main thread.
 * The game's loader thread yields too; dispatching there would deliver
 * each touch twice, concurrently, and the second touch-end crashes in
 * cocos2d's touch dictionary (link 0x4a02f8cc). */

static int sc_cfg_loaded = 0;
static int sc_lang = 1;        /* 16 = Russian, 1 = English */
static int sc_target_fps = 30; /* 30 or 60 */
static int sc_tex_filter = 0;  /* 0 = default, 1 = linear, 2 = nearest */
static int sc_hide_arrows = 0; /* initial state in automatic mode */
static int sc_auto_controls = 1;

static int sc_detect_sys_lang(void)
{
    int lang = SCE_SYSTEM_PARAM_LANG_ENGLISH_US;
    if (sceAppUtilSystemParamGetInt(SCE_SYSTEM_PARAM_ID_LANG, &lang) == 0 &&
        lang == SCE_SYSTEM_PARAM_LANG_RUSSIAN)
        return 16;
    return 1;
}

static void sc_load_config(void)
{
    char path[300], line[128];
    FILE *f;
    if (sc_cfg_loaded) return;
    sc_cfg_loaded = 1;
    sc_lang = sc_detect_sys_lang();
    snprintf(path, sizeof(path), "%s/config.txt", sf_data_dir);
    f = fopen(path, "r");
    if (!f) {
        f = fopen(path, "w");
        if (f) {
            fprintf(f,
                "# Supercow Vita config\n"
                "# language = auto  (auto, en, or ru)\n"
                "language = auto\n"
                "# fps = 30  (or 60)\n"
                "fps = 30\n"
                "# filter = default  (default, linear, or nearest)\n"
                "filter = default\n"
                "# Switch between physical and touch controls during play.\n"
                "auto_controls = 1\n"
                "# Initial state, or fixed visibility if auto_controls = 0.\n"
                "hide_arrows = 0\n");
            fclose(f);
        }
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char key[32], value[32];
        if (sscanf(line, " %31[a-z_] = %31[^ #;\t\r\n]", key, value) != 2) continue;
        if (!strcmp(key, "language")) {
            if (!strcmp(value, "auto")) sc_lang = sc_detect_sys_lang();
            else if (!strcmp(value, "en")) sc_lang = 1;
            else if (!strcmp(value, "ru")) sc_lang = 16;
        } else if (!strcmp(key, "fps") || !strcmp(key, "target_fps")) {
            if (!strcmp(value, "60")) sc_target_fps = 60;
            else if (!strcmp(value, "30")) sc_target_fps = 30;
        } else if (!strcmp(key, "hide_arrows") || !strcmp(key, "auto_controls")) {
            if (!strcmp(value, "0") || !strcmp(value, "1")) {
                int *v = !strcmp(key, "auto_controls") ? &sc_auto_controls : &sc_hide_arrows;
                *v = value[0] == '1';
            }
        } else if (!strcmp(key, "filter")) {
            if (!strcmp(value, "linear")) sc_tex_filter = 1;
            else if (!strcmp(value, "nearest")) sc_tex_filter = 2;
            else if (!strcmp(value, "default")) sc_tex_filter = 0;
        }
    }
    fclose(f);
    LOGI("config: language=%d (%s), target_fps=%d, filter=%d",
         sc_lang, sc_lang == 16 ? "ru" : "en", sc_target_fps, sc_tex_filter);
}
int sc_get_tex_filter(void) { sc_load_config(); return sc_tex_filter; }
int sc_get_auto_controls(void) { sc_load_config(); return sc_auto_controls; }
int sc_get_hide_arrows(void) { sc_load_config(); return sc_hide_arrows; }
int sc_get_target_fps(void) { sc_load_config(); return sc_target_fps; }
void sc_toggle_fps(void) {
    sc_load_config();
    sc_target_fps = (sc_target_fps == 60) ? 30 : 60;
    extern void sc_apply_fps_patch(int fps); sc_apply_fps_patch(sc_target_fps);
    LOGI("FPS toggled -> %d", sc_target_fps);
}

static int64_t sf_s3eDeviceYield(int32_t ms)
{
    sc_load_config();
    uint64_t until;
    if (!sf_thread_is_main()) {
        sf_plat_sleep_us(ms > 0 ? (uint32_t)ms * 1000 : 0);
        return 0;
    }
    if (sc_target_fps == 60) ms = 0;
    until = ms > 0 ? sf_time_ms() + (uint32_t)ms : 0;
    do {
        sf_input_poll();
        extern void sc_qguard_poll(void); sc_qguard_poll();
        sf_ui_poll();
        sf_sound_poll();
        run_timers();
        if (ms > 0) {
            uint64_t t0 = sf_plat_time_us();
            sf_plat_sleep_us(1000);
            sf_prof_add(SF_PROF_YIELD, sf_plat_time_us() - t0, 0);
        }
    } while (ms > 0 && sf_time_ms() < until);
    return 0;
}

static int64_t sf_s3eDeviceYieldUntilEvent(int32_t ms)
{
    return sf_s3eDeviceYield(ms > 0 ? (ms < 16 ? ms : 16) : 0);
}

static int32_t sf_s3eDeviceCheckQuitRequest(void) { return s_quit; }
static int32_t sf_s3eDeviceRequestQuit(void) { s_quit = 1; return 0; }

static void sf_s3eDeviceExit(int32_t code)
{
    LOGI("s3eDeviceExit(%d)", (int)code);
    sf_file_sync();
    sf_log_flush();
    exit(code);
}

static void sf_s3eDeviceAbort(void)
{
    LOGE("s3eDeviceAbort");
    sf_log_flush();
    abort();
}

static int32_t sf_s3eDeviceRegister(uint32_t id, s3eCallback fn, void *ud)
{
    if (id < 32) {
        s_dev_cb[id].fn = fn;
        s_dev_cb[id].ud = ud;
    }
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eDeviceUnRegister(uint32_t id, s3eCallback fn)
{
    if (id < 32 && s_dev_cb[id].fn == fn)
        s_dev_cb[id].fn = NULL;
    return S3E_RESULT_SUCCESS;
}

/* s3eDeviceProperty, exact (s3eDevice.h). We present as an Android
 * device: the game's data and code paths are the Android ones.
 *
 * Total RAM is the Vita's 512 MB plus its 128 MB of CDRAM. At exactly
 * 512 the quest CrashNotification (quests.xml) fires on every boot after
 * the app was closed from the LiveArea, which the game cannot tell from a
 * crash: "game crash during your last session due to low memory", whose
 * OK button drops the graphics to LOW. It requires DeviceTotalMem <= 512. */
static int32_t sf_s3eDeviceGetInt(uint32_t prop)
{
    switch (prop) {
    case 0:  return 19;          /* S3E_DEVICE_OS = S3E_OS_ID_ANDROID */
    case 1:  return 16000;       /* S3E_DEVICE_CLASS = ANDROID_GENERIC */
    case 4:  sc_load_config(); return sc_lang;  /* S3E_DEVICE_LANGUAGE */
    case 6:  return 128 * 1024;  /* S3E_DEVICE_FREE_RAM (KB) */
    case 7:  return 640 * 1024;  /* S3E_DEVICE_TOTAL_RAM (KB) */
    case 8:  return 12;          /* S3E_DEVICE_ARCHITECTURE = ARM7 */
    case 9:  return 0x00070400;  /* S3E_DEVICE_S3E_VERSION */
    case 10: return 100;         /* S3E_DEVICE_BATTERY_LEVEL */
    case 12: return 1;           /* S3E_DEVICE_MAINS_POWER */
    case 16: return 3;           /* S3E_DEVICE_FPU = NEON */
    case 28: return 3;           /* S3E_DEVICE_NUM_CPU_CORES */
    case 29: return 640 * 1024;  /* S3E_DEVICE_MEM_TOTAL (KB) */
    case 30: return 128 * 1024;  /* S3E_DEVICE_MEM_FREE (KB) */
    case 34: return 0;           /* S3E_DEVICE_SUPPORTS_SUSPEND_RESUME */
    default:
        LOGI("s3eDeviceGetInt(%u) -> 0", (unsigned)prop);
        return 0;
    }
}

static const char *sf_s3eDeviceGetString(uint32_t prop)
{
    switch (prop) {
    case 0:  return "ANDROID";              /* S3E_DEVICE_OS */
    /* S3E_DEVICE_ID: the game rates the device by looking this up in
     * assets/devices.xml (link 0x4a1c8b70). "PSVita" is not listed, which
     * rated it LOW: 30 fps, particles and effect sequences off, and the
     * Settings toggle could not go higher. iPhone6,1 (iPhone 5S) is HIGH,
     * not a tablet, and keeps the 768 asset set (no Resolution="HIGH"). */
    case 2:  return "iPhone6,1";
    case 8:  return "ARM7";                 /* S3E_DEVICE_ARCHITECTURE */
    case 9:  return "7.4.0";                /* S3E_DEVICE_S3E_VERSION */
    case 13: return "4.4.2";                /* S3E_DEVICE_OS_VERSION */
    case 14: return "Cortex-A9";            /* S3E_DEVICE_CHIPSET */
    case 19: return "19";                   /* S3E_DEVICE_SDK_VERSION */
    case 20: return "en_US";                /* S3E_DEVICE_LOCALE */
    case 21: return "PS Vita";              /* S3E_DEVICE_NAME */
    case 25: return sf_plat_device_id();    /* S3E_DEVICE_UNIQUE_ID */
    case 31: return "UTC";                  /* S3E_DEVICE_TIMEZONE */
    default:
        LOGI("s3eDeviceGetString(%u) -> \"\"", (unsigned)prop);
        return "";
    }
}

static int32_t sf_s3eDeviceSetInt(uint32_t prop, int32_t v)
{
    LOGI("s3eDeviceSetInt(%u, %d)", (unsigned)prop, (int)v);
    return S3E_RESULT_SUCCESS;
}

/* --- debug ------------------------------------------------------------- */

static void sf_s3eDebugOutputString(const char *s) { if (s) LOGI("[game] %s", s); }
static void sf_s3eDebugTraceLine(const char *s) { if (s) LOGI("[trace] %s", s); }
static void sf_s3eDebugPrint(int x, int y, const char *s, int wrap) { (void)x; (void)y; (void)s; (void)wrap; }
static int32_t sf_s3eDebugIsDebuggerPresent(void) { return 0; }

static int32_t sf_s3eDebugErrorShow(uint32_t type, const char *s)
{
    LOGW("[error %u] %s", (unsigned)type, s ? s : "");
    return 2;   /* S3E_ERROR_SHOW_IGNORE */
}

static int32_t sf_s3eDebugAssertShow(uint32_t type, const char *s)
{
    LOGW("[assert %u] %s", (unsigned)type, s ? s : "");
    return 2;
}

static int32_t sf_s3eDebugGetInt(uint32_t prop)
{
    return prop == 0 ? 1 : 0;   /* S3E_DEBUG_TRACE_ENABLED */
}

/* --- config (.icf) ----------------------------------------------------- */

typedef struct { char sec[48], key[64], val[160]; } cfg_ent;
static cfg_ent *s_cfg;
static int s_ncfg, s_capcfg;

/* Parse ICF text: "[Section]" headers, "key=value" lines, "#" comments,
 * and "{OS=...}"/"{ID=...}" condition blocks, which we skip -- none of
 * them target the Vita, and "{}" ends a block. */
static void parse_icf(const char *text)
{
    char sec[48] = "S3E", line[400];
    int skipping = 0;
    const char *p = text;

    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char *s, *e, *eq;
        if (n >= sizeof(line))
            n = sizeof(line) - 1;
        memcpy(line, p, n);
        line[n] = 0;
        p = nl ? nl + 1 : NULL;

        if ((s = strchr(line, '#')))
            *s = 0;
        for (s = line; isspace((unsigned char)*s); s++) {}
        for (e = s + strlen(s); e > s && isspace((unsigned char)e[-1]); e--) {}
        *e = 0;
        if (!*s)
            continue;
        if (*s == '{') {
            skipping = strcmp(s, "{}") != 0;
            continue;
        }
        if (skipping)
            continue;
        if (*s == '[') {
            snprintf(sec, sizeof(sec), "%.*s", (int)(strcspn(s + 1, "]")), s + 1);
            continue;
        }
        if (!(eq = strchr(s, '=')))
            continue;
        *eq = 0;
        for (e = eq; e > s && isspace((unsigned char)e[-1]); e--) {}
        *e = 0;
        for (eq++; isspace((unsigned char)*eq); eq++) {}
        if (*eq == '"') {
            eq++;
            if ((e = strrchr(eq, '"')))
                *e = 0;
        }
        if (s_ncfg == s_capcfg)
            s_cfg = realloc(s_cfg, sizeof(*s_cfg) * (s_capcfg = s_capcfg ? s_capcfg * 2 : 128));
        snprintf(s_cfg[s_ncfg].sec, sizeof(s_cfg[0].sec), "%s", sec);
        snprintf(s_cfg[s_ncfg].key, sizeof(s_cfg[0].key), "%s", s);
        snprintf(s_cfg[s_ncfg].val, sizeof(s_cfg[0].val), "%s", eq);
        s_ncfg++;
    }
}

static const char *cfg_get(const char *sec, const char *key)
{
    int i;
    /* Later files (app.icf) override earlier ones (s3e.icf). */
    for (i = s_ncfg - 1; i >= 0; i--)
        if (!strcasecmp(s_cfg[i].sec, sec) && !strcasecmp(s_cfg[i].key, key))
            return s_cfg[i].val;
    return NULL;
}

static int32_t sf_s3eConfigGetString(const char *sec, const char *key, char *out)
{
    const char *v = sec && key ? cfg_get(sec, key) : NULL;
    LOGV("s3eConfigGetString([%s] %s) = %s", sec ? sec : "", key ? key : "", v ? v : "(none)");
    if (!v || !out)
        return S3E_RESULT_ERROR;
    snprintf(out, 128, "%s", v);   /* S3E_CONFIG_STRING_MAX */
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eConfigGetInt(const char *sec, const char *key, int32_t *out)
{
    const char *v = sec && key ? cfg_get(sec, key) : NULL;
    LOGV("s3eConfigGetInt([%s] %s) = %s", sec ? sec : "", key ? key : "", v ? v : "(none)");
    if (!v || !out)
        return S3E_RESULT_ERROR;
    *out = (int32_t)strtol(v, NULL, 0);
    return S3E_RESULT_SUCCESS;
}

static void load_icf_file(const char *name)
{
    char path[300];
    FILE *f;
    long n;
    char *buf;

    snprintf(path, sizeof(path), "%s/%s", sf_data_dir, name);
    if (!(f = fopen(path, "rb")))
        return;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = calloc(1, (size_t)n + 1);
    if (fread(buf, 1, (size_t)n, f) == (size_t)n)
        parse_icf(buf);
    free(buf);
    fclose(f);
    LOGI("loaded %s (%d config entries total)", path, s_ncfg);
}

void sf_device_init(const char *embedded_config)
{
    if (!s_t0)
        s_t0 = sf_plat_time_us();
    if (!embedded_config)
        return;
    s_ncfg = 0;
    parse_icf(embedded_config);
    /* prepare_game.sh installs app_android.icf as app.icf, the name
     * Marmalade's runtime reads. */
    load_icf_file("app.icf");
    load_icf_file("game.icf");
}

/* --- surface + s3eGL --------------------------------------------------- */

/* s3eSurfaceProperty: 0 WIDTH, 1 HEIGHT, 2 PITCH, 3 PIXEL_TYPE,
 * 4 DEVICE_WIDTH, 5 DEVICE_HEIGHT, 6 DEVICE_PIXEL_TYPE, 7 DEVICE_PITCH,
 * 8 BLIT_DIRECTION, 9 DISPLAY, 10 NUM_DISPLAYS, 11 DEVICE_BLIT_DIRECTION,
 * 12/13 DEVICE_WIDTH/HEIGHT_QUANTISED, 14 ORIENTATION_LOCK, 15 GL_MODE,
 * 16/17 WIDTH/HEIGHT_UNSCALED (libs3e_android.so s3eSurfaceGetInt). */
static int32_t sf_s3eSurfaceGetInt(uint32_t prop)
{
    switch (prop) {
    case 0: case 4: case 12: case 16: return SF_SCREEN_W;
    case 1: case 5: case 13: case 17: return SF_SCREEN_H;
    case 2: case 7: return SF_SCREEN_W * 2;
    case 3: case 6: return 0x300565;   /* S3E_SURFACE_PIXEL_TYPE_RGB565 */
    case 8: case 11: return 0;         /* S3E_SURFACE_BLIT_DIR_NORMAL */
    case 9: return 0;
    case 10: return 1;
    case 14: return 2;                 /* landscape lock */
    case 15: return 1;
    default:
        LOGI("s3eSurfaceGetInt(%u) -> 0", (unsigned)prop);
        return 0;
    }
}

static int32_t sf_s3eSurfaceSetInt(uint32_t prop, int32_t v)
{
    LOGI("s3eSurfaceSetInt(%u, %d)", (unsigned)prop, (int)v);
    return S3E_RESULT_SUCCESS;
}

static uint16_t s_dummy_surface[16];
static void *sf_s3eSurfacePtr(void) { return s_dummy_surface; }
static int32_t sf_s3eSurfaceSetup(void) { return S3E_RESULT_SUCCESS; }
static void sf_s3eSurfaceShow(void) {}
static int32_t sf_s3eSurfaceRegister(uint32_t id, s3eCallback fn, void *ud) { return S3E_RESULT_SUCCESS; }
static int32_t sf_s3eSurfaceUnRegister(uint32_t id, s3eCallback fn) { return S3E_RESULT_SUCCESS; }

/* s3eGLProperty: 0 S3E_GL_VERSION, 1 S3E_EGL_VERSION, 2 S3E_GL_MUST_SUSPEND */
static int32_t sf_s3eGLGetInt(uint32_t prop)
{
    switch (prop) {
    case 0: return 0x200;
    case 1: return 0x140;
    case 2: return 0;
    default: return -1;
    }
}

static int s_native_window[4] = { SF_SCREEN_W, SF_SCREEN_H, 0, 0 };
static void *sf_s3eGLGetNativeWindow(void)
{
    sf_gl_init();
    return s_native_window;
}
static int32_t sf_s3eGLRegister(uint32_t id, s3eCallback fn, void *ud) { return S3E_RESULT_SUCCESS; }
static int32_t sf_s3eGLUnRegister(uint32_t id, s3eCallback fn) { return S3E_RESULT_SUCCESS; }

/* --- extensions ------------------------------------------------------- */

/* Every Marmalade extension (billing, Facebook, AppsFlyer, ...) asks for its
 * function table here. Answering "not found" makes each one report itself
 * unavailable, which the game handles. */
extern const void *const sf_s3eThread_table[20];

/* s3eDeviceUniqueID (hash 0x91a0de04, one slot): Get() -> ID string. The
 * game builds its device identifier from it (link 0x4a1c8738) and, on a
 * non-desktop device, treats an empty one as a tampered save: it logs
 * "Hack error: user.xml" and never leaves the title screen. */
static const char *sf_s3eDeviceUniqueIDGet(void)
{
    return sf_plat_device_id();
}


#include <psp2/audioout.h>
#include <psp2/kernel/threadmgr.h>
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
static int sc_audio_port = -1;
static volatile int sc_audio_run = 0;
static SceUID sc_audio_th = -1;
static stb_vorbis *sc_bgm_v = NULL;
static SceKernelLwMutexWork sc_audio_mtx;
static int sc_audio_mtx_ok = 0;
static volatile int sc_bgm_playing = 0;
static volatile int sc_bgm_loop = 1;
static volatile float sc_bgm_vol = 0.8f;
static volatile float sc_sfx_vol = 0.8f;
static volatile int sc_bass_inited = 0;

#define SC_MAX_SFX 128
#define SC_SFX_VOICES 8
typedef struct {
    int used;
    int16_t *pcm;
    int samples;
    int channels;
} sc_sfx_sample_t;
typedef struct {
    int active;
    int sfx_id;
    int pos;
    float vol;
#if !SF_RELEASE
    int play_idx;
#endif
} sc_sfx_voice_t;
static sc_sfx_sample_t sc_sfx_bank[SC_MAX_SFX];
static sc_sfx_voice_t sc_sfx_voices[SC_SFX_VOICES];
#if !SF_RELEASE
static int sc_map_trace_left;
#endif

static int sc_sfx_add_ogg_mem(const uint8_t *data, int max_bytes)
{
    int i, slot = -1, err = 0, total_samples = 0, cap = 0, ch = 1;
    stb_vorbis *v;
    int16_t *pcm = NULL;
    if (!data || max_bytes < 64) return 0;
    if (!(data[0] == 'O' && data[1] == 'g' && data[2] == 'g' && data[3] == 'S')) return 0;
    for (i = 0; i < SC_MAX_SFX; i++) {
        if (!sc_sfx_bank[i].used) { slot = i; break; }
    }
    if (slot < 0) return 0;
    v = stb_vorbis_open_memory(data, max_bytes, &err, NULL);
    if (!v) return 0;
    ch = stb_vorbis_get_info(v).channels > 0 ? stb_vorbis_get_info(v).channels : 1;
    if (ch > 2) ch = 2;
    cap = 44100 * 10 * ch;
    pcm = (int16_t *)malloc((size_t)cap * sizeof(int16_t));
    if (!pcm) { stb_vorbis_close(v); return 0; }
    while (total_samples + 2048 * ch <= cap) {
        int got = stb_vorbis_get_samples_short_interleaved(v, ch, pcm + total_samples, 2048 * ch);
        if (got <= 0) break;
        total_samples += got * ch;
    }
    stb_vorbis_close(v);
    if (total_samples <= 0) { free(pcm); return 0; }
    /* Retain only the decoded frames instead of ten seconds per effect. */
    int16_t *trimmed = realloc(pcm, (size_t)total_samples * sizeof(*pcm));
    if (trimmed) pcm = trimmed;
    sc_sfx_bank[slot].used = 1;
    sc_sfx_bank[slot].pcm = pcm;
    sc_sfx_bank[slot].samples = total_samples / ch;
    sc_sfx_bank[slot].channels = ch;
    return 0x2000 + slot;
}

static void sc_sfx_play_handle(uint32_t handle, float vol, int idx)
{
    int slot = (int)handle - 0x2000;
    int i, free_v = 0;
#if !SF_RELEASE
    int trace;
#endif
    if (slot < 0 || slot >= SC_MAX_SFX || !sc_sfx_bank[slot].used) return;
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 1.5f) vol = 1.5f;
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (i = 0; i < SC_SFX_VOICES; i++) {
        if (!sc_sfx_voices[i].active) { free_v = i; break; }
        if (sc_sfx_voices[i].pos > sc_sfx_voices[free_v].pos) free_v = i;
    }
    sc_sfx_voices[free_v].sfx_id = slot;
    sc_sfx_voices[free_v].pos = 0;
    sc_sfx_voices[free_v].vol = vol;
#if !SF_RELEASE
    sc_sfx_voices[free_v].play_idx = idx;
    trace = sc_map_trace_left > 0;
    if (trace) --sc_map_trace_left;
#endif
    sc_sfx_voices[free_v].active = 1;
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
#if !SF_RELEASE
    if (trace) LOGI("BASS_Map: new play idx=%d handle=%#x", idx, (unsigned)handle);
#endif
}

/* Changing music does not stop any SFX left over from the intro. Use the
 * map track request as the scene boundary, even when the OGG is absent.
 * Preserve the sample bank and allow the map to play new sounds immediately. */
static void sc_sfx_enter_map(void)
{
    int i;
#if !SF_RELEASE
    sc_sfx_voice_t previous[SC_SFX_VOICES];
    int stopped = 0;
#endif
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (i = 0; i < SC_SFX_VOICES; ++i) {
        if (!sc_sfx_voices[i].active) continue;
#if !SF_RELEASE
        previous[stopped++] = sc_sfx_voices[i];
#endif
        sc_sfx_voices[i].active = 0;
    }
#if !SF_RELEASE
    sc_map_trace_left = SC_SFX_VOICES;
#endif
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
#if !SF_RELEASE
    LOGI("BASS_Map: stopped=%d", stopped);
    for (i = 0; i < stopped; ++i)
        LOGI("BASS_Map: old play idx=%d handle=%#x pos=%d frames",
             previous[i].play_idx, 0x2000u + previous[i].sfx_id, previous[i].pos);
#endif
}

static void sc_sfx_stop_handle(uint32_t handle)
{
    int slot = (int)handle - 0x2000;
    int i;
    if (slot < 0 || slot >= SC_MAX_SFX) return;
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (i = 0; i < SC_SFX_VOICES; i++) {
        if (sc_sfx_voices[i].active && sc_sfx_voices[i].sfx_id == slot)
            sc_sfx_voices[i].active = 0;
    }
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
}

static void sc_sfx_mix_into(int16_t *dst, int frames)
{
    int v_idx, f;
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (v_idx = 0; v_idx < SC_SFX_VOICES; v_idx++) {
        sc_sfx_voice_t *vx = &sc_sfx_voices[v_idx];
        sc_sfx_sample_t *sx;
        if (!vx->active) continue;
        sx = &sc_sfx_bank[vx->sfx_id];
        if (!sx->used || !sx->pcm || vx->pos >= sx->samples) {
            vx->active = 0;
            continue;
        }
        for (f = 0; f < frames && vx->pos < sx->samples; f++, vx->pos++) {
            float l = 0.0f, r = 0.0f;
            int mix_l, mix_r;
            if (sx->channels == 1) {
                l = r = sx->pcm[vx->pos] * vx->vol * sc_sfx_vol;
            } else {
                l = sx->pcm[vx->pos * 2] * vx->vol * sc_sfx_vol;
                r = sx->pcm[vx->pos * 2 + 1] * vx->vol * sc_sfx_vol;
            }
            mix_l = (int)dst[f * 2] + (int)l;
            mix_r = (int)dst[f * 2 + 1] + (int)r;
            if (mix_l > 32767) mix_l = 32767; else if (mix_l < -32768) mix_l = -32768;
            if (mix_r > 32767) mix_r = 32767; else if (mix_r < -32768) mix_r = -32768;
            dst[f * 2] = (int16_t)mix_l;
            dst[f * 2 + 1] = (int16_t)mix_r;
        }
        if (vx->pos >= sx->samples) vx->active = 0;
    }
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
}

static int sc_bass_audio_thread(SceSize args, void *argp)
{
    static int16_t blocks[2][2048 * 2];
    unsigned next = 0;
    (void)args; (void)argp;
    while (sc_audio_run) {
        /* Keep the submitted block intact until the next output call. */
        int16_t *buf = blocks[next];
        next ^= 1;
        int n = 0;
        if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
        if (sc_bgm_playing && sc_bgm_v) {
            n = stb_vorbis_get_samples_short_interleaved(sc_bgm_v, 2, buf, 2048 * 2);
            if (n <= 0) {
                if (sc_bgm_loop && sc_bgm_v) {
                    stb_vorbis_seek_start(sc_bgm_v);
                    n = stb_vorbis_get_samples_short_interleaved(sc_bgm_v, 2, buf, 2048 * 2);
                } else {
                    sc_bgm_playing = 0;
                }
            }
        }
        if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
        if (n > 0) {
            int i; float v = sc_bgm_vol;
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            for (i = 0; i < n * 2; i++) buf[i] = (int16_t)(buf[i] * v);
            if (n < 2048) memset(buf + n * 2, 0, (2048 - n) * 2 * sizeof(int16_t));
            sc_sfx_mix_into(buf, 2048);
            sceAudioOutOutput(sc_audio_port, buf);
            continue;
        }
        memset(buf, 0, sizeof(blocks[0]));
        sc_sfx_mix_into(buf, 2048);
        sceAudioOutOutput(sc_audio_port, buf);
    }
    return 0;
}
static int sc_bass_real(int idx, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3)
{
    (void)r3;
    if (idx == 0) {
        if (!sc_bass_inited) {
            sc_bass_inited = 1;
            sc_audio_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, 2048, 44100, SCE_AUDIO_OUT_MODE_STEREO);
            if (sc_audio_port >= 0) {
                int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
                sceAudioOutSetVolume(sc_audio_port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
                if (!sc_audio_mtx_ok && sceKernelCreateLwMutex(&sc_audio_mtx, "sc_amtx", 0, 0, NULL) >= 0) sc_audio_mtx_ok = 1;
                sc_audio_run = 1;
                sc_audio_th = sceKernelCreateThread("sc_audio", sc_bass_audio_thread, 0x10000100, 0x20000, 0, 0x00040000 /* SCE_KERNEL_CPU_MASK_USER_2 */, NULL);
                if (sc_audio_th >= 0) sceKernelStartThread(sc_audio_th, 0, NULL);
            }
            LOGI("BASS_Init: port=%d th=%d", sc_audio_port, (int)sc_audio_th);
        }
        return 1;
    }
    if (idx == 24) {
        if (r0 == 4) return (int)(sc_sfx_vol * 10000.0f);
        if (r0 == 5 || r0 == 6) return (int)(sc_bgm_vol * 10000.0f);
        return 0;
    }
    if (idx == 1) return 1;
    if (idx == 2) {
        float fv = (r1 > 10000) ? 1.0f : (float)r1 * 0.0001f;
        if (r0 == 4) sc_sfx_vol = fv;
        else if (r0 == 5 || r0 == 6) sc_bgm_vol = fv;
        static uint32_t last4 = 99999, last5 = 99999;
        if (r0 == 4 && r1 != last4) { last4 = r1; LOGI("BASS_SetConfig SFX -> %.2f", sc_sfx_vol); }
        else if ((r0 == 5 || r0 == 6) && r1 != last5) { last5 = r1; LOGI("BASS_SetConfig BGM -> %.2f", sc_bgm_vol); }
        return 1;
    }
    if (idx == 3) return 1;
    if (idx == 7) {
        const char *rel = (r0 >= 0x81000000u && r0 < 0x99000000u) ? (const char *)r0 : NULL;
        if (rel && rel[0]) {
            char full[300]; int err = 0; stb_vorbis *v;
            if (rel[0] == '/') ++rel;
            sc_cursor_track(rel);
            if (strcasecmp(rel, "music/map.ogg") == 0) sc_sfx_enter_map();
            snprintf(full, sizeof(full), "%s/%s", sf_data_dir, rel);
            v = stb_vorbis_open_filename(full, &err, NULL);
            if (v) {
                stb_vorbis *old;
                if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
                old = sc_bgm_v;
                sc_bgm_v = v;
                sc_bgm_playing = 1;
                if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
                if (old) stb_vorbis_close(old);
                LOGI("BASS_Stream: playing %s", full);
                return 0x1001;
            }
            LOGW("BASS_Stream: failed %s (err=%d)", full, err);
        }
        return 0;
    }
    if (idx == 14) {
        if (r0 >= 0x81000000u && r0 < 0x99000000u) {
            uint32_t max_len = 0x99000000u - r0;
            if (max_len > 2u * 1024u * 1024u) max_len = 2u * 1024u * 1024u;
            int h = sc_sfx_add_ogg_mem((const uint8_t *)(uintptr_t)r0, (int)max_len);
            if (h) return h;
        }
        return 0;
    }
    if ((idx == 5 || idx == 8 || idx == 9 || idx == 15) && r0 >= 0x2000u && r0 < (0x2000u + SC_MAX_SFX)) {
        sc_sfx_play_handle(r0, 0.9f, idx);
        return 1;
    }
    if ((idx == 5 || idx == 15) && r1 >= 0x2000u && r1 < (0x2000u + SC_MAX_SFX)) {
        sc_sfx_play_handle(r1, 0.9f, idx);
        return 1;
    }
    if (idx == 9 || ((idx == 10 || idx == 11) && r0 == 0x1001)) {
        stb_vorbis *old = NULL;
        if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
        if (idx == 10) {
            old = sc_bgm_v;
            sc_bgm_v = NULL;
        }
        sc_bgm_playing = (idx == 9 && sc_bgm_v != NULL);
        if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
        if (old) stb_vorbis_close(old);
        return 1;
    }
    if ((idx == 10 || idx == 11 || idx == 16) && r0 >= 0x2000u && r0 < (0x2000u + SC_MAX_SFX)) { sc_sfx_stop_handle(r0); return 1; }
    return 0;
}

static int SOFTFP sc_bass_hit(int idx, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3)
{
    return sc_bass_real(idx, r0, r1, r2, r3);
}
#define BASS_FN(n) static int SOFTFP sc_bass_##n(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return sc_bass_hit(n, a, b, c, d); }
BASS_FN(0)  BASS_FN(1)  BASS_FN(2)  BASS_FN(3)  BASS_FN(4)
BASS_FN(5)  BASS_FN(6)  BASS_FN(7)  BASS_FN(8)  BASS_FN(9)
BASS_FN(10) BASS_FN(11) BASS_FN(12) BASS_FN(13) BASS_FN(14)
BASS_FN(15) BASS_FN(16) BASS_FN(17) BASS_FN(18) BASS_FN(19)
BASS_FN(20) BASS_FN(21) BASS_FN(22) BASS_FN(23) BASS_FN(24)
static void *const sc_bass_table[25] = {
    sc_bass_0,  sc_bass_1,  sc_bass_2,  sc_bass_3,  sc_bass_4,
    sc_bass_5,  sc_bass_6,  sc_bass_7,  sc_bass_8,  sc_bass_9,
    sc_bass_10, sc_bass_11, sc_bass_12, sc_bass_13, sc_bass_14,
    sc_bass_15, sc_bass_16, sc_bass_17, sc_bass_18, sc_bass_19,
    sc_bass_20, sc_bass_21, sc_bass_22, sc_bass_23, sc_bass_24,
};


static int SOFTFP sc_ext_hit(const char *tag, int idx, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3)
{
    LOGI("%s[%d](%#x, %#x, %#x, %#x) -> 0", tag, idx, r0, r1, r2, r3);
    return 0;
}
#define EXT_FN(tag, n) static int SOFTFP sc_##tag##_##n(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return sc_ext_hit(#tag, n, a, b, c, d); }
EXT_FN(e9a,0) EXT_FN(e9a,1) EXT_FN(e9a,2) EXT_FN(e9a,3) EXT_FN(e9a,4) EXT_FN(e9a,5) EXT_FN(e9a,6)
static void *const sc_e9a_table[7] = { sc_e9a_0, sc_e9a_1, sc_e9a_2, sc_e9a_3, sc_e9a_4, sc_e9a_5, sc_e9a_6 };
EXT_FN(e69,0) EXT_FN(e69,1) EXT_FN(e69,2) EXT_FN(e69,3) EXT_FN(e69,4)
static void *const sc_e69_table[5] = { sc_e69_0, sc_e69_1, sc_e69_2, sc_e69_3, sc_e69_4 };

EXT_FN(dsc,0) EXT_FN(dsc,1) EXT_FN(dsc,2) EXT_FN(dsc,3) EXT_FN(dsc,4) EXT_FN(dsc,5)
EXT_FN(dsc,6) EXT_FN(dsc,7) EXT_FN(dsc,8) EXT_FN(dsc,9) EXT_FN(dsc,10)
static void *const sc_dsc_table[11] = { sc_dsc_0, sc_dsc_1, sc_dsc_2, sc_dsc_3, sc_dsc_4, sc_dsc_5, sc_dsc_6, sc_dsc_7, sc_dsc_8, sc_dsc_9, sc_dsc_10 };

static int32_t sf_s3eExtGetHash(uint32_t hash, void *table, uint32_t size)
{
    if (hash == 0xcacddd12 && table && size == 25 * sizeof(void *)) {   /* MarmaladeBass */
        memcpy(table, sc_bass_table, size);
        LOGI("s3eExtGetHash: MarmaladeBass stubbed (25 funcs)");
        return S3E_RESULT_SUCCESS;
    }
    if (hash == 0x9ad74573 && table && size == 7 * sizeof(void *)) {
        memcpy(table, sc_e9a_table, size);
        LOGI("s3eExtGetHash: 0x9ad74573 stubbed (7 funcs)");
        return S3E_RESULT_SUCCESS;
    }
    if (hash == 0x695e2042 && table && size == 5 * sizeof(void *)) {
        memcpy(table, sc_e69_table, size);
        LOGI("s3eExtGetHash: 0x695e2042 stubbed (5 funcs)");
        return S3E_RESULT_SUCCESS;
    }
    if (hash == 0xe8378f6a && table && size == 11 * sizeof(void *)) {
        memcpy(table, sc_dsc_table, size);
        LOGI("s3eExtGetHash: DigitalStarCards stubbed (11 funcs)");
        return S3E_RESULT_SUCCESS;
    }
    if (hash == 0xcc0b4a28 && table && (size == 20 * sizeof(void *) || size == 19 * sizeof(void *))) {   /* s3eThread */
        memcpy(table, sf_s3eThread_table, size);
        LOGI("s3eExtGetHash: s3eThread provided");
        return S3E_RESULT_SUCCESS;
    }
    if (hash == 0x91a0de04 && table && size == sizeof(void *)) {
        *(const void **)table = (const void *)sf_s3eDeviceUniqueIDGet;
        LOGI("s3eExtGetHash: s3eDeviceUniqueID provided (%s)", sf_plat_device_id());
        return S3E_RESULT_SUCCESS;
    }
    LOGI("s3eExtGetHash(%#x, %u bytes) -> unavailable", (unsigned)hash, (unsigned)size);
    if (table && size)
        memset(table, 0, size);
    return S3E_RESULT_ERROR;
}

static int SOFTFP sc_device_backlight_on(void) {
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND);
    return 0;
}

const sf_export sf_exports_device[] = {
    { "s3eTimerGetMs", (void *)sf_s3eTimerGetMs },
    { "s3eTimerGetUST", (void *)sf_s3eTimerGetUST },
    { "s3eTimerGetUTC", (void *)sf_s3eTimerGetUTC },
    { "s3eTimerGetLocaltimeOffset", (void *)sf_s3eTimerGetLocaltimeOffset },
    { "s3eTimerSetTimer", (void *)sf_s3eTimerSetTimer },
    { "s3eTimerCancelTimer", (void *)sf_s3eTimerCancelTimer },
    { "s3eDeviceYield", (void *)sf_s3eDeviceYield },
    { "s3eDeviceYieldUntilEvent", (void *)sf_s3eDeviceYieldUntilEvent },
    { "s3eDeviceCheckQuitRequest", (void *)sf_s3eDeviceCheckQuitRequest },
    { "s3eDeviceRequestQuit", (void *)sf_s3eDeviceRequestQuit },
    { "s3eDeviceBacklightOn", (void *)sc_device_backlight_on },
    { "s3eDeviceExit", (void *)sf_s3eDeviceExit },
    { "s3eDeviceAbort", (void *)sf_s3eDeviceAbort },
    { "s3eDeviceRegister", (void *)sf_s3eDeviceRegister },
    { "s3eDeviceUnRegister", (void *)sf_s3eDeviceUnRegister },
    { "s3eDeviceGetInt", (void *)sf_s3eDeviceGetInt },
    { "s3eDeviceGetString", (void *)sf_s3eDeviceGetString },
    { "s3eDeviceSetInt", (void *)sf_s3eDeviceSetInt },
    { "s3eDebugOutputString", (void *)sf_s3eDebugOutputString },
    { "s3eDebugTraceLine", (void *)sf_s3eDebugTraceLine },
    { "s3eDebugPrint", (void *)sf_s3eDebugPrint },
    { "s3eDebugIsDebuggerPresent", (void *)sf_s3eDebugIsDebuggerPresent },
    { "s3eDebugErrorShow", (void *)sf_s3eDebugErrorShow },
    { "s3eDebugAssertShow", (void *)sf_s3eDebugAssertShow },
    { "s3eDebugGetInt", (void *)sf_s3eDebugGetInt },
    { "s3eConfigGetString", (void *)sf_s3eConfigGetString },
    { "s3eConfigGetInt", (void *)sf_s3eConfigGetInt },
    { "s3eSurfaceGetInt", (void *)sf_s3eSurfaceGetInt },
    { "s3eSurfaceSetInt", (void *)sf_s3eSurfaceSetInt },
    { "s3eSurfacePtr", (void *)sf_s3eSurfacePtr },
    { "s3eSurfaceSetup", (void *)sf_s3eSurfaceSetup },
    { "s3eSurfaceShow", (void *)sf_s3eSurfaceShow },
    { "s3eSurfaceRegister", (void *)sf_s3eSurfaceRegister },
    { "s3eSurfaceUnRegister", (void *)sf_s3eSurfaceUnRegister },
    { "s3eGLGetInt", (void *)sf_s3eGLGetInt },
    { "s3eGLGetNativeWindow", (void *)sf_s3eGLGetNativeWindow },
    { "s3eGLRegister", (void *)sf_s3eGLRegister },
    { "s3eGLUnRegister", (void *)sf_s3eGLUnRegister },
    { "s3eExtGetHash", (void *)sf_s3eExtGetHash },
    { NULL, NULL }
};
