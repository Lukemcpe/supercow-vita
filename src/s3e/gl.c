/* EGL and OpenGL ES for the game, on top of FluxGL.
 *
 * The game drives EGL itself (IwGL): eglGetDisplay -> eglInitialize ->
 * eglGetConfigs/eglGetConfigAttrib to pick a config -> eglCreateWindowSurface
 * on s3eGLGetNativeWindow() -> eglCreateContext -> eglMakeCurrent, then
 * eglSwapBuffers once per frame. FluxGL has a single implicit context and
 * framebuffer, so EGL here is bookkeeping around vglInit/vglSwapBuffers.
 */
#include "s3e/s3e_internal.h"

#include "platform/platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* --- softfp wrappers for every imported GL function with float args ----
 * Each resolves the native entry point once through the platform (FluxGL
 * on the Vita, Mesa on the harness) and forwards with the native ABI. A
 * name the platform lacks becomes a no-op (logged once). */

typedef unsigned int GLenum;
typedef int GLint;
typedef float GLfloat;

static void *gl_proc(const char *name)
{
    void *fn = sf_plat_gl_proc(name);
    if (!fn)
        LOGW("%s not provided by the platform GL; ignoring calls", name);
    return fn;
}

#define WRAP(n, params, args, types)                                   \
    static SOFTFP void w_##n params                                    \
    {                                                                  \
        static void (*fn) types;                                       \
        static int looked;                                             \
        if (!looked) { fn = (void (*) types)gl_proc(#n); looked = 1; } \
        if (fn) fn args;                                               \
    }
#define F GLfloat
WRAP(glAlphaFunc,     (GLenum a, F b), (a, b), (GLenum, F))
WRAP(glBlendColor,    (F a, F b, F c, F d), (a, b, c, d), (F, F, F, F))
WRAP(glClearColor,    (F a, F b, F c, F d), (a, b, c, d), (F, F, F, F))
WRAP(glClearDepthf,   (F a), (a), (F))
WRAP(glColor4f,       (F a, F b, F c, F d), (a, b, c, d), (F, F, F, F))
WRAP(glDepthRangef,   (F a, F b), (a, b), (F, F))
WRAP(glFogf,          (GLenum a, F b), (a, b), (GLenum, F))
WRAP(glLineWidth,     (F a), (a), (F))
WRAP(glMaterialf,     (GLenum a, GLenum b, F c), (a, b, c), (GLenum, GLenum, F))
WRAP(glNormal3f,      (F a, F b, F c), (a, b, c), (F, F, F))
WRAP(glOrthof,        (F a, F b, F c, F d, F e, F f), (a, b, c, d, e, f), (F, F, F, F, F, F))
WRAP(glPolygonOffset, (F a, F b), (a, b), (F, F))
WRAP(glRotatef,       (F a, F b, F c, F d), (a, b, c, d), (F, F, F, F))
WRAP(glTexEnvf,       (GLenum a, GLenum b, F c), (a, b, c), (GLenum, GLenum, F))
WRAP(glUniform1f,     (GLint a, F b), (a, b), (GLint, F))
WRAP(glUniform4f,     (GLint a, F b, F c, F d, F e), (a, b, c, d, e), (GLint, F, F, F, F))
WRAP(glLightf,        (GLenum a, GLenum b, F c), (a, b, c), (GLenum, GLenum, F))
WRAP(glLightModelf,   (GLenum a, F b), (a, b), (GLenum, F))
WRAP(glMultiTexCoord4f, (GLenum a, F b, F c, F d, F e), (a, b, c, d, e), (GLenum, F, F, F, F))
#undef F

/* --- timed wrappers: shader builds and texture uploads, for prof.c ----- */

#define TIMED(n, cat, params, args, types)                             \
    static void t_##n params                                           \
    {                                                                  \
        static void (*fn) types;                                       \
        static int looked;                                             \
        uint64_t t0;                                                   \
        if (!looked) { fn = (void (*) types)gl_proc(#n); looked = 1; } \
        if (!fn) return;                                               \
        t0 = sf_plat_time_us();                                        \
        fn args;                                                       \
        sf_prof_add(cat, sf_plat_time_us() - t0, 0);                   \
    }
typedef unsigned int GLuint;
typedef int GLsizei;
TIMED(glCompileShader, SF_PROF_SHADER, (GLuint s), (s), (GLuint))
TIMED(glLinkProgram, SF_PROF_LINK, (GLuint p), (p), (GLuint))
/* Track the game's own unit-0 sprite draws. Switching source never
 * reallocates GPU memory or edits a texture, and hit testing stays live. */
#define MAX_TEX_NAMES 8192
#define SC_GL_TEXTURE_2D 0x0de1u
#define SC_GL_TEXTURE0 0x84c0u
#define SC_GL_UNITS 32
static GLuint sc_bound_tex[SC_GL_UNITS];
static unsigned sc_unit;
static uint32_t sc_valid_bindings;
#if !SF_RELEASE
static unsigned sc_draws;
#define SC_COUNT_DRAW() (++sc_draws)
#else
#define SC_COUNT_DRAW() ((void)0)
#endif
static struct { uint16_t w, h; uint8_t button; } sc_tex[MAX_TEX_NAMES];

static void t_glActiveTexture(GLenum unit)
{
    static void (*fn)(GLenum);
    if (!fn) fn = (void (*)(GLenum))gl_proc("glActiveTexture");
    if (fn) {
        fn(unit);
        if (unit - SC_GL_TEXTURE0 < SC_GL_UNITS) sc_unit = unit - SC_GL_TEXTURE0;
    }
}

static int sc_buttons_drawn;

static int hide_draw(void)
{
    GLuint id = sc_bound_tex[0];
    if (id >= MAX_TEX_NAMES || !sc_tex[id].button) return 0;
    sc_buttons_drawn = 1;
    if (!sc_controls_hidden) return 0;
#if !SF_RELEASE
    static unsigned logged;
    unsigned bit = 1u << sc_tex[id].button;
    if (!(logged & bit)) {
        logged |= bit;
        LOGI("SC_HUD: skipped draw button=%d tex=%u", (int)sc_tex[id].button, (unsigned)id);
    }
#endif
    return 1;
}

static void sc_track_image(GLenum target, GLint level, GLint x, GLint y,
                           GLsizei w, GLsizei h, GLenum f, GLenum ty,
                           const void *data, int sub)
{
    GLuint id = sc_bound_tex[sc_unit];
    if (target != SC_GL_TEXTURE_2D || level || !id || id >= MAX_TEX_NAMES) return;
    sc_tex[id].button = 0;
    if (!sub) {
        sc_tex[id].w = w > 0 && w <= 512 ? w : 0;
        sc_tex[id].h = h > 0 && h <= 512 ? h : 0;
    }
    /* Never hide a whole atlas because a single subrectangle matched. */
    if (x || y || w != sc_tex[id].w || h != sc_tex[id].h || !data) return;
    int button = sc_control_match(w, h, f, ty, data);
    if (button) {
        sc_tex[id].button = button;
        LOGI("SC_HUD: matched button=%d tex=%u %dx%d", button, (unsigned)id, w, h);
    }
}

static void t_glTexSubImage2D(GLenum t, GLint l, GLint x, GLint y, GLsizei w,
                              GLsizei h, GLenum f, GLenum ty, const void *d)
{
    static void (*fn)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *);
    if (!fn) fn = (void (*)(GLenum, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void *))
                  gl_proc("glTexSubImage2D");
    if (!fn) return;
    uint64_t t0 = sf_plat_time_us();
    sc_track_image(t, l, x, y, w, h, f, ty, d, 1);
    fn(t, l, x, y, w, h, f, ty, d);
    sf_prof_add(SF_PROF_TEXTURE, sf_plat_time_us() - t0, 0);
}

static void t_glCompressedTexImage2D(GLenum t, GLint l, GLenum fi, GLsizei w,
                                    GLsizei h, GLint b, GLsizei sz, const void *d)
{
    static void (*fn)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *);
    if (!fn) fn = (void (*)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *))
                  gl_proc("glCompressedTexImage2D");
    if (!fn) return;
    uint64_t t0 = sf_plat_time_us();
    sc_track_image(t, l, 0, 0, w, h, 0, 0, NULL, 0);
    fn(t, l, fi, w, h, b, sz, d);
    sf_prof_add(SF_PROF_TEXTURE, sf_plat_time_us() - t0, 0);
}

/* --- scissor box ----------------------------------------------------------
 * The game saves and restores the scissor rectangle with
 * glGetFloatv(GL_SCISSOR_BOX), which FluxGL rejects (GL_INVALID_ENUM) and
 * leaves the output untouched: the zone 2+ arenas were then clipped to
 * garbage and drew as scattered tiles over stale frames. The box is kept
 * here from glScissor and answered for both getters. */
#define GL_SCISSOR_BOX 0x0C10
#define GL_ARRAY_BUFFER_BINDING_         0x8894   /* buffers: see below */
#define GL_ELEMENT_ARRAY_BUFFER_BINDING_ 0x8895
static GLuint s_bound_array, s_bound_element;

static GLint s_scissor[4] = { 0, 0, SF_SCREEN_W, SF_SCREEN_H };

static void t_glScissor(GLint x, GLint y, GLint w, GLint h)
{
    static void (*fn)(GLint, GLint, GLint, GLint);
    if (!fn)
        fn = (void (*)(GLint, GLint, GLint, GLint))gl_proc("glScissor");
    s_scissor[0] = x;
    s_scissor[1] = y;
    s_scissor[2] = w;
    s_scissor[3] = h;
    if (fn)
        fn(x, y, w, h);
}

static void t_glGetFloatv(GLenum pname, GLfloat *out)
{
    static void (*fn)(GLenum, GLfloat *);
    int i;
    if (pname == GL_SCISSOR_BOX) {
        for (i = 0; i < 4; i++)
            out[i] = (GLfloat)s_scissor[i];
        return;
    }
    if (!fn)
        fn = (void (*)(GLenum, GLfloat *))gl_proc("glGetFloatv");
    if (fn)
        fn(pname, out);
}

static void t_glGetIntegerv(GLenum pname, GLint *out)
{
    static void (*fn)(GLenum, GLint *);
    int i;
    if (pname == GL_SCISSOR_BOX) {
        for (i = 0; i < 4; i++)
            out[i] = s_scissor[i];
        return;
    }
    if (pname == GL_ARRAY_BUFFER_BINDING_ || pname == GL_ELEMENT_ARRAY_BUFFER_BINDING_) {
        out[0] = (GLint)(pname == GL_ARRAY_BUFFER_BINDING_ ? s_bound_array : s_bound_element);
        return;
    }
    if (!fn)
        fn = (void (*)(GLenum, GLint *))gl_proc("glGetIntegerv");
    if (fn)
        fn(pname, out);
}

/* --- buffer objects -------------------------------------------------------
 * The zone 2+ arenas stream their sprites through one vertex buffer:
 * glBufferSubData, draw, glBufferSubData over the same bytes, draw...
 * FluxGL does not take that: it resolves a buffer-backed vertex pointer
 * to memory when glVertexAttribPointer is called and runs the frame's
 * draws later, so every quad drew from the last vertices written (or,
 * re-uploaded, from memory the pointer no longer followed): the arena's
 * own images as a patchwork over stale frames.
 *
 * So FluxGL never sees a buffer object. Buffers live here in RAM (bind,
 * data and sub-data only update them), and each draw passes the bound
 * buffers to FluxGL as client arrays: attribute pointers and indices
 * resolved into the RAM copies at draw time. FluxGL copies client arrays
 * per draw, which is the behaviour the game expects. */
#define GL_ARRAY_BUFFER                 0x8892
#define GL_ELEMENT_ARRAY_BUFFER         0x8893
#define MAX_ATTRIBS 16

typedef struct { GLuint id; uint32_t size; uint8_t *data; } sf_buffer;
typedef struct { GLuint buffer; GLint size; GLenum type; GLint norm; GLint stride; uintptr_t offset; } sf_attrib;
static sf_attrib s_attribs[MAX_ATTRIBS];
static unsigned s_buffer_attribs;

/* Buffers by name: an open-addressing table that doubles at half full
 * (the game keeps hundreds). Deleted slots become tombstones (id ~0). */
#define TOMB ((GLuint)~0u)
static sf_buffer *s_buffers;
static uint32_t s_buf_cap, s_buf_used;   /* used counts tombstones too */

static uint32_t buf_hash(GLuint id)
{
    return (uint32_t)id * 2654435761u;
}

static sf_buffer *buf_slot(GLuint id, int create)
{
    uint32_t i, mask = s_buf_cap - 1;
    sf_buffer *tomb = NULL;
    if (s_buf_cap) {
        for (i = buf_hash(id) & mask;; i = (i + 1) & mask) {
            sf_buffer *e = &s_buffers[i];
            if (e->id == id)
                return e;
            if (e->id == TOMB && !tomb)
                tomb = e;
            if (!e->id)
                break;
        }
    }
    if (!create)
        return NULL;
    if ((s_buf_used + 1) * 2 > s_buf_cap) {
        uint32_t old_cap = s_buf_cap, j;
        sf_buffer *old = s_buffers, *grown;
        uint32_t cap = old_cap ? old_cap * 2 : 512;
        if (!(grown = calloc(cap, sizeof(*grown)))) {
            LOGE("gl: no memory for %u buffer slots", (unsigned)cap);
            return NULL;
        }
        s_buffers = grown;
        s_buf_cap = cap;
        s_buf_used = 0;
        for (j = 0; j < old_cap; j++)
            if (old[j].id && old[j].id != TOMB) {
                for (i = buf_hash(old[j].id) & (cap - 1); s_buffers[i].id; i = (i + 1) & (cap - 1))
                    ;
                s_buffers[i] = old[j];
                s_buf_used++;
            }
        free(old);
        return buf_slot(id, 1);
    }
    if (!tomb) {
        for (i = buf_hash(id) & (s_buf_cap - 1); s_buffers[i].id; i = (i + 1) & (s_buf_cap - 1))
            ;
        tomb = &s_buffers[i];
        s_buf_used++;
    }
    memset(tomb, 0, sizeof(*tomb));
    tomb->id = id;
    return tomb;
}

static sf_buffer *buffer_find(GLuint id, int create)
{
    return id && id != TOMB ? buf_slot(id, create) : NULL;
}

static sf_buffer *buffer_for(GLenum target, int create)
{
    return buffer_find(target == GL_ARRAY_BUFFER ? s_bound_array
                       : target == GL_ELEMENT_ARRAY_BUFFER ? s_bound_element : 0, create);
}

static void t_glBindBuffer(GLenum target, GLuint id)
{
    if (target == GL_ARRAY_BUFFER)
        s_bound_array = id;
    else if (target == GL_ELEMENT_ARRAY_BUFFER)
        s_bound_element = id;
}

static void t_glBufferData(GLenum target, GLint size, const void *data, GLenum usage)
{
    sf_buffer *b = buffer_for(target, 1);
    uint8_t *p;
    if (!b || size < 0)
        return;
    p = realloc(b->data, size ? (size_t)size : 1);
    if (!p) {
        LOGE("gl: no memory for a %d byte buffer", (int)size);
        return;
    }
    b->data = p;
    b->size = (uint32_t)size;
    if (data)
        memcpy(p, data, (size_t)size);
}

static void t_glBufferSubData(GLenum target, GLint off, GLint size, const void *data)
{
    sf_buffer *b = buffer_for(target, 0);
    if (b && b->data && data && off >= 0 && size >= 0 && (uint32_t)off + (uint32_t)size <= b->size)
        memcpy(b->data + off, data, (size_t)size);
}

static void t_glDeleteBuffers(GLint n, const GLuint *ids)
{
    static void (*fn)(GLint, const GLuint *);
    int i;
    if (!fn)
        fn = (void (*)(GLint, const GLuint *))gl_proc("glDeleteBuffers");
    for (i = 0; i < n; i++) {
        sf_buffer *b = buffer_find(ids[i], 0);
        if (b) {
            free(b->data);
            b->data = NULL;
            b->size = 0;
            b->id = TOMB;
        }
        if (ids[i] == s_bound_array)
            s_bound_array = 0;
        if (ids[i] == s_bound_element)
            s_bound_element = 0;
    }
    if (fn)
        fn(n, ids);
}

static void (*s_attrib_pointer)(GLuint, GLint, GLenum, GLint, GLint, const void *);

static void t_glVertexAttribPointer(GLuint idx, GLint size, GLenum type, GLint norm, GLint stride,
                                    const void *ptr)
{
    if (!s_attrib_pointer)
        s_attrib_pointer = (void (*)(GLuint, GLint, GLenum, GLint, GLint, const void *))
                           gl_proc("glVertexAttribPointer");
    if (idx < MAX_ATTRIBS) {
        if (s_bound_array) s_buffer_attribs |= 1u << idx;
        else s_buffer_attribs &= ~(1u << idx);
        s_attribs[idx].buffer = s_bound_array;
        s_attribs[idx].size = size;
        s_attribs[idx].type = type;
        s_attribs[idx].norm = norm;
        s_attribs[idx].stride = stride;
        s_attribs[idx].offset = (uintptr_t)ptr;
    }
    if (s_bound_array) {
        sf_buffer *b = buffer_find(s_bound_array, 0);
        ptr = b && b->data ? b->data + (uintptr_t)ptr : NULL;
    }
    if (s_attrib_pointer && (ptr || !s_bound_array))
        s_attrib_pointer(idx, size, type, norm, stride, ptr);
}

/* Point every buffer-sourced attribute at its buffer's RAM copy now. */
static void resolve_attribs(void)
{
    /* The fixed-function sprite path has no generic buffer attributes. */
    if (!s_attrib_pointer) return;
    for (unsigned mask = s_buffer_attribs; mask; mask &= mask - 1) {
        unsigned i = (unsigned)__builtin_ctz(mask);
        sf_attrib *a = &s_attribs[i];
        sf_buffer *b;
        if (!a->buffer || !(b = buffer_find(a->buffer, 0)) || !b->data)
            continue;
        s_attrib_pointer((GLuint)i, a->size, a->type, a->norm, a->stride, b->data + a->offset);
    }
}

static void t_glDrawArrays(GLenum mode, GLint first, GLint count)
{
    static void (*fn)(GLenum, GLint, GLint);
    if (!fn)
        fn = (void (*)(GLenum, GLint, GLint))gl_proc("glDrawArrays");
    if (hide_draw()) return;
    if (s_buffer_attribs) resolve_attribs();
    if (fn) { SC_COUNT_DRAW(); fn(mode, first, count); }
}

static void t_glDrawElements(GLenum mode, GLint count, GLenum type, const void *indices)
{
    static void (*fn)(GLenum, GLint, GLenum, const void *);
    if (!fn)
        fn = (void (*)(GLenum, GLint, GLenum, const void *))gl_proc("glDrawElements");
    if (hide_draw()) return;
    if (s_buffer_attribs) resolve_attribs();
    if (s_bound_element) {
        sf_buffer *b = buffer_find(s_bound_element, 0);
        if (!b || !b->data)
            return;
        indices = b->data + (uintptr_t)indices;
    }
    if (fn) { SC_COUNT_DRAW(); fn(mode, count, type, indices); }
}

/* --- GL error tracing ----------------------------------------------------
 * Every integer-only GL import the game calls straight into the platform
 * goes through a thunk (gl_trace.S) that checks glGetError after the call
 * and logs the function and its first four arguments, the first 3 times
 * each function fails. FluxGL quietly ignores what it does not support;
 * this names it. */
#define TRACE_MAX 256
void *sf_gltrace_real[TRACE_MAX];
uint32_t sf_gltrace_args[4];
extern const uint8_t sf_gltrace_thunks[];
static const char *s_trace_name[TRACE_MAX];
static uint8_t s_trace_logged[TRACE_MAX], s_trace_seen[TRACE_MAX];
static int s_ntrace;

void *sf_gl_trace(const char *name, void *fn)
{
#if SF_RELEASE || !SF_VERBOSE_LOG
    /* Per-call thunks and glGetError disturb the very frames we measure. */
    return fn;
#endif
    if (!strcmp(name, "glGetError") || s_ntrace >= TRACE_MAX)
        return fn;
    s_trace_name[s_ntrace] = strdup(name);   /* the loader's copy is reused */
    sf_gltrace_real[s_ntrace] = fn;
    return (void *)(sf_gltrace_thunks + 8 * s_ntrace++);
}

void sf_gltrace_check(int i)
{
    static GLenum (*get_error)(void);
    GLenum e;
    if ((unsigned)i >= TRACE_MAX || !s_trace_name[i]) return;
    if (!s_trace_seen[i]) {
        s_trace_seen[i] = 1;
        LOGI("GL first %s(%#x, %#x, %#x, %#x)", s_trace_name[i], (unsigned)sf_gltrace_args[0],
             (unsigned)sf_gltrace_args[1], (unsigned)sf_gltrace_args[2], (unsigned)sf_gltrace_args[3]);
    }
    if (!get_error)
        get_error = (GLenum (*)(void))gl_proc("glGetError");
    if (!get_error || (e = get_error()) == 0 || s_trace_logged[i] >= 3)
        return;
    s_trace_logged[i]++;
    LOGW("GL error %#x from %s(%#x, %#x, %#x, %#x)", (unsigned)e, s_trace_name[i],
         (unsigned)sf_gltrace_args[0], (unsigned)sf_gltrace_args[1], (unsigned)sf_gltrace_args[2],
         (unsigned)sf_gltrace_args[3]);
}

/* A failed upload leaves the texture with whatever its id held before, so
 * every upload error is logged (the first 50), with the free memory. */
#if !SF_RELEASE
static GLenum (*sc_gl_error)(void);
#endif
static void begin_upload(void)
{
#if !SF_RELEASE
    if (!sc_gl_error) sc_gl_error = (GLenum (*)(void))gl_proc("glGetError");
    if (sc_gl_error) (void)sc_gl_error();
#endif
}

static void check_upload(const char *what, GLsizei w, GLsizei h, GLenum f, GLenum ty)
{
#if !SF_RELEASE
    static int logged;
    GLenum e;
    if (!sc_gl_error || (e = sc_gl_error()) == 0 || logged >= 50)
        return;
    {
        uint32_t vram, ram;
        sf_plat_gl_mem_free(&vram, &ram);
        logged++;
        LOGW("%s %dx%d fmt %#x type %#x failed: GL error %#x (free: vram %u KB, ram %u KB)",
             what, (int)w, (int)h, (unsigned)f, (unsigned)ty, (unsigned)e, (unsigned)vram, (unsigned)ram);
    }
#endif
}

/* glTexImage2D also lets hud.c swap in the fight-control atlases with the
 * controls erased (see hud.c), and glDeleteTextures tells it when a texture
 * it tracks goes away. */
static void t_glTexImage2D(GLenum t, GLint l, GLint fi, GLsizei w, GLsizei h, GLint b, GLenum f,
                           GLenum ty, const void *d)
{
    static void (*fn)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
    static int looked;
    const void *alt;
    uint64_t t0;
    if (!looked) {
        fn = (void (*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *))
             gl_proc("glTexImage2D");
        looked = 1;
    }
    if (!fn)
        return;
    t0 = sf_plat_time_us();
    sc_track_image(t, l, 0, 0, w, h, f, ty, d, 0);
    alt = sf_hud_tex_image(l, w, h, f, ty, d);
    begin_upload();
    fn(t, l, fi, w, h, b, f, ty, alt ? alt : d);
    sf_prof_add(SF_PROF_TEXTURE, sf_plat_time_us() - t0, 0);
    check_upload("glTexImage2D", w, h, f, ty);
}

/* Diagnostics: GLES lets a program bind texture names it never got from
 * glGenTextures; FluxGL would then hand the same name out again. Every
 * name generated is marked, and the first bind of an unmarked one is
 * logged, as is a name generated twice without a delete in between. */
static uint8_t s_tex_state[MAX_TEX_NAMES];   /* 1 generated, 2 reported */

static void t_glGenTextures(GLint n, GLuint *ids)
{
    static void (*fn)(GLint, GLuint *);
    int i;
    if (!fn)
        fn = (void (*)(GLint, GLuint *))gl_proc("glGenTextures");
    if (!fn)
        return;
    fn(n, ids);
    for (i = 0; i < n; i++) {
        if (ids[i] >= MAX_TEX_NAMES)
            continue;
        if (s_tex_state[ids[i]] == 1)
            LOGW("texture %u generated again while in use", (unsigned)ids[i]);
        s_tex_state[ids[i]] = 1;
    }
}

extern int sc_get_tex_filter(void);
static void t_glTexParameteri(GLenum target, GLenum pname, GLint param)
{
    static void (*fn)(GLenum, GLenum, GLint);
    int mode = sc_get_tex_filter();
    if (!fn)
        fn = (void (*)(GLenum, GLenum, GLint))gl_proc("glTexParameteri");
    if (mode != 0 && (pname == 0x2801 || pname == 0x2800)) {
        int mip = (param == 0x2700 || param == 0x2701 || param == 0x2702 || param == 0x2703);
        if (mode == 1)      param = (pname == 0x2801 && mip) ? 0x2703 : 0x2601; /* LINEAR */
        else if (mode == 2) param = (pname == 0x2801 && mip) ? 0x2700 : 0x2600; /* NEAREST */
    }
    if (fn) fn(target, pname, param);
}

static void t_glBindTexture(GLenum target, GLuint tex)
{
    static void (*fn)(GLenum, GLuint);
    static int looked;
    if (!looked) {
        fn = (void (*)(GLenum, GLuint))gl_proc("glBindTexture");
        looked = 1;
    }
    if (fn && target == SC_GL_TEXTURE_2D) {
        uint32_t bit = 1u << sc_unit;
        if ((sc_valid_bindings & bit) && tex && tex < MAX_TEX_NAMES &&
            s_tex_state[tex] == 1 && sc_bound_tex[sc_unit] == tex) return;
        sc_bound_tex[sc_unit] = tex;
        sc_valid_bindings |= bit;
    } else {
        sc_valid_bindings = 0;
    }
    sf_hud_tex_bound(tex);
    if (tex && tex < MAX_TEX_NAMES && !s_tex_state[tex]) {
        s_tex_state[tex] = 2;
        LOGW("texture %u bound without glGenTextures", (unsigned)tex);
    }
    if (fn)
        fn(target, tex);
}

static void t_glDeleteTextures(GLsizei n, const GLuint *ids)
{
    static void (*fn)(GLsizei, const GLuint *);
    static int looked;
    if (!looked) {
        fn = (void (*)(GLsizei, const GLuint *))gl_proc("glDeleteTextures");
        looked = 1;
    }
    sc_valid_bindings = 0;
    sf_hud_tex_deleted(n, ids);
    {
        GLsizei i;
        for (i = 0; i < n; i++) {
            if (ids[i] < MAX_TEX_NAMES) {
                s_tex_state[ids[i]] = 0;
                memset(&sc_tex[ids[i]], 0, sizeof(sc_tex[0]));
            }
            for (unsigned u = 0; u < SC_GL_UNITS; ++u)
                if (sc_bound_tex[u] == ids[i]) sc_bound_tex[u] = 0;
        }
    }
    if (fn)
        fn(n, ids);
}

/* --- EGL --------------------------------------------------------------- */

typedef int32_t EGLint;
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext;

#define EGL_SUCCESS            0x3000
#define EGL_BAD_ATTRIBUTE      0x3004
#define EGL_BUFFER_SIZE        0x3020
#define EGL_ALPHA_SIZE         0x3021
#define EGL_BLUE_SIZE          0x3022
#define EGL_GREEN_SIZE         0x3023
#define EGL_RED_SIZE           0x3024
#define EGL_DEPTH_SIZE         0x3025
#define EGL_STENCIL_SIZE       0x3026
#define EGL_CONFIG_CAVEAT      0x3027
#define EGL_CONFIG_ID          0x3028
#define EGL_NATIVE_RENDERABLE  0x302D
#define EGL_NATIVE_VISUAL_ID   0x302E
#define EGL_SAMPLES            0x3031
#define EGL_SAMPLE_BUFFERS     0x3032
#define EGL_SURFACE_TYPE       0x3033
#define EGL_NONE               0x3038
#define EGL_COLOR_BUFFER_TYPE  0x303F
#define EGL_RENDERABLE_TYPE    0x3040
#define EGL_CONFORMANT         0x3042
#define EGL_VENDOR             0x3053
#define EGL_VERSION            0x3054
#define EGL_EXTENSIONS         0x3055
#define EGL_HEIGHT             0x3056
#define EGL_WIDTH              0x3057
#define EGL_CLIENT_APIS        0x308D
#define EGL_RGB_BUFFER         0x308E
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_WINDOW_BIT         0x0004
#define EGL_OPENGL_ES_BIT      0x0001
#define EGL_OPENGL_ES2_BIT     0x0004

#define DPY ((EGLDisplay)0x5F0D15)
#define SURF ((EGLSurface)0x5F0D5F)

typedef struct { EGLint id, r, g, b, a, depth, stencil; } sf_cfg;
/* FluxGL renders to RGBA8888 with a D32F/S8 buffer; report the closest
 * EGL shapes. The first entry is what a "best match" picker should take. */
static const sf_cfg s_cfgs[] = {
    { 1, 8, 8, 8, 8, 24, 8 },
    { 2, 8, 8, 8, 0, 24, 8 },
    { 3, 5, 6, 5, 0, 16, 0 },
    { 4, 5, 6, 5, 0, 24, 8 },
};
#define NCFG (int)(sizeof(s_cfgs) / sizeof(s_cfgs[0]))

static int s_gl_ready, s_ctx_version = 2;
static EGLContext s_cur_ctx;
static EGLSurface s_cur_surf;

void sf_gl_init(void)
{
    if (s_gl_ready)
        return;
    sf_plat_gl_init(SF_SCREEN_W, SF_SCREEN_H);
    s_gl_ready = 1;
#if !SF_RELEASE
    const unsigned char *(*get_string)(GLenum) =
        (const unsigned char *(*)(GLenum))sf_plat_gl_proc("glGetString");
    LOGI("GL ready (%dx%d): %s / %s", SF_SCREEN_W, SF_SCREEN_H,
         get_string ? (const char *)get_string(0x1F01) : "?",
         get_string ? (const char *)get_string(0x1F02) : "?");
#endif
}

static EGLDisplay sf_eglGetDisplay(void *native) { (void)native; return DPY; }

static unsigned sf_eglInitialize(EGLDisplay d, EGLint *major, EGLint *minor)
{
    sf_gl_init();
    if (major) *major = 1;
    if (minor) *minor = 4;
    LOGI("eglInitialize");
    return 1;
}

static unsigned sf_eglTerminate(EGLDisplay d) { return 1; }
static unsigned sf_eglBindAPI(unsigned api) { return 1; }
static EGLint sf_eglGetError(void) { return EGL_SUCCESS; }

static unsigned sf_eglGetConfigs(EGLDisplay d, EGLConfig *cfgs, EGLint size, EGLint *num)
{
    int i, n = NCFG;
    if (cfgs) {
        if (n > size)
            n = size;
        for (i = 0; i < n; i++)
            cfgs[i] = (EGLConfig)&s_cfgs[i];
    }
    if (num)
        *num = n;
    return 1;
}

static unsigned sf_eglGetConfigAttrib(EGLDisplay d, EGLConfig c, EGLint attr, EGLint *v)
{
    const sf_cfg *cfg = (const sf_cfg *)c;
    if (!cfg || !v)
        return 0;
    switch (attr) {
    case EGL_BUFFER_SIZE:     *v = cfg->r + cfg->g + cfg->b + cfg->a; break;
    case EGL_RED_SIZE:        *v = cfg->r; break;
    case EGL_GREEN_SIZE:      *v = cfg->g; break;
    case EGL_BLUE_SIZE:       *v = cfg->b; break;
    case EGL_ALPHA_SIZE:      *v = cfg->a; break;
    case EGL_DEPTH_SIZE:      *v = cfg->depth; break;
    case EGL_STENCIL_SIZE:    *v = cfg->stencil; break;
    case EGL_CONFIG_ID:       *v = cfg->id; break;
    case EGL_CONFIG_CAVEAT:   *v = EGL_NONE; break;
    case EGL_SAMPLES:
    case EGL_SAMPLE_BUFFERS:
    case EGL_NATIVE_RENDERABLE:
    case EGL_NATIVE_VISUAL_ID: *v = 0; break;
    case EGL_SURFACE_TYPE:    *v = EGL_WINDOW_BIT; break;
    case EGL_COLOR_BUFFER_TYPE: *v = EGL_RGB_BUFFER; break;
    case EGL_RENDERABLE_TYPE:
    case EGL_CONFORMANT:      *v = EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT; break;
    default:
        LOGV("eglGetConfigAttrib %#x unknown", (unsigned)attr);
        *v = 0;
        break;
    }
    return 1;
}

static EGLSurface sf_eglCreateWindowSurface(EGLDisplay d, EGLConfig c, void *win, const EGLint *attrs)
{
    LOGI("eglCreateWindowSurface config=%d", c ? ((const sf_cfg *)c)->id : -1);
    return SURF;
}

static unsigned sf_eglDestroySurface(EGLDisplay d, EGLSurface s) { return 1; }

static EGLContext sf_eglCreateContext(EGLDisplay d, EGLConfig c, EGLContext share, const EGLint *attrs)
{
    s_ctx_version = 1;
    for (; attrs && attrs[0] != EGL_NONE; attrs += 2)
        if (attrs[0] == EGL_CONTEXT_CLIENT_VERSION)
            s_ctx_version = attrs[1];
    LOGI("eglCreateContext: GLES %d", s_ctx_version);
    return (EGLContext)(uintptr_t)(0x5F0C00 + s_ctx_version);
}

static unsigned sf_eglDestroyContext(EGLDisplay d, EGLContext c) { return 1; }

static unsigned sf_eglMakeCurrent(EGLDisplay d, EGLSurface draw, EGLSurface read, EGLContext c)
{
    s_cur_ctx = c;
    s_cur_surf = draw;
    return 1;
}

static EGLContext sf_eglGetCurrentContext(void) { return s_cur_ctx; }
static EGLDisplay sf_eglGetCurrentDisplay(void) { return s_cur_ctx ? DPY : 0; }
static EGLSurface sf_eglGetCurrentSurface(EGLint which) { return s_cur_surf; }

static unsigned sf_eglQueryContext(EGLDisplay d, EGLContext c, EGLint attr, EGLint *v)
{
    if (!v)
        return 0;
    if (attr == EGL_CONTEXT_CLIENT_VERSION)
        *v = s_ctx_version;
    else if (attr == EGL_CONFIG_ID)
        *v = 1;
    else
        *v = 0;
    return 1;
}

static const char *sf_eglQueryString(EGLDisplay d, EGLint name)
{
    switch (name) {
    case EGL_VENDOR:      return "FluxGL";
    case EGL_VERSION:     return "1.4 FluxGL";
    case EGL_CLIENT_APIS: return "OpenGL_ES";
    default:              return "";
    }
}

static unsigned sf_eglSwapBuffers(EGLDisplay d, EGLSurface s)
{
    static unsigned frames;
#if !SF_RELEASE
    uint64_t t0 = sf_plat_time_us();
#endif
    sc_cursor_hud_frame(sc_buttons_drawn);
    sc_buttons_drawn = 0;
    sf_plat_swap();
    sc_valid_bindings = 0; /* dialog and platform draws may change state */
#if !SF_RELEASE
    sf_prof_add(SF_PROF_SWAP, sf_plat_time_us() - t0, 0);
    sf_prof_draws(sc_draws);
    sc_draws = 0;
    sf_prof_frame();
#endif
    sf_hud_frame();
    sf_ui_frame();
    if (frames++ == 0)
        LOGI("first eglSwapBuffers");
    return 1;
}

static void *sf_eglGetProcAddress(const char *name)
{
    void *fn = sf_import_resolve(name);
    LOGV("eglGetProcAddress(%s) = %p", name, fn);
    return fn;
}

const sf_export sf_exports_gl[] = {
    { "glAlphaFunc", (void *)w_glAlphaFunc },
    { "glBlendColor", (void *)w_glBlendColor },
    { "glClearColor", (void *)w_glClearColor },
    { "glClearDepthf", (void *)w_glClearDepthf },
    { "glColor4f", (void *)w_glColor4f },
    { "glDepthRangef", (void *)w_glDepthRangef },
    { "glFogf", (void *)w_glFogf },
    { "glLineWidth", (void *)w_glLineWidth },
    { "glMaterialf", (void *)w_glMaterialf },
    { "glNormal3f", (void *)w_glNormal3f },
    { "glOrthof", (void *)w_glOrthof },
    { "glPolygonOffset", (void *)w_glPolygonOffset },
    { "glRotatef", (void *)w_glRotatef },
    { "glTexEnvf", (void *)w_glTexEnvf },
    { "glUniform1f", (void *)w_glUniform1f },
    { "glUniform4f", (void *)w_glUniform4f },
    { "glLightf", (void *)w_glLightf },
    { "glLightModelf", (void *)w_glLightModelf },
    { "glMultiTexCoord4f", (void *)w_glMultiTexCoord4f },

    { "glCompileShader", (void *)t_glCompileShader },
    { "glLinkProgram", (void *)t_glLinkProgram },
    { "glTexImage2D", (void *)t_glTexImage2D },
    { "glTexParameteri", (void *)t_glTexParameteri },
    { "glDeleteTextures", (void *)t_glDeleteTextures },
    { "glActiveTexture", (void *)t_glActiveTexture },
    { "glBindTexture", (void *)t_glBindTexture },
    { "glGenTextures", (void *)t_glGenTextures },
    { "glTexSubImage2D", (void *)t_glTexSubImage2D },
    { "glCompressedTexImage2D", (void *)t_glCompressedTexImage2D },
    { "glScissor", (void *)t_glScissor },
    { "glBindBuffer", (void *)t_glBindBuffer },
    { "glBufferData", (void *)t_glBufferData },
    { "glBufferSubData", (void *)t_glBufferSubData },
    { "glDeleteBuffers", (void *)t_glDeleteBuffers },
    { "glVertexAttribPointer", (void *)t_glVertexAttribPointer },
    { "glDrawArrays", (void *)t_glDrawArrays },
    { "glDrawElements", (void *)t_glDrawElements },
    { "glGetFloatv", (void *)t_glGetFloatv },
    { "glGetIntegerv", (void *)t_glGetIntegerv },

    { "eglGetDisplay", (void *)sf_eglGetDisplay },
    { "eglInitialize", (void *)sf_eglInitialize },
    { "eglTerminate", (void *)sf_eglTerminate },
    { "eglBindAPI", (void *)sf_eglBindAPI },
    { "eglGetError", (void *)sf_eglGetError },
    { "eglGetConfigs", (void *)sf_eglGetConfigs },
    { "eglGetConfigAttrib", (void *)sf_eglGetConfigAttrib },
    { "eglCreateWindowSurface", (void *)sf_eglCreateWindowSurface },
    { "eglDestroySurface", (void *)sf_eglDestroySurface },
    { "eglCreateContext", (void *)sf_eglCreateContext },
    { "eglDestroyContext", (void *)sf_eglDestroyContext },
    { "eglMakeCurrent", (void *)sf_eglMakeCurrent },
    { "eglGetCurrentContext", (void *)sf_eglGetCurrentContext },
    { "eglGetCurrentDisplay", (void *)sf_eglGetCurrentDisplay },
    { "eglGetCurrentSurface", (void *)sf_eglGetCurrentSurface },
    { "eglQueryContext", (void *)sf_eglQueryContext },
    { "eglQueryString", (void *)sf_eglQueryString },
    { "eglSwapBuffers", (void *)sf_eglSwapBuffers },
    { "eglGetProcAddress", (void *)sf_eglGetProcAddress },
    { NULL, NULL }
};
