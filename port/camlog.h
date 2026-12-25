/* b536 p4_camlog (diagnostic): the camera of N frames and every static atomic seen, written to ms0 camlog.bin for
   tools/guard_offline.py (offline guard-band analysis: which triangles a frame would cut on the CPU, by batching).
   Poke p4_camlog = N; from the next frame each frame's view-projection (guard_matrix, row vectors) and near plane are
   kept, and each static atomic that passes sl_try once: its static pack key (the PC tool's key_for(source_bytes)), its
   model matrix, sphere, vertex and mesh counts. An atomic seen again with another matrix gets one more row and no third
   (b896: a battle's moving models filled the table in 46 frames, the arena's pieces seen later were lost). b898: a row
   holds the draw's states too (tools/psp_order.py: which meshes depend on their triangles' order), so an atomic
   drawn with other states has rows for each; the materials' alpha is the range over the frames. After N frames
   the file is written on the disk thread and p4_camlog goes back to 0. Included by static_list.h after the pack. */
#ifdef P4_HW_PROFILE
int p4_camlog = 0;
#else
#define p4_camlog 0
#endif
enum { CL_ATOMS = 1024, CL_FRAMES_MAX = 2048, CL_MAGIC = 0x4c433450 /* 'P4CL' */ };
typedef struct {
    const void *atomic;
    uint32_t key[2];
    unsigned nv, nm, lit, first;
    float model[16], sphere[4];
    unsigned state, test; /* ALPHA_1 | depth write << 8 | depth test << 9 | RwCullMode << 10 | camera texture << 12 | pixel mask << 13; TEST_1 */
    unsigned char alpha[4]; /* the materials' least and largest alpha */
} CamlogAtom;
typedef struct { unsigned frame; float near, vp[16]; } CamlogFrame;
static CamlogAtom *cl_atom;
static CamlogFrame *cl_frame;
static unsigned cl_natoms, cl_nframes, cl_want, cl_last = ~0u;
typedef struct { void *data; int size, ok; } CamlogWrite;

static void camlog_write_work(void *arg)
{
    CamlogWrite *w = arg;
    SceUID fd = sceIoOpen(p4_path("camlog.bin"), PSP_O_WRONLY | PSP_O_CREAT | PSP_O_TRUNC, 0777);
    if (fd >= 0) {
        w->ok = sceIoWrite(fd, w->data, w->size) == w->size;
        sceIoClose(fd);
    }
}
static void camlog_write_finish(void *arg)
{
    CamlogWrite *w = arg;
    p4_log("camlog: %s camlog.bin, %d bytes\n", w->ok ? "wrote" : "could not write", w->size);
    free(w->data);
    free(w);
}

static void camlog_flush(void)
{
    unsigned head[4] = { CL_MAGIC, 2, cl_natoms, cl_nframes };
    int size = sizeof head + cl_natoms * sizeof *cl_atom + cl_nframes * sizeof *cl_frame;
    CamlogWrite *w = malloc(sizeof *w);
    char *data = w ? malloc(size) : 0;
    if (data) {
        memcpy(data, head, sizeof head);
        memcpy(data + sizeof head, cl_atom, cl_natoms * sizeof *cl_atom);
        memcpy(data + sizeof head + cl_natoms * sizeof *cl_atom, cl_frame, cl_nframes * sizeof *cl_frame);
        *w = (CamlogWrite){ data, size, 0 };
        disk_job_post(camlog_write_work, camlog_write_finish, w);
    } else {
        free(w);
        p4_log("camlog: no memory for %d bytes\n", size);
    }
    free(cl_atom), free(cl_frame);
    cl_atom = 0, cl_frame = 0, cl_natoms = cl_nframes = cl_want = 0;
    cl_last = ~0u;
#ifdef P4_HW_PROFILE
    p4_camlog = 0;
#endif
}

static void camlog_atomic(const void *atomic, const Geometry *g, const Matrix *model, const V3 *normals)
{
    if (!cl_want) {
        cl_want = p4_camlog > CL_FRAMES_MAX ? CL_FRAMES_MAX : (unsigned)p4_camlog;
        cl_atom = malloc(CL_ATOMS * sizeof *cl_atom);
        cl_frame = malloc(cl_want * sizeof *cl_frame);
        if (!cl_atom || !cl_frame) {
            free(cl_atom), free(cl_frame);
            cl_atom = 0, cl_frame = 0, cl_want = 0;
#ifdef P4_HW_PROFILE
            p4_camlog = 0;
#endif
            p4_log("camlog: no memory\n");
            return;
        }
        p4_log("camlog: recording %u frames\n", cl_want);
    }
    if (cache_frame != cl_last) {
        if (cl_nframes == cl_want) {
            camlog_flush();
            return;
        }
        cl_last = cache_frame;
        CamlogFrame *f = &cl_frame[cl_nframes++];
        Mat4 vp;
        guard_matrix(vp, 0);
        f->frame = cache_frame;
        f->near = *(const float *)((const char *)current_camera + CAMERA_NEAR);
        memcpy(f->vp, vp, sizeof vp);
    }
    float m[16];
    Mat4 mm;
    mat4_from(mm, model);
    memcpy(m, mm, sizeof m);
    unsigned rows = 0, state = ((sky_state[2] ? sky_state[2] : BLEND_NORMAL) & 0xff) | (render_state[RS_ZWRITE] != 0) << 8 |
                               (render_state[RS_ZTEST] != 0) << 9 | (render_state[RS_CULLMODE] & 3) << 10 | (rtt_target != 0) << 12 | (pixel_mask != 0) << 13;
    const Mesh *mesh = (const void *)((const char *)g->mesh + sizeof(MeshHeader) + g->mesh->firstMeshOffset);
    unsigned char lo = 255, hi = 0;
    for (unsigned i = 0; i < g->mesh->numMeshes; i++) {
        unsigned char a = mesh[i].material ? mesh[i].material->colour >> 24 : 255;
        lo = a < lo ? a : lo, hi = a > hi ? a : hi;
    }
    for (unsigned i = 0; i < cl_natoms; i++) {
        CamlogAtom *a = &cl_atom[i];
        if (a->atomic != atomic || a->state != state || a->test != sky_state[3])
            continue;
        a->alpha[0] = lo < a->alpha[0] ? lo : a->alpha[0], a->alpha[1] = hi > a->alpha[1] ? hi : a->alpha[1];
        if (++rows == 2 || !memcmp(a->model, m, sizeof m))
            return;
    }
    if (cl_natoms == CL_ATOMS)
        return;
    CamlogAtom *a = &cl_atom[cl_natoms++];
    a->atomic = atomic, a->nv = g->numVertices, a->nm = g->mesh->numMeshes, a->lit = normals != 0, a->first = cl_nframes - 1;
    a->state = state, a->test = sky_state[3], a->alpha[0] = lo, a->alpha[1] = hi, a->alpha[2] = a->alpha[3] = 0;
    static_pack_key(g, normals, a->key);
    memcpy(a->model, m, sizeof m);
    memcpy(a->sphere, g->morphTarget->sphere, sizeof a->sphere);
}
