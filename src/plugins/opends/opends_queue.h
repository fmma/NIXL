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
#ifndef NIXL_SRC_PLUGINS_OPENDS_OPENDS_QUEUE_H
#define NIXL_SRC_PLUGINS_OPENDS_OPENDS_QUEUE_H

#include <sys/types.h>

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include <opends.h>

#include "backend/backend_engine.h"
#include "nixl_types.h"

namespace nixl::opends {

struct Op {
    opends_handle_t fh = nullptr;
    void *addr = nullptr;
    size_t size = 0;
    off_t file_offset = 0;
    bool is_read = true;
};

} // namespace nixl::opends

// A prepped transfer, reusable across posts. `pending` reaches zero once every
// op has run; `status` latches the first failure.
class nixlOpendsBackendReqH : public nixlBackendReqH {
public:
    std::vector<nixl::opends::Op> ops;
    std::atomic<size_t> pending{0};
    std::atomic<nixl_status_t> status{NIXL_SUCCESS};

    void
    complete(nixl_status_t op_status);

    // Blocks until no op of this request is queued or running.
    void
    drain() const;

private:
    mutable std::mutex done_lock_;
    mutable std::condition_variable done_cv_;
};

namespace nixl::opends {

// Fixed pool of threads running the synchronous opends read/write calls, so
// postXfer stays non-blocking. num_threads == 0 runs ops inline on the caller.
class Queue {
public:
    explicit Queue(unsigned num_threads);
    ~Queue();

    Queue(const Queue &) = delete;
    Queue &
    operator=(const Queue &) = delete;

    void
    submit(nixlOpendsBackendReqH *req) const;

private:
    struct Item {
        nixlOpendsBackendReqH *req;
        size_t idx;
    };

    void
    worker();

    static nixl_status_t
    run(const Op &op);

    mutable std::mutex lock_;
    mutable std::condition_variable cv_;
    mutable std::deque<Item> queue_;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

} // namespace nixl::opends

#endif // NIXL_SRC_PLUGINS_OPENDS_OPENDS_QUEUE_H
