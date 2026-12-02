# SPDX-FileCopyrightText: Copyright (c) 2026 NVIDIA CORPORATION & AFFILIATES. All rights reserved.
# SPDX-License-Identifier: Apache-2.0
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
# http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

opends_path = get_option('opends_path')
opends_inc_path = opends_path / 'include'

opends_cc = meson.get_compiler('cpp')
if not opends_cc.has_header('opends.h', args: ['-I' + opends_inc_path])
    message('OPENDS plugin skipped: opends.h not found under ' + opends_inc_path)
    subdir_done()
endif

opends_lib_dirs = [
    opends_path / 'lib',
    opends_path / 'lib64',
    opends_path / 'lib' / (host_machine.cpu_family() + '-linux-gnu'),
]

# OpenDS ships one library per backend; they share the opends.h ABI, so the
# plugin links exactly one of them.
opends_lib_opt = get_option('opends_lib')
if opends_lib_opt != ''
    opends_candidates = [opends_lib_opt]
else
    opends_candidates = ['opends_aisio', 'opends_cufile', 'opends_ref']
endif

opends_lib_name = ''
foreach candidate : opends_candidates
    if opends_lib_name == ''
        candidate_dep = opends_cc.find_library(candidate, dirs: opends_lib_dirs, required: false)
        if candidate_dep.found()
            opends_lib_name = candidate
            opends_lib_dep = candidate_dep
        endif
    endif
endforeach

if opends_lib_name == ''
    message('OPENDS plugin skipped: none of ' + ', '.join(opends_candidates) + ' found under ' + opends_path)
    subdir_done()
endif

message('OPENDS plugin linking against lib' + opends_lib_name)

opends_dep = declare_dependency(
    dependencies: [opends_lib_dep],
    include_directories: include_directories(opends_inc_path))

opends_sources = [
    'opends_utils.cpp', 'opends_utils.h',
    'opends_queue.cpp', 'opends_queue.h',
    'opends_backend.cpp', 'opends_backend.h',
    'opends_plugin.cpp',
]

opends_deps = [
    nixl_infra, nixl_common_dep, cuda_dep, opends_dep, file_utils_interface,
    dependency('threads'),
]

if 'OPENDS' in static_plugins
    opends_backend_lib = static_library('OPENDS',
        opends_sources,
        dependencies: opends_deps,
        include_directories: [nixl_inc_dirs, utils_inc_dirs],
        install: false,
        name_prefix: 'libplugin_')
else
    opends_backend_lib = shared_library('OPENDS',
        opends_sources,
        dependencies: opends_deps,
        include_directories: [nixl_inc_dirs, utils_inc_dirs],
        install: true,
        cpp_args: ['-fPIC'],
        name_prefix: 'libplugin_',
        install_dir: plugin_install_dir,
        install_rpath: '$ORIGIN/..')
    if get_option('buildtype') == 'debug'
        run_command('sh', '-c',
            'echo "OPENDS=' + opends_backend_lib.full_path() + '" >> ' + plugin_build_dir + '/pluginlist',
            check: true
        )
    endif
endif

opends_backend_interface = declare_dependency(link_with: opends_backend_lib)
