cmake_minimum_required(VERSION 3.16)
project(dln2-spidev LANGUAGES C)

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
    message(FATAL_ERROR
        "In-source build is disabled. Run: cmake -S . -B build && cmake --build build")
endif()

if(NOT KERNEL_DIR)
    set(KERNEL_DIR "/lib/modules/${CMAKE_SYSTEM_VERSION}/build")
endif()
if(NOT EXISTS "${KERNEL_DIR}/Makefile")
    message(FATAL_ERROR
        "Kernel build tree not found at ${KERNEL_DIR}. Install linux-headers-$(uname -r) or pass -DKERNEL_DIR=...")
endif()

set(MODULE_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}/module")
set_property(DIRECTORY APPEND PROPERTY ADDITIONAL_CLEAN_FILES "${MODULE_BUILD_DIR}")

add_custom_target(dln2-spidev ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${MODULE_BUILD_DIR}"
    COMMAND ${CMAKE_MAKE_PROGRAM} -C "${KERNEL_DIR}"
            "M=${CMAKE_CURRENT_SOURCE_DIR}"
            "MO=${MODULE_BUILD_DIR}"
            modules
    COMMENT "Building dln2-spidev.ko"
    VERBATIM
)

add_executable(sx1262_status tests/sx1262/sx1262_status.c)
add_executable(spi_bench tests/bench/spi_bench.c)
target_compile_options(spi_bench PRIVATE -Wall -O2)
add_executable(i2c_bench tests/bench/i2c_bench.c)
target_compile_options(i2c_bench PRIVATE -Wall -O2)
target_compile_options(sx1262_status PRIVATE -Wall -O2)

find_program(CARGO cargo)
if(CARGO)
    set(SX1262_RUST_LOCKED "")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/sx1262/rust/Cargo.lock")
        set(SX1262_RUST_LOCKED "--locked")
    endif()
    add_custom_target(sx1262_status_rs ALL
        COMMAND ${CMAKE_COMMAND} -E env
                "CARGO_TARGET_DIR=${CMAKE_CURRENT_BINARY_DIR}/sx1262-rust"
                ${CARGO} build --release ${SX1262_RUST_LOCKED}
                --manifest-path "${CMAKE_CURRENT_SOURCE_DIR}/tests/sx1262/rust/Cargo.toml"
        COMMENT "Building sx1262_status (Rust)"
        VERBATIM
    )
else()
    message(STATUS "cargo not found; skipping the Rust SX1262 test")
endif()

install(CODE "
    execute_process(
        COMMAND ${CMAKE_MAKE_PROGRAM} -C \"${KERNEL_DIR}\"
                M=${CMAKE_CURRENT_SOURCE_DIR}
                MO=${MODULE_BUILD_DIR}
                modules_install
        RESULT_VARIABLE rc
    )
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR \"modules_install failed (\${rc})\")
    endif()
")
install(FILES dln2-spidev.conf DESTINATION /etc/modprobe.d)
install(FILES udev/99-dln2-pico.rules DESTINATION /etc/udev/rules.d)
install(CODE "
    execute_process(
        COMMAND depmod -a
        RESULT_VARIABLE rc
    )
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR \"depmod failed (\${rc})\")
    endif()
    execute_process(COMMAND udevadm control --reload-rules RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0)
        message(FATAL_ERROR \"udevadm control failed (\${rc})\")
    endif()
    execute_process(
        COMMAND udevadm trigger --subsystem-match=usb --attr-match=idVendor=1d50
    )
")
