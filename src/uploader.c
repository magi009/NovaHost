// Cliente HTTP: envia los archivos de /kaihen al PC (host destino) por POST.
// Se dispara con una pulsacion corta de BOOTSEL o con el comando serie 'enviar'.
// El PC debe tener a la escucha un receptor en el puerto configurado
// (ver tools/receptor.ps1). Cooperativo: no bloquea el bucle principal.
#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "lwip/tcp.h"
#include "lwip/ip_addr.h"

#include "novahost.h"
#include "log.h"

#define UP_MAX_FILES   64
#define UP_NAME_MAX    128
#define UP_TMP         TCP_MSS

typedef struct {
    char name[UP_NAME_MAX];
    uint32_t cluster;
    uint32_t size;
} up_file_t;

typedef enum { UP_IDLE, UP_CONNECT, UP_HEADER, UP_BODY, UP_WAIT, UP_NEXT, UP_DONE } up_state_t;

static up_file_t files[UP_MAX_FILES];
static int file_count;
static int file_idx;
static up_state_t state;

static ip_addr_t target_ip;
static uint16_t target_port = 8080;
static bool target_set;
static bool raw_mode = true;   // por defecto: enviar solo los bytes (payload)

static struct tcp_pcb *pcb;
static char header[256];
static uint32_t hdr_len, hdr_pos;
static uint32_t body_cl, body_off;   // cadena de clusters del archivo en curso
static uint32_t body_rem;
static uint8_t tmp[UP_TMP];
static uint32_t connect_deadline;
static int ok_count, fail_count;

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

bool uploader_busy(void) { return state != UP_IDLE; }

void uploader_set_target(const char *ip, uint16_t port) {
    ip_addr_t a;
    if (!ipaddr_aton(ip, &a)) { LOG("host: IP no valida '%s'", ip); return; }
    ip_addr_copy(target_ip, a);
    if (port) target_port = port;
    target_set = true;
    LOG("host destino: %s:%u", ipaddr_ntoa(&target_ip), target_port);
}

void uploader_print_target(void) {
    if (target_set) printf("  host destino    : %s:%u (%s)\n", ipaddr_ntoa(&target_ip), target_port, raw_mode ? "crudo" : "http");
    else printf("  host destino    : auto (cliente conectado, puerto %u, %s)\n", target_port, raw_mode ? "crudo" : "http");
}

void uploader_set_mode(bool raw) {
    raw_mode = raw;
    LOG("modo de envio: %s", raw ? "crudo (solo los bytes del archivo)" : "http (POST)");
}

bool uploader_mode_raw(void) { return raw_mode; }

// Elige destino por defecto: primer cliente del AP (192.168.4.16).
static void ensure_target(void) {
    if (target_set) return;
    uint32_t c = netdiag_last_client_ip();
    if (c) IP4_ADDR(ip_2_ip4(&target_ip), (c >> 24) & 0xff, (c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff);
    else   IP4_ADDR(ip_2_ip4(&target_ip), 192, 168, 4, 16);
    IP_SET_TYPE(&target_ip, IPADDR_TYPE_V4);
}

static void close_pcb(void) {
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        if (tcp_close(pcb) != ERR_OK) tcp_abort(pcb);
        pcb = NULL;
    }
}

static void finish(void) {
    close_pcb();
    state = UP_IDLE;
    LOG("ENVIO terminado: %d enviado(s), %d con error, de %d archivo(s)", ok_count, fail_count, file_count);
}

static void begin_file(void);

static void fail_current(const char *why) {
    LOG("ENVIO error en '%s': %s", files[file_idx].name, why);
    fail_count++;
    close_pcb();
    file_idx++;
    state = UP_NEXT;
}

static err_t on_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    (void)arg;
    if (err != ERR_OK) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p) {                     // el receptor cerro: archivo entregado
        tcp_recved(tpcb, 0);
        ok_count++;
        close_pcb();
        file_idx++;
        state = UP_NEXT;
        return ERR_OK;
    }
    // Leemos el codigo de estado de la respuesta (opcional) y seguimos
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t pump_send(struct tcp_pcb *tpcb);

static err_t on_sent(void *arg, struct tcp_pcb *tpcb, u16_t len) {
    (void)arg; (void)len;
    return pump_send(tpcb);
}

static err_t pump_send(struct tcp_pcb *tpcb) {
    if (state == UP_HEADER) {
        while (hdr_pos < hdr_len) {
            uint32_t space = tcp_sndbuf(tpcb);
            if (space == 0) { tcp_output(tpcb); return ERR_OK; }
            uint32_t n = hdr_len - hdr_pos;
            if (n > space) n = space;
            if (tcp_write(tpcb, header + hdr_pos, n, TCP_WRITE_FLAG_COPY) != ERR_OK) { tcp_output(tpcb); return ERR_OK; }
            hdr_pos += n;
        }
        if (body_rem > 0) {
            state = UP_BODY;
        } else if (raw_mode) {         // archivo vacio en modo crudo: cerrar ya
            ok_count++;
            close_pcb();
            file_idx++;
            state = UP_NEXT;
            return ERR_OK;
        } else {
            state = UP_WAIT;
            tcp_output(tpcb);
            return ERR_OK;
        }
    }
    if (state == UP_BODY) {
        uint32_t cb = fat_cluster_bytes();
        while (body_rem) {
            uint32_t space = tcp_sndbuf(tpcb);
            if (space == 0) break;
            if (tcp_sndqueuelen(tpcb) >= TCP_SND_QUEUELEN - 2) break;
            uint32_t n = body_rem;
            if (n > space) n = space;
            if (n > sizeof(tmp)) n = sizeof(tmp);
            if (n > cb - body_off) n = cb - body_off;
            disk_read_bytes(fat_cluster_offset(body_cl) + body_off, tmp, n);
            if (tcp_write(tpcb, tmp, n, TCP_WRITE_FLAG_COPY | (body_rem > n ? TCP_WRITE_FLAG_MORE : 0)) != ERR_OK) break;
            body_rem -= n;
            body_off += n;
            if (body_off >= cb && body_rem) {
                body_cl = fat_next_cluster(body_cl);
                body_off = 0;
                if (body_cl == 0xFFFFFFFFu) { fail_current("cadena FAT interrumpida"); return ERR_OK; }
            }
        }
        tcp_output(tpcb);
        if (body_rem == 0) {
            if (raw_mode) {           // crudo: cerramos para marcar fin de archivo
                ok_count++;
                close_pcb();           // tcp_close envia los datos en cola y luego FIN
                file_idx++;
                state = UP_NEXT;
            } else {
                state = UP_WAIT;       // http: esperamos respuesta/cierre del receptor
            }
        }
    }
    return ERR_OK;
}

static err_t on_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    (void)arg;
    if (err != ERR_OK) { fail_current("no se pudo conectar"); return ERR_OK; }
    up_file_t *f = &files[file_idx];
    body_cl = f->cluster;
    body_off = 0;
    body_rem = f->size;
    if (raw_mode) {
        LOG("ENVIO -> %s:%u  %s (%lu B, crudo)", ipaddr_ntoa(&target_ip), target_port, f->name, (unsigned long)f->size);
        hdr_len = hdr_pos = 0;
        if (body_rem > 0) {
            state = UP_BODY;
        } else {               // archivo vacio: conexion vacia, contar y seguir
            ok_count++;
            close_pcb();
            file_idx++;
            state = UP_NEXT;
            return ERR_OK;
        }
    } else {
        LOG("ENVIO -> %s:%u  POST /%s (%lu B)", ipaddr_ntoa(&target_ip), target_port, f->name, (unsigned long)f->size);
        hdr_len = snprintf(header, sizeof(header),
            "POST /%s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/octet-stream\r\n"
            "Content-Length: %lu\r\nConnection: close\r\n\r\n",
            f->name, ipaddr_ntoa(&target_ip), target_port, (unsigned long)f->size);
        hdr_pos = 0;
        state = UP_HEADER;
    }
    return pump_send(tpcb);
}

static void on_err(void *arg, err_t err) {
    (void)arg; (void)err;
    pcb = NULL;   // lwIP ya libero el pcb
    if (state != UP_IDLE) {
        LOG("ENVIO error de red en '%s'", files[file_idx].name);
        fail_count++;
        file_idx++;
        state = UP_NEXT;
    }
}

static void begin_file(void) {
    up_file_t *f = &files[file_idx];
    if (f->size == 0) {   // archivo vacio: lo damos por enviado sin conectar
        // Aun asi avisamos al receptor con un POST vacio
    }
    pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) { fail_current("sin memoria para la conexion"); return; }
    tcp_arg(pcb, NULL);
    tcp_sent(pcb, on_sent);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    connect_deadline = now_ms() + 5000;
    state = UP_CONNECT;
    if (tcp_connect(pcb, &target_ip, target_port, on_connected) != ERR_OK) {
        fail_current("tcp_connect fallo");
    }
}

void uploader_start(void) {
    if (state != UP_IDLE) { LOG("ENVIO ya en curso, espera a que termine"); return; }
    if (!fat_mounted()) { LOG("ENVIO: no hay sistema de archivos"); return; }
    if (disk_busy()) { LOG("ENVIO: unidad ocupada (escritura USB); intenta de nuevo en unos segundos"); return; }

    ensure_target();

    // Reunir los archivos de la raiz de /kaihen (no subcarpetas)
    file_count = 0;
    fat_entry_t e;
    if (!fat_find(SHARE_DIR, &e) || !(e.attr & FAT_ATTR_DIR)) { LOG("ENVIO: no existe /" SHARE_DIR); return; }
    fat_dir_t d;
    fat_dir_open(&d, e.cluster);
    while (fat_dir_next(&d, &e) == 1 && file_count < UP_MAX_FILES) {
        if (e.attr & FAT_ATTR_DIR) continue;
        if (e.attr & 0x02) continue;   // ocultos
        size_t nl = strlen(e.name);
        if (nl >= UP_NAME_MAX) nl = UP_NAME_MAX - 1;
        memcpy(files[file_count].name, e.name, nl);
        files[file_count].name[nl] = 0;
        files[file_count].cluster = e.cluster;
        files[file_count].size = e.size;
        file_count++;
    }
    if (file_count == 0) { LOG("ENVIO: /" SHARE_DIR " esta vacia"); return; }

    file_idx = 0;
    ok_count = fail_count = 0;
    LOG("ENVIO: %d archivo(s) de /" SHARE_DIR " -> %s:%u", file_count, ipaddr_ntoa(&target_ip), target_port);
    begin_file();
}

void uploader_task(void) {
    switch (state) {
        case UP_IDLE:
        case UP_DONE:
            break;
        case UP_CONNECT:
            if (now_ms() > connect_deadline) fail_current("tiempo de conexion agotado");
            break;
        case UP_NEXT:
            if (file_idx >= file_count) finish();
            else begin_file();
            break;
        default:
            break;
    }
}
