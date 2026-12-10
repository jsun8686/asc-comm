# ----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.16)

set(CMAKE_ASC_ARCHITECTURES "dav-3510" CACHE STRING "NPU architecture: dav-3510")

find_package(ASC REQUIRED)
project(asccomm_batch_read_hcomm LANGUAGES ASC CXX)

set_source_files_properties(asccomm_batch_read_hcomm_kernel.cpp PROPERTIES LANGUAGE ASC)

add_executable(asccomm_batch_read_hcomm
    asccomm_batch_read_hcomm.asc
    asccomm_batch_read_hcomm_kernel.cpp
)

set_target_properties(asccomm_batch_read_hcomm PROPERTIES
    LINKER_LANGUAGE ASC
)

target_include_directories(asccomm_batch_read_hcomm PRIVATE
    # asc::asccomm头文件在CANN 9.3.0正式toolkit才随包发布；本地由asc-comm仓库拼出的
    # toolkit风格头文件树（见README"编译运行"）提供beta.1环境下的编译依赖。
    /home/jsun/asc-extra/asc/include/comm_api/aicore
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../..
    $ENV{ASCEND_HOME_PATH}/asc/include/comm_api/aicore
    $ENV{ASCEND_HOME_PATH}/asc/include/comm_api
    $ENV{ASCEND_HOME_PATH}/${CMAKE_SYSTEM_PROCESSOR}-linux/pkg_inc
    $ENV{ASCEND_HOME_PATH}/${CMAKE_SYSTEM_PROCESSOR}-linux/include
    $ENV{ASCEND_HOME_PATH}/${CMAKE_SYSTEM_PROCESSOR}-linux/include/hcomm
)

target_link_directories(asccomm_batch_read_hcomm PRIVATE
    $ENV{ASCEND_HOME_PATH}/lib64
    $ENV{ASCEND_HOME_PATH}/${CMAKE_SYSTEM_PROCESSOR}-linux/lib64
)

# 本样例不调用HCCL接口：建链完全走hcomm裸接口（libhcomm直接链接，不再依赖libhccl）。
target_link_libraries(asccomm_batch_read_hcomm PRIVATE
    hcomm
    dl
)

target_compile_options(asccomm_batch_read_hcomm PRIVATE
    $<$<COMPILE_LANGUAGE:ASC>:--npu-arch=${CMAKE_ASC_ARCHITECTURES}>
)
