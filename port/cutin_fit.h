/* Issue #67: the All-Out Attack and skill cut-in panels at 16:9, as Izanagi draws them (ext/Izanagi:
   src/render/p4gl_im2d.c p4gl_layout_model_material, src/render/p4gl_atomic.c model_portrait_uv).
   psp_census.py (mdlEffect_inferred_004acb50.c) stretches the whole camera-attached EPL model across the width
   (x by ratio, y at the 4:3 height). By the material's name (RpUserData), inside the cut-in ordering-table queues:
   - backgrounds, pattern, dividers, flashes (COVER): y scaled by ratio too, so they keep their proportions and the
     top and bottom are cut;
   - the face panels koma_a..d (PORTRAIT): the panel covers as above, and its texture coordinates are scaled back
     (TEXSCALE/TEXOFFSET) so the face keeps its proportions at its 4:3 size or as close to it as the face texture
     allows (cutin_prepare), moved to the screen's outer edge along the panel's diagonal;
   - the glasses glint megane_kiran_a..d (GLINT): the face's scale and shift;
   - everything else keeps the stretch.
   The transforms are a projection post-multiply and the GE's UV scale/offset, per material, around the draw. */
int p4_cutin_queue; /* sdkOtFlushBuckets, for the queue it flushes: 2 battle cut-in queue, 1 generic cut-in table, 0 other */
static const Matrix *matfx_uv_matrix(const Material *material);
enum { CF_NONE, CF_COVER, CF_PORTRAIT, CF_GLINT, CF_MAX = 8 };
typedef struct { const Material *m; float sx, sy, tx, ty; int uv; float uvs[4]; } CutinFit;
static CutinFit cutin_fit[CF_MAX];
static int cutin_fits; /* entries for the atomic being drawn (0: none) */
static float cutin_anchor[4][3]; /* the face panels' scale (to the 4:3 fit) and shift this queue, for their glints */
static unsigned cutin_anchor_valid;

/* sdkOtFlushBuckets: which cut-in table a queue is (queues are 0x30 apart from D_00793E80; Izanagi's addresses) */
int p4_cutin_kind(const unsigned char *first)
{
    extern unsigned char D_00793E80[];
    int off = (int)(first - D_00793E80);
    int kind = off == 0x11d0 ? 2 : off >= 0x26a0 && off <= 0x27c0 && (off - 0x26a0) % 0x30 == 0 ? 1 : 0;
    if (kind)
        cutin_anchor_valid = 0;
    return kind;
}

static int cutin_policy(const Material *m, int *slot)
{
    extern unsigned mdlGetFrameNameUserData(void *); /* the material's "name" user data (the decomp's name is a guess) */
    unsigned a = mdlGetFrameNameUserData((void *)m);
    if (!a)
        return CF_NONE;
    const char *n = (const char *)a;
    if (!strncmp(n, "haikei_", 7) || !strcmp(n, "koma_moyou") || !strcmp(n, "siro_line") ||
        (!strncmp(n, "koma_flash_", 11) && n[11] >= 'a' && n[11] <= 'd' && !n[12]))
        return CF_COVER;
    if (!strncmp(n, "koma_", 5) && n[5] >= 'a' && n[5] <= 'd' && !n[6])
        return *slot = n[5] - 'a', CF_PORTRAIT;
    if (!strncmp(n, "megane_kiran_", 13) && n[13] >= 'a' && n[13] <= 'd' && !n[14])
        return *slot = n[13] - 'a', CF_GLINT;
    return CF_NONE;
}

enum { EDGE_DIAGONAL, EDGE_VERTICAL_CROP, EDGE_HORIZONTAL_CROP };
/* A face panel: n <= 8 vertices, the screen positions q in the 4:3 fit (NDC, the 4:3 picture spans +-1/ratio in x),
   their texture coordinates t (the material's UV transform applied). Out: the face's shift (to the outer screen edge,
   along the panel's diagonal) and the affine map t = A q + o over the panel. Izanagi's model_portrait_uv. */
static int cutin_portrait(const Geometry *g, const float q[8][2], const float t[8][2], float ratio, float *tx_out, float *ty_out,
                          float A[2][2], float o[2])
{
    const int n = g->numVertices;
    const V3 *mv = g->morphTarget->verts;
    const float (*raw)[2] = g->texCoords[0];
    float best = 0;
    int ba = 0, bb = 0;
    for (int a = 1; a < n; a++)
        for (int b = a + 1; b < n; b++) {
            float d = (mv[a].x - mv[0].x) * (mv[b].y - mv[0].y) - (mv[b].x - mv[0].x) * (mv[a].y - mv[0].y);
            if (fabsf(d) > fabsf(best))
                best = d, ba = a, bb = b;
        }
    if (fabsf(best) < 0.000001f)
        return 0;
    const float canvas = 640.0f * ratio / 448.0f;
    float tx = 0, ty = 0, crop_length = 0, crop_side = 0, diag_length = 0;
    int da = 0, db = 0;
    for (int a = 0; a < n; a++)
        for (int b = a + 1; b < n; b++) {
            /* a boundary edge: every vertex on one side (model space) */
            float ex = mv[b].x - mv[a].x, ey = mv[b].y - mv[a].y;
            int side = 0, boundary = 1;
            for (int c = 0; c < n; c++) {
                float cross = ex * (mv[c].y - mv[a].y) - ey * (mv[c].x - mv[a].x);
                int s = cross > 0.000001f ? 1 : cross < -0.000001f ? -1 : 0;
                if (s && side && s != side)
                    boundary = 0;
                if (s)
                    side = s;
            }
            if (!boundary)
                continue;
            int kind = fabsf(ex) <= 0.01f * fabsf(ey) && fabsf(raw[b][0] - raw[a][0]) < 0.01f ? EDGE_VERTICAL_CROP
                       : fabsf(ey) <= 0.01f * fabsf(ex) && fabsf(raw[b][1] - raw[a][1]) < 0.01f ? EDGE_HORIZONTAL_CROP
                                                                                              : EDGE_DIAGONAL;
            float dx = q[b][0] - q[a][0], dy = q[b][1] - q[a][1];
            float length = dx * dx * canvas * canvas + dy * dy;
            if (kind != EDGE_DIAGONAL && length > crop_length) {
                crop_length = length;
                crop_side = kind == EDGE_VERTICAL_CROP ? q[a][0] + q[b][0] : 0;
            }
            if (kind == EDGE_DIAGONAL && fabsf(dy) < fabsf(dx) * canvas && length > diag_length) /* three-member panels: steep dividers keep y */
                diag_length = length, da = a, db = b;
        }
    if (crop_side != 0) {
        tx = (crop_side < 0 ? -1.0f : 1.0f) * (1.0f - 1.0f / ratio);
        if (diag_length != 0) {
            float dx = q[db][0] - q[da][0], dy = q[db][1] - q[da][1];
            float distance = dy * q[da][0] - dx * q[da][1];
            ty = (dy * tx - (ratio - 1.0f) * distance) / dx;
        }
    }
    float det = (q[ba][0] - q[0][0]) * (q[bb][1] - q[0][1]) - (q[bb][0] - q[0][0]) * (q[ba][1] - q[0][1]);
    if (fabsf(det) < 0.000001f)
        return 0;
    for (int c = 0; c < 2; c++) { /* t = A q + o over the panel */
        float base = t[0][c], d1 = t[ba][c] - base, d2 = t[bb][c] - base;
        A[c][0] = (d1 * (q[bb][1] - q[0][1]) - d2 * (q[ba][1] - q[0][1])) / det;
        A[c][1] = ((q[ba][0] - q[0][0]) * d2 - (q[bb][0] - q[0][0]) * d1) / det;
        o[c] = base - A[c][0] * q[0][0] - A[c][1] * q[0][1];
    }
    *tx_out = tx, *ty_out = ty;
    return 1;
}

/* atomic_render_body, in a cut-in queue: the entries for this atomic's materials (cutin_fits stays 0 if none) */
static void cutin_prepare(const Geometry *g, const Matrix *model)
{
    cutin_fits = 0;
    const float *window = (const float *)((const char *)current_camera + 0x68); /* RwCamera viewWindow */
    if (window[1] <= 0)
        return;
    float ratio = window[0] / (window[1] * (4.0f / 3.0f));
    if (ratio < 1.01f)
        return;
    const MeshHeader *header = g->mesh;
    const Mesh *mesh = (const Mesh *)((const char *)header + sizeof(MeshHeader) + header->firstMeshOffset);
    for (int i = 0; i < header->numMeshes && cutin_fits < CF_MAX; i++) {
        const Material *m = mesh[i].material;
        int slot = 0, policy = cutin_policy(m, &slot), dup = 0;
        for (int k = 0; k < cutin_fits; k++)
            dup |= cutin_fit[k].m == m;
        if (policy == CF_NONE || dup)
            continue;
        CutinFit f = { m, 1, ratio, 0, 0, 0, { 0 } };
        if (policy == CF_GLINT) {
            f.sx = 1.0f / ratio, f.sy = 1; /* the 4:3 fit */
            if (cutin_anchor_valid & 1u << slot) {
                const float *an = cutin_anchor[slot];
                f.sx = an[0] / ratio, f.sy = an[0], f.tx = an[1], f.ty = an[2];
            }
        } else if (policy == CF_PORTRAIT) {
            const Matrix *uvm = matfx_uv_matrix(m);
            if (g->numVertices < 3 || g->numVertices > 8 || !g->texCoords[0] || (uvm && (uvm->right.y != 0 || uvm->up.x != 0)) || g->numMorphTargets != 1) {
                continue; /* keeps the stretch: covering without the UV fit would enlarge the face */
            }
            Mat4 mvp;
            guard_matrix(mvp, model);
            float q[8][2], t[8][2];
            int ok = 1;
            for (int j = 0; j < g->numVertices; j++) {
                const V3 *v = &g->morphTarget->verts[j];
                float c[4];
                for (int k = 0; k < 4; k++)
                    c[k] = v->x * mvp[0][k] + v->y * mvp[1][k] + v->z * mvp[2][k] + mvp[3][k];
                if (fabsf(c[3]) < 0.000001f) {
                    ok = 0;
                    break;
                }
                q[j][0] = c[0] / c[3] / ratio, q[j][1] = c[1] / c[3]; /* the stretched x back to the 4:3 fit */
                float u = g->texCoords[0][j][0], w = g->texCoords[0][j][1];
                t[j][0] = uvm ? u * uvm->right.x + uvm->pos.x : u;
                t[j][1] = uvm ? w * uvm->up.y + uvm->pos.y : w;
            }
            float A[2][2], o[2], shift[2];
            if (!ok || !cutin_portrait(g, q, t, ratio, &shift[0], &shift[1], A, o)) {
                continue;
            }
            /* The panel covers (x ratio); the face is drawn at scale ratio / k of the 4:3 fit: k = ratio keeps its 4:3
               size (Izanagi), but the face textures end not far past the 4:3 panel, so the covered panel would sample
               past them (hard edges or repeats beside Chie and Yu). k is the largest up to ratio that keeps the panel
               inside the texture ([0, 1] or what the 4:3 panel already samples), the offset moved to stay inside. */
            /* bounds from the stored coordinates, through the material's scroll: k stays put while the face drifts */
            float k = ratio, lo[2], hi[2], dlo[2], dhi[2];
            const float ms[2] = { uvm ? uvm->right.x : 1, uvm ? uvm->up.y : 1 }, mo[2] = { uvm ? uvm->pos.x : 0, uvm ? uvm->pos.y : 0 };
            for (int c = 0; c < 2; c++) {
                float rlo = g->texCoords[0][0][c], rhi = rlo;
                for (int j = 1; j < g->numVertices; j++)
                    rlo = fminf(rlo, g->texCoords[0][j][c]), rhi = fmaxf(rhi, g->texCoords[0][j][c]);
                float a = ms[c] * rlo + mo[c], b = ms[c] * rhi + mo[c], da = ms[c] * fminf(0, rlo) + mo[c], db = ms[c] * fmaxf(1, rhi) + mo[c];
                lo[c] = fminf(a, b), hi[c] = fmaxf(a, b), dlo[c] = fminf(da, db), dhi[c] = fmaxf(da, db);
                if (hi[c] - lo[c] > 0.000001f)
                    k = fminf(k, (dhi[c] - dlo[c]) / (hi[c] - lo[c]));
            }
            k = fmaxf(k, 1.0f);
            float uvc[2], dc[2];
            for (int c = 0; c < 2; c++) { /* t' = k t + c: the face at P = shift + (ratio / k) q */
                uvc[c] = (1.0f - k) * o[c] - k / ratio * (A[c][0] * shift[0] + A[c][1] * shift[1]);
                float a = k * lo[c] + uvc[c], b = k * hi[c] + uvc[c];
                dc[c] = b > dhi[c] ? dhi[c] - b : a < dlo[c] ? dlo[c] - a : 0;
                uvc[c] += dc[c];
            }
            /* the glint follows the face: scale ratio / k of the fit, shift moved by the offset's correction */
            float scale = ratio / k, det = A[0][0] * A[1][1] - A[0][1] * A[1][0];
            if (fabsf(det) > 0.000001f) {
                float ix = (A[1][1] * dc[0] - A[0][1] * dc[1]) / det, iy = (A[0][0] * dc[1] - A[1][0] * dc[0]) / det;
                shift[0] -= scale * ix, shift[1] -= scale * iy;
            }
            /* the GE: u' = su u + ou, after the material's own u = s u + o */
            f.uv = 1;
            f.uvs[0] = k * ms[0], f.uvs[1] = k * ms[1], f.uvs[2] = k * mo[0] + uvc[0], f.uvs[3] = k * mo[1] + uvc[1];
            cutin_anchor[slot][0] = scale, cutin_anchor[slot][1] = shift[0], cutin_anchor[slot][2] = shift[1];
            cutin_anchor_valid |= 1u << slot;
            f.tx = f.ty = 0; /* the panel itself only covers; its face moves in texture space */
        }
        cutin_fit[cutin_fits++] = f;
    }
}

/* around a material's draw: the projection (and UV scale) of its entry; returns it for cutin_end, 0 if none */
static const CutinFit *cutin_begin(const Material *m)
{
    for (int i = 0; i < cutin_fits; i++)
        if (cutin_fit[i].m == m) {
            const CutinFit *f = &cutin_fit[i];
            ScePspFMatrix4 p;
            camera_projection(&p);
            float *r = &p.x.x;
            for (int row = 0; row < 4; row++) { /* clip' = clip T: x' = sx x + tx w, y' = sy y + ty w */
                float x = r[row * 4], y = r[row * 4 + 1], w = r[row * 4 + 3];
                r[row * 4] = f->sx * x + f->tx * w;
                r[row * 4 + 1] = f->sy * y + f->ty * w;
            }
            sceGuSetMatrix(GU_PROJECTION, &p);
            return f;
        }
    return 0;
}
static void cutin_end(const CutinFit *f)
{
    if (!f)
        return;
    ScePspFMatrix4 p;
    camera_projection(&p);
    sceGuSetMatrix(GU_PROJECTION, &p);
}
