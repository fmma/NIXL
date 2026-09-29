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
#ifndef NIXL_SRC_PLUGINS_OPENDS_OPENDS_UTILS_H
#define NIXL_SRC_PLUGINS_OPENDS_OPENDS_UTILS_H

#include <cstddef>
#include <mutex>
#include <string>
#include <unordered_map>

#include <opends.h>

#include "nixl_types.h"

namespace nixl::opends {

constexpr unsigned kDefaultNumThreads = 4;
constexpr size_t kDefaultMaxRequestSize = 16 * 1024 * 1024;

nixl_status_t
toNixlStatus(const opends_error_t &err);

std::string
errorString(const opends_error_t &err);

// opends_driver_open() is process-global and rejects a second open, so the
// open/close pair is refcounted across engine instances.
class DriverGuard {
public:
    DriverGuard() = default;
    ~DriverGuard();

    DriverGuard(const DriverGuard &) = delete;
    DriverGuard &
    operator=(const DriverGuard &) = delete;

    nixl_status_t
    open();

private:
    bool held_ = false;
};

// Refcounted fd -> opends handle map: opends rejects registering one fd twice,
// and several descriptors may register the same file.
class HandleCache {
public:
    nixl_status_t
    acquire(int fd, opends_handle_t &fh);

    void
    release(int fd);

private:
    struct Entry {
        opends_handle_t fh;
        unsigned refs;
    };

    std::mutex lock_;
    std::unordered_map<int, Entry> handles_;
};

} // namespace nixl::opends

#endif // NIXL_SRC_PLUGINS_OPENDS_OPENDS_UTILS_H
