#ifndef P4_PARTICLE_PSP_H
#define P4_PARTICLE_PSP_H

#include "particle_vfpu.h"

typedef struct {
    float pos[4];
    int age;
    unsigned color;
    float size, angle;
} P4SpawnParticle;

typedef struct {
    unsigned char *data;
    int stride;
} P4PTankLock;

/* Whole-loop emitter-local particle projection for kinds 1 and 4 (adapted from P3P FUN_002c89a8).
   Checks matrix regularity once before the loop, keeps the 3x4 basis in registers, and materializes
   the final VU0 basis/ACC/VF10 state once for the last active particle. */
static int p4_particle_psp_streams_impl(P4SpawnParticle *records, int count, const float *matrix,
    P4PTankLock *positions, P4PTankLock *colors, P4PTankLock *sizes,
    P4PTankLock *rotations, float sx, float sy, float upper, float step, float lower,
    int *enabled, int check, unsigned *particles_out, unsigned *checks_out, unsigned *diffs_out)
{
    int i, k, active = 0;
    P4SpawnParticle *last = 0;
    unsigned char *position = positions->data, *color = colors->data;
    unsigned char *size = sizes->data, *rotation = rotations->data;
    float zero[4] __attribute__((aligned(16))) = {0};
    if (!*enabled || !particle_matrix_regular(matrix, zero)) return -1;
    /* Exceptional values retain the VU0 sanitization path, before any streams or angles change. */
    for (i = 0; i < count; i++) {
        if (records[i].age < 0) continue;
        for (k = 0; k < 3; k++) {
            unsigned u;
            __builtin_memcpy(&u, &records[i].pos[k], sizeof u);
            u &= 0x7fffffffu;
            if (u > 0x58000000u || (u && u < 0x00800000u)) return -1;
        }
    }
    const float m00 = matrix[0],  m01 = matrix[1],  m02 = matrix[2];
    const float m10 = matrix[4],  m11 = matrix[5],  m12 = matrix[6];
    const float m20 = matrix[8],  m21 = matrix[9],  m22 = matrix[10];
    const float m30 = matrix[12], m31 = matrix[13], m32 = matrix[14];
    for (i = 0; i < count; i++) {
        P4SpawnParticle *entry = &records[i];
        float px, py, pz, xyz[3], angle;
        if (entry->age < 0) continue;
        px = entry->pos[0];
        py = entry->pos[1];
        pz = entry->pos[2];
        xyz[0] = ((m00 * px + m10 * py) + m20 * pz) + m30;
        xyz[1] = ((m01 * px + m11 * py) + m21 * pz) + m31;
        xyz[2] = ((m02 * px + m12 * py) + m22 * pz) + m32;
        if (check) {
            particle_matrix_reference(matrix, entry);
            if (checks_out) (*checks_out)++;
            for (k = 0; k < 3; k++) {
                float diff = xyz[k] - p4vu.vf[10].f[k], ref = p4vu.vf[10].f[k];
                if (ref < 0) ref = -ref;
                if (!(diff >= -1e-4f * (1 + ref) && diff <= 1e-4f * (1 + ref))) {
                    if (diffs_out) (*diffs_out)++;
                    *enabled = 0;
                    return -1;
                }
            }
        }
        __builtin_memcpy(position, xyz, sizeof xyz);
        *(unsigned *)color = entry->color;
        angle = entry->angle;
        if (!(angle <= upper)) {
            while (!(angle <= upper)) angle -= step;
        } else if (angle < lower) {
            while (angle < lower) angle += step;
        }
        entry->angle = angle;
        *(float *)rotation = angle;
        ((float *)size)[0] = sx * entry->size;
        ((float *)size)[1] = sy * entry->size;
        position += positions->stride; color += colors->stride;
        size += sizes->stride; rotation += rotations->stride;
        active++;
        last = entry;
    }
    /* The original loop leaves its final basis, ACC and VF10 observable to the caller. */
    if (last) p4_particle_matrix(matrix, last);
    if (particles_out) *particles_out += (unsigned)active;
    return active;
}

#endif
