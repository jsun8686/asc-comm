# SIMT 解析链微基准（dsa_gather_rmt 移植前置 M0）

## 概述

在 06 样例（SIMT group-batch read 提交速率）的基础上，把每请求的地址计算从
槽位轮转替换为 dsa_gather_rmt 的真实解析链（topk/slots 读 → poolIdx →
hostTbl → kvAddrOff + resTbl，2-3 级依赖式 GM/L2 读，表规模对齐标准点
16×4096/1024 块几何），同口径测量 `IssueTicksPerRequest`——即
"查表 + 算地址 + 构造 WQE + 组批提交 + 队满背压"的端到端单条成本。

判定门（对表 dsa_gather_rmt 现状 112ns/命中）：
- ≤45 ticks/请求 → 移植收益确认（预期单核 2.5-3×），继续全量验证；
- 45-60 → 灰区，结合跨机通道数据裁决；
- >60 → 解析链浮出提交墙，复盘。

样例自带换算口径 1 tick = 1 ns（与 05/06 一致）。

## 编译运行

```bash
cd examples/aicore/asccomm/07_simt_resolve_microbench
mkdir -p build && cd build
cmake -DCMAKE_ASC_ARCHITECTURES=dav-3510 ..
make -j
./simt_resolve_microbench tcp://127.0.0.1:29627 2 read
# 扫组宽 / 复测记录尺寸
./simt_resolve_microbench tcp://127.0.0.1:29627 2 read --group-lanes 16,32,128,1024
./simt_resolve_microbench tcp://127.0.0.1:29627 2 read --group-lanes 128 --payload-bytes 64
```

| 参数 | 默认 | 说明 |
| --- | --- | --- |
| `--group-lanes LIST` | 128 | 组宽（16-2048，幂次） |
| `--iterations N` | 1024 | 计时请求数（须为组宽整数倍；warmup+iterations ≤ 65536） |
| `--warmup N` | 96 | 预热（向上取整到完整轮次） |
| `--payload-bytes N` | 1152 | 单记录字节（标准点口径） |

运行需 ≥2 张本地 NPU（rank 0 发送 / rank 1 接收，fork 本地双卡）。

## 输出

```text
RESULT | API=read-resolve | Mode=GroupBatch | Lanes=128 | DataSize/B=1152 | Requests=1024
       | IssueTicksPerRequest=... | Pair=0-1 | Status=PASS
```

校验为精确校验：host 用自建表逐 pair 复算 dst 槽集合，集合内整槽字节须全为
远端初值（撕裂写一并抓出）——下发速率为本基准唯一主指标。host 预置表恒合法
（链形不含校验分支，其代价可忽略）；全命中（100% 密度）为解析成本上界，
真实 50% 密度只会更省。

## 支持的产品与 CANN 版本

| 产品 | CANN 软件版本 |
|------|-------------|
| Ascend 950PR&950DT 系列产品 | >= CANN 9.3.0 |
