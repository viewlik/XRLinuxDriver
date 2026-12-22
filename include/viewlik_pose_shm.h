/* SPDX-License-Identifier: GPL-3.0-only */
#ifndef VIEWLIK_POSE_SHM_H
#define VIEWLIK_POSE_SHM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* viewlik_pose_shm_v1: lock-free, single-writer, latest-wins pose ring.
 * The wire layout and memory-ordering rules are documented in
 * docs/viewlik-pose-shm-v1.md; this header is the canonical C definition. */

#define VIEWLIK_POSE_SHM_MAGIC 0x564C504F53453031ULL /* "VLPOSE01" */
#define VIEWLIK_POSE_SHM_VERSION 1u
#define VIEWLIK_POSE_SHM_HEADER_SIZE 128u
#define VIEWLIK_POSE_SHM_SLOT_SIZE 72u
#define VIEWLIK_POSE_SHM_SLOT_COUNT 16u
#define VIEWLIK_POSE_SHM_TOTAL_SIZE \
    (VIEWLIK_POSE_SHM_HEADER_SIZE + VIEWLIK_POSE_SHM_SLOT_SIZE * VIEWLIK_POSE_SHM_SLOT_COUNT)
#define VIEWLIK_POSE_SHM_DEFAULT_PATH "/dev/shm/viewlik/pose_v1.shm"
#define VIEWLIK_POSE_SHM_CLOCK_ID 1u /* CLOCK_MONOTONIC */

#define VIEWLIK_POSE_FLAG_HAS_ORIENTATION (1u << 0)
#define VIEWLIK_POSE_FLAG_HAS_POSITION (1u << 1)
#define VIEWLIK_POSE_FLAG_HAS_ANGULAR_VELOCITY (1u << 2)
#define VIEWLIK_POSE_FLAG_CALIBRATED (1u << 3)
#define VIEWLIK_POSE_FLAG_TRACKED (1u << 4)

typedef struct {
    float qw, qx, qy, qz;
    float wx, wy, wz; /* angular velocity, rad/s; optional */
    float px, py, pz;
    uint64_t sample_timestamp_ms;
    uint32_t flags;
} viewlik_pose_shm_frame_t;

typedef struct viewlik_pose_shm viewlik_pose_shm_t;

/* Create/open the shared-memory object and publish the header. Returns NULL on
 * failure. The writer owns the object; it is safe to call again on restart. */
viewlik_pose_shm_t *viewlik_pose_shm_open(const char *path);

/* Publish one pose. Non-blocking; overwrites the oldest ring slot if needed.
 * source_time_monotonic_ns is stamped at publish time with CLOCK_MONOTONIC. */
bool viewlik_pose_shm_publish(viewlik_pose_shm_t *shm, const viewlik_pose_shm_frame_t *frame);

/* Release the mapping. Marks the latest sequence invalid so readers stop
 * consuming new data; the file itself may remain in /dev/shm (tmpfs). */
void viewlik_pose_shm_close(viewlik_pose_shm_t *shm);

#ifdef __cplusplus
}
#endif

#endif /* VIEWLIK_POSE_SHM_H */
