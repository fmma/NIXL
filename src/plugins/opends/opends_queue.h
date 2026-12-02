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

// A prepped transfer, reusable across posts. Each op carries an opends async
// future; the futures are the single completion channel, whether the op ran
// through opends_async_read/write or through the synchronous fallback queue.
// opends requires a future to keep its address from submit until awaited, so
// the vector is only ever resized while nothing is in flight.
class nixlOpendsBackendReqH : public nixlBackendReqH {
public:
    std::vector<nixl::opends::Op> ops;
    std::vector<opends_async_future_t> futures;

    // Sizes the futures to the ops and marks every one as not yet complete.
    void
    arm();

    void
    markPosted() {
        posted_ = true;
    }

    bool
    posted() const {
        return posted_;
    }

    // Publishes a result opends did not produce itself, for an op the fallback
    // queue ran or for one that never reached the backend. The future is
    // caller-owned storage, so writing it here is the same handoff opends does.
    void
    settle(size_t idx, ssize_t result);

    // NIXL_IN_PROG while any op is outstanding, else the request status.
    nixl_status_t
    poll();

    // Blocks until no op of this request is outstanding.
    void
    drain();

private:
    nixl_status_t
    collect();

    bool posted_ = false;
    size_t cursor_ = 0;
    nixl_status_t status_ = NIXL_SUCCESS;
};

namespace nixl::opends {

// Submits every op of the request through the opends async API. Returns
// NIXL_IN_PROG once the request is posted, or NIXL_ERR_NOT_SUPPORTED with
// nothing submitted when the linked opends library has no async path.
nixl_status_t
submitAsync(nixlOpendsBackendReqH *req);

// Fallback for opends libraries without an async path (cufile): a fixed pool of
// threads running the synchronous read/write calls, so postXfer stays
// non-blocking. num_threads == 0 runs ops inline on the caller.
class Queue {
public:
    explicit Queue(unsigned num_threads);
    ~Queue();

    Queue(const Queue &) = delete;
    Queue &
    operator=(const Queue &) = delete;

    nixl_status_t
    submit(nixlOpendsBackendReqH *req) const;

private:
    struct Item {
        nixlOpendsBackendReqH *req;
        size_t idx;
    };

    void
    worker();

    mutable std::mutex lock_;
    mutable std::condition_variable cv_;
    mutable std::deque<Item> queue_;
    bool stop_ = false;
    std::vector<std::thread> threads_;
};

} // namespace nixl::opends

#endif // NIXL_SRC_PLUGINS_OPENDS_OPENDS_QUEUE_H
