/* SPDX-License-Identifier: GPL-3.0-only */
#define _POSIX_C_SOURCE 200809L

#include "viewlik_pose_shm.h"

#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* The layout is an external ABI shared with viewlik's closed-source client.
 * Keep field widths, order and alignment stable; bump VIEWLIK_POSE_SHM_VERSION
 * for any layout change. All cross-process mutable fields are C11 atomics. */

typedef struct {
    _Atomic uint64_t magic;
    _Atomic uint32_t version;
    _Atomic uint32_t header_size;
    _Atomic uint32_t slot_size;
    _Atomic uint32_t slot_count;
    _Atomic uint32_t writer_pid;
    _Atomic uint32_t clock_id;
    _Atomic uint64_t writer_generation;
    _Atomic uint64_t writer_start_monotonic_ns;
    _Atomic uint64_t heartbeat_monotonic_ns;
    _Atomic uint64_t reserved0;
    _Atomic uint64_t next_seq;
    _Atomic uint64_t latest_seq;
    _Atomic uint64_t reserved[6];
} viewlik_pose_shm_header_t;

typedef struct {
    _Atomic uint64_t seq; /* odd = writing, even = published; value = 2 * sequence */
    _Atomic uint64_t source_time_monotonic_ns;
    _Atomic uint32_t qw, qx, qy, qz;
    _Atomic uint32_t wx, wy, wz;
    _Atomic uint32_t px, py, pz;
    _Atomic uint64_t sample_timestamp_ms;
    _Atomic uint32_t flags;
    _Atomic uint32_t reserved;
} viewlik_pose_shm_slot_t;

struct viewlik_pose_shm {
    int fd;
    void *mapping;
    viewlik_pose_shm_header_t *header;
    viewlik_pose_shm_slot_t *slots;
};

_Static_assert(sizeof(viewlik_pose_shm_header_t) == VIEWLIK_POSE_SHM_HEADER_SIZE, "header size mismatch");
_Static_assert(sizeof(viewlik_pose_shm_slot_t) == VIEWLIK_POSE_SHM_SLOT_SIZE, "slot size mismatch");
_Static_assert(sizeof(viewlik_pose_shm_header_t) + sizeof(viewlik_pose_shm_slot_t) * VIEWLIK_POSE_SHM_SLOT_COUNT ==
               VIEWLIK_POSE_SHM_TOTAL_SIZE, "total size mismatch");

static uint64_t monotonic_now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static uint32_t float_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static void ensure_parent_dir(const char *path) {
    char buf[4096];
    if (path == NULL || strlen(path) >= sizeof(buf)) {
        return;
    }
    strcpy(buf, path);
    char *slash = strrchr(buf, '/');
    if (slash == NULL || slash == buf) {
        return;
    }
    *slash = '\0';
    if (mkdir(buf, 0700) != 0) {
        /* EEXIST is fine; other failures surface when open() is attempted. */
    }
}

static void init_header(viewlik_pose_shm_header_t *header, uint64_t generation) {
    uint64_t now = monotonic_now_ns();

    atomic_store_explicit(&header->magic, 0, memory_order_seq_cst);
    atomic_store_explicit(&header->next_seq, 0, memory_order_seq_cst);
    atomic_store_explicit(&header->latest_seq, 0, memory_order_seq_cst);
    atomic_store_explicit(&header->heartbeat_monotonic_ns, now, memory_order_seq_cst);

    atomic_store_explicit(&header->version, VIEWLIK_POSE_SHM_VERSION, memory_order_seq_cst);
    atomic_store_explicit(&header->header_size, VIEWLIK_POSE_SHM_HEADER_SIZE, memory_order_seq_cst);
    atomic_store_explicit(&header->slot_size, VIEWLIK_POSE_SHM_SLOT_SIZE, memory_order_seq_cst);
    atomic_store_explicit(&header->slot_count, VIEWLIK_POSE_SHM_SLOT_COUNT, memory_order_seq_cst);
    atomic_store_explicit(&header->writer_pid, (uint32_t)getpid(), memory_order_seq_cst);
    atomic_store_explicit(&header->clock_id, VIEWLIK_POSE_SHM_CLOCK_ID, memory_order_seq_cst);
    atomic_store_explicit(&header->writer_generation, generation, memory_order_seq_cst);
    atomic_store_explicit(&header->writer_start_monotonic_ns, now, memory_order_seq_cst);
    atomic_store_explicit(&header->reserved0, 0, memory_order_seq_cst);
    for (size_t i = 0; i < 6; ++i) {
        atomic_store_explicit(&header->reserved[i], 0, memory_order_seq_cst);
    }

    /* Publish header last so a reader never sees a partially initialized ABI. */
    atomic_store_explicit(&header->magic, VIEWLIK_POSE_SHM_MAGIC, memory_order_seq_cst);
}

viewlik_pose_shm_t *viewlik_pose_shm_open(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return NULL;
    }

    ensure_parent_dir(path);

    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) {
        return NULL;
    }
    if (ftruncate(fd, (off_t)VIEWLIK_POSE_SHM_TOTAL_SIZE) != 0) {
        close(fd);
        return NULL;
    }

    void *mapping = mmap(NULL, VIEWLIK_POSE_SHM_TOTAL_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (mapping == MAP_FAILED) {
        close(fd);
        return NULL;
    }

    viewlik_pose_shm_header_t *header = (viewlik_pose_shm_header_t *)mapping;
    viewlik_pose_shm_slot_t *slots = (viewlik_pose_shm_slot_t *)((char *)mapping + VIEWLIK_POSE_SHM_HEADER_SIZE);

    uint64_t old_generation = 0;
    bool previous_valid =
        atomic_load_explicit(&header->magic, memory_order_seq_cst) == VIEWLIK_POSE_SHM_MAGIC &&
        atomic_load_explicit(&header->version, memory_order_seq_cst) == VIEWLIK_POSE_SHM_VERSION &&
        atomic_load_explicit(&header->header_size, memory_order_seq_cst) == VIEWLIK_POSE_SHM_HEADER_SIZE &&
        atomic_load_explicit(&header->slot_size, memory_order_seq_cst) == VIEWLIK_POSE_SHM_SLOT_SIZE &&
        atomic_load_explicit(&header->slot_count, memory_order_seq_cst) == VIEWLIK_POSE_SHM_SLOT_COUNT;
    if (previous_valid) {
        old_generation = atomic_load_explicit(&header->writer_generation, memory_order_seq_cst);
    }

    for (size_t i = 0; i < VIEWLIK_POSE_SHM_SLOT_COUNT; ++i) {
        atomic_store_explicit(&slots[i].seq, 0, memory_order_seq_cst);
    }
    init_header(header, old_generation + 1);

    viewlik_pose_shm_t *shm = calloc(1, sizeof(*shm));
    if (shm == NULL) {
        munmap(mapping, VIEWLIK_POSE_SHM_TOTAL_SIZE);
        close(fd);
        return NULL;
    }
    shm->fd = fd;
    shm->mapping = mapping;
    shm->header = header;
    shm->slots = slots;
    return shm;
}

bool viewlik_pose_shm_publish(viewlik_pose_shm_t *shm, const viewlik_pose_shm_frame_t *frame) {
    if (shm == NULL || frame == NULL || shm->header == NULL || shm->slots == NULL) {
        return false;
    }

    viewlik_pose_shm_header_t *header = shm->header;
    uint64_t seq = atomic_fetch_add_explicit(&header->next_seq, 1, memory_order_seq_cst) + 1;
    size_t index = (size_t)((seq - 1) % VIEWLIK_POSE_SHM_SLOT_COUNT);
    viewlik_pose_shm_slot_t *slot = &shm->slots[index];

    /* Odd while writing; even once the whole payload is visible. */
    atomic_store_explicit(&slot->seq, seq * 2 - 1, memory_order_seq_cst);
    uint64_t now = monotonic_now_ns();
    atomic_store_explicit(&slot->source_time_monotonic_ns, now, memory_order_relaxed);
    atomic_store_explicit(&slot->qw, float_bits(frame->qw), memory_order_relaxed);
    atomic_store_explicit(&slot->qx, float_bits(frame->qx), memory_order_relaxed);
    atomic_store_explicit(&slot->qy, float_bits(frame->qy), memory_order_relaxed);
    atomic_store_explicit(&slot->qz, float_bits(frame->qz), memory_order_relaxed);
    atomic_store_explicit(&slot->wx, float_bits(frame->wx), memory_order_relaxed);
    atomic_store_explicit(&slot->wy, float_bits(frame->wy), memory_order_relaxed);
    atomic_store_explicit(&slot->wz, float_bits(frame->wz), memory_order_relaxed);
    atomic_store_explicit(&slot->px, float_bits(frame->px), memory_order_relaxed);
    atomic_store_explicit(&slot->py, float_bits(frame->py), memory_order_relaxed);
    atomic_store_explicit(&slot->pz, float_bits(frame->pz), memory_order_relaxed);
    atomic_store_explicit(&slot->sample_timestamp_ms, frame->sample_timestamp_ms, memory_order_relaxed);
    atomic_store_explicit(&slot->flags, frame->flags, memory_order_relaxed);
    atomic_store_explicit(&slot->reserved, 0, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, seq * 2, memory_order_seq_cst);

    atomic_store_explicit(&header->heartbeat_monotonic_ns, now, memory_order_seq_cst);
    atomic_store_explicit(&header->latest_seq, seq, memory_order_seq_cst);
    return true;
}

void viewlik_pose_shm_close(viewlik_pose_shm_t *shm) {
    if (shm == NULL) {
        return;
    }
    if (shm->header != NULL) {
        atomic_store_explicit(&shm->header->latest_seq, 0, memory_order_seq_cst);
        atomic_store_explicit(&shm->header->heartbeat_monotonic_ns, 0, memory_order_seq_cst);
    }
    if (shm->mapping != NULL) {
        munmap(shm->mapping, VIEWLIK_POSE_SHM_TOTAL_SIZE);
    }
    if (shm->fd >= 0) {
        close(shm->fd);
    }
    free(shm);
}
