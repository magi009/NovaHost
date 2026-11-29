#pragma once
#include <stdint.h>
typedef struct { volatile uint32_t gpio_hi_in; } sio_hw_t;
extern sio_hw_t *sio_hw;
#define SIO_GPIO_HI_IN_QSPI_CSN_BITS 0x2
