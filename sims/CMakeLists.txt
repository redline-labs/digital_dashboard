# Emulators that stand in for real hardware: the device's own firmware on an
# emulated MCU, its board and what is wired to it, on the same topics the real
# device's bridge uses. Workstation-only, like tools/, and never installed.
#
#   common/  what every simulator is wired from: time, IRQ lines, the CAN bus, snapshots, JIT plumbing
#   cpu/     the cores: ISA, interpreter, block engine, JIT
#   soc/     fixed silicon: cores and on-die peripherals at their addresses, and the boot ROM's work
#   peripherals/ IP more than one SoC or fabric carries: a 16550, FlexCAN, what MSCANs share
#   devices/ the parts on a PCB: a flash, a sensor
#   decompile/ C from a core's code: Ghidra's decompiler, told about the core by the core
#   annotations/ what has been worked out about a firmware: names, types, comments, and who said so
#   host/    the serve loop, the zenoh bridge and the debugger every board shares
#   study/   both of those, for an agent and the command line: `sim study BOARD`
#   boards/  a whole product: its SoC, the parts on the PCB, and what is wired to them
#   app/     `sim`, the one executable: a table of the boards
add_subdirectory(common)
add_subdirectory(decompile)
add_subdirectory(annotations)
add_subdirectory(cpu/hc08)
add_subdirectory(cpu/hcs12)
add_subdirectory(cpu/e200)
add_subdirectory(cpu/armv7)
add_subdirectory(cpu/avr)
add_subdirectory(cpu/c166)
add_subdirectory(cpu/mcore)
add_subdirectory(peripherals/flexcan)
add_subdirectory(peripherals/mscan)
add_subdirectory(soc/mpc55xx)
add_subdirectory(soc/atmega32c1)
add_subdirectory(soc/xc2300d)
add_subdirectory(soc/gz60)
add_subdirectory(soc/mc9s12p)
add_subdirectory(soc/zynq7000)
add_subdirectory(soc/sc560002)
add_subdirectory(peripherals/ns16550)
add_subdirectory(devices/spi_nor)
add_subdirectory(devices/spi_eeprom)
add_subdirectory(devices/i2c_regs)
add_subdirectory(devices/eth_phy)
add_subdirectory(firmware/timg)
add_subdirectory(host)
add_subdirectory(study)
add_subdirectory(boards/pdm32)
add_subdirectory(boards/m150)
add_subdirectory(boards/grayhill3k)
add_subdirectory(boards/bd992)
add_subdirectory(boards/blackbox)
add_subdirectory(boards/racegrade_tc8)
add_subdirectory(boards/mk60e5)
add_subdirectory(app)
