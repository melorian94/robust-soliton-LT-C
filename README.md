# Robust Soliton Based Data Transmission Over UDP In C

This project offers a C implementation of **LT (Luby Transform) codes** over UDP, using the **Robust Soliton Distribution** to achieve near-optimal rateless erasure coding. It is used to send files reliably over lossy network channels without retransmission or any type of feedback signal, ideal to be used in conjunction with data diodes. 

---

## Table of Contents

- [How It Works](#how-it-works)
- [Project Structure](#project-structure)
- [Building](#building)
- [Usage](#usage)
  - [Sender](#sender)
  - [Receiver](#receiver)
  - [Recovery](#recovery)
- [Configuration & Tuning](#configuration--tuning)
- [Doxygen Documentation](#doxygen-docs)
- [License](#license)

---

## How It Works

### The Problem with UDP File Transfer

UDP provides the means for transmitting data even through data diodes due to obeying the requirement of sending signals only a single direction, however, packets are often dropped and there is no feedback to isolate which packets must be resent. TCP solves this by having a feedback signal, but cannot be used with secure diodes. 
A possible approach mitigating the drawbacks of using UDP is **erasure coding** which transforms the data before sending so that *any* large enough subset of packets arrived at the receiver is sufficient to reconstruct the original, regardless of which specific packets were lost.

### LT Codes in a Nutshell

LT codes are the first practical **rateless** (fountain) codes. Instead of generating a fixed number of encoded packets, the sender can produce an unlimited stream of encoded packets on the fly. The receiver needs only slightly more than `k` packets (where `k` is the number of original source blocks) to decode — no matter which packets arrive.

Each encoded packet is produced by:

1. Sampling a **degree** `d` from a degree distribution.
2. Choosing `d` source blocks using a seeded PRNG.
3. XOR-ing those `d` blocks together to form the encoded payload.

Decoding uses a **peeling algorithm** (belief propagation on a bipartite graph):

1. Any degree-1 packet directly reveals a source block.
2. That block is XOR-ed out of every other packet that included it, potentially reducing their degree to 1.
3. Repeat until all source blocks are recovered — or declare failure if the graph stalls.

With a good degree distribution the process completes with high probability once `(1 + ε) · k` packets have been received, for a small overhead `ε`.

### The Robust Soliton Distribution
 
The ideal degree distribution for peeling is the **Ideal Soliton Distribution** (ISD):
 
```
ρ(1)   = 1/k
ρ(d)   = 1 / (d · (d-1))   for d = 2 … k
```
 
The ISD is numerically fragile in practice: random fluctuations in received packet counts cause the peeling wave to stall before all blocks are recovered. Luby's **Robust Soliton Distribution** (RSD) adds a correction term τ(d) that introduces a deliberate spike near degree `k/R`:
 
```
τ(d)     = R / (d · k)          for d = 1 … k/R − 1
τ(k/R)   = R · ln(R/δ) / k
τ(d)     = 0                    otherwise
```
 
where `R = c · ln(k/δ) · √k` is derived from the tuning parameters. The final distribution is the normalised sum `μ(d) = ρ(d) + τ(d)`, divided by the normalisation constant `Z = Σ μ(d)` so that probabilities sum to 1.
 
The spike at `k/R` keeps the decoding wave alive under realistic packet loss at the cost of a modest increase in average degree (and thus bandwidth overhead).
 
`rbsoliton.{c,h}` pre-computes the full Probability Mass Function (PMF) and Cumulative Distribution Function (CDF) at construction time in 1-indexed arrays (index 0 unused), then samples degrees in **O(log k)** via binary search on the CDF.
 
The RSD is parameterised by:
 
| Parameter | Meaning |
|-----------|---------|
| `k`       | Number of source blocks per group (`RBS_K`) |
| `c`       | Spike height scaling factor (`RBS_C`, typically 0.01–0.03) |
| `delta`   | Target decode failure probability (`RBS_DELTA`) |
| `R`       | Derived: `c · ln(k/δ) · √k`; controls spike position `k/R` |


### Transmission Strategy

The sender splits the file into fixed-size **groups** (10MB) of `RBS_K` blocks each, then transmits three distinct packet streams in parallel — clear and XOR packets are sent concurrently via two threads; the checksum packet is sent last:

| Stream | Port offset | Content |
|--------|-------------|---------|
| **Clear** | `+0` | All `RBS_K` source blocks, sent once as-is |
| **XOR** | `+1` | Encoded packets: each is the XOR of `d` blocks chosen by the RSD |
| **Checksum** | `+2` | A single XOR-fold of the entire file, sent 5× for reliability |

The receiver uses the checksum packet as a completion signal (via `inotify`), which is why it is sent only after the clear and XOR threads have both finished.

### Packet Format

Each UDP datagram is serialised as a flat byte buffer with the following layout:

| Field       | Size              | Description |
|-------------|-------------------|-------------|
| `file_path` | `FILEIDLEN` (100 B)     | Basename of the source file (identifies the transfer) |
| `file_size` | `TOTALLEN` (8 B)  | Total file size in bytes, big-endian |
| `group_no`  | `GROUPLEN` (4 B)  | Group index within the file, big-endian |
| `part_no`   | `PARTLEN` (4 B)   | Packet index within the group, big-endian. `0xFFFFFFFF` for checksum |
| `data`      | `DATALEN` (1356 B)       | Payload — source block, XOR-encoded block, or checksum |

All multi-byte integers are serialised in **big-endian** order.

### Reproducible Block Selection

Block selection uses **two independent RNG mechanisms** that must be understood together:

1. **The LCG (`rng.h`)** — a single global `RNG` instance is seeded once with the caller-supplied `SEED` before the XOR thread starts. For each encoded packet, `rng_next()` advances the LCG and produces a 32-bit value.

2. **`rand()` inside `sample_indices()`** — that 32-bit value is passed as the `seed` argument to `sample_indices()`, which calls `srand(seed)` and then uses `rand()` with a **Fisher-Yates partial shuffle** to select `degree` distinct block indices from `[0, k)`. The degree itself is sampled via `rs_sample()`, which also draws from `rand()`.

Because the entire sequence — LCG outputs and the `rand()` state they seed — is deterministic from the initial `SEED`, the receiver can reproduce the exact block composition of every XOR packet by replaying from the same `SEED`. No explicit block-index list needs to be transmitted.

> **Note:** The global `RNG` state is written exclusively by the XOR sender thread. The current design upholds this invariant, but any future parallelisation of that thread must protect the state with a mutex.

> **Note:** `rs_sample()` and `sample_indices()` share the global `rand()` state. Calling either from outside the XOR thread, or seeding `rand()` elsewhere after transmission begins, will silently corrupt the block selection sequence.

---

## Project Structure

```
.
├── src
│   ├── rbsoliton.c / rbsoliton.h    # Robust Soliton Distribution sampling
│   ├── rng.h                        # Inline LCG random number generator
│   ├── sender.c   / sender.h        # UDP sender — slices file, encodes, transmits
│   ├── receiver.c / receiver.h      # UDP receiver — collects packets, writes to disk
│   ├── recovery.c / recovery.h      # Peeling decoder — reconstructs original file
├── Doxyfile                # Doxygen configuration file for generating the documentation for this repository
├── LICENSE                 # License file
└── README.md               # Readme file
```

### Module Responsibilities

**`rbsoliton.{c,h}`** — Pre-computes the normalised RSD probability mass function and CDF at construction time. Exposes `rs_sample()` for O(log k) degree sampling via binary search, and `sample_indices()` which seeds `rand()` with a caller-supplied value and performs a Fisher-Yates partial shuffle to return the set of distinct source-block indices for one encoded packet.

**`rng.h`** — Header-only, inline **Linear Congruential Generator** (LCG) using the glibc `rand()` constants (multiplier 1103515245, increment 12345), producing full 32-bit values in `[0, UINT32_MAX]`. Struct-based state allows independent streams; in practice a single global instance is used by the sender.

**`sender.{c,h}`** — Opens the source file, computes its size and group count, then launches two parallel pthreads: one sends all clear blocks, the other sends RSD-encoded XOR packets sized according to the loss estimate. A third sequential thread sends the checksum after both finish.

**`receiver.{c,h}`** — Spawns three threads, each pinned to a CPU core, listening on consecutive UDP ports (clear, XOR, checksum). Each arriving packet is deduplicated via a per-slot sentinel file before being written to disk. Supports two storage modes selected at runtime: **single-file** (all groups concatenated into one data file, enabling post-transfer batch decoding) and **multi-file** (one data file per group, enabling group-by-group real-time stream decoding). The checksum thread creates an `inotify`-compatible marker file on arrival to signal transfer completion to the recovery process.

**`recovery.{c,h}`** — Implements the peeling decoder. Loads stored packets, builds the XOR graph, and iteratively resolves degree-1 nodes until all `RBS_K` source blocks per group are recovered. Reassembles groups in order to reconstruct the original file.

---

## Building
 
### Prerequisites
 
- C99-compatible compiler (GCC ≥ 7 or Clang ≥ 5)
- POSIX sockets, `pthreads`, `inotify` (Linux)
- GNU Make
- No external library dependencies
### With Make
 
```bash
# Build both sender and receiver binaries
make
 
# Build with debug output (DEBUG) or verbose packet tracing (DEBUG2)
make DEBUG=1
make DEBUG2=1
 
# Clean
make clean
```
 
The Makefile produces two binaries: `send` and `recv`.
 
### Compiler Flags of Note
 
| Flag | Purpose |
|------|---------|
| `-O2` | Recommended for production; the RSD sampler and LCG are called per packet |
| `-DDEBUG` | Print RSD degree and block indices for each XOR packet |
| `-DDEBUG2` | Print per-packet serialisation and socket configuration details |
| `-DMIMICK` | Dry-run mode: skips `sendto()` for local testing without a network |
 
---

## Usage
 
### Sender
 
```
./send <IP> <port> <SEED> <filename> <estimated_channel_loss_%>
```
 
| Argument | Description |
|----------|-------------|
| `IP` | IPv4 address of the receiver |
| `port` | Base UDP port; clear packets go here, XOR to `port+1`, checksum to `port+2` |
| `SEED` | 32-bit integer seed for the LCG; must match the value given to the receiver |
| `filename` | Path to the file to transmit |
| `estimated_channel_loss_%` | Integer percentage in [5, 50]; used to size the XOR packet budget |
 
**Example — send `archive.tar` to 192.168.1.10 with seed 42 over a 10% lossy link:**
 
```bash
./send 192.168.1.10 9000 42 archive.tar 10
```
 
The receiver must be listening on ports 9000, 9001, and 9002 before the sender is started.
 
> **Loss estimate:** The sender computes how many XOR packets to generate as:
> `encoded_to_send = ceil((RBS_NEED - K*(1 - loss/100)) / (1 - loss/100))`
> Overestimating loss wastes bandwidth; underestimating risks decode failure. A value 5–10 points above the true loss rate is a safe heuristic. Values above 50% are rejected.
 
### Receiver
 
```
./recv <port> <temp-folder> <storage-mode> <estimated_channel_loss_%>
```
 
| Argument | Description |
|----------|-------------|
| `port` | Base UDP port; clear packets arrive here, XOR on `port+1`, checksum on `port+2` |
| `temp-folder` | Directory where all temporary slice files and the final recovered data are written |
| `storage-mode` | `0` = multi-file (one file per group), `1` = single-file (all groups in one file) |
| `estimated_channel_loss_%` | Integer percentage in [5, 50]; must match (or exceed) the value given to the sender |
 
**Example — receive on port 9000, storing into `./received/`, multi-file mode, 10% loss:**
 
```bash
./recv 9000 ./received/ 0 10
```
 
The receiver must be started before the sender. All three listener threads run indefinitely; stop the process with `Ctrl+C` once recovery is complete.

#### Storage Modes
 
The receiver supports two storage strategies, chosen via the `storage-mode` argument:
 
**Multi-file mode (`0`) — recommended for real-time stream decoding**
 
Each group's clear data and XOR data are stored in separate files named `<fileid>_clear_data.in_<group>` and `<fileid>_xor_data.in_<group>`. As each group file accumulates enough packets, the recovery process can decode and emit that group independently, without waiting for the entire transfer to finish. This is the preferred mode for large files or latency-sensitive pipelines.
 
**Single-file mode (`1`) — simpler, batch decoding only**
 
All clear data is written into a single `<fileid>_clear_data.in` file at the correct byte offset (`(group * RBS_K + part) * DATALEN`), and all XOR data into a single `<fileid>_xor_data.in` file. Decoding can only begin once the full transfer is complete. This mode uses fewer file descriptors and is simpler to reason about, but holds all data in one file until the checksum arrives.
 
In both modes, a **sentinel file** (`_clear_list.in` / `_xor_list.in`, one byte per slot set to `MAGICNUMBER`) is maintained to deduplicate retransmitted or duplicate UDP packets — a slot is written at most once regardless of how many copies arrive.

#### Temporary Files Written to `temp-folder`
 
| Filename pattern | Content |
|-----------------|---------|
| `<fileid>_checksum.in` | Received checksum packet (raw serialised buffer) |
| `<fileid>.finished` | Zero-byte marker created on checksum receipt; triggers `inotify` |
| `<fileid>_clear_data.in` | Clear payload — single-file mode |
| `<fileid>_clear_data.in_<N>` | Clear payload for group N — multi-file mode |
| `<fileid>_clear_list.in` | Clear slot sentinel bitmap — single-file mode |
| `<fileid>_clear_list.in_<N>` | Clear slot sentinel bitmap for group N — multi-file mode |
| `<fileid>_xor_data.in` | XOR payload — single-file mode |
| `<fileid>_xor_data.in_<N>` | XOR payload for group N — multi-file mode |
| `<fileid>_xor_list.in` | XOR slot sentinel bitmap — single-file mode |
| `<fileid>_xor_list.in_<N>` | XOR slot sentinel bitmap for group N — multi-file mode |
 
### Recovery

```
./recovery <input-folder> <file-basename> <SEED> <storage-mode> <expected_channel_loss_%>
```
 
| Argument | Description |
|----------|-------------|
| `input-folder` | Directory containing the temporary files written by the receiver |
| `file-basename` | Basename of the original file (must match what was transmitted) |
| `SEED` | 32-bit LCG seed; must be identical to the value used by the sender |
| `storage-mode` | `0` = multi-file, `1` = single-file; must match the receiver's mode |
| `expected_channel_loss_%` | Integer percentage in [5, 50]; must match the receiver's value |
 
**Example — recover from multi-file storage, same parameters as the sender/receiver above:**
 
```bash
./recovery ./received/ archive.tar 42 0 10
```
 
On success the recovered file is written to `<input-folder>/<file-basename>` (e.g. `./received/archive.tar`), all temporary `.in` files and the `.finished` marker are deleted, and `checksum verification SUCCESS!` is printed to stderr. On failure, the group that could not be decoded is reported and temporary files are cleaned up.
 
#### Recovery Algorithm
 
For each group in the file:
 
1. **Skip if complete** — if all `RBS_K` clear slots are marked in the sentinel file, advance the LCG by `rng_skip(encoded_received)` and move on.
2. **Rebuild index metadata** — replay `rng_next()` once per expected XOR packet slot. For slots where a packet arrived (sentinel == `MAGICNUMBER`), call `sample_indices()` to recover the block indices. Slots where no packet arrived are marked as degree-0 and ignored.
3. **Iterative peeling loop** — repeat until no progress is made:
   - For each XOR packet with `remaining == 1`: the last unknown component is the XOR buffer itself — write it to the clear data file and mark the clear sentinel.
   - For each XOR packet with `remaining > 1`: XOR out any components whose clear block is now known, decrement `remaining`, and write the reduced XOR buffer back to disk.
4. **Failure check** — any packet still with `remaining > 0` after the loop indicates unrecoverable loss; decoding fails for that group.
In multi-file mode, after all groups are decoded their per-group files are concatenated into the final output file and the XOR-fold checksum is computed in the same pass. In single-file mode the data is already in place and only needs truncation.

---

## Configuration & Tuning
 
| Compile-time constant | Meaning |
|-----------------------|---------|
| `RBS_K`     | Source blocks per group; drives memory and decode complexity |
| `RBS_C`     | RSD spike height; higher → more robust but higher packet overhead |
| `RBS_DELTA` | Target decode failure probability |
| `RBS_NEED`  | Minimum packets needed to attempt decoding (`≥ RBS_K`) |
| `DATALEN`   | Payload size in bytes per packet |
| `GROUPSIZE` | `RBS_K * DATALEN` — bytes processed per decode round |
| `FILEIDLEN` | Bytes reserved for the file basename in the packet header |
 
**Block size trade-offs:** Larger `DATALEN` means fewer packets for the same file at the cost of higher per-packet loss impact. Stay below the network MTU minus the packet header to avoid IP fragmentation.

---

## Doxygen Documentation

In order to generate the Doxygen documentation, the Doxygen tools must be installed. Additionally, Graphviz is required to obtain and visualize call graphs and a LaTeX distribution together with GhostScript to render the formulas. The configuration file is provided in the Doxyfile:

```
doxygen Doxyfile
```

## License

This project is licensed under the GNU General Public License v3.0.

This software is used internally at the Politehnica University of Timisoara to upload files through data diodes and recover the missing packets. It is based on Beej's Guide on Network Programming and uses code snippets from Numerical Recipes by William H. Press, Saul A. Teukolsky, William T. Vetterling and Brian P. Flannery.
 
In this form the software serves merely as a proof of concept, it is not optimized. It is part of an internal research project using non-budgetary funds.

Principal Investigator: Alin-Adrian Anton <alin.anton@cs.upt.ro>

Project members: Petra Csereoka <petra.csereoka@cs.upt.ro>

This program is free software: you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation, either version 3 of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
See the GNU General Public License for more details.
You should have received a copy of the GNU General Public License along with this program. If not, see <https://www.gnu.org/licenses/>. 
