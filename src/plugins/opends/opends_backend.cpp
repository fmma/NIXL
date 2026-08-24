/*
 * SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */
#include "opends_backend.h"

#include <fcntl.h>
#include <cuda_runtime.h>

#include <algorithm>
#include <exception>
#include <system_error>

#include "common/backend.h"
#include "common/nixl_log.h"
#include "file/file_utils.h"

namespace {

constexpr unsigned DEFAULT_NUM_THREADS = 4;
constexpr size_t DEFAULT_MAX_REQUEST_SIZE = 16 * 1024 * 1024;

size_t
driverMaxDirectIoSize() {
    opends_drv_props_t props = {};
    const opends_error_t err = opends_driver_get_properties(&props);
    if (err.err != OPENDS_SUCCESS) {
        return 0;
    }
    return props.max_direct_io_size;
}

void
warnIfNotDirect(int fd) {
    const int flags = fcntl(fd, F_GETFL);
    if (flags >= 0 && (flags & O_DIRECT) == 0) {
        NIXL_WARN << "OPENDS: fd " << fd
                  << " is not open with O_DIRECT; only the reference opends backend supports "
                     "buffered files";
    }
}

} // namespace

nixlOpendsEngine::nixlOpendsEngine(const nixlBackendInitParams *init_params)
    : nixlBackendEngine(init_params) {
    if (nixl_status_t s = driver_.open(); s != NIXL_SUCCESS) {
        this->initErr = true;
        return;
    }

    unsigned num_threads = DEFAULT_NUM_THREADS;
    try {
        const nixl_b_params_t *custom_params = init_params->customParams;
        num_threads =
            nixl::getBackendParamDefaulted(custom_params, "num_threads", DEFAULT_NUM_THREADS);
        const size_t driver_limit = driverMaxDirectIoSize();
        max_request_size_ = nixl::getBackendParamDefaulted(
            custom_params,
            "max_request_size",
            driver_limit != 0 ? driver_limit : DEFAULT_MAX_REQUEST_SIZE);
    }
    catch (const std::exception &e) {
        NIXL_ERROR << e.what();
        this->initErr = true;
        return;
    }

    if (max_request_size_ == 0) {
        NIXL_ERROR << "OPENDS: max_request_size must be non-zero";
        this->initErr = true;
        return;
    }

    queue_ = std::make_unique<nixl::opends::Queue>(num_threads);
    this->initErr = false;
}

nixl_status_t
nixlOpendsEngine::registerMem(const nixlBlobDesc &mem,
                              const nixl_mem_t &nixl_mem,
                              nixlBackendMD *&out) {
    if (nixl_mem == FILE_SEG) {
        auto resv = path_mode_devids_.reserve(mem.devId, mem.metaInfo);
        if (!resv.ok()) {
            NIXL_ERROR << "OPENDS path-mode requires a unique devId per file (devId=" << mem.devId
                       << " already registered)";
            return NIXL_ERR_INVALID_PARAM;
        }

        std::unique_ptr<nixlOpendsMetadata> md;
        try {
            md = std::make_unique<nixlOpendsMetadata>(mem.devId, mem.metaInfo);
        }
        catch (const std::system_error &e) {
            NIXL_ERROR << "OPENDS path-mode open failed: " << e.what();
            return NIXL_ERR_BACKEND;
        }

        const int fd = md->file_fd.fd();
        warnIfNotDirect(fd);

        if (nixl_status_t s = handles_.acquire(fd, md->handle); s != NIXL_SUCCESS) {
            return s;
        }

        resv.commit();
        out = md.release();
        return NIXL_SUCCESS;
    }

    if (nixl_mem != DRAM_SEG && nixl_mem != VRAM_SEG) {
        return NIXL_ERR_NOT_SUPPORTED;
    }

    if (nixl_mem == VRAM_SEG) {
        if (cudaError_t e = cudaSetDevice(mem.devId); e != cudaSuccess) {
            NIXL_ERROR << "cudaSetDevice returned " << cudaGetErrorString(e) << " for device ID "
                       << mem.devId;
            return NIXL_ERR_BACKEND;
        }
    }

    auto md = std::make_unique<nixlOpendsMetadata>();
    md->type = nixl_mem;

    const opends_error_t err = opends_buf_register(reinterpret_cast<void *>(mem.addr), mem.len, 0);
    if (err.err != OPENDS_SUCCESS) {
        NIXL_ERROR << "opends_buf_register failed for " << mem.len
                   << " bytes: " << nixl::opends::errorString(err);
        return nixl::opends::toNixlStatus(err);
    }

    md->buf_base = reinterpret_cast<void *>(mem.addr);
    md->buf_size = mem.len;
    out = md.release();
    return NIXL_SUCCESS;
}

nixl_status_t
nixlOpendsEngine::deregisterMem(nixlBackendMD *meta) {
    auto *md = static_cast<nixlOpendsMetadata *>(meta);

    if (md->type == FILE_SEG) {
        if (!md->file_fd.path().empty()) {
            path_mode_devids_.release(md->devId);
        }
        handles_.release(md->file_fd.fd());
    } else {
        const opends_error_t err = opends_buf_deregister(md->buf_base);
        if (err.err != OPENDS_SUCCESS) {
            NIXL_WARN << "opends_buf_deregister failed: " << nixl::opends::errorString(err);
        }
    }

    delete md;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlOpendsEngine::resolveFileHandle(const nixlMetaDesc &d, opends_handle_t &fh) {
    const auto *md = static_cast<const nixlOpendsMetadata *>(d.metadataP);
    if (md == nullptr || md->type != FILE_SEG) {
        NIXL_ERROR << "OPENDS: missing FILE_SEG metadata at xfer time";
        return NIXL_ERR_NOT_FOUND;
    }

    fh = md->handle;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlOpendsEngine::prepXfer(const nixl_xfer_op_t &operation,
                           const nixl_meta_dlist_t &local,
                           const nixl_meta_dlist_t &remote,
                           const std::string &remote_agent,
                           nixlBackendReqH *&handle,
                           const nixl_opt_b_args_t *opt_args) const {
    const size_t buf_cnt = local.descCount();
    const size_t file_cnt = remote.descCount();

    if (buf_cnt != file_cnt || (operation != NIXL_READ && operation != NIXL_WRITE)) {
        NIXL_ERROR << "OPENDS: descriptor count mismatch or unsupported operation";
        return NIXL_ERR_INVALID_PARAM;
    }

    if (remote.getType() != FILE_SEG && local.getType() != FILE_SEG) {
        NIXL_ERROR << "OPENDS: only supports I/O between memory (DRAM/VRAM) and file type";
        return NIXL_ERR_INVALID_PARAM;
    }

    const bool is_local_file = local.getType() == FILE_SEG;
    auto req = std::make_unique<nixlOpendsBackendReqH>();

    for (size_t i = 0; i < buf_cnt; i++) {
        const nixlMetaDesc &mem_desc = is_local_file ? remote[i] : local[i];
        const nixlMetaDesc &file_desc = is_local_file ? local[i] : remote[i];

        auto *base_addr = reinterpret_cast<char *>(mem_desc.addr);
        if (base_addr == nullptr) {
            NIXL_ERROR << "OPENDS: null memory address in descriptor " << i;
            return NIXL_ERR_INVALID_PARAM;
        }

        opends_handle_t fh = nullptr;
        if (nixl_status_t s = resolveFileHandle(file_desc, fh); s != NIXL_SUCCESS) {
            return s;
        }

        const size_t total_size = mem_desc.len;
        const auto base_offset = static_cast<off_t>(file_desc.addr);

        for (size_t done = 0; done < total_size;) {
            const size_t request_size = std::min(total_size - done, max_request_size_);

            nixl::opends::Op op;
            op.fh = fh;
            op.addr = base_addr + done;
            op.size = request_size;
            op.file_offset = base_offset + static_cast<off_t>(done);
            op.is_read = operation == NIXL_READ;
            req->ops.push_back(op);

            done += request_size;
        }
    }

    if (req->ops.empty()) {
        NIXL_ERROR << "OPENDS: transfer request is empty";
        return NIXL_ERR_INVALID_PARAM;
    }

    handle = req.release();
    return NIXL_SUCCESS;
}

nixl_status_t
nixlOpendsEngine::postXfer(const nixl_xfer_op_t &operation,
                           const nixl_meta_dlist_t &local,
                           const nixl_meta_dlist_t &remote,
                           const std::string &remote_agent,
                           nixlBackendReqH *&handle,
                           const nixl_opt_b_args_t *opt_args) const {
    auto *req = static_cast<nixlOpendsBackendReqH *>(handle);

    if (req->ops.empty()) {
        NIXL_ERROR << "OPENDS: empty request list";
        return NIXL_ERR_INVALID_PARAM;
    }

    if (req->posted() && req->poll() == NIXL_IN_PROG) {
        NIXL_ERROR << "OPENDS: repost of a request that is still in progress";
        return NIXL_ERR_REPOST_ACTIVE;
    }

    if (async_io_.load(std::memory_order_relaxed)) {
        const nixl_status_t status = nixl::opends::submitAsync(req);
        if (status != NIXL_ERR_NOT_SUPPORTED) {
            return status;
        }

        NIXL_INFO << "OPENDS: linked opends library has no async path; running I/O through the "
                     "worker threads instead";
        async_io_.store(false, std::memory_order_relaxed);
    }

    return queue_->submit(req);
}

nixl_status_t
nixlOpendsEngine::checkXfer(nixlBackendReqH *handle) const {
    return static_cast<nixlOpendsBackendReqH *>(handle)->poll();
}

nixl_status_t
nixlOpendsEngine::releaseReqH(nixlBackendReqH *handle) const {
    auto *req = static_cast<nixlOpendsBackendReqH *>(handle);

    // opends I/O cannot be cancelled; wait the ops out.
    req->drain();
    delete req;
    return NIXL_SUCCESS;
}

nixl_status_t
nixlOpendsEngine::queryMem(const nixl_reg_dlist_t &descs,
                           std::vector<nixl_query_resp_t> &resp) const {
    std::vector<nixl_blob_t> metadata(descs.descCount());
    for (int i = 0; i < descs.descCount(); ++i) {
        metadata[i] = descs[i].metaInfo;
    }

    return nixl::queryFileInfoList(metadata, resp);
}
