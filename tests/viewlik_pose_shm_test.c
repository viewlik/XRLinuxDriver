/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L

#include "viewlik_pose_shm.h"

#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

static uint32_t bits(float value) {
    uint32_t out;
    memcpy(&out, &value, sizeof(out));
    return out;
}

int main(void) {
    char path[256];
    snprintf(path, sizeof(path), "/tmp/viewlik_pose_shm_test_%d.bin", (int)getpid());

    viewlik_pose_shm_t *shm = viewlik_pose_shm_open(path);
    assert(shm != NULL);

    viewlik_pose_shm_frame_t frame = {0};
    frame.qw = 1.0f;
    frame.px = 3.5f;
    frame.sample_timestamp_ms = 12345;
    frame.flags = VIEWLIK_POSE_FLAG_HAS_ORIENTATION | VIEWLIK_POSE_FLAG_CALIBRATED;

    /* First publish => sequence 1, slot 0. */
    assert(viewlik_pose_shm_publish(shm, &frame));

    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    unsigned char *map = mmap(NULL, VIEWLIK_POSE_SHM_TOTAL_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    assert(map != MAP_FAILED);

    _Atomic uint64_t *magic = (_Atomic uint64_t *)(map + 0);
    _Atomic uint32_t *version = (_Atomic uint32_t *)(map + 8);
    _Atomic uint64_t *next_seq = (_Atomic uint64_t *)(map + 64);
    _Atomic uint64_t *latest_seq = (_Atomic uint64_t *)(map + 72);
    assert(atomic_load_explicit(magic, memory_order_acquire) == VIEWLIK_POSE_SHM_MAGIC);
    assert(atomic_load_explicit(version, memory_order_acquire) == VIEWLIK_POSE_SHM_VERSION);
    assert(atomic_load_explicit(next_seq, memory_order_acquire) == 1);
    assert(atomic_load_explicit(latest_seq, memory_order_acquire) == 1);

    unsigned char *slot0 = map + VIEWLIK_POSE_SHM_HEADER_SIZE;
    _Atomic uint64_t *slot0_seq = (_Atomic uint64_t *)(slot0 + 0);
    _Atomic uint32_t *slot0_qw = (_Atomic uint32_t *)(slot0 + 16);
    _Atomic uint32_t *slot0_px = (_Atomic uint32_t *)(slot0 + 44);
    _Atomic uint64_t *slot0_ts = (_Atomic uint64_t *)(slot0 + 56);
    _Atomic uint32_t *slot0_flags = (_Atomic uint32_t *)(slot0 + 64);
    assert(atomic_load_explicit(slot0_seq, memory_order_acquire) == 2);
    assert(atomic_load_explicit(slot0_qw, memory_order_acquire) == bits(1.0f));
    assert(atomic_load_explicit(slot0_px, memory_order_acquire) == bits(3.5f));
    assert(atomic_load_explicit(slot0_ts, memory_order_acquire) == 12345);
    assert(atomic_load_explicit(slot0_flags, memory_order_acquire) == frame.flags);

    /* Fill beyond the ring size; index = (seq - 1) % 16. */
    for (int i = 0; i < 40; ++i) {
        frame.px = (float)i;
        frame.sample_timestamp_ms = (uint64_t)(i + 2);
        assert(viewlik_pose_shm_publish(shm, &frame));
    }
    assert(atomic_load_explicit(latest_seq, memory_order_acquire) == 41);
    unsigned char *slot8 = map + VIEWLIK_POSE_SHM_HEADER_SIZE + ((41 - 1) % VIEWLIK_POSE_SHM_SLOT_COUNT) * VIEWLIK_POSE_SHM_SLOT_SIZE;
    _Atomic uint64_t *slot8_seq = (_Atomic uint64_t *)(slot8 + 0);
    _Atomic uint64_t *slot8_ts = (_Atomic uint64_t *)(slot8 + 56);
    assert(atomic_load_explicit(slot8_seq, memory_order_acquire) == 82);
    assert(atomic_load_explicit(slot8_ts, memory_order_acquire) == 41);

    munmap(map, VIEWLIK_POSE_SHM_TOTAL_SIZE);
    close(fd);

    viewlik_pose_shm_close(shm);

    /* Verify close invalidated the latest sequence. */
    fd = open(path, O_RDONLY);
    assert(fd >= 0);
    map = mmap(NULL, VIEWLIK_POSE_SHM_TOTAL_SIZE, PROT_READ, MAP_SHARED, fd, 0);
    assert(map != MAP_FAILED);
    latest_seq = (_Atomic uint64_t *)(map + 72);
    assert(atomic_load_explicit(latest_seq, memory_order_acquire) == 0);
    munmap(map, VIEWLIK_POSE_SHM_TOTAL_SIZE);
    close(fd);
    unlink(path);

    printf("viewlik_pose_shm_test: PASS\n");
    return 0;
}
