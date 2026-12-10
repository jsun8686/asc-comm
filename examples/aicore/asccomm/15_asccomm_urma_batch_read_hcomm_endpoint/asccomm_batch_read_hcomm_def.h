/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef EXAMPLES_ASCCOMM_BATCH_READ_HCOMM_DEF_H
#define EXAMPLES_ASCCOMM_BATCH_READ_HCOMM_DEF_H

#include <cstdint>

#include "utils/kernel_result.h"

namespace asccomm_batch_read_hcomm_example {

constexpr uint32_t DEFAULT_RANK_NUM = 2U;
constexpr uint32_t MAX_RANK_NUM = 16U;
constexpr uint32_t MAX_CHANNEL_NUM = MAX_RANK_NUM - 1U;
constexpr uint32_t MAX_CORES = 48U; // AIV物理核数上限
constexpr uint32_t DATA_SIZE = 256U;
constexpr uint64_t SEND_OFFSET = 0U;
constexpr uint64_t RECV_BASE_OFFSET = DATA_SIZE;
constexpr uint32_t BATCH_BUFFER_SIZE = 2048U;
constexpr char MEMORY_TAG[] = "asccomm_batch_read_hcomm";

// 单核执行状态：多核并发时每核写自己的槽位（按GetBlockIdx索引），互不竞争。
struct core_status {
    kernel_result result;      // kernel执行结果
    int32_t asccomm_result;    // asccomm接口返回码
    uint64_t issue_cycles;     // 本核逐通道read_nbi下发cycles（PipeBarrier包裹）
    uint64_t commit_cycles;    // 本核batch_commit cycles
    uint64_t drain_cycles;     // 本核drain cycles
    // 诊断扩展：定位"API全成功但数据零"的静默空转——判别make_batch_handle是否返回零值非法句柄。
    uint64_t mc_first_u64;     // context->multi_channel[core]首字（host下发的实体句柄）
    uint64_t bh_first_u64;     // make_batch_handle返回值首字（多通道句柄在首次get_handle_ref前恒为0，属正常；
                               // 仅单通道ChannelHandle路径非零，零值=文档定义的非法句柄）
    // 诊断扩展：本核batch handle捕获的SQ环基址（make_batch_handle快照自channels[0]的SqContext）。
    // 多核并发时各核sq_va必须互不相同——相同即两核共享同一条Jetty队列（WQE互相覆盖，v4.1失败根因）；
    // v5起host为每核创建独立endpoint（各独享一条Jetty），据此字段可直接验证队列隔离。
    uint64_t sq_va;            // 本核Jetty的SQ环基址（跨核不同=队列物理隔离）
    uint32_t issue_iters;      // 实际执行的read_nbi次数（判别issue循环是否空转）
    int32_t rd_ret[8];         // 前8次read_nbi返回值（-1=入队即失败；全0且数据零=静默空转）
};

// host下发给kernel的批量读上下文。
struct batch_context {
    uint64_t multi_channel[MAX_CORES];        // 每核一份的多通道句柄（按GetBlockIdx索引）
    uint64_t local_buffer;                    // 本端通信buffer地址
    uint64_t remote_buffers[MAX_CHANNEL_NUM]; // 各逻辑通道的对端buffer地址
    uint64_t recv_base;                       // 本端接收区分片基址（相对local_buffer的字节偏移）
    uint32_t channel_num;                     // 逻辑通道数
    uint32_t core_num;                        // 并发核数（blockDim），单核为1
    uint32_t single_active;                   // --single-active：仅核0工作并写满全部接收槽，其余核直接退出
    core_status cores[MAX_CORES];             // 每核状态槽
};

} // namespace asccomm_batch_read_hcomm_example

#endif // EXAMPLES_ASCCOMM_BATCH_READ_HCOMM_DEF_H
