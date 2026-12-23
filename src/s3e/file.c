/* s3eFile: stdio-backed, with Marmalade's drive prefixes and user
 * filesystems.
 *
 *   rom://x  -> <data>/x        (read-only game data, the APK's assets/)
 *   ram://x  -> <data>/ram/x    (writable: saves, caches)
 *   raw://x  -> x               (host path)
 *   x        -> ram first, then rom (Marmalade's default search order)
 *
 * The port's own images (ui.c, textures/sfport/) are memory files.
 *
 * s3eFileAddUserFileSys is how Derbh (the .dz archive layer the game links
 * statically) makes archive members openable: every s3eFileOpen offers the
 * name to each registered user filesystem before touching the disk.
 */
#include "s3e/s3e_internal.h"
#include "s3e/md5.h"
#include "platform/platform.h"

#include <dirent.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* Error codes (s3eFileError): the subset the game can observe. */
enum {
    S3E_FILE_ERR_NONE = 0, S3E_FILE_ERR_PARAM = 1, S3E_FILE_ERR_TOO_MANY = 2,
    S3E_FILE_ERR_NOT_FOUND = 4, S3E_FILE_ERR_GENERIC = 8, S3E_FILE_ERR_EOF = 1004,
};
static int32_t s_err;

/* s3eFileUserFileSys, from the table the game builds at link 0x4a7528cc:
 * 9 callbacks the runtime requires to be non-NULL, then 2 optional words.
 * Slot roles were identified from the callees' code (docs/RE_NOTES.md). */
typedef struct sf_userfs {
    void    *(*open)(const char *name, const char *mode);
    uint32_t (*read)(void *buf, uint32_t size, uint32_t count, void *fh);
    int32_t  (*eof)(void *fh);
    int32_t  (*seek)(void *fh, int32_t off, int32_t origin);
    int32_t  (*tell)(void *fh);
    int32_t  (*close)(void *fh);
    void     *fn6, *fn7, *fn8;
    void     *opt9, *opt10;
} sf_userfs;

#define MAX_USERFS 4
static sf_userfs s_userfs[MAX_USERFS];
static int s_nuserfs;

/* Derbh keeps one decoder state per archive (the file being decoded and
 * its buffer), and the game reads pack files from more than one thread:
 * a fight loads its PNGs on a loader thread while the main thread reads
 * the atlas .plists from the same pack. Unserialized, one thread's read
 * clobbered the other's, and getFileData's single whole-file read came
 * back short: the zone 2+ arenas got empty atlases and drew every piece
 * with the whole texture. Every user filesystem call holds this lock
 * (recursive: a size query is several calls). */
static pthread_mutex_t s_ufs_lock;
static pthread_once_t s_ufs_once = PTHREAD_ONCE_INIT;

static void ufs_lock_init(void)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s_ufs_lock, &a);
    pthread_mutexattr_destroy(&a);
}

static void ufs_lock(void)
{
    pthread_once(&s_ufs_once, ufs_lock_init);
    pthread_mutex_lock(&s_ufs_lock);
}

static void ufs_unlock(void)
{
    pthread_mutex_unlock(&s_ufs_lock);
}

/* Read-only disk files (kind 4) get our own buffer instead of stdio's.
 * Derbh seeks before nearly every read of its archives and the XML parser
 * reads a byte at a time: through stdio each seek threw the buffer away
 * (so a few bytes cost a whole refill from the memory card) and each tiny
 * read paid newlib's full call path. Here a seek only moves pos, and a
 * read inside the buffered window is a memcpy. */
#define RBUF_SIZE (16 * 1024)

/* Derbh reads its archives in 64 KB windows from each chunk's start and
 * uses only the chunk, so loading every move at boot read animations.dz
 * (14 MB) two and a half times over, in an order no small cache helps.
 * A .dz under assets/ of at most ARCHIVE_WHOLE_MAX bytes is read whole
 * into memory once ARCHIVE_WHOLE_AFTER bytes of it have come off the disk,
 * and served from there until closed. files.dz, of which the game reads
 * one window, stays on the disk; so do the content packs (in <data>),
 * of which a fight reads a little. */
#define ARCHIVE_WHOLE_MAX   (16 * 1024 * 1024)
#define ARCHIVE_WHOLE_AFTER (1024 * 1024)

typedef struct sf_file {
    int kind;                 /* 1 = stdio (writable), 2 = user fs, 3 = memory, 4 = buffered read,
                                 5 = deferred write */
    int mem_owned;            /* kind 3: mem is ours to free */
    FILE *fp;
    uint8_t *rb;              /* kind 4: buffer holding file bytes [rb_off, rb_off + rb_len) */
    int64_t rb_off, pos, size, fpos;
    uint32_t rb_len;
    const sf_userfs *ufs;
    void *uh;
    const uint8_t *mem;
    uint32_t mem_size, mem_pos;
    int eof;
    int writing;
    char *wpath;              /* kind 5: the file's disk path */
    uint8_t *wb;              /* kind 5: everything written, [0, wb_len) */
    uint32_t wb_len, wb_cap, wb_pos;
    int append;
    int64_t base;             /* kind 5, append: size on disk before, -1 until asked */
    char *archive;            /* kind 4: a small .dz (its name), which may be held whole */
    uint8_t *whole;           /* kind 4: the whole file, once held */
    uint64_t disk_bytes;      /* kind 4: read from the disk so far */
    unsigned page_count, page_clock; /* only the current uploads.dz reader */
} sf_file;

/* Keep archive pages local to one live, read-only handle. Unlike the
 * legacy /assets/ optimization, this does not read the whole 96 MiB pack.
 * Derbh serializes access to that handle with s_ufs_lock. A second handle
 * falls back to its own normal buffer and cannot see another file's data. */
#define SC_PAGE_SIZE (64u * 1024)
#define SC_PAGE_WAYS 4u
#define SC_PAGE_MAX (8u * 1024 * 1024 / SC_PAGE_SIZE)
typedef struct {
    uint8_t *bytes;
    uint32_t offset, len, stamp;
} sc_page;
static sc_page s_pages[SC_PAGE_MAX];
static uint8_t s_pages_claimed;

static void sc_pack_begin(sf_file *f, const char *path)
{
    size_t root = strlen(sf_data_dir);
    if (f->size <= 0 || f->size > INT32_MAX ||
        strncmp(path, sf_data_dir, root) || strcasecmp(path + root, "/uploads.dz"))
        return;
    int mb = sc_get_archive_cache_mb();
    if ((mb == 4 || mb == 8) && !__atomic_test_and_set(&s_pages_claimed, __ATOMIC_ACQUIRE)) {
        f->page_count = (unsigned)mb * 1024 * 1024 / SC_PAGE_SIZE;
        LOGI("SC_PACK: caching uploads.dz on demand, limit %d MiB", mb);
    }
}

static void sc_pack_end(sf_file *f)
{
    if (!f->page_count) return;
    for (unsigned i = 0; i < f->page_count; ++i) free(s_pages[i].bytes);
    memset(s_pages, 0, sizeof(s_pages));
    f->page_count = 0;
    __atomic_clear(&s_pages_claimed, __ATOMIC_RELEASE);
}

/* Four candidate pages per block. On a miss, keep the most recently
 * used pages and read just one aligned block, including a short last one.
 * Return zero on failure so buffered_read can retry the original request. */
static uint32_t sc_pack_read(sf_file *f, uint8_t *dst, uint32_t len)
{
    uint32_t off = (uint32_t)f->pos & ~(SC_PAGE_SIZE - 1u);
    uint32_t at = (uint32_t)f->pos - off;
    unsigned set = off / SC_PAGE_SIZE % (f->page_count / SC_PAGE_WAYS);
    sc_page *ways = &s_pages[set * SC_PAGE_WAYS], *p = ways;
    for (unsigned i = 0; i < SC_PAGE_WAYS; ++i) {
        if (ways[i].len && ways[i].offset == off) {
            p = &ways[i];
            break;
        }
        if (!ways[i].len || ways[i].stamp < p->stamp) p = &ways[i];
    }
    if (p->len && p->offset == off) {
        sf_prof_add(SF_PROF_PACK_HIT, 0, 0);
    } else {
        if (!p->bytes) p->bytes = malloc(SC_PAGE_SIZE);
        if (!p->bytes) {
            sc_pack_end(f);
            return 0;
        }
        uint32_t want = (uint32_t)f->size - off;
        if (want > SC_PAGE_SIZE) want = SC_PAGE_SIZE;
        uint64_t start = sf_plat_time_us();
        if (f->fpos != off && fseek(f->fp, (long)off, SEEK_SET) != 0) {
            f->fpos = -1;
            return 0;
        }
        p->len = 0;
        size_t got = fread(p->bytes, 1, want, f->fp);
        sf_prof_add(SF_PROF_FREAD, sf_plat_time_us() - start, (uint32_t)got);
        sf_prof_add(SF_PROF_PACK_MISS, 0, 0);
        f->disk_bytes += got;
        if (got != want) {
            f->fpos = -1;
            return 0;
        }
        f->fpos = (int64_t)off + want;
        p->offset = off;
        p->len = want;
    }
    p->stamp = ++f->page_clock;
    if (len > p->len - at) len = p->len - at;
    memcpy(dst, p->bytes + at, len);
    return len;
}

static void make_parents(const char *path);

/* --- write-behind ------------------------------------------------------ */

/* The game saves its profile on nearly every shop or dialog click, and on
 * the memory card creating or truncating a file and closing it again took
 * ~200 ms, all inside the frame that handled the click. A file opened only
 * to write ("w" or "a", no '+') is now kept in memory (kind 5) and handed
 * on close to a writer thread, which runs the queued jobs in order. Before
 * anything looks at a path that still has a job queued (an open for
 * reading, a stat, a listing, a rename) it waits for that job, so the game
 * never sees the disk behind its own writes. */

enum { JOB_WRITE, JOB_APPEND, JOB_DELETE, JOB_MKDIR };

typedef struct sf_job {
    struct sf_job *next;
    int type;
    char *path;
    uint8_t *data;
    uint32_t len;
} sf_job;

static pthread_mutex_t s_wq_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wq_cond = PTHREAD_COND_INITIALIZER;   /* a job queued or finished */
static sf_job *s_wq_head, *s_wq_tail, *s_wq_busy;
static int s_wq_started;

static void run_job(const sf_job *j)
{
    FILE *fp;
    switch (j->type) {
    case JOB_WRITE:
    case JOB_APPEND:
        make_parents(j->path);
        if (!(fp = fopen(j->path, j->type == JOB_APPEND ? "ab" : "wb"))) {
            LOGW("file: cannot write %s", j->path);
            break;
        }
        if (j->len && fwrite(j->data, 1, j->len, fp) != j->len)
            LOGW("file: short write to %s", j->path);
        fclose(fp);
        break;
    case JOB_DELETE:
        remove(j->path);
        break;
    case JOB_MKDIR:
        make_parents(j->path);
        mkdir(j->path, 0777);
        break;
    }
}

static void free_job(sf_job *j)
{
    free(j->path);
    free(j->data);
    free(j);
}

static void *writer_thread(void *arg)
{
    sf_plat_worker_thread();
    pthread_mutex_lock(&s_wq_lock);
    for (;;) {
        sf_job *j;
        while (!s_wq_head)
            pthread_cond_wait(&s_wq_cond, &s_wq_lock);
        j = s_wq_head;
        if (!(s_wq_head = j->next))
            s_wq_tail = NULL;
        s_wq_busy = j;
        pthread_mutex_unlock(&s_wq_lock);
        LOGV("file: writing %s (%u bytes)", j->path, (unsigned)j->len);
        run_job(j);
        pthread_mutex_lock(&s_wq_lock);
        s_wq_busy = NULL;
        free_job(j);
        pthread_cond_broadcast(&s_wq_cond);
    }
    return NULL;
}

/* Takes ownership of data. Without a writer thread the job runs here. */
static void wq_push(int type, const char *path, uint8_t *data, uint32_t len)
{
    sf_job *j = calloc(1, sizeof(*j));
    if (!j || !(j->path = strdup(path))) {
        sf_job tmp = { NULL, type, (char *)path, data, len };
        run_job(&tmp);
        free(data);
        free(j);
        return;
    }
    j->type = type;
    j->data = data;
    j->len = len;
    pthread_mutex_lock(&s_wq_lock);
    if (!s_wq_started) {
        pthread_attr_t a;
        pthread_t t;
        pthread_attr_init(&a);
        pthread_attr_setstacksize(&a, 64 * 1024);
        pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
        s_wq_started = pthread_create(&t, &a, writer_thread, NULL) == 0 ? 1 : -1;
        pthread_attr_destroy(&a);
        if (s_wq_started < 0)
            LOGW("file: no writer thread, writing synchronously");
    }
    if (s_wq_started < 0) {
        pthread_mutex_unlock(&s_wq_lock);
        run_job(j);
        free_job(j);
        return;
    }
    if (s_wq_tail)
        s_wq_tail->next = j;
    else
        s_wq_head = j;
    s_wq_tail = j;
    pthread_cond_broadcast(&s_wq_cond);
    pthread_mutex_unlock(&s_wq_lock);
}

/* path itself, or a file under the directory path. */
static int path_covers(const char *query, const char *job)
{
    size_t n = strlen(query);
    return !strncmp(job, query, n) && (job[n] == 0 || job[n] == '/');
}

static int wq_pending_locked(const char *path)
{
    const sf_job *j;
    if (s_wq_busy && (!path || path_covers(path, s_wq_busy->path)))
        return 1;
    for (j = s_wq_head; j; j = j->next)
        if (!path || path_covers(path, j->path))
            return 1;
    return 0;
}

static int wq_pending(const char *path)
{
    int r;
    if (s_wq_started <= 0)
        return 0;
    pthread_mutex_lock(&s_wq_lock);
    r = wq_pending_locked(path);
    pthread_mutex_unlock(&s_wq_lock);
    return r;
}

/* Wait until no queued job touches path (NULL: until the queue is empty). */
static void wq_wait(const char *path)
{
    uint64_t t0 = 0, us;
    if (s_wq_started <= 0)
        return;
    pthread_mutex_lock(&s_wq_lock);
    while (wq_pending_locked(path)) {
        if (!t0)
            t0 = sf_plat_time_us();
        pthread_cond_wait(&s_wq_cond, &s_wq_lock);
    }
    pthread_mutex_unlock(&s_wq_lock);
    if (!t0)
        return;
    us = sf_plat_time_us() - t0;
    sf_prof_add(SF_PROF_WRITE, us, 0);
    if (us >= 10000)
        LOGI("file: waited %u ms for the pending write of %s", (unsigned)(us / 1000), path ? path : "all");
}

/* Everything written so far is on the disk once this returns. */
void sf_file_sync(void)
{
    wq_wait(NULL);
}

/* --- paths ------------------------------------------------------------- */

static void join(char *out, size_t n, const char *a, const char *b)
{
    while (*b == '/')
        b++;
    snprintf(out, n, "%s/%s", a, b);
}

static int is_writable_mode(const char *mode)
{
    return mode && (strchr(mode, 'w') || strchr(mode, 'a') || strchr(mode, '+'));
}

/* Resolve a game path. For reads, unprefixed names try ram then rom.
 * Derbh spells paths Windows-style ("rom:\\assets\files.dz"), so a drive
 * is "rom:" followed by any run of '/' or '\', and every '\' is a '/'. */
static void resolve(const char *name, char *out, size_t n, int for_write)
{
    char ram[300], norm[400], *p;
    const char *rest = NULL;
    int drive = 0;   /* 0 none, 1 rom, 2 ram, 3 raw */
    struct stat st;

    snprintf(norm, sizeof(norm), "%s", name);
    for (p = norm; *p; p++)
        if (*p == '\\')
            *p = '/';
    if (!strncmp(norm, "rom:", 4)) drive = 1;
    else if (!strncmp(norm, "ram:", 4)) drive = 2;
    else if (!strncmp(norm, "raw:", 4)) drive = 3;
    if (drive) {
        rest = norm + 4;
        while (*rest == '/' && drive != 3)
            rest++;
        if (drive == 3 && !strncmp(rest, "//", 2))
            rest += 2;
    }

    snprintf(ram, sizeof(ram), "%s/ram", sf_data_dir);
    if (drive == 1)
        join(out, n, sf_data_dir, rest);
    else if (drive == 2)
        join(out, n, ram, rest);
    else if (drive == 3)
        snprintf(out, n, "%s", rest);
    else {
        join(out, n, ram, norm);
        if (!for_write) {
            uint64_t t0;
            wq_wait(out);
            t0 = sf_plat_time_us();
            if (stat(out, &st) != 0)
                join(out, n, sf_data_dir, norm);
            sf_prof_add(SF_PROF_OPEN_STAT, sf_plat_time_us() - t0, 0);
        }
    }
    if (!for_write)
        wq_wait(out);
}

static int is_archive(const char *path)
{
    size_t n = strlen(path);
    return strstr(path, "/assets/") && n > 3 && path[n - 3] == '.' && (path[n - 2] | 0x20) == 'd' &&
           (path[n - 1] | 0x20) == 'z';
}

/* mkdir -p for the parent of a ram:// file about to be written. */
static void make_parents(const char *path)
{
    char tmp[512], *p;
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0777);
            *p = '/';
        }
    }
}

/* --- open/close -------------------------------------------------------- */

static sf_file *sf_s3eFileOpen_(const char *name, const char *mode);
static sf_file *open_raw(const char *name, const char *mode);
static int32_t sf_s3eFileClose(sf_file *f);
static int32_t sf_s3eFileGetSize(sf_file *f);
static void *load(sf_file *f, uint32_t *size);

/* The rotating transition in ui/gag.tga has a transparent star cutout,
 * but some data packs bake its outer glow onto opaque black. Work on the
 * private file buffer before the game converts or premultiplies pixels.
 * Keep packet sizes, the original orientation, ID field and footer. */
static int sc_star_tga(uint8_t *data, size_t size)
{
    if (size < 18 || data[1] || (data[2] != 2 && data[2] != 10) ||
        data[16] != 32 || (data[17] & 0xcf) != 8) return 0;
    unsigned w = data[12] | (data[13] << 8), h = data[14] | (data[15] << 8);
    if (w != h || w < 16 || w > 4096) return 0;
    unsigned total = w * h;
    unsigned sample[] = { 0, w - 1, (h / 2) * w + w / 2, total - w, total - 1 };

    /* Validate the entire packet stream and the four corners plus centre
     * before writing. With uncompressed TGA this first pass is O(1). */
    for (int apply = 0; apply <= 1; ++apply) {
        size_t at = 18u + data[0];
        unsigned next = 0;
        for (unsigned pos = 0; pos < total; ) {
            if (at >= size) return 0;
            unsigned n = total, repeat = 0;
            if (data[2] == 10) {
                unsigned header = data[at++];
                n = (header & 127) + 1;
                repeat = header & 128;
            }
            unsigned stored = repeat ? 1 : n;
            if (n > total - pos || stored > (size - at) / 4) return 0;
            uint8_t *p = data + at;
            if (!apply) {
                while (next < 5 && sample[next] < pos + n) {
                    const uint8_t *s = p + (repeat ? 0 : (sample[next] - pos) * 4);
                    if (next == 2) {
                        if (s[3] > 8) return 0;
                    } else if (s[0] > 4 || s[1] > 4 || s[2] > 4 || s[3] != 255) {
                        return 0;
                    }
                    ++next;
                }
            } else {
                for (unsigned i = 0; i < stored; ++i, p += 4) {
                    if (p[3] != 255) continue;
                    if (p[0] <= 4 && p[1] <= 4 && p[2] <= 4) {
                        p[3] = 0;
                    } else if (!p[0] && p[1] == p[2] && p[1] < 192) {
                        /* Only the yellow outer glow is baked on black.
                         * Restore straight BGRA while keeping RGB * alpha
                         * constant. Mixed colours belong to the outline. */
                        p[3] = (p[1] * 255 + 96) / 192;
                        p[1] = p[2] = 192;
                    }
                }
            }
            at += stored * 4;
            pos += n;
        }
    }
    return 1;
}

static sf_file *sc_open_star(const char *name)
{
    /* The game opens the same packed transition several times in a row.
     * Keep just one immutable copy for this process. Each reader still
     * gets its own cursor. Loose files always follow the normal read path. */
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static const sf_userfs *owner;
    static const uint8_t *cached;
    static uint32_t cached_size;
    static char key[128];
    const char *base = name;
    for (const char *p = name; *p; ++p)
        if (*p == '/' || *p == '\\' || *p == ':') base = p + 1;
    if (strcasecmp(base, "gag.tga")) return NULL;

    sf_file *f = calloc(1, sizeof(*f));
    if (!f) return NULL;
    sf_file *raw = open_raw(name, "rb");
    if (!raw) { free(f); return NULL; }
    f->kind = 3;
    const sf_userfs *pack = raw->kind == 2 ? raw->ufs : NULL;
    if (pack) {
        int32_t size = sf_s3eFileGetSize(raw);
        pthread_mutex_lock(&lock);
        if (cached && pack == owner && size > 0 && (uint32_t)size == cached_size &&
            !strcmp(key, name)) {
            f->mem = cached;
            f->mem_size = cached_size;
        }
        pthread_mutex_unlock(&lock);
        if (f->mem) {
            sf_s3eFileClose(raw);
            return f;
        }
    }
    uint8_t *bytes = load(raw, &f->mem_size);
    if (!bytes) {
        free(f);
        return NULL;
    }
    int fixed = sc_star_tga(bytes, f->mem_size);
    LOGI("SC_STAR: %s %s (%u bytes)", fixed ? "fixed" : "unchanged", name, (unsigned)f->mem_size);
    f->mem = bytes;
    f->mem_owned = 1;
    if (fixed && pack && f->mem_size <= 2u * 1024 * 1024 && strlen(name) < sizeof(key)) {
        pthread_mutex_lock(&lock);
        if (!cached) {
            owner = pack;
            memcpy(key, name, strlen(name) + 1);
            cached_size = f->mem_size;
            cached = bytes;
            f->mem_owned = 0;
        }
        pthread_mutex_unlock(&lock);
    }
    return f;
}

static sf_file *sf_s3eFileOpen(const char *name, const char *mode)
{
    uint64_t t0 = sf_plat_time_us();
    sf_file *f = name && mode && !is_writable_mode(mode) ? sc_open_star(name) : NULL;
    if (!f) f = sf_s3eFileOpen_(name, mode);
    /* Creating and truncating files is what is slow on the memory card,
     * so opens for writing are counted with the writes. */
    sf_prof_add(is_writable_mode(mode) ? SF_PROF_WRITE : SF_PROF_FOPEN, sf_plat_time_us() - t0, 0);
    return f;
}

/* Quest scripts are read edited (quests.c); everything else as is. */
static sf_file *sf_s3eFileOpen_(const char *name, const char *mode)
{
    if (name && mode && !is_writable_mode(mode)) {
        int id = sc_control_file(name);
        if (id >= 0) {
            static const uint8_t blank[22] = {
                0,0,2, 0,0,0,0,0, 0,0,0,0, 1,0,1,0, 32,0x08, 0,0,0,0
            };
            int automatic = sc_get_auto_controls();
            if (automatic || sc_get_hide_arrows()) {
                sf_file *f = calloc(1, sizeof(*f));
                if (!f) return open_raw(name, mode);
                f->kind = 3;
                if (!automatic) {
                    f->mem = blank;
                    f->mem_size = sizeof(blank);
                    return f;
                }
                /* open_raw also resolves packed assets. Reuse the bytes for
                 * the actual open so there is no second archive decode. */
                f->mem = sf_file_load_raw(name, &f->mem_size);
                if (f->mem) {
                    f->mem_owned = 1;
                    sc_control_image(id, f->mem, f->mem_size);
                    return f;
                }
                free(f);
            }
        }
    }
    if (name && mode && !is_writable_mode(mode) && sf_quests_wants(name)) {
        uint32_t size = 0;
        void *data = sf_quests_load(name, &size);
        sf_file *f;
        if (data && (f = calloc(1, sizeof(*f)))) {
            f->kind = 3;
            f->mem = data;
            f->mem_size = size;
            f->mem_owned = 1;
            return f;
        }
        free(data);
    }
    return open_raw(name, mode);
}

/* Make existence and size probes agree with the path spellings used
 * for real opens. The caller holds the recursive user filesystem lock. */
static void *sc_pack_open(const sf_userfs *fs, const char *name)
{
    void *h = fs->open(name, "rb");
    if (!h && name && name[0]) {
        const char *noslash = (name[0] == '/' || name[0] == '\\') ? name + 1 : NULL;
        const char *base = strrchr(name, '/');
        const char *base2 = strrchr(name, '\\');
        if (base2 && (!base || base2 > base)) base = base2;
        base = base ? base + 1 : NULL;

        if (noslash)
            h = fs->open(noslash, "rb");
        if (!h && strchr(name, '/')) {
            char bs[256];
            size_t k;
            for (k = 0; k < sizeof(bs) - 1 && name[k]; k++)
                bs[k] = (name[k] == '/') ? '\\' : name[k];
            bs[k] = '\0';
            h = fs->open(bs, "rb");
            if (!h && bs[0] == '\\')
                h = fs->open(bs + 1, "rb");
        }
        if (!h && base && base[0]) {
            char sb[256];
            snprintf(sb, sizeof(sb), "/%s", base);
            h = fs->open(sb, "rb");
            if (!h)
                h = fs->open(base, "rb");
        }
    }
    return h;
}

static int sc_pack_asset(const char *name)
{
    const char *ext = strrchr(name, '.');
    return ext && (!strcasecmp(ext, ".tga") || !strcasecmp(ext, ".jpg") ||
                   !strcasecmp(ext, ".pvr") || !strcasecmp(ext, ".ogg"));
}

static sf_file *open_raw(const char *name, const char *mode)
{
    char path[512];
    sf_file *f;
    int i;

    if (!name || !mode) {
        s_err = S3E_FILE_ERR_PARAM;
        return NULL;
    }
    if (!is_writable_mode(mode)) {
        uint32_t size;
        const uint8_t *data = sf_ui_asset(name, &size);
        if (data) {
            f = calloc(1, sizeof(*f));
            if (!f) return NULL;
            f->kind = 3;
            f->mem = data;
            f->mem_size = size;
            return f;
        }
    }
    /* User filesystems first, read-only opens only (Derbh is read-only).
     * They get the mode as "rb": Derbh accepts exactly "r" or "rb"
     * (0x4a753158), and cocos2d's plist parser opens with "rt" (its
     * CCSAXParser::parse, 0x4a05da7c). Passed as is, every .plist inside a
     * content pack fell through to the disk and was missing: the zone 2+
     * arenas found none of their atlas frames and drew each piece with
     * the whole atlas. Marmalade hands user filesystems a plain mode too. */
    if (!is_writable_mode(mode)) {
        uint64_t t0 = sf_plat_time_us();
        for (i = s_nuserfs - 1; i >= 0; i--) {
            void *h;
            ufs_lock();
            h = sc_pack_open(&s_userfs[i], name);
            ufs_unlock();
            if (h) {
                sf_prof_add(SF_PROF_OPEN_PACKS, sf_plat_time_us() - t0, 0);
                f = calloc(1, sizeof(*f));
                if (!f) {
                    ufs_lock();
                    s_userfs[i].close(h);
                    ufs_unlock();
                    return NULL;
                }
                f->kind = 2;
                f->ufs = &s_userfs[i];
                f->uh = h;
                LOGV("s3eFileOpen(%s) -> userfs %d", name, i);
                return f;
            }
        }
        sf_prof_add(SF_PROF_OPEN_PACKS, sf_plat_time_us() - t0, 0);
    }

    if (!is_writable_mode(mode))
        sf_hud_file_opened(name);
    resolve(name, path, sizeof(path), is_writable_mode(mode));
    if (is_writable_mode(mode) && !strchr(mode, '+') && !strchr(mode, 'r')) {
        f = calloc(1, sizeof(*f));
        if (f && (f->wpath = strdup(path))) {
            f->kind = 5;
            f->append = strchr(mode, 'a') != NULL;
            f->base = -1;
            LOGV("s3eFileOpen(%s, %s) -> %s (deferred)", name, mode, path);
            return f;
        }
        free(f);
    }
    if (is_writable_mode(mode)) {
        wq_wait(path);   /* read-write: the disk copy must be current */
        make_parents(path);
    }
    {
        char m[8];
        uint64_t t0 = sf_plat_time_us();
        snprintf(m, sizeof(m), "%s%s", mode, strchr(mode, 'b') ? "" : "b");
        FILE *fp = fopen(path, m);
        if (!is_writable_mode(mode))
            sf_prof_add(SF_PROF_OPEN_DISK, sf_plat_time_us() - t0, 0);
        if (!fp) {
            s_err = S3E_FILE_ERR_NOT_FOUND;
            LOGV("s3eFileOpen(%s, %s) -> not found (%s)", name, mode, path);
            return NULL;
        }
        f = calloc(1, sizeof(*f));
        if (!f) { fclose(fp); return NULL; }
        f->fp = fp;
        if (is_writable_mode(mode)) {
            /* newlib's default buffer is tiny and the game writes its saves
             * a few bytes at a time: one I/O call per piece otherwise. */
            setvbuf(fp, NULL, _IOFBF, 64 * 1024);
            f->kind = 1;
            f->writing = 1;
        } else {
            setvbuf(fp, NULL, _IONBF, 0);
            f->kind = 4;
            f->rb = malloc(RBUF_SIZE);
            fseek(fp, 0, SEEK_END);
            f->size = ftell(fp);
            fseek(fp, 0, SEEK_SET);
            sc_pack_begin(f, path);
            if (!f->page_count && f->size > 0 && f->size <= ARCHIVE_WHOLE_MAX && is_archive(path))
                f->archive = strdup(name);
        }
    }
    LOGV("s3eFileOpen(%s, %s) -> %s", name, mode, path);
    return f;
}

static sf_file *sf_s3eFileOpenFromMemory(void *buf, uint32_t size)
{
    sf_file *f;
    if (!buf) {
        s_err = S3E_FILE_ERR_PARAM;
        return NULL;
    }
    f = calloc(1, sizeof(*f));
    f->kind = 3;
    f->mem = buf;
    f->mem_size = size;
    return f;
}

static int32_t sf_s3eFileClose(sf_file *f)
{
    if (!f) {
        s_err = S3E_FILE_ERR_PARAM;
        return S3E_RESULT_ERROR;
    }
    if (f->kind == 5) {
        wq_push(f->append ? JOB_APPEND : JOB_WRITE, f->wpath, f->wb, f->wb_len);
        free(f->wpath);
    } else if (f->kind == 1 && f->writing) {
        uint64_t t0 = sf_plat_time_us();
        fclose(f->fp);
        sf_prof_add(SF_PROF_WRITE, sf_plat_time_us() - t0, 0);
    } else if (f->kind == 1 || f->kind == 4) {
        fclose(f->fp);
        sc_pack_end(f);
        free(f->rb);
        free(f->whole);
        free(f->archive);
    } else if (f->kind == 2) {
        ufs_lock();
        f->ufs->close(f->uh);
        ufs_unlock();
    } else if (f->kind == 3 && f->mem_owned) {
        free((void *)f->mem);
    }
    free(f);
    return S3E_RESULT_SUCCESS;
}

/* --- io ---------------------------------------------------------------- */

/* Read the whole of a small archive into memory. On any failure the file
 * stays on the disk, read as before. */
static void hold_whole(sf_file *f)
{
    uint8_t *buf = malloc((size_t)f->size);
    uint64_t t0 = sf_plat_time_us();
    int64_t at = 0;

    if (buf && fseek(f->fp, 0, SEEK_SET) == 0) {
        while (at < f->size) {
            size_t want = f->size - at > 1024 * 1024 ? 1024 * 1024 : (size_t)(f->size - at);
            size_t got = fread(buf + at, 1, want, f->fp);
            if (!got)
                break;
            at += (int64_t)got;
        }
    }
    f->fpos = -1;   /* the stream moved: the next disk read seeks */
    sf_prof_add(SF_PROF_FREAD, sf_plat_time_us() - t0, (uint32_t)at);
    if (!buf || at != f->size) {
        LOGW("file: could not hold %s in memory (%lld of %lld bytes)", f->archive, (long long)at,
             (long long)f->size);
        free(buf);
        free(f->archive);
        f->archive = NULL;
        return;
    }
    f->whole = buf;
    LOGI("file: %s held in memory (%lld KB, after %llu KB read in windows)", f->archive,
         (long long)(f->size / 1024), (unsigned long long)(f->disk_bytes / 1024));
}

/* Read len bytes at f->pos through the buffer; returns bytes read. Only
 * real disk reads are timed (prof "fread"): timing every call cost more
 * than the calls themselves. */
static uint32_t buffered_read(sf_file *f, uint8_t *dst, uint32_t len)
{
    uint32_t done = 0;
    if (f->archive && !f->whole && f->disk_bytes >= ARCHIVE_WHOLE_AFTER)
        hold_whole(f);
    while (done < len && f->pos < f->size) {
        if (f->page_count) {
            uint32_t got = sc_pack_read(f, dst + done, len - done);
            if (got) {
                done += got;
                f->pos += got;
                continue;
            }
        }
        if (f->whole) {
            uint32_t n = len - done;
            if ((int64_t)n > f->size - f->pos)
                n = (uint32_t)(f->size - f->pos);
            memcpy(dst + done, f->whole + f->pos, n);
            done += n;
            f->pos += n;
            continue;
        }
        if (f->pos >= f->rb_off && f->pos < f->rb_off + f->rb_len) {
            uint32_t at = (uint32_t)(f->pos - f->rb_off), n = f->rb_len - at;
            if (n > len - done)
                n = len - done;
            memcpy(dst + done, f->rb + at, n);
            done += n;
            f->pos += n;
            continue;
        }
        {
            /* Large reads go straight to the destination. */
            int direct = len - done >= RBUF_SIZE || !f->rb;
            uint8_t *into = direct ? dst + done : f->rb;
            uint32_t want = direct ? len - done : RBUF_SIZE;
            uint64_t t0 = sf_plat_time_us();
            size_t got;
            if (f->fpos != f->pos && fseek(f->fp, (long)f->pos, SEEK_SET) != 0)
                break;
            got = fread(into, 1, want, f->fp);
            f->fpos = f->pos + (int64_t)got;
            f->disk_bytes += got;
            sf_prof_add(SF_PROF_FREAD, sf_plat_time_us() - t0, (uint32_t)got);
            if (!got)
                break;
            if (direct) {
                done += (uint32_t)got;
                f->pos += (int64_t)got;
            } else {
                f->rb_off = f->pos;
                f->rb_len = (uint32_t)got;
            }
        }
    }
    return done;
}

static uint32_t sf_s3eFileRead(void *buf, uint32_t size, uint32_t count, sf_file *f)
{
    uint32_t n;
    if (!f || !buf || !size || !count || count > UINT32_MAX / size)
        return 0;
    switch (f->kind) {
    case 1:
        n = (uint32_t)fread(buf, size, count, f->fp);
        f->eof = n < count;
        return n;
    case 4: {
        int64_t start = f->pos;
        uint32_t got = buffered_read(f, buf, size * count);
        /* fread semantics: whole items only, a partial one is not consumed. */
        n = got / size;
        f->pos = start + (int64_t)n * size;
        f->eof = n < count;
        return n;
    }
    case 2:
        ufs_lock();
        n = f->ufs->read(buf, size, count, f->uh);
        ufs_unlock();
        return n;
    default: {
        uint32_t avail = (f->mem_size - f->mem_pos) / size;
        n = count < avail ? count : avail;
        memcpy(buf, f->mem + f->mem_pos, n * size);
        f->mem_pos += n * size;
        f->eof = n < count;
        return n;
    }
    }
}

static uint32_t deferred_write(sf_file *f, const void *buf, uint32_t size, uint32_t count)
{
    uint32_t len = size * count, at = f->append ? f->wb_len : f->wb_pos;
    if (!size || count > UINT32_MAX / size || at > UINT32_MAX - len)
        return 0;
    if (at + len > f->wb_cap) {
        uint32_t cap = f->wb_cap ? f->wb_cap : 16 * 1024;
        uint8_t *nb;
        while (cap < at + len)
            cap *= 2;
        if (!(nb = realloc(f->wb, cap)))
            return 0;
        f->wb = nb;
        f->wb_cap = cap;
    }
    if (at > f->wb_len)
        memset(f->wb + f->wb_len, 0, at - f->wb_len);   /* seeked past the end */
    memcpy(f->wb + at, buf, len);
    at += len;
    if (at > f->wb_len)
        f->wb_len = at;
    if (!f->append)
        f->wb_pos = at;
    return count;
}

/* Size of an append file's disk copy before this open, once all queued
 * writes to it have landed. */
static int64_t append_base(sf_file *f)
{
    struct stat st;
    if (f->base < 0) {
        wq_wait(f->wpath);
        f->base = stat(f->wpath, &st) == 0 ? (int64_t)st.st_size : 0;
    }
    return f->base;
}

static uint32_t sf_s3eFileWrite(const void *buf, uint32_t size, uint32_t count, sf_file *f)
{
    uint64_t t0;
    uint32_t n;
    if (f && f->kind == 5 && buf)
        return deferred_write(f, buf, size, count);
    if (!f || f->kind != 1)
        return 0;
    t0 = sf_plat_time_us();
    n = (uint32_t)fwrite(buf, size, count, f->fp);
    sf_prof_add(SF_PROF_WRITE, sf_plat_time_us() - t0, n * size);
    return n;
}

static int32_t sf_s3eFileSeek(sf_file *f, int32_t off, int32_t origin)
{
    int whence = origin == 1 ? SEEK_CUR : origin == 2 ? SEEK_END : SEEK_SET;
    if (!f)
        return S3E_RESULT_ERROR;
    f->eof = 0;
    switch (f->kind) {
    case 1:
        return fseek(f->fp, off, whence) == 0 ? S3E_RESULT_SUCCESS : S3E_RESULT_ERROR;
    case 5: {
        /* Appends always go to the end, as with stdio. */
        int64_t pos = whence == SEEK_SET ? off : whence == SEEK_CUR ? (int64_t)f->wb_pos + off
                                                                    : (int64_t)f->wb_len + off;
        if (pos < 0 || pos > UINT32_MAX)
            return S3E_RESULT_ERROR;
        f->wb_pos = (uint32_t)pos;
        return S3E_RESULT_SUCCESS;
    }
    case 4: {
        int64_t pos = whence == SEEK_SET ? off : whence == SEEK_CUR ? f->pos + off : f->size + off;
        if (pos < 0)
            return S3E_RESULT_ERROR;
        f->pos = pos;
        return S3E_RESULT_SUCCESS;
    }
    case 2: {
        int32_t r;
        ufs_lock();
        r = f->ufs->seek(f->uh, off, origin);
        ufs_unlock();
        return r;
    }
    default: {
        int64_t pos = whence == SEEK_SET ? off : whence == SEEK_CUR ? (int64_t)f->mem_pos + off
                                                                    : (int64_t)f->mem_size + off;
        if (pos < 0 || pos > f->mem_size)
            return S3E_RESULT_ERROR;
        f->mem_pos = (uint32_t)pos;
        return S3E_RESULT_SUCCESS;
    }
    }
}

static int32_t sf_s3eFileTell(sf_file *f)
{
    if (!f)
        return -1;
    switch (f->kind) {
    case 1: return (int32_t)ftell(f->fp);
    case 4: return (int32_t)f->pos;
    case 5: return (int32_t)(f->append ? append_base(f) + f->wb_len : f->wb_pos);
    case 2: {
        int32_t r;
        ufs_lock();
        r = f->ufs->tell(f->uh);
        ufs_unlock();
        return r;
    }
    default: return (int32_t)f->mem_pos;
    }
}

static int32_t sf_s3eFileGetSize(sf_file *f)
{
    int32_t cur, size;
    if (!f)
        return -1;
    if (f->kind == 3)
        return (int32_t)f->mem_size;
    if (f->kind == 4)
        return (int32_t)f->size;
    if (f->kind == 5)
        return (int32_t)((f->append ? append_base(f) : 0) + f->wb_len);
    ufs_lock();   /* one atomic query, for the user filesystems' sake */
    cur = sf_s3eFileTell(f);
    sf_s3eFileSeek(f, 0, 2);
    size = sf_s3eFileTell(f);
    sf_s3eFileSeek(f, cur, 0);
    ufs_unlock();
    return size;
}

static int32_t sf_s3eFileEOF(sf_file *f)
{
    if (!f)
        return 1;
    if (f->kind == 2) {
        int32_t r;
        ufs_lock();
        r = f->ufs->eof(f->uh);
        ufs_unlock();
        return r;
    }
    if (f->kind == 1)
        return f->eof || feof(f->fp);
    if (f->kind == 4)
        return f->eof || f->pos >= f->size;
    if (f->kind == 5)
        return f->wb_pos >= f->wb_len;
    return f->mem_pos >= f->mem_size;
}

static int32_t sf_s3eFileGetChar(sf_file *f)
{
    uint8_t c;
    return sf_s3eFileRead(&c, 1, 1, f) == 1 ? c : -1;
}

static char *sf_s3eFileReadString(char *buf, uint32_t max, sf_file *f)
{
    uint32_t i = 0;
    int c = -1;
    if (!buf || !max || !f)
        return NULL;
    while (i + 1 < max && (c = sf_s3eFileGetChar(f)) >= 0) {
        buf[i++] = (char)c;
        if (c == '\n')
            break;
    }
    buf[i] = 0;
    return i ? buf : NULL;
}

/* --- names ------------------------------------------------------------- */

static int32_t sf_s3eFileCheckExists(const char *name)
{
    char path[512];
    struct stat st;
    sf_file *f;

    uint32_t size;

    if (!name)
        return 0;
    if (sf_ui_asset(name, &size))
        return 1;
    /* Packed textures and audio are looked up before ram/ and rom/.
     * A metadata check must not decode the star or the HUD buttons. */
    int asset = s_nuserfs && sc_pack_asset(name);
    if (asset) {
        for (int i = s_nuserfs - 1; i >= 0; --i) {
            ufs_lock();
            void *h = sc_pack_open(&s_userfs[i], name);
            if (h) {
                s_userfs[i].close(h);
                ufs_unlock();
                return 1;
            }
            ufs_unlock();
        }
    }
    resolve(name, path, sizeof(path), 0);
    if (stat(path, &st) == 0)
        return 1;
    f = !asset && s_nuserfs ? sf_s3eFileOpen(name, "rb") : NULL;
    if (f) {
        sf_s3eFileClose(f);
        return 1;
    }
    return 0;
}

/* s3eFileGetFileInt(path, prop): from libs3e_android.so --
 * 0 is-directory, 1 is-file, 2 writable, 3 user-dir?, 4 size,
 * 5 last-modified (ms), 6/8 user-fs queries. Returns int64. */
static int64_t sf_s3eFileGetFileInt(const char *name, int32_t prop)
{
    char path[512];
    struct stat st;
    uint32_t size;

    if (!name)
        return -1;
    if (sf_ui_asset(name, &size))
        return prop == 1 ? 1 : prop == 4 ? (int64_t)size : prop == 5 ? 0 : prop <= 3 ? 0 : -1;
    if (prop == 4 && sf_quests_wants(name)) {
        sf_file *f = sf_s3eFileOpen_(name, "rb");
        if (f) {
            int64_t r = sf_s3eFileGetSize(f);
            sf_s3eFileClose(f);
            return r;
        }
    }
    /* A file inside a content pack exists only in the user filesystems
     * (Derbh), which answer first, as they do for opens. Without this
     * the game sized every pack file at nothing: the zone 2+ arenas read
     * their .plist atlases as empty, found none of their frames and drew
     * each piece with its whole atlas. */
    if (prop == 0 || prop == 1 || prop == 2 || prop == 4) {
        int i;
        for (i = s_nuserfs - 1; i >= 0; i--) {
            void *h;
            ufs_lock();
            h = sc_pack_asset(name) ? sc_pack_open(&s_userfs[i], name)
                                    : s_userfs[i].open(name, "rb");
            if (h) {
                int64_t r = 0;
                if (prop == 1)
                    r = 1;
                else if (prop == 4) {
                    s_userfs[i].seek(h, 0, 2);
                    r = s_userfs[i].tell(h);
                }
                s_userfs[i].close(h);
                ufs_unlock();
                return r;
            }
            ufs_unlock();
        }
    }
    resolve(name, path, sizeof(path), 0);
    if (stat(path, &st) != 0) {
        if (prop == 0 || prop == 1 || prop == 2)
            return 0;
        return -1;
    }
    switch (prop) {
    case 0: return S_ISDIR(st.st_mode) ? 1 : 0;
    case 1: return S_ISREG(st.st_mode) ? 1 : 0;
    case 2: return strncmp(name, "rom:", 4) != 0;
    case 3: return 0;
    case 4: return (int64_t)st.st_size;
    case 5: return (int64_t)st.st_mtime * 1000;
    default:
        LOGW("s3eFileGetFileInt(%s, %d) unknown", name, (int)prop);
        return -1;
    }
}

static int32_t sf_s3eFileGetError(void) { return s_err; }

/* Queued like a write; only whether there is anything to delete is
 * answered now. */
static int32_t sf_s3eFileDelete(const char *name)
{
    char path[512];
    struct stat st;
    resolve(name, path, sizeof(path), 1);
    LOGV("s3eFileDelete(%s) -> %s", name, path);
    if (!wq_pending(path) && stat(path, &st) != 0)
        return S3E_RESULT_ERROR;
    wq_push(JOB_DELETE, path, NULL, 0);
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eFileRename(const char *from, const char *to)
{
    char a[512], b[512];
    resolve(from, a, sizeof(a), 0);
    resolve(to, b, sizeof(b), 1);
    wq_wait(b);
    remove(b);
    return rename(a, b) == 0 ? S3E_RESULT_SUCCESS : S3E_RESULT_ERROR;
}

static int32_t sf_s3eFileMakeDirectory(const char *name)
{
    char path[512];
    resolve(name, path, sizeof(path), 1);
    wq_push(JOB_MKDIR, path, NULL, 0);
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eFileAddUserFileSys(const sf_userfs *fs)
{
    if (!fs || s_nuserfs >= MAX_USERFS) {
        s_err = fs ? S3E_FILE_ERR_TOO_MANY : S3E_FILE_ERR_PARAM;
        return S3E_RESULT_ERROR;
    }
    s_userfs[s_nuserfs++] = *fs;
    LOGI("s3eFileAddUserFileSys #%d (open=%p)", s_nuserfs, (void *)fs->open);
    return S3E_RESULT_SUCCESS;
}

/* --- directory listing ------------------------------------------------- */

typedef struct sf_list {
    char *names;      /* NUL-separated, double-NUL terminated */
    char *next;
} sf_list;

static sf_list *sf_s3eFileListDirectory(const char *name)
{
    char path[512];
    DIR *d;
    struct dirent *e;
    size_t cap = 4096, len = 0;
    sf_list *l;

    resolve(name && *name ? name : ".", path, sizeof(path), 0);
    d = opendir(path);
    if (!d) {
        s_err = S3E_FILE_ERR_NOT_FOUND;
        return NULL;
    }
    l = calloc(1, sizeof(*l));
    l->names = malloc(cap);
    while ((e = readdir(d))) {
        size_t n = strlen(e->d_name) + 1;
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
            continue;
        if (len + n + 1 > cap)
            l->names = realloc(l->names, cap *= 2);
        memcpy(l->names + len, e->d_name, n);
        len += n;
    }
    closedir(d);
    l->names[len] = 0;
    l->next = l->names;
    return l;
}

static int32_t sf_s3eFileListNext(sf_list *l, char *out)
{
    if (!l || !out || !*l->next)
        return S3E_RESULT_ERROR;
    strcpy(out, l->next);
    l->next += strlen(l->next) + 1;
    return S3E_RESULT_SUCCESS;
}

static int32_t sf_s3eFileListClose(sf_list *l)
{
    if (l) {
        free(l->names);
        free(l);
    }
    return S3E_RESULT_SUCCESS;
}

/* --- whole-file MD5 ----------------------------------------------------- */

/* The game MD5s some files whole on every boot (hashes.c): files.dz twice
 * and animations.dz, 18.5 MB of reads, always the same answer. Digests of
 * read-only game files (not ram://, not edited by quests.c, not inside a
 * pack) are kept in <data>/md5cache.txt with the file's size and mtime,
 * and recomputed when either changes. Saves are always hashed afresh: one
 * rewritten within a second at the same size would keep its old digest. */
#define MD5_CACHE_MIN (256 * 1024)   /* smaller files are not worth a line */
#define MD5_CACHE_MAX 32

static struct { char path[256]; int64_t size, mtime; char hex[33]; } s_md5c[MD5_CACHE_MAX];
static int s_md5c_n = -1;
static pthread_mutex_t s_md5c_lock = PTHREAD_MUTEX_INITIALIZER;

static void md5c_file(char *out, size_t n)
{
    snprintf(out, n, "%s/md5cache.txt", sf_data_dir);
}

static void md5c_load(void)
{
    char path[512], line[400];
    FILE *fp;

    s_md5c_n = 0;
    md5c_file(path, sizeof(path));
    if (!(fp = fopen(path, "r")))
        return;
    while (s_md5c_n < MD5_CACHE_MAX && fgets(line, sizeof(line), fp)) {
        long long size, mtime;
        char hex[33], p[256];
        if (sscanf(line, "%lld %lld %32[0-9a-f] %255[^\n]", &size, &mtime, hex, p) == 4 && strlen(hex) == 32) {
            snprintf(s_md5c[s_md5c_n].path, sizeof(s_md5c[0].path), "%s", p);
            s_md5c[s_md5c_n].size = size;
            s_md5c[s_md5c_n].mtime = mtime;
            memcpy(s_md5c[s_md5c_n].hex, hex, 33);
            s_md5c_n++;
        }
    }
    fclose(fp);
}

static void md5c_save(void)
{
    char path[512];
    FILE *fp;
    int i;

    md5c_file(path, sizeof(path));
    if (!(fp = fopen(path, "w")))
        return;
    for (i = 0; i < s_md5c_n; i++)
        fprintf(fp, "%lld %lld %s %s\n", (long long)s_md5c[i].size, (long long)s_md5c[i].mtime, s_md5c[i].hex,
                s_md5c[i].path);
    fclose(fp);
}

/* The disk file a read-only open of name would read, if it is a game file
 * that can be cached; 0 otherwise. */
static int md5c_key(const char *name, sf_file *f, char *path, size_t n, struct stat *st)
{
    char ram[300];
    if (f->kind != 4 || sf_quests_wants(name))
        return 0;
    resolve(name, path, n, 0);
    snprintf(ram, sizeof(ram), "%s/ram/", sf_data_dir);
    if (!strncmp(path, ram, strlen(ram)) || strlen(path) >= sizeof(s_md5c[0].path))
        return 0;
    return stat(path, st) == 0 && st->st_size >= MD5_CACHE_MIN && (int64_t)st->st_size == f->size;
}

/* Lowercase hex MD5 of everything a read-only open of name reads, as the
 * game computes it. Returns 0, or -1 if the file does not open. */
int sf_file_md5(const char *name, char out[33])
{
    char path[512];
    struct stat st;
    sf_file *f = sf_s3eFileOpen(name, "rb");
    int cache, i;
    md5_ctx c;
    uint8_t *buf;
    uint32_t got;

    if (!f)
        return -1;
    cache = md5c_key(name, f, path, sizeof(path), &st);
    if (cache) {
        pthread_mutex_lock(&s_md5c_lock);
        if (s_md5c_n < 0)
            md5c_load();
        for (i = 0; i < s_md5c_n; i++)
            if (!strcmp(s_md5c[i].path, path) && s_md5c[i].size == (int64_t)st.st_size &&
                s_md5c[i].mtime == (int64_t)st.st_mtime) {
                memcpy(out, s_md5c[i].hex, 33);
                pthread_mutex_unlock(&s_md5c_lock);
                sf_s3eFileClose(f);
                return 0;
            }
        pthread_mutex_unlock(&s_md5c_lock);
    }
    md5_init(&c);
    if ((buf = malloc(64 * 1024))) {
        while ((got = sf_s3eFileRead(buf, 1, 64 * 1024, f)) > 0)
            md5_update(&c, buf, got);
        free(buf);
    } else {
        uint8_t b[1024];
        while ((got = sf_s3eFileRead(b, 1, sizeof(b), f)) > 0)
            md5_update(&c, b, got);
    }
    md5_hex(&c, out);
    sf_s3eFileClose(f);
    if (cache) {
        pthread_mutex_lock(&s_md5c_lock);
        for (i = 0; i < s_md5c_n && strcmp(s_md5c[i].path, path); i++)
            ;
        if (i == s_md5c_n && s_md5c_n < MD5_CACHE_MAX)
            s_md5c_n++;
        if (i < s_md5c_n) {
            memcpy(s_md5c[i].path, path, strlen(path) + 1);   /* fits: md5c_key checked */
            s_md5c[i].size = (int64_t)st.st_size;
            s_md5c[i].mtime = (int64_t)st.st_mtime;
            memcpy(s_md5c[i].hex, out, 33);
            md5c_save();
        }
        pthread_mutex_unlock(&s_md5c_lock);
        LOGI("file: MD5 of %s cached (%s)", name, out);
    }
    return 0;
}

/* Read a whole game file (any drive or user filesystem) into a malloc'd
 * buffer, for shims that take a file name, like s3eAudioPlay. */
void *sf_file_load(const char *name, uint32_t *size)
{
    return load(sf_s3eFileOpen(name, "rt"), size);   /* as CCSAXParser opens */
}

/* The same, bypassing quests.c's edits. */
void *sf_file_load_raw(const char *name, uint32_t *size)
{
    return load(open_raw(name, "rb"), size);
}

static void *load(sf_file *f, uint32_t *size)
{
    int32_t n;
    void *buf = NULL;

    if (!f)
        return NULL;
    n = sf_s3eFileGetSize(f);
    if (n > 0 && (buf = malloc((size_t)n)) != NULL &&
        sf_s3eFileRead(buf, 1, (uint32_t)n, f) != (uint32_t)n) {
        free(buf);
        buf = NULL;
    }
    sf_s3eFileClose(f);
    if (buf && size)
        *size = (uint32_t)n;
    return buf;
}

/* Harness self-test (SF_FILE_TEST=<path>, see ui.c): the sequence
 * cocos2d's getFileData uses (0x4a05e650): open, size, one whole read. */
void sf_file_selftest(const char *name)
{
    sf_file *f = sf_s3eFileOpen(name, "rt");   /* as CCSAXParser opens */
    int32_t size, got;
    uint8_t *buf;
    if (!f) {
        LOGI("selftest %s: open failed", name);
        return;
    }
    size = sf_s3eFileGetSize(f);
    buf = calloc(1, size > 0 ? (size_t)size + 1 : 1);
    got = buf && size > 0 ? (int32_t)sf_s3eFileRead(buf, (uint32_t)size, 1, f) : -1;
    LOGI("selftest %s: kind %d, size %d, read(size, 1) = %d, tell %d, eof %d", name, f->kind, (int)size,
         (int)got, (int)sf_s3eFileTell(f), (int)sf_s3eFileEOF(f));
    if (buf && size > 0) {
        uint32_t n = 0;
        sf_s3eFileSeek(f, 0, 0);
        memset(buf, 0, (size_t)size);
        n = sf_s3eFileRead(buf, 1, (uint32_t)size, f);
        LOGI("selftest %s: read(1, size) = %u bytes, tail \"%s\"", name, (unsigned)n,
             n > 20 ? (char *)buf + n - 20 : (char *)buf);
    }
    free(buf);
    sf_s3eFileClose(f);
}

const sf_export sf_exports_file[] = {
    { "s3eFileOpen", (void *)sf_s3eFileOpen },
    { "s3eFileOpenFromMemory", (void *)sf_s3eFileOpenFromMemory },
    { "s3eFileClose", (void *)sf_s3eFileClose },
    { "s3eFileRead", (void *)sf_s3eFileRead },
    { "s3eFileWrite", (void *)sf_s3eFileWrite },
    { "s3eFileSeek", (void *)sf_s3eFileSeek },
    { "s3eFileTell", (void *)sf_s3eFileTell },
    { "s3eFileGetSize", (void *)sf_s3eFileGetSize },
    { "s3eFileEOF", (void *)sf_s3eFileEOF },
    { "s3eFileGetChar", (void *)sf_s3eFileGetChar },
    { "s3eFileReadString", (void *)sf_s3eFileReadString },
    { "s3eFileCheckExists", (void *)sf_s3eFileCheckExists },
    { "s3eFileGetFileInt", (void *)sf_s3eFileGetFileInt },
    { "s3eFileGetError", (void *)sf_s3eFileGetError },
    { "s3eFileDelete", (void *)sf_s3eFileDelete },
    { "s3eFileRename", (void *)sf_s3eFileRename },
    { "s3eFileMakeDirectory", (void *)sf_s3eFileMakeDirectory },
    { "s3eFileAddUserFileSys", (void *)sf_s3eFileAddUserFileSys },
    { "s3eFileListDirectory", (void *)sf_s3eFileListDirectory },
    { "s3eFileListNext", (void *)sf_s3eFileListNext },
    { "s3eFileListClose", (void *)sf_s3eFileListClose },
    { NULL, NULL }
};
