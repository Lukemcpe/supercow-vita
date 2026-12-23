/* Patches to the game's code, applied after loading and before the entry
 * point runs. Each patch checks that the word it replaces is still the
 * expected original instruction, so a different game build is left alone
 * instead of being corrupted.
 */
#include "s3e/game.h"
#include "loader/s3e_loader.h"
#include "platform/platform.h"
#include <string.h>

typedef struct {
    const char *name;
    uint32_t link;       /* link-time address of the instruction */
    uint32_t orig, patched;
} sf_patch;

/* Always applied: fixes for running offline on the Vita.
 *
 * pack check: the boot pack attacher (0x4a69ece0) MD5s every attached pack
 * through 1 KB freads (0x4a1fa6fc) to compare with its Hash attribute,
 * ~320 MB on every launch. Calling the string copy (0x4a004084, same
 * (out, in) shape) instead compares the pack's path, which packs.c writes
 * as the Hash. */
static const sf_patch s_always[] = {
    { "pack check", 0x4a69f028, 0xebed6db3 /* bl 0x4a1fa6fc */, 0xebe59415 /* bl 0x4a004084 */ },
};

/* remove_online (controls.txt, the default): quests.c edits the quest
 * scripts, which are RSA-signed (.sha). FUN_4a6a3af4(path, data, len)
 * verifies a signature for the protected loader (0x4a6a4134), which
 * refuses the file when it returns 0; it now returns 1. The .hash check
 * after it stays, and quests.c answers it. */
static const sf_patch s_remove_online[] = {
    { "quest signatures", 0x4a6a3af4, 0xe92d4ff0 /* push {r4-r11, lr} */, 0xe3a00001 /* mov r0, #1 */ },
    { "quest signatures", 0x4a6a3af8, 0xe1a04000 /* mov r4, r0 */, 0xe12fff1e /* bx lr */ },
};

/* cheats (controls.txt "cheats = 1", the default).
 *
 * shop cheats: the shop's constructor (0x4a65fc28) copies the debug flag
 * (accessor 0x4a1c805c) into its own byte +0x134, and only builds its
 * "Hanger" button to the cheats panel (0x4a656444) when that is set. The
 * flag itself stays off: it is what draws the fps and timing text and the
 * other screens' debug buttons. cheats.c restyles the panel.
 *
 * unlimited energy: the user's flag +0x2a8, set when the Unlimited_Energy
 * item is bought (0x4a285fa4), read through 0x4a285f9c. */
static const sf_patch s_cheats[] = {
    { "shop cheats", 0x4a65fd58, 0xe5d02000 /* ldrb r2, [r0] */, 0xe3a02001 /* mov r2, #1 */ },
    { "unlimited energy", 0x4a285f9c, 0xe5d002a8 /* ldrb r0, [r0, #0x2a8] */, 0xe3a00001 /* mov r0, #1 */ },
};

static void apply(const sf_s3e_module *mod, const sf_patch *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint32_t *at = (uint32_t *)(mod->base + (p[i].link - mod->hdr.base));
        if (*at != p[i].orig) {
            LOGW("patch %s: %#x holds %#x, not %#x; skipped", p[i].name,
                 (unsigned)p[i].link, (unsigned)*at, (unsigned)p[i].orig);
            continue;
        }
        sf_plat_write_text(at, &p[i].patched, sizeof(uint32_t));
        sf_plat_flush(at, sizeof(uint32_t));
        LOGI("patch %s applied at %#x", p[i].name, (unsigned)p[i].link);
    }
}

void sf_apply_patches(const sf_s3e_module *mod)
{
    sf_game_init(mod);
    apply(mod, s_always, sizeof(s_always) / sizeof(s_always[0]));
    sf_ui_install(mod);
    sf_packs_install_unlocks();
    sf_hashes_install();
    sf_prof_install();
    if (sf_option_remove_online())
        apply(mod, s_remove_online, sizeof(s_remove_online) / sizeof(s_remove_online[0]));
    if (sf_option_cheats()) {
        apply(mod, s_cheats, sizeof(s_cheats) / sizeof(s_cheats[0]));
        sf_cheats_install(mod);
    }
}

volatile uint32_t sc_qguard_hits = 0;
volatile uint32_t sc_qguard_last_r5 = 0;
volatile uint32_t sc_qguard_last_r4 = 0;
static uint32_t sc_qguard_reported = 0;

__attribute__((target("arm"), naked))
static void sc_queue_guard(void)
{
    __asm__ volatile(
        "cmp   r5, #0x81000000\n"
        "bcc   1f\n"
        "cmp   r5, #0x99000000\n"
        "bcs   1f\n"
        "tst   r5, #3\n"
        "bne   1f\n"
        "ldr   r3, [r5, #4]\n"
        "cmp   r3, #7\n"
        "bhi   1f\n"
        "bne   0f\n"
        "ldr   r2, [r5]\n"
        "cmp   r2, #0x81000000\n"
        "bcc   1f\n"
        "cmp   r2, #0x99000000\n"
        "bcs   1f\n"
        "0:\n"
        "cmp   r3, #7\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x980515e4\n"
        "1:\n"
        "ldr   r2, 2f\n"
        "ldr   r3, [r2]\n"
        "add   r3, r3, #1\n"
        "str   r3, [r2]\n"
        "ldr   r2, 3f\n"
        "str   r5, [r2]\n"
        "ldr   r2, 4f\n"
        "str   r4, [r2]\n"
        "ldr   r3, [r4, #0x8c]\n"
        "ldr   r2, [r4, #0x90]\n"
        "tst   r3, #3\n"
        "bne   5f\n"
        "cmp   r3, r2\n"
        "bcc   5f\n"
        "push  {r1}\n"
        "ldr   r1, [r4, #0x94]\n"
        "cmp   r3, r1\n"
        "pop   {r1}\n"
        "bcs   5f\n"
        "b     6f\n"
        "5:\n"
        "cmp   r2, #0x81000000\n"
        "bcc   6f\n"
        "cmp   r2, #0x99000000\n"
        "bcs   6f\n"
        "tst   r2, #3\n"
        "bne   6f\n"
        "mov   r3, r2\n"
        "str   r3, [r4, #0x8c]\n"
        "6:\n"
        "str   r3, [r4, #0x7c]\n"
        "ldr   r3, [r4, #0x90]\n"
        "str   r3, [r4, #0x80]\n"
        "ldr   r3, [r4, #0x94]\n"
        "str   r3, [r4, #0x84]\n"
        "ldr   r3, [r4, #0x98]\n"
        "str   r3, [r4, #0x88]\n"
        "ldr   pc, [pc, #-4]\n"
        ".word 0x98051674\n"
        "2: .word sc_qguard_hits\n"
        "3: .word sc_qguard_last_r5\n"
        "4: .word sc_qguard_last_r4\n"
    );
}

/* The Paid engine keeps a simulation accumulator at +16 and a separate
 * elapsed time for rendering at +20. On frames with one or more updates
 * it zeroes the latter, even if the last update left 1..32 ms unused.
 * Send that remainder through its own interpolation path (0x3b67c).
 * Keep the existing 33 ms step, catch-up loop, audio and wall clock. */
static void sc_install_interpolation(const sf_s3e_module *mod)
{
    if (!sc_get_interpolation()) {
        LOGI("SC_INTERP: disabled by config");
        return;
    }
    const uint32_t *w = (const uint32_t *)mod->base;
    /* The previous wait loop is unreachable once sc_install_pacing
     * redirects its entry. Only reuse the exact verified tail. */
    static const uint32_t old_tail[] = {
        0xe0500004, 0xe0c11005, 0xe3510000, 0x03500020, 0x8affffde,
        0xebff1281, 0xe0560000, 0x4affffdb, 0xebff124e, 0xeafffff4
    };
    static const uint32_t tail[] = {
        0x1afffec2, /* bne 0x3b4ec: another simulation step is due */
        0xe5960000, /* ldr r0,[r6]         current scene */
        0xe5941400, /* ldr r1,[r4,#0x400]  IGamePlay */
        0xe1500001, /* cmp r0,r1 */
        0x05d50055, /* ldrbeq r0,[r5,#0x55] pause flag */
        0x03500000, /* cmpeq r0,#0 */
        0x1afffec9, /* bne 0x3b520: other scenes and pause */
        0xe1a06005, /* mov r6,r5           timer state */
        0xe5960010, /* ldr r0,[r6,#16]     remainder after final step */
        0xeaffff1d  /* b 0x3b67c: store, divide by step, restore r6, draw */
    };
    const uint32_t route = 0xea00012e; /* 0x3b51c -> 0x3b9dc, preserve NZCV */
    if (w[0x3b9cc/4] != 0xe59fc004 || w[0x3b9d4/4] != 0xeaffffe4 ||
        w[0x3b438/4] != 0xe59f4278 || w[0x3b444/4] != 0xe08f4004 ||
        w[0x3b494/4] != 0xe59f6230 || w[0x3b49c/4] != 0xe08f6006 ||
        w[0x3b4d4/4] != 0xe1a05006 || w[0x3b4e8/4] != 0xe7946002 ||
        w[0x3b510/4] != 0xe5850010 || w[0x3b514/4] != 0xeb02fad5 ||
        w[0x3b518/4] != 0xe3500000 || w[0x3b51c/4] != 0x1afffff2 ||
        w[0x3b520/4] != 0xe3a00000 || w[0x3b65c/4] != 0xeb02f9f6 ||
        w[0x3b668/4] != 0xe7946003 || w[0x3b66c/4] != 0xeaffffab ||
        w[0x3b67c/4] != 0xe1a03000 || w[0x3b680/4] != 0xe5863014 ||
        w[0x3b684/4] != 0xeafffff1 || w[0x3b6b8/4] != 0xcfda8 ||
        w[0x3b6c4/4] != 0x42040000 || w[0x3b6cc/4] != 0x1219a0 ||
        w[0x3b6d4/4] != 0x9e4 || w[0x3b6d8/4] != 0xa90 ||
        w[0x10b5f4/4] != mod->base + 0x18e0d0 ||
        w[0x10bbd8/4] != mod->base + 0x2007f4 ||
        w[0x10bc84/4] != mod->base + 0x10cc58 ||
        memcmp(w+0x3b9dc/4, old_tail, sizeof(old_tail))) {
        LOGW("SC_INTERP: unknown update loop, leaving original interpolation");
        return;
    }
    void *slot = (void *)(mod->base + 0x3b9dc);
    void *branch = (void *)(mod->base + 0x3b51c);
    sf_plat_write_text(slot, tail, sizeof(tail));
    sf_plat_flush(slot, sizeof(tail));
    if (memcmp(slot, tail, sizeof(tail))) {
        LOGW("SC_INTERP: could not install render step");
        return;
    }
    sf_plat_write_text(branch, &route, sizeof(route));
    sf_plat_flush(branch, sizeof(route));
    LOGI("SC_INTERP: gameplay remainder enabled");
}

/* The Android loop does Yield(0), then retries Yield(time_left) until
 * its integer 33 ms deadline. Keep its input pump, clock, simulation and
 * render calls intact. Only the loop tail uses the Vita display clock. */
static void sc_install_pacing(const sf_s3e_module *mod)
{
    const uint32_t *w = (const uint32_t *)mod->base;
    if (w[0x3b98c/4] != 0xebff129a || w[0x3b998/4] != 0xebfffea3 ||
        w[0x3b9cc/4] != 0xe3a00000 || w[0x3b9d0/4] != 0xe2866021 ||
        w[0x3b9d4/4] != 0xebff1258 || w[0x3b9d8/4] != 0xebff1287 ||
        w[0x3b9ec/4] != 0x8affffde || w[0x3b9fc/4] != 0xebff124e ||
        w[0x3ba00/4] != 0xeafffff4) {
        LOGW("SC_PACE: unknown frame loop, keeping native timing");
        return;
    }
    const uint32_t call[] = {
        0xe59fc004, /* ldr ip, [pc, #4] */
        0xe12fff3c, /* blx ip */
        0xeaffffe4, /* b 0x3b96c (next iteration) */
        (uint32_t)(uintptr_t)sc_frame_yield
    };
    void *at = (void *)(mod->base + 0x3b9cc);
    sf_plat_write_text(at, call, sizeof(call));
    sf_plat_flush(at, sizeof(call));
    LOGI("SC_PACE: display clock, target=%d", sc_get_target_fps());
    sc_install_interpolation(mod);
}

/* The game uses integer implementations of single-precision arithmetic.
 * The loader is built with VFP. Preserve its caller's core-register ABI,
 * including the subtraction entries that flip a sign then enter fadd. */
static SOFTFP float sc_fadd(float a, float b) { return a + b; }
static SOFTFP float sc_fmul(float a, float b) { return a * b; }
static SOFTFP float sc_fdiv(float a, float b) { return a / b; }

static void sc_install_vfp(const sf_s3e_module *mod)
{
    const uint32_t *w = (const uint32_t *)mod->base;
    if (!sc_get_vfp_math()) return;
    /* Multiplication and division have identical first five words. */
    if (w[0xf9a5c/4] != 0xe2211102 || w[0xf9a60/4] != 0xe1b02080 ||
        w[0xf9a64/4] != 0x11b03081 || w[0xf9a68/4] != 0x11320003 ||
        w[0xf9ca4/4] != 0xe3a0c0ff || w[0xf9ca8/4] != 0xe01c2ba0 ||
        w[0xf9cbc/4] != 0xe0822003 || w[0xf9e3c/4] != 0xe3a0c0ff ||
        w[0xf9e40/4] != 0xe01c2ba0 || w[0xf9e54/4] != 0xe0422003) {
        LOGW("SC_VFP: unrecognized float helpers");
        return;
    }
    static const struct { uint32_t off; SOFTFP float (*fn)(float, float); } ops[] = {
        {0xf9a60, sc_fadd}, {0xf9ca4, sc_fmul}, {0xf9e3c, sc_fdiv}
    };
    for (unsigned i = 0; i < sizeof(ops) / sizeof(ops[0]); ++i) {
        const uint32_t jump[] = {0xe51ff004, (uint32_t)(uintptr_t)ops[i].fn};
        void *at = (void *)(mod->base + ops[i].off);
        sf_plat_write_text(at, jump, sizeof(jump));
        sf_plat_flush(at, sizeof(jump));
    }
    LOGI("SC_VFP: hardware float enabled");
}

void sc_qguard_poll(void)
{
    uint32_t h = sc_qguard_hits;
    if (h != sc_qguard_reported) {
        sc_qguard_reported = h;
        uint32_t *q = (uint32_t *)sc_qguard_last_r4;
        if (q && (uintptr_t)q >= 0x81000000u && (uintptr_t)q < 0x99000000u && !((uintptr_t)q & 3u)) {
            LOGW("sc_qguard: #%u bad r5=%#x r4=%p start=[%#x %#x %#x %#x] end=[%#x %#x %#x %#x]",
                 (unsigned)h, (unsigned)sc_qguard_last_r5, (void *)q,
                 (unsigned)q[0x7c/4], (unsigned)q[0x80/4], (unsigned)q[0x84/4], (unsigned)q[0x88/4],
                 (unsigned)q[0x8c/4], (unsigned)q[0x90/4], (unsigned)q[0x94/4], (unsigned)q[0x98/4]);
        } else {
            LOGW("sc_qguard: prevented crash #%u (bad r5=%#x r4=%#x)",
                 (unsigned)h, (unsigned)sc_qguard_last_r5, (unsigned)sc_qguard_last_r4);
        }
    }
}


/* The two FireObj emission loops use these literals for both the
 * comparison and the subtraction. Change only the intervals, leaving
 * collision, damage, frame timing and all other emitters alone. */
static void sc_apply_fire_density(const sf_s3e_module *mod)
{
    int density = sc_get_fire_particles();
    if (density < 25 || density >= 100) return;
    if (!mod->base || mod->hdr.base != 0x4a000000 || mod->hdr.version != 0x42500 ||
        mod->hdr.code_file != 0x10cae8 || mod->text_size != 0x108000) return;

    const uint32_t *code = (const uint32_t *)mod->base;
    if (code[0x3e2c/4] != 0xe92d41f0 ||
        code[0x3e9c/4] != 0xe59f1114 || code[0x3f08/4] != 0xe59f10a8 ||
        code[0x3f10/4] != 0xe59f10a0 || code[0x3f2c/4] != 0xe59f1088 ||
        code[0x3f8c/4] != 0xe59f1028 || code[0x3f94/4] != 0xe59f1020 ||
        code[0x3efc/4] != 0xe3a01016 || code[0x3f00/4] != 0xeb01d5f6 ||
        code[0x3f80/4] != 0xe3a01018 || code[0x3f84/4] != 0xeb01d5d5 ||
        code[0x3fb8/4] != sf_f32(70.0f) || code[0x3fbc/4] != sf_f32(100.0f)) {
        LOGW("SC_FIRE: unrecognized emitter, keeping original density");
        return;
    }
    float interval[2] = { 7000.0f / density, 10000.0f / density };
    void *at = (void *)(mod->base + 0x3fb8);
    sf_plat_write_text(at, interval, sizeof(interval));
    sf_plat_flush(at, sizeof(interval));
    LOGI("SC_FIRE: density=%d%%", density);
}

void sc_apply_patches(const sf_s3e_module *mod)
{
    if (!mod->base || mod->text_size < 0x515e4) return;
    uint32_t *at = (uint32_t *)(mod->base + 0x515dc);
    if (mod->base == 0x98000000u && at[0] == 0xe5953004u && at[1] == 0xe3530007u) {
        uint32_t jmp[2] = { 0xe51ff004u, (uint32_t)sc_queue_guard };
        sf_plat_write_text(at, jmp, 8);
        sf_plat_flush(at, 8);
        LOGI("sc_qguard: installed at 0x980515dc -> %p", (void *)sc_queue_guard);
    } else {
        LOGW("sc_qguard: skipped (base=%p w0=%#x w1=%#x)", (void *)mod->base, (unsigned)at[0], (unsigned)at[1]);
    }
    if (mod->hdr.version == 0x42500 && mod->hdr.base == 0x4a000000 &&
        mod->hdr.code_file == 0x10cae8 && mod->hdr.code_mem == 0x26d558 &&
        mod->text_size == 0x108000) {
        sc_install_pacing(mod);
        sc_install_vfp(mod);
    }
    sc_apply_fire_density(mod);
}
