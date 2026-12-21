/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software; you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * See the License for details.
 */

#ifndef EXAMPLES_SIMT_RESOLVE_COMMON_H
#define EXAMPLES_SIMT_RESOLVE_COMMON_H

#include <cstdint>

namespace simt_resolve {

constexpr uint32_t SLOT_COUNT = 64U;             // 收发槽轮转数（校验用）
constexpr uint32_t MIN_GROUP_LANES = 16U;
constexpr uint32_t MAX_GROUP_LANES = 2048U;
constexpr uint32_t MAX_PAYLOAD_BYTES = 256U * 1024U * 1024U;

constexpr uint32_t ISSUE_CYCLES_INDEX = 0U;      // 首下发 → 末次提交返回
constexpr uint32_t COMPLETION_CYCLES_INDEX = 1U;
constexpr uint32_t STATUS_INDEX = 2U;
constexpr uint32_t COMPLETED_INDEX = 3U;
constexpr uint32_t PUBLISH_COUNT_INDEX = 4U;
constexpr uint32_t TIMING_WORDS = 5U;

// 解析表（device，host 预置）：形状对齐 dsa_gather_rmt 标准点几何
// numReq=16 × qc=4096 → 65536 pair；poolCap=16；W_src=64（hostBlkNum=1024）；
// W_dst=8；blockSize=16（bsShift=4 移位几何）。表值为工作区字节偏移。
// 工作区几何：收发各 (SLOT_COUNT + wDst*blockSize) 个 slot（64+128），
// src/dst 偏移经表链解析后恒落于工作区内。
struct ResolveTables {
    uint64_t topk;        // [numReq*qc] int32 token 位置
    uint64_t slots;       // [numReq*qc] int32 目标 slot
    uint64_t poolIdx;     // [numReq] int32 池行
    uint64_t hostTbl;     // [poolCap*W_src] int32 源物理块
    uint64_t resTbl;      // [numReq*W_dst] int32 目标物理块
    uint64_t kvAddrOff;   // [hostBlkNum] int64 源块 → 远端工作区字节偏移
    uint64_t numReq;      // batch 行数
    uint64_t queryCount;  // 每请求槽位宽
    uint64_t poolCap;
    uint64_t wSrc;
    uint64_t wDst;
    uint64_t hostBlkNum;
    uint64_t blockSize;
    uint64_t bsShift;
    uint64_t reserved;
};

} // namespace simt_resolve

#endif // EXAMPLES_SIMT_RESOLVE_COMMON_H
