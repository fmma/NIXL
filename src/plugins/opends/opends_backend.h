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
#ifndef NIXL_SRC_PLUGINS_OPENDS_OPENDS_BACKEND_H
#define NIXL_SRC_PLUGINS_OPENDS_OPENDS_BACKEND_H

#include <atomic>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <opends.h>

#include "backend/backend_engine.h"
#include "file/file_path_mode.h"
#include "nixl_types.h"
#include "opends_queue.h"
#include "opends_utils.h"

class nixlOpendsMetadata : public nixlFilePathMD {
public:
    opends_handle_t handle = nullptr;
    void *buf_base = nullptr;
    size_t buf_size = 0;
    nixl_mem_t type = DRAM_SEG;

    nixlOpendsMetadata() = default;

    nixlOpendsMetadata(uint64_t devid, const std::string &metaInfo)
        : nixlFilePathMD(devid, metaInfo),
          type(FILE_SEG) {}
};

class nixlOpendsEngine : public nixlBackendEngine {
public:
    explicit nixlOpendsEngine(const nixlBackendInitParams *init_params);
    ~nixlOpendsEngine() = default;

    bool
    supportsNotif() const override {
        return false;
    }

    bool
    supportsRemote() const override {
        return false;
    }

    bool
    supportsLocal() const override {
        return true;
    }

    nixl_mem_list_t
    getSupportedMems() const override {
        return {DRAM_SEG, VRAM_SEG, FILE_SEG};
    }

    nixl_status_t
    connect(const std::string &remote_agent) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    disconnect(const std::string &remote_agent) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    loadLocalMD(nixlBackendMD *input, nixlBackendMD *&output) override {
        output = input;
        return NIXL_SUCCESS;
    }

    nixl_status_t
    unloadMD(nixlBackendMD *input) override {
        return NIXL_SUCCESS;
    }

    nixl_status_t
    registerMem(const nixlBlobDesc &mem, const nixl_mem_t &nixl_mem, nixlBackendMD *&out) override;

    nixl_status_t
    deregisterMem(nixlBackendMD *meta) override;

    nixl_status_t
    prepXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args = nullptr) const override;

    nixl_status_t
    postXfer(const nixl_xfer_op_t &operation,
             const nixl_meta_dlist_t &local,
             const nixl_meta_dlist_t &remote,
             const std::string &remote_agent,
             nixlBackendReqH *&handle,
             const nixl_opt_b_args_t *opt_args = nullptr) const override;

    nixl_status_t
    checkXfer(nixlBackendReqH *handle) const override;

    nixl_status_t
    releaseReqH(nixlBackendReqH *handle) const override;

    nixl_status_t
    queryMem(const nixl_reg_dlist_t &descs, std::vector<nixl_query_resp_t> &resp) const override;

private:
    static nixl_status_t
    resolveFileHandle(const nixlMetaDesc &d, opends_handle_t &fh);

    nixl::opends::DriverGuard driver_;
    mutable nixl::opends::HandleCache handles_;
    nixl::PathModeDevIdRegistry path_mode_devids_;
    std::unique_ptr<nixl::opends::Queue> queue_;
    // Cleared for good the first time opends reports no async path.
    mutable std::atomic<bool> async_io_{true};
    size_t max_request_size_ = 0;
};

#endif // NIXL_SRC_PLUGINS_OPENDS_OPENDS_BACKEND_H
