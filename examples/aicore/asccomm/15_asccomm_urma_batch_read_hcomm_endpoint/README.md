# CommRW Batch Read（裸hcomm Endpoint建链）样例

## 概述

本样例在`14_asccomm_urma_batch_read`的批量读基础上，将host侧建链方式替换为**hcomm裸接口**：
不创建HCCL通信域，而是由每个rank直接调用`HcommEndpointCreate`创建本端Endpoint，经
`HcommMemReg`/`HcommMemExport`/`HcommMemImport`完成内存注册与远端内存导入，手工填充
`HcommChannelDesc`（角色、端口、通道名），最后经`asc::make_multi_channel_handle`的
EndpointHandle重载创建共享Jetty多通道句柄。kernel侧批量读逻辑（`make_batch_handle`、
`get_handle_ref`、`batch_commit`、`drain`）与14号样例完全一致，rank 0按`--repeats`连续
下发多轮并统计时延，`--verify`逐轮回读校验。

与14号样例相比，本样例不依赖HCCL初始化：无需root info交换创建通信域，也无需拓扑文件，
适合验证hcomm原生Endpoint/Channel生命周期与asc::asccomm批量接口的组合路径。

## 本样例支持的产品及CANN软件版本

| 产品 | CANN软件版本 |
| --- | --- |
| Ascend 950PR&950DT系列产品 | >= CANN 9.3.0 |

## 目录结构介绍

```text
15_asccomm_urma_batch_read_hcomm_endpoint
├── CMakeLists.txt                      // 编译工程文件
├── asccomm_batch_read_hcomm.asc         // Host侧裸hcomm建链、多轮Kernel调用与时延统计
├── asccomm_batch_read_hcomm_kernel.cpp  // AIV Kernel侧批量读调用与分段cycles采集
├── asccomm_batch_read_hcomm_def.h       // Host与Kernel共享定义
├── README.md                           // 中文样例说明
└── README_en.md                        // 英文样例说明
```

## 样例描述

### 功能说明

rank 0通过批量读接口同时从其他所有rank的发送缓冲区拉取数据到本端接收缓冲区。每个rank独立创建
自己的hcomm Endpoint（EID + 设备位置信息），注册本端通信内存并导出memDesc，经控制通道
allgather交换后逐peer导入远端内存；随后按rank升序为每个peer填充一条channel描述
（rank小者为SERVER监听、大者为CLIENT连接，通道名由rank对对称生成），通过EndpointHandle
重载创建共享Jetty多通道句柄。rank 0可按`--repeats N`连续下发N轮，验证同一多通道句柄多轮
复用的稳定性；`--verify`开启逐轮回读校验，校验失败打印轮次、数据来源rank与偏移。
为排除残留数据干扰，`--verify`模式下每轮下发前清零本端接收区分片，只有本轮真正读回的数据才能通过校验。
`--cores N`多核并发时，host为每核用同一份EndpointDesc（同EID）重复创建一个独立endpoint：
hcomm中JettyContext按endpoint对象私有、同一endpoint上所有channel共享唯一Jetty提交队列
（SQ/CQ），故"每核独立队列"必须以"每核独立endpoint"实现（v4.1在同一endpoint上按核建
多通道句柄的方案会让多核并发写同一条SQ互相覆盖，详见注意事项）。

### 样例规格

| 项目 | 说明 |
| --- | --- |
| 通信模式 | rank 0从其他所有rank的一对多批量读 |
| 建链方式 | hcomm裸接口：EndpointCreate + MemReg/Export/Import + HcommChannelDesc + make_multi_channel_handle(EndpointHandle) |
| 调用方式 | AIV Kernel内`make_batch_handle`/`get_handle_ref`/`batch_commit`/`drain` |
| 测试规模 | `--repeats N`指定连续下发轮数，默认1 |
| 并发核数 | `--cores N`指定kernel并发AIV核数（blockDim），每核发全部通道；host为每核用同一份EndpointDesc（同EID）创建独立endpoint并各自建多通道句柄（每个endpoint独享一条Jetty，SQ/CQ物理隔离），每核独立batch handle/commit/drain，默认1 |
| 时延统计 | 整轮wall时延（host event）与下发/commit/drain分段cycles（kernel `GetSystemCycle`），输出avg/min/max |
| 数据校验 | `--verify`开启逐轮回读校验，默认关闭 |
| 支持rank数 | 2至16，且不超过本机可用NPU数量 |

### 实现流程

1. 可执行文件直接拉起全部rank进程（进程内fork，参见`examples/aicore/utils/process_manager.h`）；
   rank间通过命令行指定的TCP控制通道（`examples/aicore/utils/rank_sync.h`）做allgather与
   barrier同步。
2. 各rank初始化ACL后，解析本卡物理ID与超节点位置信息（phy/sdid/server/superPod），并从
   hccl_rootinfo.json按卡号解析本卡EID（`--eid`可显式覆盖），填充EndpointDesc。
3. 各rank分配通信buffer并填充本端数据；`--cores N`时用同一份EndpointDesc为每核创建一个
   独立endpoint（同EID多endpoint，各自独享Jetty），在每个endpoint上`HcommMemReg`注册
   （进程级MR去重复用）并经`HcommMemExport`导出memDesc；控制通道allgather按
   `[rank*cores + g]`交换全体rank的每核EndpointDesc与memDesc（该allgather同时充当数据就绪同步点）。
4. 各rank逐(peer,核组)执行`HcommMemImport`导入远端内存，按rank升序填充channel描述（角色按rank
   大小取SERVER/CLIENT，端口两端同值，通道名按rank对+核组生成），核g的通道集在其独立
   endpoint上调用`asc::make_multi_channel_handle`创建多通道句柄
   （内部完成共享队列通道创建、就绪等待与设备侧实体构建）。
5. rank 0逐轮下发kernel：构造batch handle，为每个peer填充一个读任务引用后统一
   `batch_commit`，`drain`等待整批任务完成；每轮独立context，kernel回传分段cycles。
6. `--verify`开启时逐轮回读本端接收缓冲区并校验各peer分片数据；kernel-done barrier
   确保rank 0读完成前peer侧不释放endpoint/channel/内存注册。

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
  ./asccomm_batch_read_hcomm tcp://127.0.0.1:29625 <rank_num> [device_list] [--repeats N] [--verify] \
      [--eid HEX] [--rootinfo PATH] [--hcomm-port N]
  ```

- 启动参数说明

  | 参数 | 默认值 | 说明 |
  | --- | --- | --- |
  | `<ip:port>` | 无默认 | rank 0监听的控制通道地址（`tcp://ip:port`格式），用于endpoint/memDesc交换与Host侧barrier；并行运行多个实例时错开端口 |
  | `<rank_num>` | 无默认 | 启动的rank数量，取值范围`2-16`，不能超过本机可用NPU数量 |
  | `[device_list]` | rank i使用i号卡 | 逗号分隔的NPU卡号列表，按顺序绑定到rank 0..rank_num-1，如`0,2,4,6`；卡号个数必须与rank_num一致且不可重复 |
  | `[--repeats N]` | 1 | rank 0连续下发kernel的轮数，多轮复用同一多通道句柄 |
  | `[--verify]` | 关闭 | 开启逐轮回读数据校验；关闭时只跑时延统计，避免D2H干扰 |
  | `[--eid HEX]` | 无 | 显式指定本端EID（32位十六进制）；所有rank进程取同一值，仅用于单rank调试 |
  | `[--rootinfo PATH]` | `/etc/hccl_rootinfo.json` | 按卡号解析本卡EID的rootinfo文件路径；文件通常由HCCL初始化生成 |
  | `[--hcomm-port N]` | 60001 | hcomm通道OOB socket基端口：rank对(i,j)实际使用`base+i*16+j`，同机多endpoint监听互不冲突；多实例并行时错开端口 |

- 编译选项说明

  | 选项 | 可选值 | 说明 |
  | --- | --- | --- |
  | `CMAKE_ASC_RUN_MODE` | `npu`（默认） | 运行模式，本样例仅支持NPU运行 |
  | `CMAKE_ASC_ARCHITECTURES` | `dav-3510` | NPU架构，对应Ascend 950PR&950DT系列产品 |

- 执行结果

  2卡运行`./asccomm_batch_read_hcomm tcp://127.0.0.1:29625 2 --repeats 3 --verify`成功时，
  rank 0逐轮输出时延，最后输出统计与总结果：

  ```text
  [rank 0] bind device 0
  [rank 1] bind device 1
  [rank 0] HcommEndpointCreate ok, phy_id=0 sdid=0 server_id=0 super_pod_id=0
  [rank 1] HcommEndpointCreate ok, phy_id=1 sdid=0 server_id=0 super_pod_id=0
  [rank 0] make_multi_channel_handle ok (endpoint overload), channels=1
  [rank 1] make_multi_channel_handle ok (endpoint overload), channels=1
  [rank 0] round 0/3 | wall=15.20us | issue=512 commit=64 drain=9000 cycles | verify PASS
  [rank 0] round 1/3 | wall=14.80us | issue=500 commit=62 drain=8900 cycles | verify PASS
  [rank 0] round 2/3 | wall=15.50us | issue=498 commit=63 drain=9050 cycles | verify PASS
  [rank 0] asccomm_batch_read_hcomm | rounds=3 | wall avg=15.17us min=14.80us max=15.50us | issue avg=503 commit avg=63 drain avg=8983 cycles | verify PASS
  RESULT | Example=asccomm_batch_read_hcomm | Status=PASS
  ```

  主进程输出`Status=FAIL`或任一rank报错时，表示本次批量读取、某一轮下发或数据校验未通过，报错信息
  带轮次。

## 注意事项

- 运行样例需要至少2张NPU；单卡环境仅支持编译验证。
- rank数量不能超过本机可用NPU数量，且运行用户需具备设备访问权限。
- 编译依赖CANN ASC CMake能力，并在链接阶段依赖CANN `hcomm`库。
- 本样例不创建HCCL通信域，无需HCCL拓扑文件；但按卡解析EID默认依赖
  `/etc/hccl_rootinfo.json`（一般由HCCL初始化生成），文件缺失时用`--eid`显式指定。
- 通道角色按rank大小分配（小者SERVER监听、大者CLIENT连接），端口按rank对偏移（`base+i*16+j`，两端
  按同一rank对算出同一端口），通道按channelName配对；`--hcomm-port`为基端口，需避开已占用端口段。
- **多核并发必须"每核独立endpoint"**：hcomm中同一endpoint上创建的所有channel共享唯一Jetty
  （提交队列SQ/CQ），并发使用共享Jetty的channel不被支持（`HcommChannelCreateWithConfig`约束
  "共享Jetty的不同Channel不支持并发使用"）。本样例`--cores N`即为每核重复创建同EID endpoint，
  各核句柄挂在独立endpoint上、队列物理隔离；若多核共用一个endpoint（v4.1做法），两核
  `batch_commit`会从同一SQ槽位起写互相覆盖WQE，表现为读校验静默丢数据且所有API返回成功。
- 读为拉取语义，数据落地依赖完成通知：`drain`返回成功后才可回读本端接收缓冲区，否则可能读到未完成的旧数据。
- wall时延由host侧event测量（仅kernel执行窗口）；分段cycles由kernel侧`GetSystemCycle`采集、
  PipeBarrier夹取，仅用于阶段间相对比较，不换算绝对时间。
- `--verify`未开启时不做数据回读校验，时延结果不含D2H开销；功能正确性验证等价于`--repeats 1 --verify`。
- `--verify`模式下每轮下发前清零本端接收区分片（同步memset，在计时窗口外）；关闭校验时不做清零，时延测量不受干扰。
