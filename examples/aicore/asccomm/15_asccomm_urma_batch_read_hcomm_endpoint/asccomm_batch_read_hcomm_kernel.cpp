/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "asccomm/asccomm.h"
#include "kernel_operator.h"

#include "asccomm_batch_read_hcomm_def.h"

// 设备侧多通道批量读：与14_asccomm_urma_batch_read一致的kernel侧逻辑——多通道batch handle
// 绑定一块UB工作区，逐通道get_handle_ref后添加read_nbi，一次batch_commit统一提交、drain等待
// 全部完成。本样例的差异仅在host侧建链方式（裸hcomm Endpoint/Channel接口，无HCCL通信域）。
// 多核并发（v5，per-core endpoint）：blockDim=core_num，每核发全部通道——host为每核创建独立
// endpoint并各自建一个多通道句柄（JettyContext/SQ/CQ按endpoint对象私有），核间操作的是物理
// 隔离的Jetty队列，并发batch_commit不再共享SQ（v4.1共享队列方案下两核从同一slot起写互相覆盖，
// 见host侧注释）；接收区按核分片：核g通道c落地于 recv_base + (g*channel_num + c)*DATA_SIZE，
// 与peer端分片一一对应；每核拥有独立UB工作区与batch handle，commit/drain各等各的；每核状态写
// context->cores[g]，host侧汇总。cores=1时与原单核行为逐位一致。
namespace asccomm_batch_read_hcomm_example {

class kernel_asccomm_batch_read_hcomm {
    using asccomm_type = asc::asccomm<asc::COMM_PROTOCOL_UB_CTP>;

public:
    // 从context取多通道句柄与本端buffer地址，批量工作区由入口UB数组提供。
    __aicore__ inline void init(GM_ADDR context, __ubuf__ uint8_t* workspace)
    {
        this->context = reinterpret_cast<__gm__ batch_context*>(context);
        this->local_buffer = reinterpret_cast<GM_ADDR>(this->context->local_buffer);
        this->batch_buf = workspace;
    }

    __aicore__ inline void process()
    {
        const uint32_t core = static_cast<uint32_t>(AscendC::GetBlockIdx());
        __gm__ core_status* status = &context->cores[core];
        status->result = KERNEL_SUCCESS;
        status->asccomm_result = asc::HCOMM_SUCCESS;
        // 诊断：记录host下发的实体句柄首字，供host核对每核句柄是否各不相同且非零。
        status->mc_first_u64 = context->multi_channel[core];

        // --single-active判别模式：核>=1直接退出（状态保持SUCCESS、全零cycles），
        // 核0写满全部接收槽（含其他核的槽）。判别"失败是否必须多核并发活跃"：
        // PASS→并发竞态（make_batch_handle并发取句柄互踩，候选）；FAIL→核0单独仍坏，方向再反转。
        if (context->single_active != 0U && core != 0U) {
            return;
        }

        // 批量接口无需asccomm_init：UB工作区由make_batch_handle绑定。
        // 每核消费自己的多通道句柄（host为每核在独立endpoint上创建，各覆盖全部通道）；
        // 实体desc数组与全局通道号一致，get_handle_ref的channel_idx直接用全局通道号。
        // fullmesh：本核发全部通道，经自己句柄的同名异对象通道写入peer对应接收槽
        // （peer端核g的本槽）。v5起各核句柄挂在不同endpoint上，底层Jetty/SQ/CQ互不相同，
        // 多核并发提交物理隔离，无WQE覆盖竞态。
        auto multi_batch_handle = asccomm.make_batch_handle(
            static_cast<asc::multi_channel_handle>(context->multi_channel[core]), batch_buf, BATCH_BUFFER_SIZE);
        // 诊断：多通道batch handle的首字（handle.channel_handle）要到首次get_handle_ref才
        // 被赋值，此处恒为0属正常，不构成非法句柄证据（单通道重载才立即赋值）。
        status->bh_first_u64 = *reinterpret_cast<uint64_t*>(&multi_batch_handle);
        // 诊断：记录本核Jetty的SQ环基址——多核时各核sq_va互不相同即队列隔离成功
        // （v4.1共享队列失败时两核此值相同）。
        status->sq_va = multi_batch_handle.handle.sq_context.contextInfo.ubJfs.sqVa;

        AscendC::PipeBarrier<PIPE_ALL>();
        uint64_t t0 = AscendC::GetSystemCycle();
        // 全通道下发：通道c的远端数据落入本核接收槽 (core*channel_num + c)。
        // single_active模式：核0遍历全部槽主core，把每个（槽主,通道）槽都写一遍。
        const uint32_t slot_owner_begin = (context->single_active != 0U) ? 0U : core;
        const uint32_t slot_owner_end = (context->single_active != 0U) ? context->core_num : core + 1U;
        for (uint32_t slot_owner = slot_owner_begin; slot_owner < slot_owner_end; ++slot_owner) {
            for (uint32_t channel_index = 0U; channel_index < context->channel_num; ++channel_index) {
                GM_ADDR remote_addr = reinterpret_cast<GM_ADDR>(context->remote_buffers[channel_index]) + SEND_OFFSET;
                GM_ADDR local_addr = local_buffer + context->recv_base +
                    (slot_owner * context->channel_num + channel_index) * DATA_SIZE;
                // 多通道共享同一batch handle与工作区，get_handle_ref切换当前逻辑通道与远端内存。
                auto& peer_batch_handle = asccomm.get_handle_ref(multi_batch_handle, channel_index, remote_addr);
                const int32_t rd_ret = asccomm.read_nbi(peer_batch_handle, local_addr, remote_addr, DATA_SIZE);
                if (status->issue_iters < 8U) {
                    status->rd_ret[status->issue_iters] = rd_ret;
                }
                status->issue_iters++;
                status->asccomm_result = rd_ret;
                if (rd_ret != asc::HCOMM_SUCCESS) {
                    status->issue_cycles = AscendC::GetSystemCycle() - t0;
                    status->result = KERNEL_READ_FAILED;
                    return;
                }
            }
        }
        AscendC::PipeBarrier<PIPE_ALL>();
        uint64_t t1 = AscendC::GetSystemCycle();
        status->issue_cycles = t1 - t0;

        // 统一提交当前批次；提交成功后句柄与工作区可复用提交下一批。
        t0 = AscendC::GetSystemCycle();
        status->asccomm_result = asccomm.batch_commit(multi_batch_handle);
        AscendC::PipeBarrier<PIPE_ALL>();
        t1 = AscendC::GetSystemCycle();
        status->commit_cycles = t1 - t0;
        if (status->asccomm_result != asc::HCOMM_SUCCESS) {
            status->result = KERNEL_COMMIT_FAILED;
            return;
        }
        // 等待该批量句柄提交的全部任务完成。
        t0 = AscendC::GetSystemCycle();
        status->asccomm_result = asccomm.drain(multi_batch_handle);
        AscendC::PipeBarrier<PIPE_ALL>();
        t1 = AscendC::GetSystemCycle();
        status->drain_cycles = t1 - t0;
        if (status->asccomm_result != asc::HCOMM_SUCCESS) {
            status->result = KERNEL_DRAIN_FAILED;
        }
    }

private:
    __ubuf__ uint8_t* batch_buf{nullptr};
    asccomm_type asccomm;
    __gm__ batch_context* context{nullptr};
    GM_ADDR local_buffer{nullptr};
};

} // namespace asccomm_batch_read_hcomm_example

// 批量读kernel入口：多通道批量下发。
extern "C" __vector__ __global__ __aicore__ void asccomm_batch_read_hcomm_kernel(GM_ADDR context)
{
    // 批量工作区
    __ubuf__ uint8_t batch_buf[asccomm_batch_read_hcomm_example::BATCH_BUFFER_SIZE];
    asccomm_batch_read_hcomm_example::kernel_asccomm_batch_read_hcomm op;
    op.init(context, batch_buf);
    op.process();
}
