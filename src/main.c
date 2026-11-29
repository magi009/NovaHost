// NovaHost v0.4 - Raspberry Pi Pico 2 W
// AP o cliente (STA) Wi-Fi + DHCP/DNS + servidor HTTP que comparte /kaihen
// (unidad FAT de 2 MB en flash, accesible por USB) y cliente que envia esos
// archivos a un host por su IP:puerto (BOOTSEL o panel web).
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
#include "novaconfig.h"
#include "log.h"

static dhcp_server_t dhcp_server;
static dns_server_t dns_server;
static bool wifi_ok;
static bool sta_mode;
static bool sta_connected;
static uint32_t last_activity_ms;
static char wifi_status[96];

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

void novahost_activity(void) { last_activity_ms = now_ms(); }
const char *novahost_wifi_status(void) { return wifi_status; }
bool novahost_wifi_up(void) { return wifi_ok && (!sta_mode || sta_connected); }

uint32_t novahost_ip(void) {
    if (!wifi_ok) return 0;
    struct netif *nif = &cyw43_state.netif[sta_mode ? CYW43_ITF_STA : CYW43_ITF_AP];
    return lwip_ntohl(ip4_addr_get_u32(netif_ip4_addr(nif)));
}

int novahost_wifi_clients(void) {
    static uint8_t macs[6 * 16];
    static int cached = 0;
    static uint32_t cached_ms = 0;
    static bool have = false;
    if (!wifi_ok || sta_mode) return 0;
    uint32_t t = now_ms();
    if (!have || t - cached_ms > 2000) {
        int n = 16;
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
    printf("  %s\n", wifi_status);
    config_print();
    if (!sta_mode) printf("  clientes Wi-Fi  : %d\n", novahost_wifi_clients());
    printf("  USB (unidad)    : %s\n", usb_msc_mounted() ? "montada en el PC" : "no montada");
    printf("  almacenamiento  : %s%s\n", disk_available() ? fat_type_name() : "NO DISPONIBLE", disk_busy() ? " (escribiendo)" : "");
    if (fat_mounted()) {
        printf("  espacio         : %lu KB libres de %lu KB\n", (unsigned long)(fat_free_bytes() / 1024), (unsigned long)(fat_total_bytes() / 1024));
    }
    printf("  bloques grabados: %lu\n", (unsigned long)disk_flash_writes());
    printf("  envio           : %s", uploader_state_str());
    if (uploader_busy()) {
        int idx, cnt; uint64_t s, tot;
        uploader_progress(&idx, &cnt, &s, &tot);
        printf("  (archivo %d/%d, %lu/%lu KB)", idx + 1, cnt, (unsigned long)(s / 1024), (unsigned long)(tot / 1024));
    }
    printf("\n  HTTP            : %lu peticiones, %lu conexiones activas\n\n",
           (unsigned long)http_total_requests(), (unsigned long)http_active_connections());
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
        log_task();
    }
    printf("  (%d entradas)\n\n", n);
}

static void start_servers(struct netif *nif, ip4_addr_t *gw, ip4_addr_t *mask, bool with_dhcp_dns) {
    if (with_dhcp_dns) {
        dhcp_server_init(&dhcp_server, nif, gw, mask);
        LOG("DHCP: sirviendo direcciones 192.168.4.%d-%d", DHCPS_BASE_IP, DHCPS_BASE_IP + DHCPS_MAX_IP - 1);
        dns_server_init(&dns_server, nif, gw);
        LOG("DNS: todas las consultas responden %s", AP_IP_STR);
    }
    if (!http_server_init()) LOG("ERROR: no se pudo iniciar el servidor HTTP");
}

static bool start_ap(void) {
    cyw43_wifi_ap_set_channel(&cyw43_state, WIFI_CHANNEL);
    cyw43_arch_enable_ap_mode(WIFI_SSID, WIFI_PASSWORD, CYW43_AUTH_WPA2_AES_PSK);
    struct netif *nif = &cyw43_state.netif[CYW43_ITF_AP];
    netif_set_hostname(nif, AP_HOSTNAME);
    ip4_addr_t gw, mask;
    ip4addr_aton(AP_IP_STR, &gw);
    IP4_ADDR(&mask, 255, 255, 255, 0);
    if (!ip4_addr_cmp(netif_ip4_addr(nif), &gw)) netif_set_addr(nif, &gw, &mask, &gw);
    LOG("Wi-Fi: punto de acceso '%s' (WPA2) canal %d, IP %s", WIFI_SSID, WIFI_CHANNEL, ip4addr_ntoa(netif_ip4_addr(nif)));
    snprintf(wifi_status, sizeof(wifi_status), "Wi-Fi AP '%s'  IP %s", WIFI_SSID, AP_IP_STR);
    start_servers(nif, &gw, &mask, true);
    return true;
}

static bool start_sta(void) {
    cyw43_arch_enable_sta_mode();
    netif_set_hostname(&cyw43_state.netif[CYW43_ITF_STA], AP_HOSTNAME);
    LOG("Wi-Fi: conectando a la red '%s'...", g_cfg.sta_ssid);
    snprintf(wifi_status, sizeof(wifi_status), "Wi-Fi STA '%s'  conectando...", g_cfg.sta_ssid);
    int rc = cyw43_arch_wifi_connect_timeout_ms(g_cfg.sta_ssid, g_cfg.sta_pass, CYW43_AUTH_WPA2_AES_PSK, 20000);
    if (rc) {
        LOG("Wi-Fi STA: no se pudo conectar a '%s' (rc=%d); volviendo a modo AP", g_cfg.sta_ssid, rc);
        snprintf(wifi_status, sizeof(wifi_status), "Wi-Fi STA '%s'  FALLO; usando AP", g_cfg.sta_ssid);
        return false;
    }
    sta_connected = true;
    struct netif *nif = &cyw43_state.netif[CYW43_ITF_STA];
    const char *ip = ip4addr_ntoa(netif_ip4_addr(nif));
    LOG("Wi-Fi STA: conectado a '%s', IP %s", g_cfg.sta_ssid, ip);
    snprintf(wifi_status, sizeof(wifi_status), "Wi-Fi STA '%s'  IP %s", g_cfg.sta_ssid, ip);
    start_servers(nif, NULL, NULL, false);
    return true;
}

static bool start_wifi(void) {
    if (cyw43_arch_init()) {
        LOG("ERROR: no se pudo iniciar el chip Wi-Fi CYW43");
        snprintf(wifi_status, sizeof(wifi_status), "Wi-Fi: ERROR de chip");
        return false;
    }
    if (g_cfg.wifi_mode == WIFI_MODE_STA && g_cfg.sta_ssid[0]) {
        sta_mode = true;
        if (start_sta()) return true;
        // Si STA falla, caer a AP para no quedar inaccesible
        sta_mode = false;
        cyw43_arch_disable_sta_mode();
    }
    return start_ap();
}

// --------- LED ---------
// reposo: parpadeo lento | transfiriendo: parpadeo rapido | conectado STA: fijo
// error de envio: dos destellos | fin de envio: patron de confirmacion
static void led_set(bool on) { if (wifi_ok) cyw43_arch_gpio_put(CYW43_WL_GPIO_LED_PIN, on); }

int main(void) {
    log_init();
    LOG("==== NovaHost v" NOVAHOST_VERSION " (Pico 2 W) ====");
    if (watchdog_caused_reboot()) LOG("AVISO: el reinicio anterior lo provoco el watchdog");

    config_load();
    disk_init();
    wifi_ok = start_wifi();

    tud_init(BOARD_TUD_RHPORT);
    LOG("USB: unidad de almacenamiento + puerto serie de registros listos");

    watchdog_enable(WATCHDOG_TIMEOUT_MS, true);
    LOG("arranque completo; escribe 'help' en este terminal para ver comandos");

    uint32_t led_ms = 0;
    bool led = false;
    bool was_busy = false;
    bool was_uploading = false;
    uint32_t last_status_ms = now_ms();
    uint32_t event_until = 0;    // animacion especial (fin/error) hasta este ms
    int event_kind = 0;          // 1=exito, 2=error
    int prev_fail = 0;

    for (;;) {
        tud_task();
        if (wifi_ok) cyw43_arch_poll();
        disk_task();
        bootsel_task();
        uploader_task();
        log_task();
        watchdog_update();

        if (http_reboot_due()) {
            LOG("reinicio solicitado desde el panel web");
            disk_sync();
            watchdog_reboot(0, 0, 50);
            while (1) tight_loop_contents();
        }

        bool busy = disk_busy();
        if (was_busy && !busy) {
            disk_sync();
            if (fat_mount()) LOG("USB: escritura terminada; archivos disponibles por HTTP");
            else LOG("AVISO: tras la escritura no se reconoce un sistema FAT");
        }
        was_busy = busy;

        // Detectar fin de transferencia para la animacion del LED
        bool uploading = uploader_busy();
        if (was_uploading && !uploading) {
            if (uploader_fail_count() > 0) { event_kind = 2; event_until = now_ms() + 1500; }
            else { event_kind = 1; event_until = now_ms() + 1500; }
        }
        was_uploading = uploading;

        uint32_t t = now_ms();

        // LED
        if (t < event_until) {
            // exito: 3 destellos rapidos; error: parpadeo doble lento
            uint32_t ph = (event_until - t);
            if (event_kind == 1) led_set(((ph / 150) % 2) == 0);
            else led_set(((ph / 400) % 2) == 0);
        } else {
            uint32_t period;
            if (uploading) period = 80;                 // transfiriendo: rapido
            else if (busy) period = 100;                // escritura USB: rapido
            else if (sta_connected) { led_set(true); period = 0; }  // STA conectado: fijo
            else if (t - last_activity_ms < 1000) period = 150;
            else period = 1000;                         // reposo: lento
            if (period && t - led_ms >= period) { led_ms = t; led = !led; led_set(led); }
        }

        if (!sta_mode) {
            static int last_clients = 0;
            static uint32_t clients_ms = 0;
            if (wifi_ok && t - clients_ms >= 3000) {
                clients_ms = t;
                int nc = novahost_wifi_clients();
                if (nc != last_clients) { LOG("Wi-Fi: %d cliente(s) conectado(s)", nc); last_clients = nc; }
            }
        }
        if (uploader_fail_count() != prev_fail) prev_fail = uploader_fail_count();

        if (t - last_status_ms >= 600000) {
            last_status_ms = t;
            LOG("estado: %s, %lu peticiones HTTP, USB %s", wifi_status,
                (unsigned long)http_total_requests(), usb_msc_mounted() ? "montada" : "sin PC");
        }
    }
}
