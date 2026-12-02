<!--
SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
SPDX-License-Identifier: Apache-2.0

Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
-->

# OPENDS plugin performance

This records what the OPENDS plugin achieves on one machine and how its
tunables behave. It is a measurement report, not a description of the plugin.
For what the plugin is, how to build it, and what its parameters mean, see
`src/plugins/opends/README.md`.

Read the numbers as a characterization of this hardware and this software
revision. They are not a vendor comparison and they are not a claim about any
other configuration.

The revisions are under Provenance. They predate OpenDS 0.5.0, which defaults
to one I/O thread at queue depth 256, serves one drive in a group and renamed
some of its variables. The defaults, the variable names and the section on
multiple devices here are those of the earlier revisions.

## Summary

The plugin saturates the drive. On a PCIe Gen4 x4 NVMe SSD, whose practical
ceiling is about 7.4 GB/s, OPENDS reads at 7.44 GB/s once the block size
reaches 64 KiB, and it needs only four descriptors in flight to get there. At
1 MiB it reaches 7.37 GB/s, matching the best any backend achieves on this
drive.

Against the cuFile backends the interesting case is 4 KiB, because it is the
only block size where the device is not the bottleneck. There OPENDS reads at
6.84 GB/s with eight I/O threads, against 1.45 for GDS, 1.32 for the best
GDS_MT configuration and 2.09 for POSIX. At 64 KiB and 1 MiB all four converge
on the drive and the differences are within a few percent.

Two settings dominate, and both belong to the benchmark rather than to the
plugin. The first is pipeline depth. Earlier OPENDS measurements ran nixlbench
at `--pipeline_depth 1`, which allows one request in flight at a time and hides
most of what the async path does. The second is the GPU power state: a storage
benchmark that never launches a kernel looks idle to the NVIDIA driver, which
downclocks the PCIe link partway through a run. That artifact is large, it is
history dependent within a process, and it is described under Method because
every measurement here depends on having removed it.

The plugin's own tunables matter less. Thread count is worth a factor of four
below 16 KiB and costs a third above it, so it needs to match the workload.
Queue depth, the idle spin window and the alignment hint were all swept and all
of them are already at a good value by default.

A later section, Multiple devices, repeats a smaller sweep on a second host
whose OpenDS group holds four drives. There the plugin reads at 40.3 GB/s,
against about 45.2 GB/s of aggregate peer to peer bandwidth the platform
allows, and the tunable that matters becomes the number of drives the files are
spread over.

## Test system

One host, `swissknife`, running Ubuntu 24.04.4 with a custom `6.8.12-dmabuf`
kernel booted with `iommu=off`, which is what makes GPUDirect and dma-buf peer
to peer work here. Twelve CPU threads, CUDA 12.8.

The GPU is an NVIDIA RTX 2000 Ada Generation with 16 GiB of device memory and
driver 580.159.03. Resizable BAR is enabled in firmware, so BAR1 covers all of
VRAM.

The drive is a Samsung 990 PRO at PCI address `0000:01:00.0`, linked at
16 GT/s x4, that is PCIe Gen4 x4. It is not the boot disk. Its raw link rate is
about 7.88 GB/s, and about 7.4 GB/s survives protocol overhead, which is the
ceiling every backend in this report converges on for large blocks.

## Storage stacks

The two stacks are mutually exclusive on this host, because they need the drive
bound to different drivers.

For OPENDS with the `aisio` backend the drive is bound to `uio_pci_generic`,
`homid` serves it, and `qublk` exposes it as `/dev/ublkb0`, which carries an XFS
filesystem mounted at `/mnt/datasets`. I/O reaches VRAM by NVMe peer to peer
over PCIe, without a host bounce.

For GDS and for a kernel-driver control the drive is bound to the in-tree
`nvme` driver, with the same XFS filesystem on `/dev/nvme0n1`.

The POSIX backend was measured on the first stack, so it shares the ublk data
path with OPENDS. POSIX cannot register device memory, so it ran against host
DRAM while OPENDS ran against VRAM. That difference is a confound wherever the
two are compared, and it is why the GDS runs on the second stack matter: GDS
reads into VRAM, so it is the like-for-like control.

## Method

Every number comes from `nixlbench` reading a 2 GiB file at
`/mnt/datasets/nixlbench/opends_seed_0`, with `--storage_enable_direct 1` and
`--op_type READ`. Writes were out of scope. The buffer size was 2 GiB
throughout.

The two knobs that set concurrency are `--start_batch_size` and
`--pipeline_depth`. nixlbench keeps `pipeline_depth` requests in flight, each
carrying `batch_size` descriptors, so the descriptors in flight are the product
of the two. Where the tables below say "in flight" they mean that product, and
where a row compares configurations at equal descriptors in flight it reports
the best split of the two.

One trap is worth recording. Above `LARGE_BLOCK_SIZE`, which is 1 MiB,
nixlbench divides `--num_iter` by `--large_blk_iter_ftr`, which defaults to 16.
A deep pipeline then silently exceeds the remaining iteration count, gets capped
to it, and the run aborts because the descriptor count is no longer divisible by
the capped depth. These runs used `--num_iter 1024 --large_blk_iter_ftr 4` to
stay clear of it.

### Repeatability

The block size ladder was run three times back to back in the settled
configuration, one I/O thread, batch 8, depth 4. Read rates in GB/s and the
spread as a percentage of the largest of the three:

| Block | Run 1 | Run 2 | Run 3 | Spread |
|-------|-------|-------|-------|--------|
| 4K    | 1.52  | 1.20  | 1.21  | 21.2%  |
| 8K    | 3.04  | 2.94  | 2.93  | 3.7%   |
| 16K   | 5.99  | 5.93  | 5.95  | 1.0%   |
| 32K   | 6.70  | 6.88  | 6.76  | 2.6%   |
| 64K   | 4.92  | 4.94  | 4.77  | 3.5%   |
| 128K  | 5.88  | 5.92  | 5.89  | 0.6%   |
| 256K  | 6.18  | 6.22  | 6.17  | 0.8%   |
| 512K  | 6.43  | 6.42  | 6.40  | 0.4%   |
| 1M    | 6.63  | 6.64  | 6.63  | 0.1%   |
| 2M    | 6.63  | 6.63  | 6.63  | 0.1%   |
| 4M    | 7.12  | 7.13  | 7.12  | 0.1%   |
| 8M    | 7.27  | 7.28  | 7.28  | 0.1%   |
| 16M   | 7.37  | 7.36  | 7.36  | 0.1%   |

At 1 MiB and above the numbers repeat to within 0.1 percent, so differences of
a few percent in the tables below are real. At 4 KiB the spread reaches 21
percent, and small block results should be read as approximate.

### GPU power management

The NVIDIA driver counts kernel execution as GPU activity. Peer-to-peer DMA
from an NVMe drive into VRAM does not count, so a storage benchmark that never
launches a kernel looks idle to it. After about 17 seconds of that the driver
drops the GPU to P5 and then to P8, and the PCIe link follows it down to Gen2
and then to Gen1.

This is easy to mistake for a backend defect. It first appeared here as a
reproducible collapse to 1.82 GB/s partway through a run, with average and 99th
percentile transfer times coinciding at 36.93 ms per 64 MiB, identical to five
significant figures across one, two, four and eight I/O threads. That figure is
64 MiB across a Gen1 x8 link, not a queueing problem. Sampling `nvidia-smi`
once a second through a four step batch ladder shows the transition directly:

| Elapsed | Ladder step         | pstate | PCIe link |
|---------|---------------------|--------|-----------|
| 0-17 s  | batch 8, 16 and 32  | P2     | Gen4 x8   |
| 18-20 s | batch 64            | P5     | Gen2 x8   |
| 21-32 s | batch 64            | P8     | Gen1 x8   |

Locking the clocks removes it. Locking the graphics clock alone stops the drop
to P8 but not the drop to P5, so the affected step recovers only part way.
Locking the memory clock as well holds the link at Gen4 x8 for the whole run.
The same ladder, 1 MiB blocks at depth 1 with one I/O thread, under the three
settings, in GB/s:

| Clocks                | batch 8 | batch 16 | batch 32 | batch 64 |
|-----------------------|---------|----------|----------|----------|
| Unlocked              | 5.94    | 6.36     | 6.71     | 3.40     |
| Graphics locked       | 5.95    | 6.35     | 6.66     | 5.11     |
| Graphics and memory   | 5.94    | 6.34     | 6.63     | 6.71     |

The 99th percentile transfer time for the batch 64 step tracks the link
generation exactly: 36.9 ms unlocked, 18.5 ms with the graphics clock locked,
10.9 ms with both locked.

Every number in this report was measured with both clocks locked:

```
sudo nvidia-smi -pm 1
sudo nvidia-smi -lgc 2130
sudo nvidia-smi -lmc 6801
```

Any comparison of GPUDirect storage backends made without this is measuring the
driver's idle timer as much as it is measuring the backend, and the error is
history dependent within a process, so it falls on whichever configuration
happens to run late.

## Results

### Block size

Each column is one configuration swept across block sizes in a single process.
`d1b1` is one request of one descriptor in flight, the shape earlier reports
used. `d4b8` is four requests of eight descriptors, so 32 descriptors in
flight. Read rates in GB/s.

| Block | OPENDS t1 d1b1 | OPENDS t1 d4b8 | OPENDS t8 d1b1 | OPENDS t8 d4b8 | POSIX d1b1 | POSIX d4b8 |
|-------|----------------|----------------|----------------|----------------|------------|------------|
| 4K    | 0.42           | 1.21           | 0.04           | 4.79           | 0.34       | 2.09       |
| 8K    | 0.79           | 2.98           | 0.08           | 7.38           | 0.65       | 3.92       |
| 16K   | 1.55           | 5.99           | 0.17           | 7.04           | 1.14       | 7.19       |
| 32K   | 2.64           | 6.83           | 0.32           | 7.07           | 1.85       | 6.26       |
| 64K   | 3.87           | 5.47           | 0.63           | 5.45           | 2.67       | 4.78       |
| 128K  | 5.11           | 5.88           | 1.08           | 5.24           | 3.47       | 5.29       |
| 256K  | 6.06           | 6.16           | 1.86           | 4.97           | 4.00       | 4.95       |
| 512K  | 6.68           | 6.43           | 3.32           | 4.96           | 4.43       | 5.75       |
| 1M    | 5.64           | 6.65           | 3.84           | 5.15           | 4.44       | 6.64       |
| 2M    | 4.68           | 6.64           | 4.13           | 4.93           | 4.18       | 3.31       |
| 4M    | 5.13           | 7.15           | 4.91           | 5.15           | 4.77       | 5.04       |
| 8M    | 5.95           | 7.28           | 5.86           | 4.92           | 5.52       | 6.42       |
| 16M   | 6.26           | 7.36           | 6.22           | 4.92           | 6.15       | 6.45       |

Two things stand out. The plugin needs concurrency more than it needs large
blocks: at 32 KiB with 32 descriptors in flight it already reads at 6.83 GB/s,
while a single descriptor at a time does not reach that rate at any block size
in the sweep. And I/O threads only help small blocks. At 8 KiB, eight threads
turn 2.98 GB/s into 7.38; from 64 KiB upward they cost throughput, because a
single thread already keeps the drive busy and the extra workers only split the
queue.

The dip in the middle of the `d4b8` columns, worst at 64 KiB, is reproducible
and is not specific to OPENDS. POSIX shows it in the same place. Its cause is
identified in the next section: at these block sizes a wide batch is what hurts,
and this ladder holds the batch at eight while the block size grows.

### Concurrency and I/O threads

The same total work, split different ways. Each row is a fixed number of
descriptors in flight; each cell is the best rate over the batch and depth
splits that produce it. `OPENDS tN` is `OPENDS_AISIO_IO_THREADS=N`.

**4K block**

| In flight | OPENDS t1 | OPENDS t2 | OPENDS t4 | OPENDS t8 | POSIX |
|-----------|-----------|-----------|-----------|-----------|-------|
| 1         | 0.41      | 0.44      | 0.07      | 0.04      | 0.34  |
| 2         | 0.79      | 0.82      | 0.78      | 0.74      | 0.71  |
| 4         | 0.98      | 1.49      | 1.57      | 1.52      | 1.23  |
| 8         | 1.10      | 1.90      | 2.69      | 2.77      | 1.61  |
| 16        | 1.43      | 2.18      | 3.40      | 3.80      | 2.02  |
| 32        | 1.51      | 2.79      | 4.61      | 5.21      | 2.20  |
| 64        | 1.54      | 2.93      | 5.11      | 5.87      | 2.30  |
| 128       | 1.56      | 2.97      | 5.59      | 6.84      | 2.33  |
| 256       | 1.56      | 3.01      | 5.06      | 5.92      | 2.33  |
| 512       | 1.56      | 3.00      | 4.81      | 4.87      | 2.33  |

At 4 KiB the drive is limited by operation rate rather than bandwidth, and I/O
threads are what raise it. One thread stops at 1.56 GB/s no matter how deep the
queue. Eight threads reach 6.84 GB/s at 128 descriptors in flight and then fall
back, which is the point where the workers start contending rather than
helping. POSIX on the same device does not exceed 2.33 GB/s, so the aisio path
is worth about a factor of three here.

**64K block**

| In flight | OPENDS t1 | OPENDS t2 | OPENDS t4 | OPENDS t8 | POSIX |
|-----------|-----------|-----------|-----------|-----------|-------|
| 1         | 3.61      | 3.74      | 2.42      | 0.61      | 2.68  |
| 2         | 6.92      | 6.90      | 6.74      | 3.08      | 4.66  |
| 4         | 7.44      | 7.44      | 7.20      | 7.11      | 7.17  |
| 8         | 7.43      | 7.43      | 7.23      | 7.25      | 7.20  |
| 16        | 7.21      | 7.23      | 7.25      | 7.28      | 7.17  |
| 32        | 6.64      | 6.25      | 5.43      | 5.96      | 6.96  |
| 64        | 5.44      | 4.64      | 4.65      | 4.61      | 5.46  |
| 128       | 6.17      | 4.89      | 4.87      | 4.87      | 5.64  |
| 256       | 6.24      | 4.95      | 4.93      | 4.93      | 5.77  |
| 512       | 6.56      | 4.91      | 4.40      | 4.66      | 6.62  |

At 64 KiB the picture inverts. A single I/O thread reaches the link ceiling of
7.44 GB/s with four descriptors in flight, and no thread count beats it. Beyond
16 descriptors in flight every backend loses ground, which is easier to read in
the unaggregated grid. For one I/O thread, in GB/s, with batch down the side and
depth across:

| batch \ depth | 1    | 2    | 4    | 8    |
|---------------|------|------|------|------|
| 1             | 3.61 | 6.92 | 7.44 | 7.43 |
| 2             | 4.47 | 7.19 | 7.22 | 7.21 |
| 4             | 5.10 | 7.22 | 7.16 | 6.64 |
| 8             | 5.40 | 6.42 | 4.76 | 4.82 |
| 16            | 4.61 | 4.83 | 5.44 | 6.17 |
| 32            | 3.88 | 5.30 | 5.92 | 6.24 |
| 64            | 4.55 | 5.99 | 6.24 | 6.56 |

Depth and batch are not interchangeable at this block size. Any batch of four
or fewer at depth two or more reaches 7.2 GB/s or better; a batch of eight or
more never does, whatever the depth. POSIX has the same shape, reaching 7.20 at
batch 2 depth 4 and never exceeding 6.62 at batch 8 or wider, so this is a
property of the benchmark's descriptor lists or of the device queue rather than
of OPENDS.

**1M block**

| In flight | OPENDS t1 | OPENDS t2 | OPENDS t4 | OPENDS t8 | POSIX |
|-----------|-----------|-----------|-----------|-----------|-------|
| 1         | 5.67      | 3.91      | 3.65      | 3.79      | 4.40  |
| 2         | 4.90      | 5.37      | 5.05      | 5.12      | 5.05  |
| 4         | 5.45      | 5.65      | 5.68      | 5.57      | 5.27  |
| 8         | 5.91      | 5.45      | 5.61      | 5.85      | 6.23  |
| 16        | 6.38      | 5.77      | 5.82      | 5.92      | 6.40  |
| 32        | 6.64      | 5.71      | 5.89      | 5.91      | 6.63  |
| 64        | 6.71      | 5.49      | 5.67      | 5.86      | 6.68  |
| 128       | 7.14      | 4.92      | 5.11      | 5.00      | 6.64  |
| 256       | 7.29      | 4.92      | 4.92      | 5.00      | 6.50  |
| 512       | 7.37      | 4.91      | 4.92      | 4.92      | 6.47  |

At 1 MiB one I/O thread is best at every level of concurrency past two, and it
is the only configuration that keeps improving to the end of the sweep, peaking
at 7.37 GB/s. POSIX on the same ublk stack plateaus at about 6.65 GB/s from 16
descriptors in flight onward, but POSIX on the kernel nvme stack reaches 7.35,
so that gap is the ublk path rather than the backend. More than one I/O thread
settles near 4.9 GB/s.

### Backend comparison

OPENDS and `POSIX ublk` were measured on the HOMI/qublk stack; GDS, GDS_MT and
`POSIX nvme` on the kernel nvme stack. POSIX appears in both columns and is the
only backend that runs on both, so the two POSIX columns bound how much of any
difference belongs to the stack rather than to the backend. OPENDS, GDS and
GDS_MT read into VRAM; POSIX reads into DRAM, because it cannot register device
memory.

Best rate over all batch and depth splits at each level of concurrency, GB/s.
`GDS` is the batch cuFile backend, `GDS_MT N` is the thread pool backend with N
threads, `OPENDS tN` is `OPENDS_AISIO_IO_THREADS=N`. These were two plugins when
the sweep ran. Upstream commit `3a7cf956` has since put both engines in
`src/plugins/cuda_gds`, where `GDS` selects between them with `mode=batch` and
`mode=mt` and `GDS_MT` remains as a compatibility name, so the two columns now
name one plugin in two modes.

**4K block**

| In flight | OPENDS t1 | OPENDS t8 | GDS  | GDS_MT 1 | GDS_MT 4 | GDS_MT 8 | POSIX ublk | POSIX nvme |
|-----------|-----------|-----------|------|----------|----------|----------|------------|------------|
| 1         | 0.41      | 0.04      | 0.06 | 0.24     | 0.25     | 0.22     | 0.34       | 0.47       |
| 2         | 0.79      | 0.74      | 0.33 | 0.20     | 0.41     | 0.35     | 0.71       | 0.80       |
| 4         | 0.98      | 1.52      | 0.52 | 0.19     | 0.73     | 0.65     | 1.23       | 1.05       |
| 8         | 1.10      | 2.77      | 1.27 | 0.19     | 0.75     | 1.16     | 1.61       | 1.57       |
| 16        | 1.43      | 3.80      | 1.45 | 0.19     | 0.75     | 1.31     | 2.02       | 1.83       |
| 32        | 1.51      | 5.21      | 1.44 | 0.19     | 0.76     | 1.32     | 2.20       | 1.99       |
| 64        | 1.54      | 5.87      | 1.45 | 0.19     | 0.77     | 1.32     | 2.30       | 2.04       |
| 128       | 1.56      | 6.84      | 1.45 | 0.19     | 0.77     | 1.32     | 2.33       | 2.08       |
| 256       | 1.56      | 5.92      | -    | 0.08     | 0.64     | 0.97     | 2.33       | 2.09       |
| 512       | 1.56      | 4.87      | -    | 0.06     | 0.18     | 0.38     | 2.33       | 2.08       |

**64K block**

| In flight | OPENDS t1 | OPENDS t8 | GDS  | GDS_MT 1 | GDS_MT 4 | GDS_MT 8 | POSIX ublk | POSIX nvme |
|-----------|-----------|-----------|------|----------|----------|----------|------------|------------|
| 1         | 3.61      | 0.61      | 0.92 | 2.36     | 2.32     | 2.06     | 2.68       | 3.36       |
| 2         | 6.92      | 3.08      | 2.98 | 2.11     | 3.75     | 3.55     | 4.66       | 6.36       |
| 4         | 7.44      | 7.11      | 4.03 | 2.07     | 7.14     | 6.56     | 7.17       | 7.19       |
| 8         | 7.43      | 7.25      | 7.26 | 2.04     | 7.18     | 7.32     | 7.20       | 7.21       |
| 16        | 7.21      | 7.28      | 5.91 | 0.53     | 6.91     | 7.05     | 7.17       | 7.21       |
| 32        | 6.64      | 5.96      | 5.01 | 0.52     | 2.31     | 3.45     | 6.96       | 7.02       |
| 64        | 5.44      | 4.61      | 5.06 | 0.59     | 1.82     | 3.15     | 5.46       | 5.51       |
| 128       | 6.17      | 4.87      | 5.59 | 0.63     | 1.54     | 2.54     | 5.64       | 6.49       |
| 256       | 6.24      | 4.93      | -    | 0.64     | 1.63     | 2.49     | 5.77       | 6.48       |
| 512       | 6.56      | 4.66      | -    | 0.65     | 1.62     | 2.55     | 6.62       | 6.03       |

**1M block**

| In flight | OPENDS t1 | OPENDS t8 | GDS  | GDS_MT 1 | GDS_MT 4 | GDS_MT 8 | POSIX ublk | POSIX nvme |
|-----------|-----------|-----------|------|----------|----------|----------|------------|------------|
| 1         | 5.67      | 3.79      | 4.69 | 4.57     | 4.46     | 4.47     | 4.40       | 4.85       |
| 2         | 4.90      | 5.12      | 5.68 | 3.48     | 5.56     | 5.66     | 5.05       | 5.67       |
| 4         | 5.45      | 5.57      | 5.62 | 3.42     | 5.58     | 5.67     | 5.27       | 5.57       |
| 8         | 5.91      | 5.85      | 5.63 | 3.28     | 5.63     | 5.54     | 6.23       | 6.54       |
| 16        | 6.38      | 5.92      | 6.00 | 3.06     | 5.89     | 5.88     | 6.40       | 6.49       |
| 32        | 6.64      | 5.91      | 6.58 | 2.98     | 6.77     | 6.54     | 6.63       | 6.79       |
| 64        | 6.71      | 5.86      | 6.63 | 2.94     | 6.67     | 6.58     | 6.68       | 6.72       |
| 128       | 7.14      | 5.00      | 7.00 | 3.13     | 6.87     | 6.71     | 6.64       | 7.15       |
| 256       | 7.29      | 5.00      | -    | 3.11     | 7.43     | 6.69     | 6.50       | 7.30       |
| 512       | 7.37      | 4.92      | -    | 3.08     | 7.44     | 6.35     | 6.47       | 7.35       |

The empty GDS cells are not omissions. The batch cuFile backend hangs at 256 or
more descriptors in flight, at every block size tested, with no CPU and no I/O
activity, and it does not respond to SIGTERM. Those runs had to be killed.

Collecting the peaks:

| Block | OPENDS best              | GDS  | GDS_MT best      | POSIX nvme |
|-------|--------------------------|------|------------------|------------|
| 4K    | 6.84 (t8, 128 in flight) | 1.45 | 1.32 (8 threads) | 2.09       |
| 64K   | 7.44 (t1, 4 in flight)   | 7.26 | 7.32 (8 threads) | 7.21       |
| 1M    | 7.37 (t1, 512 in flight) | 7.00 | 7.44 (4 threads) | 7.35       |

At 64 KiB and 1 MiB every backend converges on the drive, and the differences
between them are within a few percent of the 7.4 GB/s ceiling. There is no
useful ranking there: the device is the bottleneck, not the software.

The 4 KiB row is where they separate. OPENDS with eight I/O threads reads at
6.84 GB/s, which is 4.7 times the best cuFile result and 3.3 times POSIX. This
is the case where per-operation cost dominates, and it is the one that
distinguishes the backends.

GDS_MT with a single thread is the weakest configuration measured anywhere. It
does not exceed 0.24 GB/s at 4 KiB and falls to 0.52 GB/s at 64 KiB beyond 16
descriptors in flight, below its own single-descriptor rate.

Every GDS and GDS_MT run in this sweep, 42 of them, terminated with SIGSEGV
after printing its results; `timeout` reported "the monitored command dumped
core". The reported rates are believed sound because the crash follows the
measurement, but the plugins are not clean on exit here. Every POSIX run exited
zero.

### Pipeline depth

Depth and batch size both raise the number of descriptors in flight, but they do
it differently. Batch size widens one request; depth allows the next request to
be submitted before the previous one completes. At depth 1 the device queue
empties at every iteration boundary, between the completion of one request and
the submission of the next.

Holding descriptors in flight constant at 64 and varying only the split, with
one I/O thread and the default idle spin window:

| Block | depth 1 | depth 2 | depth 4 | depth 8 |
|-------|---------|---------|---------|---------|
| 4K    | 1.30    | 1.54    | 1.35    | 1.24    |
| 64K   | 4.64    | 5.29    | 5.42    | 5.28    |
| 1M    | 6.71    | 6.63    | 6.66    | 6.65    |

At a fixed 64 descriptors in flight the depth split is worth 18 percent at
4 KiB, 17 percent at 64 KiB, and nothing at 1 MiB, where a batch of 64
one-mebibyte descriptors is already large enough that the gap between requests
does not matter.

The cost of depth 1 is much larger when the batch is small as well, which is the
case that earlier OPENDS reports measured. One descriptor at a time reads at
3.87 GB/s at 64 KiB and 0.42 GB/s at 4 KiB, against 7.44 and 1.56 for the best
split at those block sizes.

### Idle spin window

`OPENDS_AISIO_IDLE_SPIN_US` sets how long an aisio worker spins before it
sleeps. Its effect is a direct measure of how often the worker's queue runs dry,
so it doubles as a diagnostic. All rows hold 64 descriptors in flight.

**4K block, constant 64 descriptors in flight**

| Config         | depth 1 | depth 2 | depth 4 | depth 8 |
|----------------|---------|---------|---------|---------|
| t1 spin=0us    | 0.72    | 1.53    | 1.34    | 1.23    |
| t1 spin=200us  | 1.30    | 1.54    | 1.35    | 1.24    |
| t1 spin=2000us | 1.30    | 1.46    | 1.35    | 1.23    |
| t8 spin=0us    | 1.32    | 1.53    | 1.52    | 1.51    |
| t8 spin=200us  | 4.09    | 5.39    | 5.68    | 5.54    |
| t8 spin=2000us | 4.11    | 5.42    | 5.72    | 5.72    |

**64K block, constant 64 descriptors in flight**

| Config         | depth 1 | depth 2 | depth 4 | depth 8 |
|----------------|---------|---------|---------|---------|
| t1 spin=0us    | 3.54    | 5.30    | 5.43    | 4.68    |
| t1 spin=200us  | 4.64    | 5.29    | 5.42    | 5.28    |
| t1 spin=2000us | 4.75    | 5.28    | 5.46    | 4.81    |
| t8 spin=0us    | 3.03    | 4.24    | 4.40    | 4.50    |
| t8 spin=200us  | 3.49    | 4.20    | 4.38    | 4.53    |
| t8 spin=2000us | 3.46    | 4.20    | 4.38    | 4.81    |

**1M block, constant 64 descriptors in flight**

| Config         | depth 1 | depth 2 | depth 4 | depth 8 |
|----------------|---------|---------|---------|---------|
| t1 spin=0us    | 6.57    | 6.64    | 6.64    | 6.65    |
| t1 spin=200us  | 6.71    | 6.63    | 6.66    | 6.65    |
| t1 spin=2000us | 6.71    | 6.64    | 6.63    | 6.66    |
| t8 spin=0us    | 5.71    | 5.01    | 5.05    | 6.10    |
| t8 spin=200us  | 5.71    | 4.94    | 5.06    | 5.69    |
| t8 spin=2000us | 5.70    | 4.92    | 5.29    | 5.32    |

With one I/O thread the window matters only at depth 1, and there it is worth
between 2 and 80 percent depending on block size. From depth 2 upward, spin 0
and spin 200 are within the run to run spread of each other at every block size,
which is the expected signature of a queue that never runs dry. This is the
evidence that the async path is genuinely pipelined once the benchmark allows
more than one request in flight.

With eight I/O threads the window matters at every depth, and at 4 KiB turning
it off costs a factor of 3.6 even at depth 8. The reason is that aisio
round-robins operations across workers, so a queue that is deep in aggregate is
shallow per worker. Raising the window from 200 us to 2000 us changed nothing
outside the run to run spread anywhere in the sweep, so the default is adequate.

### Queue depth and the alignment hint

`OPENDS_AISIO_QUEUE_DEPTH` sets the xnvme queue depth of each aisio I/O worker,
not an aggregate across them. It defaults to 512. Sweeping it at the best split
for each block size, in GB/s:

| Queue depth | 4K, t8, 128 in flight | 64K, t1, 4 in flight | 1M, t1, 512 in flight |
|-------------|-----------------------|----------------------|-----------------------|
| 8           | 6.93                  | 7.43                 | 7.35                  |
| 32          | 6.14                  | 7.43                 | 7.36                  |
| 128         | 6.27                  | 7.43                 | 7.37                  |
| 512         | 6.27                  | 7.43                 | 7.36                  |

The 4 KiB column moves more than the other two, but by less than the run to run
spread at that block size. Eight slots per worker already hold the drive at its
ceiling, so there is nothing to gain by raising the default and nothing lost by
it.

The rest of the accepted range is not usable here. The library accepts values up
to 4096, but every value above the default of 512 fails at driver open with
`aisio: workers_setup failed`, which reaches NIXL as
`opends_driver_open failed: device driver API error` and a backend that does not
initialise. 513, 640, 768, 1023, 1024, 2048, 3072 and 4096 all fail; 512 and
below all work. The default is therefore also the maximum on this drive.

`OPENDS_AISIO_ASSUME_ALIGNED_ONLY` tells aisio that no transfer will need a
bounce buffer for an unaligned head or tail. It has no measurable effect on
this workload. Three repeats of each cell, mean read rate in GB/s, batch 16 at
depth 8:

| Block | t1 off | t1 on | t8 off | t8 on |
|-------|--------|-------|--------|-------|
| 4K    | 1.43   | 1.41  | 6.23   | 6.21  |
| 16K   | 5.20   | 5.24  | 2.71   | 2.67  |
| 64K   | 6.23   | 6.27  | 4.74   | 4.66  |

Every difference is under 2 percent and none has a consistent sign. That is what
the code predicts: the hint changes the gate mechanism on the stream API and
makes unaligned operations fail rather than bounce, and the NIXL plugin uses the
async API with block-aligned offsets and sizes, so it never reaches either path.
It would matter for a caller that issues unaligned I/O, which nixlbench does
not.

### Multiple devices

Everything above is one drive on `swissknife`. This section is a separate
measurement, on a different host, of what the plugin does when the OpenDS group
holds more than one drive. It uses OpenDS at `e510e70` on branch
`feat/multi-device` of `fmma/opends-fork`.

The host is `smrc`: four NVMe SSDs, an NVIDIA H100, Ubuntu 26.04, CUDA 13.3.
The drives share a firmware defect that gives them all the same subsystem NQN
and controller id, so the kernel `nvme` driver keeps only one of them. OpenDS
does not care, because homi addresses each controller by PCI BDF. A `homi`
server owns the four controllers in userspace, `qublk` re-exports each one as a
`ublk` block device with an XFS mount, and `xal-server` publishes the extent
index of each mount over shared memory. The NIXL plugin joins that group as a
secondary through `xnvme_mproc_get_info`, so it inherits all four devices at
once and no parameter names a device.

The device count is a property of the group, so the way to vary it from the
benchmark side is where the files sit. Every run below reads four files with
`--op_type READ --initiator_seg_type VRAM --storage_enable_direct 1`. The
1 device column puts all four files on one mount; the 4 device column puts one
file on each. Thread count, block size and buffer count are the same in both.

Reads scale with the number of drives, and the scaling gets better as the
initiator offers more concurrency. At 1 MiB with `OPENDS_AISIO_IO_THREADS=4`:

| nixlbench threads | 1 device (GB/s) | 4 devices (GB/s) |
| --- | --- | --- |
| 4 | 10.33 | 20.46 |
| 8 | 11.59 | 31.00 |
| 16 | 12.43 | 40.33 |

Four devices are worth 2.0x at four threads and 3.2x at sixteen. One device
stops scaling after four threads and only pays in latency: average latency goes
from 406 us to 1350 us between four and sixteen threads for 20 percent more
throughput. Four devices absorb the same threads, reaching 416 us at sixteen
threads, which is where the 40.3 GB/s comes from.

The block size ladder shows the same shape at four threads:

| block size | 1 device (GB/s) | 4 devices (GB/s) |
| --- | --- | --- |
| 64 KiB | 5.81 | 6.58 |
| 256 KiB | 6.76 | 21.04 |
| 1 MiB | 10.55 | 19.83 |
| 4 MiB | 12.04 | 35.45 |

At 64 KiB the spread buys almost nothing, because four threads at 64 KiB do not
keep one drive busy, let alone four. From 256 KiB up the second, third and
fourth drive start to count.

The aisio worker count matters less than the device count. At four devices,
1 MiB and eight nixlbench threads, four aisio threads read at 30.13 GB/s and
eight at 31.22. Sixteen failed to create the backend at all
(`NIXL_ERR_BACKEND`); the cause was not investigated.

Every point in the three tables above ran at nixlbench's defaults for
`--start_batch_size`, `--max_batch_size` and `--pipeline_depth`, which are all
1. In-flight requests therefore equalled the thread count, so the tables
understate the stack and measure the drive count more than the plugin. Raising
batch and depth took 1 MiB on four devices from 41.2 to 45.0 GB/s. The `aisio`
project puts the aggregate NVMe to H100 P2P ceiling on this host class at
45.2 GB/s, so with enough requests in flight the plugin reaches that ceiling at
1 MiB.

These runs are weaker evidence than the `swissknife` ones. Each point was
measured once, with no repeatability statistics, against a homi stack that was
already running and shared with other work. The GPU clock state was sampled
once mid-sweep, at P0 and PCIe Gen5 x16, rather than monitored throughout, and
the drives' PCIe link generation was not checked at all.

### Small blocks on four devices

At 1 MiB the plugin reaches the platform ceiling. At 4 KiB it does not come
close.

Raising batch and depth off their defaults took 4 KiB from 0.94 to 3.71 GB/s,
and widening the batch to 512 reached 5.8 GB/s, about 1.4M IOPS. Past that
nothing on the NIXL side moved it. Pipeline depth 4 and 8 were identical,
`OPENDS_AISIO_QUEUE_DEPTH` from 8 to 512 stayed inside the 11 percent run to run
spread, nixlbench threads from 4 to 32 spanned 4.86 to 5.48 GB/s, and batch 512
and 1024 were the same. Every one of those runs used about 10 percent of the
96 cores, the same as the 1 MiB run doing 45 GB/s, so the initiator was not CPU
bound.

A standalone harness that calls `opends_async_read` directly, with no NIXL in
the process, peaks at 1.46M IOPS and 5.97 GB/s. The plugin reaches 1.4M and
5.8 GB/s. The two agree inside the run to run spread, so NIXL and nixlbench cost
nothing measurable here and the ceiling belongs to OpenDS. For scale, the
`aisio` project reports 45.2 GB/s payload at 4 KiB on this host class with four
devices, one CPU thread and queue depth 128, which is 11.0M IOPS. OpenDS is
about 7.5x short of that.

The scaling shape points at the one driver-wide `submit_lock` that
`submit_async_op` takes in `opends_aisio.c`. A single submitting thread is
already near peak because the lock is uncontended, more threads make it worse,
more requests in flight change nothing, and 1 MiB is unaffected because
45 GB/s there is only 43K operations per second. The lock was not profiled, so
this is inference from the scaling shape and not a measurement.

## Configuration guidance

Lock the GPU clocks before measuring anything that reads into VRAM. Without
that the driver drops the PCIe link partway through a run and the result is a
function of how long the process has been alive.

Keep more than one request in flight. nixlbench defaults `--start_batch_size`,
`--max_batch_size` and `--pipeline_depth` to 1, which leaves only one request
per thread outstanding and costs about 35 percent at 1 MiB and 6x at 4 KiB.
Depth 1 costs 17 to 18 percent at 64 KiB
and below even when the batch is wide, and far more when the batch is narrow as
well: one descriptor at a time reads at 3.87 GB/s at 64 KiB where the best split
reads at 7.44. Depth 2 captures most of it and depth 4 the rest.

Keep the batch narrow at moderate block sizes. At 64 KiB any batch of four or
fewer at depth two or more reaches 7.2 GB/s, and no batch of eight or more
reaches it at any depth. At 1 MiB the opposite holds and a wide batch is what
scales, to 7.37 GB/s at batch 64 depth 8.

On a single device, leave `OPENDS_AISIO_IO_THREADS` at 1 unless the workload is
dominated by blocks of 16 KiB or smaller. One thread reaches the link ceiling at
every block size from 32 KiB up, and extra threads cost up to a third there.
Below 16 KiB the relationship inverts and eight threads are worth a factor of
four.

With more than one device the worker count has a floor, and the best value above
that floor depends on the block size. Fewer workers than devices fails to open
the backend, and so does sixteen workers over four devices. Bandwidth then wants
two workers per device and IOPS wants one: at 1 MiB eight workers over four
drives reach the 45.2 GB/s platform ceiling, but at 4 KiB eight workers give
0.67M IOPS where four give 1.46M.

Spread the files over the mounts when the group holds several devices, and give
the initiator enough threads to use them. Four drives were worth 2.0x at four
threads and 3.2x at sixteen; with all the files on one mount the extra threads
bought 20 percent and tripled the latency.

Leave `OPENDS_AISIO_IDLE_SPIN_US` at its default of 200. Raising it to 2000
changed nothing outside the run to run spread. Lowering it to 0 is only safe
with one I/O thread and a pipeline deeper than 1.

Leave `OPENDS_AISIO_QUEUE_DEPTH` at its default of 512. Nothing between 8 and
512 changed the result, on one device or on four, and every value above 512
fails to open the driver on this device.

`OPENDS_AISIO_ASSUME_ALIGNED_ONLY` is free to leave off. It changes nothing for
block-aligned I/O, and turning it on makes an unaligned request fail instead of
bounce.

## Other observations

The aisio path cannot register ordinary host memory on this system.
Registering the benchmark's 2 GiB DRAM buffer fails with
`xnvme_mem_map(...) rc=-5`, so `--initiator_seg_type DRAM` is not usable with
`libopends_aisio` here and every OPENDS number in this report is a read into
VRAM. This is why the POSIX comparison is imperfect and why the cuFile backends
are the control that matters.

The drive never entered thermal throttling. After a full day of continuous
sequential reads its SMART log reported 45 C and 53 C on its two sensors, with
zero seconds of warning temperature time and zero seconds of critical composite
temperature time. Nothing in this report is a thermal effect.

`homid` leaves one `qpair-<pid>.desc` file in `/run/homi` per client process and
never removes it. A sweep of this size accumulated several hundred. The files
are small, so the practical cost is low, but `/run` is tmpfs.

## What was not measured

Writes. Every run in this report is `--op_type READ`.

Multi-GPU. One initiator and one GPU everywhere, including the multi-device
section, which varies the drive count and not the GPU count.

Any hardware other than the one host described above. The 7.4 GB/s ceiling is a
property of a Gen4 x4 link, and every conclusion about where the ceiling sits
would change on a wider link. On this drive most of the block size range is
bottlenecked by the device, so only the 4 KiB results separate the backends.

Block sizes other than 4 KiB, 64 KiB and 1 MiB in the backend comparison. The
comparison holds the block size to those three; only the OPENDS ladder covers
4 KiB to 16 MiB.

`OPENDS_AISIO_CPU_MASK` and `OPENDS_AISIO_BUSY_SPIN` were left at their
defaults. Pinning the I/O workers would be worth measuring on a host with more
cores than this one.

Unaligned I/O. Every request in this report is block aligned in both offset and
size, which is why `OPENDS_AISIO_ASSUME_ALIGNED_ONLY` has nothing to act on
here. The bounce path it disables was not exercised at all.

## Provenance

Measured on 2026-08-21 on `swissknife`, over about three hours of continuous
reads. The GPU clocks were locked for every run reported here; an earlier
sweep taken the same day without the lock was discarded.

NIXL at commit `5c4642cf` on branch `feat/opends-backend`, with uncommitted
changes to the OPENDS plugin under `src/plugins/opends/` and to
`benchmark/nixlbench/`. OpenDS at commit `7d3d299` on branch
`feat/aisio-unaligned-head` of `fmma/opends-fork`.

The multi-device section was measured separately on 2026-09-01 on `smrc`, with
NIXL at commit `d7c9a23a` and OpenDS at commit `e510e70` on branch
`feat/multi-device`. The small block subsection and the concurrency corrections
were measured on the same host on 2026-09-29, with NIXL at commit `c20e5386` and
the same OpenDS commit.
