/* b761 p4_cov_census (profiling builds): which geometry still takes RenderWare's body (atomic_render_body) and
   where it goes from there. Every atomic the body sees gets a class (the first that applies: shadow, camera
   texture, skinned, MatFX env, translucent, lit, moving rigid, still rigid) and a path (culled, instance batch, memo,
   far proxy, prepared list, world packet, env list, GE skin, CPU skin, CPU guard cut, plain draw, fx_direct, other); calls,
   vertices and cycles per class x path, and for the still/moving rigid ones that did not end on a world packet the
   static pack's reason (sp_why). The atomics world_direct.h draws without the body (WD_CALL, WD_PACK) are not here:
   its "world direct check" line counts them. docs/flat_render.md, "Coverage". */
#ifdef P4_HW_PROFILE
int p4_cov_census = 0;
enum { CC_STILL, CC_MOVING, CC_LIT, CC_ALPHA, CC_ENV, CC_SKIN, CC_SHADOW, CC_RTT, CC_N };
enum { CP_CULL, CP_IB, CP_MEMO, CP_FP, CP_LIST, CP_PACK, CP_ENVLIST, CP_GESKIN, CP_CPUSKIN, CP_GUARD, CP_PLAIN, CP_FX, CP_OTHER, CP_N };
static const char *const cc_name[CC_N] = { "still", "moving", "lit", "alpha", "env", "skin", "shadow", "rtt" };
static const char *const cp_name[CP_N] = { "cull", "ib", "memo", "fp", "list", "pack", "envlist", "geskin", "cpuskin", "guard", "plain", "fx", "other" };
static struct { unsigned calls, verts; unsigned long long cyc; } *cc_cell; /* [CC_N][CP_N], calloc'd on first use */
static unsigned (*cc_why)[100]; /* [CC_N]: per class, not drawn from a packet, the static pack's last sp_why; calloc'd with cc_cell (b764: 3.2 KB out of .bss) */
static int cc_path, cc_lit;
enum { CC_SEEN = 1024 };
static struct { const void *atomic; float x, y, z; } *cc_seen;

static int cc_moving(const void *atomic, const Matrix *m)
{
    if (!cc_seen && !(cc_seen = calloc(CC_SEEN, sizeof *cc_seen)))
        return 0;
    unsigned h = ((unsigned)atomic >> 4) * 2654435761u >> 22;
    int moved = cc_seen[h].atomic == atomic && (cc_seen[h].x != m->pos.x || cc_seen[h].y != m->pos.y || cc_seen[h].z != m->pos.z);
    cc_seen[h].atomic = atomic, cc_seen[h].x = m->pos.x, cc_seen[h].y = m->pos.y, cc_seen[h].z = m->pos.z;
    return moved;
}

static int cc_translucent(const Geometry *g)
{
    const Mesh *m = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    int modulate = (g->flags & 0x40) != 0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++)
        if (m[i].material && ((modulate && m[i].material->colour >> 24 != 255) || translucent_material(m[i].material, modulate)))
            return 1;
    return 0;
}

static void *atomic_render_inner(void *atomic);
static void *atomic_render_body(void *atomic)
{
    if (!p4_cov_census)
        return atomic_render_inner(atomic);
    if (!cc_why) {
        cc_cell = calloc(CC_N * CP_N, sizeof *cc_cell), cc_why = calloc(CC_N, sizeof *cc_why);
        if (!cc_cell || !cc_why) {
            free(cc_cell), free(cc_why), cc_cell = 0, cc_why = 0;
            return atomic_render_inner(atomic);
        }
    }
    int outer = cc_path, outer_lit = cc_lit; /* a body may run another body (nested): each keeps its own path */
    cc_path = -1, cc_lit = 0;
    int meshes = guard_meshes, before = atomics_drawn, pre = shadow_shear_m ? CC_SHADOW : rtt_target ? CC_RTT : -1; /* the body may clear them */
    unsigned t0 = slo_now();
    void *r = atomic_render_inner(atomic);
    unsigned dt = slo_now() - t0;
    int p = cc_path, lit = cc_lit;
    cc_path = outer, cc_lit = outer_lit;
    if (atomics_drawn == before) /* ptank, fx, probes, skipped: not geometry this census is about */
        return r;
    Geometry *g = *(Geometry **)((char *)atomic + ATOMIC_GEOMETRY);
    char *frame = *(char **)((char *)atomic + ATOMIC_FRAME);
    int c = pre >= 0 ? pre : SKIN_OF_GEOMETRY(g) ? CC_SKIN : matfx_geometry_env(g) ? CC_ENV :
            cc_translucent(g) ? CC_ALPHA : lit ? CC_LIT : cc_moving(atomic, p4r_003e9700(frame)) ? CC_MOVING : CC_STILL;
    if (p < 0) {
        static unsigned logged;
        if (logged++ < 4)
            p4_log("cov census other: geometry %p v%d flags %x meshes %d sp_why %d from %p\n", (void *)g, g->numVertices, g->flags,
                   g->mesh->numMeshes, sp_why, __builtin_return_address(0));
        p = CP_OTHER;
    }
    if (p == CP_PLAIN && guard_meshes != meshes)
        p = CP_GUARD; /* drawn through draw_guarded_chunks: the CPU cut at the guard band */
    cc_cell[c * CP_N + p].calls++, cc_cell[c * CP_N + p].verts += g->numVertices, cc_cell[c * CP_N + p].cyc += dt;
    if (p != CP_PACK && p != CP_FX && c != CC_SKIN && (unsigned)sp_why < 100)
        cc_why[c][sp_why]++;
    return r;
}

__attribute__((noinline, cold)) static void cc_report(void)
{
    if (!p4_cov_census || !cc_why)
        return;
    for (int c = 0; c < CC_N; c++) {
        char line[512];
        int n = snprintf(line, sizeof line, "cov census %s:", cc_name[c]);
        unsigned any = 0;
        for (int p = 0; p < CP_N; p++) {
            const typeof(*cc_cell) *x = &cc_cell[c * CP_N + p];
            if (x->calls && n < (int)sizeof line - 48)
                n += snprintf(line + n, sizeof line - n, " %s %u/%uv/%uus", cp_name[p], x->calls, x->verts, (unsigned)(x->cyc / 333));
            any |= x->calls;
        }
        if (any)
            p4_log("%s (per 256 frames: calls/vertices/us)\n", line);
    }
    for (int c = 0; c < CC_N; c++) {
        char line[512];
        int n = snprintf(line, sizeof line, "cov census %s not on a packet, sp_why:", cc_name[c]), any = 0;
        for (int w = 0; w < 100; w++)
            if (cc_why[c][w] && n < (int)sizeof line - 16)
                n += snprintf(line + n, sizeof line - n, " %d:%u", w, cc_why[c][w]), any = 1;
        if (any)
            p4_log("%s\n", line);
    }
    memset(cc_cell, 0, CC_N * CP_N * sizeof *cc_cell);
    memset(cc_why, 0, CC_N * sizeof *cc_why);
}
#define CC_PATH(p) (cc_path = (p))
#define CC_LIT(l) (cc_lit = (l))
#else
#define atomic_render_inner atomic_render_body
#define CC_PATH(p) ((void)0)
#define CC_LIT(l) ((void)0)
static void cc_report(void) {}
#endif
