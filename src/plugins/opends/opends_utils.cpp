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
#include "opends_utils.h"

#include <mutex>

#include "common/nixl_log.h"

namespace nixl::opends {

namespace {

std::mutex driver_lock;
unsigned driver_refs = 0;

} // namespace

nixl_status_t
toNixlStatus(const opends_error_t &err) {
    switch (err.err) {
    case OPENDS_SUCCESS:
        return NIXL_SUCCESS;
    case OPENDS_INVALID_VALUE:
    case OPENDS_POINTER_INVALID:
    case OPENDS_POINTER_RANGE_ERROR:
    case OPENDS_MEMORY_TYPE_INVALID:
    case OPENDS_INVALID_MAPPING_SIZE:
    case OPENDS_INVALID_MAPPING_RANGE:
    case OPENDS_INVALID_FILE_TYPE:
    case OPENDS_INVALID_FILE_OPEN_FLAG:
    case OPENDS_DIO_NOT_SET:
        return NIXL_ERR_INVALID_PARAM;
    case OPENDS_HANDLE_NOT_REGISTERED:
    case OPENDS_MEMORY_NOT_REGISTERED:
    case OPENDS_DEVICE_NOT_FOUND:
        return NIXL_ERR_NOT_FOUND;
    case OPENDS_PLATFORM_NOT_SUPPORTED:
    case OPENDS_IO_NOT_SUPPORTED:
    case OPENDS_DEVICE_NOT_SUPPORTED:
    case OPENDS_ASYNC_NOT_SUPPORTED:
        return NIXL_ERR_NOT_SUPPORTED;
    case OPENDS_DRIVER_ALREADY_OPEN:
    case OPENDS_MEMORY_ALREADY_REGISTERED:
    case OPENDS_HANDLE_ALREADY_REGISTERED:
    case OPENDS_PERMISSION_DENIED:
    case OPENDS_IO_DISABLED:
        return NIXL_ERR_NOT_ALLOWED;
    default:
        return NIXL_ERR_BACKEND;
    }
}

std::string
errorString(const opends_error_t &err) {
    std::string s = opends_op_status_error(err.err);
    if (err.dev_err != 0) {
        s += " (backend code " + std::to_string(err.dev_err) + ")";
    }
    return s;
}

nixl_status_t
DriverGuard::open() {
    if (held_) {
        return NIXL_SUCCESS;
    }

    const std::lock_guard<std::mutex> lock(driver_lock);
    if (driver_refs == 0) {
        const opends_error_t err = opends_driver_open();
        if (err.err != OPENDS_SUCCESS) {
            NIXL_ERROR << "opends_driver_open failed: " << errorString(err);
            return toNixlStatus(err);
        }
    }

    ++driver_refs;
    held_ = true;
    return NIXL_SUCCESS;
}

DriverGuard::~DriverGuard() {
    if (!held_) {
        return;
    }

    const std::lock_guard<std::mutex> lock(driver_lock);
    if (--driver_refs == 0) {
        const opends_error_t err = opends_driver_close();
        if (err.err != OPENDS_SUCCESS) {
            NIXL_WARN << "opends_driver_close failed: " << errorString(err);
        }
    }
}

nixl_status_t
HandleCache::acquire(int fd, opends_handle_t &fh) {
    const std::lock_guard<std::mutex> lock(lock_);

    if (auto it = handles_.find(fd); it != handles_.end()) {
        ++it->second.refs;
        fh = it->second.fh;
        return NIXL_SUCCESS;
    }

    opends_handle_t handle = nullptr;
    const opends_error_t err = opends_handle_register(&handle, fd);
    if (err.err != OPENDS_SUCCESS) {
        NIXL_ERROR << "opends_handle_register failed for fd " << fd << ": " << errorString(err);
        return toNixlStatus(err);
    }

    handles_[fd] = Entry{handle, 1};
    fh = handle;
    return NIXL_SUCCESS;
}

void
HandleCache::release(int fd) {
    const std::lock_guard<std::mutex> lock(lock_);

    auto it = handles_.find(fd);
    if (it == handles_.end()) {
        return;
    }

    if (--it->second.refs == 0) {
        opends_handle_deregister(it->second.fh);
        handles_.erase(it);
    }
}

} // namespace nixl::opends
