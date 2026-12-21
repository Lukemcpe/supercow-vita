/* Match only the named Supercow button images. The loader can cache TGAs,
 * convert to RGBA4444 or upload them out of order. Size and open order alone
 * are not reliable. Keep a small grid of samples from each original image
 * and compare at upload time, never while drawing or switching input. */
#include "s3e/s3e_internal.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char *const buttons[] = {
    "button_control3_left.tga", "button_control3_right.tga",
    "button_control3_up.tga", "button_control3lh.tga", "button_control3rh.tga",
    "button_control3_down.tga"
};

#define COUNT ((int)(sizeof(buttons) / sizeof(buttons[0])))
#define GRID 12
#define MAX_SIDE 512
typedef struct { uint8_t r, g, b, a; } color;
typedef struct {
    int w, h;
    color points[GRID * GRID];
} signature;

static signature images[COUNT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

int sc_control_file(const char *name)
{
    const char *base = name;
    for (const char *c = name; *c; ++c)
        if (*c == '/' || *c == '\\' || *c == ':') base = c + 1;
    if (*base != 'b' && *base != 'B') return -1;
    for (int i = 0; i < COUNT; ++i)
        if (!strcasecmp(base, buttons[i])) return i;
    if (!strncasecmp(base, "button_control", 14))
        LOGI("SC_HUD: unknown control file %s", base);
    return -1;
}

static int coord(int index, int side)
{
    return ((2 * index + 1) * side) / (2 * GRID);
}

/* Read only selected pixels, including RLE packets spanning several rows.
 * The game's actual file bytes and orientation are left untouched. */
static int read_tga(signature *sig, const uint8_t *data, size_t size)
{
    if (size < 18 || data[1] || (data[2] != 2 && data[2] != 10) ||
        (data[16] != 32 && data[16] != 24 && data[16] != 16)) return 0;
    int w = data[12] | (data[13] << 8), h = data[14] | (data[15] << 8);
    if (w < GRID || h < GRID || w > MAX_SIDE || h > MAX_SIDE) return 0;
    int bytes = data[16] / 8, first = 0, end = 0, run = 0;
    size_t at = 18u + data[0];
    const uint8_t *packet = NULL;
    sig->w = w;
    sig->h = h;
    for (int i = 0; i < GRID * GRID; ++i) {
        int x = coord(i % GRID, w), y = coord(i / GRID, h);
        int pos = y * w + x;
        while (pos >= end) {
            if (at >= size) return 0;
            int count = w * h;
            if (data[2] == 10) {
                int header = data[at++];
                count = (header & 127) + 1;
                run = header & 128;
            }
            first = end;
            end += count;
            size_t n = (size_t)(run ? 1 : count) * bytes;
            if (end > w * h || n > size - at) return 0;
            packet = data + at;
            at += n;
        }
        const uint8_t *p = packet + (run ? 0 : pos - first) * bytes;
        if (bytes == 2) {
            int v = p[0] | (p[1] << 8);
            sig->points[i] = (color){ ((v >> 10) & 31) * 255 / 31,
                ((v >> 5) & 31) * 255 / 31, (v & 31) * 255 / 31,
                (v & 0x8000) || !(data[17] & 15) ? 255 : 0 };
        } else {
            sig->points[i] = (color){ p[2], p[1], p[0], bytes == 4 ? p[3] : 255 };
        }
    }
    return 1;
}

void sc_control_image(int id, const uint8_t *data, uint32_t size)
{
    signature sig;
    if (id < 0 || id >= COUNT || !data) return;
    if (!read_tga(&sig, data, size)) {
        LOGW("SC_HUD: unsupported %s (%u bytes)", buttons[id], (unsigned)size);
        return;
    }
    pthread_mutex_lock(&lock);
    int changed = memcmp(&images[id], &sig, sizeof(sig)) != 0;
    images[id] = sig;
    pthread_mutex_unlock(&lock);
    if (changed) LOGI("SC_HUD: source %s %dx%d", buttons[id], sig.w, sig.h);
}

static color read_gl(const uint8_t *p, uint32_t type)
{
    if (type == 0x1401) return (color){p[0],p[1],p[2],p[3]}; /* RGBA8 */
    int v = p[0] | (p[1] << 8);
    if (type == 0x8033) /* RGBA4444 */
        return (color){(v >> 12) * 17, ((v >> 8) & 15) * 17, ((v >> 4) & 15) * 17, (v & 15) * 17};
    return (color){(v >> 11) * 255 / 31, ((v >> 6) & 31) * 255 / 31,
                   ((v >> 1) & 31) * 255 / 31, (v & 1) * 255}; /* RGBA5551 */
}

static int same_image(const signature *s, const uint8_t *data, int stride,
                      uint32_t type, int flip, int top)
{
    int visible = 0, bad = 0;
    for (int i = 0; i < GRID * GRID; ++i) {
        int x = coord(i % GRID, s->w), y = coord(i / GRID, s->h);
        if (flip) y = s->h - 1 - y;
        color a = s->points[i];
        color b = read_gl(data + (top + y) * stride + x * (type == 0x1401 ? 4 : 2), type);
        int alpha = type == 0x8034 ? (a.a >= 128 ? 255 : 0) : a.a;
        if (abs(alpha - b.a) > 17) ++bad;
        else if (alpha >= 32) {
            /* Either straight or premultiplied RGB. */
            ++visible;
            if ((abs(a.r - b.r) > 20 || abs(a.g - b.g) > 20 || abs(a.b - b.b) > 20) &&
                (abs(a.r * a.a / 255 - b.r) > 20 || abs(a.g * a.a / 255 - b.g) > 20 ||
                 abs(a.b * a.a / 255 - b.b) > 20)) ++bad;
        }
        if (bad > 3) return 0;
    }
    return visible >= 6;
}

static int fits(int side, int tex)
{
    return side == tex || (tex > side && !(tex & (tex - 1)) && side > tex / 2);
}

int sc_control_match(int w, int h, uint32_t format, uint32_t type, const void *data)
{
    if (!data || format != 0x1908 || w < GRID || h < GRID || w > MAX_SIDE || h > MAX_SIDE ||
        (type != 0x1401 && type != 0x8033 && type != 0x8034)) return 0;
    int stride = w * (type == 0x1401 ? 4 : 2);
    int match = 0;
    pthread_mutex_lock(&lock);
    for (int i = 0; i < COUNT && !match; ++i) {
        const signature *s = &images[i];
        if (!s->w || !fits(s->w, w) || !fits(s->h, h)) continue;
        for (int flip = 0; flip <= 1 && !match; ++flip)
            if (same_image(s, data, stride, type, flip, 0) ||
                (h != s->h && same_image(s, data, stride, type, flip, h - s->h)))
                match = i + 1;
    }
    pthread_mutex_unlock(&lock);
    return match;
}
