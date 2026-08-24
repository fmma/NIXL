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
#include "opends_queue.h"

#include <atomic>
#include <thread>

#include "common/nixl_log.h"
#include "opends_utils.h"

namespace {

// The plugin reads the future's fields rather than calling opends_async_await:
// a status poll must not block, and an opends library without an async path
// answers await with OPENDS_ASYNC_NOT_SUPPORTED whatever the future holds.
bool
futureDone(opends_async_future_t &future) {
    return std::atomic_ref<unsigned>(future.done).load(std::memory_order_acquire) != 0;
}

void
futureWait(opends_async_future_t &future) {
    while (!futureDone(future)) {
        std::this_thread::yield();
    }
}

const char *
opName(const nixl::opends::Op &op) {
    return op.is_read ? "opends read" : "opends write";
}

opends_error_t
startOp(const nixl::opends::Op &op, opends_async_future_t *future) {
    return op.is_read ? opends_async_read(op.fh, op.addr, op.size, op.file_offset, 0, future) :
                        opends_async_write(op.fh, op.addr, op.size, op.file_offset, 0, future);
}

// Byte count, or a negated opends_op_error_t: the same result an async future
// carries, so the fallback publishes it the same way.
ssize_t
runSync(const nixl::opends::Op &op) {
    return op.is_read ? opends_sync_read(op.fh, op.addr, op.size, op.file_offset, 0) :
                        opends_sync_write(op.fh, op.addr, op.size, op.file_offset, 0);
}

} // namespace

void
nixlOpendsBackendReqH::arm() {
    futures.resize(ops.size());
    for (auto &future : futures) {
        future.result = 0;
        std::atomic_ref<unsigned>(future.done).store(0, std::memory_order_relaxed);
    }

    cursor_ = 0;
    status_ = NIXL_IN_PROG;
}

void
nixlOpendsBackendReqH::settle(size_t idx, ssize_t result) {
    opends_async_future_t &future = futures[idx];

    future.result = result;
    std::atomic_ref<unsigned>(future.done).store(1, std::memory_order_release);
}

nixl_status_t
nixlOpendsBackendReqH::poll() {
    if (status_ != NIXL_IN_PROG) {
        return status_;
    }

    for (; cursor_ < futures.size(); ++cursor_) {
        if (!futureDone(futures[cursor_])) {
            return NIXL_IN_PROG;
        }
    }

    status_ = collect();
    return status_;
}

nixl_status_t
nixlOpendsBackendReqH::collect() {
    nixl_status_t status = NIXL_SUCCESS;

    for (size_t i = 0; i < futures.size(); ++i) {
        const nixl::opends::Op &op = ops[i];
        const ssize_t ret = futures[i].result;
        nixl_status_t op_status = NIXL_SUCCESS;

        if (ret < 0) {
            const opends_error_t err = {static_cast<opends_op_error_t>(-ret), 0};
            NIXL_ERROR << opName(op) << " failed at file offset " << op.file_offset << " size "
                       << op.size << ": " << nixl::opends::errorString(err);
            op_status = nixl::opends::toNixlStatus(err);
        } else if (static_cast<size_t>(ret) != op.size) {
            NIXL_ERROR << opName(op) << " short transfer: got " << ret << " of " << op.size
                       << " bytes at file offset " << op.file_offset;
            op_status = NIXL_ERR_BACKEND;
        }

        if (status == NIXL_SUCCESS) {
            status = op_status;
        }
    }

    return status;
}

void
nixlOpendsBackendReqH::drain() {
    if (!posted_) {
        return;
    }

    for (auto &future : futures) {
        futureWait(future);
    }
}

namespace nixl::opends {

nixl_status_t
submitAsync(nixlOpendsBackendReqH *req) {
    req->arm();

    for (size_t i = 0; i < req->ops.size(); ++i) {
        const Op &op = req->ops[i];
        const opends_error_t err = startOp(op, &req->futures[i]);
        if (err.err == OPENDS_SUCCESS) {
            continue;
        }

        // Nothing is in flight yet, so the caller can still pick another path.
        if (i == 0 && err.err == OPENDS_ASYNC_NOT_SUPPORTED) {
            return NIXL_ERR_NOT_SUPPORTED;
        }

        NIXL_ERROR << opName(op) << " submit failed at file offset " << op.file_offset << " size "
                   << op.size << ": " << errorString(err);

        // Earlier ops still write their futures; settle the rest so the
        // request completes with this error rather than hanging.
        for (size_t j = i; j < req->ops.size(); ++j) {
            req->settle(j, -static_cast<ssize_t>(err.err));
        }
        break;
    }

    req->markPosted();
    return NIXL_IN_PROG;
}

Queue::Queue(unsigned num_threads) {
    threads_.reserve(num_threads);
    for (unsigned i = 0; i < num_threads; ++i) {
        threads_.emplace_back(&Queue::worker, this);
    }
}

Queue::~Queue() {
    {
        const std::lock_guard<std::mutex> lock(lock_);
        stop_ = true;
    }
    cv_.notify_all();

    for (auto &t : threads_) {
        t.join();
    }
}

nixl_status_t
Queue::submit(nixlOpendsBackendReqH *req) const {
    req->arm();
    req->markPosted();

    if (threads_.empty()) {
        for (size_t i = 0; i < req->ops.size(); ++i) {
            req->settle(i, runSync(req->ops[i]));
        }
        return NIXL_IN_PROG;
    }

    {
        const std::lock_guard<std::mutex> lock(lock_);
        for (size_t i = 0; i < req->ops.size(); ++i) {
            queue_.push_back(Item{req, i});
        }
    }
    cv_.notify_all();

    return NIXL_IN_PROG;
}

void
Queue::worker() {
    while (true) {
        Item item;

        {
            std::unique_lock<std::mutex> lock(lock_);
            cv_.wait(lock, [this] { return stop_ || !queue_.empty(); });
            if (queue_.empty()) {
                return;
            }
            item = queue_.front();
            queue_.pop_front();
        }

        item.req->settle(item.idx, runSync(item.req->ops[item.idx]));
    }
}

} // namespace nixl::opends
