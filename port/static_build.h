/* b530 p4_static_build_us: static pack entries made on the PSP when there is no p4static.bin from the PC (only the
   EBOOT copied, or a b451 pack). Same packet as tools/psp_static_pack.py makes (P4ST_ENTRY: s8/s16 positions on the
   0.25 lattice, u16 UVs, 5650 colour (b532), s8 normals, one PRIM a mesh, no index buffers (b532), the same refusals), strips from the PSP's own
   stripifier (slc_stripify) joined as psp_strips.join does, no simplification.
   A static geometry with no entry is made when first drawn, at most p4_static_build_us of CPU a frame; until its turn
   it is drawn the plain way (no list recorded for it). What is made belongs to the field file opened last (files.c
   ADXF_Open, field/pack/*.p0x) and is written at the next loading point (another field file, a movie) as
   static/<path hash>_<part>.bin; from then on it is read with that file, as a group of the PC pack is. A geometry the
   packet cannot hold is written as a refused row, so it is not tried again. A part of another SB_VERSION is deleted.
   Included by static_pack_runtime.h, inside rwsky.c (malloc and free are the arena's). */
int p4_static_build_us = 3000;
/* ponytail: at most SB_PARTS parts a file (a file visited more often stops saving); SB_LOCAL made entries live */
enum { SB_LOCAL = 1024, SB_PARTS = 8, SB_MAGIC = 0x4c533450 /* 'P4SL' */, SB_VERSION = 2 /* b532: v3 entries */, SB_HEAD = 20 };
typedef struct { uint32_t key, check; char *blob; unsigned bytes, used; unsigned char state, written; } StaticLocal; /* state 1 entry, 2 refused */
static StaticLocal *sb_local;
static unsigned sb_owner, sb_frame, sb_spent;
static unsigned sb_made, sb_refused, sb_us, sb_written, sb_read, sb_live_bytes;

static int static_local_on(void) { return !sg_rows && sb_owner && p4_static_build_us > 0; }

static const char *sb_path(unsigned path, unsigned part)
{
    char name[40];
    snprintf(name, sizeof name, "static/%08x_%u.bin", path, part);
    return p4_path(name);
}

static void static_local_free(int i)
{
    static_pack_drop_group(SG_SLOTS + i);
    if (sb_local[i].blob)
        free(sb_local[i].blob), sb_live_bytes -= sb_local[i].bytes;
    memset(&sb_local[i], 0, sizeof sb_local[i]);
}

/* written ones undrawn for SG_IDLE frames: on the stick already, and the GE is past them */
static void static_local_reap(void)
{
    for (int i = 0; sb_local && i < SB_LOCAL; i++)
        if (sb_local[i].state && sb_local[i].written && cache_frame - sb_local[i].used >= SG_IDLE)
            static_local_free(i);
}

static int sb_order(const void *a, const void *b)
{
    const StaticLocal *x = *(StaticLocal *const *)a, *y = *(StaticLocal *const *)b;
    return x->key != y->key ? (x->key < y->key ? -1 : 1) : x->check != y->check ? (x->check < y->check ? -1 : 1) : 0;
}

/* the owner's unwritten entries as its next part, in the pack's group layout (rows, then 16-aligned packets) */
static void static_local_flush(void)
{
    if (!sb_owner || !sb_local)
        return;
    static StaticLocal *list[SB_LOCAL];
    unsigned n = 0;
    for (int i = 0; i < SB_LOCAL; i++)
        if (sb_local[i].state && !sb_local[i].written)
            list[n++] = &sb_local[i];
    if (!n)
        return;
    unsigned part = 0;
    SceIoStat st;
    while (part < SB_PARTS && sceIoGetstat(sb_path(sb_owner, part), &st) >= 0)
        part++;
    if (part == SB_PARTS) {
        for (unsigned i = 0; i < n; i++)
            list[i]->written = 1; /* kept in memory only */
        return;
    }
    qsort(list, n, sizeof *list, sb_order);
    unsigned kept = 0; /* one row a key: the loader requires them strictly sorted */
    for (unsigned i = 0; i < n; i++)
        if (!kept || sb_order(&list[kept - 1], &list[i]))
            list[kept++] = list[i];
        else
            list[i]->written = 1;
    n = kept;
    unsigned start = (n * sizeof(P4StaticIndex) + 15) & ~15u, bytes = start;
    for (unsigned i = 0; i < n; i++)
        bytes += (list[i]->bytes + 15) & ~15u;
    unsigned t0 = sceKernelGetSystemTimeLow();
    char *out = calloc(1, SB_HEAD + bytes);
    if (!out)
        return; /* tried again at the next loading point */
    uint32_t head[5] = { SB_MAGIC, SB_VERSION, sb_owner, n, bytes };
    memcpy(out, head, sizeof head);
    char *group = out + SB_HEAD;
    unsigned at = start;
    for (unsigned i = 0; i < n; i++) {
        P4StaticIndex row = { list[i]->key, list[i]->check, start, 0, 0 };
        if (list[i]->bytes) {
            memcpy(group + at, list[i]->blob, list[i]->bytes);
            p4_static_unrelocate(group + at, (uint32_t)list[i]->blob);
            uint32_t hash[2] = { 2166136261u, 5381 };
            p4_static_hash(hash, group + at, list[i]->bytes);
            row = (P4StaticIndex){ list[i]->key, list[i]->check, at, list[i]->bytes, hash[0] };
            at += (list[i]->bytes + 15) & ~15u;
        }
        memcpy(group + i * sizeof row, &row, sizeof row);
    }
    static int made_dir;
    if (!made_dir)
        made_dir = 1, sceIoMkdir(p4_path("static"), 0777);
    SceUID fd = sceIoOpen(sb_path(sb_owner, part), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    int ok = fd >= 0 && sceIoWrite(fd, out, SB_HEAD + bytes) == (int)(SB_HEAD + bytes);
    if (fd >= 0)
        sceIoClose(fd);
    if (!ok)
        sceIoRemove(sb_path(sb_owner, part)); /* a short part would only be refused */
    free(out);
    for (unsigned i = 0; ok && i < n; i++)
        list[i]->written = 1;
    sb_written += ok;
    p4_log("static build: file %08x part %u, %u entries %u KB %s in %u us\n", sb_owner, part, n, bytes >> 10,
           ok ? "written" : "NOT written", sceKernelGetSystemTimeLow() - t0);
}

static void static_local_drop_parts(unsigned path)
{
    for (unsigned part = 0; part < SB_PARTS; part++)
        sceIoRemove(sb_path(path, part));
}

static void static_local_load_parts(unsigned path)
{
    for (unsigned part = 0; part < SB_PARTS; part++) {
        int loaded = 0;
        for (int i = 0; i < SG_SLOTS; i++)
            loaded |= sg[i].block && sg[i].path == path && sg[i].part == part + 1;
        if (loaded)
            continue;
        unsigned t0 = sceKernelGetSystemTimeLow();
        SceUID fd = sceIoOpen(sb_path(path, part), PSP_O_RDONLY, 0);
        if (fd < 0)
            return;
        uint32_t head[5] = { 0 };
        int length = sceIoLseek32(fd, 0, PSP_SEEK_END);
        int ok = sceIoLseek32(fd, 0, PSP_SEEK_SET) == 0 && sceIoRead(fd, head, sizeof head) == sizeof head &&
                 head[0] == SB_MAGIC && head[1] == SB_VERSION && head[2] == path && head[3] && head[3] <= SB_LOCAL &&
                 head[4] >= head[3] * sizeof(P4StaticIndex) && length == (int)(SB_HEAD + head[4]);
        if (!ok) {
            sceIoClose(fd);
            static_local_drop_parts(path); /* another format: made again */
            p4_log("static build: file %08x part %u refused, its parts deleted\n", path, part);
            return;
        }
        int slot;
        char *block = static_group_room(head[4], &slot);
        ok = block && sceIoRead(fd, block, head[4]) == (int)head[4];
        sceIoClose(fd);
        if (!ok) {
            free(block);
            return;
        }
        if (static_group_install(slot, path, part + 1, block, head[4], head[3], t0))
            sb_read++;
    }
}

/* a field file opened: what was made for the previous one is saved, this one's parts are read */
static void static_local_switch(unsigned path)
{
    if (path != sb_owner)
        static_local_flush(), sb_owner = path;
    static_local_reap();
    static_local_load_parts(path);
    sg_generation++; /* bindings with no entry look again (and may now be made) */
}

/* before a movie, the GE idle: saved, then every made entry freed */
static void static_local_release(void)
{
    static_local_flush();
    for (int i = 0; sb_local && i < SB_LOCAL; i++)
        if (sb_local[i].state)
            static_local_free(i);
}

/* the packet of g as tools/psp_static_pack.py make_entry writes it (non-world, no simplification): 1 made (*out),
   0 it cannot be one, -1 no memory now */
static int sb_make(const Geometry *g, const V3 *normals, char **out, unsigned *out_bytes)
{
    const MeshHeader *mh = g->mesh;
    int nv = g->numVertices, nm = mh->numMeshes, lit = normals != 0;
    unsigned strip = mh->flags & MESH_PRIM_MASK;
    if (nv < 1 || nv > 65535 || nm < 1 || nm > 32 || strip > 1)
        return 0;
    const Mesh *mesh = (const void *)((const char *)mh + sizeof(MeshHeader) + mh->firstMeshOffset);
    const V3 *pos = g->morphTarget->verts;
    const float (*tex)[2] = g->numTexCoordSets ? g->texCoords[0] : 0;
    const unsigned char *pre = (const unsigned char *)g->preLit;
    float lo[3], hi[3], ul[2] = { 0, 0 }, uh[2] = { 0, 0 };
    for (int v = 0; v < nv; v++) {
        const float p[3] = { pos[v].x, pos[v].y, pos[v].z };
        for (int k = 0; k < 3; k++) {
            if (!isfinite(p[k]) || (lit && !isfinite((&normals[v].x)[k])))
                return 0;
            lo[k] = v ? fminf(lo[k], p[k]) : p[k], hi[k] = v ? fmaxf(hi[k], p[k]) : p[k];
        }
        if (pre && pre[v * 4 + 3] != 255)
            return 0; /* translucent prelight */
        for (int k = 0; tex && k < 2; k++) {
            if (!isfinite(tex[v][k]) || fabsf(tex[v][k]) > 16)
                return 0;
            ul[k] = v ? fminf(ul[k], tex[v][k]) : tex[v][k], uh[k] = v ? fmaxf(uh[k], tex[v][k]) : tex[v][k];
        }
    }
    if (uh[0] - ul[0] > 8 || uh[1] - ul[1] > 8)
        return 0; /* UV range needs runtime rebasing */
    const float step = 0.25f;
    float centre[3];
    int origin[3], extent = 0;
    for (int k = 0; k < 3; k++)
        origin[k] = (int)rintf((lo[k] + hi[k]) / (2 * step)), centre[k] = origin[k] * step;
    int *q = malloc(nv * 3 * sizeof *q);
    if (!q)
        return -1;
    for (int v = 0; v < nv; v++)
        for (int k = 0; k < 3; k++) {
            int x = (int)rintf((&pos[v].x)[k] / step) - origin[k];
            q[v * 3 + k] = x;
            extent = abs(x) > extent ? abs(x) : extent;
        }
    int bits = extent <= 126 ? 8 : extent <= 32766 ? 16 : 0, result = 0;
    float scale = step * (bits == 8 ? 128 : 32768);
    float decode[4] = { uh[0] > ul[0] ? (uh[0] - ul[0]) * 32768 / 32767 : 1, uh[1] > ul[1] ? (uh[1] - ul[1]) * 32768 / 32767 : 1, ul[0], ul[1] };
    int stride = (int)p4_static_local_stride(lit, bits), at_pos = (int)p4_static_local_position(lit, bits);
    unsigned base_type = p4_static_local_type(lit, bits);
    unsigned char *packed = bits ? calloc(nv, stride) : 0;
    unsigned short *order[32] = { 0 }, *tris = 0;
    int count[32], prim[32], flat[32], nverts[32];
    int *seen = malloc(nv * sizeof *seen);
    if (!bits || !packed || !seen) {
        result = bits ? -1 : 0;
        goto done;
    }
    for (int v = 0; v < nv; v++) { /* u16 UV, 5650 colour (x2 as the PC: PS2 128 = 1.0), s8 normal, s8/s16 position */
        unsigned char *o = packed + v * stride;
        for (int k = 0; k < 2; k++) {
            float t = tex ? rintf((tex[v][k] - ul[k]) * 32768 / decode[k]) : 0;
            unsigned short u = t < 0 ? 0 : t > 32767 ? 32767 : (unsigned short)t;
            memcpy(o + k * 2, &u, 2);
        }
        unsigned rgb[3];
        for (int k = 0; k < 3; k++) {
            int c = pre ? pre[v * 4 + k] : lit ? 0 : 128;
            rgb[k] = c * 2 > 255 ? 255 : c * 2;
        }
        unsigned short c565 = (unsigned short)((rgb[0] * 31 + 127) / 255 | (rgb[1] * 63 + 127) / 255 << 5 | (rgb[2] * 31 + 127) / 255 << 11);
        memcpy(o + 4, &c565, 2);
        if (lit) {
            const float *n = &normals[v].x;
            float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            for (int k = 0; k < 3; k++) {
                float x = length ? rintf(n[k] / length * 127) : 0;
                o[6 + k] = (unsigned char)(signed char)(x < -127 ? -127 : x > 127 ? 127 : x);
            }
        }
        unsigned char *p = o + at_pos;
        for (int k = 0; k < 3; k++) {
            if (bits == 8)
                p[k] = (unsigned char)(signed char)q[v * 3 + k];
            else {
                short s = (short)q[v * 3 + k];
                memcpy(p + k * 2, &s, 2);
            }
        }
    }
    unsigned total = sizeof(P4StaticHeader) + nm * sizeof(P4StaticMesh);
    for (int m = 0; m < nm; m++) {
        const unsigned short *ix = mesh[m].indices;
        int ni = mesh[m].numIndices, ntri = 0;
        if (!ix || ni < 3 || ni > 65535)
            goto done; /* result 0 */
        free(tris);
        if (!(tris = malloc(ni * 3 * sizeof *tris))) {
            result = -1;
            goto done;
        }
        for (int t = 0; t + 2 < ni; t += strip ? 1 : 3) { /* psp_strips.mesh_triangles, degenerate ones left out */
            int odd = strip && (t & 1);
            unsigned a = ix[t + odd], b = ix[t + 1 - odd], c = ix[t + 2];
            if (a >= (unsigned)nv || b >= (unsigned)nv || c >= (unsigned)nv)
                goto done;
            if (a == b || b == c || a == c)
                continue;
            int d0[3], d1[3]; /* quantization must not collapse or flip it (check_face) */
            float e0[3], e1[3];
            for (int k = 0; k < 3; k++) {
                e0[k] = (&pos[b].x)[k] - (&pos[a].x)[k], e1[k] = (&pos[c].x)[k] - (&pos[a].x)[k];
                d0[k] = q[b * 3 + k] - q[a * 3 + k], d1[k] = q[c * 3 + k] - q[a * 3 + k];
            }
            float f[3] = { e0[1] * e1[2] - e0[2] * e1[1], e0[2] * e1[0] - e0[0] * e1[2], e0[0] * e1[1] - e0[1] * e1[0] };
            float h[3] = { (float)d0[1] * d1[2] - (float)d0[2] * d1[1], (float)d0[2] * d1[0] - (float)d0[0] * d1[2],
                           (float)d0[0] * d1[1] - (float)d0[1] * d1[0] };
            if (f[0] * f[0] + f[1] * f[1] + f[2] * f[2] > 0 && f[0] * h[0] + f[1] * h[1] + f[2] * h[2] <= 0)
                goto done;
            tris[ntri * 3] = a, tris[ntri * 3 + 1] = b, tris[ntri * 3 + 2] = c, ntri++;
        }
        if (!ntri)
            goto done;
        unsigned short *joined = malloc((ntri * 3 * 2 + 4) * sizeof *joined);
        if (!joined) {
            result = -1;
            goto done;
        }
        int nj = 0;
        SlcStrips *s = slc_stripify((const char *)tris, ntri * 3, 2); /* vertex identity: the index */
        if (s) { /* strips, then the single triangles, joined as psp_strips.join */
            int at = 0, pieces = s->nstrips + s->singles;
            for (int j = 0; j < pieces; j++) {
                int len = j < s->nstrips ? s->len[j] : 3;
                unsigned short first = tris[s->order[at]];
                if (nj && joined[nj - 1] != first)
                    joined[nj] = joined[nj - 1], joined[nj + 1] = first, nj += 2;
                if (nj & 1)
                    joined[nj++] = first;
                for (int k = 0; k < len; k++)
                    joined[nj++] = tris[s->order[at + k]];
                at += len;
            }
            free(s);
        }
        if (s && nj < ntri * 3 && nj <= 65535)
            order[m] = joined, count[m] = nj, prim[m] = 4;
        else {
            free(joined);
            if (ntri * 3 > 65535)
                goto done;
            order[m] = tris, tris = 0, count[m] = ntri * 3, prim[m] = 3;
        }
        flat[m] = 1; /* b532: never indexed (the GE's scattered vertex reads, docs/static_pack_ge.md) */
        nverts[m] = count[m];
        total = p4_static_align(total) + nverts[m] * stride;
        if (!flat[m])
            total = p4_static_align(total) + count[m] * 2;
        total = p4_static_align(total) + 48;
        total = p4_static_align(total) + (flat[m] ? 11 : 13) * 4;
    }
    if (total > P4ST_MAX_BYTES || !(*out = calloc(1, total))) {
        result = total > P4ST_MAX_BYTES ? 0 : -1;
        goto done;
    }
    char *blob = *out;
    P4StaticHeader *head = (P4StaticHeader *)blob;
    *head = (P4StaticHeader){ P4ST_ENTRY, nv, nm, lit, bits, stride, base_type, sizeof(P4StaticHeader),
                              { centre[0], centre[1], centre[2] }, scale, { decode[0], decode[1], decode[2], decode[3] },
                              { lo[0], lo[1], lo[2] }, { hi[0], hi[1], hi[2] }, 0, 0 };
    short box[2][3];
    for (int k = 0; k < 3; k++)
        box[0][k] = (short)floorf((lo[k] - centre[k]) / scale * 32768), box[1][k] = (short)ceilf((hi[k] - centre[k]) / scale * 32768);
    unsigned at = sizeof(P4StaticHeader) + nm * sizeof(P4StaticMesh);
    for (int m = 0; m < nm; m++) {
        unsigned vo = at = p4_static_align(at), io = 0;
        if (flat[m])
            for (int k = 0; k < count[m]; k++)
                memcpy(blob + at + k * stride, packed + order[m][k] * stride, stride);
        else {
            memset(seen, 255, nv * sizeof *seen);
            int compact = 0;
            for (int k = 0; k < count[m]; k++)
                if (seen[order[m][k]] < 0)
                    memcpy(blob + at + compact * stride, packed + order[m][k] * stride, stride), seen[order[m][k]] = compact++;
        }
        at += nverts[m] * stride;
        if (!flat[m]) {
            io = at = p4_static_align(at);
            for (int k = 0; k < count[m]; k++) {
                unsigned short x = (unsigned short)seen[order[m][k]];
                memcpy(blob + at + k * 2, &x, 2);
            }
            at += count[m] * 2;
        }
        unsigned bo = at = p4_static_align(at);
        for (int corner = 0; corner < 8; corner++)
            for (int k = 0; k < 3; k++)
                memcpy(blob + at + corner * 6 + k * 2, &box[corner >> k & 1][k], 2);
        at += 48;
        unsigned co = at = p4_static_align(at), vt = base_type | (flat[m] ? 0 : 2 << 11), nw = 0;
        uint32_t w[13] = { 0x12000100, 0x10000000, 0x01000000 | bo, 0x07000008, 0x10000000, 0,
                           0x12000000 | vt, 0x10000000, 0x01000000 | vo };
        nw = 9;
        if (!flat[m])
            w[nw++] = 0x10000000, w[nw++] = 0x02000000 | io;
        w[nw++] = 0x04000000 | prim[m] << 16 | count[m];
        w[nw++] = 0x0b000000;
        w[5] = 0x09000000 | (co + (nw - 1) * 4);
        memcpy(blob + co, w, nw * 4);
        at += nw * 4;
        P4StaticMesh pm = { vo, nverts[m], io, count[m], co, nw, prim[m], vt };
        memcpy(blob + sizeof(P4StaticHeader) + m * sizeof pm, &pm, sizeof pm);
    }
    *out_bytes = total;
    result = 1;
done:
    for (int m = 0; m < 32; m++)
        free(order[m]);
    free(tris), free(seen), free(packed), free(q);
    return result;
}

/* r has no entry: make it now if this frame's budget allows. 1 made (r->h), 0 not possible (lists), -1 later */
static int static_build(StaticPackRef *r, const Geometry *g, const V3 *normals)
{
    if (sb_frame != cache_frame)
        sb_frame = cache_frame, sb_spent = 0;
    if (sb_spent >= (unsigned)p4_static_build_us)
        return -1;
    if (!sb_local && !(sb_local = calloc(SB_LOCAL, sizeof *sb_local))) {
        r->want = 0;
        return 0;
    }
    r->want = 0;
    for (int k = 0; k < SB_LOCAL; k++) /* made meanwhile for another atomic of the same geometry */
        if (sb_local[k].state && sb_local[k].key == r->key[0] && sb_local[k].check == r->key[1]) {
            if (!sb_local[k].blob)
                return 0;
            r->h = (const void *)sb_local[k].blob, r->group = SG_SLOTS + k, r->alpha[0] = r->alpha[1] = 255;
            return 1;
        }
    int i = 0;
    while (i < SB_LOCAL && sb_local[i].state)
        i++;
    if (i == SB_LOCAL) {
        static_local_reap();
        for (i = 0; i < SB_LOCAL && sb_local[i].state; i++)
            ;
    }
    if (i == SB_LOCAL) {
        r->want = 0;
        return 0;
    }
    unsigned t0 = sceKernelGetSystemTimeLow();
    char *blob = 0;
    unsigned bytes = 0;
    int made = sb_make(g, normals, &blob, &bytes);
    if (made > 0 && !p4_static_validate(blob, bytes)) {
        free(blob);
        made = 0, static_pack_bad++;
    }
    unsigned us = sceKernelGetSystemTimeLow() - t0;
    sb_spent += us, sb_us += us;
    r->want = 0;
    if (made < 0)
        return 0; /* no memory now: lists this time, no refused row */
    sb_local[i] = (StaticLocal){ r->key[0], r->key[1], made ? blob : 0, made ? bytes : 0, cache_frame, made ? 1 : 2, 0 };
    if (!made) {
        sb_refused++;
        return 0;
    }
    p4_static_relocate(blob, (uint32_t)blob);
    sceKernelDcacheWritebackRange(blob, bytes);
    sb_live_bytes += bytes, sb_made++;
    r->h = (const void *)blob, r->group = SG_SLOTS + i, r->alpha[0] = r->alpha[1] = 255;
    return 1;
}

static void static_local_report(void)
{
    if (sb_made || sb_refused || sb_written || sb_read || sb_live_bytes)
        p4_log("static build: made %u refused %u in %u ms, parts written %u read %u, %u KB made entries live (file %08x) per 256 frames\n",
               sb_made, sb_refused, sb_us / 1000, sb_written, sb_read, sb_live_bytes >> 10, sb_owner);
    sb_made = sb_refused = sb_us = sb_written = sb_read = 0;
}
