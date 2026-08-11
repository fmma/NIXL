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

#include <cstdlib>

#include "common/nixl_log.h"
#include "opends_utils.h"

void
nixlOpendsBackendReqH::complete(nixl_status_t op_status) {
    if (op_status != NIXL_SUCCESS) {
        nixl_status_t expected = NIXL_SUCCESS;
        status.compare_exchange_strong(expected, op_status);
    }

    if (pending.fetch_sub(1) == 1) {
        const std::lock_guard<std::mutex> lock(done_lock_);
        done_cv_.notify_all();
    }
}

void
nixlOpendsBackendReqH::drain() const {
    std::unique_lock<std::mutex> lock(done_lock_);
    done_cv_.wait(lock, [this] { return pending.load() == 0; });
}

namespace nixl::opends {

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
Queue::run(const Op &op) {
    const ssize_t ret = op.is_read ?
        opends_read(op.fh, op.addr, op.size, op.file_offset, 0) :
        opends_write(op.fh, op.addr, op.size, op.file_offset, 0);

    if (ret < 0) {
        const opends_error_t err = {static_cast<opends_op_error_t>(-ret), 0};
        NIXL_ERROR << (op.is_read ? "opends_read" : "opends_write")
                   << " failed at file offset " << op.file_offset << " size " << op.size << ": "
                   << errorString(err);
        return toNixlStatus(err);
    }

    if (static_cast<size_t>(ret) != op.size) {
        NIXL_ERROR << (op.is_read ? "opends_read" : "opends_write") << " short transfer: got "
                   << ret << " of " << op.size << " bytes at file offset " << op.file_offset;
        return NIXL_ERR_BACKEND;
    }

    return NIXL_SUCCESS;
}

void
Queue::submit(nixlOpendsBackendReqH *req) const {
    req->status.store(NIXL_SUCCESS);
    req->pending.store(req->ops.size());

    if (threads_.empty()) {
        for (const auto &op : req->ops) {
            req->complete(run(op));
        }
        return;
    }

    {
        const std::lock_guard<std::mutex> lock(lock_);
        for (size_t i = 0; i < req->ops.size(); ++i) {
            queue_.push_back(Item{req, i});
        }
    }
    cv_.notify_all();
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

        item.req->complete(run(item.req->ops[item.idx]));
    }
}

} // namespace nixl::opends
