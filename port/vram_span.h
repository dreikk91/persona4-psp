/* b605: the upper 2 MB of eDRAM (4 MB mode only, vram_pool.h) as spans, and two users of it, each with its own switch,
   all off by default and all for immutable data copied once:
   - p4_vram_tex: the hottest swizzled textures by p4_tex_census's estimate, up to p4_vram_tex_kb. A texture that changes
     (raster_changed: locks, writes, reloads) or is freed loses its copy at once; the RAM texels stay, the GE falls back.
   - p4_vram_skin: the vertex and index arrays of GE-skinned characters. The addresses are translated when a character's
     list is recorded (skin.h sk_keep); the RAM arrays stay. Their arena blocks' free drops the copy.
   A freed span is not handed out again for VS_LAG frames: the GE may still read it. A switch re-makes the lists it concerns
   (b607; b605 flushed every cache). p4_vram_tex 3: rank and copy again (1 reuses the copies). p4_vram_tex 2: each copy is compared with RAM when bound while recording. */
/* b627: counts every group copy taken out of use. A recorded list may CALL into a copy (p4_vram_lists); with the pool
   switched off, or off and on, its span could hold something else by the next frame. */
static unsigned vp_epoch;
int p4_vram_tex = 0, p4_vram_tex_kb = 192, p4_vram_skin = 0, p4_vram_lists = 0;
enum { VP_BASE = 0x04200000, VP_END = 0x04400000, VS_MAX = 768, VS_LAG = 8, VS_FREE = 0, VS_GROUP, VS_TEX, VS_SKIN };
typedef struct { unsigned at, bytes, len, ram, freed; /* len: the owner's own bytes, bytes: rounded up to 64 */ unsigned char kind, lag; const void *r; } VramSpan;
static VramSpan *vs; /* VS_MAX of them, heap, at the first span (.bss ends at the data image); vs_n is 0 until then. kind VS_FREE with lag: waiting for the GE */
static int vs_n;
static unsigned vs_bytes[4], vs_count[4], vs_refused[4], vs_upload_us, vs_bad, vs_tex_dropped, vs_tex_checks, vs_tex_diffs;
static void vt_resolve(const VramSpan *s, int on);
static int vt_on, vt_n;        /* textures in use; how many spans are VS_TEX */
static int vs_tex_seen, vs_skin_seen, vs_lists_seen, vt_rank;
unsigned vt_census_before;

/* b623: sleep loses the copies, and the firmware may come back with 2 MB. The power callback sets this on resume (a poke
   tests the path): at the next frame every eDRAM switch goes off, the lists are made again for RAM, every copy is dropped
   and the size is asked for again; only a new poke of a switch copies again. Not tested with the real power switch. */
volatile int p4_edram_lost;
static int vp_known = -1;
static int vp_have(void)
{
    if (vp_known < 0) {
        vp_known = sceGeEdramGetSize() >= 0x400000;
        p4_log("vram pool: eDRAM %x, upper 2 MB %s\n", (unsigned)sceGeEdramGetSize(), vp_known ? "usable" : "not enabled (2 MB layout)");
    }
    return vp_known;
}
static unsigned vs_alloc(unsigned bytes, int kind, unsigned ram)
{
    if (!vp_have() || (!vs && !(vs = calloc(VS_MAX, sizeof *vs))))
        return 0;
    unsigned len = bytes;
    bytes = (bytes + 63) & ~63u;
    int slot = -1, again = 1;
    for (int i = 0; i < vs_n; i++)
        if (!vs[i].kind && vs[i].lag && cache_frame - vs[i].freed >= VS_LAG)
            vs[i].lag = 0;
    unsigned at = VP_BASE;
    while (again) { /* first fit */
        again = 0;
        for (int i = 0; i < vs_n; i++)
            if ((vs[i].kind || vs[i].lag) && at < vs[i].at + vs[i].bytes && vs[i].at < at + bytes)
                at = vs[i].at + vs[i].bytes, again = 1;
    }
    for (int i = 0; i < vs_n && slot < 0; i++)
        if (!vs[i].kind && !vs[i].lag)
            slot = i;
    if (at + bytes > (p4_vram_rtt ? 0x04000000u + RTT_UPPER : (unsigned)VP_END) || (slot < 0 && vs_n == VS_MAX)) {
        vs_refused[kind]++;
        return 0;
    }
    if (slot < 0)
        slot = vs_n++;
    vs[slot] = (VramSpan){ at, bytes, len, ram, 0, kind, 0, 0 };
    vs_bytes[kind] += bytes, vs_count[kind]++;
    vt_n += kind == VS_TEX;
    return at;
}
static int vs_rtt_room(void) /* no span in the camera textures' part */
{
    for (int i = 0; i < vs_n; i++)
        if ((vs[i].kind || vs[i].lag) && vs[i].at + vs[i].bytes > 0x04000000u + RTT_UPPER)
            return 0;
    return 1;
}
static void vs_release_span(VramSpan *s)
{
    vs_bytes[s->kind] -= s->bytes, vs_count[s->kind]--;
    vt_n -= s->kind == VS_TEX;
    if (s->kind == VS_TEX)
        vt_resolve(s, 0);
    s->kind = VS_FREE, s->lag = 1, s->freed = cache_frame;
}
static void vs_release(unsigned at)
{
    for (int i = 0; i < vs_n; i++)
        if (vs[i].kind && vs[i].at == at) {
            vs_release_span(&vs[i]);
            return;
        }
}
/* RAM written back by its owner already; 0: the copy is right */
static unsigned vs_copy(unsigned at, const void *ram, unsigned bytes)
{
    unsigned t0 = sceKernelGetSystemTimeLow(), bad = 0;
    sceKernelDcacheWritebackRange(ram, bytes);
    if (sceDmacMemcpy((void *)at, ram, bytes) < 0)
        memcpy((void *)(at | 0x40000000), ram, bytes);
    for (unsigned k = 0; k < bytes / 4; k++)
        bad += ((const volatile unsigned *)(at | 0x40000000))[k] != ((const unsigned *)ram)[k];
    vs_bad += bad;
    vs_upload_us += sceKernelGetSystemTimeLow() - t0;
    return bad;
}

/* textures */
static unsigned vt_bytes(const Raster *r) /* level 0 and the mip levels behind it, as bind_raster_body walks them */
{
    const SwizzleHead *sw = swizzle_head(r->originalPixels);
    if (!sw)
        return 0;
    unsigned n = sw->wbytes * sw->rows;
    for (int l = 1; l < (int)sw->levels; l++) {
        int wb, rows;
        n += mip_level_size(r, l, &wb, &rows);
    }
    return n;
}
/* b618: the way from a texture's RAM texels to its copy lives in the texels' own head (SwizzleHead.vram), which a bind reads
   anyway: no lookup. b605-b608 walked every span (up to ~290 with the skin streams) at each of the ~320 binds a frame, b612 a
   small hash: both were in the texture numbers. */
static void vt_resolve(const VramSpan *s, int on)
{
    SwizzleHead *h = (SwizzleHead *)swizzle_head((const unsigned char *)s->ram);
    if (h && (on || h->vram == s->at - s->ram)) /* not another texture's, at the same address since */
        h->vram = on ? s->at - s->ram : 0;
}
static void vt_compare(const Raster *r, unsigned delta) /* p4_vram_tex 2 */
{
    unsigned d = 0, n = vt_bytes(r) / 4, at = (unsigned)r->originalPixels + delta;
    for (unsigned k = 0; k < n; k++)
        d += ((const volatile unsigned *)(at | 0x40000000))[k] != ((const unsigned *)r->originalPixels)[k];
    vs_tex_checks++, vs_tex_diffs += d != 0;
}
static void vt_forget(const Raster *r)
{
    for (int i = 0; vt_n && i < vs_n; i++)
        if (vs[i].kind == VS_TEX && vs[i].r == r)
            vs_release_span(&vs[i]), vs_tex_dropped++;
}
static void vt_take(const Raster *r, unsigned *left)
{
    unsigned n = r && r->originalPixels && r != &display_raster ? vt_bytes(r) : 0;
    if (!n || n > *left)
        return;
    for (int i = 0; i < vs_n; i++)
        if (vs[i].kind == VS_TEX && vs[i].r == r)
            return;
    unsigned at = vs_alloc(n, VS_TEX, (unsigned)r->originalPixels);
    if (!at)
        return;
    for (int i = 0; i < vs_n; i++)
        if (vs[i].kind == VS_TEX && vs[i].at == at) {
            vs[i].r = r;
            if (vs_copy(at, r->originalPixels, n))
                vs_release_span(&vs[i]);
            else
                *left -= n;
        }
}

/* arena blocks (skin streams) */
static unsigned vs_block(const void *ram) /* the copy of an arena block, made on demand; 0: none */
{
    extern unsigned p4_arena_block_bytes(const void *);
    for (int i = 0; i < vs_n; i++)
        if (vs[i].kind == VS_SKIN && vs[i].ram == (unsigned)ram)
            return vs[i].at;
    unsigned n = p4_arena_block_bytes(ram), at = n ? vs_alloc(n, VS_SKIN, (unsigned)ram) : 0;
    if (at && vs_copy(at, ram, n))
        vs_release(at), at = 0;
    return at;
}
static void vs_ram_freed(void *ram) /* p4a_free's hook */
{
    for (int i = 0; vs_count[VS_SKIN] && i < vs_n; i++)
        if (vs[i].kind == VS_SKIN && vs[i].ram == (unsigned)ram)
            vs_release_span(&vs[i]);
}
/* recorded words: every vertex / index address right behind its BASE that lies in a copied block goes to the copy */
static unsigned vs_moved_words;
static void vs_translate(unsigned *w, int n)
{
    for (int k = 1; k < n; k++) {
        unsigned cmd = w[k] >> 24;
        if ((cmd != 0x01 && cmd != 0x02) || w[k - 1] >> 24 != 0x10)
            continue;
        unsigned at = (w[k - 1] & 0xf0000) << 8 | (w[k] & 0xffffff);
        for (int i = 0; i < vs_n; i++)
            if (vs[i].kind == VS_SKIN && at - (vs[i].ram & 0x0fffffff) < vs[i].len /* b608: the next arena block may start inside the rounding */) {
                at += vs[i].at - (vs[i].ram & 0x0fffffff);
                w[k - 1] = 0x10u << 24 | (at >> 8 & 0xf0000), w[k] = cmd << 24 | (at & 0xffffff);
                vs_moved_words++;
                break;
            }
    }
}

/* b607: on / off without a cache flush (one leaves Junes 4-6 ms slower, with or without textures): only the prepared lists
   that bind a copied texture are made again, the same way in both directions; the copies stay for the next "on" */
static void raster_remake(const void *r);
static void vt_set(int on)
{
    if (on == vt_on)
        return;
    vt_on = on;
    for (int i = 0; i < vs_n; i++)
        if (vs[i].kind == VS_TEX)
            vt_resolve(&vs[i], on), raster_remake(vs[i].r);
    gs.tex_known = 0;
}
extern int p4_tex_census;
static void vs_switches(void)
{
    extern void (*p4_arena_free_hook)(void *);
    if (vs_tex_seen == p4_vram_tex && vs_skin_seen == p4_vram_skin && vs_lists_seen == p4_vram_lists)
        return;
    if ((p4_vram_tex || p4_vram_skin || p4_vram_lists) && !vp_have()) {
        p4_vram_tex = p4_vram_skin = p4_vram_lists = 0;
        return;
    }
    p4_arena_free_hook = vs_ram_freed;
    if (vs_tex_seen != p4_vram_tex) {
        if (p4_vram_tex == 3 || (p4_vram_tex && !vt_n)) { /* rank (again): tex_census_report calls vt_choose */
            vt_set(0);
            for (int i = 0; i < vs_n; i++)
                if (vs[i].kind == VS_TEX)
                    vs_release_span(&vs[i]);
            vt_census_before = p4_tex_census, p4_tex_census = 1, vt_rank = 1;
        } else
            vt_set(p4_vram_tex != 0);
    } /* p4_vram_skin and p4_vram_lists are in the lists' own keys: their lists are made again by themselves */
    if (vs_skin_seen && !p4_vram_skin) /* b627: the room back; not handed out again for VS_LAG frames */
        for (int i = 0; i < vs_n; i++)
            if (vs[i].kind == VS_SKIN)
                vs_release_span(&vs[i]);
    vs_tex_seen = p4_vram_tex, vs_skin_seen = p4_vram_skin, vs_lists_seen = p4_vram_lists;
}
static void vt_choose(const Raster *const *hot, int n) /* hottest first; from tex_census_report */
{
    if (!vt_rank)
        return;
    vt_rank = 0, p4_tex_census = vt_census_before;
    unsigned left = (unsigned)p4_vram_tex_kb << 10;
    for (int i = 0; i < n; i++)
        vt_take(hot[i], &left);
    vt_set(1);
    p4_log("vram tex: %u textures, %u KB in eDRAM\n", vs_count[VS_TEX], vs_bytes[VS_TEX] >> 10);
}
static void vs_report(void)
{
    if (!vs_n)
        return;
    p4_log("vram spans: groups %u %u KB, textures %u %u KB, skin %u %u KB; refused %u/%u/%u, wrong words %u, uploads %u us, tex dropped %u checks %u diffs %u, skin words moved %u\n",
           vs_count[VS_GROUP], vs_bytes[VS_GROUP] >> 10, vs_count[VS_TEX], vs_bytes[VS_TEX] >> 10, vs_count[VS_SKIN], vs_bytes[VS_SKIN] >> 10,
           vs_refused[VS_GROUP], vs_refused[VS_TEX], vs_refused[VS_SKIN], vs_bad, vs_upload_us, vs_tex_dropped, vs_tex_checks, vs_tex_diffs,
           vs_moved_words);
}
