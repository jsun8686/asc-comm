# CommRW Batch Read Sample

## Overview

This sample demonstrates how to use the CommRW batch read API to pull data in batches from the other ranks into rank 0 in a single-host multi-NPU environment. Multiple URMA
channels share one Jetty and submit cross-peer read tasks in batches through `make_batch_handle`, `get_handle_ref`, `batch_commit`, and
`drain`. Each rank prepares the data to be sent; rank 0 launches kernels for `--repeats` consecutive rounds (reusing the same multi-channel
handle across rounds), measures the whole-round wall latency and the kernel-side cycles of `read_nbi` posting / `batch_commit` / `drain` per round,
optionally verifies data consistency per round with `--verify`, and the parent process finally aggregates the results of all ranks.

## Supported Products and CANN Software Versions

| Product | CANN Software Version |
| --- | --- |
| Ascend 950PR&950DT products | >= CANN 9.3.0 |

## Directory Structure

```text
14_asccomm_urma_batch_read
├── CMakeLists.txt               // CMake build file
├── asccomm_batch_read.asc        // Host resource setup, multi-round Kernel invocation and latency statistics
├── asccomm_batch_read_kernel.cpp // Batch-read calls and per-phase cycle collection from the AIV Kernel
├── asccomm_batch_read_def.h      // Definitions shared by Host and Kernel
├── README.md                    // Chinese sample documentation
└── README_en.md                 // English sample documentation
```

## Sample Description

### Functionality Description

Rank 0 pulls data segments from the send buffers of all other ranks into its local receive buffer at the same time through the batch read API. Batch submission packages multiple read tasks into
one batch handle and issues them through a single `batch_commit`, reducing the number of submissions. Read tasks rely on completion notifications: `drain` must wait for the whole batch to
complete before rank 0 reads back the receive buffer. Rank 0 can issue `--repeats N` consecutive rounds to validate the stability of multi-round reuse of the same multi-channel handle; `--verify`
enables per-round read-back verification, printing the group index, round index, source rank, and offset on mismatch.
To rule out stale data, `--verify` also zeroes the local receive slices before every round, so only data
actually read back in the current round can pass.

### Sample Specifications

| Item | Description |
| --- | --- |
| Communication Mode | One-to-many batch read from all other ranks into rank 0 |
| Invocation Method | `make_batch_handle`/`get_handle_ref`/`batch_commit`/`drain` within the AIV Kernel |
| Test Scale | `--repeats N` rounds per endpoint group, default 1 |
| Latency Statistics | Whole-round wall latency (host event) and issue/commit/drain phase cycles (kernel `GetSystemCycle`), reported as avg/min/max |
| Data Validation | `--verify` enables per-round read-back verification, off by default |
| Supported Rank Count | 2 to 16, not exceeding the number of available NPUs on the host |

### Implementation Flow

1. The executable directly launches all rank processes (in-process fork, see `examples/aicore/utils/process_manager.h`);
   ranks exchange root info through the TCP control channel specified on the command line (`examples/aicore/utils/rank_sync.h`) and
   create the communication domain, and each rank prepares the local data to be sent.
2. Each rank registers the communication memory and exchanges buffer addresses through the control channel. Rank 0 establishes a URMA channel that shares the Jetty with each peer.
3. Rank 0 launches the kernel round by round per `--repeats`: it constructs a batch handle, fills in a read task reference for each peer, issues a single `batch_commit`, and waits with `drain`;
   each round uses an independent context and the kernel reports per-phase cycles.
4. With `--verify` enabled, rank 0 reads back the local receive buffer and verifies each peer's data segment per round.
5. Rank 0 prints aggregated multi-round latency statistics (wall avg/min/max, per-phase cycle averages), and the parent process aggregates the results of all ranks.

## Compilation and Execution

Follow the steps below in the root directory of this sample to compile and run it. This sample only supports NPU execution mode.

- Configure environment variables

  Configure the environment variables according to the installation method of the CANN development kit on your current environment.

  ```bash
  source ${install_path}/cann/set_env.sh
  ```

  > **Note:** `${install_path}` is the CANN package installation directory. If not specified, it defaults to `/usr/local/Ascend`.

- Run the sample

  Execute the following commands in the sample directory. The executable internally forks all rank processes, so it can be run directly:

  ```bash
  mkdir -p build
  cd build
  cmake -DCMAKE_ASC_ARCHITECTURES=dav-3510 ..
  make -j
  ./asccomm_batch_read tcp://127.0.0.1:29624 <rank_num> [device_list] [--repeats N] [--verify]
  ```

- Launch parameter description

  | Parameter | Default | Description |
  | --- | --- | --- |
  | `<ip:port>` | None | Control channel address (`tcp://ip:port` format) that rank 0 listens on, used for root info exchange and Host-side barriers; use different ports when running multiple instances in parallel |
  | `<rank_num>` | None | Number of ranks to launch, ranging from 2 to 16, and must not exceed the number of available NPUs on the host |
  | `[device_list]` | rank i uses device i | Comma-separated NPU ids bound to rank 0..rank_num-1 in order, e.g. `0,2,4,6`; the count must equal rank_num and ids must not repeat |
  | `[--repeats N]` | 1 | Number of consecutive kernel launch rounds per endpoint group on rank 0, reusing the same multi-channel handle across rounds |
  | `[--verify]` | Off | Enable per-round read-back data verification; when off, only latency statistics are collected to avoid D2H interference |

- Build options description

  | Option | Allowed Values | Description |
  | --- | --- | --- |
  | `CMAKE_ASC_RUN_MODE` | `npu` (default) | Execution mode; this sample only supports NPU execution |
  | `CMAKE_ASC_ARCHITECTURES` | `dav-3510` | NPU architecture, corresponding to Ascend 950PR&950DT products |

- Expected output

  A successful two-rank run of `./asccomm_batch_read tcp://127.0.0.1:29624 2 --repeats 3 --verify` prints per-round latency on rank 0,
  followed by the summary and the final result:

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

  When the parent process prints `Status=FAIL` or any rank reports an error, a batch read, a specific round, or data verification has not completed successfully; the error message carries the group and round index.

## Notes

- Running the sample requires at least 2 NPUs; a single-card environment only supports compilation verification.
- The rank count must not exceed the number of available NPUs on the host, and the running user must have device access permission.
- Compilation depends on the CANN ASC CMake capability and links the CANN `hcomm` library at the link stage.
- Read is a pull operation whose data landing relies on completion notifications: read back the local receive buffer only after `drain` succeeds, otherwise stale data may be read.
- The wall latency is measured by host-side events (kernel execution window only); per-phase cycles are collected by `GetSystemCycle` in the kernel between `PipeBarrier`s and are intended for relative comparison between phases, not absolute time.
- Without `--verify`, no data read-back verification is performed and the latency result excludes D2H overhead; functional validation is equivalent to `--repeats 1 --verify`.
- With `--verify`, the local receive slices are zeroed before every round (synchronous memset, outside the
  timed window); when verification is off, no zeroing is performed so latency measurement is not perturbed.
