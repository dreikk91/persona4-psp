/* The game's disc: files inside the .CVM containers, found through the index tools/psp_disc.py wrote.
   The game asks through CRI's ADXF calls and H_Cdvd_SelectDirectory; those names are replaced here. */
#include <pspkernel.h>
#include <malloc.h>
#include <stdio.h>
#include <string.h>

#include "paths.h"
#define SECTOR 0x800
#define NUM_CONTAINERS 5
#define NUM_HANDLES 16
#define PART (1 << 30) /* containers are cut into parts: PPSSPP cannot seek past 2 GB */
#define MAX_PARTS 4

void p4_log(const char *fmt, ...);
void p4_backtrace(void);

typedef struct { unsigned hash, where, size; } Row;
typedef struct { int used, container; long long offset; unsigned size; int stat; } Handle;

static const char *const containers[NUM_CONTAINERS] = { "DATA", "BTL", "ENV", "BGM", "ZZZZZ" };
static SceUID fds[NUM_CONTAINERS][MAX_PARTS]; /* fd + 1, opened on first read; 0 = not open yet */
static Row *rows;
static int num_rows;
static char directory[256];
static Handle handles[NUM_HANDLES];

/* FNV-1a over the upper-case path with forward slashes, the same in tools/psp_disc.py. */
static unsigned path_hash(const char *dir, const char *name)
{
    unsigned h = 0x811C9DC5u;
    const char *parts[2] = { dir, name };
    for (int p = 0; p < 2; p++)
        for (const char *s = parts[p]; *s; s++) {
            char c = *s == '\\' ? '/' : *s;
            if (c >= 'a' && c <= 'z')
                c -= 32;
            h = (h ^ (unsigned char)c) * 0x01000193u;
        }
    return h;
}

static const Row *find(unsigned hash)
{
    int lo = 0, hi = num_rows - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (rows[mid].hash == hash)
            return &rows[mid];
        if (rows[mid].hash < hash)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return 0;
}

static int open_index(void)
{
    char index_path[P4_PATH_MAX];
    snprintf(index_path, sizeof index_path, "%sp4files.idx", p4_game_dir);
    SceUID fd = sceIoOpen(index_path, PSP_O_RDONLY, 0);
    if (fd < 0)
        return 0;
    /* a truncated or odd-sized index is refused instead of searched (from the persona4-portable fork, e10a33f) */
    int size = (int)sceIoLseek(fd, 0, PSP_SEEK_END);
    Row *index = NULL;
    if (size > 0 && size % sizeof(Row) == 0 && sceIoLseek(fd, 0, PSP_SEEK_SET) == 0)
        index = malloc(size);
    int loaded = index && sceIoRead(fd, index, size) == size;
    sceIoClose(fd);
    if (!loaded) {
        static int logged; /* ADXF_Open retries every frame */
        free(index);
        if (!logged++)
            p4_log("disc index %s unreadable (%d bytes)\n", index_path, size);
        return 0;
    }
    num_rows = size / sizeof(Row);
    rows = index;
    p4_log("disc index %d files\n", num_rows);
    return 1;
}

/* H_Cdvd_SelectDirectory: "\\TITLE\\" style, with an optional cdrom0: or rofs prefix before the first backslash. */
void H_Cdvd_SelectDirectory(const char *dir)
{
    const char *s = strchr(dir, '\\');
    if (!s)
        s = strchr(dir, '/');
    strncpy(directory, s ? s + 1 : "", sizeof directory - 1);
}

/* Probe: a sprite name that is not text is a pointer that was never rebased. */
unsigned char *__real_sdkSpriteRequestLoad(const char *name);
unsigned char *__wrap_sdkSpriteRequestLoad(const char *name)
{
    int bad = (unsigned)name < 0x08800000u || !name[0];
    for (int i = 0; !bad && name[i] && i < 200; i++)
        bad = (unsigned char)name[i] > '~' || (unsigned char)name[i] < ' ';
    if (bad) {
        p4_log("SPRITE bad name %x\n", (unsigned)name);
        p4_backtrace();
    }
    return __real_sdkSpriteRequestLoad(name);
}

/* ADXF_Open */
Handle *func_004c85a0(const char *name, int mode)
{
    if (!rows && !open_index())
        return 0;
    const char *base = strrchr(name, ':');
    base = base ? base + 1 : name;
    while (*base == '\\' || *base == '/')
        base++;
    /* b275: a field pack starts loading (f044_000.p00 after Heaven needs a 2 MB block): the mesh cache gives its
       entries back first, so the load finds whole free runs instead of the holes between ~5 MB of cache entries */
    {
        extern int p4_cache_flush_on_load;
        size_t len = strlen(base);
        /* b340: every part (.p00, .p01, ...), any case: issue #12 failed on F023_003.P01 */
        if (p4_cache_flush_on_load && len > 4 && base[len - 4] == '.' && (base[len - 3] | 0x20) == 'p' && base[len - 2] == '0') {
            extern volatile int p4_cache_flush_pending; /* b276: released on the drawing thread at its next frame */
            p4_cache_flush_pending = 1;
        }
    }
    unsigned hash = path_hash(directory, base);
    const Row *row = find(hash);
    if (!row || (row->where & 7) >= NUM_CONTAINERS) {
        static unsigned last; /* the request list retries every frame */
        if (hash != last)
        {
            p4_log("no file [%s][%s] from %s\n", directory, base, name);
            p4_backtrace();
        }
        last = hash;
        return 0;
    }
    extern void p4_static_group_request(unsigned path, int field); /* b530: the file's static geometry (p4static.bin) */
    size_t blen = strlen(base);
    p4_static_group_request(hash, blen > 4 && base[blen - 4] == '.' && (base[blen - 3] | 0x20) == 'p' && base[blen - 2] == '0');
    for (int i = 0; i < NUM_HANDLES; i++)
        if (!handles[i].used) {
            Handle *h = &handles[i];
            h->used = 1;
            h->container = row->where & 7;
            h->offset = (long long)(row->where >> 3) * SECTOR;
            h->size = row->size;
            h->stat = 1;
            return h;
        }
    p4_log("out of file handles\n");
    return 0;
}

/* ADXF_Close */
void func_004c8a60(Handle *h) { h->used = 0; }

/* ADXF_GetFsizeByte, ADXF_GetFsizeSct */
unsigned func_004c9670(Handle *h) { return h->size; }
unsigned func_004c95f8(Handle *h) { return (h->size + SECTOR - 1) / SECTOR; }

/* ADXF_ReadNw32: whole sectors, synchronous. ponytail: blocks the frame, a loader thread when load times show. */
unsigned p4_io_us, p4_io_bytes; /* b513: read time (lock wait included) and bytes, for rwsky.c hitch_check */
int func_004c9010(Handle *h, int sectors, void *buffer)
{
    unsigned io_t0 = sceKernelGetSystemTimeLow();
    static SceUID lock;
    if (lock <= 0)
        lock = sceKernelCreateSema("p4io", 0, 1, 1, 0);
    char *to = buffer;
    long long offset = h->offset;
    int left = sectors * SECTOR, got = 0;
    /* a read yields, and the game's worker thread reads too */
    if (lock < 0 || sceKernelWaitSema(lock, 1, 0) < 0) {
        h->stat = 4;
        return 0;
    }
    while (left > 0) {
        int part = offset / PART;
        int inside = offset % PART;
        int size = left < PART - inside ? left : PART - inside;
        if (part >= MAX_PARTS)
            break;
        /* opened here, under the lock, only the parts a read reaches; a failed open is retried next read */
        SceUID fd = fds[h->container][part] - 1;
        if (fd < 0) {
            char path[P4_PATH_MAX];
            snprintf(path, sizeof path, "%s%s.%d", p4_game_dir, containers[h->container], part);
            fd = sceIoOpen(path, PSP_O_RDONLY, 0);
            if (fd < 0)
                break;
            fds[h->container][part] = fd + 1;
        }
        if (sceIoLseek(fd, inside, PSP_SEEK_SET) != inside)
            break;
        int n = sceIoRead(fd, to + got, size);
        if (n <= 0)
            break;
        got += n;
        left -= n;
        offset += n;
    }
    sceKernelSignalSema(lock, 1);
    p4_io_us += sceKernelGetSystemTimeLow() - io_t0, p4_io_bytes += got;
    /* A short read rounded up to whole sectors let the archive loader parse a tail never read
       (fix from MeMeNT0xMoRii's fork): report it as an error instead. */
    if (left != 0) {
        static unsigned reports;
        if (reports < 8) {
            reports++;
            p4_log("disc read incomplete: %s sector %u got %d of %d bytes\n",
                   containers[h->container], (unsigned)(h->offset / SECTOR), got, sectors * SECTOR);
        }
        h->stat = 4;
        return 0;
    }
    sceKernelDcacheWritebackRange(buffer, sectors * SECTOR);
    h->stat = 3;
    return sectors;
}

/* ADXF_GetStat: 3 done, 4 error */
int func_004c9820(Handle *h) { return h->stat; }

/* sceCdInit and streaming bring-up: the disc is a file here. */
int func_0042eae0(int mode) { return 1; }
int func_0042efe0(int mode) { return 1; }
