# CommRW Batch Read样例

## 概述

本样例演示如何使用CommRW批量读接口，在单机多卡环境中由rank 0从其他rank批量拉取数据。多个URMA
Channel共享同一个Jetty，通过`make_batch_handle`、`get_handle_ref`、`batch_commit`和`drain`批量提交
跨peer读任务。程序由各rank准备待发送数据，rank 0按`--repeats`指定的轮数连续下发（多轮复用同一多通道
句柄），每轮统计整轮wall时延与kernel内`read_nbi`下发/`batch_commit`/`drain`三段cycles，可选
`--verify`逐轮回读校验数据一致性，主进程最后汇总所有rank的执行结果。

## 本样例支持的产品及CANN软件版本

| 产品 | CANN软件版本 |
| --- | --- |
| Ascend 950PR&950DT系列产品 | >= CANN 9.3.0 |

## 目录结构介绍

```text
14_asccomm_urma_batch_read
├── CMakeLists.txt               // 编译工程文件
├── asccomm_batch_read.asc        // Host侧资源准备、多轮Kernel调用与时延统计
├── asccomm_batch_read_kernel.cpp // AIV Kernel侧批量读调用与分段cycles采集
├── asccomm_batch_read_def.h      // Host与Kernel共享定义
├── README.md                    // 中文样例说明
└── README_en.md                 // 英文样例说明
```

## 样例描述

### 功能说明

rank 0通过批量读接口同时从其他所有rank的发送缓冲区拉取数据到本端接收缓冲区。批量提交将多个读任务
打包为一个batch handle，通过一次`batch_commit`统一下发，减少提交次数；读任务依赖完成通知，必须通过
`drain`等待整批任务完成后才能回读接收缓冲区。rank 0可按`--repeats N`连续下发N轮，验证同一多通道
句柄多轮复用的稳定性；`--verify`开启逐轮回读校验，校验失败打印组号、轮次、数据来源rank与偏移。
为排除残留数据干扰，`--verify`模式下每轮下发前清零本端接收区分片，只有本轮真正读回的数据才能通过校验。

### 样例规格

| 项目 | 说明 |
| --- | --- |
| 通信模式 | rank 0从其他所有rank的一对多批量读 |
| 调用方式 | AIV Kernel内`make_batch_handle`/`get_handle_ref`/`batch_commit`/`drain` |
| 测试规模 | `--repeats N`指定每分组连续下发轮数，默认1 |
| 时延统计 | 整轮wall时延（host event）与下发/commit/drain分段cycles（kernel `GetSystemCycle`），输出avg/min/max |
| 数据校验 | `--verify`开启逐轮回读校验，默认关闭 |
| 支持rank数 | 2至16，且不超过本机可用NPU数量 |

### 实现流程

1. 可执行文件直接拉起全部rank进程（进程内fork，参见`examples/aicore/utils/process_manager.h`）；
   rank间通过命令行指定的TCP控制通道（`examples/aicore/utils/rank_sync.h`）交换root info并
   创建通信域，各rank准备本端待发送数据。
2. 各rank注册通信内存并通过控制通道交换缓冲区地址，rank 0与每个peer建立共享Jetty的URMA Channel。
3. rank 0按`--repeats`逐轮下发kernel：构造batch handle，为每个peer填充一个读任务引用后统一
   `batch_commit`，`drain`等待整批任务完成；每轮独立context，kernel回传分段cycles。
4. `--verify`开启时逐轮回读本端接收缓冲区并校验各peer分片数据。
5. rank 0汇总输出多轮时延统计（wall avg/min/max、分段cycles均值），主进程汇总所有rank的执行结果。

## 编译运行

在本样例根目录下执行如下步骤，编译并运行样例。本样例仅支持NPU运行模式。

- 配置环境变量

  请根据当前环境上CANN开发套件包的安装方式配置环境变量。

  ```bash
  source ${install_path}/cann/set_env.sh
  ```

  > **说明：** `${install_path}`为CANN包安装目录，未指定安装目录时默认安装至`/usr/local/Ascend`。

- 样例执行

  在本样例目录下执行如下命令。可执行文件内部fork出全部rank进程，直接运行即可。

  ```bash
  mkdir -p build
  cd build
  cmake -DCMAKE_ASC_ARCHITECTURES=dav-3510 ..
  make -j
  ./asccomm_batch_read tcp://127.0.0.1:29624 <rank_num> [device_list] [--repeats N] [--verify]
  ```

- 启动参数说明

  | 参数 | 默认值 | 说明 |
  | --- | --- | --- |
  | `<ip:port>` | 无默认 | rank 0监听的控制通道地址（`tcp://ip:port`格式），用于root info交换与Host侧barrier；并行运行多个实例时错开端口 |
  | `<rank_num>` | 无默认 | 启动的rank数量，取值范围`2-16`，不能超过本机可用NPU数量 |
  | `[device_list]` | rank i使用i号卡 | 逗号分隔的NPU卡号列表，按顺序绑定到rank 0..rank_num-1，如`0,2,4,6`；卡号个数必须与rank_num一致且不可重复 |
  | `[--repeats N]` | 1 | rank 0每个endpoint分组连续下发kernel的轮数，多轮复用同一多通道句柄 |
  | `[--verify]` | 关闭 | 开启逐轮回读数据校验；关闭时只跑时延统计，避免D2H干扰 |

- 编译选项说明

  | 选项 | 可选值 | 说明 |
  | --- | --- | --- |
  | `CMAKE_ASC_RUN_MODE` | `npu`（默认） | 运行模式，本样例仅支持NPU运行 |
  | `CMAKE_ASC_ARCHITECTURES` | `dav-3510` | NPU架构，对应Ascend 950PR&950DT系列产品 |

- 执行结果

  2卡运行`./asccomm_batch_read tcp://127.0.0.1:29624 2 --repeats 3 --verify`成功时，rank 0逐轮输出时延，
  最后输出统计与总结果：

  ```text
  [rank 0] bind device 0
  [rank 1] bind device 1
  [rank 0] endpoint group 0 has 1 peer(s)
  [rank 1] endpoint group 0 has 1 peer(s)
  [rank 0] group 0 round 0/3 | wall=15.20us | issue=512 commit=64 drain=9000 cycles | verify PASS
  [rank 0] group 0 round 1/3 | wall=14.80us | issue=500 commit=62 drain=8900 cycles | verify PASS
  [rank 0] group 0 round 2/3 | wall=15.50us | issue=498 commit=63 drain=9050 cycles | verify PASS
  [rank 0] asccomm_batch_read | rounds=3 | wall avg=15.17us min=14.80us max=15.50us | issue avg=503 commit avg=63 drain avg=8983 cycles | verify PASS
  RESULT | Example=asccomm_batch_read | Status=PASS
  ```

  主进程输出`Status=FAIL`或任一rank报错时，表示本次批量读取、某一轮下发或数据校验未通过，报错信息
  带组号与轮次。

## 注意事项

- 运行样例需要至少2张NPU；单卡环境仅支持编译验证。
- rank数量不能超过本机可用NPU数量，且运行用户需具备设备访问权限。
- 编译依赖CANN ASC CMake能力，并在链接阶段依赖CANN `hcomm`库。
- 读为拉取语义，数据落地依赖完成通知：`drain`返回成功后才可回读本端接收缓冲区，否则可能读到未完成的旧数据。
- wall时延由host侧event测量（仅kernel执行窗口）；分段cycles由kernel侧`GetSystemCycle`采集、
  PipeBarrier夹取，仅用于阶段间相对比较，不换算绝对时间。
- `--verify`未开启时不做数据回读校验，时延结果不含D2H开销；功能正确性验证等价于`--repeats 1 --verify`。
- `--verify`模式下每轮下发前清零本端接收区分片（同步memset，在计时窗口外）；关闭校验时不做清零，时延测量不受干扰。
