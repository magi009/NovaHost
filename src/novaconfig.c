// Configuracion persistente en un sector dedicado de la flash.
// Ubicado justo debajo de la zona de datos USB (0x1FF000), muy por encima
// del firmware, de modo que ni el firmware ni los archivos lo tocan.
#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "lwip/ip_addr.h"

#include "config.h"
#include "novaconfig.h"
#include "log.h"

#define CONFIG_FLASH_OFFSET   (DISK_FLASH_OFFSET - FLASH_SECTOR_SIZE)  // 0x1FF000
#define CONFIG_MAGIC          0x4E4F5643u   // "NOVC"
#define CONFIG_VERSION        1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t crc;          // de los bytes que siguen a este campo
    novaconfig_t cfg;
} stored_t;

novaconfig_t g_cfg;

static inline const uint8_t *cfg_flash_ptr(void) {
    return (const uint8_t *)(XIP_BASE + CONFIG_FLASH_OFFSET);
}

static uint32_t crc32(const void *data, size_t len) {
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (-(int32_t)(crc & 1)));
    }
    return ~crc;
}

void config_defaults(novaconfig_t *c) {
    memset(c, 0, sizeof(*c));
    c->wifi_mode = WIFI_MODE_AP;
    c->sta_ssid[0] = 0;
    c->sta_pass[0] = 0;
    c->target_ip = 0;            // automatico
    c->target_port = 8080;
    c->send_raw = true;
    strcpy(c->http_path, "/");
    c->timeout_ms = 8000;
    c->retries = 2;
}

void config_load(void) {
    const stored_t *s = (const stored_t *)cfg_flash_ptr();
    if (s->magic == CONFIG_MAGIC && s->version == CONFIG_VERSION &&
        s->crc == crc32(&s->cfg, sizeof(novaconfig_t))) {
        memcpy(&g_cfg, &s->cfg, sizeof(novaconfig_t));
        if (g_cfg.target_port == 0) g_cfg.target_port = 8080;
        if (g_cfg.http_path[0] == 0) strcpy(g_cfg.http_path, "/");
        LOG("config: cargada de flash (modo %s, puerto %u)",
            g_cfg.wifi_mode == WIFI_MODE_STA ? "STA" : "AP", g_cfg.target_port);
    } else {
        config_defaults(&g_cfg);
        LOG("config: valores por defecto (sin config guardada)");
    }
}

typedef struct { uint8_t buf[FLASH_SECTOR_SIZE]; } sector_t;
static sector_t sector_buf;

static void __not_in_flash_func(write_sector)(void *param) {
    (void)param;
    flash_range_erase(CONFIG_FLASH_OFFSET, FLASH_SECTOR_SIZE);
    flash_range_program(CONFIG_FLASH_OFFSET, sector_buf.buf, FLASH_SECTOR_SIZE);
}

bool config_save(void) {
    stored_t *s = (stored_t *)sector_buf.buf;
    memset(sector_buf.buf, 0xFF, sizeof(sector_buf.buf));
    s->magic = CONFIG_MAGIC;
    s->version = CONFIG_VERSION;
    memcpy(&s->cfg, &g_cfg, sizeof(novaconfig_t));
    s->crc = crc32(&s->cfg, sizeof(novaconfig_t));

    if (memcmp(cfg_flash_ptr(), sector_buf.buf, sizeof(stored_t)) == 0) return true;  // sin cambios

    uint32_t irq = save_and_disable_interrupts();
    write_sector(NULL);
    restore_interrupts(irq);

    bool ok = memcmp(cfg_flash_ptr(), sector_buf.buf, sizeof(stored_t)) == 0;
    LOG("config: %s", ok ? "guardada en flash" : "ERROR al guardar");
    return ok;
}

void config_print(void) {
    ip_addr_t ip;
    printf("  wifi            : %s\n", g_cfg.wifi_mode == WIFI_MODE_STA ? "STA (cliente)" : "AP (punto de acceso)");
    if (g_cfg.wifi_mode == WIFI_MODE_STA)
        printf("  red STA         : %s\n", g_cfg.sta_ssid[0] ? g_cfg.sta_ssid : "(sin configurar)");
    if (g_cfg.target_ip) {
        ip_addr_set_ip4_u32(&ip, lwip_htonl(g_cfg.target_ip));
        printf("  destino         : %s:%u\n", ipaddr_ntoa(&ip), g_cfg.target_port);
    } else {
        printf("  destino         : automatico, puerto %u\n", g_cfg.target_port);
    }
    printf("  modo envio      : %s   ruta '%s'\n", g_cfg.send_raw ? "crudo" : "http", g_cfg.http_path);
    printf("  timeout/reint.  : %u ms / %u\n", g_cfg.timeout_ms, g_cfg.retries);
}
