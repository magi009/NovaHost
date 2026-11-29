#pragma once
#include <stdint.h>
#define FLASH_SECTOR_SIZE 4096u
#define PICO_FLASH_SIZE_BYTES (4u*1024u*1024u)
void flash_range_erase(uint32_t off, size_t n);
void flash_range_program(uint32_t off, const uint8_t *d, size_t n);
