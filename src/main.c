/* Supercow -- PS Vita loader.
 *
 * Maps the game's Marmalade XE3U image (Supercow.s3e.raw, made by
 * scripts/prepare_game.sh) into memory with kubridge, points its import
 * slots at our s3e/EGL/GLES shims (src/s3e/), and runs its entry point on
 * a thread with a big stack. There is no libs3e_android.so involved: we
 * are the Marmalade runtime.
 */

#include "loader/s3e_loader.h"
#include "platform/log.h"


#include "platform/platform.h"
#include "s3e/s3e_internal.h"

#include <kubridge.h>
#include <psp2/apputil.h>
#include <psp2/kernel/cpu.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/modulemgr.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SF_LOAD_ADDR  0x98000000
#define SF_GAME_STACK (4 * 1024 * 1024)

/* newlib heap backs s3eMallocBase. app_android.icf asks for
 * MemSize = DispAreaQ + 90 MB; FluxGL takes its pools from what is left.
 * This only fits in the extended memory budget that ATTRIBUTE2=12 in
 * param.sfo unlocks (CMakeLists.txt). On the default budget newlib's heap
 * block fails to allocate and every malloc returns NULL. */
#define SF_HEAP_MB 200
int _newlib_heap_size_user = SF_HEAP_MB * 1024 * 1024;

int _vshKernelSearchModuleByName(const char *name, int *unk);
void sf_vita_show_error(const char *msg);

/* Log the reason and show it on screen until the user presses a button.
 * Exiting silently looks exactly like a crash without a dump. */
static void fatal(const char *fmt, ...)
{
    char msg[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    LOGE("FATAL: %s", msg);
    sf_log_flush();
    sf_vita_show_error(msg);
    sceKernelExitProcess(0);
}

static void log_free_memory(const char *when)
{
    SceKernelFreeMemorySizeInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    sceKernelGetFreeMemorySize(&info);
    LOGI("free memory %s: user %d KB, cdram %d KB, phycont %d KB", when,
         info.size_user / 1024, info.size_cdram / 1024, info.size_phycont / 1024);
}

static int file_exists(const char *path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

static int game_thread(SceSize args, void *argp)
{
    LOGI("game thread: entering s3e entry %p", (void *)sf_game.entry);
    sf_game.entry();
    sf_file_sync();
    LOGI("s3e entry returned");
    sf_log_flush();
    sceKernelExitProcess(0);
    return 0;
}

/* kubridge exception handlers: log the faulting PC as a link-time address
 * too, so it can be looked up in Ghidra directly, then pass the exception
 * on to the previous handler. That is the system's, which writes the
 * psp2core dump and shows the crash error; exiting here would hide both. */
static KuKernelExceptionHandler s_prev_handler[3];

static void exception_handler(KuKernelExceptionContext *ctx)
{
    uint32_t pc = ctx->pc, lr = ctx->lr;
    uint32_t type = ctx->exceptionType;
    int in_game = pc >= sf_game.base && pc < sf_game.base + sf_game.text_size;
    LOGE("EXCEPTION type=%u pc=%#08x%s lr=%#08x sp=%#08x far=%#08x",
         (unsigned)type, (unsigned)pc, in_game ? " (game)" : "",
         (unsigned)lr, (unsigned)ctx->sp, (unsigned)ctx->FAR);
    if (in_game)
        LOGE("  game link addr pc=%#08x lr=%#08x",
             (unsigned)sf_s3e_to_link(&sf_game, pc),
             (unsigned)sf_s3e_to_link(&sf_game, lr));
    LOGE("  r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x",
         (unsigned)ctx->r0, (unsigned)ctx->r1, (unsigned)ctx->r2, (unsigned)ctx->r3,
         (unsigned)ctx->r4, (unsigned)ctx->r5, (unsigned)ctx->r6, (unsigned)ctx->r7);
    {
        const uint32_t *sp = (const uint32_t *)ctx->sp;
        int i;
        for (i = 0; i < 16; i += 4)
            LOGE("  sp+%02x: %08x %08x %08x %08x", i * 4, (unsigned)sp[i],
                 (unsigned)sp[i + 1], (unsigned)sp[i + 2], (unsigned)sp[i + 3]);
    }
    sf_log_flush();
    if (type < 3 && s_prev_handler[type])
        s_prev_handler[type](ctx);
    /* No handler to chain to: returning would retry the faulting
     * instruction forever. */
    sceKernelExitProcess(0);
}

static void install_exception_handlers(void)
{
    KuKernelExceptionHandlerOpt opt;
    uint32_t type;

    memset(&opt, 0, sizeof(opt));
    opt.size = sizeof(opt);
    for (type = KU_KERNEL_EXCEPTION_TYPE_DATA_ABORT;
         type <= KU_KERNEL_EXCEPTION_TYPE_UNDEFINED_INSTRUCTION; type++)
        if (kuKernelRegisterExceptionHandler(type, exception_handler,
                                             &s_prev_handler[type], &opt) < 0)
            LOGW("kubridge has no exception handlers (type %u); "
                 "crashes will only show up as psp2core dumps", (unsigned)type);
}

#include <lzma.h>
static int sc_try_unpack_s3e(const char *dst_path, char *err_buf, size_t err_sz)
{
    char src_path[300];
    FILE *fi, *fo;
    long in_sz;
    uint8_t *inbuf = NULL, *outbuf = NULL;
    lzma_stream strm = LZMA_STREAM_INIT;
    lzma_ret ret = LZMA_OK;
    int ok = 0;

    snprintf(src_path, sizeof(src_path), "%s/SupercowAndroidPaid.s3e", sf_data_dir);
    fi = fopen(src_path, "rb");
    if (!fi) {
        snprintf(err_buf, err_sz, "Missing %s", src_path);
        return 0;
    }
    fseek(fi, 0, SEEK_END);
    in_sz = ftell(fi);
    fseek(fi, 0, SEEK_SET);
    if (in_sz <= 13 || in_sz > 16 * 1024 * 1024) {
        snprintf(err_buf, err_sz, "Bad size (%ld) for %s", in_sz, src_path);
        fclose(fi);
        return 0;
    }
    inbuf = (uint8_t *)malloc((size_t)in_sz);
    outbuf = (uint8_t *)malloc(65536);
    if (!inbuf || !outbuf) {
        snprintf(err_buf, err_sz, "Out of memory unpacking s3e");
        free(inbuf); free(outbuf); fclose(fi);
        return 0;
    }
    if (fread(inbuf, 1, (size_t)in_sz, fi) != (size_t)in_sz) {
        snprintf(err_buf, err_sz, "Read failed: %s", src_path);
        free(inbuf); free(outbuf); fclose(fi);
        return 0;
    }
    fclose(fi);
    fo = fopen(dst_path, "wb");
    if (!fo) {
        snprintf(err_buf, err_sz, "Cannot write %s", dst_path);
        free(inbuf); free(outbuf);
        return 0;
    }
    ret = lzma_alone_decoder(&strm, 64 * 1024 * 1024);
    if (ret != LZMA_OK) {
        snprintf(err_buf, err_sz, "lzma_alone_decoder err=%d", (int)ret);
        fclose(fo); remove(dst_path); free(inbuf); free(outbuf);
        return 0;
    }
    strm.next_in = inbuf;
    strm.avail_in = (size_t)in_sz;
    for (;;) {
        strm.next_out = outbuf;
        strm.avail_out = 65536;
        ret = lzma_code(&strm, LZMA_FINISH);
        if (strm.avail_out < 65536) {
            size_t wr = 65536 - strm.avail_out;
            if (fwrite(outbuf, 1, wr, fo) != wr) {
                snprintf(err_buf, err_sz, "Write failed: %s", dst_path);
                break;
            }
        }
        if (ret == LZMA_STREAM_END) { ok = 1; break; }
        if (ret != LZMA_OK) {
            snprintf(err_buf, err_sz, "lzma_code err=%d", (int)ret);
            break;
        }
    }
    lzma_end(&strm);
    fclose(fo);
    free(inbuf);
    free(outbuf);
    if (!ok) {
        remove(dst_path);
        return 0;
    }
    return 1;
}

int main(void)
{
    SceAppUtilInitParam init;
    SceAppUtilBootParam boot;
    SceUID thid;
    char s3e_path[300];

    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir(sf_data_dir, 0777);
    sf_log_init();
    log_free_memory("at boot");

    scePowerSetArmClockFrequency(444);
    scePowerSetBusClockFrequency(222);
    scePowerSetGpuClockFrequency(222);
    scePowerSetGpuXbarClockFrequency(166);

    memset(&init, 0, sizeof(init));
    memset(&boot, 0, sizeof(boot));
    sceAppUtilInit(&init, &boot);

    /* Probe the heap before anything else needs it: the loader's first
     * allocation is the 9.7 MB image. */
    {
        void *probe = malloc(16 * 1024 * 1024);
        if (!probe)
            fatal("Could not reserve the %d MB game heap.\n\n"
                  "Reinstall the full VPK: its param.sfo unlocks the extended memory budget.",
                  SF_HEAP_MB);
        free(probe);
    }

    if (!file_exists("ur0:data/libshacccg.suprx") && !file_exists("ur0:data/external/libshacccg.suprx"))
        fatal("ur0:data/libshacccg.suprx is missing.\n\n"
              "It is the shader compiler FluxGL needs. Extract it with ShaRKBR33D.");
    snprintf(s3e_path, sizeof(s3e_path), "%s/Supercow.s3e.raw", sf_data_dir);
    if (!file_exists(s3e_path)) {
        char uerr[256] = "unknown error";
        if (!sc_try_unpack_s3e(s3e_path, uerr, sizeof(uerr)))
            fatal("Failed to unpack SupercowAndroidPaid.s3e.\n\n%s\n\n"
                  "Copy game assets to %s/.", uerr, sf_data_dir);
    }

    /* kubridge is linked weakly, so a missing plugin shows up here as a
     * readable message instead of an import failure at boot. */
    {
        int search_unk[2];
        if (_vshKernelSearchModuleByName("kubridge", search_unk) < 0)
            fatal("kubridge.skprx is not loaded.\n\n"
                  "Add it under *KERNEL in ux0:tai/config.txt and reboot.");
    }

    install_exception_handlers();

    {
        char ram[300];
        snprintf(ram, sizeof(ram), "%s/ram", sf_data_dir);
        sceIoMkdir(ram, 0777);
    }
    sf_device_init(NULL);

    if (sf_s3e_load(&sf_game, s3e_path, SF_LOAD_ADDR,
                    sf_import_resolve, sf_import_stub) < 0) {
#if SF_RELEASE
        fatal("Could not load %s.\n\nRun the debug build for details.", s3e_path);
#else
        fatal("Could not load %s.\n\nSee %s/debug.log for the reason.", s3e_path, sf_data_dir);
#endif
    }
    LOGI("%d imports left unresolved", sf_game.unresolved);
    log_free_memory("after mapping the game");
    sf_device_init(sf_game.config);
    extern void sc_apply_patches(const sf_s3e_module *mod); sc_apply_patches(&sf_game);
    /* sf_packs_register(); */

    /* The game's main thread gets core 0 to itself; its loader threads run
     * on core 1 and the audio mixer on core 2 (platform/vita.c). */
    thid = sceKernelCreateThread("sf_game", game_thread, 0x40, SF_GAME_STACK, 0,
                                 SCE_KERNEL_CPU_MASK_USER_0, NULL);
    if (thid < 0)
        fatal("Cannot create the game thread (%#x).", (unsigned)thid);
    int start_rc = sceKernelStartThread(thid, 0, NULL);
    if (start_rc < 0) fatal("Cannot start game thread (%#x).", (unsigned)start_rc);
    sceKernelWaitThreadEnd(thid, NULL, NULL);
    return 0;
}
