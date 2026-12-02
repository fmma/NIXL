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

# OpenDS Backend Plugin

Moves data between files and accelerator memory through
[OpenDS](https://github.com/xnvme/opends), a vendor-neutral accelerator direct
storage API that is structurally compatible with NVIDIA cuFile.

The plugin is a local storage backend: `supportsLocal()` is true,
`supportsRemote()` and `supportsNotif()` are false. Supported memory types are
`VRAM_SEG` and `FILE_SEG`. Host memory is not offered, because `libopends_aisio`
cannot map it (`xnvme_mem_map ... rc=-5`).

## Relationship to the GDS plugin

Both plugins target the same transfer shape. The difference is which
implementation performs the I/O. The `GDS` plugin calls cuFile directly; this
plugin calls the OpenDS API, which dispatches to whichever OpenDS backend was
linked:

| OpenDS library | Data path |
| -------------- | --------- |
| `libopends_aisio` | Raw NVMe PCIe P2P DMA into GPU memory (xNVMe upcie-cuda, homi/qublk/xal) |
| `libopends_cufile` | NVIDIA cuFile |
| `libopends_ref` | POSIX `pread`/`pwrite` on host buffers |

## Building

The plugin builds when `opends.h` and one OpenDS backend library are found, and
CUDA is available:

```sh
meson setup build -Dopends_path=/usr/local -Dopends_lib=opends_aisio
```

* `opends_path` - OpenDS install prefix (default `/usr/local/`).
* `opends_lib` - backend library to link. Empty (the default) picks the first of
  `opends_aisio`, `opends_cufile`, `opends_ref` that is present.

CUDA is required for `cudaSetDevice()` during `VRAM_SEG` registration.

## Runtime parameters

Passed as backend parameters at `createBackend()`:

* `num_threads` (default 4) - worker threads for the synchronous fallback path
  only (see below). `0` runs each operation inline on the calling thread, which
  makes `postXfer()` block until the transfer is done. The async path ignores
  this and starts no threads of its own.
* `max_request_size` - largest single OpenDS read or write, in bytes. Larger
  descriptors are split. Defaults to the driver's `max_direct_io_size`, or 16
  MiB if the driver does not report one.

The OpenDS batch API is not used. It is built on the same async primitives the
plugin already drives directly, and its per-batch status has no advantage over
one future per operation.

## Benchmarking

`nixlbench` drives the plugin as a storage backend, with no ETCD needed:

```sh
nixlbench --backend OPENDS --filepath /mnt/storage --storage_enable_direct 1 \
          --opends_num_threads 4
```

`--check_consistency 1` validates the transferred data. On a `READ` run it
expects the benchmark to have created the file itself; pointing it at a file
left behind by an earlier `WRITE` run fails the check for every storage
backend, not just this one.

### With `libopends_aisio`

The aisio backend reaches the drive over PCIe P2P, so a run needs more than the
flags above. This is the stack of OpenDS 0.5.0:

* `--initiator_seg_type VRAM`. aisio moves data between the drive and
  accelerator memory by DMA; registering host `malloc` memory fails with
  `xnvme_mem_map ... rc=-5`.
* A running homi stack. A homi server is the primary of an xNVMe multi-process
  group and holds the userspace NVMe controller, `qublk` exports the drive as a
  block device, and a filesystem is mounted over it. The group holds one drive.
  The plugin joins the group as a secondary, so no parameter names the device.
* `OPENDS_HOMI_MNT` set to the mount point of that filesystem. The driver does
  not open without it.
* `OPENDS_AISIO_HOMI_ID` matching the group the homi server created. Default 1
  on both sides.
* Files on that filesystem. The registration of a file of another one fails.

The OpenDS README lists the other `OPENDS_AISIO_*` variables. The defaults are
one I/O thread at queue depth 256.

The driver maps a file when it is registered and again after the file's size or
ctime moved, so `nixlbench` can create its data file and read it back in the
same run.

## Transfer path

`postXfer()` submits every operation with `opends_async_read()` or
`opends_async_write()`, one `opends_async_future_t` per operation, and returns
without waiting. `checkXfer()` reads the futures' `done` flags, so a status poll
never blocks. Submission runs on the calling thread, which keeps it on the
thread whose accelerator context OpenDS captured at `opends_driver_open()`.

`libopends_cufile` has no async path, since cuFile offers no stream-free async
primitive to map it onto. The first submit there returns
`OPENDS_ASYNC_NOT_SUPPORTED`, and the plugin then runs every operation through
`opends_sync_read()`/`opends_sync_write()` on `num_threads` worker threads for
the rest of the engine's life. Both paths publish their results through the same
futures, so completion handling is identical.

## File registration

`FILE_SEG` descriptors work in both NIXL registration modes:

* fd-in-`devId`, with `metaInfo` carrying the path.
* Path mode, where `metaInfo` is `<modes>:<path>` and the plugin opens the file.
  See [`src/utils/file/README.md`](../../utils/file/README.md#path-mode-file-registration).
  Each path-mode file needs a unique `devId`.

Files have to be open with `O_DIRECT` (path mode: the `direct` flag). Every
OpenDS library refuses the registration of a descriptor without it.

`libopends_aisio` takes a lease on a file it registers, which adds rules the
other libraries do not have:

* A file is registered once. A second descriptor of the same file, which a
  second path-mode registration of it is, fails.
* A descriptor open for writing needs the file to be open nowhere else. A
  read-only descriptor needs it to be open for writing nowhere.
* The process has to own the file or hold `CAP_LEASE`.
* While the backend exists, the application must not use `SIGRTMIN+7`, nor
  rely on `SIGIO` sent to the process.

A read may start and end anywhere in the file. A write goes from accelerator
memory to the drive by DMA when its range lies in blocks that already hold the
file's data, it starts and ends on an LBA boundary, and the descriptor is open
for reading and writing without `O_APPEND`, `O_DSYNC` or `O_SYNC`. Every other
write, an append among them, goes through the filesystem in the kernel, which
allocates the blocks.

Buffers must be registered before use, as with cuFile. `registerMem()` calls
`opends_buf_register()` so the backend can set up its DMA mappings.

## Notes

`opends_driver_open()` is process-global and rejects a second open, so the
plugin refcounts it across engine instances. Transfers cannot be cancelled once
issued, so `releaseReqH()` waits for the outstanding operations of that request
to finish before freeing the handle. A future is caller-owned storage that has
to keep its address from submit until awaited, so the plugin sizes the vector
once per prepped request and only resizes it while nothing is in flight.
