/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software; you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * See the License for details.
 */

#include "kernel_operator.h"
#include "simt_api/asc_simt.h"
#include "simt_api/cooperative_groups.h"

#include "asccomm/asccomm_simt.h"
#include "simt_resolve_common.h"

namespace {
using namespace simt_resolve;

constexpr uint32_t BATCH_BUFFER_BYTES = 256U;

// 逐请求真实解析链（对齐 dsa_gather_rmt GM 直读路径的依赖形状）：
// topk/slots 读 → poolIdx[reqId] → hostTbl[poolEntry*W_src+srcLogical] → kvAddrOff[srcBlk]
// + resTbl[reqId*W_dst+dstLogical]；全部为依赖式 GM/L2 读。host 预置表恒合法
// （本基准测链形时延，校验分支的代价可忽略）。
__simt_callee__ inline void ResolveOne(
    const __gm__ ResolveTables* t, uint64_t pair, uint64_t slotBytes, __gm__ uint8_t* remoteBase,
    __gm__ uint8_t* localBase, __gm__ void*& srcOut, __gm__ void*& dstOut)
{
    const __gm__ int32_t* topk = reinterpret_cast<const __gm__ int32_t*>(t->topk);
    const __gm__ int32_t* slots = reinterpret_cast<const __gm__ int32_t*>(t->slots);
    const __gm__ int32_t* poolIdx = reinterpret_cast<const __gm__ int32_t*>(t->poolIdx);
    const __gm__ int32_t* hostTbl = reinterpret_cast<const __gm__ int32_t*>(t->hostTbl);
    const __gm__ int32_t* resTbl = reinterpret_cast<const __gm__ int32_t*>(t->resTbl);
    const __gm__ int64_t* kvAddrOff = reinterpret_cast<const __gm__ int64_t*>(t->kvAddrOff);

    const uint32_t reqId = static_cast<uint32_t>(pair / t->queryCount);
    const int32_t poolEntry = poolIdx[reqId];
    const int32_t token = topk[pair];
    const int32_t slot = slots[pair];
    const uint32_t bsMask = static_cast<uint32_t>(t->blockSize) - 1U;
    const uint32_t srcLogical = static_cast<uint32_t>(token) >> t->bsShift;
    const uint32_t srcOff = static_cast<uint32_t>(token) & bsMask;
    const uint32_t dstLogical = static_cast<uint32_t>(slot) >> t->bsShift;
    const uint32_t dstOff = static_cast<uint32_t>(slot) & bsMask;
    const int32_t srcBlk = hostTbl[static_cast<uint64_t>(poolEntry) * t->wSrc + srcLogical];
    const int32_t dstBlk = resTbl[static_cast<uint64_t>(reqId) * t->wDst + dstLogical];
    srcOut = reinterpret_cast<__gm__ void*>(
        reinterpret_cast<uint64_t>(remoteBase) + static_cast<uint64_t>(kvAddrOff[srcBlk]) +
        static_cast<uint64_t>(srcOff) * slotBytes);
    dstOut = reinterpret_cast<__gm__ void*>(
        reinterpret_cast<uint64_t>(localBase) + static_cast<uint64_t>(dstBlk) * slotBytes +
        static_cast<uint64_t>(dstOff) * slotBytes);
}

// 阶段循环：count 条请求，每轮每 lane 一条（round = i / groupSize，条目 = 轮内
// 全 lane 的 i 值连续段——对齐 06 的 per-lane 逐条追加形制）。
template <typename Group>
__simt_callee__ inline int32_t SubmitPhase(
    asc::simt::asccomm<>& asccomm, const Group& group, asc::simt::ubc_ctp_batch_handle& batch,
    const __gm__ ResolveTables* tables, __gm__ uint8_t* remoteWork, __gm__ uint8_t* localWork, uint64_t slotBytes,
    uint64_t beginPair, uint32_t count, __ubuf__ uint32_t* drainStatus)
{
    const uint32_t rank = static_cast<uint32_t>(group.thread_rank());
    const uint32_t size = static_cast<uint32_t>(group.size());
    for (uint32_t offset = 0U; offset < count; offset += size) {
        const uint64_t pair = beginPair + offset + rank;
        __gm__ void* src = nullptr;
        __gm__ void* dst = nullptr;
        ResolveOne(tables, pair, slotBytes, remoteWork, localWork, src, dst);
        int32_t status = asccomm.read_nbi(batch, dst, src, slotBytes, group);
        if (status != 0U) {
            // 队满：提交已成长次，rank0 drain 释放后重试一次
            const int32_t commitStatus = asccomm.batch_commit(batch, group);
            if (commitStatus != 0U) {
                return commitStatus;
            }
            if (rank == 0U) {
                drainStatus[0] = static_cast<uint32_t>(asccomm.drain(batch));
            }
            group.sync();
            status = static_cast<int32_t>(drainStatus[0]);
            if (status == 0U) {
                status = asccomm.read_nbi(batch, dst, src, slotBytes, group);
            }
        }
        if (status != 0U) {
            return status;
        }
    }
    return 0;
}

template <uint32_t group_lanes, uint32_t thread_capacity = group_lanes>
__simt_vf__ __launch_bounds__(thread_capacity) inline void ResolveGroupVf(
    const __gm__ ResolveTables* tables, uint64_t channel, uint32_t send_buf_idx, uint32_t recv_buf_idx,
    __gm__ uint64_t* timing, uint64_t slot_bytes, uint32_t iterations, uint32_t warmup,
    __ubuf__ uint8_t* batch_buffer, __ubuf__ uint32_t* drain_status)
{
    auto group = cooperative_groups::this_thread_block();
    const uint32_t rank = static_cast<uint32_t>(group.thread_rank());

    __gm__ uint8_t* local = asc::simt::get_local_buffer_addr(channel, send_buf_idx);
    __gm__ uint8_t* remote = asc::simt::get_remote_buffer_addr(channel, recv_buf_idx);
    __gm__ uint8_t* localWork = local + static_cast<uint64_t>(slot_bytes) * SLOT_COUNT;
    __gm__ uint8_t* remoteWork = remote + static_cast<uint64_t>(slot_bytes) * SLOT_COUNT;

    if (rank == 0U) {
        drain_status[0] = 0U;
    }
    group.sync();
    asc::simt::asccomm<> asccomm;
    int32_t status = asccomm.init(nullptr, 0U);
    auto batch = asccomm.make_batch_handle(channel, batch_buffer, BATCH_BUFFER_BYTES, group);
    if (status != 0U) {
        if (rank == 0U) {
            timing[STATUS_INDEX] = static_cast<uint64_t>(status);
        }
        return;
    }

    // warmup 段（不计时）
    if (warmup != 0U) {
        status = SubmitPhase(asccomm, group, batch, tables, remoteWork, localWork, slot_bytes, 0U, warmup,
                             drain_status);
        if (status == 0U) {
            status = asccomm.batch_commit(batch, group);
        }
        if (status == 0U && rank == 0U) {
            drain_status[0] = static_cast<uint32_t>(asccomm.drain(batch));
        }
        group.sync();
        status = static_cast<int32_t>(drain_status[0]);
    }

    uint64_t begin = 0U;
    if (status == 0U) {
        if (rank == 0U) {
            begin = clock();
        }
        status = SubmitPhase(asccomm, group, batch, tables, remoteWork, localWork, slot_bytes, warmup, iterations,
                             drain_status);
        if (status == 0U) {
            status = asccomm.batch_commit(batch, group);
        }
    }

    group.sync();
    if (rank == 0U) {
        const uint64_t issueEnd = clock();
        if (status == 0U) {
            status = asccomm.drain(batch);
        }
        timing[ISSUE_CYCLES_INDEX] = issueEnd - begin;
        timing[COMPLETION_CYCLES_INDEX] = clock() - begin;
        timing[STATUS_INDEX] = static_cast<uint64_t>(status);
        timing[COMPLETED_INDEX] = status == 0 ? iterations : 0U;
        timing[PUBLISH_COUNT_INDEX] = status == 0 ? 1U : 0U;
    }
}

} // namespace

extern "C" __global__ __vector__ void simt_resolve_microbench(
    const __gm__ ResolveTables* tables, uint64_t channel, uint32_t send_buf_idx, uint32_t recv_buf_idx,
    __gm__ void* timing, uint64_t slot_bytes, uint32_t iterations, uint32_t warmup, uint32_t group_lanes)
{
    alignas(128) __ubuf__ uint64_t batchBuffer[BATCH_BUFFER_BYTES / sizeof(uint64_t)];
    alignas(16) __ubuf__ uint32_t drainStatus[1U];
    __gm__ uint64_t* timingWords = reinterpret_cast<__gm__ uint64_t*>(timing);

#define CALL_RESOLVE_VF(lanes)                                                                                           \
    case lanes:                                                                                                          \
        asc_vf_call<ResolveGroupVf<lanes>>(dim3(lanes), tables, channel, send_buf_idx, recv_buf_idx, timingWords,         \
                                           slot_bytes, iterations, warmup,                                               \
                                           reinterpret_cast<__ubuf__ uint8_t*>(batchBuffer), drainStatus);              \
        break
    switch (group_lanes) {
        CALL_RESOLVE_VF(16U);
        CALL_RESOLVE_VF(32U);
        CALL_RESOLVE_VF(128U);
        CALL_RESOLVE_VF(1024U);
    }
#undef CALL_RESOLVE_VF
}

void launch_simt_resolve_microbench(
    void* stream, const void* tables, uint64_t channel, uint32_t send_buf_idx, uint32_t recv_buf_idx, void* timing,
    uint64_t slot_bytes, uint32_t iterations, uint32_t warmup, uint32_t group_lanes)
{
    simt_resolve_microbench<<<1, 0, stream>>>(
        reinterpret_cast<const __gm__ ResolveTables*>(tables), channel, send_buf_idx, recv_buf_idx, timing, slot_bytes,
        iterations, warmup, group_lanes);
}
