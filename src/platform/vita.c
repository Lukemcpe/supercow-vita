/* PS Vita implementation of platform.h. */
#include "platform/platform.h"
#include "platform/log.h"

#include <kubridge.h>
#include <psp2/audioout.h>
#include <psp2/common_dialog.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/openpsid.h>
#include <psp2/message_dialog.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/touch.h>
#include <vitaGL.h>  /* FluxGL compatibility header */

#include <stdio.h>
#include <string.h>

#ifndef SCE_KERNEL_MEMBLOCK_TYPE_USER_RX
#define SCE_KERNEL_MEMBLOCK_TYPE_USER_RX 0x0C20D050
#endif

char sf_data_dir[256] = "ux0:data/supercow";

static int s_gl_inited;

static SceUID alloc_at(const char *name, SceKernelMemBlockType type, uintptr_t addr, uint32_t size)
{
    SceKernelAllocMemBlockKernelOpt opt;
    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    opt.attr = 0x1;                 /* has fixed virtual base */
    opt.field_C = (SceUInt32)addr;
    return kuKernelAllocMemBlock(name, type, size, &opt);
}

uintptr_t sf_plat_map_image(uintptr_t addr, uint32_t text_size, uint32_t data_size)
{
    SceUID t = alloc_at("sf_text", SCE_KERNEL_MEMBLOCK_TYPE_USER_RX, addr, text_size);
    SceUID d = alloc_at("sf_data", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, addr + text_size, data_size);
    if (t < 0 || d < 0) {
        LOGE("kuKernelAllocMemBlock failed: text=%#x data=%#x", t, d);
        return 0;
    }
    return addr;
}

void sf_plat_write_text(void *dst, const void *src, uint32_t len)
{
    kuKernelCpuUnrestrictedMemcpy(dst, src, len);
}

void sf_plat_flush(void *addr, uint32_t len)
{
    kuKernelFlushCaches(addr, len);
}

uint64_t sf_plat_time_us(void)
{
    return sceKernelGetProcessTimeWide();
}

void sf_plat_sleep_us(uint32_t us)
{
    sceKernelDelayThread(us);
}

void sf_plat_worker_thread(void)
{
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), SCE_KERNEL_CPU_MASK_USER_1);
}

/* The OpenPSID is unique per console and survives reinstalls, like the
 * Android ID the game gets on a phone. */
const char *sf_plat_device_id(void)
{
    static char id[33];
    SceKernelOpenPsId psid;
    int i;

    if (!id[0]) {
        memset(&psid, 0, sizeof(psid));
        sceKernelGetOpenPsId(&psid);
        for (i = 0; i < 16; i++)
            snprintf(id + i * 2, 3, "%02x", (unsigned char)psid.id[i]);
    }
    return id;
}

/* sceAudioOutOutput blocks until the previous block has played, so this
 * thread runs at exactly the output rate. */
#define AUDIO_GRAIN 1024

static sf_audio_fill s_audio_fill;
static int s_audio_rate;

static int audio_thread(SceSize args, void *argp)
{
    static int16_t buf[2][AUDIO_GRAIN * 2];
    int port, cur = 0;

    port = sceAudioOutOpenPort(SCE_AUDIO_OUT_PORT_TYPE_BGM, AUDIO_GRAIN, s_audio_rate,
                               SCE_AUDIO_OUT_MODE_STEREO);
    if (port < 0) {
        LOGE("sceAudioOutOpenPort failed: %#x", port);
        return 0;
    }
    for (;;) {
        s_audio_fill(buf[cur], AUDIO_GRAIN);
        sceAudioOutOutput(port, buf[cur]);
        cur ^= 1;
    }
    return 0;
}

void sf_plat_audio_start(int rate, sf_audio_fill fill)
{
    SceUID th;
    s_audio_fill = fill;
    s_audio_rate = rate;
    th = sceKernelCreateThread("sf_audio", audio_thread, 0x10000100, 0x10000, 0,
                               SCE_KERNEL_CPU_MASK_USER_2, NULL);
    if (th < 0 || sceKernelStartThread(th, 0, NULL) < 0)
        LOGE("cannot start the audio thread: %#x", th);
}

void sf_plat_gl_init(int width, int height)
{
    /* Small legacy pool (the game is GLES2, not immediate mode); the RAM
     * threshold leaves the rest of main memory to the game's heap. */
    /* Compiled shaders persist here, so only the first boot (and the first
     * sight of each effect) pays for SceShaccCg. */
    LOGI("SC_BOOT: starting FluxGL");
    vglSetShaderCachePath("ux0:data/supercow/flux_shader_cache");
    vglSetupRuntimeShaderCompiler(SHARK_OPT_UNSAFE, SHARK_ENABLE, SHARK_ENABLE, SHARK_ENABLE);
    vglInitExtended(0x100000, width, height, 0x1000000, SCE_GXM_MULTISAMPLE_NONE);
    if (vglApplyProfile(VGL_PROFILE_CACHED)) {
        LOGI("SC_GL: FluxGL 1.1.0 CACHED");
    } else {
        LOGW("SC_GL: FluxGL CACHED rejected");
    }
    /* Supercow uses a 960x544 surface even on TV. Its pitch is 960 pixels. */
    if (width == 960 && height == 544) vglSetDisplayCallback(sc_cursor_draw);
    s_gl_inited = 1;
}

/* Show msg in a system dialog and wait for the user to dismiss it. The
 * dialog draws over a GXM display, so FluxGL comes up first if the game
 * has not started it yet. Only the main thread calls this, before the game
 * thread runs. */
void sf_vita_show_error(const char *msg)
{
    SceMsgDialogUserMessageParam user;
    SceMsgDialogParam param;

    if (!s_gl_inited) {
        vglInitExtended(0, 960, 544, 0x100000, SCE_GXM_MULTISAMPLE_NONE);
        s_gl_inited = 1;
    }
    memset(&user, 0, sizeof(user));
    user.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
    user.msg = (const SceChar8 *)msg;
    sceMsgDialogParamInit(&param);
    param.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    param.userMsgParam = &user;
    if (sceMsgDialogInit(&param) < 0)
        return;
    while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);
    }
    sceMsgDialogTerm();
}

#if !SF_RELEASE
static uint64_t sc_swap_entered;
#endif
extern int sc_ime_is_active(void);
void sf_plat_swap(void)
{
#if !SF_RELEASE
    sc_swap_entered = sf_plat_time_us();
#endif
    int ime_on = sc_ime_is_active();
    /* FluxGL supplies the real render target to sceCommonDialogUpdate. */
    if (ime_on) { sc_cursor_suspend(); sc_menu_suspend(); }
    vglSwapBuffers(ime_on ? GL_TRUE : GL_FALSE);
}

#if !SF_RELEASE
/* Rounded up in 0.25 ms buckets. Reserve the last bin for >= 128 ms. */
static unsigned sc_percentile(const unsigned *bins, unsigned n, unsigned percent)
{
    unsigned target = (n * percent + 99) / 100;
    for (unsigned i = 0; i < 512; ++i) {
        if (target <= bins[i]) return i * 250;
        target -= bins[i];
    }
    return 128000;
}
#endif

/* Count refreshes already spent rendering or blocked by FluxGL. Wait
 * only for the missing refreshes. Rebase after stalls and suspend. */
void sf_plat_pace(int fps)
{
    static unsigned previous;
    static int ready;
    unsigned interval = fps == 60 ? 1u : 2u;
    unsigned now = (unsigned)sceDisplayGetVcount();
    unsigned elapsed = now - previous;
    if (ready && elapsed < interval) {
        if (sceDisplayWaitVblankStartMulti(interval - elapsed) < 0)
            sf_plat_sleep_us((interval - elapsed) * 16683u);
        now = (unsigned)sceDisplayGetVcount();
    }
#if !SF_RELEASE
    /* End-of-loop timing is distinct from submission time in prof.c. */
    static uint64_t last, start;
    static unsigned samples, gaps, over20, over40, peak;
    static unsigned bins[513], work_bins[513], work_samples;
    static int last_fps;
    uint64_t us = sf_plat_time_us();
    if (ready && last_fps == fps) {
        uint64_t delta = us - last;
        ++samples;
        ++bins[delta >= 128000 ? 512 : (delta + 249) / 250];
        if (sc_swap_entered > last && sc_swap_entered <= us) {
            uint64_t work = sc_swap_entered - last;
            ++work_bins[work >= 128000 ? 512 : (work + 249) / 250];
            ++work_samples;
        }
        gaps += now - previous > interval;
        over20 += delta > 20000;
        over40 += delta > 40000;
        if (delta > peak) peak = delta > UINT32_MAX ? UINT32_MAX : (unsigned)delta;
    }
    if (!ready || last_fps != fps || us - start >= 10000000) {
        if (samples) {
            LOGI("SC_PACE: fps=%d frames=%u late=%u >20ms=%u >40ms=%u p95=%u p99=%u max=%u pre_swap_p95=%u us",
                 last_fps, samples, gaps, over20, over40,
                 sc_percentile(bins, samples, 95), sc_percentile(bins, samples, 99), peak,
                 work_samples ? sc_percentile(work_bins, work_samples, 95) : 0);
            VglFluxStats stats;
            vglGetFluxStats(&stats, GL_TRUE);
            LOGI("SC_FLUX: skipped_tex=%u skipped_prog=%u sprite_batches=%u",
                 (unsigned)stats.skipped_textures, (unsigned)stats.skipped_programs,
                 (unsigned)stats.sprite_batches);
        }
        memset(bins, 0, sizeof(bins));
        memset(work_bins, 0, sizeof(work_bins));
        work_samples = 0;
        samples = gaps = over20 = over40 = peak = 0;
        start = us;
    }
    last_fps = fps;
    last = us;
#endif
    previous = now;
    ready = 1;
}

void sf_plat_gl_mem_free(uint32_t *vram_kb, uint32_t *ram_kb)
{
    *vram_kb = (uint32_t)(vglMemFree(VGL_MEM_VRAM) >> 10);
    *ram_kb = (uint32_t)(vglMemFree(VGL_MEM_RAM) >> 10);
}

void *sf_plat_gl_proc(const char *name)
{
    return vglGetProcAddress(name);
}

/* On a PS TV, use the first paired controller. Keep the system port as
 * a fallback, never OR both samples (port 0 can mirror the same pad). */
static int sc_read_pad(SceCtrlData *pad, int tv)
{
    static int port, last_port = -1;
    static uint64_t refresh;
    int result = 0, used = 0;
    if (tv) {
        uint64_t now = sf_plat_time_us();
        if (now >= refresh) {
            SceCtrlPortInfo info = {0};
            port = 0;
            if (sceCtrlGetControllerPortInfo(&info) >= 0) {
                for (int i = 1; i <= 4; ++i) {
                    if (info.port[i] == SCE_CTRL_TYPE_DS3 || info.port[i] == SCE_CTRL_TYPE_DS4) {
                        port = i;
                        break;
                    }
                }
            }
            refresh = now + 500000;
        }
        if (port) {
            result = sceCtrlPeekBufferPositive2(port, pad, 1);
            if (result > 0) used = port;
            else { port = 0; refresh = now + 100000; }
        }
    }
    if (!used) result = sceCtrlPeekBufferPositive(0, pad, 1);
    if (result <= 0 || (pad->buttons & SCE_CTRL_INTERCEPTED)) return 0;
    /* An empty sample during pairing would otherwise move both sticks
     * all the way to the top left. */
    if (tv && !pad->buttons && !(pad->lx | pad->ly | pad->rx | pad->ry)) return 0;
    if (used != last_port) {
        last_port = used;
        LOGI("SC_PAD: tv=%d port=%d", tv, used);
    }
    return 1;
}

void sf_plat_input(sf_input *out)
{
    static int inited, tv;
    static const struct { uint32_t sce, sf; } map[] = {
        { SCE_CTRL_UP, SF_BTN_UP }, { SCE_CTRL_DOWN, SF_BTN_DOWN },
        { SCE_CTRL_LEFT, SF_BTN_LEFT }, { SCE_CTRL_RIGHT, SF_BTN_RIGHT },
        { SCE_CTRL_CROSS, SF_BTN_CROSS }, { SCE_CTRL_CIRCLE, SF_BTN_CIRCLE },
        { SCE_CTRL_SQUARE, SF_BTN_SQUARE }, { SCE_CTRL_TRIANGLE, SF_BTN_TRIANGLE },
        { SCE_CTRL_LTRIGGER | SCE_CTRL_L1, SF_BTN_L },
        { SCE_CTRL_RTRIGGER | SCE_CTRL_R1, SF_BTN_R },
        { SCE_CTRL_START, SF_BTN_START }, { SCE_CTRL_SELECT, SF_BTN_SELECT },
    };
    SceCtrlData pad;
    SceTouchData touch;
    unsigned i;

    if (!inited) {
        tv = sceKernelIsPSVitaTV() == 1;
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        if (tv) sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
        inited = 1;
    }
    memset(out, 0, sizeof(*out));
    if (sc_read_pad(&pad, tv)) {
        for (i = 0; i < sizeof(map) / sizeof(map[0]); i++)
            if (pad.buttons & map[i].sce)
                out->buttons |= map[i].sf;
        out->lx = (int)pad.lx - 128;
        out->ly = (int)pad.ly - 128;
        out->rx = (int)pad.rx - 128;
        out->ry = (int)pad.ry - 128;
    }

    /* Keep the PS TV system touch pointer available alongside front touch. */
    if (sceTouchPeek(SCE_TOUCH_PORT_FRONT, &touch, 1) > 0) {
        for (i = 0; i < touch.reportNum && i < SF_MAX_TOUCH / 2; i++) {
            out->touch[i].id = touch.report[i].id;
            out->touch[i].x = touch.report[i].x / 2;
            out->touch[i].y = touch.report[i].y / 2;
        }
        out->touch_count = (int)i;
    }
}
