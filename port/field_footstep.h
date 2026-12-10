/* From the persona4-portable fork (b651, MIT): a footstep cue fires when the animation crosses its marker frame
   between two game ticks, not only inside the one-frame window a step of more than a frame can jump over. */
/* Included in the translated field sound unit beside its terrain helpers. */
typedef struct {
    s32 model;
    u16 animation;
    f32 frame;
} FieldFootstepClock;

/* FldFrameTask_Update only submits resource indices below 100. */
static FieldFootstepClock footstepClocks[100];

static int fldCrossedFootsteps(u16 id, s32 model, u16 animation, f32 frame, int first, int second)
{
    unsigned index = id & 0x3ff;
    if (index >= sizeof(footstepClocks) / sizeof(*footstepClocks))
        return 0;
    FieldFootstepClock *clock = &footstepClocks[index];
    if (!first || !(frame >= 0.0f)) {
        clock->model = 0;
        return 0;
    }

    f32 previous = clock->frame;
    int continuous = clock->model == model && clock->animation == animation &&
                     frame >= previous && frame - previous <= 4.0f;
    *clock = (FieldFootstepClock){model, animation, frame};
    /* A forward game tick may land on or pass a marker. A new clip or a seek
       can only play a cue in the authored one-frame contact interval. */
    if (continuous)
        return (previous < first && frame >= first) || (previous < second && frame >= second);
    return (frame >= first && frame < first + 1) || (frame >= second && frame < second + 1);
}
