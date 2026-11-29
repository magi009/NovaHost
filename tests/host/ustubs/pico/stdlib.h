#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
typedef uint64_t absolute_time_t;
extern uint32_t fake_ms;
extern uint8_t fake_flash[];
#define XIP_BASE ((uintptr_t)fake_flash)
#define __not_in_flash_func(x) x
absolute_time_t get_absolute_time(void); uint32_t to_ms_since_boot(absolute_time_t);
