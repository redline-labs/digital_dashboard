---
title: Simulators
nav_order: 3.5
---

# Simulators

A simulator under `sims/` stands in for a piece of hardware: the device's own
firmware on an emulated microcontroller, its board, and what is wired to its
connector. It puts the device on the same topics, in the same schema, as the
node that would bridge the real one, so the nodes, apps and tools downstream run
unchanged against it. That makes it the place to develop a configuration, a
decoder or a dashboard page before the hardware is on the bench.

Simulators run on a workstation and never ship, like `tools/`. The firmware they
run belongs to the device's maker and is never in the tree: each simulator's page
says where it looks for it.

They are one executable, `build/sims/app/sim`, which runs one board per process:

```
sim list                    the boards
sim serve pdm32 [options]   the board on the bus, its CAN on zenoh
sim run pdm32 [options]     the board for a while, from the command line
sim serve pdm32 --help      that board's options
sim study blackbox          its firmware as C, and what is known about it
```

On the bus, in health topics and to an agent's `app_launch`, a board goes by the
name in the table (`pdm32_sim`). Different boards can run at the same time; the
MCP `sim_*` tools then take `board` to say which one is meant.

| Simulator | Stands in for | Needs | Page |
|---|---|---|---|
| `pdm32_sim` | A MoTeC PDM32 power distribution module on a CAN bus, as `can_bridge` would put a real one on `vehicle/can0`. | the PDM32 application image from PDM Manager | [pdm32_sim](pdm32.html) |
| `m150_sim` | A MoTeC M150 ECU running an M1 application, its three CAN buses on zenoh as `can_bridge` would put a real unit's. | a flash image built outside the tree (an MVP kernel and an M1 application) | [m150_sim](m150.html) |
| `grayhill3k_sim` | A Grayhill 3K CANopen keypad running its own firmware, its CAN on zenoh as `can_bridge` would put a real one's. Keys are pressed and indicators read back through the agent tools. | the keypad's flash and EEPROM images | [grayhill3k_sim](grayhill3k.html) |
| `blackbox_sim` | A Turbosmart Black Box electronic wastegate controller running its own firmware, its CAN on zenoh as `can_bridge` would put a real one's. No motor or wastegate is modelled. | a dump of a unit's flash | [blackbox_sim](blackbox.html) |
| `racegrade_tc8_sim` | A RaceGrade TC8 eight-channel thermocouple amplifier running its own firmware, its CAN on zenoh as `can_bridge` would put a real one's. Temperatures are set by name. | an image of a unit's flash | [racegrade_tc8_sim](racegrade_tc8.html) |
| `mk60e5_sim` | A Continental MK60E5 ABS and stability controller running its own firmware in a simulated BMW E92 M3 that it brakes, its powertrain CAN on zenoh as `can_bridge` would put the car's. | a unit's flash (a `.0pa` programming file, an ELF or a raw image) | [mk60e5_sim](mk60e5.html), [its car](mk60e5-car.html) |
| `bd992_sim` | A Trimble BD992 GNSS receiver running its own firmware on an emulated Zynq-7010, its CAN on zenoh. Work in progress: CAN works, but there are no satellites. | the receiver's firmware (`.timg`) | [bd992_sim](bd992.html) |

[sim study](study.html) is for working out what a firmware does: its functions as
C, and the names, types and comments an agent or a person gives them. Every
board has it.

## Building blocks

What the simulators are built from; [Adding a simulator](../developing/adding-a-simulator.html)
is the how-to.
`sims/` is sorted by what a thing is: `common/` is what everything is wired
from, `cpu/` holds the cores, `soc/` the fixed silicon around them,
`peripherals/` what several SoCs share, and `boards/` the products. A SoC or a board is never configured at run time; a
variant is a new type.

| Library | Directory | What it is | Page |
|---|---|---|---|
| `sim_common` | `sims/common` | Simulated time, nets, interrupt lines, a CAN bus between simulated controllers, snapshots, model-gap warnings; and (`sim_common_jit`) the JIT's host side every core's JIT shares. | [common](common.html) |
| `hc08` | `sims/cpu/hc08` | The CPU08 core: instruction set, machine, S-records, and interpreter, block and JIT engines. | [hc08](hc08.html) |
| `e200` | `sims/cpu/e200` | The e200z6 core (MPC55xx): Book E, the MMU, SPE single precision, a 32-bit machine, an assembler, and interpreter, block and JIT engines. | [e200](e200.html) |
| `armv7` | `sims/cpu/armv7` | The Cortex-A9 core (Zynq-7000): A32 and T32, the short-descriptor MMU, VFPv3 and Advanced SIMD; a machine of one to four cores on a little-endian bus, run in slices; interpreter, block and (on AArch64 and x86-64 hosts) JIT engines. | [armv7](armv7.html) |
| `avr` | `sims/cpu/avr` | An 8-bit AVR core: instruction set, machine, disassembler, assembler, and interpreter, block and (on x86-64 hosts) JIT engines. | [avr](avr.html) |
| `c166` | `sims/cpu/c166` | The C166S V2 core (XC2000): instruction set, machine with the interrupt nodes and the PEC, disassembler, and interpreter, block and (on x86-64 hosts) JIT engines. | [c166](c166.html) |
| `hcs12` | `sims/cpu/hcs12` | The HCS12 (CPU12) core: instruction set, machine, disassembler, and interpreter, block and (on x86-64 hosts) JIT engines. | [hcs12](hcs12.html) |
| `mcore` | `sims/cpu/mcore` | The M·CORE M340 (SC560002): instruction set, machine with the protection unit and the cache, a cost model in cycles, disassembler, and interpreter, block and (on x86-64 and AArch64 hosts) JIT engines. | [mcore](mcore.html), [hardware notes](mcore-core.html), [timing](mcore-timing.html) |
| `sim_decompile` | `sims/decompile` | C from a core's code: Ghidra's decompiler, told about the core by constexpr tables and P-code. Every core has its half. | [sim study](study.html) |
| `sim_annotations`, `sim_study` | `sims/annotations`, `sims/study` | What is known about a firmware, in SQLite with its history; and the methods that apply it to the C. | [sim study](study.html) |
| `gz60` | `sims/soc/gz60` | The MC68HC908GZ60's modules around the core, MSCAN included. | [gz60](gz60.html) |
| `atmega32c1` | `sims/soc/atmega32c1` | The ATmega32C1's modules around the AVR core: ports, timers, CAN, EEPROM, watchdog. | [atmega32c1](atmega32c1.html) |
| `xc2300d` | `sims/soc/xc2300d` | The XC2331D's modules around the C166 core: ports, timers, capture, PWM, ADC, USIC, MultiCAN. | [xc2300d](xc2300d.html) |
| `mc9s12p` | `sims/soc/mc9s12p` | The MC9S12P32's modules around the HCS12 core: clocks and watchdog, ports, timer, ADC, flash, MSCAN. | [mc9s12p](mc9s12p.html) |
| `sim_mscan` | `sims/peripherals/mscan` | What every Freescale MSCAN has in common: message buffers, filters, bit timing, transmit order. | [mscan](mscan.html) |
| `sim_flexcan` | `sims/peripherals/flexcan` | FlexCAN2, a CAN controller several SoCs carry: bus timing, arbitration, message buffers, error states, and faults of the wire. | [flexcan](flexcan.html) |
| `mpc55xx` | `sims/soc/mpc55xx` | The MPC5554 around the e200 core: memory map, boot ROM's reset work, INTC, FlexCAN A-C, eSCI console, stubs. | [mpc55xx](mpc55xx.html) |
| `sc560002` | `sims/soc/sc560002` | The SC560002 around the M·CORE: memory map, interrupt controller, MIOS timers, queued SPI, SCI, ports, FlexCAN, flash with its error code, memory errors, clock and resets. | [sc560002](sc560002.html), [timers](sc560002-timers.html), [serial](sc560002-serial.html), [CAN](sc560002-can.html), [flash](sc560002-flash.html), [errors, clock, reset](sc560002-system.html) |
| `zynq7000` | `sims/soc/zynq7000` | The Zynq-7010 around two A9 cores: memory map and OCM remap, the BootROM's work for a Quad-SPI boot, the GIC and MPCore timers, SLCR, UARTs, Quad-SPI, devcfg, I2C, GPIO, CAN, DMA and SD, stubs. | [zynq7000](zynq7000.html) |

## The host and the debugger

Every simulator's `serve` is the same host (`sims/host`): its config binds each
of the device's CAN ports to a bus, as `can_bridge` binds an adapter's
channels. A device with one port takes a mapping (`can: {name: can0}`); one
with several names them (`can: {CAN1: {name: can0}, CAN2: off}`).

Its agent methods are the same for every board too: `status`, `can.send` and
`can.recv`, `serial` and `serial.send` for a board with serial ports, `console`
for one that prints text, and `io` (MCP `sim_io`), which lists the device's named
signals with their values, units and ranges. The debugger reads and sets signals
by the same names. `sim list --json` says what each board takes, and the MCP
server's `sim_boards` is that list.

Every simulator also has the same debugger (`sims/host/debug`), reached through
its agent methods and the MCP `sim_*` tools:
- running and stepping: `run`, `step` (and over a call), `finish`;
- by the firmware's C, where there is one for it: stopping at a line, stepping by lines, variables by name and
  type (see [sim study](study.html#debugging-by-the-c));
- stopping: breakpoints by function or address, watches on memory (stopping or recording), with conditions;
- reading: values by name (registers, symbols at 8, 16 or 32 bits or as a float, addresses, and the device's own names), registers, disassembly from the same tables the CPU executes, a backtrace, memory;
- snapshots of the whole device;
- profiling, on the c166, hcs12, mcore and armv7 boards: `profile.start` / `stop` / `clear` / `status` / `save` (MCP
  `sim_profile`). On a c166, an hcs12 and an mcore it is for [sim study](study.html#what-the-simulator-saw). On an armv7 they
  record every instruction that runs and every indirect branch taken (`blx` through a register, jump tables,
  `tbb`/`tbh`, loads to the pc) with its target. These are what a disassembler cannot find by reading the code.
  `save` writes text: `R start end arm|thumb` for each run of executed code, and
  `E site target call|jump count arm|thumb` for each edge. Returns are counted, not kept. While recording, the
  cores run the block engine's loop, because the JIT's chained blocks hide their branches: on the BD992 that is
  about 8 s of wall time per simulated second.

A device with Ethernet is cabled to a gateway (`sims/host/net`), a small router
on 10.0.2.0/24 with ARP, a DHCP server, ping and TCP. Host ports are forwarded
through it to the device's ports, so a browser or a node on the host connects
to the simulated device as it would to a real one. Only connections from the
host to the device exist; the gateway has nothing behind it.
