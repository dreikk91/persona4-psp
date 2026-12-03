/* b197: per-bone volumes fitted to influenced bind vertices; one union per clump,
 * then one depth-tested planar quad. Never borrows the scene's stencil/depth as scratch.
 * Capsule endpoints come from the current body pose; no full-model vertex skinning. */
typedef struct { V3 a, b; float radius, score; } ShadowCapsule;
typedef struct { unsigned colour; float x, y, z; } CapsuleMaskVertex;
typedef struct { float x, y, z; } CapsuleMaskVertex12; /* p4_capsule_vfmt 1 */
typedef struct { float u, v; unsigned colour; float x, y, z; } CapsuleQuadVertex;

/* b546 p4_capsule_stats (diagnostic): where a character shadow's time goes (system clock, us per 256 frames): the whole
   sheared pass (shear set .. shear off: mdlDrawVisibleAtomics with RenderWare's walk, our atomic entry, the capsule
   work, the render), the capsule work per atomic (rig lookup, bone transforms, append), the rig lookups alone, and the
   render (mask texture + projected quad, CPU side: state, clear, fans, quad). The pass minus the capsule work minus the
   render is RenderWare's walk and our atomic entry. Counts: atomics reaching capsule_shadow, rig rebuilds. */
int p4_capsule_stats = 0;
extern int p4_capsule_rigid_cache; /* below, with the rigid bounds */
/* b547 p4_capsule_batch: a character's capsule fans in one vertex block and one VTYPE/VADDR, then a PRIM fan word per
   capsule (the GE's vertex pointer runs on from one PRIM to the next): the same fans, triangles, order, blending,
   stencil and depth as b546; no degenerate joins (each fan is its own PRIM). 0: a sceGuGetMemory and a
   sceGuDrawArray per capsule (b546). */
int p4_capsule_batch = 1;
/* b548 p4_capsule_vfmt 1: mask fan vertices without a colour (12 bytes: float x y z) in one block; the GE takes the
   colour from AMC, set to white (the renderer's resting value), so the mask's RGB stays white and its alpha comes from
   the stencil REPLACE as before: the same mask. 0: 8888 colour + float xyz (16 bytes, b546/b547).
   Measured and removed (b549-b551, docs/draw_state.md): s16 positions in 3D mode (6 bytes a vertex) and prepared fans
   drawn by GE morphing (8 list words a capsule): no gain over 1 on the PSP; the fill's cost is the per-vertex arc test,
   not the bytes or stores. */
int p4_capsule_vfmt = 1;
/* b566 p4_capsule_arc 1: which of a fan's 16 rim vertices sit on end b (the half circle facing e = b - a) is found once
   per capsule instead of by a dot product and an FPU compare-and-branch per vertex (b550: that test is the fill's
   cost; the compiled loop is a dependent mul/add/compare chain into bc1t, 16 times a capsule). The direction j* nearest
   e comes from 4 compares in its quadrant; j*+-3 are within 78.75 deg (b), j*+-5..8 beyond 101.25 deg (a), and only
   j*+-4 keep the original test, so every decision is the original's (p4_capsule_arc_check 1 compares all 16). The rim
   is then written without a branch. 0: the per-vertex test (b548). */
int p4_capsule_arc = 1; /* b566; PSP b569 tank battle, 3 rounds: off +0.22 ms a frame (docs/psp_ab_b566_b571.md) */
#ifdef P4_HW_PROFILE
int p4_capsule_arc_check = 0;
#else
enum { p4_capsule_arc_check = 0 };
#endif
static unsigned capsule_arc_checks, capsule_arc_diffs;
int p4_capsule_vfpu = 1; /* b567, see capsule_piece_vfpu; PSP b569 tank battle: off +0.31 ms a frame */
#ifdef P4_HW_PROFILE
int p4_capsule_vfpu_check = 0;
#else
enum { p4_capsule_vfpu_check = 0 };
#endif
static unsigned capsule_vfpu_pieces, capsule_vfpu_unaligned, capsule_vfpu_checks;
static float capsule_vfpu_max_diff, capsule_vfpu_max_rdiff;
static unsigned sm_built, sm_failed, sm_groups_drawn, sm_tris, sm_bytes; /* b567 shadow meshes */
static unsigned capsule_arc_mask(float ex, float ez, const float circle[16][2])
{
    float ax = fabsf(ex), az = fabsf(ez); /* direction k (0..4) of 22.5 deg steps from the x axis, within the quadrant */
    int k = az <= ax * 0.19891237f ? 0 : az <= ax * 0.66817864f ? 1 : az <= ax * 1.4966058f ? 2 : az <= ax * 5.0273395f ? 3 : 4;
    int js = ex >= 0 ? (ez >= 0 ? k : (16 - k) & 15) : (ez >= 0 ? 8 - k : 8 + k);
    unsigned mask = 0;
    for (int d = -3; d <= 3; d++)
        mask |= 1u << ((js + d) & 15);
    for (int d = -4; d <= 4; d += 8) { /* the two boundary directions: the original test, as written */
        int j = (js + d) & 15;
        if (circle[j][0] * ex + circle[j][1] * ez >= 0)
            mask |= 1u << j;
    }
    return mask;
}
/* b562 p4_shadow_silhouette 1: a skinned atomic's shadow is its own model, skinned and flattened by the GE into the
   same 128x128 mask (as Crisis Core draws its projected shadows from the model's GE geometry): during the sheared pass
   each skinned atomic writes a small block into the frame list (its model matrix, its bone palette as BONE words, then
   per weight group only VTYPE / BASE / VADDR / IADDR / PRIM: no texture, material, lighting, colour or MatFX words);
   at the pass's end the mask is bound as before, a view matrix maps world x z onto it (projection identity) and each
   block is CALLed. Vertex data: the body's prepared GE batches (skin_geometry), found without building. The mask's
   bounds come from the bones' spheres (pose position, the geometry's bone radius). Rigid pieces keep their capsules
   in the same mask. The projection onto the floor, its alpha and the untouched scene stencil/depth are as before.
   0: capsules for skinned atomics too (b546-b561). */
int p4_shadow_silhouette = 0; /* 2 (diagnostic): blocks built, not drawn (the CPU side alone) */
/* 2026-11-30 p4_capsule_atest 1 (experiment, after Dissidia's colour-tested shadow composite): alpha test GREATER 0 on
   the projected mask quad, so the empty part of the mask is not blended. Same picture: alpha 0 blends to the frame
   unchanged. PSP b569 tank battle, 3 rounds: +0.03 ms (no gain); kept off. */
int p4_capsule_atest = 0;
/* 2026-11-30 p4_capsule_ellipse 1 (experiment, after Dissidia 012's 7 ellipsoids a character): each piece in the mask
   as one prebuilt s16 unit disc (18-vertex fan, in .rodata) that the GE places with a model matrix: centre = the
   piece's middle, one axis along it (half length + radius), the other its radius; the view maps world x z onto the
   mask as the silhouettes' does. CPU per piece: 13 matrix words + VADDR + PRIM, no rim vertices, no arc test. The
   shape is an ellipse, not a capsule: thinner towards the ends (look to be judged). Same mask, alpha, projection.
   Not Dissidia's stencil volume (our scene stencil is the PS2's). 0: the fans of b548/b566.
   PSP b569 tank battle: -0.66 ms a frame, pass 4.5 -> 3.8 ms; off until the look is approved. */
int p4_capsule_ellipse = 0;
/* 2026-11-30 p4_capsule_max N (experiment; 0 = every piece): a skinned rig draws only its N most important pieces.
   Pieces are ranked once when the rig is fitted: footprint (length + 2 radius) x radius in bind space, x4 for pieces
   reaching the lowest 10% of the model (feet: the shadow's contact). Rigid attachments keep their one capsule each.
   Dissidia draws 7 a character; arms 7 / 12 / 16 in tools/psp_b569_ab.sh.
   PSP b569 tank battle: 7 -1.77, 12 -1.73, 16 -1.59 ms a frame (23 -> 24 FPS); off until the look is approved. */
int p4_capsule_max = 0;
int p4_capsule_show_mask = 0; /* b563 diagnostic: the last mask of the frame drawn at the screen's top left, 1:1 */
enum { SIL_MAX = 48 };
static unsigned *sil_block[SIL_MAX];
static int sil_count;
static float sil_x0, sil_z0, sil_x1, sil_z1;
static unsigned sil_atoms, sil_bone_words, sil_words, sil_fallbacks;
static unsigned cs_pass_us, cs_work_us, cs_rig_us, cs_render_us, cs_fill_us, cs_atomics, cs_rigs_built, cs_rigid_built, cs_pass_t0, cs_words, cs_vbytes;
static unsigned cs_now(void) { return p4_capsule_stats ? sceKernelGetSystemTimeLow() : 0; }
#ifdef P4_HW_PROFILE
/* b567: the shadow pass's walk (mdlDrawAtomicIfVisible, census C) per atomic: RpAtomicGetWorldBoundingSphere
   (func_003bfae0: the frame's LTM, lazy bone frames written) and RwCameraFrustumTestSphere. Linker wraps (psp_hw_debug's
   profiling list), timed only inside the sheared pass with p4_capsule_stats: what a prepared per-character walk could
   not drop without changing which atomics are culled. */
static unsigned cs_spheres, cs_sphere_us, cs_frustums, cs_frustum_us, cs_frustum_out;
void *__real_func_003bfae0(void *atomic);
void *__wrap_func_003bfae0(void *atomic)
{
    if (!p4_capsule_stats || !shadow_shear_m)
        return __real_func_003bfae0(atomic);
    unsigned t0 = sceKernelGetSystemTimeLow();
    void *r = __real_func_003bfae0(atomic);
    cs_sphere_us += sceKernelGetSystemTimeLow() - t0, cs_spheres++;
    return r;
}
int __real_RwCameraFrustumTestSphere(void *camera, void *sphere);
int __wrap_RwCameraFrustumTestSphere(void *camera, void *sphere)
{
    if (!p4_capsule_stats || !shadow_shear_m)
        return __real_RwCameraFrustumTestSphere(camera, sphere);
    unsigned t0 = sceKernelGetSystemTimeLow();
    int r = __real_RwCameraFrustumTestSphere(camera, sphere);
    cs_frustum_us += sceKernelGetSystemTimeLow() - t0, cs_frustums++, cs_frustum_out += !r;
    return r;
}
#endif
static void capsule_report(unsigned frames)
{
    p4_log("capsule shadow %d: draws %u segments %u fallback %u rigid %u per %u frames\n",
           p4_shadow_capsule, capsule_draws, capsule_segments, capsule_fallbacks, capsule_rigid, frames);
    capsule_draws = capsule_segments = capsule_fallbacks = capsule_rigid = 0;
    if (p4_shadow_silhouette)
        p4_log("shadow silhouette %d per %u frames: atomics %u fallbacks %u bones %u list words %u; meshes built %u failed %u (%u KB) groups drawn %u\n",
               p4_shadow_silhouette, frames, sil_atoms, sil_fallbacks, sil_bone_words, sil_words, sm_built, sm_failed, sm_bytes >> 10, sm_groups_drawn);
    sil_atoms = sil_fallbacks = sil_bone_words = sil_words = sm_groups_drawn = 0;
    if (p4_capsule_arc_check)
        p4_log("capsule arc check per %u frames: decisions %u differing %u\n", frames, capsule_arc_checks, capsule_arc_diffs);
    capsule_arc_checks = capsule_arc_diffs = 0;
    if (p4_capsule_vfpu)
        p4_log("capsule vfpu per %u frames: pieces %u unaligned %u; check %d: %u compared, max endpoint diff %d/1e6 radius diff %d/1e6\n",
               frames, capsule_vfpu_pieces, capsule_vfpu_unaligned, p4_capsule_vfpu_check, capsule_vfpu_checks,
               (int)(capsule_vfpu_max_diff * 1e6f), (int)(capsule_vfpu_max_rdiff * 1e6f));
    capsule_vfpu_pieces = capsule_vfpu_unaligned = capsule_vfpu_checks = 0, capsule_vfpu_max_diff = capsule_vfpu_max_rdiff = 0;
#ifdef P4_HW_PROFILE
    if (p4_capsule_stats) /* b567: RenderWare's walk in the shadow pass: world spheres and frustum tests */
        p4_log("capsule walk per %u frames: world spheres %u in %u us, frustum tests %u in %u us (%u out)\n", frames, cs_spheres,
               cs_sphere_us, cs_frustums, cs_frustum_us, cs_frustum_out);
    cs_spheres = cs_sphere_us = cs_frustums = cs_frustum_us = cs_frustum_out = 0;
#endif
    if (p4_capsule_stats) {
        p4_log("capsule stats per %u frames: us pass %u capsule work %u (rig lookups %u) render %u (fans %u)\n",
               frames, cs_pass_us, cs_work_us, cs_rig_us, cs_render_us, cs_fill_us);
        p4_log("capsule counts per %u frames: atomics %u rigs built %u rigid bounds built %u; batch %d vfmt %d arc %d rigid cache %d; list words %u vertex bytes %u\n",
               frames, cs_atomics, cs_rigs_built, cs_rigid_built, p4_capsule_batch, p4_capsule_vfmt, p4_capsule_arc, p4_capsule_rigid_cache, cs_words, cs_vbytes);
    }
    cs_rigid_built = 0;
    cs_pass_us = cs_work_us = cs_rig_us = cs_render_us = cs_fill_us = cs_atomics = cs_rigs_built = cs_words = cs_vbytes = 0;
}

static RttSlot *capsule_mask_slot(void)
{
    static Raster mask={.width=128,.height=128,.depth=32,.cType=TYPE_CAMERA_TEXTURE};
    return rtt_get(&mask);
}

/* Clip the textured receiver itself; a partly offscreen shadow must not vanish wholesale. */
static float capsule_plane(const CapsuleQuadVertex *v, Mat4 vp, int plane, float near)
{
    float c[4];
    for(int j=0;j<4;j++)c[j]=v->x*vp[0][j]+v->y*vp[1][j]+v->z*vp[2][j]+vp[3][j];
    switch(plane) {
    case 0:return c[3]-near;
    case 1:return GUARD*c[3]+c[0];
    case 2:return GUARD*c[3]-c[0];
    case 3:return GUARD*c[3]+c[1];
    default:return GUARD*c[3]-c[1];
    }
}

static int capsule_receiver(CapsuleQuadVertex out[16], const V3 corners[4], unsigned alpha)
{
    CapsuleQuadVertex a[16],b[16];int count=4;
    static const int order[4]={0,1,3,2};
    for(int i=0;i<4;i++) {
        int j=order[i];V3 p=corners[j];
        a[i]=(CapsuleQuadVertex){j&1?1:0,j&2?1:0,alpha<<24,p.x,p.y,p.z};
    }
    Mat4 vp;guard_matrix(vp,0);
    float near=*(float *)((char *)current_camera+CAMERA_NEAR)*1.01f;
    for(int plane=0;plane<5 && count;plane++) {
        int used=0;CapsuleQuadVertex prev=a[count-1];float d0=capsule_plane(&prev,vp,plane,near);
        for(int i=0;i<count;i++) {
            CapsuleQuadVertex next=a[i];float d1=capsule_plane(&next,vp,plane,near);
            if((d0>=0)!=(d1>=0)) {
                float t=d0/(d0-d1);
                if(used>=16)return 0;
                b[used++]=(CapsuleQuadVertex){prev.u+(next.u-prev.u)*t,prev.v+(next.v-prev.v)*t,alpha<<24,
                    prev.x+(next.x-prev.x)*t,prev.y+(next.y-prev.y)*t,prev.z+(next.z-prev.z)*t};
            }
            if(d1>=0) {if(used>=16)return 0;b[used++]=next;}
            prev=next;d0=d1;
        }
        count=used;memcpy(a,b,count*sizeof *a);
    }
    memcpy(out,a,count*sizeof *a);return count;
}

static int capsule_render(ShadowCapsule *cap, int count, float floor_y)
{
    float x0 = sil_count ? sil_x0 : 1e30f, z0 = sil_count ? sil_z0 : 1e30f, x1 = sil_count ? sil_x1 : -1e30f, z1 = sil_count ? sil_z1 : -1e30f;
    for (int i = 0; i < count; i++) {
        const V3 *p[2] = {&cap[i].a, &cap[i].b};
        for (int j = 0; j < 2; j++) {
            if (p[j]->x - cap[i].radius < x0) x0 = p[j]->x - cap[i].radius;
            if (p[j]->x + cap[i].radius > x1) x1 = p[j]->x + cap[i].radius;
            if (p[j]->z - cap[i].radius < z0) z0 = p[j]->z - cap[i].radius;
            if (p[j]->z + cap[i].radius > z1) z1 = p[j]->z + cap[i].radius;
        }
    }
    /* Leave a transparent border for bilinear filtering. */
    float padx = (x1 - x0) * .025f, padz = (z1 - z0) * .025f;
    x0 -= padx; x1 += padx; z0 -= padz; z1 += padz;
    float y = floor_y;
    V3 corners[4] = {{x0,y,z0},{x1,y,z0},{x0,y,z1},{x1,y,z1}};
    CapsuleQuadVertex receiver[16];
    int receiver_count=capsule_receiver(receiver,corners,capsule_alpha);
    if(receiver_count<3)return 1; /* entirely outside the view, not a failed proxy */
    RttSlot *slot = capsule_mask_slot();
    if (!slot) return 0;
    unsigned alpha = capsule_alpha;
    if (!alpha) return 1;
    begin_frame(); gu_dirty();
    const unsigned *list0 = gu_list->current;
    static const int states[] = {GU_DEPTH_TEST,GU_BLEND,GU_ALPHA_TEST,GU_STENCIL_TEST,GU_FOG,GU_CULL_FACE,GU_LIGHTING,GU_TEXTURE_2D};
    int was[8];
    for (int i = 0; i < 8; i++) {was[i]=sceGuGetStatus(states[i]);sceGuDisable(states[i]);}
    sceGuTexSync();
    rtt_bind_target(slot);
    sceGuPixelMask(0);
    sceGuDepthMask(GU_TRUE); /* mask rendering must never touch scene depth */
    clear_striped(GU_COLOR_BUFFER_BIT | GU_STENCIL_BUFFER_BIT, 0, 0);
    /* GE framebuffer alpha is stencil: explicitly stamp 255 for the opaque union. */
    sceGuEnable(GU_STENCIL_TEST);
    sceGuStencilFunc(GU_ALWAYS, 255, 255);
    sceGuStencilOp(GU_KEEP, GU_KEEP, GU_REPLACE);
    static const float circle[16][2] = {
        {1,0},{.923880f,.382683f},{.707107f,.707107f},{.382683f,.923880f},
        {0,1},{-.382683f,.923880f},{-.707107f,.707107f},{-.923880f,.382683f},
        {-1,0},{-.923880f,-.382683f},{-.707107f,-.707107f},{-.382683f,-.923880f},
        {0,-1},{.382683f,-.923880f},{.707107f,-.707107f},{.923880f,-.382683f}};
    float sx = slot->w / (x1-x0), sz = slot->h / (z1-z0);
    unsigned f0 = cs_now();
    if (sil_count) { /* b562: the silhouettes, skinned and flattened by the GE; world x z onto the mask */
        static const ScePspFMatrix4 identity4 = {{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}};
        float a = sx * 2 / slot->w, bz = sz * 2 / slot->h;
        ScePspFMatrix4 view = {{a,0,0,0},{0,0,0,0},{0,-bz,0,0},{-x0 * a - 1, 1 + z0 * bz, 0, 1}};
        sceGuSetMatrix(GU_PROJECTION, &identity4);
        sceGuSetMatrix(GU_VIEW, &view);
        unsigned *w = gu_list->current;
        *w++ = 0x55u << 24 | 0xffffff; /* AMC white (the mask's RGB; its alpha is the stencil) */
        for (int i = 0; i < sil_count && p4_shadow_silhouette != 2; i++) {
            w[0] = 0x10u << 24 | ((unsigned)sil_block[i] >> 8 & 0xf0000);
            w[1] = 0x0Au << 24 | ((unsigned)sil_block[i] & 0xffffff);
            w += 2;
        }
        gu_list->current = w;
    }
    if (!count) {
    } else if (p4_capsule_ellipse) { /* one prebuilt s16 disc placed by the GE per piece */
        static const short disc[18][3] __attribute__((aligned(16))) = {
            {0,0,0},{32767,0,0},{30273,0,12539},{23170,0,23170},{12539,0,30273},{0,0,32767},{-12539,0,30273},{-23170,0,23170},
            {-30273,0,12539},{-32767,0,0},{-30273,0,-12539},{-23170,0,-23170},{-12539,0,-30273},{0,0,-32767},{12539,0,-30273},
            {23170,0,-23170},{30273,0,-12539},{32767,0,0}};
        static const ScePspFMatrix4 identity4 = {{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}};
        float va = sx * 2 / slot->w, vb = sz * 2 / slot->h;
        ScePspFMatrix4 view = {{va,0,0,0},{0,0,0,0},{0,-vb,0,0},{-x0 * va - 1, 1 + z0 * vb, 0, 1}};
        sceGuSetMatrix(GU_PROJECTION, &identity4);
        sceGuSetMatrix(GU_VIEW, &view);
        unsigned *w = gu_list->current, d = (unsigned)disc;
        *w++ = 0x55u << 24 | 0xffffff; /* AMC white: the disc's colour */
        *w++ = 0x12u << 24 | (GU_VERTEX_16BIT | GU_TRANSFORM_3D);
        *w++ = 0x10u << 24 | (d >> 8 & 0xf0000);
        for (int i = 0; i < count; i++) {
            const ShadowCapsule *c = &cap[i];
            float ex = c->b.x - c->a.x, ez = c->b.z - c->a.z, len = sqrtf(ex * ex + ez * ez), ux = 1, uz = 0;
            if (len > 1e-6f)
                ux = ex / len, uz = ez / len;
            float h = len * .5f + c->radius, r = c->radius;
            union { float f; unsigned u; } m[12] = {{ux * h}, {0}, {uz * h}, {0}, {0}, {0}, {-uz * r}, {0}, {ux * r},
                                                   {(c->a.x + c->b.x) * .5f}, {0}, {(c->a.z + c->b.z) * .5f}};
            *w++ = 0x3Au << 24; /* model matrix from element 0 */
            for (int k = 0; k < 12; k++)
                *w++ = 0x3Bu << 24 | m[k].u >> 8;
            *w++ = 0x01u << 24 | (d & 0xffffff); /* VADDR: the PRIM before moved it on */
            *w++ = 0x04u << 24 | (GU_TRIANGLE_FAN << 16 | 18);
        }
        gu_list->current = w;
        cs_vbytes += count * 16 * 4;
    } else if (p4_capsule_vfmt) { /* b548: one block of 12-byte vertices, a PRIM a capsule, colour from AMC */
        CapsuleMaskVertex12 *all = sceGuGetMemory(count * 18 * sizeof *all);
        cs_vbytes += count * 18 * sizeof *all;
        for (int i = 0; i < count; i++) {
            const ShadowCapsule *c = &cap[i];
            CapsuleMaskVertex12 *v = all + i * 18;
            float ax = (c->a.x - x0) * sx, az = (c->a.z - z0) * sz, bx = (c->b.x - x0) * sx, bz = (c->b.z - z0) * sz;
            float rx = c->radius * sx, rz = c->radius * sz, ex = c->b.x - c->a.x, ez = c->b.z - c->a.z;
            v[0] = (CapsuleMaskVertex12){(ax + bx) * .5f, (az + bz) * .5f, 0};
            if (p4_capsule_arc) {
                unsigned mask = capsule_arc_mask(ex, ez, circle);
                const float end[2][2] = {{ax, az}, {bx, bz}};
                for (int j = 0; j < 16; j++) {
                    const float *p = end[mask >> j & 1];
                    v[j + 1] = (CapsuleMaskVertex12){p[0] + circle[j][0] * rx, p[1] + circle[j][1] * rz, 0};
                }
                if (p4_capsule_arc_check)
                    for (int j = 0; j < 16; j++) {
                        int at_b = circle[j][0] * ex + circle[j][1] * ez >= 0;
                        capsule_arc_checks++;
                        capsule_arc_diffs += at_b != (int)(mask >> j & 1) && (ax != bx || az != bz);
                    }
            } else
            for (int j = 0; j < 16; j++) {
                float dx = circle[j][0], dz = circle[j][1];
                int at_b = dx * ex + dz * ez >= 0;
                v[j + 1] = (CapsuleMaskVertex12){(at_b ? bx : ax) + dx * rx, (at_b ? bz : az) + dz * rz, 0};
            }
            v[17] = v[1];
        }
        unsigned *w = gu_list->current;
        *w++ = 0x55u << 24 | 0xffffff; /* AMC white: the fans' colour */
        w = draw_address(w, GU_TRIANGLE_FAN, GU_VERTEX_32BITF | GU_TRANSFORM_2D, 18, 0, all);
        for (int i = 1; i < count; i++)
            *w++ = 0x04u << 24 | (GU_TRIANGLE_FAN << 16 | 18);
        gu_list->current = w;
    } else {
    CapsuleMaskVertex *all = p4_capsule_batch ? sceGuGetMemory(count * 18 * sizeof *all) : 0;
    if (all)
        cs_vbytes += count * 18 * sizeof *all;
    for (int i = 0; i < count; i++) {
        ShadowCapsule *c = &cap[i];
        CapsuleMaskVertex *v = all ? all + i * 18 : sceGuGetMemory(18 * sizeof *v);
        if (!all)
            cs_vbytes += 18 * sizeof *v;
        v[0] = (CapsuleMaskVertex){0xffffffff,((c->a.x+c->b.x)*.5f-x0)*sx,((c->a.z+c->b.z)*.5f-z0)*sz,0};
        for (int j = 0; j < 16; j++) {
            float dx=circle[j][0], dz=circle[j][1];
            const V3 *p = dx*(c->b.x-c->a.x)+dz*(c->b.z-c->a.z)>=0 ? &c->b : &c->a;
            v[j+1]=(CapsuleMaskVertex){0xffffffff,(p->x+dx*c->radius-x0)*sx,(p->z+dz*c->radius-z0)*sz,0};
        }
        v[17]=v[1];
        if (!all)
            sceGuDrawArray(GU_TRIANGLE_FAN,GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_2D,18,0,v);
    }
    if (all) { /* one VTYPE/BASE/VADDR, then a PRIM a capsule */
        /* the block is in the cached list: the stall move after it writes it back with the PRIMs (sceGuGetMemory) */
        unsigned *w = draw_address(gu_list->current, GU_TRIANGLE_FAN, GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_2D, 18, 0, all);
        for (int i = 1; i < count; i++)
            *w++ = 0x04u << 24 | (GU_TRIANGLE_FAN << 16 | 18);
        gu_list->current = w;
    }
    }
    if (p4_capsule_stats) cs_fill_us += cs_now() - f0;
    rtt_bind_target(0); sceGuTexSync(); sceGuTexFlush();
    /* Project the mask back as world geometry: the scene depth still occludes it. */
    sceGuDisable(GU_STENCIL_TEST);
    set_camera();
    ScePspFMatrix4 identity={{1,0,0,0},{0,1,0,0},{0,0,1,0},{0,0,0,1}};
    sceGuSetMatrix(GU_MODEL,&identity);
    sceGuEnable(GU_TEXTURE_2D); sceGuEnable(GU_DEPTH_TEST); sceGuDepthFunc(GU_GEQUAL); sceGuDepthMask(GU_TRUE);
    sceGuEnable(GU_BLEND); sceGuBlendFunc(GU_ADD,GU_SRC_ALPHA,GU_ONE_MINUS_SRC_ALPHA,0,0);
    if (p4_capsule_atest) { /* empty mask texels (alpha 0) end before the blend's read of the frame */
        sceGuEnable(GU_ALPHA_TEST); sceGuAlphaFunc(GU_GREATER, 0, 0xff);
    }
    sceGuPixelMask(0xff000000); /* preserve the game's destination-alpha/stencil */
    sceGuTexMode(GU_PSM_8888,0,0,0);
    sceGuTexImage(0,slot->w,slot->h,slot->w,(void *)(0x04000000u+slot->offset));
    sceGuTexFunc(GU_TFX_MODULATE,GU_TCC_RGBA);sceGuTexFilter(GU_LINEAR,GU_LINEAR);sceGuTexWrap(GU_CLAMP,GU_CLAMP);
    sceGuTexScale(1,1);sceGuTexOffset(0,0);
    CapsuleQuadVertex *v=sceGuGetMemory(receiver_count*sizeof *v);
    memcpy(v,receiver,receiver_count*sizeof *v);
    sceGuDrawArray(GU_TRIANGLE_FAN,GU_TEXTURE_32BITF|GU_COLOR_8888|GU_VERTEX_32BITF|GU_TRANSFORM_3D,receiver_count,0,v);
    if (p4_capsule_show_mask) { /* b563: the mask itself, top left, opaque */
        sceGuDisable(GU_DEPTH_TEST); sceGuDisable(GU_BLEND); sceGuPixelMask(0);
        sceGuTexFunc(GU_TFX_REPLACE, GU_TCC_RGB); sceGuTexFilter(GU_NEAREST, GU_NEAREST);
        struct { short u, v, x, y, z; } *q = sceGuGetMemory(2 * 10);
        q[0].u = 0, q[0].v = 0, q[0].x = 0, q[0].y = 0, q[0].z = 0;
        q[1].u = slot->w, q[1].v = slot->h, q[1].x = slot->w, q[1].y = slot->h, q[1].z = 0;
        sceGuDrawArray(GU_SPRITES, GU_TEXTURE_16BIT | GU_VERTEX_16BIT | GU_TRANSFORM_2D, 2, 0, q);
        sceGuPixelMask(0xff000000);
    }
    sceGuDepthMask(render_state[RS_ZWRITE]?GU_FALSE:GU_TRUE);
    if (p4_capsule_atest)
        sceGuAlphaFunc(GU_GREATER, 8, 0xff); /* the resting value outside mesh mode (gu_mesh_end) */
    for(int i=0;i<8;i++) {if(was[i])sceGuEnable(states[i]);else sceGuDisable(states[i]);}
    gu_dirty();
    cs_words += gu_list->current - list0;
    draws_since_stall += count+1; stall_flush();
    capsule_draws++; capsule_segments+=count;
    return 1;
}

/* Stable volume proxies fitted to the geometry influenced by each bone. No controller links. */
enum { CAPSULE_GROUP_MAX = 512, CAPSULE_RIGS = 64 };
typedef struct { V3 a,b; float radius; unsigned short bone; } CapsulePiece;
typedef struct {
    const Geometry *geometry;
    const Skin *skin;
    const Matrix *bind;
    const V3 *verts;
    int nodes, vertices, count;
    unsigned serial, sample;
    CapsulePiece *piece;
} CapsuleRig;
static CapsuleRig *capsule_rigs;
static unsigned capsule_rig_next;
static ShadowCapsule *capsule_group;
static int capsule_group_count, capsule_group_on;
static float capsule_floor;

static void capsule_begin(void)
{
    cs_pass_t0 = cs_now();
    capsule_group_count = 0;
    sil_count = 0;
    capsule_floor = 1e30f;
    capsule_group_on = 0;
    if (!p4_shadow_capsule || rtt_target) return;
    if (!capsule_group) capsule_group = malloc(CAPSULE_GROUP_MAX * sizeof *capsule_group);
    if (capsule_group && capsule_mask_slot()) capsule_group_on = 1;
}

static int capsule_append(const ShadowCapsule *cap, int count, float floor)
{
    if (!capsule_group_on || capsule_group_count + count > CAPSULE_GROUP_MAX) return 0;
    memcpy(capsule_group + capsule_group_count, cap, count * sizeof *cap);
    capsule_group_count += count;
    if (floor < capsule_floor) capsule_floor = floor;
    return 1;
}

static void capsule_end(void)
{
    unsigned t0 = cs_now();
    if (capsule_group_on && (capsule_group_count || sil_count))
        capsule_render(capsule_group, capsule_group_count, capsule_floor + .05f);
    sil_count = 0;
    capsule_group_on = 0;
    if (p4_capsule_stats) {
        unsigned t1 = cs_now();
        cs_render_us += t1 - t0, cs_pass_us += t1 - cs_pass_t0;
    }
}

static CapsuleRig *capsule_rig(Geometry *g,const Skin *skin,const Hierarchy *h)
{
    int n=skin->numBones<h->numNodes?skin->numBones:h->numNodes;
    if(n<1 || n>MAX_BONES || !skin->skinToBone || !skin->indices)return 0;
    unsigned sample=hash_sample(2166136261u,g->morphTarget->verts,g->numVertices,sizeof(V3));
    if(!capsule_rigs)capsule_rigs=calloc(CAPSULE_RIGS,sizeof *capsule_rigs);
    if(!capsule_rigs)return 0;
    for(int i=0;i<CAPSULE_RIGS;i++) {
        CapsuleRig *r=&capsule_rigs[i];
        if(r->geometry==g && r->skin==skin && r->bind==skin->skinToBone && r->verts==g->morphTarget->verts &&
           r->vertices==g->numVertices && r->nodes==n && r->serial==g->mesh->serial && r->sample==sample)return r;
    }
    CapsuleRig *r=&capsule_rigs[capsule_rig_next++%CAPSULE_RIGS];
    free(r->piece);memset(r,0,sizeof *r);
    V3 lo[MAX_BONES],hi[MAX_BONES];unsigned count[MAX_BONES]={0};
    float low[MAX_BONES],ylo=1e30f,yhi=-1e30f; /* p4_capsule_max: each bone's lowest model-space vertex */
    for(int j=0;j<n;j++) {lo[j]=(V3){1e30f,1e30f,1e30f};hi[j]=(V3){-1e30f,-1e30f,-1e30f};low[j]=1e30f;}
    for(int i=0;i<g->numVertices;i++) {
        unsigned char bone[4];float weight[4];int k=vertex_bones(skin,n,i,bone,weight),main=0;
        for(int w=1;w<k;w++)if(weight[w]>weight[main])main=w;
        for(int w=0;w<k;w++) {
            /* Shared joints overlap rather than opening gaps where blended parts meet. */
            if(w!=main && weight[w]<.25f)continue;
            int j=bone[w];V3 v=transform(&g->morphTarget->verts[i],&skin->skinToBone[j]);
            float my=g->morphTarget->verts[i].y;
            if(my<low[j])low[j]=my;if(my<ylo)ylo=my;if(my>yhi)yhi=my;
            if(!(fabsf(v.x)<1e6f && fabsf(v.y)<1e6f && fabsf(v.z)<1e6f))continue;
            if(v.x<lo[j].x)lo[j].x=v.x;if(v.y<lo[j].y)lo[j].y=v.y;if(v.z<lo[j].z)lo[j].z=v.z;
            if(v.x>hi[j].x)hi[j].x=v.x;if(v.y>hi[j].y)hi[j].y=v.y;if(v.z>hi[j].z)hi[j].z=v.z;
            count[j]++;
        }
    }
    r->piece=calloc(n,sizeof *r->piece);
    if(!r->piece)return 0;
    cs_rigs_built++;
    for(int j=0;j<n;j++) {
        if(count[j]<2)continue;
        float half[3]={(hi[j].x-lo[j].x)*.5f,(hi[j].y-lo[j].y)*.5f,(hi[j].z-lo[j].z)*.5f};
        int axis=half[1]>half[0]?1:0;if(half[2]>half[axis])axis=2;
        float cross=0;for(int k=0;k<3;k++)if(k!=axis)cross+=half[k]*half[k];
        float radius=sqrtf(cross)*1.12f;
        if(radius<half[axis]*.05f)radius=half[axis]*.05f;
        if(!(radius>1e-5f))continue;
        V3 a={(hi[j].x+lo[j].x)*.5f,(hi[j].y+lo[j].y)*.5f,(hi[j].z+lo[j].z)*.5f},b=a;
        float extent=half[axis]-radius;if(extent<0)extent=0;
        if(axis==0){a.x-=extent;b.x+=extent;}else if(axis==1){a.y-=extent;b.y+=extent;}else{a.z-=extent;b.z+=extent;}
        r->piece[r->count++]=(CapsulePiece){a,b,radius,j};
    }
    if(!r->count) {free(r->piece);r->piece=0;return 0;}
    { /* most important first (p4_capsule_max): footprint, x4 for the lowest 10% (feet); the union does not depend on order */
        float score[MAX_BONES],foot=ylo+(yhi-ylo)*.1f;
        for(int i=0;i<r->count;i++) {
            CapsulePiece *p=&r->piece[i];
            float dx=p->b.x-p->a.x,dy=p->b.y-p->a.y,dz=p->b.z-p->a.z;
            score[i]=(sqrtf(dx*dx+dy*dy+dz*dz)+2*p->radius)*p->radius*(low[p->bone]<=foot?4:1);
        }
        for(int i=1;i<r->count;i++) {
            CapsulePiece p=r->piece[i];float sc=score[i];int k=i;
            for(;k>0 && score[k-1]<sc;k--){r->piece[k]=r->piece[k-1];score[k]=score[k-1];}
            r->piece[k]=p;score[k]=sc;
        }
    }
    r->geometry=g;r->skin=skin;r->bind=skin->skinToBone;r->verts=g->morphTarget->verts;
    r->nodes=n;r->vertices=g->numVertices;r->serial=g->mesh->serial;r->sample=sample;
    p4_log("capsule volume g %p h %p vertices %d bones %d pieces %d\n",g,h,g->numVertices,n,r->count);
    return r;
}

/* b567 p4_capsule_vfpu 1: a piece's work in one VFPU block: M = pose x S (S: the shear, or model x shear for a
   local-space body, made once per atomic), both endpoints through M (vtfm4), and the scale (the longest of the pose's
   three rows: vdot, vmax, vsqrt). The scalar path takes each endpoint through pose, model and shear separately (up to
   6 transforms, 54 multiplies) and the scale through capsule_scale. matrix_sane becomes an integer test of the bits
   (|f| < 1e7: the same answers, NaN included, without an FPU compare and branch per element). The fused product
   rounds differently: p4_capsule_vfpu_check 1 runs both and reports the largest endpoint and radius difference.
   b548's "no gain" premultiplied only model x shear for local-space bodies; this is every piece's arithmetic.
   0: scalar (b566). Falls back to scalar when a matrix is not 16-byte aligned (counted). Switches at the file's top. */
static int matrix_sane_bits(const Matrix *m) /* matrix_sane by the bits: |f| < 1e7 (0x4B189680), NaN fails */
{
    const unsigned *u = (const unsigned *)m;
    unsigned bad = 0;
    for (int k = 0; k < 15; k++)
        if ((k & 3) != 3)
            bad |= (u[k] & 0x7fffffffu) >= 0x4B189680u;
    return !bad;
}
/* oa = a x pose x S, ob = b x pose x S, *scale = the longest pose row; pose and S 16-byte aligned */
static void capsule_piece_vfpu(const Matrix *pose, const Matrix *S, const V3 *a, const V3 *b, V3 *oa, V3 *ob, float *scale)
{
    __asm__ volatile(
        "lv.q    C400, 0(%[s])\n lv.q C410, 16(%[s])\n lv.q C420, 32(%[s])\n lv.q C430, 48(%[s])\n"
        "lv.q    C600, 0(%[p])\n lv.q C610, 16(%[p])\n lv.q C620, 32(%[p])\n lv.q C630, 48(%[p])\n"
        "vzero.s S603\n vzero.s S613\n vzero.s S623\n vone.s S633\n"
        "vtfm4.q C700, E400, C600\n vtfm4.q C710, E400, C610\n vtfm4.q C720, E400, C620\n vtfm4.q C730, E400, C630\n"
        "lv.s    S500, 0(%[a])\n lv.s S501, 4(%[a])\n lv.s S502, 8(%[a])\n vone.s S503\n"
        "lv.s    S520, 0(%[b])\n lv.s S521, 4(%[b])\n lv.s S522, 8(%[b])\n vone.s S523\n"
        "vtfm4.q C510, E700, C500\n vtfm4.q C530, E700, C520\n"
        "vdot.t  S100, C600, C600\n vdot.t S101, C610, C610\n vdot.t S102, C620, C620\n"
        "vmax.s  S103, S100, S101\n vmax.s S103, S103, S102\n vsqrt.s S103, S103\n"
        "sv.s    S510, 0(%[oa])\n sv.s S511, 4(%[oa])\n sv.s S512, 8(%[oa])\n"
        "sv.s    S530, 0(%[ob])\n sv.s S531, 4(%[ob])\n sv.s S532, 8(%[ob])\n"
        "sv.s    S103, 0(%[sc])\n"
        : : [p] "r"(pose), [s] "r"(S), [a] "r"(a), [b] "r"(b), [oa] "r"(oa), [ob] "r"(ob), [sc] "r"(scale) : "memory");
}
static void capsule_vfpu_compare(const V3 *a, const V3 *b, const V3 *ra, const V3 *rb, float r, float rr)
{
    capsule_vfpu_checks++;
    float d = fmaxf(fmaxf(fabsf(a->x - ra->x), fabsf(a->y - ra->y)), fabsf(a->z - ra->z));
    d = fmaxf(d, fmaxf(fmaxf(fabsf(b->x - rb->x), fabsf(b->y - rb->y)), fabsf(b->z - rb->z)));
    if (!(d <= capsule_vfpu_max_diff))
        capsule_vfpu_max_diff = d;
    float dr = fabsf(r - rr);
    if (!(dr <= capsule_vfpu_max_rdiff))
        capsule_vfpu_max_rdiff = dr;
}
static float capsule_scale(const Matrix *m)
{
    float a=m->right.x*m->right.x+m->right.y*m->right.y+m->right.z*m->right.z;
    float b=m->up.x*m->up.x+m->up.y*m->up.y+m->up.z*m->up.z;
    float c=m->at.x*m->at.x+m->at.y*m->at.y+m->at.z*m->at.z;
    return sqrtf(a>b?(a>c?a:c):(b>c?b:c));
}

/* b562: the body's prepared GE batches for g (no build: a shadow never makes an entry) */
static SkinGeometry *sil_find(const Geometry *g)
{
    SkinGeometry *best = 0;
    for (int i = 0; skin_cache && i < SKIN_GEOMETRIES; i++) {
        SkinGeometry *e = &skin_cache[i];
        if (e->g == g && e->verts == g->morphTarget->verts && e->vertices == g->numVertices && e->batches &&
            cache_frame - e->frame < 8 && (!best || e->frame > best->frame))
            best = e;
    }
    return best;
}
static unsigned *sil_words_of(unsigned *w, const Matrix *m) /* 12 words of a 4x3 matrix (float >> 8) */
{
    const AliasWord *f = (const AliasWord *)m;
    for (int row = 0; row < 4; row++)
        for (int col = 0; col < 3; col++)
            *w++ = f[row * 4 + col] >> 8;
    return w;
}
/* 1: the skinned atomic's silhouette block is written (drawn at the pass's end); 0: capsules instead */
static int sil_add(Geometry *g, const Skin *skin, const Hierarchy *h, const Matrix *model)
{
    if (sil_count == SIL_MAX || (h->flags & HIERARCHY_NO_MATRICES) || !h->matrices || !skin->skinToBone)
        return 0;
    SkinGeometry *e = sil_find(g);
    if (!e)
        return 0;
    int nb = skin_bones(skin, h);
    if (nb <= 0 || e->nradius < nb)
        return 0;
    int local = (h->flags & HIERARCHY_LOCAL_SPACE) != 0;
    const Matrix *space = local ? model : shadow_shear_m; /* as draw_skinned_ge: world bones under the shear */
    static unsigned char parked[MAX_BONES];
    float spread = 1 + fabsf(shadow_shear_m->up.x) + fabsf(shadow_shear_m->up.z); /* a sphere's sheared x z extent */
    float lx0 = 1e30f, lz0 = 1e30f, lx1 = -1e30f, lz1 = -1e30f;
    for (int i = 0; i < nb; i++) {
        parked[i] = !matrix_sane(&bones[i]);
        if (parked[i] || e->radius[i] <= 0)
            continue;
        const Matrix *pose = &h->matrices[i];
        V3 p = transform(&pose->pos, space);
        float r = e->radius[i] * capsule_scale(pose) * (local ? capsule_scale(model) : 1) * spread;
        if (p.x - r < lx0) lx0 = p.x - r;
        if (p.x + r > lx1) lx1 = p.x + r;
        if (p.z - r < lz0) lz0 = p.z - r;
        if (p.z + r > lz1) lz1 = p.z + r;
    }
    if (!(lx0 < lx1 && lz0 < lz1) || !(fabsf(lx0) < 1e6f && fabsf(lx1) < 1e6f && fabsf(lz0) < 1e6f && fabsf(lz1) < 1e6f))
        return 0;
    unsigned need = 14 + 1;
    for (int b = 0; b < e->batches; b++)
        need += e->batch[b].bones * 13 + 8 * (e->batch[b].grp ? e->batch[b].ngroups : 1);
    unsigned *block = sceGuGetMemory(need * 4), *w = block;
    *w++ = 0x3Au << 24; /* model matrix from element 0 */
    {
        unsigned *m0 = w;
        w = sil_words_of(w, space);
        for (unsigned *q = m0; q < w; q++)
            *q |= 0x3Bu << 24;
    }
    int slot_bone[8];
    for (int k = 0; k < 8; k++)
        slot_bone[k] = -1;
    for (int b = 0; b < e->batches; b++) {
        SkinBatch *batch = &e->batch[b];
        int skip = !(batch->grp || batch->strip || batch->idx) || batch->bones > 8;
        for (int k = 0; k < batch->bones && !skip; k++)
            skip |= batch->palette[k] >= nb || parked[batch->palette[k]];
        if (skip)
            continue;
        for (int k = 0; k < batch->bones; k++) {
            if (slot_bone[k] == batch->palette[k])
                continue;
            slot_bone[k] = batch->palette[k];
            const Matrix *bm = &bones[batch->palette[k]];
            Matrix folded;
            if (e->packed) { /* as draw_skinned_ge: p = centre + s q / 32768 folded into the bone */
                const float *c = e->pack, sc = e->pack[3];
                folded = *bm;
                folded.right = (V3){ bm->right.x * sc, bm->right.y * sc, bm->right.z * sc };
                folded.up = (V3){ bm->up.x * sc, bm->up.y * sc, bm->up.z * sc };
                folded.at = (V3){ bm->at.x * sc, bm->at.y * sc, bm->at.z * sc };
                folded.pos = (V3){ bm->pos.x + c[0] * bm->right.x + c[1] * bm->up.x + c[2] * bm->at.x,
                                   bm->pos.y + c[0] * bm->right.y + c[1] * bm->up.y + c[2] * bm->at.y,
                                   bm->pos.z + c[0] * bm->right.z + c[1] * bm->up.z + c[2] * bm->at.z };
                bm = &folded;
            }
            *w++ = 42u << 24 | (unsigned)(k * 12);
            unsigned *b0 = w;
            w = sil_words_of(w, bm);
            for (unsigned *q = b0; q < w; q++)
                *q |= 43u << 24;
            sil_bone_words += 13;
        }
        if (batch->grp)
            for (int i = 0; i < batch->ngroups; i++)
                w = draw_address(w, batch->grp[i].prim, batch->grp[i].vtype, batch->grp[i].count, batch->grp[i].idx, batch->grp[i].v);
        else if (batch->strip)
            w = draw_address(w, GU_TRIANGLE_STRIP, batch->vtype, batch->strip_count, batch->strip, batch->v);
        else
            w = draw_address(w, GU_TRIANGLES, batch->vtype, batch->indices, batch->idx, batch->v);
    }
    *w++ = 0x0Bu << 24; /* RET */
    sil_words += w - block;
    if (!sil_count)
        sil_x0 = lx0, sil_z0 = lz0, sil_x1 = lx1, sil_z1 = lz1;
    else {
        if (lx0 < sil_x0) sil_x0 = lx0;
        if (lz0 < sil_z0) sil_z0 = lz0;
        if (lx1 > sil_x1) sil_x1 = lx1;
        if (lz1 > sil_z1) sil_z1 = lz1;
    }
    sil_block[sil_count++] = block;
    sil_atoms++;
    return 1;
}

/* b567 p4_shadow_silhouette 3 (experiment): a shadow-only mesh per skinned geometry, built once (the data an offline
   pack step would store): one weight per vertex (its dominant bone), bones holding few vertices folded into their
   nearest kept ancestor (at most SM_BONES kept), triangles grouped by kept bone (a triangle spanning groups goes into
   each: the mask is a union, joints stay closed), positions in the bone's space as s16. Per frame a group costs one
   MODEL matrix (Q x pose x S) and a PRIM; the GE transforms s16 positions with no skinning (b563's silhouettes skinned
   the whole body with 8 weight slots a vertex). Rigid pieces keep their capsules. */
enum { SM_BONES = 24, SM_MESHES = 16 };
typedef struct { short bone, count; float q[4][4]; float c[3], r; short *v; } SmGroup;
typedef struct { const Geometry *g; const V3 *verts; int n, ngroups; unsigned frame, bytes; SmGroup grp[SM_BONES]; void *mem; } ShadowMesh;
static ShadowMesh *sm_table;
static int sm_tri_add(int *cnt, int k, int a, int b, int c, short *out, const V3 *bv, const SmGroup *gr) /* counts, or writes when out */
{
    if (out) {
        const int id[3] = {a, b, c};
        for (int t = 0; t < 3; t++) {
            const V3 *p = &bv[id[t]]; /* bone-space position, filled per group by the caller */
            float s[3] = {(p->x - gr->c[0]) / gr->q[0][0], (p->y - gr->c[1]) / gr->q[1][1], (p->z - gr->c[2]) / gr->q[2][2]};
            for (int x = 0; x < 3; x++) {
                float f = s[x] * 32767.0f;
                out[(cnt[k] * 3 + t) * 3 + x] = (short)(f > 32767.0f ? 32767 : f < -32767.0f ? -32767 : (int)(f < 0 ? f - 0.5f : f + 0.5f));
            }
        }
    }
    cnt[k]++;
    return 1;
}
static ShadowMesh *sm_get(Geometry *g, const Skin *skin, const Hierarchy *h)
{
    if (!sm_table && !(sm_table = calloc(SM_MESHES, sizeof *sm_table)))
        return 0;
    ShadowMesh *spare = 0;
    for (int i = 0; i < SM_MESHES; i++) {
        ShadowMesh *m = &sm_table[i];
        if (m->g == g && m->verts == g->morphTarget->verts && m->n == g->numVertices) {
            m->frame = cache_frame;
            return m->ngroups ? m : 0;
        }
        if (!spare || !m->g || (spare->g && m->frame < spare->frame))
            spare = m;
    }
    ShadowMesh *m = spare;
    free(m->mem);
    memset(m, 0, sizeof *m);
    m->g = g, m->verts = g->morphTarget->verts, m->n = g->numVertices, m->frame = cache_frame;
    int nb = skin->numBones < h->numNodes ? skin->numBones : h->numNodes, nv = g->numVertices;
    if (nb < 1 || nb > MAX_BONES || nv < 3 || !skin->skinToBone) {
        sm_failed++;
        return 0;
    }
    /* parents from the node flags, as p4_hanim_update walks them (1 pop, 2 push) */
    static short parent[MAX_BONES], kept[MAX_BONES];
    static unsigned short dom_count[MAX_BONES];
    {
        const unsigned *info = (const unsigned *)((const unsigned *)h)[4];
        int stack[64], depth = 0, cur = -1;
        for (int i = 0; i < nb; i++) {
            parent[i] = (short)cur;
            switch (info[i * 4 + 2] & 3) {
            case 0: cur = i; break;
            case 1: if (depth > 0) cur = stack[--depth]; break;
            case 2: if (depth < 64) stack[depth++] = cur; cur = i; break;
            default: break;
            }
        }
    }
    unsigned char *dom = malloc(nv);
    if (!dom) {
        sm_failed++;
        return 0;
    }
    memset(dom_count, 0, sizeof dom_count);
    for (int i = 0; i < nv; i++) {
        unsigned char bone[4];
        float weight[4];
        int k = vertex_bones(skin, nb, i, bone, weight), best = 0;
        for (int w = 1; w < k; w++)
            if (weight[w] > weight[best])
                best = w;
        dom[i] = k ? bone[best] : 0;
        dom_count[dom[i]]++;
    }
    /* keep the bones with the most vertices (at least 1 % of them), SM_BONES at most; the rest -> nearest kept ancestor */
    int nkept = 0, min_count = nv / 100 > 4 ? nv / 100 : 4;
    for (int i = 0; i < nb; i++)
        kept[i] = -1;
    for (int pass = 0; pass < SM_BONES; pass++) {
        int best = -1;
        for (int i = 0; i < nb; i++)
            if (kept[i] < 0 && dom_count[i] >= min_count && (best < 0 || dom_count[i] > dom_count[best]))
                best = i;
        if (best < 0)
            break;
        kept[best] = (short)nkept, m->grp[nkept].bone = (short)best, nkept++;
    }
    if (!nkept) {
        free(dom), sm_failed++;
        return 0;
    }
    for (int i = 0; i < nv; i++) { /* the vertex's group: its bone, else the nearest kept ancestor, else the largest */
        int b = dom[i];
        while (b >= 0 && kept[b] < 0)
            b = parent[b];
        dom[i] = (unsigned char)(b >= 0 ? kept[b] : 0);
    }
    /* triangles: count per group, then bounds per group in bone space, then write */
    int cnt[SM_BONES] = {0};
    MeshHeader *header = g->mesh;
    Mesh *mesh = (Mesh *)((char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    int strip = (header->flags & MESH_PRIM_MASK) == MESH_TRISTRIP;
    V3 *bv = malloc(nv * sizeof *bv); /* positions in the current group's bone space */
    if (!bv) {
        free(dom), sm_failed++;
        return 0;
    }
#define SM_EACH_TRI(BODY) \
    for (int mi = 0; mi < header->numMeshes; mi++) { \
        const unsigned short *ix = mesh[mi].indices; int ni = mesh[mi].numIndices; \
        for (int t = 0; strip ? t + 2 < ni : t + 2 < ni; t += strip ? 1 : 3) { \
            int a = ix[t], b = ix[t + 1], c = ix[t + 2]; \
            if (a == b || b == c || a == c || a >= nv || b >= nv || c >= nv) continue; \
            int ga = dom[a], gb = dom[b], gc = dom[c]; \
            BODY(ga) if (gb != ga) { BODY(gb) } if (gc != ga && gc != gb) { BODY(gc) } \
        } \
    }
#define SM_COUNT(k) sm_tri_add(cnt, k, a, b, c, 0, 0, 0);
    SM_EACH_TRI(SM_COUNT)
    unsigned total = 0;
    for (int k = 0; k < nkept; k++)
        total += cnt[k] * 9 * sizeof(short);
    short *mem = malloc(total ? total : 2);
    if (!mem) {
        free(bv), free(dom), sm_failed++;
        return 0;
    }
    m->mem = mem, m->bytes = total;
    short *at = mem;
    for (int k = 0; k < nkept; k++) {
        SmGroup *gr = &m->grp[k];
        const Matrix *stb = &skin->skinToBone[gr->bone];
        V3 lo = {1e30f, 1e30f, 1e30f}, hi = {-1e30f, -1e30f, -1e30f};
        for (int i = 0; i < nv; i++) {
            bv[i] = transform(&g->morphTarget->verts[i], stb);
            if (dom[i] == k) {
                const V3 *p = &bv[i];
                if (p->x < lo.x) lo.x = p->x; if (p->y < lo.y) lo.y = p->y; if (p->z < lo.z) lo.z = p->z;
                if (p->x > hi.x) hi.x = p->x; if (p->y > hi.y) hi.y = p->y; if (p->z > hi.z) hi.z = p->z;
            }
        }
        /* the group's triangles reach vertices of neighbouring groups: widen the box by them */
#define SM_BOX(kk) if ((kk) == k) { const int id3[3] = {a, b, c}; for (int q = 0; q < 3; q++) { const V3 *p = &bv[id3[q]]; \
            if (p->x < lo.x) lo.x = p->x; if (p->y < lo.y) lo.y = p->y; if (p->z < lo.z) lo.z = p->z; \
            if (p->x > hi.x) hi.x = p->x; if (p->y > hi.y) hi.y = p->y; if (p->z > hi.z) hi.z = p->z; } }
        SM_EACH_TRI(SM_BOX)
        float half[3] = {(hi.x - lo.x) * .5f + 1e-3f, (hi.y - lo.y) * .5f + 1e-3f, (hi.z - lo.z) * .5f + 1e-3f};
        gr->c[0] = (hi.x + lo.x) * .5f, gr->c[1] = (hi.y + lo.y) * .5f, gr->c[2] = (hi.z + lo.z) * .5f;
        gr->r = sqrtf(half[0] * half[0] + half[1] * half[1] + half[2] * half[2]);
        memset(gr->q, 0, sizeof gr->q); /* Q: s16 / 32768 -> bone space (scale, then the box centre) */
        gr->q[0][0] = half[0], gr->q[1][1] = half[1], gr->q[2][2] = half[2];
        gr->q[3][0] = gr->c[0], gr->q[3][1] = gr->c[1], gr->q[3][2] = gr->c[2], gr->q[3][3] = 1;
        gr->v = at;
        int written[SM_BONES] = {0};
#define SM_WRITE(kk) if ((kk) == k) sm_tri_add(written, k, a, b, c, at, bv, gr);
        SM_EACH_TRI(SM_WRITE)
        gr->count = (short)(written[k] * 3);
        at += written[k] * 9;
        sm_tris += written[k];
    }
#undef SM_EACH_TRI
#undef SM_COUNT
#undef SM_BOX
#undef SM_WRITE
    free(bv), free(dom);
    m->ngroups = nkept;
    sm_built++, sm_bytes += total;
    p4_log("shadow mesh g %p vertices %d bones %d kept %d triangles %u bytes %u\n", (void *)g, nv, nb, nkept, sm_tris, total);
    sm_tris = 0;
    return m;
}
/* 1: the mesh's block is written (drawn at the pass's end with the silhouettes); 0: capsules instead */
static int sm_add(Geometry *g, const Skin *skin, const Hierarchy *h, const Matrix *model)
{
    if (sil_count == SIL_MAX || (h->flags & HIERARCHY_NO_MATRICES) || !h->matrices)
        return 0;
    ShadowMesh *m = sm_get(g, skin, h);
    if (!m)
        return 0;
    int local = (h->flags & HIERARCHY_LOCAL_SPACE) != 0;
    static Matrix S __attribute__((aligned(16)));
    if (local)
        multiply(&S, model, shadow_shear_m);
    else
        S = *shadow_shear_m;
    float spread = 1 + fabsf(shadow_shear_m->up.x) + fabsf(shadow_shear_m->up.z);
    unsigned *block = sceGuGetMemory((m->ngroups * 20 + 2) * 4), *w = block;
    float lx0 = 1e30f, lz0 = 1e30f, lx1 = -1e30f, lz1 = -1e30f;
    int drawn = 0;
    for (int k = 0; k < m->ngroups; k++) {
        const SmGroup *gr = &m->grp[k];
        const Matrix *pose = &h->matrices[gr->bone];
        if (!matrix_sane_bits(pose) || !gr->count)
            continue;
        Matrix ps, qm;
        multiply(&ps, pose, &S);
        memcpy(&qm, gr->q, sizeof qm);
        Matrix full;
        multiply(&full, &qm, &ps);
        V3 c = {gr->c[0], gr->c[1], gr->c[2]};
        V3 p = transform(&c, &ps);
        float r = gr->r * capsule_scale(pose) * (local ? capsule_scale(model) : 1) * spread;
        if (!(fabsf(p.x) < 1e6f && fabsf(p.z) < 1e6f))
            continue;
        if (p.x - r < lx0) lx0 = p.x - r;
        if (p.x + r > lx1) lx1 = p.x + r;
        if (p.z - r < lz0) lz0 = p.z - r;
        if (p.z + r > lz1) lz1 = p.z + r;
        *w++ = 0x3Au << 24; /* MODEL matrix from element 0 */
        unsigned *m0 = w;
        w = sil_words_of(w, &full);
        for (unsigned *q = m0; q < w; q++)
            *q |= 0x3Bu << 24;
        w = draw_address(w, GU_TRIANGLES, GU_VERTEX_16BIT | GU_TRANSFORM_3D, gr->count, 0, gr->v);
        drawn++;
    }
    if (!drawn)
        return 0;
    *w++ = 0x0Bu << 24; /* RET */
    sil_words += w - block;
    sm_groups_drawn += drawn;
    if (!sil_count)
        sil_x0 = lx0, sil_z0 = lz0, sil_x1 = lx1, sil_z1 = lz1;
    else {
        if (lx0 < sil_x0) sil_x0 = lx0;
        if (lz0 < sil_z0) sil_z0 = lz0;
        if (lx1 > sil_x1) sil_x1 = lx1;
        if (lz1 > sil_z1) sil_z1 = lz1;
    }
    sil_block[sil_count++] = block;
    sil_atoms++;
    return 1;
}

static int capsule_shadow_body(void *atomic,Geometry *g,char *frame,const Hierarchy *h)
{
    if(!capsule_group_on || !h->matrices || (h->flags&HIERARCHY_NO_MATRICES))return 0;
    const Skin *skin=SKIN_OF_GEOMETRY(g);
    if(p4_shadow_silhouette) { /* b562; 3: the shadow mesh (b567) */
        const Matrix *model=p4r_003e9700(frame);
        static Matrix sheared __attribute__((aligned(16)));
        multiply(&sheared,model,shadow_shear_m);
        if(p4_shadow_silhouette==3 ? sm_add(g,skin,h,model) : sil_add(g,skin,h,&sheared)) {
            float fl=model->pos.y*.01f;
            if(fl<capsule_floor)capsule_floor=fl;
            return 1;
        }
        sil_fallbacks++;
    }
    unsigned r0=cs_now();CapsuleRig *r=capsule_rig(g,skin,h);
    if(p4_capsule_stats)cs_rig_us+=cs_now()-r0;
    if(!r)return 0;
    const Matrix *model=p4r_003e9700(frame);
    float local_scale=h->flags&HIERARCHY_LOCAL_SPACE?capsule_scale(model):1;
    int pieces=p4_capsule_max>0 && p4_capsule_max<r->count?p4_capsule_max:r->count;

    ShadowCapsule cap[MAX_BONES];int count=0;
    if(p4_capsule_vfpu && !(((unsigned)h->matrices | (unsigned)model | (unsigned)shadow_shear_m) & 15)) { /* b567 */
        static Matrix S __attribute__((aligned(16)));
        int local=(h->flags&HIERARCHY_LOCAL_SPACE)!=0;
        if(local)multiply_vfpu(&S,model,shadow_shear_m);else S=*shadow_shear_m;
        for(int i=0;i<pieces;i++) {
            CapsulePiece *p=&r->piece[i];const Matrix *pose=&h->matrices[p->bone];
            if(!matrix_sane_bits(pose))continue;
            ShadowCapsule *c=&cap[count++];float scale;
            capsule_piece_vfpu(pose,&S,&p->a,&p->b,&c->a,&c->b,&scale);
            c->radius=p->radius*scale*local_scale;c->score=0;
            if(p4_capsule_vfpu_check) {
                V3 a=transform(&p->a,pose),b=transform(&p->b,pose);
                if(local){a=transform(&a,model);b=transform(&b,model);}
                a=transform(&a,shadow_shear_m);b=transform(&b,shadow_shear_m);
                capsule_vfpu_compare(&c->a,&c->b,&a,&b,c->radius,p->radius*capsule_scale(pose)*local_scale);
            }
        }
        capsule_vfpu_pieces+=count;
        return !count || capsule_append(cap,count,model->pos.y*.01f);
    }
    capsule_vfpu_unaligned+=p4_capsule_vfpu;
    for(int i=0;i<pieces;i++) {
        CapsulePiece *p=&r->piece[i];const Matrix *pose=&h->matrices[p->bone];
        if(!matrix_sane(pose))continue;
        V3 a=transform(&p->a,pose),b=transform(&p->b,pose);
        if(h->flags&HIERARCHY_LOCAL_SPACE){a=transform(&a,model);b=transform(&b,model);}
        a=transform(&a,shadow_shear_m);b=transform(&b,shadow_shear_m);
        float radius=p->radius*capsule_scale(pose)*local_scale;
        cap[count++]=(ShadowCapsule){a,b,radius,0};
    }
    /* Every geometry contributes: a first head/hand atomic must not stand in for the whole clump. */
    return !count || capsule_append(cap,count,model->pos.y*.01f);
}

/* Cached bind-space bounds for rigid attachments (swords, fans, etc.). */
/* b551 p4_capsule_rigid_cache 1: rigid bounds in a 256-entry table hashed by geometry (8 probes; a full run evicts the
   home slot). The b197 cache held 32 with round-robin replacement: a battle with more rigid pieces than that (b550 PSP,
   tank Shadow: 73 a frame) recomputed every piece's bounds over all its vertices every frame. Same bounds either way.
   0: the 32-entry cache. */
int p4_capsule_rigid_cache = 1;
typedef struct { const Geometry *g; const V3 *v; int n; V3 a, b; float r; } CapsuleBounds;
enum { RIGID_TABLE = 256 };
static CapsuleBounds *rigid_table;

static CapsuleBounds *capsule_rigid_slot(const Geometry *g, int *found)
{
    if (!rigid_table && !(rigid_table = calloc(RIGID_TABLE, sizeof *rigid_table)))
        return 0;
    unsigned home = ((unsigned)g >> 4) * 2654435761u >> 24; /* 8 bits */
    for (int k = 0; k < 8; k++) {
        CapsuleBounds *e = &rigid_table[(home + k) & (RIGID_TABLE - 1)];
        if (e->g == g && e->v == g->morphTarget->verts && e->n == g->numVertices) {
            *found = 1;
            return e;
        }
        if (!e->g) {
            *found = 0;
            return e;
        }
    }
    *found = 0;
    return &rigid_table[home];
}

static int capsule_shadow_rigid(Geometry *g, char *frame)
{
    typedef CapsuleBounds Bounds;
    static Bounds cache[32];
    static unsigned next;
    Bounds *e = 0, *slot = 0;
    if (p4_capsule_rigid_cache) {
        int found = 0;
        slot = capsule_rigid_slot(g, &found);
        if (found)
            e = slot;
    } else
        for (int i = 0; i < 32; i++)
            if (cache[i].g == g && cache[i].v == g->morphTarget->verts && cache[i].n == g->numVertices) {e=&cache[i];break;}
    if (!e) {
        cs_rigid_built++;
        V3 lo={1e30f,1e30f,1e30f}, hi={-1e30f,-1e30f,-1e30f};
        for (int i=0;i<g->numVertices;i++) {
            V3 v=g->morphTarget->verts[i];
            if (!(fabsf(v.x)<1e6f && fabsf(v.y)<1e6f && fabsf(v.z)<1e6f)) return 0;
            if(v.x<lo.x)lo.x=v.x;if(v.y<lo.y)lo.y=v.y;if(v.z<lo.z)lo.z=v.z;
            if(v.x>hi.x)hi.x=v.x;if(v.y>hi.y)hi.y=v.y;if(v.z>hi.z)hi.z=v.z;
        }
        float size[3]={hi.x-lo.x,hi.y-lo.y,hi.z-lo.z};
        int axis=size[1]>size[0]?1:0;if(size[2]>size[axis])axis=2;
        float *low=&lo.x,*high=&hi.x;
        V3 a={(lo.x+hi.x)*.5f,(lo.y+hi.y)*.5f,(lo.z+hi.z)*.5f},b=a;
        (&a.x)[axis]=low[axis];(&b.x)[axis]=high[axis];
        float radius=0;
        for(int k=0;k<3;k++)if(k!=axis && size[k]*.5f>radius)radius=size[k]*.5f;
        if(radius<size[axis]*.025f)radius=size[axis]*.025f;
        if(!(radius>0))return 0;
        e=slot?slot:&cache[next++%32];*e=(Bounds){g,g->morphTarget->verts,g->numVertices,a,b,radius};
    }
    const Matrix *model=p4r_003e9700(frame);
    float scale=sqrtf(model->right.x*model->right.x+model->right.y*model->right.y+model->right.z*model->right.z);
    ShadowCapsule c={{0,0,0},{0,0,0},e->r*scale,0};
    if(p4_capsule_vfpu && !(((unsigned)model | (unsigned)shadow_shear_m) & 15)) { /* b567: model x shear and both ends at once */
        float unused;
        capsule_piece_vfpu(model,shadow_shear_m,&e->a,&e->b,&c.a,&c.b,&unused);
        capsule_vfpu_pieces++;
        if(p4_capsule_vfpu_check) {
            V3 a=transform(&e->a,model),b=transform(&e->b,model);
            a=transform(&a,shadow_shear_m);b=transform(&b,shadow_shear_m);
            capsule_vfpu_compare(&c.a,&c.b,&a,&b,c.radius,c.radius);
        }
    } else {
        capsule_vfpu_unaligned+=p4_capsule_vfpu;
        V3 a=transform(&e->a,model),b=transform(&e->b,model);
        a=transform(&a,shadow_shear_m);b=transform(&b,shadow_shear_m);
        c.a=a,c.b=b;
    }
    int result=capsule_append(&c,1,model->pos.y*.01f);
    capsule_rigid+=result;
    return result;
}

static int capsule_shadow(void *atomic, Geometry *g, char *frame)
{
    const Skin *skin=SKIN_OF_GEOMETRY(g);
    const Hierarchy *h=HIERARCHY_OF_ATOMIC(atomic);
    if (!capsule_group_on) return 0;
    unsigned t0=cs_now();
    cs_atomics++;
    int result=!skin || !h ? capsule_shadow_rigid(g, frame) : capsule_shadow_body(atomic,g,frame,h);
    if(skin && h && !result)capsule_fallbacks++;
    if(p4_capsule_stats)cs_work_us+=cs_now()-t0;
    return result;
}
