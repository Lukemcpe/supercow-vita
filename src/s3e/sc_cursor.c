/* Touch-compatible menu navigation. Only the input thread changes motion
 * and click state. The loader posts hints, the display reads one word. */
#include "s3e/s3e_internal.h"
#include "platform/platform.h"

#include <math.h>
#include <string.h>
#include <strings.h>

enum { MODE_NONE, MODE_MENU, MODE_GAME };
static unsigned request;
static uint32_t cursor_pixel;
#define VISIBLE 0x80000000u
#define HELD    0x40000000u

/* Use the requested track even if the optional music folder is absent. */
void sc_cursor_track(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; ++p)
        if (*p == '/' || *p == '\\') base = p + 1;
    unsigned mode = MODE_NONE;
    if (!strcasecmp(base, "menu.ogg") || !strcasecmp(base, "map.ogg")) mode = MODE_MENU;
    else if (!strncasecmp(base, "game", 4)) mode = MODE_GAME;
    if (mode) __atomic_store_n(&request, mode, __ATOMIC_RELEASE);
}

/* A level can start without a change of music. Check real button draws
 * before the hide filter. Emit only a rising edge, so manual mode sticks. */
void sc_cursor_hud_frame(int drawn)
{
    static unsigned seen, absent;
    if (!drawn) {
        if (absent < 4 && ++absent == 4) seen = 0;
        return;
    }
    absent = 0;
    if (seen < 2 && ++seen == 2)
        __atomic_store_n(&request, MODE_GAME, __ATOMIC_RELEASE);
}

void sc_cursor_suspend(void)
{
    __atomic_store_n(&cursor_pixel, 0, __ATOMIC_RELEASE);
}

/* vglSetDisplayCallback runs after GPU rendering and before presentation.
 * The port uses 960x544 A8B8G8R8, pitch aligned to 64 pixels. */
void sc_cursor_draw(void *framebuf)
{
    sc_menu_draw(framebuf);
    uint32_t state = __atomic_load_n(&cursor_pixel, __ATOMIC_ACQUIRE);
    if (!framebuf || !(state & VISIBLE)) return;
    uint32_t *pixels = framebuf;
    const int stride = (SF_SCREEN_W + 63) & ~63;
    int cx = state & 1023u, cy = (state >> 10) & 1023u;
    int down = (state & HELD) != 0;
    int r = down ? 8 : 11;
    uint32_t color = down ? 0xff41dcffu : 0xffffffffu;
    for (int y = -r-2; y <= r+2; ++y) {
        if ((unsigned)(cy + y) >= SF_SCREEN_H) continue;
        for (int x = -r-2; x <= r+2; ++x) {
            if ((unsigned)(cx + x) >= SF_SCREEN_W) continue;
            int d = x*x + y*y;
            if (d > (r+2)*(r+2) || (d > 9 && d < (r-3)*(r-3))) continue;
            int ink = d <= 2 || (d >= (r-1)*(r-1) && d <= (r+1)*(r+1));
            pixels[(cy+y)*stride + cx+x] = ink ? color : 0xff20150fu;
        }
    }
}

/* Stick movement in screen pixels per second. Axis deadzones reject drift
 * and the quadratic response leaves room for precise slider adjustments. */
static float axis(int value, int dz)
{
    int strength = (value < 0 ? -value : value) - dz;
    if (strength <= 0) return 0;
    float amount = (float)strength / (128 - dz);
    return (value < 0 ? -1.0f : 1.0f) * amount * (0.25f + 0.75f * amount);
}

int sc_cursor_input(sf_input *in, uint32_t pressed, int deadzone, int *x, int *y, int context)
{
    /* First launch and music-disabled menus must work with just a pad. */
    static int menu = 1, visible, last_dx, last_dy;
    static uint32_t inhibit;
    static float px = SF_SCREEN_W / 2, py = SF_SCREEN_H / 2;
    static uint64_t last, repeat, expires;
    uint64_t now = sf_plat_time_us();
    uint64_t step = last ? now - last : 0;
    last = now;
    float dt = (step > 50000 ? 50000 : step) * 0.000001f;
    unsigned hint = __atomic_exchange_n(&request, MODE_NONE, __ATOMIC_ACQ_REL);
    /* A pause or a return to play may leave the music unchanged. */
    static int previous_context = -1;
    if (context >= 0)
        hint = context == previous_context ? MODE_NONE : context ? MODE_MENU : MODE_GAME;
    previous_context = context;
    int mode = hint ? hint == MODE_MENU : menu;
    int manual = (pressed & SF_BTN_TRIANGLE) != 0;
    if (manual) mode = !mode;
    if (mode != menu || manual || hint == MODE_MENU) {
        /* A held menu click must not turn into a jump, or vice versa. */
        inhibit |= in->buttons & ~pressed & (SF_BTN_CROSS | SF_BTN_L);
        menu = mode;
        last_dx = last_dy = 0;
        visible = menu;
        LOGI("SC_CURSOR: %s (%s)", menu ? "menu" : "game", manual ? "triangle" : "auto");
    }
    inhibit &= in->buttons;
    uint32_t click_mask = SF_BTN_L | (menu ? SF_BTN_CROSS : 0u);
    if (in->touch_count) {
        inhibit |= in->buttons & click_mask;
        visible = 0;
        last_dx = last_dy = 0;
        sc_cursor_suspend();
        return (menu ? SC_MENU_INPUT : 0) | (inhibit & SF_BTN_CROSS ? SC_BLOCK_CROSS : 0);
    }

    int dz = deadzone < 24 ? 24 : deadzone > 96 ? 96 : deadzone;
    float vx = axis(in->rx, dz), vy = axis(in->ry, dz);
    if (menu && vx == 0 && vy == 0) {
        vx = axis(in->lx, dz);
        vy = axis(in->ly, dz);
    }
    int dx = menu ? !!(in->buttons & SF_BTN_RIGHT) - !!(in->buttons & SF_BTN_LEFT) : 0;
    int dy = menu ? !!(in->buttons & SF_BTN_DOWN) - !!(in->buttons & SF_BTN_UP) : 0;
    int slow = !!(in->buttons & SF_BTN_R);
    int click = !!(in->buttons & click_mask & ~inhibit);
    if (dx || dy) {
        if (dx != last_dx || dy != last_dy) {
            px += dx * (slow ? 1 : 6);
            py += dy * (slow ? 1 : 6);
            repeat = now + 170000;
        } else if (now >= repeat) {
            float delta = dt * (slow ? 95.0f : 480.0f);
            if (dx && dy) delta *= 0.707107f;
            px += dx * delta;
            py += dy * delta;
        }
    } else if (vx != 0 || vy != 0) {
        float len2 = vx*vx + vy*vy;
        float delta = dt * (slow ? 135.0f : 710.0f);
        if (len2 > 1) delta /= sqrtf(len2);
        px += vx * delta;
        py += vy * delta;
    }
    last_dx = dx;
    last_dy = dy;
    if (px < 0) px = 0;
    if (py < 0) py = 0;
    if (px > SF_SCREEN_W - 1) px = SF_SCREEN_W - 1;
    if (py > SF_SCREEN_H - 1) py = SF_SCREEN_H - 1;
    *x = (int)(px + 0.5f);
    *y = (int)(py + 0.5f);
    if (click || dx || dy || vx != 0 || vy != 0) {
        visible = 1;
        expires = now + 2500000;
    } else if (!menu && now >= expires) visible = 0;
    uint32_t state = visible ? (VISIBLE | (click ? HELD : 0u) |
                       (uint32_t)*x | ((uint32_t)*y << 10)) : 0;
    __atomic_store_n(&cursor_pixel, state, __ATOMIC_RELEASE);
    return (menu ? SC_MENU_INPUT : 0) | (click ? SC_CURSOR_PRESS : 0) |
           (inhibit & SF_BTN_CROSS ? SC_BLOCK_CROSS : 0);
}
