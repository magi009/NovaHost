#pragma once
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include "pico/time.h"
extern uint8_t fake_flash[];
#define XIP_BASE ((uintptr_t)fake_flash)
#define __not_in_flash_func(x) x
