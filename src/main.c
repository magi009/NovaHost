// NovaHost v0.3 - Raspberry Pi Pico 2 W
// Punto de acceso Wi-Fi + DHCP + DNS + HTTP que comparte la carpeta /kaihen
// de una unidad FAT de 2 MB en la flash interna, accesible por USB (MSC).
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "pico/cyw43_arch.h"
#include "hardware/watchdog.h"
#include "lwip/netif.h"
#include "lwip/ip4_addr.h"
#include "tusb.h"

#include "dhcpserver.h"
#include "dnsserver.h"
#include "novahost.h"
#include "log.h"

static dhcp_server_t dhcp_server;
static dns_server_t dns_server;
static bool wifi_ok;
static uint32_t last_activity_ms;

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void novahost_activity(void) { last_activity_ms = now_ms(); }

int novahost_wifi_clients(void) {
    static uint8_t macs[6 * 16];
    static int cached = 0;
    static uint32_t cached_ms = 0;
    static bool have = false;
    if (!wifi_ok) return 0;
    uint32_t t = now_ms();
    if (!have || t - cached_ms > 2000) {
        int n = 16;   // capacidad del buffer; devuelve cuantos hay asociados
        cyw43_wifi_ap_get_stas(&cyw43_state, &n, macs);
        cached = n;
        cached_ms = t;
        have = true;
    }
    return cached;
}

void novahost_print_status(void) {
    uint32_t up = now_ms() / 1000;
    printf("\nNovaHost v" NOVAHOST_VERSION "\n");
    printf("  activo          : %luh %02lum %02lus\n", (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));
    printf("  Wi-Fi           : %s  SSID=%s  canal=%d  IP=%s\n", wifi_ok ? "activo" : "ERROR", WIFI_SSID, WIFI_CHANNEL, AP_IP_STR);
    printf("  clientes Wi-Fi  : %d\n", novahost_wifi_clients());
    printf("  USB (unidad)    : %s\n", usb_msc_mounted() ? "montada en el PC" : "no montada");
    printf("  almacenamiento  : %s%s\n", disk_available() ? fat_type_name() : "NO DISPONIBLE", disk_busy() ? " (escribiendo)" : "");
    if (fat_mounted()) {
        printf("  espacio         : %lu KB libres de %lu KB\n", (unsigned long)(fat_free_bytes() / 1024), (unsigned long)(fat_total_bytes() / 1024));
    }
    uploader_print_target();
    printf("  bloques grabados: %lu\n", (unsigned long)disk_flash_writes());
    printf("  HTTP            : %lu peticiones, %lu conexiones activas\n\n", (unsigned long)http_total_requests(), (unsigned long)http_active_connections());
}

void novahost_print_listing(void) {
    static fat_entry_t e;
    if (!fat_mounted()) { printf("Sin sistema de archivos.\n"); return; }
    if (!fat_find(SHARE_DIR, &e) || !(e.attr & FAT_ATTR_DIR)) { printf("No existe /" SHARE_DIR "\n"); return; }
    fat_dir_t d;
    fat_dir_open(&d, e.cluster);
    printf("\n/" SHARE_DIR ":\n");
    int n = 0;
    while (fat_dir_next(&d, &e) == 1) {
        if (e.attr & FAT_ATTR_DIR) printf("  %10s  %s/\n", "<DIR>", e.name);
        else printf("  %10lu  %s\n", (unsigned long)e.size, e.name);
        n++;
        log_task();   // vaciar el buffer de registros con listados largos
    }
    printf("  (%d entradas)\n\n", n);
}

static bool start_wifi(void) {
    if (cyw43_arch_init()) {
        LOG("ERROR: no se pudo iniciar el chip Wi-Fi CYW43");
        return false;
    }
    cyw43_wifi_ap_set_channel(&cyw43_state, WIFI_CHANNEL);
    cyw43_arch_enable_ap_mode(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);

    struct netif *nif = &cyw43_state.netif[CYW43_ITF_AP];
    netif_set_hostname(nif, AP_HOSTNAME);

    ip4_addr_t gw, mask;
    ip4addr_aton(AP_IP_STR, &gw);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    if (!ip4_addr_cmp(netif_ip4_addr(nif), &gw)) {
        netif_set_addr(nif, &gw, &mask, &gw);
    }
    LOG("Wi-Fi: punto de acceso '%s' (WPA2) canal %d, IP %s", WIFI_SSID, WIFI_CHANNEL, ip4addr_ntoa(netif_ip4_addr(nif)));

    dhcp_server_init(&dhcp_server, nif, &gw, &mask);
    LOG("DHCP: sirviendo direcciones 192.168.4.%d-%d", DHCPS_BASE_IP, DHCPS_BASE_IP + DHCPS_MAX_IP - 1);
    dns_server_init(&dns_server, nif, &gw);
    LOG("DNS: todas las consultas responden %s (http://" AP_HOSTNAME "/ funciona)", AP_IP_STR);
    if (!http_server_init()) {
        LOG("ERROR: no se pudo iniciar el servidor HTTP");
    }
    return true;
}

int main(void) {
    log_init();
    LOG("==== NovaHost v" NOVAHOST_VERSION " (Pico 2 W) ====");
    if (watchdog_caused_reboot()) LOG("AVISO: el reinicio anterior lo provoco el watchdog");

    disk_init();
    wifi_ok = start_wifi();

    tud_init(BOARD_TUD_RHPORT);
    LOG("USB: unidad de almacenamiento + puerto serie de registros listos");

    watchdog_enable(WATCHDOG_TIMEOUT_MS, true);
    LOG("arranque completo; escribe 'help' en este terminal para ver comandos");

    bool led = false;
    uint32_t led_ms = 0;
    bool was_busy = false;
    uint32_t last_status_ms = now_ms();

    for (;;) {
        tud_task();
        if (wifi_ok) cyw43_arch_poll();
        disk_task();
        bootsel_task();
        uploader_task();
        log_task();
        watchdog_update();

        // Fin de una tanda de escrituras USB: volver a leer la estructura FAT
        bool busy = disk_busy();
        if (was_busy && !busy) {
            disk_sync();
            if (fat_mount()) LOG("USB: escritura terminada; archivos disponibles por HTTP");
            else LOG("AVISO: tras la escritura no se reconoce un sistema FAT");
        }
        was_busy = busy;

        uint32_t t = now_ms();
        // LED: parpadeo lento en reposo, rapido con actividad
        uint32_t period = (t - last_activity_ms < 1000 || busy) ? 100 : 1000;
        if (wifi_ok && t - led_ms >= period) {
            led_ms = t;
            led = !led;
            cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, led);
        }
        static int last_clients = 0;
        static uint32_t clients_ms = 0;
        if (wifi_ok && t - clients_ms >= 3000) {
            clients_ms = t;
            int nc = novahost_wifi_clients();
            if (nc != last_clients) {
                LOG("Wi-Fi: %d cliente(s) conectado(s)", nc);
                last_clients = nc;
            }
        }
        if (t - last_status_ms >= 600000) {   // resumen cada 10 minutos
            last_status_ms = t;
            LOG("estado: %d cliente(s) Wi-Fi, %lu peticiones HTTP, USB %s",
                novahost_wifi_clients(), (unsigned long)http_total_requests(),
                usb_msc_mounted() ? "montada" : "sin PC");
        }
    }
}
