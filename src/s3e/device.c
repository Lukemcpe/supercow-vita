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
static int sc_fire_particles = 50;
static int sc_archive_cache_mb = 8;
static int sc_vfp_math = 1;
static int sc_interpolation = 1;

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
                "hide_arrows = 0\n"
                "# Accelerate the Paid build's software float routines on Vita.\n"
                "vfp_math = 1\n"
                "# Preserve the fractional render step during gameplay.\n"
                "interpolation = 1\n"
                "# Fire particle density in percent (25, 50, 75 or 100).\n"
                "fire_particles = 50\n"
                "# RAM cache for uploads.dz in MiB (0, 4 or 8).\n"
                "archive_cache_mb = 8\n");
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
        } else if (!strcmp(key, "vfp_math")) {
            if (!strcmp(value, "0") || !strcmp(value, "1")) sc_vfp_math = value[0] == '1';
        } else if (!strcmp(key, "interpolation")) {
            if (!strcmp(value, "0") || !strcmp(value, "1")) sc_interpolation = value[0] == '1';
        } else if (!strcmp(key, "fire_particles")) {
            if (!strcmp(value, "25") || !strcmp(value, "50") ||
                !strcmp(value, "75") || !strcmp(value, "100"))
                sc_fire_particles = atoi(value);
        } else if (!strcmp(key, "archive_cache_mb")) {
            if (!strcmp(value, "0") || !strcmp(value, "4") || !strcmp(value, "8"))
                sc_archive_cache_mb = atoi(value);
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
int sc_get_fire_particles(void) { sc_load_config(); return sc_fire_particles; }
int sc_get_archive_cache_mb(void) { sc_load_config(); return sc_archive_cache_mb; }
int sc_get_hide_arrows(void) { sc_load_config(); return sc_hide_arrows; }
int sc_get_vfp_math(void) { sc_load_config(); return sc_vfp_math; }
int sc_get_interpolation(void) { sc_load_config(); return sc_interpolation; }
int sc_get_language(void) { sc_load_config(); return sc_lang; }
int sc_get_target_fps(void) { sc_load_config(); return sc_target_fps; }
void sc_toggle_fps(void) {
    sc_load_config();
    sc_target_fps = (sc_target_fps == 60) ? 30 : 60;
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

/* Called only from the main loop, after swap and input queue consumption.
 * Sample once, as close as possible to the next simulation step. */
void sc_frame_yield(void)
{
    sf_plat_pace(sc_target_fps);
    sf_s3eDeviceYield(0);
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
/* A single audio thread owns the borrowed decoder until it finishes
 * this block. Replacement and stop never wait for a memory card read. */
static stb_vorbis *sc_bgm_reading;
static SceKernelLwMutexWork sc_audio_mtx;
static int sc_audio_mtx_ok = 0;
static volatile int sc_bgm_playing = 0;
static volatile int sc_bgm_loop = 1;
static volatile float sc_bgm_vol = 0.8f;
static volatile float sc_sfx_vol = 0.8f;
static volatile int sc_bass_inited = 0;

#define SC_OUTPUT_RATE 44100
/* Metadata only. Allow a complete locale plus the common sound effects.
 * PCM is allocated on demand and released by SampleFree. */
#define SC_MAX_SFX 512
#define SC_SFX_VOICES 16
typedef struct {
    int used;
    int16_t *pcm;
    int samples;
    int channels;
    int rate;
} sc_sfx_sample_t;
typedef struct {
    unsigned channel;
    int active, loop;
    int sfx_id;
    int pos;
    int phase;  /* fractional source frame in units of 1 / SC_OUTPUT_RATE */
    float vol;
} sc_sfx_voice_t;
static sc_sfx_sample_t sc_sfx_bank[SC_MAX_SFX];
static sc_sfx_voice_t sc_sfx_voices[SC_SFX_VOICES];
/* A channel can be stopped, restarted or freed during mixing. Borrow
 * PCM for one block and publish positions only to the original play. */
typedef struct { int16_t *pcm; int retire, restarted; } sc_mix_pin_t;
static sc_mix_pin_t sc_pins[SC_SFX_VOICES];
#if !SF_RELEASE
static int sc_map_trace_left, sc_live_samples, sc_loaded, sc_freed;
#endif

/* Hand stb only the first complete logical stream. In particular, a read
 * beyond its last page must never become part of the next sound. */
static int sc_ogg_size(const uint8_t *data, int limit)
{
    int at = 0;
    if (!data || limit < 64) return 0;
    while (limit - at >= 27) {
        const uint8_t *p = data + at;
        int segments = p[26], size = 27 + segments;
        if (memcmp(p, "OggS", 4) || p[4] || size > limit - at) return 0;
        for (int i = 0; i < segments; ++i) size += p[27 + i];
        if (size > limit - at) return 0;
        at += size;
        if (p[5] & 4) return at;
    }
    return 0;
}

static int sc_sfx_add_ogg_mem(const uint8_t *data, int max_bytes)
{
    int err = 0, slot, bytes = sc_ogg_size(data, max_bytes);
    if (!bytes) return 0;
    stb_vorbis *v = stb_vorbis_open_memory(data, bytes, &err, NULL);
    if (!v) return 0;
    stb_vorbis_info info = stb_vorbis_get_info(v);
    int ch = info.channels;
    unsigned frames = stb_vorbis_stream_length_in_samples(v);
    /* Bound the allocation in bytes, not seconds. Long mono dialogue and
     * ambience fit without padding every small effect to ten seconds. */
    if (ch < 1 || ch > 2 || info.sample_rate < 8000 || info.sample_rate > 96000 ||
        !frames || frames > (4u * 1024 * 1024) / (sizeof(int16_t) * ch)) {
        stb_vorbis_close(v);
        return 0;
    }
    int16_t *pcm = malloc((size_t)frames * ch * sizeof(*pcm));
    int got = pcm ? stb_vorbis_get_samples_short_interleaved(v, ch, pcm, (int)frames * ch) : 0;
    stb_vorbis_close(v);
    if (got <= 0) { free(pcm); return 0; }

    /* Publish a complete sample under the same lock as playback. */
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (slot = 0; slot < SC_MAX_SFX; ++slot)
        if (!sc_sfx_bank[slot].used) break;
    if (slot < SC_MAX_SFX)
        sc_sfx_bank[slot] = (sc_sfx_sample_t){1, pcm, got, ch, (int)info.sample_rate};
#if !SF_RELEASE
    if (slot < SC_MAX_SFX) { ++sc_live_samples; ++sc_loaded; }
#endif
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    if (slot == SC_MAX_SFX) {
        free(pcm);
        LOGW("BASS: sample bank full");
        return 0;
    }
    LOGV("BASS: load handle=%#x rate=%u frames=%d", 0x2000u + slot, info.sample_rate, got);
    return 0x2000 + slot;
}

/* The Paid game calls SampleGetChannel (5), sets attributes, calls
 * ChannelPlay (8) and then polls ChannelIsActive (9) once per frame.
 * Keep a distinct token per play so stale queries cannot track a recycled
 * voice. This function runs with the mixer lock held. */
static int sc_sfx_get_channel(int slot)
{
    static unsigned next = 0x4000;
    sc_sfx_voice_t *choice = NULL;
    if (!sc_sfx_bank[slot].used) return 0;
    for (int i = 0; i < SC_SFX_VOICES; ++i) {
        sc_sfx_voice_t *v = &sc_sfx_voices[i];
        if (v->channel && v->sfx_id == slot) {
            choice = v;
            break;
        }
        if (!choice || !v->channel) {
            choice = v;
            continue;
        }
        if (!choice->channel) continue;
        /* A burst of pickups should not cut off a long line just because
         * it started first. Prefer a non-loop closest to its end, comparing
         * the remaining duration at the two original sampling rates. */
        if (choice->loop != v->loop) {
            if (!v->loop) choice = v;
            continue;
        }
        const sc_sfx_sample_t *a = &sc_sfx_bank[v->sfx_id];
        const sc_sfx_sample_t *b = &sc_sfx_bank[choice->sfx_id];
        if ((int64_t)(a->samples - v->pos) * b->rate <
            (int64_t)(b->samples - choice->pos) * a->rate)
            choice = v;
    }
    if (next >= 0x7fffffffu) next = 0x4000;
    *choice = (sc_sfx_voice_t){ .channel = next++, .sfx_id = slot, .vol = 0.9f };
    return (int)choice->channel;
}

static int sc_sfx_command(int idx, uint32_t handle, uint32_t arg, uint32_t value)
{
    int result = 0;
    int16_t *retired = NULL;
#if !SF_RELEASE
    int trace = 0, sample = 0, frames = 0, rate = 0;
#endif
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    if (handle >= 0x2000u && handle < 0x2000u + SC_MAX_SFX) {
        int slot = (int)handle - 0x2000;
        if (idx == 5) result = sc_sfx_get_channel(slot);
        /* SampleFree (15) removes the sample. SampleStop (16) keeps it. */
        if ((idx == 15 || idx == 16) && sc_sfx_bank[slot].used) {
            for (int i = 0; i < SC_SFX_VOICES; ++i)
                if (sc_sfx_voices[i].sfx_id == slot)
                    sc_sfx_voices[i] = (sc_sfx_voice_t){0};
            if (idx == 15) {
                retired = sc_sfx_bank[slot].pcm;
                /* One channel per sample (sc_sfx_get_channel). */
                for (int i = 0; i < SC_SFX_VOICES; ++i) {
                    if (sc_pins[i].pcm == retired) {
                        sc_pins[i].retire = 1;
                        retired = NULL;
                        break;
                    }
                }
                sc_sfx_bank[slot] = (sc_sfx_sample_t){0};
#if !SF_RELEASE
                --sc_live_samples;
                ++sc_freed;
#endif
            }
            result = 1;
        }
    } else if (handle >= 0x4000u) {
        for (int i = 0; i < SC_SFX_VOICES; ++i) {
            sc_sfx_voice_t *v = &sc_sfx_voices[i];
            if (v->channel != handle) continue;
            switch (idx) {
            case 3:
                /* Supercow passes percent volume and also a requested
                 * frequency. Keep the OGG rate for localized dialogue. */
                if (arg == 2) {
                    float level;
                    memcpy(&level, &value, sizeof(level));
                    if (level >= 0 && level <= 100) v->vol = level * 0.009f;
                }
                result = 1;
                break;
            case 6:
                if (value & 4) v->loop = (arg & 4) != 0;
                result = v->loop ? 4 : 0;
                break;
            case 8:
                if (arg || !v->active) {
                    v->pos = v->phase = 0;
                    if (sc_pins[i].pcm) sc_pins[i].restarted = 1;
                }
                v->active = result = 1;
#if !SF_RELEASE
                trace = sc_map_trace_left > 0;
                if (trace) --sc_map_trace_left;
                sample = v->sfx_id;
                frames = sc_sfx_bank[sample].samples;
                rate = sc_sfx_bank[sample].rate;
#endif
                break;
            case 9: result = v->active; break;
            case 11: *v = (sc_sfx_voice_t){0}; result = 1; break;
            }
            break;
        }
    }
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    if (retired) free(retired);
#if !SF_RELEASE
    if (trace) LOGI("BASS_Map: play sample=%#x channel=%#x", 0x2000u + sample, (unsigned)handle);
    /* A frame count and rate can be matched back to an archive entry.
     * Log outside the audio lock and skip the bulk of short effects. */
    if (rate && (rate != SC_OUTPUT_RATE || frames >= 2 * rate))
        LOGV("SC_AUDIO: play sample=%#x channel=%#x frames=%d rate=%d",
             0x2000u + sample, (unsigned)handle, frames, rate);
    if (!result && (idx == 5 || idx == 8))
        LOGW("SC_AUDIO: failed idx=%d handle=%#x", idx, (unsigned)handle);
#endif
    return result;
}

/* Changing music does not stop any SFX left over from the intro. Use the
 * map track request as the scene boundary, even when the OGG is absent.
 * Preserve the sample bank and allow the map to play new sounds immediately. */
static void sc_sfx_enter_map(void)
{
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
#if !SF_RELEASE
    int stopped = 0, live = sc_live_samples, loaded = sc_loaded, freed = sc_freed;
    for (int i = 0; i < SC_SFX_VOICES; ++i) stopped += sc_sfx_voices[i].active;
    sc_map_trace_left = 8;
#endif
    memset(sc_sfx_voices, 0, sizeof(sc_sfx_voices));
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    LOGI("BASS_Map: stopped=%d live=%d loaded=%d freed=%d", stopped, live, loaded, freed);
}

static void sc_sfx_mix_into(int16_t *dst, int frames)
{
    sc_sfx_voice_t voices[SC_SFX_VOICES];
    sc_sfx_sample_t samples[SC_SFX_VOICES];
    int16_t *release[SC_SFX_VOICES];
    int nrelease = 0;
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    float volume = sc_sfx_vol;
    memcpy(voices, sc_sfx_voices, sizeof(voices));
    for (int i = 0; i < SC_SFX_VOICES; ++i) {
        if (!voices[i].active) continue;
        samples[i] = sc_sfx_bank[voices[i].sfx_id];
        sc_pins[i] = (sc_mix_pin_t){ .pcm = samples[i].pcm };
    }
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);

    for (int i = 0; i < SC_SFX_VOICES; ++i) {
        sc_sfx_voice_t *vx = &voices[i];
        if (!vx->active) continue;
        const sc_sfx_sample_t *sx = &samples[i];
        if (!sx->used || !sx->pcm || vx->pos >= sx->samples) {
            vx->active = 0;
            continue;
        }
        float gain = vx->vol * volume;
        for (int f = 0; f < frames && vx->pos < sx->samples; ++f) {
            const int16_t *p = sx->pcm + vx->pos * sx->channels;
            float l = p[0], r = p[sx->channels - 1];
            int mix_l, mix_r;
            if (vx->phase && vx->pos + 1 < sx->samples) {
                float t = (float)vx->phase / SC_OUTPUT_RATE;
                l += (p[sx->channels] - l) * t;
                r += (p[2 * sx->channels - 1] - r) * t;
            }
            l *= gain;
            r *= gain;
            /* Keep the remainder across output blocks. No pitch change
             * for 22.05 kHz speech, no floating-point position drift. */
            if (sx->rate == SC_OUTPUT_RATE) {
                ++vx->pos;
            } else {
                vx->phase += sx->rate;
                vx->pos += vx->phase / SC_OUTPUT_RATE;
                vx->phase %= SC_OUTPUT_RATE;
            }
            if (vx->loop && vx->pos >= sx->samples) vx->pos %= sx->samples;
            mix_l = (int)dst[f * 2] + (int)l;
            mix_r = (int)dst[f * 2 + 1] + (int)r;
            if (mix_l > 32767) mix_l = 32767; else if (mix_l < -32768) mix_l = -32768;
            if (mix_r > 32767) mix_r = 32767; else if (mix_r < -32768) mix_r = -32768;
            dst[f * 2] = (int16_t)mix_l;
            dst[f * 2 + 1] = (int16_t)mix_r;
        }
        if (vx->pos >= sx->samples) vx->active = 0;
    }

    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    for (int i = 0; i < SC_SFX_VOICES; ++i) {
        sc_mix_pin_t pin = sc_pins[i];
        if (!pin.pcm) continue;
        sc_pins[i] = (sc_mix_pin_t){0};
        if (pin.retire) release[nrelease++] = pin.pcm;
        sc_sfx_voice_t *live = &sc_sfx_voices[i];
        if (pin.restarted || !live->active || live->channel != voices[i].channel) continue;
        if (!voices[i].active) *live = (sc_sfx_voice_t){0};
        else {
            live->pos = voices[i].pos;
            live->phase = voices[i].phase;
        }
    }
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    for (int i = 0; i < nrelease; ++i) free(release[i]);
}

/* Under sc_audio_mtx. A detached decoder still in use will be closed by
 * sc_bgm_decode after its read. It can never be handed to a new track. */
static stb_vorbis *sc_bgm_replace(stb_vorbis *next)
{
    stb_vorbis *old = sc_bgm_v;
    sc_bgm_v = next;
    sc_bgm_playing = 0;
    return old == sc_bgm_reading ? NULL : old;
}

static int sc_bgm_decode(int16_t *buf)
{
    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    stb_vorbis *v = sc_bgm_playing ? sc_bgm_v : NULL;
    sc_bgm_reading = v;
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    if (!v) return 0;

    int n = stb_vorbis_get_samples_short_interleaved(v, 2, buf, 2048 * 2);
    if (n <= 0 && sc_bgm_loop) {
        stb_vorbis_seek_start(v);
        n = stb_vorbis_get_samples_short_interleaved(v, 2, buf, 2048 * 2);
    }

    if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
    int detached = sc_bgm_v != v;
    sc_bgm_reading = NULL;
    if (detached || !sc_bgm_playing) n = 0;
    else if (n <= 0) sc_bgm_playing = 0;
    if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
    if (detached) stb_vorbis_close(v);
    return n;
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
        int n = sc_bgm_decode(buf);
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
            if (!sc_audio_mtx_ok) {
                if (sceKernelCreateLwMutex(&sc_audio_mtx, "sc_amtx", 0, 0, NULL) < 0) {
                    LOGW("BASS_Init: cannot create mixer lock");
                    return 0;
                }
                sc_audio_mtx_ok = 1;
            }
            sc_audio_port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, 2048, SC_OUTPUT_RATE, SCE_AUDIO_OUT_MODE_STEREO);
            if (sc_audio_port >= 0) {
                int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
                sceAudioOutSetVolume(sc_audio_port, SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH, vol);
                sc_audio_run = 1;
                sc_audio_th = sceKernelCreateThread("sc_audio", sc_bass_audio_thread, 0x10000100, 0x20000, 0, 0x00040000 /* SCE_KERNEL_CPU_MASK_USER_2 */, NULL);
                if (sc_audio_th >= 0 && sceKernelStartThread(sc_audio_th, 0, NULL) >= 0) {
                    sc_bass_inited = 1;
                } else {
                    sc_audio_run = 0;
                    if (sc_audio_th >= 0) sceKernelDeleteThread(sc_audio_th);
                    sc_audio_th = -1;
                    sceAudioOutReleasePort(sc_audio_port);
                    sc_audio_port = -1;
                }
            }
            LOGI("BASS_Init: port=%d th=%d", sc_audio_port, (int)sc_audio_th);
        }
        return sc_bass_inited;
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
                old = sc_bgm_replace(v); /* ChannelPlay follows StreamCreateFile. */
                if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
                if (old) stb_vorbis_close(old);
                LOGI("BASS_Stream: opened %s", full);
                return 0x1001;
            }
            LOGW("BASS_Stream: failed %s (err=%d)", full, err);
        }
        return 0;
    }
    if (r0 == 0x1001 && idx >= 8 && idx <= 11) {
        stb_vorbis *old = NULL;
        int result = 0;
        if (sc_audio_mtx_ok) sceKernelLockLwMutex(&sc_audio_mtx, 1, NULL);
        if (sc_bgm_v) {
            result = 1;
            if (idx == 8) sc_bgm_playing = 1;
            else if (idx == 9) result = sc_bgm_playing;
            else {
                sc_bgm_playing = 0;
                if (idx == 10) old = sc_bgm_replace(NULL);
            }
        }
        if (sc_audio_mtx_ok) sceKernelUnlockLwMutex(&sc_audio_mtx, 1);
        if (old) stb_vorbis_close(old);
        return result;
    }
    if (idx == 3 || idx == 5 || idx == 6 || idx == 8 || idx == 9 || idx == 11 ||
        idx == 15 || idx == 16)
        return sc_sfx_command(idx, r0, r1, r2);
    return 0;
}

/* MarmaladeBass SampleLoadMemory: r0 points to the OGG. The 64-bit
 * offset occupies r2:r3. The byte length is the first stack argument,
 * forwarded by the game's wrapper at image offset 0x86d4. */
static int SOFTFP sc_bass_14(uint32_t addr, uint64_t offset, uint32_t length,
                             uint32_t max_channels, uint32_t flags)
{
    (void)max_channels;
    (void)flags;
    if (addr < 0x81000000u || addr >= 0x99000000u || offset != 0 ||
        length < 64 || length > 0x99000000u - addr) return 0;
#if !SF_RELEASE
    uint64_t t0 = sf_plat_time_us();
#endif
    int h = sc_sfx_add_ogg_mem((const uint8_t *)(uintptr_t)addr, (int)length);
#if !SF_RELEASE
    sf_prof_add(SF_PROF_SAMPLE, sf_plat_time_us() - t0, 0);
#endif
    if (!h) LOGW("BASS: could not decode sample (%u bytes)", (unsigned)length);
    return h;
}

static int SOFTFP sc_bass_hit(int idx, uint32_t r0, uint32_t r1, uint32_t r2, uint32_t r3)
{
    return sc_bass_real(idx, r0, r1, r2, r3);
}
#define BASS_FN(n) static int SOFTFP sc_bass_##n(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { return sc_bass_hit(n, a, b, c, d); }
BASS_FN(0)  BASS_FN(1)  BASS_FN(2)  BASS_FN(3)  BASS_FN(4)
BASS_FN(5)  BASS_FN(6)  BASS_FN(7)  BASS_FN(8)  BASS_FN(9)
BASS_FN(10) BASS_FN(11) BASS_FN(12) BASS_FN(13)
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
