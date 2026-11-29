#ifndef NOVAHOST_CONFIG_H
#define NOVAHOST_CONFIG_H

#include "hardware/flash.h"

#define NOVAHOST_VERSION        "0.4.0"

// ---- Wi-Fi (punto de acceso) ----
#define WIFI_SSID               "NovaKaiHEN"
#define WIFI_PASSWORD           "Nova2026"
#define WIFI_CHANNEL            1
#define AP_IP_STR               "192.168.4.1"
#define AP_HOSTNAME             "novahost"

// ---- Almacenamiento persistente ----
// Ultimos 2 MB de la flash de 4 MB. El firmware ocupa el principio de la flash.
#define DISK_SIZE_BYTES         (2u * 1024u * 1024u)
#define DISK_FLASH_OFFSET       (PICO_FLASH_SIZE_BYTES - DISK_SIZE_BYTES)
#define DISK_SECTOR_SIZE        512u
#define DISK_SECTOR_COUNT       (DISK_SIZE_BYTES / DISK_SECTOR_SIZE)
#define DISK_LABEL              "NOVAHOST   "   // 11 caracteres
#define SHARE_DIR               "kaihen"

// Tras una escritura USB se espera este tiempo antes de volver a servir archivos
// por HTTP, para no leer el sistema de archivos mientras Windows lo modifica.
#define WRITE_QUIET_MS          2000u
// Escrituras en cache se graban en flash tras este tiempo sin actividad.
#define FLUSH_IDLE_MS           250u

#define WATCHDOG_TIMEOUT_MS     8000u

#endif
