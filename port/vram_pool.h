/* b601 p4_vram_pool (experiment, off): immutable geometry of the static pack groups read by the GE from the upper 2 MB of
   the eDRAM instead of main RAM, so its vertex fetches stay off the bus the CPU's cache misses use.
   PSP, standalone test (no game, docs/vram_edram.md): 468 ns a CPU cache line while the GE draws from RAM, 172 from eDRAM,
   172 with the GE idle.
   - Needs the 4 MB mode (sceGeEdramSetSize, kernel only: edk.prx from PSPLink before the game for now). Without it
     sceGeEdramGetSize answers 2 MB and nothing here happens: the standard 2 MB layout is untouched.
   - A group's whole block is copied once (DMA), read back and compared, and only then used. The block stays in RAM: the CPU
     reads positions from it (crossing runs), and the GE falls back to it.
   - Only the vertex addresses move: the templates' VADDR words (and the bounding-box addresses of plain entries) and the
     run ranges static_world.h emits (static_world_delta). Template words and CALLs stay in RAM.
   - Applied and undone with the GE idle (vram_pool_check, next to load_release_check), so no list in flight sees half an
     address. p4_vram_pool can be poked at any time: 1 on, 0 back to RAM.
   - 2 (b602, the test of the test): on, with every eDRAM copy zeroed. The static geometry must vanish; if it does not,
     the GE is not reading the copy. Back to 1: copied again.
   ponytail: groups only, first fit, no eviction of its own (a group's copy goes with the group). Skin streams and
   the display lists are the next candidates if this pays. */
int p4_vram_pool = 0;
static unsigned vp_up_bytes, vp_up_us, vp_bad, vp_no_room, vp_live_groups, vp_live_bytes;
/* every template word pair of the packet that points into [from, from + bytes) moves by delta */
static void vp_repoint_packet(char *packet, unsigned from, unsigned bytes, unsigned delta)
{
    P4StaticHeader *h = (void *)packet;
    P4StaticMesh *m = (void *)(packet + h->mesh_offset);
    for (unsigned i = 0; i < h->meshes; i++, m++) {
        uint32_t *w = (void *)(packet + m->commands);
        static const int pair[2][2] = { { 1, 2 }, { 7, 8 } }; /* world: {1,2} only; entries: box {1,2}, vertices {7,8}; {4,5} is
                                                                 the list's own jump: stays in RAM */
        for (int k = 0; k < (h->magic == P4ST_WORLD ? 1 : 2); k++) {
            uint32_t *base = w + pair[k][0], *low = w + pair[k][1];
            unsigned at = (*base & 0xf0000) << 8 | (*low & 0xffffff);
            if (at - from < bytes)
                p4_static_address(base, low, at + delta);
        }
    }
}
/* the group's templates moved between RAM and eDRAM; GE idle */
static void vp_repoint_group(int i, unsigned from, unsigned to)
{
    char *block = sg[i].block;
    const P4StaticIndex *index = (const void *)block;
    for (unsigned k = 0; k < sg[i].count; k++)
        if (index[k].bytes)
            vp_repoint_packet(block + index[k].offset, from, sg[i].bytes, to - from);
    sceKernelDcacheWritebackRange(block, sg[i].bytes);
}
static int vp_room(int slot, unsigned bytes)
{
    unsigned at = vs_alloc(bytes, VS_GROUP, 0);
    if (!at)
        return 0;
    sg[slot].vram = at, sg[slot].vram_bytes = bytes;
    return 1;
}
static void vp_upload(int i)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    unsigned bytes = sg[i].bytes, at = sg[i].vram;
    sceKernelDcacheWritebackRange(sg[i].block, bytes);
    if (sceDmacMemcpy((void *)at, sg[i].block, bytes) < 0)
        memcpy((void *)(at | 0x40000000), sg[i].block, bytes);
    const volatile unsigned *a = (const void *)(at | 0x40000000);
    const unsigned *b = (const void *)sg[i].block;
    unsigned bad = 0;
    for (unsigned k = 0; k < bytes / 4; k++)
        bad += a[k] != b[k];
    sg[i].vram_bad = bad != 0;
    vp_bad += bad;
    vp_up_bytes += bytes, vp_up_us += sceKernelGetSystemTimeLow() - t0;
    p4_log("vram pool: group %08x, %u KB at %x, %u wrong words, %u us\n", sg[i].path, bytes >> 10, at, bad, sceKernelGetSystemTimeLow() - t0);
}

static int vp_used, vp_zeroed; /* the state the groups are in; 2: copies zeroed on purpose */
/* called between frames (load_release_check's place); the caller may wait for the GE only when there is something to do */
static void vram_pool_check(void)
{
    int lost = p4_edram_lost;
    if (lost) {
        p4_edram_lost = 0, vp_known = -1;
        lost = vs_n || vp_used;
        p4_vram_pool = p4_vram_tex = p4_vram_skin = p4_vram_lists = p4_vram_rtt = 0;
        for (int i = 0; i < RTT_SLOTS; i++)
            if (rtt[i].raster && rtt[i].offset >= RTT_UPPER && &rtt[i] != rtt_target)
                rtt[i].raster = 0; /* placed again at its next use */
    }
    vs_switches();
    if (lost) {
        for (int i = 0; i < vs_n; i++)
            if (vs[i].kind == VS_TEX || vs[i].kind == VS_SKIN)
                vs_release_span(&vs[i]);
        p4_log("vram spans: resumed from sleep, every copy dropped\n");
    }
    if (!p4_vram_pool && !vp_used)
        return;
    if (p4_vram_pool && !vp_have())
        return;
    if (!p4_vram_pool)
        for (int i = 0; i < SG_SLOTS; i++)
            sg[i].vram_full = 0;
    int want = p4_vram_pool != 0, zero = p4_vram_pool == 2, work = want != vp_used || (want && zero != vp_zeroed);
    for (int i = 0; want && i < SG_SLOTS && !work; i++)
        work |= sg[i].block && !sg[i].vlive && !sg[i].vram_bad && !sg[i].vram_full && !sg[i].loading && !sg[i].chunk;
    if (!work)
        return;
    while ((int)(ge_queued - ge_finished) > 0) /* every queued list done: no list reads a template being rewritten */
        sceKernelDelayThread(100);
    for (int i = 0; i < SG_SLOTS; i++) {
        if (!sg[i].block || sg[i].loading || sg[i].chunk) /* b815: a chunked group is not one copy */
            continue;
        if (want && !sg[i].vlive && !sg[i].vram_bad && !sg[i].vram_full) {
            if (!sg[i].vram) {
                if (!vp_room(i, sg[i].bytes)) {
                    sg[i].vram_full = 1, vp_no_room++;
                    continue;
                }
            }
            /* b627: the templates first, then one copy (b605 copied before and after, so that the copy's own templates name
               the copy's vertices); a copy that reads back wrong is undone */
            vp_repoint_group(i, (unsigned)sg[i].block, sg[i].vram);
            vp_upload(i);
            if (sg[i].vram_bad) {
                vp_repoint_group(i, sg[i].vram, (unsigned)sg[i].block);
                sceKernelDcacheWritebackRange(sg[i].block, sg[i].bytes);
                vs_release(sg[i].vram), sg[i].vram = 0;
                continue;
            }
            sg[i].vlive = 1, vp_live_groups++, vp_live_bytes += sg[i].bytes;
        } else if (!want && sg[i].vlive) {
            vp_repoint_group(i, sg[i].vram, (unsigned)sg[i].block);
            sg[i].vlive = 0, vp_live_groups--, vp_live_bytes -= sg[i].bytes, vp_epoch++;
            vs_release(sg[i].vram), sg[i].vram = 0; /* b605: the room goes to whatever is tested next */
        }
    }
    for (int i = 0; want && zero != vp_zeroed && i < SG_SLOTS; i++)
        if (sg[i].vlive) {
            if (zero)
                for (unsigned k = 0; k < sg[i].bytes / 4; k++)
                    ((volatile unsigned *)(sg[i].vram | 0x40000000))[k] = 0;
            else
                vp_upload(i);
        }
    if (want) /* off keeps the zeroed copies zeroed until the next 1 copies them again */
        vp_zeroed = zero;
    vp_used = want;
}
/* the group goes: its copy with it (the caller has made sure the GE is past it) */
static void vp_group_gone(int i)
{
    vp_epoch += sg[i].vlive;
    if (sg[i].vram)
        vs_release(sg[i].vram);
    if (sg[i].vlive)
        vp_live_groups--, vp_live_bytes -= sg[i].bytes;
}
static void vram_pool_report(void)
{
    vs_report();
    if (!p4_vram_pool && !vp_used)
        return;
    p4_log("vram pool %d: %u groups live, %u KB, uploads %u KB in %u us, wrong words %u, no room %u\n", p4_vram_pool, vp_live_groups, vp_live_bytes >> 10,
           vp_up_bytes >> 10, vp_up_us, vp_bad, vp_no_room);
}
