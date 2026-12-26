# Gateway Board 26 firmware

**Firmware design** · [SDD (PDF)](docs/gateway-board-SDD.pdf) · [Editable source](docs/sdd/README.md) · [Overleaf ZIP](docs/gateway-board-SDD-Overleaf.zip)

This STM32G491 gateway joins the fill-system CAN-FD network to its Pico-Fi
transport. The board-facing link is UART and preserves the Pico-Fi frame
boundary; conversion to the GroundStation-side I2C framing occurs in Pico-Fi
firmware. The gateway driver only transports complete SEDSNet packets. SEDSNet
discovery and learned subscriptions own routing, so application data is not
manually fanned out.

CMake tracks SEDSNet `main`, using the existing on-disk source when offline,
and fetches SEDS LaunchCore 4.0 (pinned commit) without submodules. See
[SEDSnet source selection](docs/sedsnet-source.md).
LaunchCore derives linker scripts and the boot/OTA layout from
`Bootloader/board_config.h`.

The bootloader is a LaunchCore 3.0 signing bootloader: it runs only images
signed with the team key (`keys/seds-signing.pub`), so `./build.py build`
signs the image and asks for the key passphrase; `--no-sign` builds a bench
bootloader instead. The 32 KiB bootloader region moved slot A to `0x08008000`:
boards on the old layout need one wired factory flash. See
[docs/launchcore-security.md](docs/launchcore-security.md).

## Build and validate

```sh
./build.py build --release
./build.py flash --release --method stm32prog-cli
./build.py clean
./build.py test
./build.py test --all --release
./build.py test --all --release --ultra-soak
```

`./build.py build --release --no-telemetry` builds without fetching or linking
SEDSnet. Local LTC2990 acquisition and persistent flight-state restore remain
available; the watchdog monitors the acquisition worker. CAN/UART network
forwarding, discovery, network reports and OTA streams are disabled.

On Docker hosts that cannot create bridge interfaces (including the Jupiter
validation host), prefix the command with
`SEDS_FIRMWARE_SIM_DOCKER_NETWORK=host`. The linked test requires GroundStation
to label all seven graph nodes, attribute real payload traffic to each board,
and correlate a routed valve command with its returned state ACK.

`--ultra-soak` keeps the normal 16-second full-network test first, then adds a
separate 600,000 ms firmware-time fault/rejoin, command/ACK, and memory-leak
qualification. Commands must execute and return an ACK throughout the soak,
including its final interval.

A factory flash (the default `--image factory`) also erases the board's
LaunchCore persistent store (0x0807F000-0x0807FFFF, pages 254-255), so records
from an older flash layout cannot survive into the new image and block the
store. It wipes the cached flight state, boot identity, recovery floor and
commissioning record, and prints that range and list before flashing. With
`stm32prog-cli` and `st-flash` (1.8.0 or newer) only the store pages are
erased. `dfu` cannot erase a page range, so it mass-erases the whole chip
(including the OTA delta region) before writing the factory image. `st-util`
and `stlink-gdbserver` cannot erase and refuse unless you pass
`--keep-persist`. Pass `--keep-persist` to keep the store, or
`--erase-persist` to erase it with an app-only flash.

The normal flash workflow writes the complete `.factory.bin` at `0x08000000`.
Run `./build.py flash --help` for other host programmers. OTA packages use the
`.seds` extension and select delta or full-image recovery from the BSP layout.

`config/sedsnet.json` is the board-owned schema. `sim/board.json` declares the
STM32G491 memory limits and UART/CAN/peripheral model. The full test suite adds
release/OTA builds, long-duration memory probes, framed Pico-Fi traffic, fault
injection, and linked discovery, synchronization, and bidirectional command/ACK
validation through the GroundStation path.


### Power loss during a store write

A power loss during a store write does not need the store erase a factory
flash does. During the boot
phase (from `persistent_store_boot_begin` until `persistent_store_runtime_start`,
while MAIN is the only store user) every `persistent_store_init()` first undoes
a store write that a power loss cut off
(`launchcore_persist_repair_interrupted_strict` in `Core/Src/persistent_store.c`):
an interrupted provisioning, an interrupted compaction or a torn last record.
The first call is in `persistent_store_boot_begin`, before the boot identity
and the controls are checked; later boot-time callers run it again, which
changes nothing on a healthy store. After the boot phase
`persistent_store_init()` only checks (strict probe). Every value a write
reported as stored stays; the value being written is the old or the new one.
Before this the board refused its store after such a power loss until the
store was erased. The Flight Computer and the Valve and Actuator boards do the
same.

A bank that holds no journal commit (an interrupted provisioning, or bytes an
older layout left there) is erased without being refused. With no committed
bank left the store is VIRGIN, and the boot provisions boot identity 1 exactly
like a new part: there is no stored value to keep, and none is invented. A
boot-time store write that fails without a power loss can also leave a torn
record; the failed write already turned the controls off for that boot, and the
next boot-phase `persistent_store_init()` undoes the record.

Damage no interrupted write leaves (a damaged record followed by more data, a
damaged header, equal generations, read errors) is not changed and is still
refused: the controls stay off and `g_persistent_store_errors` counts it. The
reason is kept in RAM for the debugger: `g_persistent_store_boot_health` is the
LaunchCore strict health after the repair of the last boot-phase
`persistent_store_init()` (1 virgin, 2 healthy, 3 corrupt, 4 ambiguous,
0 unknown/read error), and `g_persistent_store_repairs` is 1 once any
boot-phase call repaired the store (until the next restart). Nothing reports
these over the network yet.

A record that was written completely but later fails its CRC, with only erased
flash after it, looks exactly like a torn append, so the repair drops it and
the key reads its previous value. On the STM32G4 a changed flash double word
fails the ECC check instead of reading back as a valid but wrong value, so
this is practically unreachable.

Not handled yet: a power loss while a flash double word is programmed can leave
one that fails the ECC check. Reading it raises an NMI, and `NMI_Handler` here
loops forever (the board is dead until the watchdog, if it already runs,
resets it, and the next boot reads the same word). The Flight Computer and the
Valve and Actuator boards treat such a word in a store read as damage, which
the repair above then removes.

Each boot-phase `persistent_store_init()` on a healthy store costs one strict
probe, as before; the repair writes only when it finds an interrupted write.
`tests/test_store_power_loss.py` runs the production store code over the
LaunchCore journal on a model of this store (4 KiB, two 2 KiB pages, 8-byte double-word programming), cutting power at every
program unit and erase.

## Regenerating with STM32CubeMX

Open the checked-in `.ioc` file and generate with the CMake toolchain. Keep user
code enabled. The `.ioc` is the source of truth for the ThreadX and USBX pool
sizes; unit tests compare those values with the generated Azure RTOS headers so
regeneration cannot silently shrink, grow, or repartition the pools.
The application ThreadX pool is 65,408 bytes (`TX_APP_MEM_POOL_SIZE`). It
was reduced from 75,776 bytes in the October 2026 allocator admission change
(which also quadrupled the CAN RX ring) to keep static RAM inside the
STM32G491 limit; the `.ioc` now matches the header. The separate large-allocation
emergency pool remains 16 KiB. Qualification retains the 1 KiB minimum normal-pool
reserve rather than accepting near-exhaustion as a passing result.
Simulator test images (`SEDS_FIRMWARE_SIM_TEST`) carry extra probe RAM, so
they build the application pool 1 KiB smaller (`SIM_TEST_APP_POOL_RESERVE`,
in a user-code block of `app_azure_rtos_config.h`); flight images keep 65,408.

The top-level CMake project is board-owned and reconnects generated STM32
sources with SEDSNet, LaunchCore, its generated linker scripts, persistence, and
the simulator probes. After generation, run
`python3 build.py test --full --release` before flashing or committing.

## Throughput measurement

[Gateway throughput measurement](docs/throughput.md): DWT cycle-profile and
synthetic-load builds, the `sim/throughput.py` scenario (600 frames/s target)
and the bench procedure for real-cycle numbers.

## Hardware watchdog

[Board watchdog configuration and validation](docs/watchdog.md). Build with
`./build.py build --release --watchdog`.
Watchdogs are enabled by default and require the matching bootloader.
Use `--no-watchdog` only for a diagnostic build.
## Memory pressure and forwarding

The telemetry loop drains TX before and between short CAN receive slices. Discovery
and time-sync maintenance continue regularly. SEDSNet 4.0.35 avoids duplicate route
and schema buffers and can reject new work before transient allocations consume
space needed for dispatch.

Build the allocator experiment with `./build.py build --release --allocator tlsf`.
ThreadX still schedules the threads. In TLSF builds, the registered admission probe
checks free bytes and, for larger requests, the largest contiguous free block. It
reserves 4 KiB for normal work and a smaller 512-byte reserve for ACK processing.
`g_gateway_memory_admission_drops` counts refused operations; it is distinct from
`g_rx_dropped_frames` (CAN ring overruns) and the allocator failure/panic counters.
Refusals do not create allocated error-log packets. Default ThreadX allocator
builds do not register this TLSF-specific probe.

The allocator pool sizes are unchanged. Fixed queue preallocation is 1 KiB per
queue, while the shared retained-memory ceiling remains 16 KiB. The reduced
preallocation releases scratch headroom; overflow remains bounded.

The tested gateway/Pico UART pair runs at 1,000,000 baud (`Pico1M` preset); both
ends must match. This is separate from the 115200-baud radio link. Hardware tests
show reduced CAN loss, not lossless service or indefinite OOM immunity. Soak tests
must monitor forwarding, all board liveness, pressure refusals, allocator failures,
and ring overruns together.

## SEDSnet build configuration

Use `python3 build.py build --release --sedsnet-ref dev` to build the current
SEDSnet `dev` commit. The same option is accepted by `test` and `flash`.
Normal builds continue to select `main`. Each branch has its own source cache;
when the network is unavailable the last usable on-disk source is retained.
The selected revision is printed during configure. An explicit CMake source
override remains local and is never fetched or reset.

Compact CMake builds initialize the packet store before router startup with a
2 KiB payload arena and 64 handles. Including the handle table, the store reserves
4 KiB from the existing allocator pool. An 8 KiB payload arena with the same handle
count reserves 10 KiB before carrying any payload, leaving less scratch space for
discovery and fragmented ingress. `GATEWAY_PACKET_ARENA_BYTES` and
`GATEWAY_PACKET_ARENA_HANDLES` remain configurable CMake cache options.

Use `--allocator tlsf --packet-store compact` to exercise this configuration.
SEDSnet 4.3.1 retains existing heap payloads when optional arena parking cannot fit
them; an arena fallback does not mean that a network frame was dropped. Total
allocator pools, queue limits, and admission reserves still apply. A larger arena
should be selected only after measuring its effect on scratch headroom and
sustained forwarding. `--packet-store heap` disables optional arena parking.
It is separate from TLSF, which replaces only board-owned telemetry allocation
hooks; ThreadX scheduling continues unchanged. The gateway carves an 8 KiB fallback pool from the existing TLSF region,
using 32 blocks of 256 bytes. Ordinary allocation is attempted first; failed
requests up to 8 KiB can claim a contiguous run of fallback blocks. This covers
both the captured 676-byte OOM and discovery decode scratch without moving live
pointers or adding another payload copy. Pool exhaustion still rejects admission.
When ordinary scratch allocation fails, admission checks the fallback capacity
for the largest buffer and control reserve, and temporarily probes the remaining
budget in ordinary 128-byte blocks (at most 128 probes). It frees every probe
before returning. This prevents both fallback exhaustion and permanent discovery
starvation when smaller free blocks remain.
`g_gateway_large_slot_live` / `g_gateway_large_slot_peak` count live/peak fallback
allocations; `g_gateway_admission_last_additional` / `g_gateway_admission_last_largest`
record the last refused demand. The arena does not compact
arbitrary application allocations, and queue parking remains uncompressed.

```sh
python3 build.py test --release --allocator tlsf --packet-store compact
python3 build.py flash --release --allocator tlsf --packet-store compact \
  --pico-baud 1000000 --method stm32prog-cli
```

`--packet-store compact` uses `main` by default, as does heap storage.
Use `--sedsnet-ref dev` only for an explicit development comparison. Both Pico UART ends must
use the same baud; 1 Mbaud is the paired Pico build, independent of the 115200
radio link. The board-owned watchdog is enabled by default; use its
matching factory bootloader. `--packet-store heap` disables the arena.
The new arena API must be present in an offline fallback; an older source is
rejected clearly. This candidate is for testing; linked ten-minute qualification
and a throughput claim remain pending.

CAN receive admission lets a sender use the whole ring while capacity remains. Only when the ring is full, an incoming quiet board can displace a queued frame from the board occupying the most slots; priority arbitration IDs and the consumer's tail slot are protected. FIFO order of retained frames is preserved. `g_can_rx_peer_dropped` counts displaced frames, while `g_can_rx_sender_frames` and `g_can_rx_sender_dropped` expose ingress and losses per board token. This is an overload fallback, not a lossless-delivery guarantee; legacy CAN IDs do not identify the logical priority of opaque compact/chunk frames.

Gateway uses its private STM32 CRC peripheral for the existing IEEE CRC-32 checks after startup reference-vector and incremental-state checks succeed. Unsupported inputs and simulator builds retain the software table implementation. The CRC adapter preserves the interrupt mask and bounds each protected call to 4096 bytes; it does not allocate memory. `g_gateway_crc_hw_state` reports 1 for hardware active or 2 for software fallback.

The shared CAN side retains up to 32 header templates, compared with 16 previously, so frequent DAQ traffic is less likely to evict quiet-board compact headers. This uses bounded heap metadata within the unchanged allocator pool; live qualification must check both traffic delivery and peak allocation.

### Command and ACK admission

The CAN callback uses SEDSnet's logical packet priority for every compact or
fragmented frame. Commands and valve confirmations use priority 200; protocol
ACKs, schema, and discovery carry their library priority. These use the low CAN
arbitration band and cannot be evicted by ordinary telemetry in the RX ring. A
priority frame can replace telemetry from its own sender when that sender has
the largest backlog. The gateway, actuator, valve, and GroundStation configs
need the matching update; this does not replace end-to-end qualification.

For a passive route capture with TLSF, write `g_gateway_peer_probe_request`: 1
for GS, 2 for AB, 3 for VB, or 4 for DAQ. The foreground task exports one peer
to `g_gateway_peer_probe_json`; inspect `g_gateway_peer_probe_result` before
reading it. The probe reserves scratch headroom before using a temporary 1 KiB
buffer, returns an error under pressure, and frees the buffer after ten seconds
or request 5. It is idle unless explicitly requested. Full topology exports
are unsuitable for this board's live memory budget.

## Return-route liveness under memory pressure

Use SEDSnet main/dev commit `6568de6` (4.1.4) or newer. Earlier versions can expire a live GroundStation return route when allocator admission refuses its discovery updates, while commands still reach CAN boards. Router and Relay now refresh a known ingress peer from CRC-valid self-describing frames before payload admission, without allocating or modifying schema/reachability. Small pressure keepalives use bounded control headroom. Rebuilding this board fetches the latest selected main/dev source.

TLSF allocation and compact packet stores are enabled by default in both `build.py`
and direct CMake builds. Use `--allocator threadx --packet-store heap` for an
explicit fallback; direct CMake accepts
`-DTELEMETRY_USE_TLSF=OFF` and `-DSEDSNET_COMPACT_PACKET_STORE=OFF`. ThreadX still schedules all firmware tasks.

## UART integrity recovery

After a packed SEDSnet UART side is created, the Gateway enables the Data CRC32
profile in its existing 1028-byte receive window. Initialization alone retains
opaque framing. Failed Data checks and framing noise enter bounded retained-byte
rescan; a valid Data frame restores alignment without resetting the link. Valid
parents remain whole even when their payload contains UART magic. Local Command
and raw ASCII frames inside a damaged span, including genuine diagnostics, are
quarantined until valid Data restores framing. Clean-boundary commands retain
their existing format. This is integrity checking, not authentication.

Foreground receive keeps the existing 512-byte and 1 ms service limits, with
bounded scan/CRC work. One already-started frame callback completes atomically;
the next candidate waits when the deadline expires. These native controls do
not establish physical UART timing or the historical outage's cause.
