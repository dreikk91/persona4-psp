/* Skinned characters (moved from rwsky.c, b322; included once, at the same place): RpSkin and RpHAnim
   records, GE skinning batches, strip pack, skin LOD and far levels, bone LOD, CPU-skinned batches, skin lists. */
/* RpSkin and RpHAnimHierarchy prefixes */
typedef struct {
    int numBones, numBoneIds;
    unsigned char *boneIds;
    Matrix *skinToBone;
    int maxWeights;
    unsigned char (*indices)[4];
    float (*weights)[4];
} Skin;
typedef struct { int flags, numNodes; Matrix *matrices; } Hierarchy;

enum { HIERARCHY_NO_MATRICES = 2, HIERARCHY_LOCAL_SPACE = 0x4000, MAX_BONES = 256, MAX_SKINNED = 32 * 1024 };
#define SKIN_OF_GEOMETRY(g) (*(Skin **)((char *)(g) + R32(0x886498)))
#define HIERARCHY_OF_ATOMIC(a) (*(Hierarchy **)((char *)(a) + R32(0x886494)))

static inline V3 rotate(const V3 *v, const Matrix *m)
{
    V3 out = {
        v->x * m->right.x + v->y * m->up.x + v->z * m->at.x,
        v->x * m->right.y + v->y * m->up.y + v->z * m->at.y,
        v->x * m->right.z + v->y * m->up.z + v->z * m->at.z,
    };
    return out;
}

static inline V3 transform(const V3 *v, const Matrix *m)
{
    V3 out = rotate(v, m);
    out.x += m->pos.x;
    out.y += m->pos.y;
    out.z += m->pos.z;
    return out;
}

/* a, then b */
static void multiply(Matrix *out, const Matrix *a, const Matrix *b);
/* b182: does the shadow pass's flattened pose equal the normal pose times the shear it builds (mdlUpdateDrawState's
   identity: up row = -light.xz / light.y, 0.01)? phase 0 before its pose update (snapshot), 1 after it (plain update;
   11 the look-at pose), 2 after the pose is restored, 3 a shadow at alpha 0 (pose only). Every 16th frame. If 1 holds,
   the GE can draw the shadow from the body's bones with the shear as its world matrix. */
#ifdef P4_HW_PROFILE
int p4_shadow_probe = 0; /* b182-b185 diagnostic: 1 checks the shadow pose every 16th frame */
#else
#define p4_shadow_probe 0
#endif
/* b186: b185 on the PSP, every plain shadow pose (no look-at) was the body pose times the shear, to 1e-3. With
   p4_shadow_shear the shadow pass (census FIXES in mdlUpdateDrawState) poses the skeleton once, for the body, and
   draws the shadow from it: atomic models and world-space bones go through the shear (p4_shadow_shear_set). Look-at
   poses keep the game's own way (b187: blend tracks no longer do). 0: as b185. */
int p4_shadow_shear = 1;
static Matrix shadow_shear_copy __attribute__((aligned(16)));
static const Matrix *shadow_shear_m;
static unsigned shadow_shear_draws;
int p4_shadow_capsule = 1; /* b194: 0 original projected model, 1 projected capsule mask */
static unsigned capsule_draws, capsule_segments, capsule_fallbacks, capsule_rigid;
static unsigned capsule_alpha = 128;
static void capsule_report(unsigned frames);
static void capsule_begin(void);
static void capsule_end(void);
int p4_shadow_shear_on(void) { return p4_shadow_shear || p4_shadow_capsule; }
/* b192: look-at models drawn from the body pose too (census FIXES). mdlUpdateHierarchyPose slerps the stored look-at
   rotation toward its target by blend and keeps it; the game called it twice a tick (the shadow with the shear as
   parent, then the body). The one body call takes 1 - (1 - blend)^2: two steps, so a head turns as fast; once turned,
   the head points at the target without the shadow call's sheared one. 0: look-at shadows as b191. */
int p4_shadow_lookat = 1;
int p4_shadow_lookat_on(void) { return p4_shadow_lookat || p4_shadow_capsule; }
/* b403, the field shadow camera (Junes, Living Room: a 128x128 camera texture with the characters' silhouettes,
   blended over the floor by a quad; PSP b400 Junes: 2 characters 2.4 ms, 7 props 3.0 ms of our drawing a frame).
   p4_shadow_props 0: props (unskinned atomics) are not drawn into camera textures at all: no prop shadows (a look
   change, for A/B; b327's p4_probe_flags 64 did the same as a diagnostic). */
int p4_shadow_props = 1;
void p4_shadow_shear_set(const void *m)
{
    if (m) {
        memcpy(&shadow_shear_copy, m, sizeof shadow_shear_copy);
        shadow_shear_m = &shadow_shear_copy;
        capsule_begin();
        shadow_shear_draws++;
    } else {
        if (shadow_shear_m) capsule_end();
        shadow_shear_m = 0;
    }
}
void p4_shadow_shear_set_color(const void *m, unsigned alpha)
{
    capsule_alpha = alpha;
    p4_shadow_shear_set(m);
}
static Matrix *shadow_snap; /* heap, 8 KB: .bss must end below the data image */
static int shadow_snap_n, shadow_snap_ok;
static Matrix *shadow_pose, shadow_shear; /* b184: the shadow pose and its shear, checked against the restored pose */
static unsigned shadow_post_checked, shadow_post_match, shadow_post_bad;
static float shadow_post_worst;
static unsigned shadow_calls[4], shadow_checked[3], shadow_match[3], shadow_logged;
static float shadow_worst[3];
static float matrix_diff(const Matrix *a, const Matrix *b)
{
    const float *x = &a->right.x, *y = &b->right.x;
    float worst = 0;
    for (int k = 0; k < 16; k++) {
        if ((k & 3) == 3)
            continue;
        float d = fabsf(x[k] - y[k]) / (1 + fabsf(y[k]));
        if (!(d <= worst))
            worst = d == d ? d : 1e30f;
    }
    return worst;
}
void p4_shadow_check(void *hierarchy, const void *shear, int phase)
{
    const Hierarchy *h = hierarchy;
    int p = phase == 11 ? 1 : phase;
    if (p >= 0 && p < 4)
        shadow_calls[p]++;
    if (!p4_shadow_probe || !h || !h->matrices || (cache_frame & 15))
        return;
    int n = h->numNodes < 128 ? h->numNodes : 128;
    if (!shadow_snap && !(shadow_snap = memalign(16, 128 * sizeof *shadow_snap)))
        return;
    if (p == 0) {
        memcpy(shadow_snap, h->matrices, n * sizeof *shadow_snap);
        shadow_snap_n = n, shadow_snap_ok = 1;
        return;
    }
    if (p == 3 || !shadow_snap_ok || shadow_snap_n != n || !shear)
        return;
    if (!shadow_pose && !(shadow_pose = memalign(16, 128 * sizeof *shadow_pose)))
        return;
    if (p == 1) {
        memcpy(shadow_pose, h->matrices, n * sizeof *shadow_pose);
        shadow_shear = *(const Matrix *)shear;
    } else if (p == 2) {
        float post = 0;
        int bad = 0;
        for (int i = 0; i < n; i++) {
            Matrix want;
            multiply(&want, &h->matrices[i], &shadow_shear);
            float d = matrix_diff(&shadow_pose[i], &want);
            bad += !(d < 1e-3f);
            if (d > post)
                post = d;
        }
        shadow_post_checked++;
        shadow_post_match += post < 1e-3f;
        shadow_post_bad += bad;
        if (post > shadow_post_worst)
            shadow_post_worst = post;
    }
    float worst = 0;
    int worst_bone = 0, bad = 0, parked = 0;
    Matrix worst_want;
    for (int i = 0; i < n; i++) {
        Matrix want;
        if (p == 1)
            multiply(&want, &shadow_snap[i], (const Matrix *)shear);
        else
            want = shadow_snap[i];
        float d = matrix_diff(&h->matrices[i], &want);
        bad += !(d < 1e-3f);
        parked += !(fabsf(shadow_snap[i].pos.x) < 1e6f && fabsf(shadow_snap[i].pos.y) < 1e6f && fabsf(shadow_snap[i].pos.z) < 1e6f);
        if (d > worst)
            worst = d, worst_bone = i, worst_want = want;
    }
    int k = p == 1 ? (phase == 11 ? 2 : 0) : 1; /* 0 plain shadow pose, 1 restored, 2 look-at shadow pose */
    shadow_checked[k]++;
    shadow_match[k] += worst < 1e-3f;
    if (worst > shadow_worst[k])
        shadow_worst[k] = worst;
    if (worst >= 1e-3f && shadow_logged < 40) {
        shadow_logged++;
        /* b184: which bones differ, and how: the worst one's now / expected / snapshot (pos, then up x1000) */
        const Matrix *a = &h->matrices[worst_bone], *w = &worst_want, *b = &shadow_snap[worst_bone];
        p4_log("TRACE shadow check ph %d h %p n %d bad %d parked %d worst %d/1e6 bone %d now %d %d %d u %d %d %d want %d %d %d u %d %d %d snap %d %d %d\n",
               phase, hierarchy, n, bad, parked, (int)(worst > 1e3f ? 1e9f : worst * 1e6f), worst_bone, (int)a->pos.x, (int)a->pos.y, (int)a->pos.z,
               (int)(a->up.x * 1000), (int)(a->up.y * 1000), (int)(a->up.z * 1000), (int)w->pos.x, (int)w->pos.y, (int)w->pos.z, (int)(w->up.x * 1000),
               (int)(w->up.y * 1000), (int)(w->up.z * 1000), (int)b->pos.x, (int)b->pos.y, (int)b->pos.z);
    }
    if (p == 2)
        shadow_snap_ok = 0;
}
static void shadow_report(unsigned frames)
{
    capsule_report(frames);
    if (!p4_shadow_props) /* b403 */
        p4_log("field shadow props %d\n", p4_shadow_props);
    p4_log("shadow skip %d: %u calls per %u frames; shear %d: %u shadows\n", p4_shadow_skip_on, shadow_skips, frames, p4_shadow_shear,
           shadow_shear_draws), shadow_skips = 0, shadow_shear_draws = 0;
    p4_log("shadow pose vs restored x shear: checked %u match %u bad bones %u worst %d/1e6\n", shadow_post_checked, shadow_post_match,
           shadow_post_bad, (int)(shadow_post_worst > 1e3f ? 1e9f : shadow_post_worst * 1e6f));
    shadow_post_checked = shadow_post_match = shadow_post_bad = 0, shadow_post_worst = 0;
    p4_log("shadow probe %d per %u frames: calls before %u after %u restored %u invisible %u; checked/match/worst(1e-6) plain %u %u %d restored %u %u %d lookat %u %u %d\n",
           p4_shadow_probe, frames, shadow_calls[0], shadow_calls[1], shadow_calls[2], shadow_calls[3], shadow_checked[0], shadow_match[0],
           (int)(shadow_worst[0] > 1e3f ? 1e9f : shadow_worst[0] * 1e6f), shadow_checked[1], shadow_match[1],
           (int)(shadow_worst[1] > 1e3f ? 1e9f : shadow_worst[1] * 1e6f), shadow_checked[2], shadow_match[2],
           (int)(shadow_worst[2] > 1e3f ? 1e9f : shadow_worst[2] * 1e6f));
    memset(shadow_calls, 0, sizeof shadow_calls), memset(shadow_checked, 0, sizeof shadow_checked), memset(shadow_match, 0, sizeof shadow_match);
    memset(shadow_worst, 0, sizeof shadow_worst);
}
static void multiply(Matrix *out, const Matrix *a, const Matrix *b)
{
    out->right = rotate(&a->right, b);
    out->up = rotate(&a->up, b);
    out->at = rotate(&a->at, b);
    out->pos = transform(&a->pos, b);
}

/* ponytail: skinned on the CPU, every vertex every frame; the GE's 8 bone matrices need meshes split, when the device asks for it. */
static const V3 *skin_vertices_body(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, int normals);
static const V3 *skin_vertices(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, int normals)
{
    prof_begin(PROF_SKIN);
    const V3 *r = skin_vertices_body(g, skin, hierarchy, normals);
    prof_end(PROF_SKIN);
    return r;
}

static Matrix bones[MAX_BONES] __attribute__((aligned(16)));

/* bones[i] = skin-to-bone, then the bone's pose; returns how many, -1 when there are too many */
static int hierarchy_nodes_seen; /* the hierarchy of the geometry being built, for its log */
/* b155: a party member's head drawn as a line in battle, in some rounds (b150-b154: not the GE skin, the look-at, the
   scale hook, frameskip). Every bone matrix checked each frame: not finite, or a row length outside 0.01..100, is logged
   with the hierarchy's own matrix (first 24 cases). */
#ifdef P4_HW_PROFILE
int p4_bone_check = 0; /* b169: off by default. With the profiler on, hanim_scan_after re-scanned every recent bone matrix after
   every task: a dungeon corridor 108 ms -> 33 ms a frame (b163 on the PSP, frameskip on). */
#else
#define p4_bone_check 0
#endif
static unsigned bone_bad_logged;
static int bone_row_ok(const V3 *r)
{
    float l = r->x * r->x + r->y * r->y + r->z * r->z;
    return l == l && l > 1e-4f && l < 1e4f;
}
static int bone_finite(const Matrix *m)
{
    const float *f = &m->right.x;
    for (int k = 0; k < 16; k++)
        if (k % 4 != 3 && !(f[k] == f[k] && f[k] < 1e8f && f[k] > -1e8f))
            return 0;
    return 1;
}
static void bone_check(const void *skin_, const void *hierarchy_, int count);
static const void *bone_check_geometry;
int hanim_age(const void *h);
/* out = a x b (RenderWare rows: a's rows through b) on the VFPU: b's rows in M400, a's rows with w 0, 0, 0, 1 in
   M600, each row through E400 as guard_vfpu transforms points. 0 when a matrix is not 16-byte aligned. */
static int multiply_vfpu(Matrix *out, const Matrix *a, const Matrix *b)
{
    if (((unsigned)out | (unsigned)a | (unsigned)b) & 15)
        return 0;
    __asm__ volatile(
        "lv.q    C400, 0(%[b])\n lv.q C410, 16(%[b])\n lv.q C420, 32(%[b])\n lv.q C430, 48(%[b])\n"
        "lv.q    C600, 0(%[a])\n lv.q C610, 16(%[a])\n lv.q C620, 32(%[a])\n lv.q C630, 48(%[a])\n"
        "vzero.s S603\n vzero.s S613\n vzero.s S623\n vone.s S633\n"
        "vtfm4.q C700, E400, C600\n"
        "vtfm4.q C710, E400, C610\n"
        "vtfm4.q C720, E400, C620\n"
        "vtfm4.q C730, E400, C630\n"
        "sv.q    C700, 0(%[o])\n sv.q C710, 16(%[o])\n sv.q C720, 32(%[o])\n sv.q C730, 48(%[o])\n"
        : : [o] "r"(out), [a] "r"(a), [b] "r"(b) : "memory");
    return 1;
}
static void anim_drawn(const void *hierarchy);
static void bind_pose_check(const Hierarchy *hierarchy, int count);
extern int p4_frame_lazy;
static int matrix_invert(Matrix *out, const Matrix *m) /* RenderWare rows: p' = p R + pos */
{
    const V3 *r = &m->right, *u = &m->up, *a = &m->at;
    V3 c0 = { u->y * a->z - u->z * a->y, u->z * a->x - u->x * a->z, u->x * a->y - u->y * a->x }; /* up x at */
    float det = r->x * c0.x + r->y * c0.y + r->z * c0.z;
    if (!(fabsf(det) > 1e-12f))
        return 0;
    float k = 1.0f / det;
    V3 c1 = { a->y * r->z - a->z * r->y, a->z * r->x - a->x * r->z, a->x * r->y - a->y * r->x }; /* at x right */
    V3 c2 = { r->y * u->z - r->z * u->y, r->z * u->x - r->x * u->z, r->x * u->y - r->y * u->x }; /* right x up */
    memset(out, 0, sizeof *out);
    out->right = (V3){ c0.x * k, c1.x * k, c2.x * k };
    out->up = (V3){ c0.y * k, c1.y * k, c2.y * k };
    out->at = (V3){ c0.z * k, c1.z * k, c2.z * k };
    V3 p = rotate(&m->pos, out);
    out->pos = (V3){ -p.x, -p.y, -p.z };
    return 1;
}
static void probe_bind_pose(const Skin *skin, const Hierarchy *hierarchy, int count)
{
    Matrix pose0;
    multiply(&pose0, &skin->skinToBone[0], &hierarchy->matrices[0]); /* every bone becomes bone 0's skinning matrix */
    for (int i = 0; i < count; i++) {
        Matrix inv;
        if (matrix_invert(&inv, &skin->skinToBone[i]))
            multiply(&hierarchy->matrices[i], &inv, &pose0);
    }
}
static int skin_bones(const Skin *skin, const Hierarchy *hierarchy)
{
    if (sg_n) /* b845: bones[] is about to be another character's */
        sg_flush();
    MB_NEED(hierarchy); /* b840 */
    anim_drawn(hierarchy);
    hierarchy_nodes_seen = hierarchy->numNodes;
    int count = skin->numBones < hierarchy->numNodes ? skin->numBones : hierarchy->numNodes;
    if (count > MAX_BONES)
        return -1;
    if (p4_probe_bind_pose == 1 && count > 0)
        probe_bind_pose(skin, hierarchy, count);
    if (p4_probe_bind_pose == 7) /* b565: every bone parked, as the game hides a whole model */
        for (int i = 0; i < count; i++)
            hierarchy->matrices[i].pos.x = 2e7f;
    if ((p4_probe_bind_pose == 3 || p4_probe_bind_pose == 4) && count > 0) {
        union { unsigned u; float f; } bad = { .u = 0x7fc00000u }; /* NaN */
        hierarchy->matrices[count - 1].pos.x = p4_probe_bind_pose == 3 ? 2e7f : bad.f;
    }
    for (int i = 0; i < count; i++) {
        if (!p4_skin_vfpu || !multiply_vfpu(&bones[i], &skin->skinToBone[i], &hierarchy->matrices[i])) {
            skin_vfpu_unaligned += p4_skin_vfpu;
            multiply(&bones[i], &skin->skinToBone[i], &hierarchy->matrices[i]);
            continue;
        }
        if (p4_skin_vfpu_check) {
            Matrix ref;
            multiply(&ref, &skin->skinToBone[i], &hierarchy->matrices[i]);
            const float *x = &bones[i].right.x, *y = &ref.right.x;
            int differs = 0;
            for (int k = 0; k < 16; k++) {
                if ((k & 3) == 3)
                    continue;
                float d = fabsf(x[k] - y[k]) / (1 + fabsf(y[k]));
                if (!(d <= 1e-4f))
                    differs = 1;
                if (d > skin_vfpu_max_diff)
                    skin_vfpu_max_diff = d;
            }
            skin_vfpu_checks++;
            skin_vfpu_diffs += differs;
        }
    }
    if (p4_bone_check)
        bone_check(skin, hierarchy, count);
    if (count >= 8 && !(cache_frame & 31))
        bind_pose_check(hierarchy, count);
    return count;
}

/* b564 (issue #28: an NPC stuck in its A-pose after hours of play). In the bind pose every bone is the same rigid
   matrix (identity in local space, the model matrix in world space); a shrunk (zero-scale) or parked bone 0 is not
   that. Sampled every 32nd frame, one line per hierarchy and animation (addresses come back with new models), 64 at
   most: its age (frames since its last update, -1 not seen), the animation and time. */
static int matrix_sane(const Matrix *m);
static void bind_pose_check(const Hierarchy *hierarchy, int count)
{
    const float *a = &bones[0].right.x;
    if (!matrix_sane(&bones[0]) || !bone_row_ok(&bones[0].right) || !bone_row_ok(&bones[0].up) || !bone_row_ok(&bones[0].at))
        return;
    for (int i = 1; i < count; i++) {
        const float *b = &bones[i].right.x;
        for (int k = 0; k < 15; k++)
            if ((k & 3) != 3 && !(fabsf(a[k] - b[k]) <= (k < 12 ? 1e-3f : 1e-2f) * (1 + fabsf(a[k]))))
                return;
    }
    bind_pose_hits++;
    const unsigned *h = (const unsigned *)hierarchy;
    const char *interp = (const char *)h[8], *anim = interp ? *(const char **)interp : 0;
    static struct { const void *h, *anim; } seen[32];
    static unsigned next, lines;
    for (int i = 0; i < 32; i++)
        if (seen[i].h == hierarchy && seen[i].anim == anim)
            return;
    seen[next++ & 31].h = hierarchy, seen[(next - 1) & 31].anim = anim;
    if (lines++ >= 64)
        return;
    p4_log("bind pose: hierarchy %p flags %x nodes %d bones %d age %d interp %p anim %p time %d/%d ms lazy %d\n", hierarchy, hierarchy->flags,
           hierarchy->numNodes, count, hanim_age(hierarchy), interp, anim, interp ? (int)(*(const float *)(interp + 4) * 1000) : 0,
           anim ? (int)(*(const float *)(anim + 12) * 1000) : 0, p4_frame_lazy);
}

static void bone_check(const void *skin_, const void *hierarchy_, int count)
{
    const Skin *skin = skin_;
    const Hierarchy *hierarchy = hierarchy_;
    for (int i = 0; i < count; i++) {
        const Matrix *b = &bones[i], *h = &hierarchy->matrices[i];
        if (bone_finite(b) && bone_row_ok(&b->right) && bone_row_ok(&b->up) && bone_row_ok(&b->at))
            continue;
        bone_bad_count++;
        if (bone_bad_logged >= 24)
            continue;
        bone_bad_logged++;
        p4_log("TRACE bad bone geometry %p skin %p bones %d hierarchy %p age %d flags %x nodes %d bone %d/%d: hier right %d %d %d up %d %d %d at %d %d %d pos %d %d %d (x1000)\n",
               bone_check_geometry, (void *)skin, skin->numBones, (void *)hierarchy, hanim_age(hierarchy), hierarchy->flags, hierarchy->numNodes, i, count,
               (int)(h->right.x * 1000), (int)(h->right.y * 1000), (int)(h->right.z * 1000), (int)(h->up.x * 1000), (int)(h->up.y * 1000),
               (int)(h->up.z * 1000), (int)(h->at.x * 1000), (int)(h->at.y * 1000), (int)(h->at.z * 1000), (int)h->pos.x, (int)h->pos.y,
               (int)h->pos.z);
    }
}

/* b564 (issue #28): the CPU path is the fallback of a GE build the arena refused, so its buffer must not come from a
   full arena. Before b564 it was 768 KB taken on first use: with b529's arena full (largest free 9 KB) the model was
   drawn in its bind pose, an A-pose (PPSSPP, p4_probe_bind_pose 6: every model loaded after it). b565: no buffer of
   its own; positions and normals (n x 24 bytes: n Vertex3D units) are borrowed from the top of this frame's vertex
   pool half, as p4_flat_all's copies are (flat_taken): the GE reads the other half, nothing drawn points here, and the
   frame's end gives it back. The pool's peak use is ~17k of 62.5k units a half; room for the geometry's own draw is
   kept below it. Positions first, then normals of the same geometry in the same frame. */
static V3 *skin_tmp;
static const Geometry *skin_tmp_g;
static unsigned skin_tmp_frame;
static int skin_tmp_mark, skin_tmp_units;
static void skin_tmp_release(void) /* atomic_draw, once the atomic is drawn: given back unless a flat copy lies below */
{
    if (skin_tmp_g && skin_tmp_frame == cache_frame && flat_taken == skin_tmp_mark)
        flat_taken -= skin_tmp_units;
    skin_tmp_g = 0;
}
static const V3 *skin_vertices_body(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, int normals)
{
    bone_check_geometry = g;
    int n = g->numVertices;
    if (n > MAX_SKINNED || skin_bones(skin, hierarchy) < 0)
        return 0;
    if (!normals || skin_tmp_g != g || skin_tmp_frame != cache_frame) {
        if (vertex_used + 4096 + 2 * n > MAX_VERTICES) /* the units, and as many again for this geometry's draw */
            return 0;
        flat_taken += n;
        skin_tmp = (V3 *)(vertex_pool + vertex_cap - flat_taken);
        skin_tmp_g = g, skin_tmp_frame = cache_frame, skin_tmp_mark = flat_taken, skin_tmp_units = n;
    }
    V3 *out = skin_tmp + normals * n;
    const V3 *in = normals ? g->morphTarget->normals : g->morphTarget->verts;
    for (int i = 0; i < g->numVertices; i++) {
        if (skin->maxWeights == 1) { /* RenderWare leaves the single weight out of the stream */
            out[i] = normals ? rotate(&in[i], &bones[skin->indices[i][0]]) : transform(&in[i], &bones[skin->indices[i][0]]);
            continue;
        }
        V3 sum = { 0, 0, 0 };
        for (int w = 0; w < skin->maxWeights && w < 4 && skin->weights[i][w] > 0; w++) {
            V3 moved = normals ? rotate(&in[i], &bones[skin->indices[i][w]]) : transform(&in[i], &bones[skin->indices[i][w]]);
            float weight = skin->weights[i][w];
            sum.x += moved.x * weight;
            sum.y += moved.y * weight;
            sum.z += moved.z * weight;
        }
        out[i] = sum;
    }
    return out;
}

/* Skinning on the GE. Built once per geometry: each mesh's triangles in batches of at most 8 bones (the GE's bone
   matrices), every vertex with its weights for that batch's palette as u8 / 128 summing to 128 (the GE does not
   normalise them), UV, prelight, s8 normal when lit and the bind-pose position. Per frame only the bone matrices
   go to the GE, which skins positions and normals and lights them (bind_ge_light; unlit meshes get the material
   colour through the same path with no light). A skeleton whose sphere may leave the guard band stays on the CPU. */
int p4_ge_skin = 1; /* 0: every skinned atomic on the CPU, as b76 */
/* b390 p4_skin_wsplit: a batch's triangles drawn in groups by the weights they need (SkinGroup, skin_wsplit) */
typedef struct { int vtype, count, prim, nocol; unsigned colour; unsigned char *v; unsigned short *idx; } SkinGroup;
typedef struct { int mesh, bones, vtype, indices, vertices, wreal, rigid, strip_count; unsigned char palette[8]; unsigned char *v; unsigned short *idx, *src, *strip; int alpha[2]; GeCall call[2]; float uvs[4]; int ngroups, wslotv; SkinGroup *grp; } SkinBatch;
typedef struct { const Geometry *g; const V3 *verts; int vertices, lit, nrm, batches, nradius, packed, nmap; unsigned sample, frame, bytes, used[8], retry_at; SkinBatch *batch; float *radius, *box; unsigned short regroup[8]; float pack[4]; unsigned char *bone_map; float *bone_len; void *list; unsigned key[2]; /* b880 skin_disk_key, 0: none */ const void *off; int slot; /* b883 skin_pack.h: the packet it lies in, 0: its own memory; the packet's group */ } SkinGeometry;
enum { SKIN_GEOMETRIES = 64, SKIN_PALETTE = 8 };
static SkinGeometry *skin_cache; /* heap: .bss is full */
/* b385 p4_skin_guard_box: a bone whose sphere leaves the guard band is tested again with the box (bone space) round
   the vertices it carries. Each vertex is a weighted mean of its bones' images of it, each inside that bone's box, and
   the band is convex: every box inside means every vertex inside. b383 Velvet Room, Satan after a fusion: his blades
   made the spheres huge, every frame went to the CPU skin path (31 batches, ~12 ms) and nothing was ever cut. */
static unsigned skin_box_saved;
unsigned skin_box_saved_count(void) { unsigned n = skin_box_saved; skin_box_saved = 0; return n; }
static int skin_box_inside(float P[5][4], const Matrix *pose, const float *bx)
{
    if (!(bx[0] <= bx[3] && bx[1] <= bx[4] && bx[2] <= bx[5]))
        return 1; /* no vertex on this bone */
    if (!(bx[0] > -1e30f && bx[3] < 1e30f && bx[1] > -1e30f && bx[4] < 1e30f && bx[2] > -1e30f && bx[5] < 1e30f))
        return 0;
    for (int p = p4_guard_gnear ? 1 : 0; p < 5; p++) {
        float ax = P[p][0] * pose->right.x + P[p][1] * pose->right.y + P[p][2] * pose->right.z;
        float ay = P[p][0] * pose->up.x + P[p][1] * pose->up.y + P[p][2] * pose->up.z;
        float az = P[p][0] * pose->at.x + P[p][1] * pose->at.y + P[p][2] * pose->at.z;
        float least = P[p][0] * pose->pos.x + P[p][1] * pose->pos.y + P[p][2] * pose->pos.z + P[p][3];
        least += ax > 0 ? ax * bx[0] : ax * bx[3];
        least += ay > 0 ? ay * bx[1] : ay * bx[4];
        least += az > 0 ? az * bx[2] : az * bx[5];
        if (!(least > 0))
            return 0;
    }
    return 1;
}

/* b205 P3P-shaped skin vertices (P3P's battle frame: s16 positions and u16 UVs on every 3D draw). Position: s16 over
   the geometry's bind-pose box, pack = centre xyz and half extent s, the GE reading q / 32768; draw_skinned_ge folds
   p = centre + s q / 32768 into each bone matrix it sends (rotation x s, translation + rotation . centre). The
   skinned normal grows by s too: the GE divides its lighting dot products by the normal's length (PPSSPP's
   software GE, from hardware probes), so a uniform s does not change the light. UV: u16 over the batch's range,
   TEXSCALE/TEXOFFSET (batch uvs) mapping it back; the offset loses its whole part (skins bind GU_REPEAT), as a
   float24 offset of 100.3 would move texels. 8 bones lit: 36 -> 28 bytes a vertex, unlit 32 -> 24. */
int p4_skin_pack = 1; /* 0: float positions and UVs, as b204 */
/* b208 p4_skin_palette: at most this many bones a batch (1-8; the GE blends that many weights a vertex). A first
   triangle with more bones than the cap still starts a batch of its own. In the cache key. */
int p4_skin_palette = 8;
typedef struct { int uv, colour, normal, position, stride; } SkinLayout;
/* colour 0 (b391 p4_skin_nocolour): no 8888 colour; packed, the stride is then x2 (u16 the biggest element) */
/* colour: 0 none, 1 8888, 2 (b535, packed groups only) 16-bit: 5650, or 4444 when an alpha is below 255 */
static SkinLayout skin_layout_c(int bones, int lit, int packed, int colour)
{
    SkinLayout l;
    if (packed && colour == 2) { /* u8 weights, u16 UV, 16-bit colour, s8 normal, s16 position; stride x2 */
        l.uv = (bones + 1) & ~1;
        l.colour = l.uv + 4;
        l.normal = l.colour + 2;
        l.position = l.normal + (lit ? 4 : 0);
        l.stride = (l.position + 6 + 1) & ~1;
    } else if (packed) { /* GE order u8 weights, u16 UV, 8888 colour, s8 normal, s16 position; each at its own size, stride x4 */
        l.uv = (bones + 1) & ~1;
        l.colour = colour ? (l.uv + 4 + 3) & ~3 : -1;
        l.normal = colour ? l.colour + 4 : l.uv + 4;
        l.position = l.normal + (lit ? 4 : 0);
        l.stride = colour ? (l.position + 6 + 3) & ~3 : (l.position + 6 + 1) & ~1;
    } else {
        l.uv = (bones + 3) & ~3;
        l.colour = colour ? l.uv + 8 : -1;
        l.normal = l.uv + 8 + (colour ? 4 : 0);
        l.position = l.normal + (lit ? 4 : 0);
        l.stride = l.position + 12;
    }
    return l;
}
static SkinLayout skin_layout(int bones, int lit, int packed)
{
    return skin_layout_c(bones, lit, packed, 1);
}
/* a batch vertex's bind position and UV as floats (pack 0: stored as floats) */
static void skin_vertex_read(const unsigned char *in, const SkinLayout *l, const float *pack, const float *uvs, V3 *bind, float uv[2])
{
    if (!pack) {
        memcpy(bind, in + l->position, 12);
        memcpy(uv, in + l->uv, 8);
        return;
    }
    short q[3];
    unsigned short t[2];
    memcpy(q, in + l->position, 6);
    memcpy(t, in + l->uv, 4);
    float k = pack[3] * (1.0f / 32768);
    *bind = (V3){ pack[0] + q[0] * k, pack[1] + q[1] * k, pack[2] + q[2] * k };
    uv[0] = t[0] * (1.0f / 32768) * uvs[0] + uvs[2];
    uv[1] = t[1] * (1.0f / 32768) * uvs[1] + uvs[3];
}
static inline int clamp_round(float x, int lo, int hi)
{
    if (!(x > lo)) return lo; /* NaN too */
    if (!(x < hi)) return hi;
    return (int)lrintf(x);
}

/* the bones a vertex hangs from, with their weights (RenderWare leaves a single weight out of the stream) */
static int vertex_bones(const Skin *skin, int nbones, int i, unsigned char bone[4], float weight[4]);
static const unsigned char *vertex_bone_map; /* b254: set while a far skin entry is built (bone_lod.h) */
static int vertex_bones_raw(const Skin *skin, int nbones, int i, unsigned char bone[4], float weight[4])
{
    if (skin->maxWeights == 1) {
        bone[0] = skin->indices[i][0];
        weight[0] = 1;
        return bone[0] < nbones;
    }
    int n = 0;
    for (int k = 0; k < skin->maxWeights && k < 4; k++)
        if (skin->weights[i][k] > 0 && skin->indices[i][k] < nbones) {
            bone[n] = skin->indices[i][k];
            weight[n++] = skin->weights[i][k];
        }
    return n;
}
static int vertex_bones(const Skin *skin, int nbones, int i, unsigned char bone[4], float weight[4])
{
    int n = vertex_bones_raw(skin, nbones, i, bone, weight);
    if (!vertex_bone_map)
        return n;
    int m = 0; /* each weight to its kept bone; weights that land on one bone are summed */
    for (int k = 0; k < n; k++) {
        unsigned char b = vertex_bone_map[bone[k]];
        int s = 0;
        while (s < m && bone[s] != b)
            s++;
        if (s < m)
            weight[s] += weight[k];
        else
            bone[m] = b, weight[m++] = weight[k];
    }
    return m;
}

static void sk_free(void *list);
static void skin_free(SkinGeometry *e)
{
    sk_free(e->list), e->list = 0;
    if (e->off) { /* b883: all of it in the pack's group */
        memset(e, 0, sizeof *e);
        return;
    }
    for (int b = 0; b < e->batches; b++) {
        SkinBatch *k = &e->batch[b];
        for (int i = 0; i < k->ngroups; i++)
            free(k->grp[i].v), free(k->grp[i].prim == GU_TRIANGLE_STRIP ? k->grp[i].idx : 0);
        free(k->grp), free(k->v), free(k->src), free(k->strip);
    }
    free(e->batch);
    free(e->radius);
    free(e->box);
    free(e->bone_map), free(e->bone_len);
    skin_ge_bytes -= e->bytes;
    memset(e, 0, sizeof *e);
}

/* one batch: the triangles in tri (corner indices), their own vertex numbering */
/* b209 p4_skin_strip: each GE batch's triangle list also as one triangle strip (greedy: from a triangle, on through the
   neighbour across the last edge while its winding fits the strip's alternation), strips joined by zero-area
   triangles (repeat the last index and the next first one, plus one more when the next must start on an even
   index). The GE then reads ~1 index a triangle, not 3 (b206: indices ~2.9x the vertices); whether it also
   transforms fewer vertices is the device's question. The strip is unrolled and compared with the list (same
   triangles, same winding) before it is kept; idx stays the list for the CPU paths and checks. In the cache key. */
#ifdef P4_HW_PROFILE
int p4_strip_why = 0, p4_strip_check = 0;
#else
#define p4_strip_why 0
#define p4_strip_check 0
#endif
/* b250 p4_strip_pack 1: a batch whose index list is in p4strips.bin takes its strips from there instead of building
   one (tools/psp_strips.py: swaps, both ends, several runs: ~1.8 indices a triangle joined against ~2.33, and no
   build time when a party appears). The file is only a hint: sp_same compares what the strips draw with the batch's
   list (same corners, same winding, same multiplicity) and a batch that is not found or fails takes skin_stripify.
   Always on; without p4strips.bin every batch takes skin_stripify. */
#include "strippack.h"
#include "paths.h"
#define STRIP_PACK_FILE p4_path("p4strips.bin") /* b321: the launch folder */
enum { PACK_WINDOW = 16384 }; /* a batch's entry is ~2 bytes a triangle; a geometry's entries lie together in the file */
static SpEntry *pack_index;
static int pack_state; /* 0 not tried, 1 loaded, -1 no usable file */
static unsigned short *pack_window;
static unsigned pack_window_at;
static int pack_window_bytes;
static int pack_load(void)
{
    if (pack_state)
        return pack_state > 0;
    pack_state = -1;
    unsigned head[4] = { 0 };
    pack_fd = sceIoOpen(STRIP_PACK_FILE, PSP_O_RDONLY, 0);
    if (pack_fd < 0 || sceIoRead(pack_fd, head, sizeof head) != sizeof head || head[0] != SP_MAGIC || head[1] != SP_VERSION || !head[2] ||
        head[2] > 1u << 20 || head[3] != 16 + head[2] * sizeof(SpEntry)) {
        p4_log("strip pack: no usable %s (open %x magic %x version %u count %u)\n", STRIP_PACK_FILE, (unsigned)pack_fd, head[0], head[1], head[2]);
    } else {
        int bytes = head[2] * sizeof(SpEntry);
        pack_index = malloc(bytes);
        pack_window = memalign(64, PACK_WINDOW);
        if (pack_index && pack_window && sceIoRead(pack_fd, pack_index, bytes) == bytes) {
            sceIoClose(pack_fd), pack_fd = -1;
            pack_count = head[2];
            pack_state = 1;
            p4_log("strip pack: %d batches, index %d bytes\n", pack_count, bytes);
            return 1;
        }
        p4_log("strip pack: index of %d bytes not read\n", bytes);
        free(pack_index), free(pack_window), pack_index = 0, pack_window = 0;
    }
    if (pack_fd >= 0)
        sceIoClose(pack_fd);
    pack_fd = -1;
    return 0;
}
/* bytes of the file through one window; 0 when they cannot be had */
static const unsigned short *pack_bytes(unsigned offset, int bytes)
{
    if (bytes > PACK_WINDOW || (offset & 1))
        return 0;
    if (offset < pack_window_at || offset + bytes > pack_window_at + pack_window_bytes) {
        pack_window_bytes = 0;
        /* b263: the handle is held only for this read. Held between reads it was the one handle too many: from
           b252 the save check's sceIoOpen failed with 80020320 (too many open files) while audio streams were open. */
        if (pack_fd < 0 && (pack_fd = sceIoOpen(STRIP_PACK_FILE, PSP_O_RDONLY, 0)) < 0)
            return 0;
        int got = sceIoLseek32(pack_fd, offset, PSP_SEEK_SET) == (int)offset ? sceIoRead(pack_fd, pack_window, PACK_WINDOW) : -1;
        sceIoClose(pack_fd), pack_fd = -1;
        pack_window_at = offset;
        pack_window_bytes = got > 0 ? got : 0;
        if (pack_window_bytes < bytes)
            return 0;
    }
    return (const unsigned short *)((const char *)pack_window + (offset - pack_window_at));
}
/* the file's entry for a batch's index list (u16 strips, total, lengths, indices), or 0 */
static const unsigned short *pack_entry(const unsigned short *list, int corners)
{
    if (!pack_load())
        return 0;
    const SpEntry *e = sp_find(pack_index, pack_count, sp_key(list, corners), corners);
    const unsigned short *head = e ? pack_bytes(e->offset, 4) : 0;
    int words = head ? sp_entry_words(head) : 0;
    return words ? pack_bytes(e->offset, words * 2) : 0;
}
/* a growing byte buffer (skin_disk.h writes its files with it) */
typedef struct { unsigned char *data; int size, cap; } MkBuf;
static void mk_put(MkBuf *b, const void *p, int n)
{
    if (!b->data && b->cap < 0)
        return;
    if (b->size + n > b->cap) {
        int cap = (b->size + n) * 2 + 256;
        unsigned char *grown = realloc(b->data, cap);
        if (!grown) {
            free(b->data), b->data = 0, b->cap = -1;
            return;
        }
        b->data = grown, b->cap = cap;
    }
    memcpy(b->data + b->size, p, n);
    b->size += n;
}
typedef struct { unsigned key; int tri; } StripEdge;
static int strip_edge_cmp(const void *a, const void *b)
{
    unsigned x = ((const StripEdge *)a)->key, y = ((const StripEdge *)b)->key;
    return x < y ? -1 : x > y;
}
static unsigned strip_key(int a, int b) { return a < b ? (unsigned)a << 16 | b : (unsigned)b << 16 | a; }
/* a triangle by its corners, rotated so the smallest comes first (keeps the winding) */
static unsigned long long strip_canon(int a, int b, int c)
{
    if (b < a && b < c) { int t = a; a = b; b = c; c = t; }
    else if (c < a && c < b) { int t = c; c = b; b = a; a = t; }
    return (unsigned long long)a << 32 | (unsigned long long)b << 16 | (unsigned)c;
}
static int strip_ull_cmp(const void *a, const void *b)
{
    unsigned long long x = *(const unsigned long long *)a, y = *(const unsigned long long *)b;
    return x < y ? -1 : x > y;
}
typedef struct { int *t, n, cap; } StripHeap; /* b213: min-heap of triangle numbers */
static int strip_heap_push(StripHeap *h, int t)
{
    if (h->n == h->cap) {
        int cap = h->cap * 2 + 64, *grown = realloc(h->t, cap * sizeof *grown);
        if (!grown)
            return 0;
        h->t = grown, h->cap = cap;
    }
    int i = h->n++;
    for (; i && h->t[(i - 1) / 2] > t; i = (i - 1) / 2)
        h->t[i] = h->t[(i - 1) / 2];
    h->t[i] = t;
    return 1;
}
static void strip_heap_pop(StripHeap *h)
{
    int last = h->t[--h->n], i = 0;
    for (;;) {
        int c = 2 * i + 1;
        if (c >= h->n)
            break;
        if (c + 1 < h->n && h->t[c + 1] < h->t[c])
            c++;
        if (h->t[c] >= last)
            break;
        h->t[i] = h->t[c], i = c;
    }
    if (h->n)
        h->t[i] = last;
}
/* b213: triangle t is used: each unused neighbour has one unused neighbour fewer per shared edge */
static int strip_take(int t, const StripEdge *edges, const int *range, const unsigned char *used, int *count, StripHeap *heap)
{
    for (int k = 0; k < 3; k++)
        for (int e = range[t * 6 + k * 2]; e < range[t * 6 + k * 2 + 1]; e++) {
            int u = edges[e].tri;
            if (u == t || used[u])
                continue;
            if (--count[u] < 4 && !strip_heap_push(&heap[count[u]], u))
                return 0;
        }
    return 1;
}
/* out: strip indices (room for 6 n + 6: b229, a strip of one triangle and its join take 6; 5 n + 4 overran the heap on
   batches of lone triangles and crashed the PSP in free() as a battle loaded); returns their count, or 0 when it does not check out. slow: b209's linear
   start search (the reference for p4_strip_check); else (b213) per-triangle counts of unused neighbours in buckets
   0..3 give the same choice (fewest, then the lowest triangle number) without rescanning every triangle per strip:
   b212 on the PSP, 10 characters' strips 6.7-7.9 s. */
static int skin_stripify_body(const unsigned short *list, int corners, unsigned short *out, int slow);
static unsigned stripify_us, wsplit_us; /* b513: what a skin build spends on strips and weight groups (SKINC) */
static int skin_stripify(const unsigned short *list, int corners, unsigned short *out, int slow)
{
    unsigned t0 = sceKernelGetSystemTimeLow();
    int r = skin_stripify_body(list, corners, out, slow);
    stripify_us += sceKernelGetSystemTimeLow() - t0;
    return r;
}
static int skin_stripify_body(const unsigned short *list, int corners, unsigned short *out, int slow)
{
    int n = corners / 3, m = 0, len = 0;
    StripEdge *edges = malloc(n * 3 * sizeof *edges);
    unsigned char *used = calloc(n ? n : 1, 1);
    unsigned long long *want = malloc(n * sizeof *want), *got = malloc(n * sizeof *got);
    if (!edges || !used || !want || !got) {
        free(edges), free(used), free(want), free(got);
        return 0;
    }
    for (int t = 0; t < n; t++) {
        const unsigned short *c = list + t * 3;
        if (c[0] == c[1] || c[1] == c[2] || c[0] == c[2]) { /* draws nothing: left out */
            used[t] = 1;
            continue;
        }
        want[m++] = strip_canon(c[0], c[1], c[2]);
        for (int k = 0; k < 3; k++)
            edges[(t * 3 + k)] = (StripEdge){ strip_key(c[k], c[(k + 1) % 3]), t };
    }
    int ne = 0;
    for (int t = 0; t < n; t++)
        if (!used[t])
            for (int k = 0; k < 3; k++)
                edges[ne++] = edges[t * 3 + k];
    qsort(edges, ne, sizeof *edges, strip_edge_cmp);
    /* b213: each triangle's edges as ranges of the sorted edges, its unused-neighbour count, buckets by count */
    int *range = slow ? 0 : malloc((n ? n : 1) * 6 * sizeof *range), *count = slow ? 0 : malloc((n ? n : 1) * sizeof *count);
    StripHeap heap[4] = { { 0 } };
    if (!slow && (!range || !count))
        slow = 1;
    for (int t = 0; t < n && !slow; t++) {
        count[t] = 0;
        if (used[t])
            continue;
        for (int k = 0; k < 3; k++) {
            const unsigned short *c = list + t * 3;
            StripEdge key = { strip_key(c[k], c[(k + 1) % 3]), 0 }, *hit = bsearch(&key, edges, ne, sizeof *edges, strip_edge_cmp);
            while (hit && hit > edges && hit[-1].key == key.key)
                hit--;
            range[t * 6 + k * 2] = hit ? hit - edges : 0;
            for (; hit && hit < edges + ne && hit->key == key.key; hit++)
                count[t] += hit->tri != t;
            range[t * 6 + k * 2 + 1] = hit ? hit - edges : 0;
        }
        if (count[t] < 4 && !strip_heap_push(&heap[count[t]], t))
            slow = 1;
    }
    for (;;) {
        /* start where the fewest unused neighbours are (an edge of what is left), so strips do not cut it in two */
        int start = -1, fewest = 4;
        for (int b = 0; !slow && b < 4 && start < 0; b++) { /* stale entries (used, or moved to a lower bucket) go */
            while (heap[b].n && (used[heap[b].t[0]] || count[heap[b].t[0]] != b))
                strip_heap_pop(&heap[b]);
            if (heap[b].n)
                start = heap[b].t[0];
        }
        for (int t = 0; slow && t < n && fewest > 0; t++) {
            if (used[t])
                continue;
            int free_n = 0;
            for (int k = 0; k < 3; k++) {
                const unsigned short *c = list + t * 3;
                StripEdge key = { strip_key(c[k], c[(k + 1) % 3]), 0 }, *hit = bsearch(&key, edges, ne, sizeof *edges, strip_edge_cmp);
                while (hit && hit > edges && hit[-1].key == key.key)
                    hit--;
                for (; hit && hit < edges + ne && hit->key == key.key; hit++)
                    free_n += hit->tri != t && !used[hit->tri];
            }
            if (free_n < fewest)
                fewest = free_n, start = t;
        }
        if (start < 0)
            break;
        const unsigned short *c = list + start * 3;
        int v[3] = { c[0], c[1], c[2] }, best = 0;
        for (int r = 0; r < 3 && !best; r++) { /* a rotation whose last edge leads on */
            int p = c[(r + 1) % 3], q = c[(r + 2) % 3];
            StripEdge key = { strip_key(p, q), 0 }, *hit = bsearch(&key, edges, ne, sizeof *edges, strip_edge_cmp);
            while (hit && hit > edges && hit[-1].key == key.key)
                hit--;
            for (; hit && hit < edges + ne && hit->key == key.key && !best; hit++)
                if (hit->tri != start && !used[hit->tri])
                    best = 1, v[0] = c[r], v[1] = p, v[2] = q;
        }
        used[start] = 1;
        if (!slow && !strip_take(start, edges, range, used, count, heap))
            break; /* out of memory: the check below fails and the batch stays a list */
        if (len) { /* join: zero-area triangles, the next strip starting on an even index */
            out[len] = out[len - 1], len++;
            out[len++] = v[0];
            if (len & 1)
                out[len++] = v[0];
        }
        int first = len;
        out[len++] = v[0], out[len++] = v[1], out[len++] = v[2];
        for (;;) {
            int p = out[len - 2], q = out[len - 1], odd = (len - 2 - first) & 1, next = -1, r = 0;
            StripEdge key = { strip_key(p, q), 0 }, *hit = bsearch(&key, edges, ne, sizeof *edges, strip_edge_cmp);
            while (hit && hit > edges && hit[-1].key == key.key)
                hit--;
            for (; hit && hit < edges + ne && hit->key == key.key && next < 0; hit++) {
                if (used[hit->tri])
                    continue;
                const unsigned short *u = list + hit->tri * 3;
                int third = u[0] != p && u[0] != q ? u[0] : u[1] != p && u[1] != q ? u[1] : u[2];
                /* triangle number len - 2 - first of the strip: even (p, q, r), odd (q, p, r) */
                unsigned long long need = odd ? strip_canon(q, p, third) : strip_canon(p, q, third);
                if (need == strip_canon(u[0], u[1], u[2]))
                    next = hit->tri, r = third;
            }
            if (next < 0)
                break;
            used[next] = 1;
            out[len++] = r;
            if (!slow && !strip_take(next, edges, range, used, count, heap))
                break;
        }
    }
    /* unroll and compare */
    int k = 0, ok = 1;
    for (int i = 0; i + 2 < len && ok; i++) {
        int a = out[i], b = out[i + 1], c = out[i + 2];
        if (a == b || b == c || a == c)
            continue;
        if (k >= m)
            ok = 0;
        else
            got[k++] = i & 1 ? strip_canon(b, a, c) : strip_canon(a, b, c);
    }
    if (ok && k == m) {
        qsort(want, m, sizeof *want, strip_ull_cmp);
        qsort(got, k, sizeof *got, strip_ull_cmp);
        ok = !memcmp(want, got, m * sizeof *want);
    } else
        ok = 0;
    free(edges), free(used), free(want), free(got), free(range), free(count);
    for (int b = 0; b < 4; b++)
        free(heap[b].t);
    if (!ok)
        strip_failed++;
    return ok ? len : 0;
}

static const V3 *weld_verts;
static int weld_cmp(const void *a, const void *b) /* by position bits, then index (stable: the first is the lowest) */
{
    int i = *(const int *)a, j = *(const int *)b, c = memcmp(&weld_verts[i], &weld_verts[j], sizeof *weld_verts);
    return c ? c : i - j;
}

/* b390 p4_skin_wsplit: the GE blends every weight a VTYPE names, zeros too (b206 battle: ~1.1 nonzero of ~6.2
   blended a vertex). A triangle whose corners use only slots 0..c-1 is drawn with GU_WEIGHTS(c): the batch's
   triangles go into groups by c, each with its own vertex copy at that stride, one PRIM each, the same bone
   matrices. Groups under WS_MIN triangles join the next bigger group (a PRIM costs words and GE setup). b->v and
   b->idx stay for the CPU path, the env pass and p4_skin_diff; the groups cost extra memory (logged). */
/* b391, as Burnout Legends draws its skins (one VTYPE: u8 weights, u16 UV, s8 normal, s16 position, no colour, no
   index; a PRIM a strip). Both go into the same GE copy as the weight groups (with wsplit 0: one group, every weight).
   p4_skin_nocolour: a lit batch whose vertex colours are all 0xff000000 drops them (4 bytes a vertex); the GE takes
   the ambient material from AMC/AMA instead, set to that value around the draw (CMAT is GU_AMBIENT).
   p4_skin_flat: each group's vertices written in strip order and drawn without an index list. */
int p4_skin_wsplit = 2, p4_skin_nocolour = 1, p4_skin_flat = 1; /* b400: on by the user's choice; wsplit 2 (PSP Entrance, everything flat + double lists: 50.5 -> 42.5 ms). b399: off. b398: nocolour and flat on (PSP b396 Entrance: CPU -5 ms; originals dropped) */
/* b398 p4_skin_drop_original: once a batch has its GE groups, free its original vertices, indices and strip (the static
   lists free theirs the same way, sl_flatten). Their rare other readers then skip the batch: the CPU path (bones with a
   non-finite matrix, p4_skin_split 2), the GE env pass (p4_matfx_env_ge) and p4_skin_diff. Counted as skin_cpu_dropped. */
int p4_skin_drop_original = 1;
/* b880 p4_skin_nostrip (profile builds, p4_skin_disk 0): 1 builds the weight groups without strips, to measure what strips
   cost a build and save the GE; with p4_skin_flat 0 an indexed triangle list, as before b209 */
#if defined P4_HW_PROFILE || defined P4_LIGHT_PROF
int p4_skin_nostrip = 0;
#else
#define p4_skin_nostrip 0
#endif
#ifdef P4_HW_PROFILE
int p4_skin_census = 1; /* b413: SKINC lines, see skin_geometry's end */
#elif defined P4_LIGHT_PROF
int p4_skin_census = 0;
#else
#define p4_skin_census 0
#endif
static unsigned skin_dropped_bytes, skin_cpu_dropped;
/* b565 census of CPU skinning. Whole atomics on the CPU (skin_vertices), by why the GE path did not take them; and
   batches of GE-skinned atomics drawn by skin_batch_cpu: a bone beyond the guard band (the CPU cuts the triangles),
   a parked / NaN bone (the CPU drops its triangles), or every palette bone parked (nothing to draw). */
enum { CW_GE_OFF, CW_ENV, CW_BONES, CW_NO_SLOT, CW_TOO_BIG, CW_SCRATCH, CW_BUILD_FAILED, CW_RADIUS, CW_GUARD, CW_N };
static int skin_why_now;
static unsigned skin_cpu_why[CW_N], skin_cpu_verts, skin_batch_guard, skin_batch_parked, skin_batch_hidden;
enum { WS_MIN = 8 };
static unsigned ws_batches, ws_groups, ws_bytes, ws_before, ws_after, ws_nocol, ws_flat;
/* b406 p4_wsplit3_census: what a p4_skin_wsplit 3 would give, counted when batches are built. Mode 3: each group of
   triangles gets its own slots, only the bones it uses (its mask over the batch palette), so GU_WEIGHTS(bits of the
   mask) whatever slots they held; before each group the GE takes the bones not already in a slot below that count
   (12 words each, every frame). Groups by exact mask, the biggest first; a bone already in one of the group's low
   slots stays. Logged next to the "skin wsplit" line: weights x vertices (compare with its "-> after") and uploads. */
#ifdef P4_HW_PROFILE
int p4_wsplit3_census = 0;
#else
#define p4_wsplit3_census 0
#endif
static unsigned w3_batches, w3_groups, w3_weights, w3_uploads, w3_tris;
static void wsplit3_census(const SkinBatch *b, const SkinLayout *lo, int bones, int *stamp)
{
    int ntri = b->indices / 3;
    unsigned char *vmask = malloc(b->vertices);
    if (!vmask)
        return;
    for (int i = 0; i < b->vertices; i++) {
        const unsigned char *w = b->v + lo->stride * i;
        unsigned m = 0;
        for (int s = 0; s < bones; s++)
            if (w[s])
                m |= 1u << s;
        vmask[i] = m ? m : 1;
    }
    unsigned count[256] = { 0 };
    for (int t = 0; t < ntri; t++)
        count[vmask[b->idx[3 * t]] | vmask[b->idx[3 * t + 1]] | vmask[b->idx[3 * t + 2]]]++;
    int slot[8];
    for (int s = 0; s < 8; s++)
        slot[s] = s < bones ? s : -1; /* the batch palette as mode 2 loads it */
    for (;;) {
        int m = -1;
        for (int k = 1; k < 256; k++)
            if (count[k] && (m < 0 || count[k] > count[m]))
                m = k;
        if (m < 0)
            break;
        int k = __builtin_popcount(m), used = 0;
        for (int i = 0; i < b->vertices; i++)
            stamp[i] = 0;
        for (int t = 0; t < ntri; t++)
            if ((vmask[b->idx[3 * t]] | vmask[b->idx[3 * t + 1]] | vmask[b->idx[3 * t + 2]]) == m)
                for (int j = 0; j < 3; j++)
                    if (!stamp[b->idx[3 * t + j]])
                        stamp[b->idx[3 * t + j]] = 1, used++;
        w3_weights += (unsigned)(k * used);
        w3_tris += count[m];
        unsigned placed = 0; /* the mask's bones already in a slot below k */
        for (int s = 0; s < k; s++)
            if (slot[s] >= 0 && (m >> slot[s] & 1))
                placed |= 1u << slot[s];
        for (int bone = 0, s = 0; bone < 8; bone++) {
            if (!(m >> bone & 1) || (placed >> bone & 1))
                continue;
            while (s < k && slot[s] >= 0 && (m >> slot[s] & 1))
                s++;
            if (s < k)
                slot[s] = bone, w3_uploads++, s++;
        }
        w3_groups++;
        count[m] = 0;
    }
    w3_batches++;
    free(vmask);
}

static int skin_wsplit(SkinGeometry *e, SkinBatch *b)
{
    int bones = b->bones, ntri = b->indices / 3;
    if (ntri < 1 || (bones < 2 && !p4_skin_nocolour && !p4_skin_flat))
        return 0;
    SkinLayout lo = skin_layout(bones, e->nrm, e->packed);
    /* b395: any one colour for the whole batch, lit or not (census: 98-100% of skinned vertices); the GE takes it
       from AMC/AMA, as the ambient material when lit (CMAT GU_AMBIENT) and as the colour when not */
    int nocol = p4_skin_nocolour != 0, flat = p4_skin_flat != 0;
    unsigned first = 0;
    memcpy(&first, b->v + lo.colour, 4);
    for (int i = 1; i < b->vertices && nocol; i++) {
        unsigned colour;
        memcpy(&colour, b->v + lo.stride * i + lo.colour, 4);
        nocol = colour == first;
    }
    unsigned char *need = malloc(b->vertices + ntri), *tc = need + b->vertices;
    int *map = malloc(b->vertices * sizeof *map);
    unsigned short *list = malloc(b->indices * sizeof *list);
    if (!need || !map || !list) {
        free(need), free(map), free(list);
        return 0;
    }
    for (int i = 0; i < b->vertices; i++) {
        const unsigned char *w = b->v + lo.stride * i;
        int c = 1;
        for (int s = 0; s < bones; s++)
            if (w[s])
                c = s + 1;
        need[i] = c;
    }
    if (p4_wsplit3_census)
        wsplit3_census(b, &lo, bones, map);
    int count[9] = { 0 }, dest[9];
    for (int t = 0; t < ntri; t++) {
        int c = need[b->idx[3 * t]];
        if (need[b->idx[3 * t + 1]] > c) c = need[b->idx[3 * t + 1]];
        if (need[b->idx[3 * t + 2]] > c) c = need[b->idx[3 * t + 2]];
        if (!p4_skin_wsplit)
            c = bones;
        tc[t] = c, count[c]++;
    }
    int top = bones;
    while (!count[top])
        top--;
    for (int c = 0; c <= 8; c++)
        dest[c] = c;
    for (int c = top - 1, above = top; c >= 1; c--) {
        if (!count[c])
            continue;
        if (count[c] < WS_MIN)
            dest[c] = above, count[above] += count[c], count[c] = 0;
        else
            above = c;
    }
    int groups = 0;
    for (int c = 1; c <= top; c++)
        groups += count[c] != 0;
    SkinGroup *grp = groups > 1 || top < bones || nocol || flat ? calloc(groups, sizeof *grp) : 0;
    int ok = grp != 0, k = 0, bytes = 0;
    unsigned after = 0;
    for (int c = 1; c <= top && ok; c++) {
        if (!count[c])
            continue;
        SkinGroup *gr = &grp[k++];
        int n = 0, used = 0;
        for (int i = 0; i < b->vertices; i++)
            map[i] = -1;
        for (int t = 0; t < ntri; t++)
            if (dest[tc[t]] == c)
                for (int j = 0; j < 3; j++) {
                    int vi = b->idx[3 * t + j];
                    if (map[vi] < 0)
                        map[vi] = used++;
                    list[n++] = map[vi];
                }
        int c16 = !nocol && e->packed, opaque = 1; /* b535: a group that keeps colours keeps them as 16-bit */
        for (int i = 0; c16 && i < b->vertices; i++)
            if (map[i] >= 0 && b->v[lo.stride * i + lo.colour + 3] != 255)
                opaque = 0;
        SkinLayout ln = skin_layout_c(c, e->nrm, e->packed, nocol ? 0 : c16 ? 2 : 1);
        int size = ln.stride * used + n * 2;
        if (!(gr->v = memalign(16, size))) {
            ok = 0;
            break;
        }
        for (int i = 0; i < b->vertices; i++) {
            if (map[i] < 0)
                continue;
            const unsigned char *in = b->v + lo.stride * i;
            unsigned char *out = gr->v + ln.stride * map[i];
            memset(out, 0, ln.stride);
            memcpy(out, in, c); /* the slots above c are zero for these corners */
            memcpy(out + ln.uv, in + lo.uv, e->packed ? 4 : 8);
            if (c16) { /* GE 8888 (R low) -> 5650 / 4444, rounded */
                const unsigned char *k = in + lo.colour;
                unsigned short h = opaque ? (unsigned short)((k[0] * 31 + 127) / 255 | (k[1] * 63 + 127) / 255 << 5 | (k[2] * 31 + 127) / 255 << 11)
                                          : (unsigned short)((k[0] * 15 + 127) / 255 | (k[1] * 15 + 127) / 255 << 4 |
                                                             (k[2] * 15 + 127) / 255 << 8 | (k[3] * 15 + 127) / 255 << 12);
                memcpy(out + ln.colour, &h, 2);
            } else if (!nocol)
                memcpy(out + ln.colour, in + lo.colour, 4);
            if (e->nrm)
                memcpy(out + ln.normal, in + lo.normal, 4);
            memcpy(out + ln.position, in + lo.position, e->packed ? 6 : 12);
        }
        gr->idx = (unsigned short *)(gr->v + ln.stride * used);
        memcpy(gr->idx, list, n * 2);
        gr->prim = GU_TRIANGLES, gr->count = n, gr->nocol = nocol, gr->colour = first;
        gr->vtype = (b->vtype & ~GU_WEIGHTS_BITS & ~(nocol || c16 ? GU_COLOR_BITS : 0)) | GU_WEIGHTS(c) |
                    (c16 ? (opaque ? GU_COLOR_5650 : GU_COLOR_4444) : 0);
        int strip_bytes = 0;
        if (n >= 6 && !p4_skin_nostrip) {
            int cap = 6 * (n / 3) + 6;
            unsigned short *strip = malloc(cap * sizeof *strip);
            int sn = 0;
            if (strip)
                sn = skin_stripify(gr->idx, n, strip, 0);
            if (sn && sn < n) {
                gr->idx = strip, gr->prim = GU_TRIANGLE_STRIP, gr->count = sn;
                strip_bytes = sn * 2;
            } else
                free(strip);
        }
        unsigned char *fv = flat ? memalign(16, gr->count * ln.stride) : 0;
        if (fv) { /* the vertices in drawing order: no index list */
            for (int i = 0; i < gr->count; i++)
                memcpy(fv + ln.stride * i, gr->v + ln.stride * gr->idx[i], ln.stride);
            if (gr->prim == GU_TRIANGLE_STRIP)
                free(gr->idx);
            free(gr->v);
            gr->v = fv, gr->idx = 0, gr->vtype &= ~GU_INDEX_BITS;
            size = gr->count * ln.stride, strip_bytes = 0;
            ws_flat++;
        }
        if (gr->idx && gr->prim == GU_TRIANGLE_STRIP)
            sceKernelDcacheWritebackRange(gr->idx, strip_bytes);
        sceKernelDcacheWritebackRange(gr->v, size);
        bytes += size + strip_bytes;
        after += (unsigned)(c * (fv ? gr->count : used));
        ws_nocol += nocol;
    }
    free(need), free(map), free(list);
    if (!ok) {
        for (int i = 0; grp && i < k; i++)
            free(grp[i].v), free(grp[i].prim == GU_TRIANGLE_STRIP ? grp[i].idx : 0);
        free(grp);
        return 0;
    }
    b->grp = grp, b->ngroups = groups, b->wslotv = after;
    ws_batches++, ws_groups += groups, ws_bytes += bytes;
    ws_before += bones * b->vertices, ws_after += after;
    return bytes;
}

static int skin_batch(SkinGeometry *e, int mesh, const unsigned char *palette, int bones, const int *tri, int corners,
                      const Geometry *g, const Skin *skin, int nbones)
{
    unsigned stamp = ++mesh_generation;
    int used = 0;
    for (int k = 0; k < corners; k++)
        if (mesh_stamp[tri[k]] != stamp) {
            mesh_stamp[tri[k]] = stamp;
            mesh_remap[tri[k]] = used++;
        }
    SkinLayout l = skin_layout(bones, e->nrm, e->packed);
    int stride = l.stride, bytes = stride * used + corners * 2;
    unsigned char *v = memalign(16, bytes);
    SkinBatch *grown = realloc(e->batch, (e->batches + 1) * sizeof *grown);
    if (!v || !grown) {
        free(v);
        if (grown)
            e->batch = grown;
        return 0;
    }
    e->batch = grown;
    SkinBatch *b = &e->batch[e->batches++];
    memset(b, 0, sizeof *b);
    b->mesh = mesh;
    b->bones = bones;
    memcpy(b->palette, palette, bones);
    if (p4_skin_wsplit == 2 && bones > 1) { /* b390: the busiest bones in the low slots (draw_skinned_ge resends a moved bone) */
        int uses[SKIN_PALETTE] = { 0 };
        unsigned st = ++mesh_generation;
        for (int k = 0; k < corners; k++) {
            if (mesh_stamp[tri[k]] == st)
                continue;
            mesh_stamp[tri[k]] = st;
            unsigned char bn[4];
            float wt[4];
            int n = vertex_bones(skin, nbones, tri[k], bn, wt);
            for (int w = 0; w < n; w++)
                for (int s = 0; s < bones; s++)
                    uses[s] += wt[w] > 0 && b->palette[s] == bn[w];
        }
        for (int i = 1; i < bones; i++) /* insertion sort, descending uses */
            for (int j = i; j > 0 && uses[j] > uses[j - 1]; j--) {
                int u = uses[j]; uses[j] = uses[j - 1]; uses[j - 1] = u;
                unsigned char p = b->palette[j]; b->palette[j] = b->palette[j - 1]; b->palette[j - 1] = p;
            }
        palette = b->palette;
    }
    b->vtype = GU_WEIGHTS(bones) | GU_WEIGHT_8BIT | (e->packed ? GU_TEXTURE_16BIT | GU_VERTEX_16BIT : GU_TEXTURE_32BITF | GU_VERTEX_32BITF) | GU_COLOR_8888 |
               (e->nrm ? GU_NORMAL_8BIT : 0) | GU_INDEX_16BIT | GU_TRANSFORM_3D;
    b->v = v;
    b->idx = (unsigned short *)(v + stride * used);
    b->src = malloc(used * 2); /* b178: the geometry vertex of each batch vertex, for p4_skin_diff */
    b->indices = corners;
    b->vertices = used;
    const V3 *verts = g->morphTarget->verts, *normals = g->morphTarget->normals;
    float (*uv)[2] = g->numTexCoordSets ? g->texCoords[0] : 0;
    float lo[2] = { 0, 0 }, range[2] = { 0, 0 }; /* packed: the batch's UV box */
    if (e->packed && uv) {
        float hi[2] = { uv[tri[0]][0], uv[tri[0]][1] };
        lo[0] = hi[0], lo[1] = hi[1];
        for (int k = 1; k < corners; k++)
            for (int c = 0; c < 2; c++) {
                float x = uv[tri[k]][c];
                if (x < lo[c]) lo[c] = x;
                if (x > hi[c]) hi[c] = x;
            }
        for (int c = 0; c < 2; c++) {
            range[c] = hi[c] - lo[c];
            if (!(range[c] < 1e6f) || !(lo[c] > -1e6f)) /* not finite: every vertex at 0 */
                lo[c] = range[c] = 0;
            b->uvs[c] = range[c] * (32768.0f / 65535);
            b->uvs[2 + c] = lo[c] - floorf(lo[c]);
        }
    }
    b->alpha[0] = 255, b->alpha[1] = 0; /* the vertex colours' alpha; the material's comes on top when drawn */
    stamp = ++mesh_generation;
    for (int k = 0; k < corners; k++) {
        int j = tri[k];
        b->idx[k] = mesh_remap[j];
        if (mesh_stamp[j] == stamp)
            continue;
        mesh_stamp[j] = stamp;
        if (b->src)
            b->src[mesh_remap[j]] = j;
        unsigned char *out = v + stride * mesh_remap[j];
        memset(out, 0, stride);
        unsigned char bone[4];
        float weight[4], slot[SKIN_PALETTE] = { 0 };
        int n = vertex_bones(skin, nbones, j, bone, weight);
        for (int w = 0; w < n; w++)
            for (int s = 0; s < bones; s++)
                if (palette[s] == bone[w])
                    slot[s] += weight[w];
        int sum = 0, largest = 0;
        for (int s = 0; s < bones; s++) {
            int q = (int)(slot[s] * 128 + 0.5f);
            out[s] = q > 128 ? 128 : q;
            sum += out[s];
            if (slot[s] > slot[largest])
                largest = s;
        }
        out[largest] += 128 - sum; /* exactly 128: the GE sums weight x bone as given */
        for (int s = 0; s < bones; s++)
            b->wreal += out[s] != 0;
        if (e->packed) {
            unsigned short t[2];
            for (int c = 0; c < 2; c++)
                t[c] = uv && range[c] > 0 ? clamp_round((uv[j][c] - lo[c]) / range[c] * 65535, 0, 65535) : 0;
            memcpy(out + l.uv, t, 4);
            float k = 32768 / e->pack[3];
            short q[3] = { clamp_round((verts[j].x - e->pack[0]) * k, -32768, 32767), clamp_round((verts[j].y - e->pack[1]) * k, -32768, 32767),
                           clamp_round((verts[j].z - e->pack[2]) * k, -32768, 32767) };
            memcpy(out + l.position, q, 6);
        } else {
            float f[2] = { uv ? uv[j][0] : 0, uv ? uv[j][1] : 0 };
            memcpy(out + l.uv, f, 8);
            memcpy(out + l.position, &verts[j], 12);
        }
        unsigned base = g->preLit ? double_colour(g->preLit[j]) : e->lit ? 0xff000000 : 0xffffffff;
        memcpy(out + l.colour, &base, 4);
        if ((int)(base >> 24) < b->alpha[0]) b->alpha[0] = base >> 24;
        if ((int)(base >> 24) > b->alpha[1]) b->alpha[1] = base >> 24;
        if (e->nrm && normals) {
            const V3 *nv = &normals[j];
            float len = sqrtf(nv->x * nv->x + nv->y * nv->y + nv->z * nv->z), inv = len > 0 ? 1.0f / len : 0;
            out[l.normal] = (unsigned char)normal_s8(nv->x * inv);
            out[l.normal + 1] = (unsigned char)normal_s8(nv->y * inv);
            out[l.normal + 2] = (unsigned char)normal_s8(nv->z * inv);
        }
    }
    for (int t = 0; t + 2 < corners; t += 3) { /* b206: rigid triangles, every corner on one and the same bone */
        int slot = -1, rigid = 1;
        for (int c = 0; c < 3 && rigid; c++) {
            const unsigned char *w = v + stride * b->idx[t + c];
            int only = -1;
            for (int k = 0; k < bones; k++)
                if (w[k])
                    only = only < 0 ? k : -2;
            rigid = only >= 0 && (slot < 0 || only == slot);
            slot = only;
        }
        b->rigid += rigid;
    }
    /* b513: the weight groups first. When they replace the batch (p4_skin_drop_original) its own strip is never drawn:
       b512 built it anyway, and a strip-pack hit read a 64 KB window from the memory stick for it, ~10 ms a batch,
       45-75% of a character's build (SKINT). */
    int ws = 0, dropped = 0;
    if (p4_skin_wsplit || p4_skin_nocolour || p4_skin_flat) {
        unsigned ws_t0 = sceKernelGetSystemTimeLow();
        ws = skin_wsplit(e, b);
        wsplit_us += sceKernelGetSystemTimeLow() - ws_t0;
        dropped = b->grp && p4_skin_drop_original;
    }
    if (dropped) { /* b398: the GE draws only the groups; the original goes */
        free(b->v), free(b->src);
        b->v = 0, b->idx = b->src = 0;
        skin_dropped_bytes += bytes;
        e->bytes += ws, skin_ge_bytes += ws;
        return 1;
    }
    if (corners >= 6) {
        int cap = 6 * (corners / 3) + 6, n = 0;
        unsigned short *strip = malloc(cap * sizeof *strip);
        unsigned t0 = sceKernelGetSystemTimeLow();
        if (strip) { /* b250: the PC's strips for this very list, if the file has them and they check out */
            const unsigned short *entry = pack_entry(b->idx, corners);
            if (entry) {
                n = sp_join(entry, strip, cap);
                if (n && n < corners && sp_same(b->idx, corners, strip, n, 0, 0, used))
                    pack_hits++, pack_prims++;
                else {
                    pack_refused++;
                    n = 0;
                }
            } else
                pack_misses++;
            pack_us += sceKernelGetSystemTimeLow() - t0;
        }
        int packed_strip = n != 0;
        if (!packed_strip)
            n = strip ? skin_stripify(b->idx, corners, strip, 0) : 0;
        strip_us += sceKernelGetSystemTimeLow() - t0;
        static unsigned overlong_logged;
        if (n > 5 * (corners / 3) + 4 && overlong_logged++ < 4) /* b229: what overran the old 5 n + 4 buffer */
            p4_log("TRACE skin strip longer than 5n+4: %d indices for %d triangles (mesh %d)\n", n, corners / 3, mesh);
        if (n && p4_strip_check && !packed_strip) { /* b213: the linear search must give the very same strip */
            unsigned short *ref = malloc((6 * (corners / 3) + 6) * sizeof *ref);
            if (ref) {
                int rn = skin_stripify(b->idx, corners, ref, 1);
                strip_checks++;
                strip_check_diffs += rn != n || memcmp(ref, strip, n * sizeof *ref);
                free(ref);
            }
        }
        if (n && n < corners) {
            b->strip = strip, b->strip_count = n;
            sceKernelDcacheWritebackRange(b->strip, n * sizeof *b->strip);
            strip_batches++, strip_list_idx += corners, strip_idx += n;
            bytes += n * sizeof *b->strip;
        } else
            free(strip);
    }
    sceKernelDcacheWritebackRange(v, bytes - b->strip_count * (int)sizeof *b->strip);
    bytes += ws;
    e->bytes += bytes;
    skin_ge_bytes += bytes;
    return 1;
}

/* b199 PSP-shaped skin batches. p4_skin_sticky: a batch puts a bone the GE already holds (from the batch before)
   back in the same slot, so draw_skinned_ge does not send its matrix again. p4_skin_regroup: an opaque mesh's
   triangles are batched first-fit by bone set (b193 counts: battle body 152 -> 99 batches, dialogue 228 -> 157);
   a mesh that may blend keeps the PS2 triangle order. 1: no texture or a texture with no translucent texel, opaque
   vertex and material alpha when built; 2: every mesh (to compare). Both act when a geometry's cache is built. */
int p4_skin_sticky = 1, p4_skin_regroup = 1;
static unsigned skin_regrouped;
static int raster_opaque(const Raster *r)
{
    if (!r || !r->originalPixels)
        return 1;
    const SwizzleHead *h = swizzle_head(r->originalPixels);
    if (h)
        return h->alpha_min >= 255;
    unsigned char used[32];
    unsigned max;
    raster_used_entries(r, used);
    return raster_alpha_min(r, used, &max) >= 255;
}
static int skin_mesh_regroup(const Mesh *mesh, const Geometry *g, const int *corner, int ntri)
{
    if (p4_skin_regroup >= 2)
        return 1;
    if (!p4_skin_regroup || ntri < 2 || mesh->material->colour >> 24 != 255)
        return 0;
    void **texture = mesh->material->texture;
    if (!raster_opaque(texture ? (const Raster *)*texture : 0))
        return 0;
    for (int k = 0; k < ntri * 3 && g->preLit; k++)
        if (double_colour(g->preLit[corner[k]]) >> 24 != 255)
            return 0;
    return 1;
}

/* the cached GE form of a skinned geometry, built on first use; 0: it cannot go to the GE */
/* b193 p4_batch_stats: what other batchings would give, counted once per built geometry (regroup[]) and summed per
   draw and pass (body / shadow) in p4_batch_stats_report. First-fit: a batch takes any later triangle of its group
   whose bones still fit, not only the next one. Groups: each mesh; meshes sharing a texture (the shadow pass draws
   one colour); all meshes. Alpha order and blend/depth state are not told apart, so these are lower bounds. */
#ifdef P4_HW_PROFILE
int p4_batch_stats = 0; /* b260: 0 by default (a diagnostic; the skin lists are off while it counts) */
#else
#define p4_batch_stats 0
#endif
enum { BS_DRAWS, BS_BATCHES, BS_MESHES, BS_FF_MESH, BS_FF_TEX, BS_FF_ALL, BS_PAL, BS_PAL_MESH, BS_PAL_TEX, BS_PAL_ALL, BS_SENT, BS_N };
static unsigned *batch_stats; /* [2][BS_N], heap: .bss is full */

static void first_fit(const unsigned char (*set)[13], const int *group, int n, unsigned char *done, unsigned short *batches, unsigned short *palettes)
{
    memset(done, 0, n);
    *batches = *palettes = 0;
    for (int start = 0; start < n; start++) {
        if (done[start])
            continue;
        unsigned char palette[SKIN_PALETTE];
        int np = 0;
        for (int t = start; t < n; t++) {
            if (done[t] || group[t] != group[start])
                continue;
            unsigned char extra[12];
            int add = 0;
            for (int k = 1; k <= set[t][0]; k++) {
                int have = 0;
                for (int s = 0; s < np && !have; s++)
                    have = palette[s] == set[t][k];
                if (!have)
                    extra[add++] = set[t][k];
            }
            if (np + add > SKIN_PALETTE)
                continue;
            memcpy(palette + np, extra, add);
            np += add;
            done[t] = 1;
        }
        ++*batches;
        *palettes += np;
    }
}

static void batch_regroup(SkinGeometry *e, const Geometry *g, const Skin *skin, int nbones)
{
    MeshHeader *header = g->mesh;
    Mesh *mesh = (Mesh *)((char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int strip = (header->flags & MESH_PRIM_MASK) == MESH_TRISTRIP, n = 0, meshes = 0;
    for (int m = 0; m < header->numMeshes; m++)
        n += strip ? (mesh[m].numIndices > 2 ? mesh[m].numIndices - 2 : 0) : mesh[m].numIndices / 3;
    unsigned char (*set)[13] = malloc((n ? n : 1) * sizeof *set), *done = malloc(n ? n : 1);
    int *group = malloc(3 * (n ? n : 1) * sizeof *group);
    if (!set || !done || !group)
        goto out;
    n = 0;
    for (int m = 0; m < header->numMeshes; m++) {
        const unsigned short *idx = mesh[m].indices;
        int triangles = strip ? mesh[m].numIndices - 2 : mesh[m].numIndices / 3, used = 0;
        for (int t = 0; t < triangles; t++) {
            int c[3] = { strip ? idx[t] : idx[t * 3], strip ? idx[t + 1] : idx[t * 3 + 1], strip ? idx[t + 2] : idx[t * 3 + 2] };
            if (strip && (c[0] == c[1] || c[1] == c[2] || c[0] == c[2]))
                continue;
            set[n][0] = 0;
            for (int k = 0; k < 3; k++) {
                unsigned char bone[4];
                float weight[4];
                int nb = vertex_bones(skin, nbones, c[k], bone, weight);
                for (int w = 0; w < nb; w++) {
                    int have = 0;
                    for (int s = 1; s <= set[n][0] && !have; s++)
                        have = set[n][s] == bone[w];
                    if (!have)
                        set[n][++set[n][0]] = bone[w];
                }
            }
            group[n++] = m;
            used = 1;
        }
        meshes += used;
    }
    /* group ids per variant: mesh (group), first mesh with the same texture (by_tex), one group (all) */
    int *by_tex = group + n, *all = group + 2 * n;
    for (int t = 0; t < n; t++) {
        int gm = group[t], tex = gm;
        for (int o = 0; o < gm; o++)
            if (mesh[o].material->texture == mesh[gm].material->texture) {
                tex = o;
                break;
            }
        by_tex[t] = tex;
        all[t] = 0;
    }
    e->regroup[0] = meshes;
    first_fit(set, group, n, done, &e->regroup[1], &e->regroup[5]);
    first_fit(set, by_tex, n, done, &e->regroup[2], &e->regroup[6]);
    first_fit(set, all, n, done, &e->regroup[3], &e->regroup[7]);
    e->regroup[4] = 0;
    for (int b = 0; b < e->batches; b++)
        e->regroup[4] += e->batch[b].bones;
out:
    free(set), free(done), free(group);
}

static void batch_stats_add(const SkinGeometry *e, int shadow, unsigned sent)
{
    if (!batch_stats && !(batch_stats = calloc(2 * BS_N, sizeof *batch_stats)))
        return;
    unsigned *s = batch_stats + (shadow ? BS_N : 0);
    s[BS_DRAWS]++;
    s[BS_BATCHES] += e->batches;
    s[BS_MESHES] += e->regroup[0];
    s[BS_FF_MESH] += e->regroup[1];
    s[BS_FF_TEX] += e->regroup[2];
    s[BS_FF_ALL] += e->regroup[3];
    s[BS_PAL] += e->regroup[4];
    s[BS_PAL_MESH] += e->regroup[5];
    s[BS_PAL_TEX] += e->regroup[6];
    s[BS_PAL_ALL] += e->regroup[7];
    s[BS_SENT] += sent;
}

void p4_batch_stats_report(void)
{
    p4_log("skin batches sticky %d regroup %d regrouped batches built %u\n", p4_skin_sticky, p4_skin_regroup, skin_regrouped);
    if (p4_skin_wsplit || p4_skin_nocolour || p4_skin_flat) /* b390: built since the last line; weight slots x vertices before -> after */
        p4_log("skin wsplit %d nocolour %d flat %d batches %u groups %u bytes %u wslotv %u -> %u nocol groups %u flat groups %u\n",
               p4_skin_wsplit, p4_skin_nocolour, p4_skin_flat, ws_batches, ws_groups, ws_bytes, ws_before, ws_after, ws_nocol, ws_flat);
    if (p4_wsplit3_census) /* b406: mode 3 for the same batches: weights x vertices (against "-> after" above), uploads */
        p4_log("skin wsplit3 census: batches %u groups %u tris %u weights x vertices %u, bone uploads %u (%u.%02u a batch draw)\n",
               w3_batches, w3_groups, w3_tris, w3_weights, w3_uploads, w3_batches ? w3_uploads / w3_batches : 0,
               w3_batches ? w3_uploads * 100 / w3_batches % 100 : 0);
    w3_batches = w3_groups = w3_weights = w3_uploads = w3_tris = 0;
    p4_log("skin cpu: atomics ge_off %u env %u bones %u no_slot %u too_big %u scratch %u build_failed %u radius %u guard %u (%u vertices); "
           "batches guard %u parked %u hidden %u\n", skin_cpu_why[CW_GE_OFF], skin_cpu_why[CW_ENV], skin_cpu_why[CW_BONES], skin_cpu_why[CW_NO_SLOT],
           skin_cpu_why[CW_TOO_BIG], skin_cpu_why[CW_SCRATCH], skin_cpu_why[CW_BUILD_FAILED], skin_cpu_why[CW_RADIUS], skin_cpu_why[CW_GUARD],
           skin_cpu_verts, skin_batch_guard, skin_batch_parked, skin_batch_hidden);
    memset(skin_cpu_why, 0, sizeof skin_cpu_why);
    skin_cpu_verts = skin_batch_guard = skin_batch_parked = skin_batch_hidden = 0;
    if (p4_skin_drop_original) /* b398: original bytes freed for the groups since the last line; CPU-path batches left out */
        p4_log("skin originals dropped: bytes %u, cpu batches skipped %u\n", skin_dropped_bytes, skin_cpu_dropped);
    skin_dropped_bytes = skin_cpu_dropped = 0;
    ws_batches = ws_groups = ws_bytes = ws_before = ws_after = ws_nocol = ws_flat = 0;
    skin_regrouped = 0;
    if (!p4_batch_stats || !batch_stats)
        return;
    for (int p = 0; p < 2; p++) {
        unsigned *s = batch_stats + p * BS_N;
        p4_log("batch stats %s per 256 frames: draws %u batches %u meshes %u first-fit mesh %u texture %u all %u\n", p ? "shadow" : "body",
               s[BS_DRAWS], s[BS_BATCHES], s[BS_MESHES], s[BS_FF_MESH], s[BS_FF_TEX], s[BS_FF_ALL]);
        p4_log("batch stats %s palette bones now %u mesh %u texture %u all %u; bones sent %u\n", p ? "shadow" : "body", s[BS_PAL],
               s[BS_PAL_MESH], s[BS_PAL_TEX], s[BS_PAL_ALL], s[BS_SENT]); /* one line ran past p4_log's buffer */
    }
    memset(batch_stats, 0, 2 * BS_N * sizeof *batch_stats);
}

/* A second cache entry collapsed to skin_bones_now weighted bones (bone_lod.h; p4_shadow_lod went in b806,
   skin_bones_now stays 0). The distance LOD that used it (b245-b254, p4_skin_lod_*, p4_skin_far_*) opened holes in
   faces and was removed in b525; the triangle simplifier (b211 p4_skin_simplify, p4_mesh_override, p4_mesh_capture)
   tore hair and faces and went in b836. */
enum { SKIN_FEW_BONES = 8 };
static int skin_bones_now; /* b254: 0, or the weighted bones a far entry keeps (bone_lod.h) */
static const Hierarchy *skin_hierarchy_now; /* its parents, for the far entry */
#include "bone_lod.h"
/* the far entry's bone map: weighted bones collapsed to skin_bones_now, 0 when that is not possible */
static unsigned char *skin_far_map(const Geometry *g, const Skin *skin, int nbones)
{
    const unsigned *h = (const unsigned *)skin_hierarchy_now;
    const char *info = h ? (const char *)h[4] : 0;
    if (!info || (int)h[1] < nbones || nbones > BL_MAX_BONES || g->numVertices <= 0)
        return 0;
    short parent[BL_MAX_BONES];
    unsigned char *map = malloc(BL_MAX_BONES), *bone = malloc(g->numVertices * 4);
    float *weight = malloc(g->numVertices * 16);
    int kept = -1;
    if (map && bone && weight && bl_parents(nbones, (const unsigned *)(info + 8), 4, parent)) {
        int before = 0;
        unsigned char seen[BL_MAX_BONES] = { 0 };
        for (int j = 0; j < g->numVertices; j++) {
            unsigned char b[4];
            float w[4];
            int n = vertex_bones_raw(skin, nbones, j, b, w);
            for (int k = 0; k < 4; k++) {
                bone[j * 4 + k] = k < n ? b[k] : 0;
                weight[j * 4 + k] = k < n ? w[k] : 0;
                if (k < n && !seen[b[k]])
                    seen[b[k]] = 1, before++;
            }
        }
        kept = bl_collapse(nbones, parent, &skin->skinToBone[0].right.x, g->numVertices, (const float (*)[3])g->morphTarget->verts,
                           bone, weight, skin_bones_now, map);
        if (kept > 0)
            skin_far_bones_kept += kept, skin_far_bones_in += before;
    }
    free(bone), free(weight);
    if (kept <= 0)
        free(map), map = 0;
    return map;
}
/* a geometry's vertices and the build switches: part of its cache identity */
static unsigned skin_sample(const Geometry *g)
{
    const V3 *verts = g->morphTarget->verts;
    unsigned sample = hash_sample(2166136261u, verts, g->numVertices, sizeof *verts);
    sample ^= (unsigned)(p4_skin_sticky | p4_skin_regroup << 1 | (p4_skin_pack != 0) << 3 | (unsigned)p4_skin_palette << 12 | 1u << 16 | 1u << 26 | (unsigned)p4_skin_wsplit << 28 | (unsigned)(p4_skin_nocolour != 0) << 30 | (unsigned)(p4_skin_flat != 0) << 31) * 0x9e3779b1u; /* b199: a switch poke builds the new shape */
    if (p4_skin_nostrip)
        sample ^= 0x5bd1e995u;
    return sample;
}
#include "skin_disk.h"
#include "static_pack.h"
#include "skin_pack.h"
#include "skin_fetch.h"
static SkinGeometry *skin_geometry(const Geometry *g, const Skin *skin, int nbones, int lit, int nrm)
{
    skin_why_now = CW_NO_SLOT;
    if (!skin_cache && !(skin_cache = calloc(SKIN_GEOMETRIES, sizeof *skin_cache)))
        return 0;
    const V3 *verts = g->morphTarget->verts;
    if (p4_skin_static && !skin_bones_now) /* b883: from the pack: the geometry's address is enough */
        for (int i = 0; i < SKIN_GEOMETRIES; i++) {
            SkinGeometry *e = &skin_cache[i];
            if (e->g == g && e->off && e->lit == lit && e->nrm == nrm && e->nradius == nbones) {
                e->frame = cache_frame;
                skin_pack_touch(e->slot);
                skin_why_now = CW_BUILD_FAILED;
                return e;
            }
        }
    unsigned sample = skin_sample(g);
    sample ^= (unsigned)skin_bones_now * 0x85ebca6bu; /* b254: the far entry is another shape */
    int asked = !p4_skin_static, slot = -1;
    const P4SkinHeader *packet = 0;
again:;
    SkinGeometry *spare = 0;
    for (int i = 0; i < SKIN_GEOMETRIES; i++) {
        SkinGeometry *e = &skin_cache[i];
        if (e->g == g && !e->off && e->verts == verts && e->vertices == g->numVertices && e->lit == lit && e->nrm == nrm && e->sample == sample) {
            if (!e->batches && (int)(cache_frame - e->retry_at) >= 0) { /* b564: a failed build is tried again (the arena may have room now) */
                spare = e;
                skin_build_retries++;
                break;
            }
            e->frame = cache_frame;
            skin_why_now = CW_BUILD_FAILED;
            return e->batches ? e : 0;
        }
        if (e->frame != cache_frame && (!spare || !e->g || (spare->g && e->frame < spare->frame)))
            spare = e; /* empty, or the longest unused; never one the GE still reads this frame */
    }
    if (!asked) { /* b883: its first draw. Finding the packet may finish reads and release groups: the slot is chosen again */
        packet = skin_pack_header(g, nbones, lit, nrm, &slot);
        asked = 1, spare = 0;
        goto again;
    }
    if (!packet && skin_fetch_wait(g)) /* b880: its file was on its way: the entry is there now */
        return skin_geometry(g, skin, nbones, lit, nrm);
    skin_why_now = !spare ? CW_NO_SLOT : g->numVertices > MAX_GUARDED ? CW_TOO_BIG : CW_SCRATCH;
    if (!spare || (!packet && (g->numVertices > MAX_GUARDED || !mesh_scratch(g->numVertices))))
        return 0;
    skin_why_now = CW_BUILD_FAILED;
    /* b241: with the pipeline the GE may still be drawing the previous frame, which read this entry's buffers */
    if (spare->g && cache_frame - spare->frame <= 1) {
        pipe_texture_wait();
        skin_free_waits++;
    }
    skin_free(spare);
    SkinGeometry *e = spare;
    e->g = g;
    e->verts = verts;
    e->vertices = g->numVertices;
    e->lit = lit;
    e->nrm = nrm;
    e->sample = sample;
    e->frame = cache_frame;
    if (packet) {
        skin_pack_entry(e, packet, slot);
        return e;
    }
    unsigned disk_key[2];
    int disk = skin_disk_usable(); /* b514: built on this PSP before: read back */
    if (disk) {
        skin_disk_key(g, skin, nbones, lit, nrm, sample, disk_key, 0);
        if (skin_disk_read(e, disk_key, nbones))
            return e;
        skin_free(e), e->g = g, e->verts = verts, e->vertices = g->numVertices, e->lit = lit, e->nrm = nrm, e->sample = sample, e->frame = cache_frame;
    }
    skin_ge_builds++;
    unsigned build_t0 = sceKernelGetSystemTimeLow(); /* b212: what a build costs (a hitch when a character appears) */
    unsigned strip_t0 = stripify_us, wsplit_t0 = wsplit_us, pack_t0 = pack_us, batch_us = 0;
    unsigned char *far_map = skin_bones_now > 0 ? skin_far_map(g, skin, nbones) : 0;
    vertex_bone_map = far_map; /* every vertex_bones below sees the kept bones only */
    skin_far_builds += far_map != 0;
    if (p4_skin_pack && g->numVertices > 0) { /* the bind-pose box for s16 positions; not finite: floats */
        float lo[3], hi[3];
        memcpy(lo, &verts[0], 12), memcpy(hi, &verts[0], 12);
        for (int j = 1; j < g->numVertices; j++) {
            const float *p = &verts[j].x;
            for (int c = 0; c < 3; c++) {
                if (p[c] < lo[c]) lo[c] = p[c];
                if (p[c] > hi[c]) hi[c] = p[c];
            }
        }
        float half = 0;
        for (int c = 0; c < 3; c++) {
            e->pack[c] = (lo[c] + hi[c]) * 0.5f;
            if ((hi[c] - lo[c]) * 0.5f > half)
                half = (hi[c] - lo[c]) * 0.5f;
        }
        e->pack[3] = half > 0 ? half : 1;
        e->packed = half < 1e6f && lo[0] > -1e6f && lo[1] > -1e6f && lo[2] > -1e6f;
    }
    /* b151: vertices whose bones fall outside the hierarchy (index >= nbones) lose those weights in vertex_bones; with
       none left a GE batch gives the whole weight to palette slot 0 and the vertex flies to that bone (a battle: a long
       line from one party member, in some poses only). Logged once per geometry. */
    {
        int lost = 0, partly = 0, top = 0;
        for (int j = 0; j < g->numVertices; j++) {
            int k_max = skin->maxWeights < 4 ? skin->maxWeights : 4, dropped = 0, kept = 0;
            for (int k = 0; k < k_max; k++) {
                int b = skin->indices[j][k];
                float w = skin->maxWeights == 1 ? 1 : skin->weights[j][k];
                if (w <= 0)
                    continue;
                if (b > top) top = b;
                if (b < nbones) kept++; else dropped++;
            }
            lost += dropped && !kept;
            partly += dropped && kept;
        }
        if (lost || partly || skin->numBones != hierarchy_nodes_seen)
            p4_log("TRACE skin geometry %x v%d bones %d ids %d nodes %d used %d maxw %d top index %d: vertices lost %d partly %d\n", (unsigned)g,
                   g->numVertices, skin->numBones, skin->numBoneIds, hierarchy_nodes_seen, nbones, skin->maxWeights, top, lost, partly);
    }
    /* how far from its joint each bone carries a vertex (bone space): the per-frame guard test */
    if ((e->radius = calloc(nbones, sizeof *e->radius)))
        e->nradius = nbones;
    /* b385: and the box (bone space) round them, for p4_skin_guard_box: min xyz, max xyz; empty = min > max */
    if ((e->box = malloc(nbones * 6 * sizeof *e->box)))
        for (int i = 0; i < nbones; i++)
            e->box[i * 6] = e->box[i * 6 + 1] = e->box[i * 6 + 2] = INFINITY, e->box[i * 6 + 3] = e->box[i * 6 + 4] = e->box[i * 6 + 5] = -INFINITY;
    for (int j = 0; j < g->numVertices && e->radius; j++) {
        unsigned char bone[4];
        float weight[4];
        int n = vertex_bones(skin, nbones, j, bone, weight);
        for (int w = 0; w < n; w++) {
            e->used[bone[w] >> 5] |= 1u << (bone[w] & 31); /* b208 bone census */
            V3 local = transform(&verts[j], &skin->skinToBone[bone[w]]);
            float d = sqrtf(local.x * local.x + local.y * local.y + local.z * local.z);
            if (!(d <= 1e30f))
                d = INFINITY; /* b180: NaN was skipped by the compare below and left radius 0, which skips the guard test */
            if (d > e->radius[bone[w]])
                e->radius[bone[w]] = d;
            if (e->box) {
                float *bx = e->box + bone[w] * 6, c[3] = { local.x, local.y, local.z };
                for (int k = 0; k < 3; k++) {
                    if (!(c[k] >= bx[k])) bx[k] = c[k] == c[k] ? c[k] : -INFINITY;
                    if (!(c[k] <= bx[k + 3])) bx[k + 3] = c[k] == c[k] ? c[k] : INFINITY;
                }
            }
        }
    }
    unsigned phase_prep = sceKernelGetSystemTimeLow() - build_t0; /* b513: before the meshes (box, radius, trace) */
    MeshHeader *header = g->mesh;
    Mesh *mesh = (Mesh *)((char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int strip = (header->flags & MESH_PRIM_MASK) == MESH_TRISTRIP, ok = 1;
    /* b199: the GE bone slots as the batches built so far leave them (draw_skinned_ge keeps a slot whose bone is
       already there); a new batch puts a bone it shares with them back in the same slot (p4_skin_sticky) */
    unsigned char held[SKIN_PALETTE];
    memset(held, 0xff, sizeof held);
    int *weld = 0; /* b210: each vertex -> the first vertex at the same position */
    if (p4_strip_why && g->numVertices > 0 && g->numVertices <= 65535 && (weld = malloc(g->numVertices * sizeof *weld))) {
        int *order = malloc(g->numVertices * sizeof *order);
        if (order) {
            for (int j = 0; j < g->numVertices; j++)
                order[j] = j;
            weld_verts = verts;
            qsort(order, g->numVertices, sizeof *order, weld_cmp);
            for (int j = 0; j < g->numVertices; j++)
                weld[order[j]] = j && !memcmp(&verts[order[j]], &verts[order[j - 1]], sizeof *verts) ? weld[order[j - 1]] : order[j];
            free(order);
        } else
            free(weld), weld = 0;
    }
    /* the geometry's key (p4_skin_census lines) */
    unsigned mk_key_g = hash_sample(2166136261u, verts, g->numVertices, sizeof *verts) ^ (unsigned)g->numVertices * 0x9e3779b1u ^ (unsigned)header->numMeshes;
    for (int m = 0; m < header->numMeshes && ok; m++) {
        const unsigned short *idx = mesh[m].indices;
        int triangles = strip ? mesh[m].numIndices - 2 : mesh[m].numIndices / 3;
        if (triangles < 0)
            triangles = 0;
        int cap = triangles > 0 ? triangles : 1, corners = 0, bones = 0, ntri = 0;
        int *tri = malloc(cap * 3 * sizeof *tri), *corner = malloc(cap * 3 * sizeof *corner);
        unsigned char (*set)[13] = malloc(cap * sizeof *set), *done = malloc(cap);
        unsigned char palette[SKIN_PALETTE];
        if (!tri || !corner || !set || !done) {
            free(tri), free(corner), free(set), free(done);
            ok = 0;
            break;
        }
        /* the mesh's triangles (strips unrolled, degenerate ones left out) and the bones of each */
        for (int t = 0; t < triangles; t++) {
            int *c = corner + ntri * 3;
            if (strip) { /* odd strip triangles are wound the other way */
                c[0] = idx[t + (t & 1)]; c[1] = idx[t + 1 - (t & 1)]; c[2] = idx[t + 2];
                if (c[0] == c[1] || c[1] == c[2] || c[0] == c[2])
                    continue;
            } else {
                c[0] = idx[t * 3]; c[1] = idx[t * 3 + 1]; c[2] = idx[t * 3 + 2];
            }
            set[ntri][0] = 0;
            for (int k = 0; k < 3; k++) {
                unsigned char bone[4];
                float weight[4];
                int n = vertex_bones(skin, nbones, c[k], bone, weight);
                for (int w = 0; w < n; w++) {
                    int have = 0;
                    for (int s = 1; s <= set[ntri][0] && !have; s++)
                        have = set[ntri][s] == bone[w];
                    if (!have)
                        set[ntri][++set[ntri][0]] = bone[w];
                }
            }
            if (set[ntri][0] > SKIN_PALETTE) /* one triangle with more bones than the GE has: the CPU keeps it */
                ok = 0;
            ntri++;
        }
        int regroup = ok && skin_mesh_regroup(&mesh[m], g, corner, ntri);
        if (ok && p4_strip_why && ntri >= 2 && weld) { /* b210 strip diagnosis (b213: on request) */
            unsigned short *list = malloc(ntri * 3 * sizeof *list), *out = malloc((6 * ntri + 6) * sizeof *out);
            if (list && out) {
                if (strip)
                    sd_src_idx += mesh[m].numIndices, sd_src_tri += ntri;
                for (int k = 0; k < ntri * 3; k++)
                    list[k] = corner[k];
                sd_whole_idx += skin_stripify(list, ntri * 3, out, 0);
                for (int k = 0; k < ntri * 3; k++)
                    list[k] = weld[corner[k]];
                sd_weld_idx += skin_stripify(list, ntri * 3, out, 0);
                sd_tri += ntri;
            }
            free(list), free(out);
        }
        memset(done, 0, cap);
        /* a batch takes the triangles in order while their bones fit; with regroup (first-fit) it also takes any later
           triangle of the mesh whose bones still fit, so the triangle order changes (opaque meshes only) */
        for (int first = 0; first < ntri && ok; first++) {
            if (done[first])
                continue;
            bones = corners = 0;
            for (int t = first; t < ntri; t++) {
                if (done[t])
                    continue;
                unsigned char extra[12];
                int add = 0;
                for (int k = 1; k <= set[t][0]; k++) {
                    int have = 0;
                    for (int s = 0; s < bones && !have; s++)
                        have = palette[s] == set[t][k];
                    for (int s = 0; s < add && !have; s++)
                        have = extra[s] == set[t][k];
                    if (!have)
                        extra[add++] = set[t][k];
                }
                if (bones + add > SKIN_PALETTE || (bones > 0 && bones + add > p4_skin_palette)) {
                    if (regroup)
                        continue;
                    break;
                }
                memcpy(palette + bones, extra, add);
                bones += add;
                done[t] = 1;
                memcpy(tri + corners, corner + t * 3, 3 * sizeof *tri);
                corners += 3;
            }
            if (p4_skin_sticky && bones > 1) { /* bones already held in a slot below the batch's count keep it */
                unsigned char sorted[SKIN_PALETTE], taken[SKIN_PALETTE] = { 0 }, placed[SKIN_PALETTE] = { 0 };
                for (int k = 0; k < bones; k++)
                    for (int s = 0; s < bones; s++)
                        if (held[s] == palette[k] && !taken[s]) {
                            sorted[s] = palette[k];
                            taken[s] = placed[k] = 1;
                            break;
                        }
                for (int k = 0, s = 0; k < bones; k++) {
                    if (placed[k])
                        continue;
                    while (taken[s])
                        s++;
                    sorted[s] = palette[k];
                    taken[s] = 1;
                }
                memcpy(palette, sorted, bones);
            }
            unsigned batch_t0 = sceKernelGetSystemTimeLow();
            if (corners && !skin_batch(e, m, palette, bones > 0 ? bones : 1, tri, corners, g, skin, nbones))
                ok = 0;
            batch_us += sceKernelGetSystemTimeLow() - batch_t0;
            memcpy(held, palette, bones);
            skin_regrouped += regroup;
        }
        free(tri), free(corner), free(set), free(done);
    }
    free(weld);
    if (!ok) /* packed stays 0: no batches */
        skin_free(e), e->g = g, e->verts = verts, e->vertices = g->numVertices, e->lit = lit, e->nrm = nrm, e->sample = sample, e->frame = cache_frame;
    else if (p4_batch_stats)
        batch_regroup(e, g, skin, nbones);
    vertex_bone_map = 0;
    if (far_map && e->batches && (e->bone_len = malloc(nbones * sizeof *e->bone_len))) {
        /* b254: per dropped weighted bone, its joint's bind distance from the bone it follows (far_bones_sane) */
        unsigned char weighted[BL_MAX_BONES] = { 0 };
        for (int j = 0; j < g->numVertices; j++) {
            unsigned char b[4];
            float w[4];
            int n = vertex_bones_raw(skin, nbones, j, b, w);
            for (int k = 0; k < n; k++)
                weighted[b[k]] = 1;
        }
        for (int i = 0; i < nbones; i++) {
            e->bone_len[i] = -1;
            if (far_map[i] == i || !weighted[i])
                continue;
            float ji[3], ja[3];
            for (int pass = 0; pass < 2; pass++) { /* the joint is where p * skinToBone = 0: p_k = -pos . row_k */
                const Matrix *m = &skin->skinToBone[pass ? far_map[i] : i];
                float *out = pass ? ja : ji;
                out[0] = -(m->pos.x * m->right.x + m->pos.y * m->right.y + m->pos.z * m->right.z);
                out[1] = -(m->pos.x * m->up.x + m->pos.y * m->up.y + m->pos.z * m->up.z);
                out[2] = -(m->pos.x * m->at.x + m->pos.y * m->at.y + m->pos.z * m->at.z);
            }
            float d = sqrtf((ji[0] - ja[0]) * (ji[0] - ja[0]) + (ji[1] - ja[1]) * (ji[1] - ja[1]) + (ji[2] - ja[2]) * (ji[2] - ja[2]));
            e->bone_len[i] = d <= 1e30f ? d : 0;
        }
        e->bone_map = far_map, e->nmap = nbones;
    } else
        free(far_map);
    unsigned build_us = sceKernelGetSystemTimeLow() - build_t0;
    skin_build_us += build_us;
    if (skin_bones_now > 0)
        skin_far_us += build_us;
    if (build_us > skin_build_max_us)
        skin_build_max_us = build_us, skin_build_max_v = g->numVertices;
    /* b413 p4_skin_census (docs/offline_caches.md): one line a build, for offline skin batches: which variants
       (lit, normals, bones, far/simplified) a geometry is built in, how often it is rebuilt, its bytes and cost */
    if (p4_skin_census)
        p4_log("SKINC key %08x v %d meshes %d skin_bones %d nodes %d nbones %d lit %d nrm %d far %d batches %d bytes %u us %u\n",
               mk_key_g, g->numVertices, header->numMeshes, skin->numBones, hierarchy_nodes_seen, nbones, lit, nrm, skin_bones_now,
               e->batches, e->bytes, build_us);
    if (p4_skin_census) /* b513: where the build's time went */
        p4_log("SKINT key %08x us %u prep %u batch %u strips %u wsplit %u pack %u\n", mk_key_g, build_us, phase_prep, batch_us,
               stripify_us - strip_t0, wsplit_us - wsplit_t0, pack_us - pack_t0);
    if (disk && ok) {
        e->key[0] = disk_key[0], e->key[1] = disk_key[1];
        skin_disk_write(e, disk_key); /* b514 */
    }
    if (!e->batches) { /* a failed build stays as an empty entry: the CPU path, tried again every 256 frames (b564) */
        e->retry_at = cache_frame + 256;
        skin_build_failed++;
    }
    return e->batches ? e : 0;
}

/* One batch skinned on the CPU from its own GE vertices (u8 weights / 128 over the palette, bind pose), into the
   frame pool in the space the GE batches use, then cut against the guard band like a static mesh. Unlit: the
   material colour goes into the vertices, as on the CPU path; lit: the GE lights it (draw_mesh_vertices). The batch's
   alpha bounds (draw_skin_alpha) still hold: skinning moves vertices, not colours. */
static unsigned char bone_parked[MAX_BONES]; /* b180: this frame's bones with an insane matrix (draw_skinned_ge) */
static int bones_parked;
static void skin_batch_cpu(const SkinBatch *b, int lit, int nrm, const float *pack, const Material *material, int modulate, const SceneLight *light, const Matrix *space, float near)
{
    SkinLayout l = skin_layout(b->bones, nrm, pack != 0);
    int stride = l.stride, n = b->vertices, out_stride = lit ? sizeof(Vertex3DN) : sizeof(Vertex3D);
    int units = (n * out_stride + sizeof(Vertex3D) - 1) / sizeof(Vertex3D);
    if (n > MAX_GUARDED || vertex_used + units > MAX_VERTICES) {
        p4_log("TRACE vertex pool full\n");
        return;
    }
    char *out = (char *)(vertex_pool + vertex_used);
    vertex_used += units;
    unsigned c = modulate ? material->colour : 0xffffffff;
    for (int j = 0; j < n; j++) {
        const unsigned char *in = b->v + stride * j;
        V3 bind, normal = { 0, 0, 0 }, p = { 0, 0, 0 }, q = { 0, 0, 0 };
        float uv[2];
        unsigned colour;
        skin_vertex_read(in, &l, pack, b->uvs, &bind, uv);
        memcpy(&colour, in + l.colour, 4);
        if (lit)
            normal = (V3){ (signed char)in[l.normal], (signed char)in[l.normal + 1], (signed char)in[l.normal + 2] };
        for (int s = 0; s < b->bones; s++) {
            if (!in[s])
                continue;
            float w = in[s] * (1.0f / 128);
            const Matrix *m = &bones[b->palette[s]];
            V3 t = transform(&bind, m);
            p.x += t.x * w, p.y += t.y * w, p.z += t.z * w;
            if (lit) {
                V3 r = rotate(&normal, m);
                q.x += r.x * w, q.y += r.y * w, q.z += r.z * w;
            }
        }
        if (lit) {
            float len = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z), inv = len > 0 ? 1.0f / len : 0;
            ((Vertex3DN *)out)[j] = (Vertex3DN){ uv[0], uv[1], colour, normal_s8(q.x * inv), normal_s8(q.y * inv), normal_s8(q.z * inv), 0, p.x, p.y, p.z };
        } else {
            ((Vertex3D *)out)[j] = (Vertex3D){ uv[0], uv[1], modulate_colour(colour, c), p.x, p.y, p.z };
        }
    }
    sceKernelDcacheWritebackRange(out, n * out_stride);
    if (!lit)
        st_enable(GU_LIGHTING, 0); /* the GE batches before left it on */
    skin_cpu_batches++;
    const unsigned short *idx = b->idx;
    int indices = b->indices;
    if (bones_parked) { /* leave out the triangles with a corner on a parked bone */
        int parked = 0;
        for (int s = 0; s < b->bones; s++)
            parked |= bone_parked[b->palette[s]];
        if (parked && index_used + b->indices <= MAX_INDICES) {
            unsigned short *kept = index_pool + index_used; /* the GE reads it after this returns: the frame's pool */
            int k = 0;
            for (int t = 0; t + 2 < b->indices; t += 3) {
                int drop = 0;
                for (int c = 0; c < 3 && !drop; c++) {
                    const unsigned char *in = b->v + stride * b->idx[t + c];
                    for (int s = 0; s < b->bones; s++)
                        drop |= in[s] && bone_parked[b->palette[s]];
                }
                if (!drop)
                    kept[k] = b->idx[t], kept[k + 1] = b->idx[t + 1], kept[k + 2] = b->idx[t + 2], k += 3;
            }
            index_used += k;
            sceKernelDcacheWritebackRange(kept, k * 2);
            idx = kept, indices = k;
        }
    }
    if (!indices)
        return;
    draw_guarded_compact(GU_TRIANGLES, idx, indices, out, n, lit ? VT_3D | GU_NORMAL_8BIT : VT_3D, space, near, material, modulate, light, 0, 0, 0, 0);
}

/* 1: drawn on the GE; 0: the caller skins on the CPU */
/* b178: a battle shows a large flat triangle from Chie's hand with GE skinning (also with p4_skin_split 2, the batch
   data skinned on the CPU), none with p4_ge_skin 0. Every 32 frames each batch vertex is skinned from its u8 weights
   and palette and compared with the CPU path's sum over the RenderWare weights; differences over 4 units logged. */
#ifdef P4_HW_PROFILE
int p4_skin_diff = 0; /* 1: compare GE batch vertices with the CPU sum every 128 frames (b179 diagnostic) */
#else
#define p4_skin_diff 0
#endif
static unsigned skin_diff_logged, skin_diff_count, skin_diff_checked;
static void skin_diff(const Geometry *g, const Skin *skin, const SkinGeometry *e, int nbones)
{
    const V3 *verts = g->morphTarget->verts;
    for (int bi = 0; bi < e->batches; bi++) {
        const SkinBatch *b = &e->batch[bi];
        if (!b->src)
            continue;
        SkinLayout l = skin_layout(b->bones, e->nrm, e->packed);
        float step = e->packed ? e->pack[3] * (1.0f / 32768) : 0, moved = 3 * step * step + 1e-6f; /* s16 rounding */
        for (int vi = 0; vi < b->vertices; vi++) {
            const unsigned char *in = b->v + l.stride * vi;
            int j = b->src[vi];
            V3 bind;
            float uv[2];
            skin_vertex_read(in, &l, e->packed ? e->pack : 0, b->uvs, &bind, uv);
            V3 ge = { 0, 0, 0 }, ref = { 0, 0, 0 };
            for (int s = 0; s < b->bones; s++) {
                if (!in[s])
                    continue;
                V3 p = transform(&bind, &bones[b->palette[s]]);
                float w = in[s] / 128.0f;
                ge.x += p.x * w, ge.y += p.y * w, ge.z += p.z * w;
            }
            if (skin->maxWeights == 1)
                ref = transform(&verts[j], &bones[skin->indices[j][0]]);
            else
                for (int w = 0; w < skin->maxWeights && w < 4 && skin->weights[j][w] > 0; w++) {
                    V3 p = transform(&verts[j], &bones[skin->indices[j][w]]);
                    float k = skin->weights[j][w];
                    ref.x += p.x * k, ref.y += p.y * k, ref.z += p.z * k;
                }
            skin_diff_checked++;
            float dx = ge.x - ref.x, dy = ge.y - ref.y, dz = ge.z - ref.z, bx = bind.x - verts[j].x, by = bind.y - verts[j].y, bz = bind.z - verts[j].z;
            float d2 = dx * dx + dy * dy + dz * dz, b2 = bx * bx + by * by + bz * bz;
            if (!(d2 <= 16) || !(b2 <= moved)) {
                skin_diff_count++;
                if (skin_diff_logged < 40) {
                    skin_diff_logged++;
                    const unsigned char *ix = skin->indices[j];
                    const float *wt = skin->weights[j];
                    p4_log("TRACE skin diff geometry %p v%d j %d batch %d bones %d idx %d w %d u8 %d %d ge %d %d %d ref %d %d %d bind_moved %d locked %x\n", g, g->numVertices, j, bi, b->bones, skin->indices[j][0], (int)(skin->weights[j][0] * 1000), in[0], b->bones > 1 ? in[1] : 0, (int)ge.x, (int)ge.y, (int)ge.z, (int)ref.x, (int)ref.y, (int)ref.z, !(b2 <= moved), g->locked);
                }
            }
        }
    }
}
/* b180: in a battle bone 38 of Chie's 1829-vertex model (vertices 583-716, weight 1) skinned to coordinates past 2^31
   on the CPU and the GE alike (p4_skin_diff: both INT_MAX) - by its look the game parks a hidden part of the model
   there. The CPU path's guard clipper drops those triangles; the GE drew them as large flat triangles from her hand
   and head. A bone whose matrix is not finite or is beyond 1e7 sends its batches through skin_batch_cpu. */
static int matrix_sane(const Matrix *m)
{
    const float *f = &m->right.x;
    for (int k = 0; k < 15; k++) {
        if ((k & 3) == 3)
            continue;
        if (!(f[k] < 1e7f && f[k] > -1e7f))
            return 0;
    }
    return 1;
}
/* b619 p4_skin_sane_vfpu: matrix_sane for a whole skeleton in one pass: the largest |component| of all bones against 1e7. The
   VFPU's vmax orders by bits when an operand is NaN or infinite, so a NaN without its sign ends as the largest. One bone out:
   the loop below decides bone by bone, as before. PSP b604, profiled: ~30 k cycles a character, 600 a bone, for that loop.
   2: both, differences counted (skin sane check). 0: the loop. */
int p4_skin_sane_vfpu = 1;
P4_HOT static int bones_sane_vfpu(const Matrix *b, int n)
{
    unsigned top;
    if ((unsigned)b & 15 || n <= 0)
        return 0;
    __asm__ volatile(
        ".set push\n"
        ".set noreorder\n"
        "vzero.t C000\n"
        "1:\n"
        "lv.q C100, 0(%[b])\n"
        "lv.q C110, 16(%[b])\n"
        "lv.q C120, 32(%[b])\n"
        "lv.q C130, 48(%[b])\n"
        "vabs.t C100, C100\n"
        "vabs.t C110, C110\n"
        "vabs.t C120, C120\n"
        "vabs.t C130, C130\n"
        "vmax.t C100, C100, C110\n"
        "vmax.t C120, C120, C130\n"
        "addiu %[n], %[n], -1\n"
        "vmax.t C000, C000, C100\n"
        "vmax.t C000, C000, C120\n"
        "bgtz %[n], 1b\n"
        "addiu %[b], %[b], 64\n"
        "vmax.s S000, S000, S001\n"
        "vmax.s S000, S000, S002\n"
        "mfv %[top], S000\n"
        ".set pop\n"
        : [b] "+r"(b), [n] "+r"(n), [top] "=r"(top) : : "memory");
    return top < 0x4b189680u; /* 1e7f */
}
static int matrix_finite(const Matrix *m) /* exponent bits: safe under any float flags */
{
    const unsigned *u = (const unsigned *)&m->right.x;
    for (int k = 0; k < 15; k++)
        if ((k & 3) != 3 && (u[k] & 0x7f800000u) == 0x7f800000u)
            return 0;
    return 1;
}
/* b564 (issue #28; b529's log: ~795,000 bones out in 53 report windows). Which model, which bones, and where the bad
   value comes from: the pose (hierarchy matrix: animation, look-at, scale hook, a parked part), skinToBone (the
   model's data), or only their product. One line per hierarchy, animation and kind (parked / NaN), 48 at most. */
static void bone_out_note(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, int first, int nbones, int nan)
{
    static struct { const void *h, *anim; int nan; } seen[32];
    static unsigned next, lines;
    const unsigned *h = (const unsigned *)hierarchy;
    const char *interp = (const char *)h[8], *anim = interp ? *(const char **)interp : 0;
    for (int i = 0; i < 32; i++)
        if (seen[i].h == hierarchy && seen[i].anim == anim && seen[i].nan == nan)
            return;
    unsigned k = next++ & 31;
    seen[k].h = hierarchy, seen[k].anim = anim, seen[k].nan = nan;
    if (lines >= 48)
        return;
    lines++;
    int out = 0, run = 0;
    for (int i = first; i < nbones; i++)
        if (!matrix_sane(&bones[i]))
            out++;
    while (first + run < nbones && !matrix_sane(&bones[first + run]))
        run++;
    const Matrix *pose = &hierarchy->matrices[first], *stb = &skin->skinToBone[first];
    const char *from = !matrix_finite(pose) || !matrix_sane(pose) ? "pose" : !matrix_finite(stb) || !matrix_sane(stb) ? "skinToBone" : "product";
    p4_log("bones out: g %p v%d h %p f%x n%d age %d anim %p t %d ms fr %u: %s from %s, bone %d run %d, %d/%d out; pos %d %d %d rx %d/1000\n",
           (void *)g, g->numVertices, (void *)hierarchy, hierarchy->flags, hierarchy->numNodes,
           hanim_age(hierarchy), anim, interp ? (int)(*(const float *)(interp + 4) * 1000) : 0, cache_frame, nan ? "nan/inf" : "parked", from, first,
           run, out, nbones, matrix_finite(pose) ? (int)pose->pos.x : -1, matrix_finite(pose) ? (int)pose->pos.y : -1,
           matrix_finite(pose) ? (int)pose->pos.z : -1, matrix_finite(pose) ? (int)(pose->right.x * 1000) : -1);
}
/* b254: a far entry draws each dropped bone's vertices rigidly with the bone it follows. The game hides parts by
   moving or shrinking their bones (b180: a bone parked past 1e7); followed rigidly, they would show. This frame's
   pose must keep every dropped bone sane, near its scale and within twice its bind distance (+1) of its follower;
   otherwise the character is drawn from an entry with every bone. */

static int far_bones_sane(const SkinGeometry *e, const Hierarchy *hierarchy, int nbones)
{
    for (int i = 0; i < nbones && i < e->nmap; i++) {
        if (!e->bone_len || e->bone_len[i] < 0)
            continue;
        int a = e->bone_map[i];
        if (!matrix_sane(&bones[i]) || !matrix_sane(&bones[a]))
            return 0;
        const Matrix *mi = &hierarchy->matrices[i], *ma = &hierarchy->matrices[a];
        float si = mi->right.x * mi->right.x + mi->right.y * mi->right.y + mi->right.z * mi->right.z;
        float sa = ma->right.x * ma->right.x + ma->right.y * ma->right.y + ma->right.z * ma->right.z;
        if (!(si > sa * 0.25f && si < sa * 4)) /* scale within 2x (squared lengths) */
            return 0;
        float dx = mi->pos.x - ma->pos.x, dy = mi->pos.y - ma->pos.y, dz = mi->pos.z - ma->pos.z, limit = 2 * e->bone_len[i] * sqrtf(sa) + 1;
        if (!(dx * dx + dy * dy + dz * dz <= limit * limit))
            return 0;
    }
    return 1;
}
static int skin_call_key(const SkinBatch *b, const Material *m, int modulate, const SceneLight *light, unsigned h[2])
{
    unsigned w[48];
    int n = p4_skin_call ? call_inputs(w, m, modulate, light) : -1;
    if (n < 0)
        return 0;
    w[n++] = (unsigned)b, w[n++] = (unsigned)b->v, w[n++] = (unsigned)b->idx, w[n++] = b->vtype, w[n++] = b->indices;
    /* b241: a recorded draw holds the strip's address and count. Without them in the key, a geometry rebuilt at the
       same batch, vertex and list addresses (free then malloc of the same sizes, as when a battle loads) replayed
       the old record with the address of a strip that had been freed. */
    w[n++] = (unsigned)b->strip, w[n++] = b->strip_count;
    w[n++] = (unsigned)b->grp; /* b390: drawn as weight groups */
    call_key(w, n, h);
    return 1;
}

/* b259 p4_skin_list: a skinned character as one CALL, as static_list.h does for scenery. The batch loop is recorded
   once from a forgotten state, with the per-batch CALL replays off: the words (state, bone matrix blocks, textures,
   lights, draws) become the character's own list, kept in 3 copies (the GE reads a frame up to 2 frames late). Each
   frame the bone matrices are written into the next copy at the places the recording noted, then model matrix +
   CALL. The vertices are the skin cache entry's own (freed with it, after the GE). Key: materials and rasters,
   render/sky state, pixel mask, light, texture generation, camera, lit/modulate/space and the switches. Not with any
   bone outside the guard band or parked (those batches go through the CPU), not twice in one frame, not in the
   shadow pass. */
int p4_skin_list = 1;
typedef struct {
    unsigned key[6];
    const void *camera;
    unsigned last, retry;
    int words, draws, nbones, unique; /* unique: distinct bones among the nbones blocks */
    int blocks, wb_from; /* p4_bone_blocks: bone[] names one callable block per distinct bone, from word wb_from */
    unsigned *buf[3];
    unsigned short (*bone)[2]; /* word offset of a block's first data word, bone index */
    void *next; /* b761 p4_skin_instances: the list of the next instance drawn in the same frame */
    SlLive *live; /* b902: its lit materials, their words sent with the CALL */
    void *uv; /* b903: its UV words (SlUv), written into the frame's copy at each replay */
    const void **tex; /* b861 p4_skin_tex: the rasters the list binds (ntex, 255: too many, texgen decides), their key */
    unsigned texkey, texgen;
    unsigned char ntex;
    unsigned va; /* b865 p4_skin_alpha_patch: the materials' alpha recorded (key[5] bit 3 set) */
    unsigned char (*aint)[2]; /* per mesh: the material alphas that keep the recorded passes; 0: va only */
#ifdef P4_HW_PROFILE
    KcSnap kc; /* b860a p4_key_census */
#endif
} SkinList;
/* b761 p4_skin_instances N: up to N more lists a geometry, one per instance drawn in the same frame (a crowd of one NPC
   model, identical enemies). Before, only the first instance a frame replayed its list ("misses twice"); every other
   one built its GE words again every frame. Each extra list is a full copy (3 buffers): memory grows with the crowd
   (census: "skin instances"). 0: one list a geometry, as before (docs/flat_render.md). */
int p4_skin_instances = 0;
static unsigned sk_inst_hits, sk_inst_records, sk_inst_bytes;
static void **sk_at; /* where the list being recorded goes: &e->list or an instance's next */
/* 2026-11-30 p4_bone_blocks 1 (experiment, after Dissidia 012's shared bone packets; docs/dissidia_012_render.md):
   a skin list keeps one block per distinct bone (12 BONE_MATRIX_DATA words + RET) behind its RET, and every bone
   slot in the list becomes BONE_MATRIX_NUMBER, BASE, CALL block (3 words instead of 13). A replay writes each bone
   once (b568 census: replays wrote ~2 blocks per distinct bone) and writes back only the block area. The list is
   CALLed from the frame list (level 1), the blocks are level 2 (the GE's RADR1/RADR2) and CALL nothing; not taken
   while a static or skin list is being recorded (sl_recording, sk_recording: those lists are CALLed themselves;
   gu_object_stack_depth is no guide, the pipeline gate holds it at 1 for whole frames). Refused (normal list kept) when an
   address word in the list is not right after a BASE, since the CALL's BASE stays set.
   b570: on. PSP b569, 3 interleaved rounds: tank battle 44.03 -> 43.64 ms a frame (cpu -0.39), Heaven field cpu
   30.86 -> 30.48 ms (30 FPS either way), Junes 0 (pinned at 67 ms); picture the same; heap ~25 KB less. */
int p4_bone_blocks = 1;
static unsigned sk_block_lists, sk_block_refused, sk_block_nested;
static int sk_recording, sk_nbones;
enum { SK_BONES = 512 };
static unsigned **sk_bone_at; /* heap: .bss is full */
static unsigned char *sk_bone_of;
static unsigned sk_hits, sk_env_hits, sk_records, sk_refused[4], sk_misses[3];
/* 2026-11-30 census (Dissidia's bone blocks, docs/dissidia_012_render.md): bone blocks rewritten by list replays and
   how many of them were distinct bones; the difference is what one block per bone + a CALL per slot would save */
static unsigned sk_bone_blocks, sk_bone_unique;
static void sl_bury(void *p);
static unsigned sl_state_key(void);
static unsigned sl_material_key(const Geometry *g);
static void sl_forget(void);
static void sk_free(void *list)
{
    if (sg_n) /* b845 */
        sg_flush();
    for (SkinList *l = list, *next; l; l = next) { /* b761: and the instances' lists after it */
        next = l->next;
        if (l != list)
            sk_inst_bytes -= l->words * 12;
        for (int i = 0; i < 3; i++)
            sl_bury(l->buf[i]);
        free(l->bone);
        free(l->live), free(l->uv);
        free(l->tex);
        free(l->aint);
        free(l);
    }
}
/* the 12 BONE_MATRIX_DATA words of bone i, folded for packed positions as the batch loop does */
static void skin_bone_words(const SkinGeometry *e, int i, unsigned *out)
{
    const Matrix *bm = &bones[i];
    Matrix folded;
    if (e->packed) {
        const float *c = e->pack, s = e->pack[3];
        folded = *bm;
        folded.right = (V3){ bm->right.x * s, bm->right.y * s, bm->right.z * s };
        folded.up = (V3){ bm->up.x * s, bm->up.y * s, bm->up.z * s };
        folded.at = (V3){ bm->at.x * s, bm->at.y * s, bm->at.z * s };
        folded.pos = (V3){ bm->pos.x + c[0] * bm->right.x + c[1] * bm->up.x + c[2] * bm->at.x,
                           bm->pos.y + c[0] * bm->right.y + c[1] * bm->up.y + c[2] * bm->at.y,
                           bm->pos.z + c[0] * bm->right.z + c[1] * bm->up.z + c[2] * bm->at.z };
        bm = &folded;
    }
    const AliasWord *f = (const AliasWord *)bm;
    for (int row = 0; row < 4; row++)
        for (int col = 0; col < 3; col++)
            out[row * 3 + col] = 43u << 24 | f[row * 4 + col] >> 8;
}
static unsigned sp_material_key(const Geometry *g, unsigned *rgb, unsigned *alpha);
/* b861 p4_skin_tex: a skin list is kept through texture changes elsewhere. Its key leaves out the global
   texture_generation; the list keeps the rasters it binds (bind_raster notes them while it records) with their own
   generations (sl_tex_hash, as static lists since b439). A raster freed or changed bumps its own generation
   (raster_changed), so a list that bound a raster since freed, or a new raster at its address, still misses (issue #24).
   Too many rasters or a full generation table: texture_generation decides, as before. 0: as b860.
   p4_skin_tex_check (profiling): a list that the old key would have dropped is recorded again and compared with the
   one it would have replayed ("list check skin tex").
   b904: on. PPSSPP b900, RUSH 578: 75 of 80 lists a window were recorded again for this counter alone (2.6 ms each on the PSP) */
int p4_skin_tex = 1;
#ifdef P4_HW_PROFILE
int p4_skin_tex_check = 0;
#else
#define p4_skin_tex_check 0
#endif
static unsigned sk_tex_kept, sk_tex_global;
static unsigned sl_tex_hash(const void *const *tex, int n);
static int sk_tex_ok(const SkinList *l)
{
    if (!p4_skin_tex)
        return 1; /* texture_generation is in the key */
    if (rgen_full || l->ntex == 255 || (l->ntex && !l->tex))
        return l->texgen == texture_generation;
    return l->texkey == sl_tex_hash(l->tex, l->ntex);
}
/* 1: l is replayed only because p4_skin_tex keeps it (the global key would have recorded it again) */
static int sk_tex_saved(const SkinList *l) { return p4_skin_tex && l->texgen != texture_generation; }
/* b865 p4_skin_alpha_patch (on since b904): the materials' alpha leaves the key: it goes with the CALL as their RGB and
   the light do (live_words). b864 probe: 640 of 640 records made only by an alpha change (battle fades) differed in that
   word alone. The passes draw_tested chooses (one, two, or one untested) follow
   the alpha bounds, so the record keeps, per mesh, the material alphas that choose the same passes for each of its
   batches (sk_alpha_note); outside them the list is recorded again. Not with the pixel mask on: bind_mask writes the
   alpha as the stencil reference. *alpha: the alphas' hash, for lists without those ranges. */
int p4_skin_alpha_patch = 1;
enum { SK_AMESH = 48 };
static unsigned char sk_arange[SK_AMESH][2];
static int sk_arec, sk_anm, sk_amod; /* recording with the alpha out of the key; meshes; modulate */
static const Geometry *sk_ag; /* the geometry sk_key was made for (sk_alpha_in) */
static unsigned sk_ap_lists, sk_ap_exact, sk_ap_out;
/* b903: a skin list's inputs from RpMatFX/RpUVAnim. UV transforms: which materials have one (their values go into the
   frame's copy, sk_uv; a rotation is not drawn). env_ge: the reflections' texture and coefficient (unlit: x the
   colour, the blend FIX of skin_env_ge). *frame: the one frame all of them use (their texture matrix goes before
   the CALL). 0: they use several, no list */
static inline int skin_env_grp_on(void);
static int sk_fx_key(unsigned *key, const void **frame, const Geometry *g, int lit, int modulate, int env_ge)
{
    const Mesh *mesh = (const Mesh *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned h = 0;
    int envs = 0;
    for (int m = 0; m < g->mesh->numMeshes; m++) {
        const Material *mat = mesh[m].material;
        const Matrix *u = matfx_uv_matrix(mat);
        h = h * 3 + (u ? 1 + matfx_uv_is_rot(u) : 0);
        const unsigned char *e = env_ge ? matfx_env_entry(mat) : 0;
        if (!e)
            continue;
        const void *f = *(void *const *)e;
        if (envs++ && f != *frame)
            return 0;
        *frame = f;
        void **texture = *(void ***)(e + 4);
        const Raster *r = texture ? *texture : 0;
        unsigned w[7] = { h, m, *(const unsigned *)(e + 8), (unsigned)r, r ? (unsigned)r->originalPixels : 0, r ? (unsigned)r->palette : 0,
                          !lit && modulate ? mat->colour & 0xffffff : 0xffffff };
        h = hash_words(2166136261u, w, sizeof w);
    }
    *key = env_ge ? h ^ 0x80000000u ^ (unsigned)skin_env_grp_on() << 30 : h;
    return 1;
}
/* 0: no list for this draw (sk_fx_key) */
static int sk_key(unsigned key[6], unsigned *alpha, const void **env_frame, const Geometry *g, int lit, int modulate, const Matrix *space, int env_ge)
{
    unsigned rgb;
    int am = p4_skin_alpha_patch && !pixel_mask;
    *alpha = 0;
    key[0] = sl_state_key();
    key[1] = sp_material_key(g, &rgb, am ? alpha : 0);
    sk_ag = g, sk_amod = modulate;
    key[3] = p4_skin_tex ? 0x7e70u : texture_generation; /* b861: the list's own rasters instead (sk_tex_ok) */
    key[4] = state_bits() ^ (unsigned)p4_skin_alpha << 16 ^ (unsigned)p4_bone_direct << 18 ^ (unsigned)p4_bone_blocks << 19 ^ (unsigned)(p4_vram_skin != 0) << 20 /* b607 */;
    key[5] = (unsigned)lit | (unsigned)modulate << 1 | (space != 0) << 2 | (unsigned)am << 3;
    return sk_fx_key(&key[2], env_frame, g, lit, modulate, env_ge);
}
/* b865: the draw_tested choice for batch b at material alpha ma (tested_class), 3: not by the alpha */
static int sk_pass_of(const SkinBatch *b, unsigned ma)
{
    unsigned test = sky_state[3];
    int atst = test >> 1 & 7, afail = test >> 12 & 3, aref = (int)draw_alpha_reference(test);
    if (!p4_gs_test || !(test & 1) || !afail || atst == 1 || ((atst == 5 || atst == 6) && !aref) || !p4_gs_test_skip ||
        ((afail == 1 || afail == 2) && !render_state[RS_ZWRITE]) || (atst != 5 && atst != 6) || !p4_gs_mesh_alpha ||
        !p4_skin_alpha || b->alpha[1] < b->alpha[0])
        return 3;
    return tested_class(atst, afail, aref, bound_alpha_min, b->alpha[0] * ma / 255, (b->alpha[1] * ma + 254) / 255);
}
/* b865: while recording with the alpha out of the key, before a batch's draw_tested (its texture bound): its mesh's
   range narrowed to the alphas around ma that choose the same passes (they are monotonic in ma) */
static void sk_alpha_note(const SkinBatch *b, unsigned ma)
{
    int m = b->mesh;
    if (m >= SK_AMESH) {
        sk_anm = SK_AMESH + 1; /* no ranges: the recorded alpha only */
        return;
    }
    int c = sk_pass_of(b, ma), lo = ma, hi = ma;
    if (c == 3)
        return;
    while (lo > sk_arange[m][0] && sk_pass_of(b, lo - 1) == c)
        lo--;
    while (hi < sk_arange[m][1] && sk_pass_of(b, hi + 1) == c)
        hi++;
    sk_arange[m][0] = lo, sk_arange[m][1] = hi;
}
/* 1: l's passes hold for the materials' alpha now */
static int sk_alpha_ok(const SkinList *l, unsigned alpha)
{
    if (!(l->key[5] & 8) || l->va == alpha)
        return 1;
    if (!l->aint || !sk_ag) {
        sk_ap_exact++;
        return 0;
    }
    const Mesh *mesh = (const Mesh *)((const char *)sk_ag->mesh + sizeof(MeshHeader) + sk_ag->mesh->firstMeshOffset);
    for (int m = 0; m < sk_ag->mesh->numMeshes && m < SK_AMESH; m++) {
        unsigned ma = sk_amod ? mesh[m].material->colour >> 24 : 255;
        if (ma < l->aint[m][0] || ma > l->aint[m][1]) {
            sk_ap_out++;
            return 0;
        }
    }
    return 1;
}
/* 1: l may be replayed for the draw this key and alpha are of */
static int sk_ok(const SkinList *l, const unsigned key[6], unsigned alpha)
{
    return l->camera == current_camera && !memcmp(l->key, key, sizeof l->key) && sk_tex_ok(l) && sk_alpha_ok(l, alpha);
}
/* a list's CALL, for the frame's copy buf, under this light (b902; a zero light for an unlit character: its vertex
   colours go through the ambient colour) */
static void sk_uv(const SkinList *l, unsigned *buf);
static void sk_call(const SkinList *l, unsigned *buf, int lit)
{
    sk_uv(l, buf);
    SceneLight light = lit ? scene_lights() : (SceneLight){0};
    live_call(buf, l->live, &light, hash_words(2166136261u, &light, sizeof light));
}
/* p4_bone_blocks: l's 3 copies rebuilt as [list, a slot = BONENUM BASE CALL][RET][one 13-word block per distinct
   bone]; l->bone then names the blocks. 0: refused, l unchanged. */
static int sk_blocks(SkinList *l)
{
    const unsigned *src = l->buf[0];
    int k = l->words - 1, n = l->nbones, slot_of[256], unique = 0;
    for (int w = 0; w < k; w++) { /* address words must carry their own BASE: the slots' CALLs leave BASE changed */
        unsigned cmd = src[w] >> 24;
        if ((cmd == 0x01 || cmd == 0x02 || cmd == 0x08 || cmd == 0x09 || cmd == 0x0a) && (!w || src[w - 1] >> 24 != 0x10)) {
            sk_block_refused++;
            return 0;
        }
    }
    for (int j = 0; j < 256; j++)
        slot_of[j] = -1;
    for (int i = 0; i < n; i++) {
        if (i && l->bone[i][0] <= l->bone[i - 1][0] + 12) { /* blocks in list order, not overlapping */
            sk_block_refused++;
            return 0;
        }
        if (slot_of[l->bone[i][1]] < 0)
            slot_of[l->bone[i][1]] = unique++;
    }
    int at = k - 10 * n + 1, words = at + 13 * unique; /* at: the first block, behind the list's RET */
    unsigned *nb[3] = { 0, 0, 0 };
    unsigned short (*bone)[2] = malloc(unique * sizeof *bone);
    int ok = bone != 0;
    for (int c = 0; ok && c < 3; c++)
        ok = (nb[c] = memalign(16, words * 4)) != 0;
    if (!ok) {
        for (int c = 0; c < 3; c++)
            free(nb[c]);
        free(bone);
        sk_block_refused++;
        return 0;
    }
    for (int c = 0; c < 3; c++) {
        unsigned *d = nb[c];
        int p = 0, i = 0;
        for (int w = 0; w < k; w++) {
            if (i < n && w == l->bone[i][0] - 1) { /* src[w] is the slot's BONE_MATRIX_NUMBER */
                unsigned block = (unsigned)(nb[c] + at + 13 * slot_of[l->bone[i][1]]);
                d[p++] = src[w];
                d[p++] = 0x10u << 24 | (block >> 8 & 0xf0000); /* BASE */
                d[p++] = 0x0Au << 24 | (block & 0xffffff);      /* CALL */
                w += 12, i++;
                continue;
            }
            d[p++] = src[w];
        }
        d[p++] = 0x0Bu << 24; /* RET */
        for (int j = 0; j < n; j++) { /* each block from its bone's first slot; RET */
            unsigned *b = d + at + 13 * slot_of[l->bone[j][1]];
            memcpy(b, src + l->bone[j][0], 12 * 4);
            b[12] = 0x0Bu << 24;
        }
        sceKernelDcacheWritebackRange(d, words * 4);
    }
    for (int j = 0; j < n; j++)
        bone[slot_of[l->bone[j][1]]][0] = at + 13 * slot_of[l->bone[j][1]], bone[slot_of[l->bone[j][1]]][1] = l->bone[j][1];
    for (int c = 0; c < 3; c++)
        free(l->buf[c]), l->buf[c] = nb[c];
    free(l->bone);
    l->bone = bone, l->nbones = unique, l->words = words, l->wb_from = at, l->blocks = 1;
    sk_block_lists++;
    return 1;
}
/* b903: this frame's UV scale and offset into buf, a copy of l. Before, they stayed as recorded: a face whose eyes or
   mouth are an animated UV offset stood still until something else made the list again */
static void sk_uv(const SkinList *l, unsigned *buf)
{
    const SlUv *u = l->uv;
    for (int j = 0; u && j < u->n; j++) {
        unsigned *w = buf + u->mesh[j].at, o2 = w[2], o3 = w[3];
        sl_uv_write(w, &u->mesh[j]);
        if (w[2] != o2 || w[3] != o3)
            sl_uv_moved++;
        sceKernelDcacheWritebackRange(w, 16);
    }
}
/* the recorded words from..to into e's list (b761: into *at, e's list or an instance's after it); model matrix words
   left out, bone blocks noted */
static void sk_keep(SkinGeometry *e, void **at, const unsigned *from, const unsigned *to, const unsigned key[6], unsigned alpha)
{
    const unsigned *m0 = mesh_model_begin, *m1 = mesh_model_mark;
    if (!m0 || !m1 || m0 < from || m1 < m0 || m1 > to || sk_nbones > SK_BONES || !sk_bone_at || !sk_bone_of) {
        sk_refused[0]++;
        return;
    }
    int n = (m0 - from) + (to - m1), draws = 0;
    for (const unsigned *w = from; w < to; w++) {
        if (w == m0)
            w = m1;
        if (w >= to)
            break;
        unsigned cmd = *w >> 24;
        if (cmd == 0x08 || cmd == 0x0a || cmd == 0x0b || cmd == 0x0c || cmd == 0x0f) {
            sk_refused[1]++;
            return;
        }
        draws += cmd == 0x04;
    }
    SkinList *l = calloc(1, sizeof *l);
    unsigned short (*bone)[2] = malloc((sk_nbones ? sk_nbones : 1) * sizeof *bone);
    int ok = l && bone && n > 0 && n < 65535;
    for (int i = 0; ok && i < 3; i++)
        ok = (l->buf[i] = memalign(16, (n + 1) * 4)) != 0;
    if (!ok) {
        if (l)
            for (int i = 0; i < 3; i++)
                free(l->buf[i]);
        free(l), free(bone);
        sk_refused[2]++;
        return;
    }
    int k = 0;
    for (const unsigned *w = from; w < to; w++) {
        if (w == m0)
            w = m1;
        if (w >= to)
            break;
        l->buf[0][k++] = *w;
    }
    l->buf[0][k] = 0x0Bu << 24; /* RET */
    if (p4_vram_skin) { /* b605: the streams from eDRAM, as far as there is room */
        for (int q = 0; q < e->batches; q++) {
            const SkinBatch *b = &e->batch[q];
            vs_block(b->v), vs_block(b->strip);
            for (int j = 0; j < b->ngroups; j++)
                vs_block(b->grp[j].v), b->grp[j].prim == GU_TRIANGLE_STRIP ? vs_block(b->grp[j].idx) : 0;
        }
        vs_translate(l->buf[0], k);
    }
    for (int i = 0; i < sk_nbones; i++) {
        const unsigned *at = sk_bone_at[i];
        int off = (at - from) - (at > m0 ? m1 - m0 : 0);
        if (at < from || at + 13 > to || (at >= m0 && at < m1) || off < 0 || off + 13 > k || l->buf[0][off] >> 24 != 42) {
            for (int j = 0; j < 3; j++)
                free(l->buf[j]);
            free(l), free(bone);
            sk_refused[3]++;
            return;
        }
        bone[i][0] = off + 1, bone[i][1] = sk_bone_of[i];
    }
    unsigned char seen[256 / 8] = { 0 };
    int unique = 0;
    for (int i = 0; i < sk_nbones; i++) {
        unique += !(seen[sk_bone_of[i] >> 3] >> (sk_bone_of[i] & 7) & 1);
        seen[sk_bone_of[i] >> 3] |= 1 << (sk_bone_of[i] & 7);
    }
    l->unique = unique;
    memcpy(l->buf[1], l->buf[0], (k + 1) * 4);
    memcpy(l->buf[2], l->buf[0], (k + 1) * 4);
    memcpy(l->key, key, sizeof l->key);
    l->camera = current_camera, l->words = k + 1, l->draws = draws, l->nbones = sk_nbones, l->bone = bone, l->last = cache_frame;
    KC((l->kc = kc_pending, kc_rec[1]++, kc_rec_bytes[1] += (k + 1) * 12));
    l->texgen = texture_generation, l->ntex = 255; /* b861 p4_skin_tex */
    if (sl_ntex <= SL_TEX && (!sl_ntex || (l->tex = malloc(sl_ntex * sizeof *l->tex)))) {
        if (sl_ntex)
            memcpy(l->tex, sl_tex, sl_ntex * sizeof *l->tex);
        l->ntex = sl_ntex, l->texkey = sl_tex_hash(l->tex, l->ntex);
    } else
        sk_tex_global++;
    if (p4_bone_blocks && sk_nbones)
        sk_blocks(l);
    l->va = alpha;
    int bad = 0;
    for (int i = 0; i < 3 && !bad; i++) { /* b902: the light's places, the same in the 3 copies */
        free(l->live);
        l->live = live_sites(l->buf[i], (l->blocks ? l->wb_from : l->words) - 1, &bad);
        sceKernelDcacheWritebackRange(l->buf[i], l->words * 4);
    }
    if (!bad && sl_uv_n) { /* b903: and the UV words' */
        bad = !(l->uv = sl_uv_take(l->buf[0], (l->blocks ? l->wb_from : l->words) - 1));
        for (int i = 0; i < 3 && !bad; i++)
            sk_uv(l, l->buf[i]);
    }
    if (bad) {
        sk_free(l);
        sk_refused[3]++;
        return;
    }
    if ((key[5] & 8) && sk_anm <= SK_AMESH && (l->aint = malloc(sk_anm * 2 + 1))) /* b865 */
        memcpy(l->aint, sk_arange, sk_anm * 2), sk_ap_lists++;
    SkinList *old = *at;
    if (old)
        l->next = old->next, old->next = 0;
    if (at != &e->list)
        sk_inst_bytes += l->words * 12, sk_inst_records++;
    if (old && at != &e->list)
        sk_inst_bytes -= old->words * 12;
    sk_free(old);
    *at = l;
    sk_records++;
}
/* b357 p4_skin_guard 0 (experiment): characters are small triangles, so no bone-sphere test against the guard band;
   only non-finite (parked) bones still send their batches to the CPU. A triangle crossing the near plane with a corner
   behind the eye is dropped by the GE (b101): small holes when the camera is inside a character. 1: as before.
   b388: 0 by default (PPSSPP Margaret: sguard 241k -> 185k cycles a frame). */
int p4_skin_guard = 0;
static void sk_report(void)
{
    if (p4_skin_tex) /* b861 */
        p4_log("skin list tex 1: replays kept through texture_generation %u, lists on the global key %u per 256 frames\n", sk_tex_kept,
               sk_tex_global);
    sk_tex_kept = sk_tex_global = 0;
    if (p4_skin_alpha_patch) /* b865 */
        p4_log("skin alpha patch 1: lists recorded with alpha ranges %u; misses out of range %u, no ranges %u per 256 frames\n", sk_ap_lists,
               sk_ap_out, sk_ap_exact);
    sk_ap_lists = sk_ap_out = sk_ap_exact = 0;
    p4_log("skin list %d per 256 frames: hits %u records %u; misses key %u twice %u retry %u; refused marks %u flow %u memory %u bones %u; with an env map hits %u\n",
           p4_skin_list, sk_hits, sk_records, sk_misses[0], sk_misses[1], sk_misses[2], sk_refused[0], sk_refused[1], sk_refused[2],
           sk_refused[3], sk_env_hits);
    p4_log("skin list bone blocks per 256 frames: %u written, %u distinct bones\n", sk_bone_blocks, sk_bone_unique);
    if (p4_skin_instances || sk_inst_bytes)
        p4_log("skin instances %d: hits %u records %u per 256 frames; lists hold %u KB\n", p4_skin_instances, sk_inst_hits,
               sk_inst_records, sk_inst_bytes / 1024);
    sk_inst_hits = sk_inst_records = 0;
    if (p4_bone_blocks)
        p4_log("skin bone blocks 1: lists %u refused %u nested %u (blocks written above: one per distinct bone)\n", sk_block_lists,
               sk_block_refused, sk_block_nested);
    sk_block_lists = sk_block_refused = sk_block_nested = 0;
    sk_hits = sk_env_hits = sk_records = sk_bone_blocks = sk_bone_unique = 0;
    memset(sk_misses, 0, sizeof sk_misses), memset(sk_refused, 0, sizeof sk_refused);
}
/* b359 p4_matfx_env_ge 1: a GE-skinned character's MatFX env map drawn by the GE, as Burnout Legends draws its car
   reflections: right after each env batch (its bones still in the GE), the same vertices again with the texture
   coordinates generated from the normalized normal through the texture matrix (TMAP 0x201): rotation into the env
   space x 0.5 + 0.5, the formula of matfx_env_pass in rwsky.c. Vertex colour (prelit or white) x env texture, and
   the material colour x coefficient as the blend FIX: (Cs x fix) + Cd. The batches carry s8 normals for this even
   unlit (SkinGeometry.nrm). b903: in the character's skin list; the texture matrix follows the camera, so it is sent
   before the CALL (skin_env_matrix). 0: as b358, such a character takes the CPU skin path
   (p4_matfx_env_skin). */
/* b542: on by default. PSP b541, a Heaven battle with three env-mapped angel Shadows: with 0 their atomics were skinned
   on the CPU (positions and normals in two passes, 12 calls, 5.5 ms a frame); with 1 they stay GE-skinned with the env
   pass on the GE: frames 94-99 -> 66 ms, picture judged the same by the user (b359 had no scene to test it in). */
int p4_matfx_env_ge = 1;
/* b635 p4_matfx_env_ge_lit: a lit character (p4_light_char) keeps the GE env pass instead of the CPU skin path. The PS2's
   env pass carries the base pass's lit colour x the coefficient (docs/lighting.md): here the env draw keeps the base
   pass's GE lights (bind_ge_light folds the material colour into them), so FIX is the coefficient alone. The lit stream's
   s8 normals feed both the light and the texture matrix. 0: lit env characters skinned on the CPU, as b633. */
int p4_matfx_env_ge_lit = 1;
/* b635 p4_matfx_env_grp: the GE env pass of a batch whose original was freed for its weight groups (p4_skin_drop_original,
   the default since b398) drawn from the groups. Before, such a batch had no env pass at all: GE-skinned env maps (the
   party's TV glasses in battle, b542's angel Shadows) drew no reflection. -1: follows p4_light_char (b632's picture with
   lighting off, until checked on the PSP); 0 never; 1 always. */
int p4_matfx_env_grp = -1;
static unsigned matfx_env_ge_draws, matfx_env_ge_lit_draws, matfx_env_ge_grp_draws;
extern int p4_light_char;
static inline int skin_env_grp_on(void) { return p4_matfx_env_grp < 0 ? p4_light_char : p4_matfx_env_grp; }
/* the texture matrix: a normal (of a vertex in space) into the frame's, or the camera's, x and y */
static void skin_env_matrix(const void *frame, const Matrix *space)
{
    const Matrix identity = { .right = { 1, 0, 0 }, .up = { 0, 1, 0 }, .at = { 0, 0, 1 } };
    const Matrix *m = space ? space : &identity;
    const V3 *mrow[3] = { &m->right, &m->up, &m->at };
    const Matrix *env = frame ? p4r_003e9700((void *)frame) : (const Matrix *)((char *)current_camera + CAMERA_VIEW);
    float r[3][2];
    for (int a = 0; a < 3; a++) {
        const V3 *row = mrow[a];
        if (frame) { /* orthonormal LTM: its inverse rotation is the transpose */
            r[a][0] = row->x * env->right.x + row->y * env->right.y + row->z * env->right.z;
            r[a][1] = row->x * env->up.x + row->y * env->up.y + row->z * env->up.z;
        } else {
            r[a][0] = row->x * env->right.x + row->y * env->up.x + row->z * env->at.x;
            r[a][1] = row->x * env->right.y + row->y * env->up.y + row->z * env->at.y;
        }
    }
    ScePspFMatrix4 t = { { 0.5f * r[0][0], 0.5f * r[0][1], 0, 0 }, { 0.5f * r[1][0], 0.5f * r[1][1], 0, 0 },
                         { 0.5f * r[2][0], 0.5f * r[2][1], 0, 0 }, { 0.5f, 0.5f, 1, 1 } };
    sceGuSetMatrix(GU_TEXTURE, &t);
}
static void skin_env_ge(const unsigned char *e, const Material *material, int modulate, const Matrix *space, const SkinBatch *batch, int lit)
{
    float coef = *(const float *)(e + 8);
    void **texture = *(void ***)(e + 4);
    if (!(coef > 0) || !texture)
        return;
    if (coef > 1)
        coef = 1;
    unsigned mc = lit ? 0xffffffff : modulate ? material->colour : 0xffffffff, fix = 0; /* lit: mc is in the lights */
    for (int s = 0; s < 24; s += 8)
        fix |= (unsigned)((mc >> s & 0xff) * coef + 0.5f) << s;
    st_enable(GU_LIGHTING, lit); /* lit: the lights bind_ge_light left for the base pass */
    matfx_env_ge_lit_draws += lit != 0;
    st_enable(GU_ALPHA_TEST, 0);
    st_enable(GU_DEPTH_TEST, 1);
    st_depth_func(GU_GEQUAL);
    st_depth_mask(GU_FALSE); /* depth write on, as matfx_env_pass */
    st_enable(GU_STENCIL_TEST, 0);
    st_pixel_mask(pixel_mask | 0xff000000); /* our alpha byte is the stencil: leave it */
    sceGuBlendFunc(GU_ADD, GU_FIX, GU_FIX, fix, 0xffffff);
    gs.blend_known = 0;
    bind_raster(*texture, GU_REPEAT);
    bind_texscale(0);
    if (!sk_recording) /* else sent before the list */
        skin_env_matrix(*(void *const *)e, space);
    sceGuTexProjMapMode(GU_NORMALIZED_NORMAL);
    sceGuTexMapMode(GU_TEXTURE_MATRIX, 0, 0);
    if (!batch->v && batch->grp) { /* b635: the original is gone, the groups carry the same vertices (normals included) */
        int nocol = batch->grp[0].nocol;
        if (nocol) /* as the base pass: the batch's one colour as the ambient material */
            ge_word(0x55, batch->grp[0].colour), ge_word(0x58, batch->grp[0].colour >> 24);
        for (int i = 0; i < batch->ngroups; i++)
            gu_draw(batch->grp[i].prim, batch->grp[i].vtype, batch->grp[i].count, batch->grp[i].idx, batch->grp[i].v);
        if (nocol)
            ge_word(0x55, 0xffffff), ge_word(0x58, 255);
        matfx_env_ge_grp_draws++;
    } else if (batch->strip) {
        gu_draw(GU_TRIANGLE_STRIP, batch->vtype, batch->strip_count, batch->strip, batch->v);
    } else
        gu_draw(GU_TRIANGLES, batch->vtype, batch->indices, batch->idx, batch->v);
    sceGuTexProjMapMode(GU_POSITION);
    sceGuTexMapMode(GU_TEXTURE_COORDS, 0, 0);
    matfx_env_ge_draws++;
}
/* b409 p4_anim_trace: once a drawn frame per visible hierarchy, its current clip (currentAnim's animation) and time;
   a clip change, or a time going back that is not a loop's wrap, is logged: where a moment of animation plays again
   (Margaret's book lift). 1: those (400 lines); 2: loop wraps too; p4_anim_trace_h: that hierarchy's pose every drawn
   frame. b410, 3 (an empty ANIMTRACE file next to the EBOOT, release builds too): changes and backward times, the
   pose of a hierarchy for AT_WATCH drawn frames after each of its clip changes, and a one-shot clip that wrapped just
   before its change ("wrap before switch"); 6000 lines. Off by default. */
int p4_anim_trace = 0; /* release too: an ANIMTRACE file turns it on (main.c) */
unsigned p4_anim_trace_h; /* b409: a hierarchy whose pose is logged every drawn frame (TRACE pose) */
enum { AT_SLOTS = 32, AT_WATCH = 45 };
static struct { const void *h, *anim; float t; unsigned frame, watch_until, wrap_frame, pose_frame; } at_slot[AT_SLOTS];
static unsigned at_logged;
static void anim_trace_pose(const Hierarchy *h, const void *anim, float t)
{
    if (!h->matrices || h->numNodes <= 0)
        return;
    float sx = 0, sy = 0, sz = 0, top = -1e30f;
    for (int i = 0; i < h->numNodes; i++) {
        const V3 *p = &h->matrices[i].pos;
        sx += p->x, sy += p->y, sz += p->z;
        if (p->y > top)
            top = p->y;
    }
    float n = (float)h->numNodes;
    at_logged++;
    p4_log("TRACE pose h %p frame %u clip %p t %d mean %d %d %d top %d skip_run %d\n", h, cache_frame, anim, (int)(t * 1000),
           (int)(sx / n * 1000), (int)(sy / n * 1000), (int)(sz / n * 1000), (int)(top * 1000), skip_run);
}
static void anim_trace(const Hierarchy *h)
{
    const char *ip = (const char *)((void *const *)h)[8];
    if (!ip)
        return;
    const void *anim = *(void *const *)ip;
    float t = *(const float *)(ip + 4);
    unsigned cap = p4_anim_trace == 3 ? 6000 : 2000;
    int free_i = -1;
    for (int i = 0; i < AT_SLOTS; i++) {
        if (at_slot[i].h == h) {
            if (at_slot[i].frame == cache_frame)
                return;
            float dur = anim ? *(const float *)((const char *)anim + 0xC) : 0;
            int wrap = anim == at_slot[i].anim && t < at_slot[i].t - 0.001f && at_slot[i].t > dur - 0.1f && t < 0.1f;
            int back = anim == at_slot[i].anim && t < at_slot[i].t - 0.001f && (p4_anim_trace == 2 || !wrap);
            int change = anim != at_slot[i].anim;
            if (at_logged < cap && (change || back)) {
                at_logged++;
                p4_log("TRACE anim %s h %p clip %p -> %p t %d -> %d ms dur %d ms frame %u skip_run %d\n", change ? "switch" : "back",
                       h, at_slot[i].anim, anim, (int)(at_slot[i].t * 1000), (int)(t * 1000), (int)(dur * 1000), cache_frame, skip_run);
            }
            if (p4_anim_trace == 3) {
                if (change && at_slot[i].wrap_frame && cache_frame - at_slot[i].wrap_frame <= 10 && at_logged < cap) {
                    at_logged++;
                    p4_log("TRACE anim wrap before switch h %p clip %p wrapped at frame %u, switched at %u\n", h, at_slot[i].anim,
                           at_slot[i].wrap_frame, cache_frame);
                }
                if (wrap)
                    at_slot[i].wrap_frame = cache_frame;
                else if (change)
                    at_slot[i].wrap_frame = 0;
                if (change)
                    at_slot[i].watch_until = cache_frame + AT_WATCH;
                if ((int)(at_slot[i].watch_until - cache_frame) >= 0 && at_slot[i].watch_until && at_logged < cap)
                    anim_trace_pose(h, anim, t);
            }
            if (p4_anim_trace_h && (unsigned)h == p4_anim_trace_h && at_logged < cap)
                anim_trace_pose(h, anim, t);
            at_slot[i].anim = anim, at_slot[i].t = t, at_slot[i].frame = cache_frame;
            return;
        }
        if (!at_slot[i].h && free_i < 0)
            free_i = i;
    }
    if (free_i >= 0)
        at_slot[free_i].h = h, at_slot[free_i].anim = anim, at_slot[free_i].t = t, at_slot[free_i].frame = cache_frame,
        at_slot[free_i].watch_until = at_slot[free_i].wrap_frame = 0;
}
/* b845 p4_skin_group (experiment, off): a character whose recorded list can be replayed only gets its CALL now; the pose,
   the bone products, the sanity check and the bone words of all such characters are made together, right before the stall
   address passes the first CALL (sg_flush). Draw order and GE words are the immediate path's. A character whose bones
   turn out not sane has its CALL blanked for this frame and takes the immediate path afterwards. Anything unusual (env
   pass, sheared shadows, camera textures, far bones, probes, instances) is immediate. 0: bones written before each CALL. */
int p4_skin_group = 0;
enum { SG_MAX = 8 };
static struct { SkinGeometry *e; const Geometry *g; const Skin *skin; const Hierarchy *h; SkinList *l; unsigned *buf, *call, *end; float w[4]; } sg_q[SG_MAX];
static const Hierarchy *sg_bad_h[4];
static unsigned sg_bad_n, sg_groups, sg_chars, sg_bad;
static void sg_flush(void)
{
    unsigned n = sg_n;
    sg_n = 0; /* skin_bones and the pose update come back here */
    unsigned p4sk = P4_SUB_BEGIN(); /* b845: 0x10e one group's bones */
    sg_groups++, sg_chars += n;
    for (unsigned i = 0; i < n; i++) {
        SkinGeometry *e = sg_q[i].e;
        SkinList *l = sg_q[i].l;
        unsigned *buf = sg_q[i].buf;
        const Hierarchy *h = sg_q[i].h;
        bone_check_geometry = sg_q[i].g;
        int nbones = skin_bones(sg_q[i].skin, h);
        if (nbones <= 0 || !bones_sane_vfpu(bones, nbones)) {
            for (unsigned *w = sg_q[i].call; w < sg_q[i].end; w++) /* its CALLs to NOPs: the list goes to the GE only after this */
                if (*w >> 24 == 0x0A)
                    *w = 0;
            sg_bad_h[sg_bad_n++ & 3] = h;
            sg_bad++;
            continue;
        }
        const Matrix *root = &h->matrices[0];
        const float *w = sg_q[i].w;
        anim_seen_at(h, root->pos.x * w[0] + root->pos.y * w[1] + root->pos.z * w[2] + w[3], 0);
        for (int k = 0; k < l->nbones; k++)
            skin_bone_words(e, l->bone[k][1], buf + l->bone[k][0]);
        sceKernelDcacheWritebackRange(buf + l->wb_from, (l->words - l->wb_from) * 4);
    }
    P4_SUB_END(p4sk, 0x10e);
}
static void sg_report(void)
{
    if (p4_skin_group || sg_groups)
        p4_log("skin group %d: groups %u characters %u not sane %u per window\n", p4_skin_group, sg_groups, sg_chars, sg_bad);
    sg_groups = sg_chars = sg_bad = 0;
}
static int draw_skinned_grouped(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, const Matrix *model, int lit, int modulate)
{
    if (!p4_skin_list || shadow_shear_m || !p4_bone_direct || !p4_state_cache || p4_draw_batch <= 1 || p4_probe_3d || p4_hide_material ||
        rtt_target || p4_batch_stats || sl_recording || sk_recording || p4_skin_instances || p4_skin_guard || p4_skin_split == 2 ||
        p4_skin_sane_vfpu != 1 || p4_probe_bind_pose || p4_bone_check || p4_bone_census || p4_skin_diff || gu_object_stack_depth > (gate_closed != 0))
        return 0;
    for (int i = 0; i < 4; i++)
        if (sg_bad_h[i] == hierarchy)
            return 0;
    int nbones = skin->numBones < hierarchy->numNodes ? skin->numBones : hierarchy->numNodes;
    if (nbones <= 0 || nbones > MAX_BONES)
        return 0;
    skin_bones_now = 0;
    skin_hierarchy_now = hierarchy;
    SkinGeometry *e = skin_geometry(g, skin, nbones, lit, lit);
    if (!e || e->bone_map || e->nradius < nbones)
        return 0;
    SkinList *l = e->list;
    if (!l || l->last == cache_frame || l->camera != current_camera)
        return 0;
    const Matrix *space = (hierarchy->flags & HIERARCHY_LOCAL_SPACE) ? model : 0;
    unsigned sk[6], alpha;
    const void *env_frame;
    if (!sk_key(sk, &alpha, &env_frame, g, lit, modulate, space, 0) || !sk_ok(l, sk, alpha))
        return 0;
    if (sg_n == SG_MAX)
        sg_flush();
    Mat4 m;
    guard_matrix_cached(m, space);
    l->last = cache_frame;
    begin_frame();
    gu_mesh_begin();
    set_camera();
    if (space)
        set_matrix(GU_MODEL, space);
    else {
        ScePspFMatrix4 identity;
        gumLoadIdentity(&identity);
        sceGuSetMatrix(GU_MODEL, &identity);
    }
    unsigned *buf = l->buf[cache_frame % 3], *w = gu_list->current;
    sk_call(l, buf, lit);
    sg_q[sg_n].e = e, sg_q[sg_n].g = g, sg_q[sg_n].skin = skin, sg_q[sg_n].h = hierarchy, sg_q[sg_n].l = l;
    sg_q[sg_n].buf = buf, sg_q[sg_n].call = w, sg_q[sg_n].end = gu_list->current;
    for (int i = 0; i < 4; i++)
        sg_q[sg_n].w[i] = m[i][3];
    sg_n++;
    sl_forget();
    replay.valid = 0;
    sk_hits++;
    sk_bone_blocks += l->nbones, sk_bone_unique += l->unique;
    bones_sent += l->nbones;
    mesh_draw_calls += l->draws;
    draws_since_stall += l->draws; /* the next other draw moves the stall, and with it makes the bones */
    skin_ge_draws++;
    skin_ge_batches += e->batches;
    return 1;
}
static int draw_skinned_ge(const Geometry *g, const Skin *skin, const Hierarchy *hierarchy, const Matrix *model, int lit, int modulate, int env_ge)
{
    if (p4_skin_group && !env_ge && draw_skinned_grouped(g, skin, hierarchy, model, lit, modulate))
        return 1;
    MB_NEED(hierarchy); /* b840 */
    if (p4_anim_trace)
        anim_trace(hierarchy);
    prof_begin(PROF_SBONES);
    unsigned p4sk = P4_SUB_BEGIN(); /* b827: 0x103 bones and skin entry, 0x104 guard, 0x105 draw */
    bone_check_geometry = g;
    unsigned p4s2 = P4_SUB_BEGIN(); /* b829: 0x10c skin_bones (with a deferred pose materialised), 0x10d skin_geometry */
    int nbones = skin_bones(skin, hierarchy);
    P4_SUB_END(p4s2, 0x10c);
    p4s2 = P4_SUB_BEGIN();
    skin_bones_now = 0;
    skin_hierarchy_now = hierarchy;
    skin_why_now = CW_BONES;
    SkinGeometry *e = nbones > 0 ? skin_geometry(g, skin, nbones, lit, lit || env_ge) : 0;
    if (e && e->bone_map && !far_bones_sane(e, hierarchy, nbones)) {
        skin_far_fallbacks++;
        skin_bones_now = 0;
        e = skin_geometry(g, skin, nbones, lit, lit || env_ge);
    }
    P4_SUB_END(p4s2, 0x10d);
    P4_SUB_END(p4sk, 0x103);
    prof_end(PROF_SBONES);
    if (e && e->nradius < nbones)
        skin_why_now = CW_RADIUS;
    if (!e || e->nradius < nbones)
        return 0;
    if (p4_bone_census)
        bone_census_note(hierarchy, e->used);
    /* A skinned vertex is a weighted mean of points within radius[i] of joint i; the guard band is convex, so it is
       inside when every joint's sphere is (one sphere round the whole skeleton crossed the near plane: b76 r 520). */
    const Matrix *space = (hierarchy->flags & HIERARCHY_LOCAL_SPACE) ? model : shadow_shear_m; /* world bones; b186 shadow: sheared */
    { /* b177 probe: the battle's character shadows (ATEST 0x7F06B) flatten the clump's frame before the hierarchy update */
        static unsigned shown;
        unsigned t = sky_state[3] & 0xfffff;
        if ((t == 0x7f06b || t == 0x717fb) && shown < 48 && !(cache_frame & 31)) {
            shown++;
            const Matrix *h0 = &hierarchy->matrices[0];
            p4_log("TRACE %s h %p flags %x bone0 up %d %d %d pos %d %d %d space %p up %d %d %d colour %08x\n", t == 0x7f06b ? "shadowpass" : "mainpass", hierarchy,
                   hierarchy->flags, (int)(h0->up.x * 1000), (int)(h0->up.y * 1000), (int)(h0->up.z * 1000), (int)h0->pos.x,
                   (int)h0->pos.y, (int)h0->pos.z, space, space ? (int)(space->up.x * 1000) : 0, space ? (int)(space->up.y * 1000) : 0,
                   space ? (int)(space->up.z * 1000) : 0, ((const Material *)0) ? 0 : 0);
        }
    }
    if (p4_skin_diff && !(cache_frame & 127))
        skin_diff(g, skin, e, nbones);
    float near = *(float *)((char *)current_camera + CAMERA_NEAR) * 1.01f;
    Mat4 m;
    prof_begin(PROF_SGUARD);
    p4sk = P4_SUB_BEGIN();
    guard_matrix_cached(m, space); /* b619: view x projection once a camera */
    {
        const Matrix *root = &hierarchy->matrices[0]; /* its clip w: how far the character is (anim depth bins) */
        anim_seen_at(hierarchy, root->pos.x * m[0][3] + root->pos.y * m[1][3] + root->pos.z * m[2][3] + m[3][3], model);
    }
    float planes[5][4], plane_len[5];
    if (p4_skin_guard_fast && p4_skin_guard)
        guard_sphere_planes(m, near, planes, plane_len);
    static unsigned char bone_out[MAX_BONES];
    int any_out = 0;
    bones_parked = 0;
    int all_sane = p4_skin_sane_vfpu && !p4_skin_guard && p4_skin_split != 2 && bones_sane_vfpu(bones, nbones);
    if (all_sane) {
        memset(bone_out, 0, nbones), memset(bone_parked, 0, nbones);
        skin_sane_fast++;
    }
    if (p4_skin_sane_vfpu == 2) {
        int sane = 1;
        for (int i = 0; i < nbones; i++)
            sane &= matrix_sane(&bones[i]);
        skin_sane_checks++, skin_sane_diffs += sane != bones_sane_vfpu(bones, nbones);
    }
    for (int i = all_sane ? nbones : 0; i < nbones; i++) {
        bone_out[i] = 0;
        bone_parked[i] = 0;
        if (!matrix_sane(&bones[i])) {
            bone_parked[i] = 1;
            bones_parked = 1;
            bone_out[i] = 1; /* its vertices reach no sane place: the CPU batch path drops them, as the PS2's clipper did */
            any_out = 1;
            skin_nonfinite_bones++;
            int nan = !matrix_finite(&bones[i]);
            skin_nan_bones += nan;
            if (i == 0 || !bone_parked[i - 1] || nan) /* the first out bone of a run names the draw (rate-limited inside) */
                bone_out_note(g, skin, hierarchy, i, nbones, nan);
            continue;
        }
        if (e->radius[i] <= 0 || !p4_skin_guard)
            continue;
        const Matrix *pose = &hierarchy->matrices[i];
        float scale = sqrtf(pose->right.x * pose->right.x + pose->right.y * pose->right.y + pose->right.z * pose->right.z);
        float sphere[4] = { pose->pos.x, pose->pos.y, pose->pos.z, e->radius[i] * (scale > 1 ? scale : 1) };
        int inside = p4_skin_guard_fast ? guard_sphere_inside_planes(planes, plane_len, sphere) : guard_sphere_inside(m, sphere, near);
        if (!inside && p4_skin_guard_fast && e->box) { /* b385: the bone's box, tighter than its sphere */
            inside = skin_box_inside(planes, pose, e->box + i * 6);
            skin_box_saved += inside;
        }
        if (p4_skin_guard_fast && p4_skin_guard_check) {
            skin_guard_checks++;
            skin_guard_diffs += inside != guard_sphere_inside(m, sphere, near);
        }
        if (!inside && !p4_skin_split) {
            skin_why_now = CW_GUARD;
            skin_ge_fallbacks++;
            P4_SUB_END(p4sk, 0x104);
            prof_end(PROF_SGUARD);
            return 0;
        }
        bone_out[i] = !inside || p4_skin_split == 2; /* 2: every batch through skin_batch_cpu, to check it against the GE */
        any_out |= bone_out[i];
    }
    skin_ge_fallbacks += any_out;
    P4_SUB_END(p4sk, 0x104);
    prof_end(PROF_SGUARD);
    prof_begin(PROF_SDRAW);
    p4sk = P4_SUB_BEGIN();
    unsigned sk[6], alpha = 0, *sk_from = 0, sk_rec_before = 0;
    const unsigned *sk_ref = 0; /* p4_list_check: the copy a replay would have used, compared with the list recorded now */
    int sk_ref_words = 0, sk_ref_tex = 0;
    int sk_rec = 0;
    const void *env_frame = 0; /* of its env maps */
    int listed = p4_skin_list && !any_out && !bones_parked && !shadow_shear_m && p4_bone_direct && p4_state_cache && p4_draw_batch > 1 && !p4_probe_3d &&
        !p4_hide_material && !rtt_target && !p4_batch_stats &&
        !(p4_bone_blocks && (sl_recording || sk_recording) && ++sk_block_nested);
    if (listed) {
        p4s2 = P4_SUB_BEGIN(); /* b829: 0x10a the skin list key */
        listed = sk_key(sk, &alpha, &env_frame, g, lit, modulate, space, env_ge);
        P4_SUB_END(p4s2, 0x10a);
    }
    if (listed) {
        sk_at = &e->list;
        SkinList *l = *sk_at;
        if (p4_skin_instances) { /* b761: the first list not drawn this frame, one with this key and camera first */
            void **free_at = 0;
            int n = 0, matched = 0;
            for (; l && n <= p4_skin_instances; n++, sk_at = &l->next, l = *sk_at)
                if (l->last != cache_frame) {
                    if (sk_ok(l, sk, alpha)) {
                        matched = 1;
                        break;
                    }
                    if (!free_at)
                        free_at = sk_at;
                }
            if (!matched) {
                if (free_at) /* an unused list with another key: recorded over */
                    sk_at = free_at;
                else if (n > p4_skin_instances) /* every list drawn this frame: misses twice, as before */
                    sk_at = &e->list;
                l = *sk_at; /* else the empty slot after the last list: a new instance list */
            }
        }
        if (l && l->last == cache_frame) {
            sk_misses[1]++; /* a second character with this geometry this frame: its list holds the first one's bones */
            KC(kc_sktwice++);
        } else if (l && sk_ok(l, sk, alpha) &&
                   !((p4_list_check || (p4_skin_tex_check && sk_tex_saved(l))) && (int)(l->retry - cache_frame) <= 0)) {
            sk_tex_kept += sk_tex_saved(l);
            unsigned *buf = l->buf[cache_frame % 3];
            p4s2 = P4_SUB_BEGIN(); /* b829: 0x10b bone words and their write-back */
            for (int i = 0; i < l->nbones; i++)
                skin_bone_words(e, l->bone[i][1], buf + l->bone[i][0]);
            KC_WB(buf + l->wb_from, (l->words - l->wb_from) * 4); /* only the blocks when l->blocks */
            P4_SUB_END(p4s2, 0x10b);
            l->last = cache_frame;
            p4s2 = P4_SUB_BEGIN(); /* b858: 0x115 frame, camera and model matrix before the CALL */
            begin_frame();
            gu_mesh_begin();
            set_camera();
            if (space)
                set_matrix(GU_MODEL, space);
            else {
                ScePspFMatrix4 identity;
                gumLoadIdentity(&identity);
                sceGuSetMatrix(GU_MODEL, &identity);
            }
            if (env_ge)
                skin_env_matrix(env_frame, space), sk_env_hits++;
            P4_SUB_END(p4s2, 0x115);
            sk_call(l, buf, lit);
            sl_forget();
            replay.valid = 0;
            sk_hits++;
            sk_inst_hits += sk_at != &e->list;
            sk_bone_blocks += l->nbones, sk_bone_unique += l->unique;
            bones_sent += l->nbones;
            mesh_draw_calls += l->draws;
            draws_since_stall += l->draws;
            if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth) {
                p4s2 = P4_SUB_BEGIN(); /* b858: 0x116 stall flush */
                stall_flush();
                P4_SUB_END(p4s2, 0x116);
            }
            P4_SUB_END(p4sk, 0x106); /* b827: 0x106 a recorded skin list replayed */
            prof_end(PROF_SDRAW);
            skin_ge_draws++;
            skin_ge_batches += e->batches;
            return 1;
        } else if (!l || (int)(l->retry - cache_frame) <= 0) {
            sk_misses[0] += l != 0;
#ifdef P4_HW_PROFILE
            if (p4_key_census) {
                if (!l)
                    kc_sknew++;
                else if (l->camera != current_camera)
                    kc_skcam++;
                else {
                    for (int q = 0; q < 6; q++)
                        kc_skkey[q] += l->key[q] != sk[q];
                    kc_skkey[3] += !sk_tex_ok(l); /* b861 p4_skin_tex: the list's own rasters changed */
                    if (l->key[0] != sk[0] || l->key[1] != sk[1])
                        kc_diff(1, &l->kc, g, sk[4], 0);
                }
                kc_take(&kc_pending, g, sk[4], 0);
            }
#endif
            begin_frame();
            gu_mesh_begin();
            set_camera();
            SceneLight now = lit ? scene_lights() : (SceneLight){0};
            live_dirs(&now, hash_words(2166136261u, &now, sizeof now)); /* outside the list */
            if (env_ge)
                skin_env_matrix(env_frame, space);
            sl_forget();
            replay.valid = 0;
            if (!sk_bone_at) {
                sk_bone_at = malloc(SK_BONES * sizeof *sk_bone_at);
                sk_bone_of = malloc(SK_BONES);
                if (!sk_bone_of) /* the record loop tests sk_bone_at alone */
                    free(sk_bone_at), sk_bone_at = 0;
            }
            if ((p4_list_check || p4_skin_tex_check) && l && sk_ok(l, sk, alpha)) {
                sk_uv(l, l->buf[cache_frame % 3]); /* as a replay does */
                sk_ref = l->buf[cache_frame % 3], sk_ref_words = l->words, sk_ref_tex = sk_tex_saved(l);
#ifdef P4_HW_PROFILE
                if (p4_key_census && p4_skin_tex_check) { /* b862: what changed since l was recorded, for a check that differs */
                    KcSnap now;
                    kc_take(&now, g, sk[4], 0);
                    p4_log("skin check ref: parts meshes %d alpha %d rgb %d tex %d amb %d state %d->%d\n",
                           now.m[0] != l->kc.m[0], now.m[1] != l->kc.m[1], now.m[2] != l->kc.m[2], now.m[3] != l->kc.m[3],
                           now.m[4] != l->kc.m[4], l->kc.st, now.st);
                }
#endif
            }
            sk_rec_before = sk_records;
            sk_rec = 1, sk_recording = 1, sk_nbones = 0;
            sl_ntex = 0; /* b861: the rasters this record binds (bind_raster) */
            sk_arec = sk[5] >> 3 & 1, sk_anm = g->mesh->numMeshes; /* b865: every alpha keeps the passes until a batch narrows it */
            if (sk_arec && sk_anm <= SK_AMESH)
                for (int m = 0; m < sk_anm; m++)
                    sk_arange[m][0] = 0, sk_arange[m][1] = 255;
            mesh_model_begin = mesh_model_mark = 0;
            gu_object_stack_depth++;
            sk_from = gu_list->current;
            if (l)
                l->retry = cache_frame + 8; /* a key that changes every frame records at most every 8th */
        } else {
            sk_misses[2]++;
            KC(kc_skretry++);
        }
    }
    begin_frame();
    SceneLight light = mesh_state(space, lit);
    MeshHeader *header = g->mesh;
    Mesh *mesh = (Mesh *)((char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int slot_bone[SKIN_PALETTE]; /* bones[] index in each GE bone slot; bones[] is this character's */
    for (int k = 0; k < SKIN_PALETTE; k++)
        slot_bone[k] = -1;
    unsigned sent_before = bones_sent;
    for (int b = 0; b < e->batches; b++) {
        SkinBatch *batch = &e->batch[b];
        const Material *material = mesh[batch->mesh].material;
        int cpu = 0;
        for (int k = 0; k < batch->bones && any_out; k++)
            cpu |= bone_out[batch->palette[k]];
        if (cpu) { /* b565: every palette bone parked: each vertex is beyond 1e7 (or NaN) and the CPU path would drop every
                      triangle - nothing to skin (b529: whole hidden party members, 73-161 bones, through the CPU every frame) */
            int parked = 0, all = 1;
            for (int k = 0; k < batch->bones; k++)
                parked |= bone_parked[batch->palette[k]], all &= bone_parked[batch->palette[k]];
            if (all) {
                skin_batch_hidden++;
                continue;
            }
            if (parked)
                skin_batch_parked++;
            else
                skin_batch_guard++;
        }
        if (cpu && !batch->v) { /* b398: the original was freed (p4_skin_drop_original): no CPU path for this batch */
            skin_cpu_dropped++;
            continue;
        }
        prof_begin(PROF_SMAT);
        for (int k = 0; k < batch->bones && !cpu; k++) {
            const Matrix *bm = &bones[batch->palette[k]];
            if (p4_bone_direct && slot_bone[k] == batch->palette[k])
                continue;
            Matrix folded;
            if (e->packed) { /* p = centre + s q / 32768 (skin_layout): rotation x s, translation + rotation . centre */
                const float *c = e->pack, s = e->pack[3];
                folded = *bm;
                folded.right = (V3){ bm->right.x * s, bm->right.y * s, bm->right.z * s };
                folded.up = (V3){ bm->up.x * s, bm->up.y * s, bm->up.z * s };
                folded.at = (V3){ bm->at.x * s, bm->at.y * s, bm->at.z * s };
                folded.pos = (V3){ bm->pos.x + c[0] * bm->right.x + c[1] * bm->up.x + c[2] * bm->at.x,
                                   bm->pos.y + c[0] * bm->right.y + c[1] * bm->up.y + c[2] * bm->at.y,
                                   bm->pos.z + c[0] * bm->right.z + c[1] * bm->up.z + c[2] * bm->at.z };
                bm = &folded;
            }
            if (p4_bone_direct) {
                /* BONE_MATRIX_NUMBER then 12 x BONE_MATRIX_DATA (float >> 8), as sceGuBoneMatrix sends them; b123
                   Heaven: sceGuBoneMatrix cost ~1450 cycles a matrix, 1.78 Mcycles a frame. A slot that already holds
                   this bone (same character, earlier batch) keeps it. */
                slot_bone[k] = batch->palette[k];
                const AliasWord *f = (const AliasWord *)bm;
                unsigned *c = gu_list->current;
                if (sk_recording && sk_nbones < SK_BONES && sk_bone_at)
                    sk_bone_at[sk_nbones] = c, sk_bone_of[sk_nbones] = batch->palette[k];
                sk_nbones++;
                c[0] = 42u << 24 | (unsigned)(k * 12);
                for (int row = 0; row < 4; row++)
                    for (int col = 0; col < 3; col++)
                        c[1 + row * 3 + col] = 43u << 24 | f[row * 4 + col] >> 8;
                gu_list->current = c + 13;
                bones_sent++;
                continue;
            }
            ScePspFMatrix4 out = {
                { bm->right.x, bm->right.y, bm->right.z, 0 }, { bm->up.x, bm->up.y, bm->up.z, 0 },
                { bm->at.x, bm->at.y, bm->at.z, 0 }, { bm->pos.x, bm->pos.y, bm->pos.z, 1 },
            };
            sceGuBoneMatrix(k, &out);
            bones_sent++;
        }
        prof_end(PROF_SMAT);
        /* lighting is on for every batch: the lit alpha is the vertex alpha x the material's (bind_ge_light's ambient).
           Bounded like a mesh's, draw_tested skips the second TEST_1 pass when every pixel passes (b128 Heaven: all
           153 batches a frame drew twice). */
        int bounds[2];
        if (p4_skin_alpha && batch->alpha[1] >= batch->alpha[0]) {
            unsigned ma = modulate ? material->colour >> 24 : 255;
            bounds[0] = batch->alpha[0] * ma / 255;
            bounds[1] = (batch->alpha[1] * ma + 254) / 255;
            draw_alpha_known = 1;
            draw_skin_alpha = bounds;
        } else {
            draw_alpha_known = 0; /* the batch's colours are not scanned */
        }
        if (census3d_skip(material, batch->vtype, batch->indices, modulate)) {
            draw_skin_alpha = 0; /* b309: a skipped batch's alpha must not reach the next draw (MeMeNT0xMoRii's fork) */
            continue;
        }
        prof_begin(PROF_SBIND);
        unsigned key[2];
        if (ge_work_on && !cpu)
            work_batches++, work_wreal += batch->wreal, work_wslotv += batch->grp ? batch->wslotv : batch->bones * batch->vertices, work_rigid += batch->rigid, work_tris += batch->indices / 3;
        /* b398: no original, no env pass; b635 p4_matfx_env_grp: from the groups */
        const unsigned char *env_entry = env_ge && !cpu && (batch->v || (batch->grp && skin_env_grp_on())) ? matfx_env_entry(material) : 0;
        GeCall *slot = 0, *call = !cpu && !env_entry && !sk_recording && skin_call_key(batch, material, modulate, &light, key) ? call_find(batch->call, key, &slot) : 0;
        if (call && call_replay(call, 0)) {
            prof_end(PROF_SBIND);
            draw_skin_alpha = 0;
            continue;
        }
        if (call) /* found but overwritten or no room to refresh: record it again */
            slot = call;
        else if (slot)
            call_misses[0]++;
        const unsigned *from = gu_list->current;
        flat_hold = slot != 0; /* b419 */
        void **texture = material->texture;
        bind_mask(material->colour >> 24);
        bind_raster(texture ? *texture : 0, GU_REPEAT);
        if (sk_recording && sk_arec && sk_anm <= SK_AMESH) /* b865: after bind_raster, whose texture bounds draw_tested uses */
            sk_alpha_note(batch, modulate ? material->colour >> 24 : 255);
        if (!cpu)
            bind_ge_light(material, modulate, &light);
        const Matrix *uvm = matfx_uv_matrix(material);
        if (uvm && !matfx_uv_is_rot(uvm)) {
            float uvs[4];
            if (e->packed && !cpu) {
                uvs[0] = batch->uvs[0] * uvm->right.x;
                uvs[1] = batch->uvs[1] * uvm->up.y;
                uvs[2] = batch->uvs[2] * uvm->right.x + uvm->pos.x;
                uvs[3] = batch->uvs[3] * uvm->up.y + uvm->pos.y;
            } else {
                uvs[0] = uvm->right.x; uvs[1] = uvm->up.y;
                uvs[2] = uvm->pos.x;   uvs[3] = uvm->pos.y;
            }
            if (sk_recording)
                sl_uv_mark(material, e->packed ? batch->uvs : 0, uvs);
            else
                bind_texscale(uvs);
        } else {
            bind_texscale(e->packed && !cpu ? batch->uvs : 0); /* the CPU path draws float UVs */
        }
        prof_end(PROF_SBIND);
        prof_begin(PROF_STEST);
        if (cpu)
            skin_batch_cpu(batch, e->lit, e->nrm, e->packed ? e->pack : 0, material, modulate, &light, space, near);
        else if (batch->grp) { /* b390: one PRIM a weight group, the same bone matrices */
            int nocol = batch->grp[0].nocol;
            if (nocol) /* b391/b395: the batch's one dropped vertex colour as the ambient material (AMC, AMA) */
                ge_word(0x55, batch->grp[0].colour), ge_word(0x58, batch->grp[0].colour >> 24);
            for (int i = 0; i < batch->ngroups; i++)
                draw_tested(batch->grp[i].prim, batch->grp[i].vtype, batch->grp[i].count, batch->grp[i].idx, batch->grp[i].v);
            if (nocol)
                ge_word(0x55, 0xffffff), ge_word(0x58, 255); /* as bind_ge_light leaves them */
        }
        else if (batch->strip)
            draw_tested(GU_TRIANGLE_STRIP, batch->vtype, batch->strip_count, batch->strip, batch->v);
        else
            draw_tested(GU_TRIANGLES, batch->vtype, batch->indices, batch->idx, batch->v);
        if (env_entry) {
            skin_env_ge(env_entry, material, modulate, space, batch, lit);
            mesh_render_state(); /* blend, alpha test, depth, texture scale for the next batch */
        }
        if (slot)
            call_record(slot, key, from, 0);
        flat_hold = 0;
        prof_end(PROF_STEST);
        draw_skin_alpha = 0;
    }
    bind_texscale(0); /* draws outside mesh mode take (1, 1, 0, 0) for granted */
    st_enable(GU_LIGHTING, 0);
    if (sk_rec) {
        gu_object_stack_depth--;
        sk_recording = 0;
        sk_keep(e, sk_at, sk_from, gu_list->current, sk, alpha);
        sl_inline(); /* the light words in this frame's drawing */
        const SkinList *nl = *sk_at;
        if (sk_ref && sk_records != sk_rec_before && nl) /* the old copy is buried, still readable */
            lt_strict_tex = sk_ref_tex,
            nl->words == sk_ref_words ? lt_compare(sk_ref_tex ? "skin tex" : "skin", nl->buf[0], sk_ref, nl->words, 0x2B)
                                      : (void)p4_log("list check skin: %d words, kept %d\n", nl->words, sk_ref_words);
        lt_strict_tex = 0;
        if (draws_since_stall >= (unsigned)p4_draw_batch && !gu_object_stack_depth)
            stall_flush();
    }
    P4_SUB_END(p4sk, 0x105);
    prof_end(PROF_SDRAW);
    if (p4_batch_stats) /* the shadow pass: sheared (b186/b192) or the battle shadow's ATEST */
        batch_stats_add(e, shadow_shear_m || (sky_state[3] & 0xfffff) == 0x7f06b, bones_sent - sent_before);
    skin_ge_draws++;
    skin_ge_batches += e->batches;
    return 1;
}

float __sqrt(float x)
{
    float root;
    __asm__ volatile("sqrt.s %0, %1" : "=f"(root) : "f"(x));
    return root;
}

