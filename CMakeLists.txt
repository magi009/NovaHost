cmake_minimum_required(VERSION 3.13)

# NovaHost v0.3 - servidor local de archivos para Raspberry Pi Pico 2 W
set(PICO_BOARD pico2_w CACHE STRING "Board type")

include(pico_sdk_import.cmake)

project(novahost C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

if (PICO_SDK_VERSION_STRING VERSION_LESS "2.2.0")
    message(FATAL_ERROR "NovaHost requiere Pico SDK 2.2.0 o posterior (encontrado ${PICO_SDK_VERSION_STRING})")
endif()

pico_sdk_init()

add_executable(novahost
    src/main.c
    src/log.c
    src/novaconfig.c
    src/flash_disk.c
    src/fat_ro.c
    src/usb_msc.c
    src/usb_descriptors.c
    src/http_server.c
    src/net_diag.c
    src/uploader.c
    src/bootsel.c
    third_party/dhcpserver/dhcpserver.c
    third_party/dnsserver/dnsserver.c
)

target_include_directories(novahost PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}/src
    ${CMAKE_CURRENT_LIST_DIR}/third_party/dhcpserver
    ${CMAKE_CURRENT_LIST_DIR}/third_party/dnsserver
)

target_compile_options(novahost PRIVATE -Wall -Wno-unused-function)

target_link_libraries(novahost
    pico_stdlib
    pico_cyw43_arch_lwip_poll
    tinyusb_device
    pico_unique_id
    pico_bootrom
    hardware_flash
 hardware_watchdog
    hardware_sync
)

# Los registros salen por el CDC propio (ver src/log.c), no por stdio_usb/uart del SDK
pico_enable_stdio_usb(novahost 0)
pico_enable_stdio_uart(novahost 0)

pico_set_program_name(novahost "NovaHost")
pico_set_program_version(novahost "0.4.2")
pico_set_program_description(novahost "Servidor local de archivos Wi-Fi + unidad USB")

pico_add_extra_outputs(novahost)
