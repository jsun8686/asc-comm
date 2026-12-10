# CommRW Batch Read (Raw Hcomm Endpoint) Example

## Overview

Building on `14_asccomm_urma_batch_read`, this sample replaces the host-side link setup with the
**raw hcomm API**: no HCCL communicator is created. Each rank creates its own Endpoint via
`HcommEndpointCreate`, registers/imports memory through `HcommMemReg`/`HcommMemExport`/
`HcommMemImport`, fills `HcommChannelDesc` by hand (role, port, channel name), and creates the
shared-Jetty multi-channel handle through the EndpointHandle overload of
`asc::make_multi_channel_handle`. The kernel-side batch read logic (`make_batch_handle`,
`get_handle_ref`, `batch_commit`, `drain`) is identical to sample 14; rank 0 issues `--repeats`
rounds and collects latency statistics, with optional per-round `--verify` read-back checks.

Compared with sample 14, this sample has no HCCL dependency: no root-info exchange for a
communicator and no topo file, which makes it suitable for validating the raw hcomm
Endpoint/Channel lifecycle combined with the asc::asccomm batch API.

## Products and CANN Software Versions Supported by This Sample

| Product | CANN Software Version |
| --- | --- |
| Ascend 950PR&950DT series products | >= CANN 9.3.0 |

## Directory Structure

```text
15_asccomm_urma_batch_read_hcomm_endpoint
├── CMakeLists.txt                      // Build project file
├── asccomm_batch_read_hcomm.asc         // Host: raw hcomm link setup, multi-round kernel launch, latency stats
├── asccomm_batch_read_hcomm_kernel.cpp  // AIV kernel: batch read calls and per-phase cycle collection
├── asccomm_batch_read_hcomm_def.h       // Shared host/kernel definitions
├── README.md                           // Chinese sample description
└── README_en.md                        // English sample description
```

## Sample Description

### Function Description

Rank 0 pulls data from the send buffers of all other ranks into its local receive buffer through
the batch read API. Every rank creates its own hcomm Endpoint (EID + device location), registers
its communication buffer and exports the memDesc, exchanges EndpointDesc/memDesc via a control
channel allgather, and imports each peer's memory. It then fills one channel descriptor per peer
in ascending rank order (lower rank acts as SERVER, higher rank as CLIENT; the channel name is
derived symmetrically from the rank pair) and creates the shared-Jetty multi-channel handle via
the EndpointHandle overload. Rank 0 can issue N rounds controlled by `--repeats N` to verify the
stability of reusing one multi-channel handle across rounds; `--verify` enables per-round
read-back verification, printing round, source rank and offset on mismatch.
To rule out stale data, `--verify` also zeroes the local receive slices before every round, so only data
actually read back in the current round can pass.
With `--cores N`, the host repeatedly creates one independent endpoint per core from the same
EndpointDesc (same EID): in hcomm the JettyContext is private to each endpoint object and all
channels created on one endpoint share that single Jetty submission queue (SQ/CQ), so per-core
queue isolation is only achievable through per-core endpoints (the earlier v4.1 scheme of per-core
handles on a single endpoint let concurrent cores overwrite each other's WQEs on the shared SQ;
see Notes).

### Sample Specifications

| Item | Description |
| --- | --- |
| Communication mode | One-to-many batch read from rank 0 to all other ranks |
| Link setup | Raw hcomm: EndpointCreate + MemReg/Export/Import + HcommChannelDesc + make_multi_channel_handle(EndpointHandle) |
| API call mode | `make_batch_handle`/`get_handle_ref`/`batch_commit`/`drain` inside the AIV kernel |
| Test scale | `--repeats N` rounds, default 1 |
| Concurrent cores | `--cores N` sets the kernel blockDim; every core issues all channels. The host creates one independent endpoint per core from the same EndpointDesc (same EID; each endpoint owns a dedicated Jetty, so SQ/CQ are physically isolated) and builds one multi-channel handle on it; every core has its own batch handle/commit/drain, default 1 |
| Latency statistics | Per-round wall latency (host event) and issue/commit/drain cycles (kernel `GetSystemCycle`), avg/min/max |
| Data verification | `--verify` enables per-round read-back verification, off by default |
| Supported rank count | 2 to 16, no more than available NPUs on the host |

### Implementation Flow

1. The executable forks all rank processes (see `examples/aicore/utils/process_manager.h`);
   ranks synchronize over the TCP control channel (`examples/aicore/utils/rank_sync.h`).
2. After ACL initialization, each rank resolves its physical device ID and super-pod location
   fields (phy/sdid/server/superPod), parses its EID from hccl_rootinfo.json by device ID
   (`--eid` overrides), and fills the EndpointDesc.
3. Each rank allocates the communication buffer and fills local data; with `--cores N` it creates
   one independent endpoint per core from the same EndpointDesc (same EID, dedicated Jetty each),
   registers the buffer on every endpoint via `HcommMemReg` (the process-level MR is reused across
   endpoints), and exports the memDesc via `HcommMemExport`; an allgather over the control channel
   exchanges the per-core EndpointDesc/memDesc of all ranks, laid out as `[rank*cores + g]`
   (the allgather also acts as the data-ready sync point).
4. Each rank imports every peer's memory per (peer, core group) via `HcommMemImport`, fills
   channel descriptors in ascending rank order (role by rank order, same port on both ends,
   channel name derived from the rank pair plus core group), and creates the multi-channel handle
   of core group g on its own independent endpoint via `asc::make_multi_channel_handle`,
   which internally creates the shared-queue channels, waits for readiness, and builds the
   device-side entity.
5. Rank 0 launches the kernel round by round: builds the batch handle, adds one read task
   reference per peer, issues a single `batch_commit`, and waits with `drain`; each round uses
   an independent context and the kernel returns per-phase cycles.
6. With `--verify`, each round reads back the local receive buffer and checks every peer slice;
   a kernel-done barrier keeps peer processes alive until rank 0 finishes reading.

## Compilation and Execution

Execute the following steps in the sample root directory to compile and run the sample. This
sample supports only NPU execution mode.

- Environment variables

  Configure environment variables according to the installation of the CANN development kit.

  ```bash
  source ${install_path}/cann/set_env.sh
  ```

  > **Note:** `${install_path}` is the CANN package installation directory. By default, it is
  > installed to `/usr/local/Ascend`.

- Sample execution

  Run the following commands in the sample directory. The executable forks all rank processes
  internally.

  ```bash
  mkdir -p build
  cd build
  cmake -DCMAKE_ASC_ARCHITECTURES=dav-3510 ..
  make -j
  ./asccomm_batch_read_hcomm tcp://127.0.0.1:29625 <rank_num> [device_list] [--repeats N] [--verify] \
      [--eid HEX] [--rootinfo PATH] [--hcomm-port N]
  ```

- Parameter description

  | Parameter | Default Value | Description |
  | --- | --- | --- |
  | `<ip:port>` | None | Control channel address (`tcp://ip:port`) listened by rank 0, used for endpoint/memDesc exchange and host barriers; use different ports for parallel instances |
  | `<rank_num>` | None | Number of ranks, in `2-16`, no more than available NPUs |
  | `[device_list]` | Rank i uses device i | Comma-separated NPU device IDs bound to rank 0..rank_num-1, e.g. `0,2,4,6`; count must equal rank_num with no duplicates |
  | `[--repeats N]` | 1 | Rounds of kernel launches on rank 0, reusing the same multi-channel handle |
  | `[--verify]` | Off | Enable per-round read-back verification; when off, only latency is measured to avoid D2H interference |
  | `[--eid HEX]` | None | Override the local EID (32 hex chars); the same value is used by all rank processes, intended for single-rank debugging only |
  | `[--rootinfo PATH]` | `/etc/hccl_rootinfo.json` | Path of the rootinfo file used to look up the per-device EID; usually generated by HCCL initialization |
  | `[--hcomm-port N]` | 60001 | Base port of the hcomm channel OOB socket; rank pair (i,j) uses `base+i*16+j` so same-host endpoints never collide; use different ports for parallel instances |

- Compilation options

  | Option | Optional Values | Description |
  | --- | --- | --- |
  | `CMAKE_ASC_RUN_MODE` | `npu` (default) | Execution mode; only NPU is supported |
  | `CMAKE_ASC_ARCHITECTURES` | `dav-3510` | NPU architecture for Ascend 950PR&950DT series products |

- Execution result

  Running `./asccomm_batch_read_hcomm tcp://127.0.0.1:29625 2 --repeats 3 --verify` with 2 devices
  prints per-round latency from rank 0, followed by the summary and overall result:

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

  `Status=FAIL` or any rank error indicates a failed batch read, a failed round, or a data
  verification mismatch; the error message carries the round number.

## Precautions

- At least 2 NPUs are required to run the sample; a single-device environment only supports
  compilation verification.
- The rank count must not exceed the number of available NPUs, and the running user needs
  device access permission.
- Compilation depends on the CANN ASC CMake capability and links against the CANN `hcomm`
  library.
- This sample does not create an HCCL communicator and needs no HCCL topo file; however, the
  default per-device EID lookup relies on `/etc/hccl_rootinfo.json` (usually generated by HCCL
  initialization). Use `--eid` when the file is missing.
- Channel roles are assigned by rank order (lower rank SERVER listening, higher rank CLIENT);
  the port is offset by rank pair (`base+i*16+j`, identical on both ends) and channels are matched
  by channelName; `--hcomm-port` is the base port, keep the whole range free.
- **Multi-core concurrency requires one endpoint per core**: in hcomm, all channels created on the
  same endpoint share that endpoint's single Jetty submission queue (SQ/CQ), and concurrent use of
  channels sharing a Jetty is not supported (the `HcommChannelCreateWithConfig` constraint states
  that channels sharing a Jetty must be called serially by the caller). This sample's `--cores N`
  therefore creates one same-EID endpoint per core so every core's handle sits on its own,
  physically isolated queue. Sharing one endpoint across cores (the earlier v4.1 approach) makes
  concurrent `batch_commit` calls overwrite each other's WQEs from the same SQ slot, which shows
  up as silently missing data in verification while every API returns success.
- Read is pull-based: data lands only after completion notification. Read back the local receive
  buffer only after `drain` succeeds, otherwise stale or incomplete data may be observed.
- Wall latency is measured by host events (kernel window only); per-phase cycles are collected
  by `GetSystemCycle` inside the kernel between PipeBarriers and are intended for relative
  comparison only.
- Without `--verify`, no read-back verification is performed and the latency excludes D2H
  overhead; functional validation is equivalent to `--repeats 1 --verify`.
- With `--verify`, the local receive slices are zeroed before every round (synchronous memset,
  outside the timed window); when verification is off, no zeroing is performed so latency
  measurement is not perturbed.
