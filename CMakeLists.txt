cmake_minimum_required(VERSION 3.22)

#
# This file is generated only once,
# and is not re-generated if converter is called multiple times.
#
# User is free to modify the file as much as necessary
#

# Setup compiler settings
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


# Define the build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

# Set the project name
set(CMAKE_PROJECT_NAME gateway_board)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Core project settings
project(${CMAKE_PROJECT_NAME})
option(ENABLE_TELEMETRY "Enable the telemetry subsystem" ON)

message("Build type: " ${CMAKE_BUILD_TYPE})

# Keep the complete network feature set in the 512 KiB part. Apply the
# release LTO to the HAL/object libraries as well
# as the application, so unused cross-file driver paths can be removed.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()


# Enable CMake support for ASM and C languages
enable_language(C ASM)
option(GATEWAY_HIL_DIAGNOSTICS
    "Expose one-shot SEDSNet topology/runtime snapshots for ST-Link diagnosis" OFF)
if(GATEWAY_HIL_DIAGNOSTICS)
    add_compile_definitions(GATEWAY_HIL_DIAGNOSTICS=1)
endif()
option(SEDS_FIRMWARE_SIM_TEST "Enable simulator-only network observability" OFF)
if(SEDS_FIRMWARE_SIM_TEST)


    add_compile_definitions(SEDS_FIRMWARE_SIM_TEST=1)
endif()

# Create an executable object type
add_executable(${CMAKE_PROJECT_NAME})
if(SEDS_FIRMWARE_SIM_TEST AND ENABLE_TELEMETRY)
    # Inactive allocator probes are read-only zeroes in TLSF builds; LTO
    # still needs explicit roots so the debugger can resolve their symbols.
    target_link_options(gateway_board PRIVATE
        -Wl,--undefined=g_telemetry_emergency_pool_available
        -Wl,--undefined=g_telemetry_alloc_emergency_recoveries
    )
endif()
option(SEDSNET_COMPACT_PACKET_STORE "Use bounded SEDSnet packet stores" ON)
include(cmake/tlsf_allocator.cmake)

# Compact SEDSnet storage is enabled by default within the existing pool.
# Leave TLSF scratch headroom for discovery and fragmented ingress.
set(GATEWAY_PACKET_ARENA_BYTES "2048" CACHE STRING "Compact packet arena byte capacity")
set(GATEWAY_PACKET_ARENA_HANDLES "64" CACHE STRING "Compact packet arena handle capacity")
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    GATEWAY_PACKET_ARENA_BYTES=${GATEWAY_PACKET_ARENA_BYTES}U
    GATEWAY_PACKET_ARENA_HANDLES=${GATEWAY_PACKET_ARENA_HANDLES}U)

# Both the gateway and its Pico-Fi peer must use the same UART baud rate.
set(GATEWAY_PICO_UART_BAUD_RATE 1000000 CACHE STRING "Gateway-to-Pico-Fi UART baud rate")
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    GATEWAY_PICO_UART_BAUD_RATE=${GATEWAY_PICO_UART_BAUD_RATE}U)

target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    USER_VECT_TAB_ADDRESS VECT_TAB_OFFSET=0x00008200U
    FIRMWARE_USB_DEBUG_ENABLED=$<IF:$<CONFIG:Debug>,1,0>)
target_link_options(${CMAKE_PROJECT_NAME} PRIVATE
    -T "${CMAKE_SOURCE_DIR}/STM32G491XX_FLASH.ld")

# Add STM32CubeMX generated sources
add_subdirectory(cmake/stm32cubemx)
# newlib's isatty/fstat reach _isatty/_fstat only after LTO has already
# dropped them as unused, so keep the syscall stubs as ordinary objects.
set_source_files_properties(
    ${CMAKE_SOURCE_DIR}/Core/Src/syscalls.c
    PROPERTIES COMPILE_OPTIONS "$<$<CONFIG:Release>:-fno-lto>")
# Use the scheduler's built-in idle wait; peripheral clocks stay running.
# The Cortex-M4 assembly does not include tx_user.h, so set this on ThreadX.
target_compile_definitions(ThreadX PRIVATE TX_ENABLE_WFI)
target_compile_definitions(STM32_Drivers PRIVATE
    USER_VECT_TAB_ADDRESS VECT_TAB_OFFSET=0x00008200U)

# Link directories setup
target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined library search paths
)

# Add sources to executable
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user sources here
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/flight_state_cache.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/persistent_store.c
    Core/Src/board_commissioning.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/ltc2990.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/gateway_crc32.c
    ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/data_acq.c
)

if(ENABLE_TELEMETRY)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/can_bus.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/can_tx_queue.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry_thread.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/board_crc32.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry_hooks.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry_uart.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/uart_integrity.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/board_link_uart.c
    )
endif()

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined include paths
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
    CAN_BUS_RX_RING_DEPTH=192
    CAN_BUS_REASM_SLOTS=3
    CAN_BUS_REASM_MAX_BYTES=128
)

# Measurement-only builds; both default off and never ship.
option(GATEWAY_CYCLE_PROFILE "Per-path DWT cycle accounting (see gateway_cycle_profile.h)" OFF)
if(GATEWAY_CYCLE_PROFILE)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GATEWAY_CYCLE_PROFILE=1)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/gateway_cycle_profile.c)
endif()
option(GATEWAY_CYCLE_PROFILE_NESTED
    "Also time nested SEDSnet/allocator calls with -finstrument-functions (adds overhead)" OFF)
if(GATEWAY_CYCLE_PROFILE AND GATEWAY_CYCLE_PROFILE_NESTED)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GATEWAY_CYCLE_PROFILE_NESTED=1)
    # Nested slots are timed by entry/exit hooks; see gateway_cycle_profile.h.
    set_source_files_properties(
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry_uart.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/telemetry_tlsf.c
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/can_tx_queue.c
        PROPERTIES COMPILE_OPTIONS
        "-finstrument-functions;-finstrument-functions-exclude-file-list=Drivers/,Middlewares/,third_party/,AZURE_RTOS/,_deps/;-finstrument-functions-exclude-function-list=telemetry_uart_rx_ring_pop_byte,telemetry_uart_process_rx_byte,telemetry_uart_rx_push_byte,telemetry_uart_nested_rx_push_byte,telemetry_uart_is_first_magic,telemetry_uart_is_valid_header,telemetry_uart_strict_time_remaining,telemetry_uart_irq_save,telemetry_uart_irq_restore")
endif()
set(GATEWAY_LOADGEN_FPS "0" CACHE STRING
    "Synthetic CAN ingress frames/s for throughput tests; 0 disables (see gateway_loadgen.h)")
if(ENABLE_TELEMETRY AND NOT GATEWAY_LOADGEN_FPS STREQUAL "0")
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
        GATEWAY_LOADGEN_FPS=${GATEWAY_LOADGEN_FPS}U)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/Core/Src/gateway_loadgen.c)
endif()
option(GATEWAY_LOADGEN_OWN_TELEMETRY
    "Load-generator images keep the gateway's own reliable telemetry (GS-unreachable scenario)" OFF)
if(GATEWAY_LOADGEN_OWN_TELEMETRY)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GATEWAY_LOADGEN_OWN_TELEMETRY=1)
endif()

option(GATEWAY_CACHED_TRANSIT_ADMISSION "Bounded scratch admission for warmed best-effort transit" ON)
if(GATEWAY_CACHED_TRANSIT_ADMISSION)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE GATEWAY_CACHED_TRANSIT_ADMISSION=1)
endif()

set(GATEWAY_SEDSNET_EMERGENCY_POOL_SIZE "16384" CACHE STRING
    "Dedicated SEDSNet large-allocation pool isolated from small-object churn" FORCE)
# The sim image has <100 B of SRAM left. Measurement-only builds take their
# profile table and generator state from this TLSF-backed pool (0.6% of the
# heap) rather than trimming any production feature; normal builds are unchanged.
if(GATEWAY_CYCLE_PROFILE OR NOT GATEWAY_LOADGEN_FPS STREQUAL "0")
    set(GATEWAY_SEDSNET_EMERGENCY_POOL_SIZE "15872" CACHE STRING
        "Dedicated SEDSNet large-allocation pool isolated from small-object churn" FORCE)
endif()
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    GATEWAY_SEDSNET_EMERGENCY_POOL_SIZE=${GATEWAY_SEDSNET_EMERGENCY_POOL_SIZE})

# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)

# SEDSNet v4
set(SEDSNET_DEVICE_IDENTIFIER "GB" CACHE STRING "" FORCE)
# Small local reports fit inline; transit frames already use owned packed
# storage. Avoid inflating every queued union with an unused 128-byte payload.
set(SEDSNET_MAX_STACK_PAYLOAD "32" CACHE STRING "" FORCE)
# Two link bootstrap schemas plus retained topology must fit together.
# This is a queue ceiling, not a static allocation; allocator diagnostics
# remain the hardware check for transient schema decode/merge allocations.
set(SEDSNET_MAX_QUEUE_BUDGET "16384" CACHE STRING
    "Bound SEDSNet queues below the Gateway shared ThreadX pool reserve" FORCE)
set(SEDSNET_MAX_RECENT_RX_IDS "16" CACHE STRING "" FORCE)
# SEDSnet 10 per-source anti-replay window: the gateway receives and
# relays DAQ's ~100 frames/s (1024: about 160 frames/s, 168 B per source).
set(SEDSNET_ENV_RX_REPLAY_WINDOW "1024" CACHE STRING "" FORCE)
set(SEDSNET_ENV_STARTING_QUEUE_SIZE "2048" CACHE STRING
    "Preallocate useful fixed-capacity Gateway queues while memory is contiguous" FORCE)
set(SEDSNET_ENV_QUEUE_GROW_STEP "1.0" CACHE STRING
    "Use fixed-capacity queues to prevent allocator fragmentation" FORCE)
set(SEDSNET_ENV_PAYLOAD_COMPRESS_THRESHOLD "30" CACHE STRING "" FORCE)
set(SEDSNET_TARGET "thumbv7em-none-eabihf" CACHE STRING "" FORCE)
# The firmware links only SEDSnet's C static archive. Also building the rlib
# makes Cargo skip the release-embedded LTO, which costs 24-47 KB of flash.
set(SEDSNET_CRATE_TYPE "staticlib" CACHE STRING "C-only embedded SDK artifact" FORCE)
# Generic ARMv7E-M + single-precision FPU code generation (the target default).
# Naming a CPU gives SEDSnet functions target attributes the precompiled core
# library lacks, so LTO cannot drop the panic messages, locations and core::fmt
# code behind them (about 16 KB of flash). FORCE migrates cached flags.
set(SEDSNET_ENV_RUSTFLAGS "" CACHE STRING
    "Rust code generation flags for the STM32G4 Cortex-M4" FORCE)
# SEDSnet compresses only at zstd level 1, without long-distance matching or a
# target block size. Let the SDK leave that unreachable zstd code out; frames
# are byte-identical. SDKs older than 6.0.2 ignore the setting.
set(SEDSNET_ZSTD_LEAN ON CACHE BOOL
    "Omit zstd LDM/target-block-size code SEDSnet never uses" FORCE)
# The release link uses -flto: the SDK compiles zstd as fat LTO objects with
# this firmware's GCC, so the link optimises zstd with its callers; frames are
# unchanged. SDKs older than 6.0.2 ignore the setting.
set(SEDSNET_ZSTD_LTO ON CACHE BOOL
    "Compile SEDSnet's zstd for the firmware's LTO link" FORCE)
if(ENABLE_TELEMETRY)
    include(cmake/sedsnet_fetch.cmake)
endif()



# Option defaults to ON

option(ENABLE_TELEMETRY_BOARD_LINK_UART "Enable board-to-board telemetry side on LPUART1" OFF)
set(ENABLE_TELEMETRY_BOARD_LINK_UART OFF CACHE BOOL
    "Enable board-to-board telemetry side on LPUART1" FORCE)

set(TELEMETRY_TIMESYNC_MASTER_PRIO "-1" CACHE STRING
    "Timesync source priority. Values < 0 make this board a consumer; values >= 0 make it a source with that priority.")

# Print its state for debugging
message(STATUS "Telemetry enabled: ${ENABLE_TELEMETRY}")

# Define or undefine the macro globally
if(ENABLE_TELEMETRY)
    add_compile_definitions(TELEMETRY_ENABLED)
else()
    # Not defined → disabled
endif()

if(ENABLE_TELEMETRY_BOARD_LINK_UART)
    add_compile_definitions(TELEMETRY_BOARD_LINK_UART)
endif()

# SEDS CoreLib v0.1.1, pinned by commit (docs/corelib.md). After SEDSnet and
# the TELEMETRY_ENABLED definition, so CoreLib builds with the same flags.
include(cmake/seds_corelib_fetch.cmake)

set(LAUNCHCORE_DEVICE_DEFINE STM32G491xx)
set(LAUNCHCORE_CMSIS_DEVICE_DIR "${CMAKE_SOURCE_DIR}/Drivers/CMSIS/Device/ST/STM32G4xx/Include")
set(LAUNCHCORE_HAL_INCLUDE_DIR "${CMAKE_SOURCE_DIR}/Drivers/STM32G4xx_HAL_Driver/Inc")
set(LAUNCHCORE_SYSTEM_SOURCE "${CMAKE_SOURCE_DIR}/Core/Src/system_stm32g4xx.c")
set(LAUNCHCORE_STARTUP_SOURCE "${CMAKE_SOURCE_DIR}/startup_stm32g491xx.s")
set(LAUNCHCORE_FLASH_SOURCES
    "${CMAKE_SOURCE_DIR}/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_flash.c"
    "${CMAKE_SOURCE_DIR}/Drivers/STM32G4xx_HAL_Driver/Src/stm32g4xx_hal_flash_ex.c")
set(LAUNCHCORE_APP_SLOT_BASE 0x08008000)
set(LAUNCHCORE_APP_VECTOR_TABLE 0x08008200)
set(LAUNCHCORE_METADATA0_BASE 0x0807E000)
set(LAUNCHCORE_DELTA_SIZE 0x00002000)
include(cmake/launchcore_stm32.cmake)

# Board-owned progress watchdog; deliberately independent of SEDSnet.
option(ENABLE_BOARD_WATCHDOG "Enable independent hardware watchdog with task progress gating" ON)
target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_SOURCE_DIR}/Core/Src/board_watchdog.c)
if(ENABLE_TELEMETRY)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_SOURCE_DIR}/Core/Src/board_health.c)
endif()
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE BOARD_WATCHDOG_ENABLE=$<BOOL:${ENABLE_BOARD_WATCHDOG}>)

# Low-rate internal die temperature; no separate telemetry stream.
target_sources(${CMAKE_PROJECT_NAME} PRIVATE ${CMAKE_SOURCE_DIR}/Core/Src/board_temperature.c)

# Application state query and explicit verified Startup cache reset.
# This owner never resets power rails, acquisition or physical outputs.
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    ${CMAKE_SOURCE_DIR}/Core/Src/board_recovery_query.c
    ${CMAKE_SOURCE_DIR}/Core/Src/board_recovery_wire.c
    ${CMAKE_SOURCE_DIR}/Core/Src/board_recovery_boot.c
    ${CMAKE_SOURCE_DIR}/Core/Src/board_recovery_floor.c
    "$<$<BOOL:${ENABLE_TELEMETRY}>:${CMAKE_SOURCE_DIR}/Core/Src/board_recovery_transport.c>")
