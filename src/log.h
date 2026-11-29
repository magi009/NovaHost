#ifndef NOVAHOST_LOG_H
#define NOVAHOST_LOG_H

#include <stdio.h>
#include "pico/time.h"

// Registra un driver stdio que guarda la salida en un buffer circular y la
// envia por el puerto serie USB (CDC) cuando hay un terminal abierto.
void log_init(void);
// Vacia el buffer hacia el CDC y atiende la consola serie. Llamar en el bucle.
void log_task(void);

#define LOG(fmt, ...) do { \
        uint32_t _ms = to_ms_since_boot(get_absolute_time()); \
        printf("[%6lu.%03lu] " fmt "\n", (unsigned long)(_ms / 1000), (unsigned long)(_ms % 1000), ##__VA_ARGS__); \
    } while (0)

#endif
