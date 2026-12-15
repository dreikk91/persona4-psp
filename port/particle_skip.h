#ifndef P4_PARTICLE_SKIP_H
#define P4_PARTICLE_SKIP_H

/* PTank buffers are rebuilt on the drawn tick; keep the angle writes that the next emitter update reads. */
static int p4_particle_skip_prepare(u8 *particle)
{
    extern int p4_skip_visual_prep(int);
    extern f32 fGpffff8080, fGpffff8084, fGpffff80a0, fGpffff80a4, fGpffff80a8;
    EffParticleInstance *instance = (EffParticleInstance *)particle;
    if ((instance->kind != 1 && instance->kind != 4) || !p4_skip_visual_prep(4))
        return 0;
    WaveSpawnEmitter *emitter = (WaveSpawnEmitter *)instance->emitter.bytes;
    if (emitter->totalCount && emitter->ticks) {
        f32 upper = fGpffff8084;
        f32 step = emitter->flags & 1 ? fGpffff80a4 : fGpffff8080;
        f32 lower = emitter->flags & 1 ? fGpffff80a8 : fGpffff80a0;
        u32 i;
        for (i = 0; i < emitter->totalCount; i++) {
            SpawnParticle *entry = &emitter->particles[i];
            if (entry->age < 0) continue;
            f32 angle = entry->angle;
            if (!(angle <= upper)) {
                while (!(angle <= upper)) angle -= step;
            } else if (angle < lower) {
                while (angle < lower) angle += step;
            }
            entry->angle = angle;
        }
    }
    return 1;
}

#endif
