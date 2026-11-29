#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
extern uint8_t fake_flash[];
#define XIP_BASE ((uintptr_t)fake_flash)
#define __not_in_flash_func(x) x
typedef uint64_t absolute_time_t;
static inline absolute_time_t get_absolute_time(void){ return 0; }
static inline uint32_t to_ms_since_boot(absolute_time_t t){ extern uint32_t fake_ms; return fake_ms; }
