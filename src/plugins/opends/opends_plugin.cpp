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
#include <string>

#include "backend/backend_plugin.h"
#include "opends_backend.h"

using opends_plugin_t = nixlBackendPluginCreator<nixlOpendsEngine>;

namespace {

// getPluginParams() hands this map to callers as the starting parameter values,
// so it carries defaults, not documentation. See the plugin README for the
// supported keys. max_request_size is overridden at init by the driver limit
// when opends reports one.
nixl_b_params_t
getOpendsBackendOptions() {
    return {{"num_threads", std::to_string(nixl::opends::kDefaultNumThreads)},
            {"max_request_size", std::to_string(nixl::opends::kDefaultMaxRequestSize)}};
}

} // namespace

#ifdef STATIC_PLUGIN_OPENDS
nixlBackendPlugin *
createStaticOPENDSPlugin() {
    return opends_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                   "OPENDS",
                                   "0.1.0",
                                   getOpendsBackendOptions(),
                                   {VRAM_SEG, FILE_SEG});
}
#else
extern "C" NIXL_PLUGIN_EXPORT nixlBackendPlugin *
nixl_plugin_init() {
    return opends_plugin_t::create(NIXL_PLUGIN_API_VERSION,
                                   "OPENDS",
                                   "0.1.0",
                                   getOpendsBackendOptions(),
                                   {VRAM_SEG, FILE_SEG});
}

extern "C" NIXL_PLUGIN_EXPORT void
nixl_plugin_fini() {}
#endif
