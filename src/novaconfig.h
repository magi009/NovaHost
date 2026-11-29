#ifndef NOVAHOST_NOVACONFIG_H
#define NOVAHOST_NOVACONFIG_H

#include <stdint.h>
#include <stdbool.h>

// Configuracion persistente, guardada en un sector propio de la flash,
// fuera del firmware y de la zona de datos USB.
typedef enum { WIFI_MODE_AP = 0, WIFI_MODE_STA = 1 } wifi_mode_t;

typedef struct {
    wifi_mode_t wifi_mode;      // AP (crea red) o STA (se une a una red)
    char sta_ssid[33];          // red a la que conectarse en modo STA
    char sta_pass[65];
    uint32_t target_ip;         // destino del envio (0 = automatico: cliente conectado)
    uint16_t target_port;       // puerto del receptor (por defecto 8080)
    bool send_raw;              // true: solo bytes; false: HTTP POST
    char http_path[64];         // ruta para el POST (p. ej. "/" o "/upload"); %s = nombre
    uint16_t timeout_ms;        // tiempo de espera por archivo
    uint8_t retries;            // reintentos por archivo
} novaconfig_t;

extern novaconfig_t g_cfg;

void config_load(void);         // carga desde flash o aplica valores por defecto
bool config_save(void);         // graba en flash (solo si cambio)
void config_defaults(novaconfig_t *c);
void config_print(void);        // muestra la config por el puerto serie

#endif
