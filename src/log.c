// Registros de diagnostico por USB serie (CDC) y consola de comandos.
#include <string.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "pico/stdio/driver.h"
#include "pico/bootrom.h"
#include "hardware/watchdog.h"
#include "tusb.h"

#include "log.h"
#include "novahost.h"
#include "novaconfig.h"

#define LOG_RING_SIZE 8192u

static char ring[LOG_RING_SIZE];
static uint32_t ring_head;   // siguiente posicion a escribir
static uint32_t ring_tail;   // siguiente posicion a enviar
static bool was_connected;

static void ring_put(const char *buf, int len) {
    for (int i = 0; i < len; i++) {
        ring[ring_head % LOG_RING_SIZE] = buf[i];
        ring_head++;
        if (ring_head - ring_tail > LOG_RING_SIZE) {
            ring_tail = ring_head - LOG_RING_SIZE;  // se pierden los mas antiguos
        }
    }
}

static void cdc_out_chars(const char *buf, int len) {
    ring_put(buf, len);
}

static void cdc_out_flush(void) {
}

static int cdc_in_chars(char *buf, int len) {
    (void)buf; (void)len;
    return PICO_ERROR_NO_DATA;   // la consola lee el CDC directamente
}

static stdio_driver_t cdc_stdio_driver = {
    .out_chars = cdc_out_chars,
    .out_flush = cdc_out_flush,
    .in_chars = cdc_in_chars,
#if PICO_STDIO_ENABLE_CRLF_SUPPORT
    .crlf_enabled = true,
#endif
};

void log_init(void) {
    stdio_set_driver_enabled(&cdc_stdio_driver, true);
}

static void drain(void) {
    if (!tud_cdc_connected()) {
        was_connected = false;
        return;
    }
    if (!was_connected) {
        // Terminal recien abierto: reenviar el historial guardado
        was_connected = true;
        ring_tail = (ring_head > LOG_RING_SIZE) ? ring_head - LOG_RING_SIZE : 0;
    }
    bool wrote = false;
    while (ring_tail != ring_head) {
        uint32_t avail = tud_cdc_write_available();
        if (avail == 0) break;
        uint32_t idx = ring_tail % LOG_RING_SIZE;
        uint32_t n = ring_head - ring_tail;
        if (n > LOG_RING_SIZE - idx) n = LOG_RING_SIZE - idx;
        if (n > avail) n = avail;
        uint32_t w = tud_cdc_write(&ring[idx], n);
        ring_tail += w;
        wrote = true;
        if (w < n) break;
    }
    if (wrote) tud_cdc_write_flush();
}

// ---------------- Consola ----------------

static char line[64];
static uint32_t line_len;

static void print_help(void) {
    printf("\nComandos NovaHost:\n"
           "  help        esta ayuda\n"
           "  status      estado del sistema\n"
           "  ls          lista la carpeta /" SHARE_DIR "\n"
           "  sync        graba en flash la cache pendiente\n"
           "  enviar      envia los archivos de /" SHARE_DIR " al host destino\n"
           "  host IP P   fija el host destino y su puerto (ej: host 192.168.4.16 8080)\n"
           "  modo crudo  envia solo los bytes del archivo (payload)\n"
           "  modo http   envia con cabeceras HTTP POST\n"
           "  cancelar    detiene un envio en curso\n"
           "  ruta R      ruta del POST en modo http (ej: ruta /upload o ruta /%%s)\n"
           "  timeout MS  tiempo de espera por archivo\n"
           "  reintentos N  reintentos por archivo\n"
           "  wifi ap     modo punto de acceso (NovaKaiHEN)\n"
           "  wifi sta SSID CONTRASENA  conectarse a una red existente\n"
           "  config      muestra la configuracion guardada\n"
           "  reboot      reinicia el Pico\n"
           "  bootsel     reinicia en modo BOOTSEL (para actualizar firmware)\n"
           "  format SI   BORRA la unidad y crea /" SHARE_DIR " vacia\n\n");
}

static void run_command(char *cmd) {
    while (*cmd == ' ') cmd++;
    if (*cmd == 0) return;
    if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
        print_help();
    } else if (!strcmp(cmd, "status")) {
        novahost_print_status();
    } else if (!strcmp(cmd, "ls")) {
        novahost_print_listing();
    } else if (!strcmp(cmd, "enviar") || !strcmp(cmd, "send")) {
        uploader_start();
    } else if (!strcmp(cmd, "modo crudo") || !strcmp(cmd, "modo raw")) {
        uploader_set_mode(true);
    } else if (!strcmp(cmd, "modo http")) {
        uploader_set_mode(false);
    } else if (!strcmp(cmd, "cancelar") || !strcmp(cmd, "cancel")) {
        uploader_cancel();
    } else if (!strcmp(cmd, "config")) {
        config_print();
    } else if (!strncmp(cmd, "host", 4) && (cmd[4] == ' ' || cmd[4] == 0)) {
        char ip[40]; int port = 0;
        int n = sscanf(cmd + 4, "%39s %d", ip, &port);
        if (n >= 1) uploader_set_target(ip, (uint16_t)port);
        else printf("uso: host <ip> [puerto]   (ej: host 192.168.4.16 8080)\n");
    } else if (!strncmp(cmd, "ruta ", 5)) {
        strncpy(g_cfg.http_path, cmd + 5, sizeof(g_cfg.http_path) - 1);
        g_cfg.http_path[sizeof(g_cfg.http_path) - 1] = 0;
        config_save();
        LOG("ruta del POST: '%s'", g_cfg.http_path);
    } else if (!strncmp(cmd, "timeout ", 8)) {
        g_cfg.timeout_ms = (uint16_t)atoi(cmd + 8);
        config_save();
        LOG("timeout: %u ms", g_cfg.timeout_ms);
    } else if (!strncmp(cmd, "reintentos ", 11)) {
        g_cfg.retries = (uint8_t)atoi(cmd + 11);
        config_save();
        LOG("reintentos: %u", g_cfg.retries);
    } else if (!strcmp(cmd, "wifi ap")) {
        g_cfg.wifi_mode = WIFI_MODE_AP;
        config_save();
        LOG("wifi: modo AP (reinicia para aplicar)");
    } else if (!strncmp(cmd, "wifi sta ", 9)) {
        char ssid[33] = {0}, pass[65] = {0};
        int n = sscanf(cmd + 9, "%32s %64s", ssid, pass);
        if (n >= 1) {
            g_cfg.wifi_mode = WIFI_MODE_STA;
            snprintf(g_cfg.sta_ssid, sizeof(g_cfg.sta_ssid), "%s", ssid);
            snprintf(g_cfg.sta_pass, sizeof(g_cfg.sta_pass), "%s", pass);
            config_save();
            LOG("wifi: modo STA, red '%s' (reinicia para aplicar)", ssid);
        } else {
            printf("uso: wifi sta <SSID> <CONTRASENA>\n");
        }
    } else if (!strcmp(cmd, "sync")) {
        disk_sync();
        LOG("cache grabada en flash");
    } else if (!strcmp(cmd, "reboot")) {
        LOG("reiniciando...");
        disk_sync();
        watchdog_reboot(0, 0, 50);
        while (1) tight_loop_contents();
    } else if (!strcmp(cmd, "bootsel")) {
        LOG("entrando en modo BOOTSEL...");
        disk_sync();
        sleep_ms(50);
        reset_usb_boot(0, 0);
    } else if (!strcmp(cmd, "format SI")) {
        LOG("formateando la unidad por peticion del usuario");
        disk_format_now();
    } else if (!strncmp(cmd, "format", 6)) {
        printf("Para borrar TODO escribe exactamente: format SI\n");
    } else {
        printf("Comando desconocido: '%s' (escribe help)\n", cmd);
    }
}

void log_task(void) {
    if (tud_cdc_connected()) {
        while (tud_cdc_available()) {
            char c;
            if (tud_cdc_read(&c, 1) != 1) break;
            if (c == '\r' || c == '\n') {
                if (line_len) {
                    printf("\n");
                    line[line_len] = 0;
                    run_command(line);
                    line_len = 0;
                }
            } else if (c == 8 || c == 127) {
                if (line_len) { line_len--; printf("\b \b"); }
            } else if (line_len < sizeof(line) - 1 && c >= 32) {
                line[line_len++] = c;
                putchar(c);  // eco
            }
        }
    }
    drain();
}
