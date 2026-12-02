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
flags above:

* `--initiator_seg_type VRAM`. aisio DMAs into accelerator memory; registering
  host `malloc` memory fails with `xnvme_mem_map ... rc=-5`.
* A running homi stack. A homi server is the primary of an xNVMe multi-process
  group and holds the userspace NVMe controllers, `qublk` re-exports each one
  as a block device, a filesystem is mounted over it, and `xal-server`
  publishes each mount's extent index over POSIX shared memory. The plugin
  joins the group as a secondary and takes its device set from it, so no
  parameter and no environment variable names a device.
* `OPENDS_AISIO_SHM_ID` matching the group the homi server created. Default 1
  on both sides.
* `OPENDS_AISIO_IO_THREADS` at least as large as the device count. aisio gives
  the workers to the devices round-robin, and driver open fails when a device
  would get none. The default is 2, or the device count when that is larger.
* `OPENDS_AISIO_DEVICE_HEAP_MB` when another process in the group already
  holds a GPU heap. Without one the second `opends_driver_open()` fails with
  `ENOMEM`.
* Files under the mounts the group covers. A registered file binds to the
  device whose extent index resolves its path, so spreading `--filenames`
  across the mounts is what spreads the I/O across devices. nixlbench needs
  one buffer per file, and it makes `--num_threads` times
  `--num_initiator_dev` of them, so raise those together with `--num_files`.

The file no longer has to exist before the stack comes up. `xal-server`
re-indexes as the filesystem changes, and aisio marks the index dirty after a
write, so `nixlbench` can create its own data file and read it back in the same
run.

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

Files should be opened with `O_DIRECT` (path mode: the `direct` flag); the
plugin warns otherwise, since only `libopends_ref` handles buffered files. Read
and write offsets must be LBA-aligned for the `aisio` backend, which reports
`OPENDS_INVALID_VALUE` for an unaligned start offset.

Buffers must be registered before use, as with cuFile. `registerMem()` calls
`opends_buf_register()` so the backend can set up its DMA mappings.

## Notes

`opends_driver_open()` is process-global and rejects a second open, so the
plugin refcounts it across engine instances. Transfers cannot be cancelled once
issued, so `releaseReqH()` waits for the outstanding operations of that request
to finish before freeing the handle. A future is caller-owned storage that has
to keep its address from submit until awaited, so the plugin sizes the vector
once per prepped request and only resizes it while nothing is in flight.
