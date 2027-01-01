# The Zynq-7000 processing system around two armv7 cores: the 7z010's memory map, the BootROM's work for a
# Quad-SPI boot, the MPCore region (SCU, GIC, global and private timers), the SLCR, both UARTs, the L2 cache
# controller, devcfg, I2C, Quad-SPI, GPIO, CAN, the Ethernet MACs, the DMA controller, the SD controllers, and storage stubs (model
# gaps) for the rest.
add_library(zynq7000 STATIC
    src/can.cpp
    src/devcfg.cpp
    src/gem.cpp
    src/gpio.cpp
    src/i2c.cpp
    src/mpcore.cpp
    src/pl330.cpp
    src/qspi.cpp
    src/sdhci.cpp
    src/slcr.cpp
    src/soc.cpp
    src/uart.cpp
)
target_include_directories(zynq7000 PUBLIC include)
target_link_libraries(zynq7000 PUBLIC armv7 sim_common PRIVATE crc)

# The boot header's decisions, mostly at compile time.
add_executable(zynq7000_test_boot_header tests/test_boot_header.cpp)
target_link_libraries(zynq7000_test_boot_header PRIVATE zynq7000 mctest)
add_project_test(TARGET zynq7000_test_boot_header LABELS zynq7000 unit)

# The models and the boot, from bare images (tests/soc_programs.s, assembled by
# sims/cpu/armv7/tools/asm_header.py into the checked-in soc_programs.h).
add_executable(zynq7000_test_soc tests/test_soc.cpp)
target_link_libraries(zynq7000_test_soc PRIVATE zynq7000 mctest)
add_project_test(TARGET zynq7000_test_soc LABELS zynq7000 unit)

# The peripherals the boot chain programs, register by register: devcfg, I2C, Quad-SPI, GPIO, CAN, DMA, SD.
add_executable(zynq7000_test_peripherals tests/test_peripherals.cpp)
target_link_libraries(zynq7000_test_peripherals PRIVATE zynq7000 mctest)
add_project_test(TARGET zynq7000_test_peripherals LABELS zynq7000 unit)
