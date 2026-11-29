#pragma once
#include <stdint.h>
typedef struct { struct { volatile uint32_t ctrl; } io[8]; } ioqspi_hw_t;
extern ioqspi_hw_t *ioqspi_hw;
#define IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB 12
#define IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS 0x3000
#define GPIO_OVERRIDE_LOW 2
#define GPIO_OVERRIDE_NORMAL 0
