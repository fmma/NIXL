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

// Round-trip smoke test for the OPENDS plugin: writes a VRAM buffer to a file
// and reads it back through a second buffer. Runs against whichever opends
// backend the plugin was linked with.

#include <fcntl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include <cuda_runtime.h>

#include "nixl.h"
#include "nixl_descriptors.h"
#include "nixl_types.h"

namespace {

constexpr size_t kTransferSize = 1 << 20;
constexpr int kCudaDevice = 0;
const std::string kAgentName = "OpendsTester";

class Failure {};

void
check(nixl_status_t status, const std::string &what) {
    if (status != NIXL_SUCCESS) {
        std::cerr << what << " failed: " << nixlEnumStrings::statusStr(status) << std::endl;
        throw Failure();
    }
}

void
waitDone(nixlAgent &agent, nixlXferReqH *req, const std::string &what) {
    nixl_status_t status = agent.postXferReq(req);
    while (status == NIXL_IN_PROG) {
        status = agent.getXferStatus(req);
    }
    check(status, what);
}

// opends requires buffers to come from opends_alloc() or opends_buf_register();
// the agent registration below drives the latter.
void *
allocDevice(size_t size) {
    void *p = nullptr;
    cudaError_t err;

    err = cudaMalloc(&p, size);
    if (err != cudaSuccess) {
        return nullptr;
    }
    err = cudaMemset(p, 0, size);
    if (err != cudaSuccess) {
        cudaFree(p);
        return nullptr;
    }
    return p;
}

int
run(const std::string &path) {
    cudaError_t cuda_err = cudaSetDevice(kCudaDevice);
    if (cuda_err != cudaSuccess) {
        std::cerr << "cudaSetDevice failed: " << cudaGetErrorString(cuda_err) << std::endl;
        return EXIT_FAILURE;
    }

    nixlAgentConfig cfg(false);
    nixlAgent agent(kAgentName, cfg);

    nixlBackendH *opends = nullptr;
    nixl_b_params_t params;
    check(agent.createBackend("OPENDS", params, opends), "createBackend(OPENDS)");

    void *src = allocDevice(kTransferSize);
    void *dst = allocDevice(kTransferSize);
    if (src == nullptr || dst == nullptr) {
        std::cerr << "device buffer allocation failed" << std::endl;
        return EXIT_FAILURE;
    }

    std::vector<uint8_t> pattern(kTransferSize);
    for (size_t i = 0; i < kTransferSize; i++) {
        pattern[i] = static_cast<uint8_t>(i & 0xff);
    }
    cuda_err = cudaMemcpy(src, pattern.data(), kTransferSize, cudaMemcpyHostToDevice);
    if (cuda_err != cudaSuccess) {
        std::cerr << "cudaMemcpy to src failed: " << cudaGetErrorString(cuda_err) << std::endl;
        return EXIT_FAILURE;
    }

    const int fd = open(path.c_str(), O_RDWR | O_CREAT | O_TRUNC | O_DIRECT, 0644);
    if (fd < 0) {
        std::cerr << "cannot open " << path << ": " << strerror(errno) << std::endl;
        return EXIT_FAILURE;
    }

    nixl_reg_dlist_t src_reg(VRAM_SEG);
    nixl_reg_dlist_t dst_reg(VRAM_SEG);
    nixl_reg_dlist_t file_reg(FILE_SEG);

    src_reg.addDesc(nixlBlobDesc{reinterpret_cast<uintptr_t>(src), kTransferSize, kCudaDevice, ""});
    dst_reg.addDesc(nixlBlobDesc{reinterpret_cast<uintptr_t>(dst), kTransferSize, kCudaDevice, ""});
    file_reg.addDesc(nixlBlobDesc{0, kTransferSize, static_cast<uint64_t>(fd), path});

    check(agent.registerMem(src_reg), "registerMem(src)");
    check(agent.registerMem(dst_reg), "registerMem(dst)");
    check(agent.registerMem(file_reg), "registerMem(file)");

    nixl_xfer_dlist_t src_list = src_reg.trim();
    nixl_xfer_dlist_t dst_list = dst_reg.trim();
    nixl_xfer_dlist_t file_list = file_reg.trim();

    nixlXferReqH *write_req = nullptr;
    check(agent.createXferReq(NIXL_WRITE, src_list, file_list, kAgentName, write_req),
          "createXferReq(write)");
    waitDone(agent, write_req, "write transfer");
    agent.releaseXferReq(write_req);

    nixlXferReqH *read_req = nullptr;
    check(agent.createXferReq(NIXL_READ, dst_list, file_list, kAgentName, read_req),
          "createXferReq(read)");
    waitDone(agent, read_req, "read transfer");
    agent.releaseXferReq(read_req);

    std::vector<uint8_t> readback(kTransferSize);
    cuda_err = cudaMemcpy(readback.data(), dst, kTransferSize, cudaMemcpyDeviceToHost);
    int cmp = -1;
    if (cuda_err == cudaSuccess) {
        cmp = std::memcmp(pattern.data(), readback.data(), kTransferSize);
    }

    agent.deregisterMem(file_reg);
    agent.deregisterMem(dst_reg);
    agent.deregisterMem(src_reg);
    close(fd);
    std::filesystem::remove(path);
    cudaFree(src);
    cudaFree(dst);

    if (cuda_err != cudaSuccess) {
        std::cerr << "cudaMemcpy from dst failed: " << cudaGetErrorString(cuda_err) << std::endl;
        return EXIT_FAILURE;
    }
    if (cmp != 0) {
        std::cerr << "data mismatch after round trip" << std::endl;
        return EXIT_FAILURE;
    }

    std::cout << "opends round trip of " << kTransferSize << " bytes ok" << std::endl;
    return EXIT_SUCCESS;
}

} // namespace

int
main(int argc, char *argv[]) {
    const std::string path = argc > 1 ?
        argv[1] :
        (std::filesystem::temp_directory_path() / "nixl_opends_test.dat").string();

    try {
        return run(path);
    }
    catch (const Failure &) {
        return EXIT_FAILURE;
    }
    catch (const std::exception &e) {
        std::cerr << "unexpected exception: " << e.what() << std::endl;
        return EXIT_FAILURE;
    }
}
