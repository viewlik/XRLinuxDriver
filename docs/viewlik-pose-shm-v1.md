# viewlik_pose_shm_v1 — low-latency pose shared memory

- License of this specification and implementation: **GPL-3.0-only**
- Status: v1, 2026-12-22
- Writer: XRLinuxDriver (this fork), one writer process
- Reader: viewlik-app (closed-source client; implements this spec independently)

## Purpose

A minimal-latency, non-blocking, single-writer / multi-reader pose channel between the GPL XRLinuxDriver process and the viewlik client. It is an **external IPC contract**, not an internal source interface: the reader never links or includes this repository's code. OpenTrack UDP remains a fallback.

## Shared object

- Path: `/dev/shm/viewlik/pose_v1.shm` (mode 0600, directory 0700)
- Size: 128-byte header + 16 slots × 72 bytes = 1280 bytes
- Mapping: `MAP_SHARED`, file-backed `mmap`

## Header (128 bytes, all fields little-endian natural layout)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | magic | `0x564C504F53453031` ("VLPOSE01") |
| 8 | 4 | version | 1 |
| 12 | 4 | header_size | 128 |
| 16 | 4 | slot_size | 72 |
| 20 | 4 | slot_count | 16 |
| 24 | 4 | writer_pid | writer PID |
| 28 | 4 | clock_id | 1 = `CLOCK_MONOTONIC` |
| 32 | 8 | writer_generation | increments on writer restart |
| 40 | 8 | writer_start_monotonic_ns | writer start timestamp |
| 48 | 8 | heartbeat_monotonic_ns | latest publish timestamp; reader may use for staleness |
| 56 | 8 | reserved0 | 0 |
| 64 | 8 | next_seq | last allocated sequence (atomic) |
| 72 | 8 | latest_seq | last published sequence (atomic), 0 = none |
| 80 | 48 | reserved[6] | 0 |

## Slot (72 bytes, 16 slots, index = (seq - 1) % 16)

| Offset | Size | Field | Meaning |
|---|---|---|---|
| 0 | 8 | seq (atomic) | odd while writing = 2*seq-1; even when published = 2*seq |
| 8 | 8 | source_time_monotonic_ns | host `CLOCK_MONOTONIC` at publish |
| 16 | 4 | qw | quaternion w (float bits) |
| 20 | 4 | qx | quaternion x |
| 24 | 4 | qy | quaternion y |
| 28 | 4 | qz | quaternion z |
| 32 | 4 | wx | angular velocity x (rad/s, optional) |
| 36 | 4 | wy | angular velocity y |
| 40 | 4 | wz | angular velocity z |
| 44 | 4 | px | position x |
| 48 | 4 | py | position y |
| 52 | 4 | pz | position z |
| 56 | 8 | sample_timestamp_ms | source device timestamp (diagnostic) |
| 64 | 4 | flags | bit0 has_orientation, bit1 has_position, bit2 has_velocity, bit3 calibrated, bit4 tracked |
| 68 | 4 | reserved | 0 |

All mutable fields are C11 atomics (`_Atomic uint32_t` / `_Atomic uint64_t`).

## Writer protocol (single writer)

1. `seq = next_seq.fetch_add(1) + 1`.
2. `slot = slots[(seq - 1) % 16]`.
3. Store `slot.seq = 2*seq - 1` (odd) with seq_cst.
4. Store payload fields (relaxed), then `slot.seq = 2*seq` (even) with seq_cst.
5. Store `heartbeat_monotonic_ns = now`, then `latest_seq = seq` with seq_cst.
6. Never block; never wait for readers.

## Reader protocol

1. Validate magic, version, header_size, slot_size, slot_count.
2. Load `latest_seq` (acquire/seq_cst); 0 means no pose.
3. Start at candidate `seq = latest_seq`; try at most 16 recent sequences descending.
4. For each candidate: load `slot.seq` (acquire), require exact `2*seq`; load all payload fields (relaxed);
   re-load `slot.seq` and require it still equals `2*seq`. If changed, retry/newer/older candidate.
5. Reader may check heartbeat age and flags; a stale writer (> e.g. 2s) or latest_seq == 0 means unavailable.
6. No locks, no blocking, no freeing from reader.

## Lifecycle

- Writer opens/creates the object on startup, increments `writer_generation`, zeroes sequences, publishes the header.
- Writer sets `latest_seq = 0` and heartbeat 0 on clean shutdown.
- Reader should reopen if file missing or header invalid; after reader restart it simply reads latest_seq.

## Fallback

OpenTrack UDP remains supported for compatibility. The shared-memory channel is the primary low-latency path on Linux.
