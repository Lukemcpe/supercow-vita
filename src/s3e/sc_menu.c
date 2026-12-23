/* Supercow Paid menu adapter. Only the game thread reads the image.
 * The presentation callback consumes a single atomic overlay word. */
#include "s3e/s3e_internal.h"
#include "platform/platform.h"
#include "loader/s3e_loader.h"
#include <string.h>

/* The Paid build has a native "trophy" menu action (0x6a9b0). Allow it
 * only on the matching image, with both scene objects constructed and
 * the main menu active. The music/cursor mode alone also matches the map. */
static int sc_can_open_trophies(void)
{
    uintptr_t base = sf_game.base;
    const uint8_t *mem = (const uint8_t *)base;
    const uint32_t *w = (const uint32_t *)base;
    if (!base || sf_game.hdr.version != 0x42500 || sf_game.hdr.base != 0x4a000000 ||
        sf_game.hdr.code_file != 0x10cae8 || sf_game.hdr.code_mem != 0x26d558 ||
        sf_game.text_size != 0x108000 || sf_game.data_size < 0x165558)
        return 0;
    if (w[0x83700/4] != 0xe92d4038 || w[0x8371c/4] != 0xebfe08d0 ||
        w[0x83730/4] != 0xeafefb0f || w[0x10bbb0/4] != base + 0x198d18 ||
        w[0x10b87c/4] != base + 0x200814 || w[0x198d18/4] != base + 0x109d50 ||
        w[0x198c44/4] != base + 0x109ca8)
        return 0;
    /* No queued scene, active IMenu with its background, no menu animation. */
    return !mem[0x10cc4c] && w[0x10cc58/4] == base + 0x198c44 &&
           w[0x198c4c/4] && mem[0x20080a] && !mem[0x1c3984] && !mem[0x1c3985];
}

enum scene_kind { UNKNOWN, LOADING, PLAY, MENU, MAP, ROOM, MAP_DIALOG };
enum { TROPHY_ROOM = 0x200814, TROPHY_COUNT = 13, TROPHY_STRIDE = 52,
       MAP_START = 0x15d6fc };
enum { MAX_ROWS = 16, NODE_BASE = 0x1c4bac, NODE_SIZE = 332 };
typedef struct { int x, y, left; } row;
typedef struct {
    enum scene_kind kind;
    uint32_t node;
    int busy, root, count, cup;
    row rows[MAX_ROWS];
} page;

#define BADGE_W 180
#define BADGE_H 50
#define BADGE_X (SF_SCREEN_W - BADGE_W - 18)
#define BADGE_Y (SF_SCREEN_H - BADGE_H - 20)
#define SHOW_BADGE (1u << 31)
#define FOCUS_BADGE (1u << 30)
#define SHOW_ARROW (1u << 29)
#define RUSSIAN (1u << 28)
static uint32_t overlay;

static int is_name(const uint8_t *m, uint32_t node, const char *s)
{
    const uint16_t *name = (const uint16_t *)(m + node);
    while (*s) if (*name++ != (uint8_t)*s++) return 0;
    return !*name;
}

static int valid_node(uint32_t off, uint32_t count)
{
    return off >= NODE_BASE && off - NODE_BASE < count * NODE_SIZE &&
           (off - NODE_BASE) % NODE_SIZE == 0;
}

/* The game builds the menu tree in a fixed BSS array (0x65e28). Its
 * renderer resets the hit list in 0x668a0 and appends rectangles in
 * 0x6606c. Use the same list as the touch handler at 0x73a80. */
static page read_page(void)
{
    page p = {0};
    uintptr_t base = sf_game.base;
    const uint8_t *m = (const uint8_t *)base;
    const uint32_t *w = (const uint32_t *)base;
    if (!base || sf_game.hdr.version != 0x42500 || sf_game.hdr.base != 0x4a000000 ||
        sf_game.hdr.code_file != 0x10cae8 || sf_game.hdr.code_mem != 0x26d558 ||
        sf_game.text_size != 0x108000 || sf_game.data_size < 0x165558 ||
        w[0x66088/4] != 0xe5057158 || w[0x668d0/4] != 0xe5023158 ||
        w[0x73a80/4] != 0xe5141158 || w[0x73aa4/4] != 0xe2444f55 ||
        w[0x73acc/4] != 0xebff0eb7 || w[0x4b310/4] != 0xeaffd0e6 ||
        w[0x3f6b4/4] != 0xe350001b || w[0x10b9c4/4] != base + 0x50d90)
        return p;
    uint32_t scene = w[0x10cc58/4] - base;
    if (m[0x10cc4c]) { p.kind = LOADING; return p; }
    if (scene == 0x18e0d0 && w[scene/4] == base + 0x109c38) {
        if (m[scene+4]) { p.kind = LOADING; return p; }
        if (!m[0x15ce99]) { p.kind = PLAY; return p; }
        p.kind = MENU;
    } else if (scene == 0x198c44 && w[scene/4] == base + 0x109ca8) {
        p.kind = MENU;
    } else if (scene == 0x198d18 && w[scene/4] == base + 0x109d50) {
        p.kind = ROOM;
    } else if (scene == 0x18df64 && w[scene/4] == base + 0x109c00) {
        p.kind = m[0x15d716] ? MAP_DIALOG : MAP;
    } else return p;

    uint32_t node = 0, nodes = 0, children = 0;
    unsigned n, first, stride = 16;
    if (p.kind == MAP) {
        /* 0x432b4 tests the Start rectangle before deciding whether to
         * launch, ask for confirmation or refuse an unavailable level. */
        if (w[0x43364/4] != 0xe2840d1a || w[0x43368/4] != 0xebffd090 ||
            w[0x43378/4] != 0xe3530009 || 0x43368 + w[0x43488/4] + 0x680 != MAP_START)
            return p;
        if (!w[(scene+20)/4] || m[0x15d6d8] || m[0x15d6d9] ||
            (int32_t)w[0x15d70c/4] > 9) return p;
        first = MAP_START;
        n = 1;
    } else if (p.kind == ROOM) {
        /* 0x86c40 handles a newly earned trophy separately. Only its
         * confirmation target accepts taps until that animation ends. */
        if (w[0x10b87c/4] != base + TROPHY_ROOM || w[0x5373c/4] != 0xea00cd3f ||
            w[0x86e60/4] != 0xe2845064 || w[0x86e74/4] != 0xebfec1cd ||
            w[0x86e78/4] != 0xe2855034 || w[0x86e88/4] != 0xe356000d) return p;
        float award, closing;
        memcpy(&award, m + TROPHY_ROOM + 8, 4);
        memcpy(&closing, m + TROPHY_ROOM + 12, 4);
        if (award >= 700.f && !m[TROPHY_ROOM] && w[0x86db4/4] == 0xe284002c) {
            first = TROPHY_ROOM + 44;
            n = 1;
        } else if (award < 0.f && closing < 0.f) {
            /* 0x851e8 builds these hit boxes using trophy.cfg and the
             * actual sprite dimensions, including locked trophies. */
            first = TROPHY_ROOM + 100;
            stride = TROPHY_STRIDE;
            n = TROPHY_COUNT;
        } else {
            p.busy = 1;
            return p;
        }
    } else {
        nodes = w[0x1d97ac/4];
        node = w[0x1c4b9c/4] - base;
        p.busy = m[0x1c3984] || m[0x1c3985];
        if (p.busy || nodes > 256 || !valid_node(node, nodes)) return p;
        p.node = node;
        p.root = scene == 0x198c44 && is_name(m, node, "main");
        p.cup = p.root && sc_can_open_trophies();
        first = 0x1d97b4;
        n = w[0x1d97b0/4];
        children = w[(node+324)/4];
    }
    /* 0x4ff80 converts screen touches to a centred 800 x 600 space.
     * Invert it using the current viewport, including letterboxing. */
    int width = w[0x10c098/4], height = w[0x10c09c/4];
    int dx = w[0x1ffeec/4], dy = w[0x1ffef0/4];
    if (width <= 0 || width > SF_SCREEN_W || height <= 0 || height > SF_SCREEN_H ||
        dx < 0 || dy < 0 || dx > SF_SCREEN_W - width || dy > SF_SCREEN_H - height ||
        n > MAX_ROWS || children > MAX_ROWS) return p;
    for (unsigned i = 0; i < n; ++i) {
        float r[4];
        memcpy(r, m + first + stride*i, sizeof(r));
        if (!(r[0] >= -900 && r[2] <= 900 && r[1] <= 800 && r[3] >= -800 &&
              r[0] < r[2] && r[3] < r[1])) continue;
        float x = dx + width/2 + (r[0]+r[2]) * width / 1600.f;
        float y = dy + height/2 - (r[1]+r[3]) * height / 1200.f;
        if (x < 0 || x >= SF_SCREEN_W - 0.5f || y < 0 || y >= SF_SCREEN_H - 0.5f) continue;
        int left = (int)(dx + width/2 + r[0] * width / 800.f);
        p.rows[p.count++] = (row){ (int)(x+.5f), (int)(y+.5f), left };
        if (p.cup && i < children) {
            uint32_t child = w[(node+260)/4+i] - base;
            if (valid_node(child, nodes) && is_name(m, child, "trophy")) p.cup = 0;
        }
    }
    return p;
}

/* Sort only on a focus change. Group slightly staggered trophy centres
 * into shelves. Left/right cycle through every trophy, up/down select
 * the nearest column on the next shelf, even when shelf lengths differ. */
static int trophy_step(const page *p, int current, int dir)
{
    int order[MAX_ROWS], shelf[MAX_ROWS], level = 0, pos = 0;
    int n = p->count;
    if (n < 2) return 0;
    for (int i = 0; i < n; ++i) {
        int j = i;
        while (j && p->rows[order[j-1]].y > p->rows[i].y) {
            order[j] = order[j-1];
            --j;
        }
        order[j] = i;
    }
    int top = p->rows[order[0]].y;
    for (int i = 0; i < n; ++i) {
        int id = order[i], j = i;
        if (p->rows[id].y - top > 32) {
            top = p->rows[id].y;
            ++level;
        }
        shelf[i] = level;
        while (j && shelf[j-1] == level && p->rows[order[j-1]].x > p->rows[id].x) {
            order[j] = order[j-1];
            --j;
        }
        order[j] = id;
    }
    if (current < 0) return order[dir < 0 ? n-1 : 0];
    for (int i = 0; i < n; ++i) if (order[i] == current) pos = i;
    int step = dir < 0 ? -1 : 1;
    if (!level || dir == step) return order[(pos + step + n) % n];
    int target = (shelf[pos] + step + level + 1) % (level + 1);
    int best = current, distance = SF_SCREEN_W;
    for (int i = 0; i < n; ++i) {
        if (shelf[i] != target) continue;
        int dx = p->rows[order[i]].x - p->rows[current].x;
        if (dx < 0) dx = -dx;
        if (dx < distance) { distance = dx; best = order[i]; }
    }
    return best;
}

static int on_cup(int x, int y)
{
    return x >= BADGE_X && x < BADGE_X+BADGE_W && y >= BADGE_Y && y < BADGE_Y+BADGE_H;
}

static void open_cup(void)
{
    if (!sc_can_open_trophies()) return;
    void (*open_room)(void *, int) = (void (*)(void *, int))(sf_game.base + 0x83700);
    LOGI("SC_TROPHY: opening from main menu");
    open_room((void *)(sf_game.base + 0x200814), 0);
}

void sc_menu_suspend(void)
{
    __atomic_store_n(&overlay, 0, __ATOMIC_RELEASE);
}

static int manual_axis(int v, int dz) { return v > dz || v < -dz; }

int sc_menu_input(sf_input *in, uint32_t pressed, int deadzone, int *x, int *y)
{
    static uint32_t last_node, blocked;
    static enum scene_kind last_scene;
    static int selected, focus, finger = -1, cursor_held;
    static int last_dir, had_touch, last_total;
    static uint64_t repeat;
    const uint32_t dirs = SF_BTN_LEFT | SF_BTN_RIGHT | SF_BTN_UP | SF_BTN_DOWN;
    const uint32_t click = SF_BTN_L | SF_BTN_CROSS;
    const uint32_t actions = dirs | click | SF_BTN_START | SF_BTN_CIRCLE | SF_BTN_SQUARE;
    page p = read_page();
    int menu = p.kind == MENU || p.kind == MAP_DIALOG;
    int room = p.kind == ROOM, map = p.kind == MAP;
    int total = p.count + p.cup, enter = 0;
    int dz = deadzone < 24 ? 24 : deadzone > 96 ? 96 : deadzone;
    int new_targets = total && (!last_total || (room && total != last_total));
    if (p.kind != last_scene || last_node != p.node || new_targets) {
        blocked |= in->buttons & ~pressed & actions;
        last_node = p.node;
        last_scene = p.kind;
        selected = last_dir = 0;
        focus = (menu || room || map) && total;
        if (room && total) selected = trophy_step(&p, -1, 1);
        LOGI("SC_MENU: scene=%d page=%x rows=%d cup=%d", p.kind, (unsigned)p.node, p.count, p.cup);
    }
    last_total = total;
    blocked &= in->buttons;
    pressed &= ~blocked;
    int real_touch = in->touch_count;
    /* Never deliver part of a badge tap to the game, even if it changes
     * scene or the finger slides off the badge before release. */
    if (finger >= 0) {
        int i = 0;
        while (i < in->touch_count && in->touch[i].id != finger) ++i;
        if (i == in->touch_count) finger = -1;
        else in->touch[i] = in->touch[--in->touch_count];
    } else if (!had_touch && p.cup && in->touch_count == 1 && on_cup(in->touch[0].x, in->touch[0].y)) {
        finger = in->touch[0].id;
        in->touch_count = 0;
        enter = 1;
    }
    had_touch = real_touch;
    int moving = manual_axis(in->lx,dz) || manual_axis(in->ly,dz) ||
                 manual_axis(in->rx,dz) || manual_axis(in->ry,dz);
    if (real_touch || moving || (in->buttons & SF_BTN_L) || (pressed & SF_BTN_TRIANGLE)) focus = 0;
    if (selected >= total) selected = 0;
    int rows = (menu || room) && total && !p.busy;
    uint32_t b = in->buttons & ~blocked;
    int dir = !!(b & (SF_BTN_DOWN | SF_BTN_RIGHT)) - !!(b & (SF_BTN_UP | SF_BTN_LEFT));
    if (map && (b & dirs)) focus = 0;
    if (room) {
        int vertical = !!(b & SF_BTN_DOWN) - !!(b & SF_BTN_UP);
        dir = vertical ? 2*vertical : !!(b & SF_BTN_RIGHT) - !!(b & SF_BTN_LEFT);
    }
    if (rows && dir && !real_touch && !moving && !(b & SF_BTN_L)) {
        uint64_t now = sf_plat_time_us();
        if (last_dir != dir || now >= repeat) {
            if (room) selected = trophy_step(&p, focus ? selected : -1, dir);
            else if (focus) selected = (selected + dir + total) % total;
            else selected = dir > 0 ? 0 : total-1;
            focus = 1;
            repeat = now + (last_dir == dir ? 145000 : 330000);
        }
        last_dir = dir;
    } else last_dir = 0;

    int escape = 0;
    if (!real_touch && (!p.busy || room) && (!menu || p.node)) {
        if (p.kind == PLAY && (pressed & SF_BTN_START)) {
            escape = sc_input_escape();
            if (escape) blocked |= SF_BTN_START;
        } else if ((menu || room || map) &&
                 ((pressed & SF_BTN_CIRCLE) || (menu && (pressed & SF_BTN_START) &&
                  is_name((const uint8_t *)sf_game.base, p.node, "gameplay")))) {
            /* Map dialogs swallow keyboard events in IGameMap. Route
             * Escape through their shared menu handler in this case. */
            if (p.kind == MAP_DIALOG) {
                const uint32_t *w = (const uint32_t *)sf_game.base;
                if (w[0x6802c/4] == 0xe92d4ff0 && w[0x68030/4] == 0xe1a04000) {
                    ((void (*)(int))(sf_game.base + 0x6802c))(27);
                    escape = 1;
                }
            } else escape = sc_input_escape();
        } else if (p.root && (pressed & SF_BTN_SQUARE)) enter = 1;
    }
    sf_input pad = *in;
    pad.buttons = b;
    if (rows) pad.buttons &= ~dirs;
    /* Triangle is a free-cursor escape hatch on pages with native rows. */
    if (menu || room || map) pad.buttons &= ~SF_BTN_TRIANGLE;
    if (p.busy || (rows && focus)) pad.buttons &= ~click;
    /* Reserve Cross even if Start is temporarily unavailable. L remains
     * the free-cursor click for selecting a different map location. */
    if (map) pad.buttons &= ~SF_BTN_CROSS;
    int context = p.kind == UNKNOWN ? -1 : p.kind != PLAY;
    int flags = sc_cursor_input(&pad, pressed & pad.buttons, dz, x, y, context);
    if (p.kind == PLAY && escape) flags |= SC_MENU_INPUT;
    if (menu || room || map || p.kind == LOADING) flags |= SC_MENU_INPUT;
    if (p.kind == LOADING || p.busy) {
        blocked |= in->buttons & actions;
        sc_cursor_suspend();
        sc_menu_suspend();
        return SC_MENU_INPUT;
    }
    /* Filter only the virtual pad. input.c retains the physical edges. */
    in->buttons &= ~blocked;
    uint32_t state = p.cup ? SHOW_BADGE : 0;
    if (p.cup && sc_get_language() == 16) state |= RUSSIAN;
    if (map) {
        if (focus) sc_cursor_suspend();
        if (pressed & SF_BTN_CROSS) {
            blocked |= SF_BTN_CROSS;
            if (p.count && !real_touch && !(b & (SF_BTN_CIRCLE | SF_BTN_L)) && !cursor_held) {
                *x = p.rows[0].x;
                *y = p.rows[0].y;
                flags |= SC_CURSOR_PRESS;
                focus = 1;
                sc_cursor_suspend();
            }
        }
    } else if (rows && focus) {
        sc_cursor_suspend();
        flags &= ~SC_CURSOR_PRESS;
        if (selected == p.count) state |= FOCUS_BADGE;
        else {
            row r = p.rows[selected];
            int ax = r.left < 29 ? 14 : r.left - 15;
            state |= SHOW_ARROW | (unsigned)ax | ((unsigned)r.y << 10);
            *x = r.x;
            *y = r.y;
        }
        if (!escape && (pressed & SF_BTN_CROSS) && !real_touch) {
            blocked |= SF_BTN_CROSS;
            if (selected == p.count) enter = 1;
            else flags |= SC_CURSOR_PRESS;
        }
    } else if (p.cup && (flags & SC_CURSOR_PRESS) && on_cup(*x,*y) && !cursor_held) {
        enter = 1;
        blocked |= b & click;
        flags &= ~SC_CURSOR_PRESS;
    }
    cursor_held = !!(flags & SC_CURSOR_PRESS);
    if (enter && !escape) {
        open_cup();
        state = 0;
        flags = SC_MENU_INPUT;
        sc_cursor_suspend();
    }
    __atomic_store_n(&overlay, state, __ATOMIC_RELEASE);
    return flags;
}

/* Glyphs for ДОСТИЖЕНИЯ and TROPHIES. The display callback never calls
 * GL, allocates memory, dereferences game objects or waits on the input thread. */
static const uint8_t ru[][7] = {
    {14,10,10,10,10,31,17}, {14,17,17,17,17,17,14}, {14,17,16,16,16,17,14},
    {31,4,4,4,4,4,4}, {17,17,19,21,25,17,17}, {21,21,21,14,21,21,21},
    {31,16,16,30,16,16,31}, {17,17,17,31,17,17,17}, {17,17,19,21,25,17,17},
    {15,17,17,15,5,9,17}
};
static const uint8_t en[][7] = {
    {31,4,4,4,4,4,4}, {30,17,17,30,20,18,17}, {14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16}, {17,17,17,31,17,17,17}, {14,4,4,4,4,4,14},
    {31,16,16,30,16,16,31}, {15,16,16,14,1,1,30}
};
static void bar(uint32_t *pixels, int x, int y, int width, uint32_t color)
{
    if ((unsigned)y >= SF_SCREEN_H || x < 0 || x+width > SF_SCREEN_W) return;
    uint32_t *dst = pixels + y*((SF_SCREEN_W+63)&~63) + x;
    for (int i = 0; i < width; ++i) dst[i] = color;
}

void sc_menu_draw(void *framebuf)
{
    uint32_t state = __atomic_load_n(&overlay, __ATOMIC_ACQUIRE);
    if (!framebuf || !state) return;
    uint32_t *pixels = framebuf;
    const uint32_t edge = 0xff19253au, gold = 0xff48dcffu, white = 0xffedffffu;
    if (state & SHOW_ARROW) {
        int x = state & 1023, y = (state >> 10) & 1023;
        for (int j = -11; j <= 11; ++j) {
            int d = j < 0 ? -j : j;
            bar(pixels,x-9,y+j,21-d,edge);
            if (d < 9) bar(pixels,x-6,y+j,15-d,gold);
        }
    }
    if (!(state & SHOW_BADGE)) return;
    int hot = !!(state & FOCUS_BADGE);
    for (int i = 0; i < BADGE_H; ++i) {
        int d = i < BADGE_H/2 ? i : BADGE_H-1-i;
        int inset = d < 2 ? 8-3*d : d < 6 ? 5-d : 0;
        int len = BADGE_W-2*inset;
        bar(pixels,BADGE_X+inset,BADGE_Y+i,len,edge);
        if (d >= 2) bar(pixels,BADGE_X+inset+2,BADGE_Y+i,len-4,hot ? white : gold);
        if (d >= 4) bar(pixels,BADGE_X+inset+4,BADGE_Y+i,len-8,
                        hot ? gold : (i < BADGE_H/2 ? 0xff58422cu : 0xff46341eu));
    }
    const uint32_t ink = hot ? edge : gold;
    int cx = BADGE_X+26, cy = BADGE_Y+24;
    for (int i = 0; i < 14; ++i) {
        int half = i < 7 ? 9 : 15-i;
        bar(pixels, cx-half, cy-12+i, half*2+1, ink);
        if (i >= 2 && i <= 9) {
            int h = i == 2 || i == 9 ? 6 : 2;
            bar(pixels,cx-14,cy-12+i,h,ink);
            bar(pixels,cx+15-h,cy-12+i,h,ink);
        }
    }
    for (int i = 2; i < 9; ++i) bar(pixels,cx-2,cy+i,5,ink);
    for (int i = 9; i < 13; ++i) bar(pixels,cx-9,cy+i,19,ink);
    const uint8_t (*font)[7] = (state & RUSSIAN) ? ru : en;
    int length = (state & RUSSIAN) ? 10 : 8;
    int start = BADGE_X + 110 - length*6;
    for (int i = 0; i < length; ++i)
        for (int y = 0; y < 7; ++y)
            for (int x = 0; x < 5; ++x)
                if (font[i][y] & (16u >> x))
                    for (int k = 0; k < 2; ++k)
                        bar(pixels,start+i*12+x*2,cy-6+y*2+k,2,hot ? edge : white);
}
