#ifndef SF_PLATFORM_H
#define SF_PLATFORM_H

/* The few things the loader and the s3e shims need from the machine they
 * run on, implemented by src/platform/vita.c (kubridge, FluxGL, sceCtrl/Touch).
 * Everything in src/s3e/ and src/loader/ is otherwise plain C + stdio.
 */

#include <stdint.h>

/* Root of the game's data (rom://). ram:// is <root>/ram. */
extern char sf_data_dir[256];

/* Map 'text_size' RX bytes at 'addr' followed by 'data_size' RW bytes.
 * Returns the actual base (addr, or wherever the host put it), 0 on error. */
uintptr_t sf_plat_map_image(uintptr_t addr, uint32_t text_size, uint32_t data_size);
/* Copy into the RX mapping, then make it visible to instruction fetch. */
void sf_plat_write_text(void *dst, const void *src, uint32_t len);
void sf_plat_flush(void *addr, uint32_t len);

uint64_t sf_plat_time_us(void);
void sf_plat_sleep_us(uint32_t us);

/* Called first thing on every thread the game creates (s3eThread), so the
 * platform can keep them off the main game thread's core. */
void sf_plat_worker_thread(void);

/* A stable identifier for this device, as a hex string. The game refuses
 * to start (it flags its save as hacked) when the device ID is empty. */
const char *sf_plat_device_id(void);

/* Graphics: bring up a GLES2-capable context of the given size, present a
 * frame, and look up GL entry points by name (hardfp/native ABI). */
void  sf_plat_gl_init(int width, int height);
void  sf_plat_swap(void);
void  sf_plat_pace(int fps);
void *sf_plat_gl_proc(const char *name);
/* Free GPU-usable memory in KB (VRAM, RAM), for diagnostics; 0 if unknown. */
void sf_plat_gl_mem_free(uint32_t *vram_kb, uint32_t *ram_kb);

/* Audio: start a thread that keeps calling fill() for blocks of
 * interleaved stereo 16-bit frames at the given rate, in real time. */
typedef void (*sf_audio_fill)(int16_t *out, int frames);
void sf_plat_audio_start(int rate, sf_audio_fill fill);

/* Input, sampled once per s3eDeviceYield. Coordinates are in surface
 * pixels. buttons uses the SF_BTN_* bits. */
#define SF_MAX_TOUCH 12
typedef struct sf_input {
    uint32_t buttons;
    int lx, ly;              /* left stick, -128..127, 0 = centred */
    int rx, ry;              /* right stick, same range */
    int touch_count;
    struct { int id, x, y; } touch[SF_MAX_TOUCH];
} sf_input;
enum {
    SF_BTN_UP = 1 << 0, SF_BTN_DOWN = 1 << 1, SF_BTN_LEFT = 1 << 2, SF_BTN_RIGHT = 1 << 3,
    SF_BTN_CROSS = 1 << 4, SF_BTN_CIRCLE = 1 << 5, SF_BTN_SQUARE = 1 << 6,
    SF_BTN_TRIANGLE = 1 << 7, SF_BTN_L = 1 << 8, SF_BTN_R = 1 << 9,
    SF_BTN_START = 1 << 10, SF_BTN_SELECT = 1 << 11,
};
void sf_plat_input(sf_input *out);

/* Menu cursor. The display thread only sees a packed, immutable snapshot. */
void sc_cursor_draw(void *framebuf);
void sc_cursor_track(const char *path);
void sc_cursor_hud_frame(int buttons_drawn);
void sc_cursor_suspend(void);
enum { SC_MENU_INPUT = 1, SC_CURSOR_PRESS = 2, SC_BLOCK_CROSS = 4 };
int sc_cursor_input(sf_input *in, uint32_t pressed, int deadzone, int *x, int *y, int context);
int sc_menu_input(sf_input *in, uint32_t pressed, int deadzone, int *x, int *y);
void sc_menu_suspend(void);
void sc_menu_draw(void *framebuf);
int sc_input_escape(void);

#endif
