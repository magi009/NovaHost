// Cliente HTTP/crudo: envia los archivos de /kaihen a un host (p. ej. la Switch
// o el PC) por su IP y puerto. Se dispara con BOOTSEL, el panel web o 'enviar'.
// Cooperativo (lwIP raw, NO_SYS): no bloquea el bucle principal.
//
// Robustez (v0.4.2); recorre subcarpetas de forma recursiva (v0.4.3):
//  - modo http: la transferencia solo es correcta si el receptor responde 2xx
//  - modo crudo: correcta si se envian todos los bytes y la conexion cierra bien
//  - timeout por archivo y reintentos limitados (configurables)
//  - cancelacion y progreso para el panel web
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "pico/stdlib.h"
#include "lwip/tcp.h"
#include "lwip/ip_addr.h"

#include "novahost.h"
#include "novaconfig.h"
#include "log.h"

#define UP_MAX_FILES   64
#define UP_NAME_MAX    128
#define UP_MAX_DEPTH   8      // profundidad maxima de subcarpetas que se recorre
#define UP_TMP         TCP_MSS

typedef struct {
    char name[UP_NAME_MAX];
    uint32_t cluster;
    uint32_t size;
} up_file_t;

typedef enum { UP_IDLE, UP_CONNECT, UP_HEADER, UP_BODY, UP_WAIT, UP_NEXT } up_state_t;

static up_file_t files[UP_MAX_FILES];
static int file_count;
static int file_idx;
static int attempt;              // intento actual del archivo en curso
static up_state_t state;
static bool cancel_req;

static ip_addr_t target_ip;
static uint16_t target_port;

static struct tcp_pcb *pcb;
static char header[512];
static uint32_t hdr_len, hdr_pos;
static uint32_t body_cl, body_off, body_rem, body_size;
static uint8_t tmp[UP_TMP];
static uint32_t file_deadline;
static int ok_count, fail_count;
static uint64_t sent_total, grand_total;   // progreso global (bytes)
static bool resp_seen;                      // modo http: recibimos cabecera de respuesta
static bool resp_2xx;
static char last_error[80];

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

bool uploader_busy(void) { return state != UP_IDLE; }

const char *uploader_state_str(void) {
    switch (state) {
        case UP_IDLE:    return "inactivo";
        case UP_CONNECT: return "conectando";
        case UP_HEADER:
        case UP_BODY:    return "enviando";
        case UP_WAIT:    return "esperando respuesta";
        case UP_NEXT:    return "siguiente";
        default:         return "?";
    }
}

void uploader_progress(int *idx, int *count, uint64_t *sent, uint64_t *total) {
    if (idx) *idx = file_idx;
    if (count) *count = file_count;
    if (sent) *sent = sent_total;
    if (total) *total = grand_total;
}

const char *uploader_last_error(void) { return last_error; }
int uploader_ok_count(void) { return ok_count; }
int uploader_fail_count(void) { return fail_count; }

void uploader_set_target(const char *ip, uint16_t port) {
    ip_addr_t a;
    if (!ipaddr_aton(ip, &a)) { LOG("host: IP no valida '%s'", ip); return; }
    g_cfg.target_ip = lwip_ntohl(ip_addr_get_ip4_u32(&a));
    if (port) g_cfg.target_port = port;
    config_save();
    LOG("host destino: %s:%u", ip, g_cfg.target_port);
}

void uploader_set_mode(bool raw) {
    g_cfg.send_raw = raw;
    config_save();
    LOG("modo de envio: %s", raw ? "crudo (solo los bytes del archivo)" : "http (POST)");
}

bool uploader_mode_raw(void) { return g_cfg.send_raw; }

void uploader_print_target(void) {
    if (g_cfg.target_ip) {
        ip_addr_t a; ip_addr_set_ip4_u32(&a, lwip_htonl(g_cfg.target_ip));
        printf("  host destino    : %s:%u (%s)\n", ipaddr_ntoa(&a), g_cfg.target_port, g_cfg.send_raw ? "crudo" : "http");
    } else {
        printf("  host destino    : auto (cliente conectado), puerto %u (%s)\n", g_cfg.target_port, g_cfg.send_raw ? "crudo" : "http");
    }
}

void uploader_cancel(void) {
    if (state == UP_IDLE) return;
    cancel_req = true;
    LOG("ENVIO: cancelacion solicitada");
}

static void resolve_target(void) {
    if (g_cfg.target_ip) {
        ip_addr_set_ip4_u32(&target_ip, lwip_htonl(g_cfg.target_ip));
    } else {
        uint32_t c = netdiag_last_client_ip();
        if (c) IP4_ADDR(ip_2_ip4(&target_ip), (c >> 24) & 0xff, (c >> 16) & 0xff, (c >> 8) & 0xff, c & 0xff);
        else   IP4_ADDR(ip_2_ip4(&target_ip), 192, 168, 4, 16);
        IP_SET_TYPE(&target_ip, IPADDR_TYPE_V4);
    }
    target_port = g_cfg.target_port ? g_cfg.target_port : 8080;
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
    cancel_req = false;
    LOG("ENVIO terminado: %d enviado(s), %d con error, de %d archivo(s)", ok_count, fail_count, file_count);
}

static void begin_attempt(void);

// Marca el archivo actual como fallido y, si quedan reintentos, lo repite.
static void file_failed(const char *why) {
    close_pcb();
    snprintf(last_error, sizeof(last_error), "%.40s: %s", files[file_idx].name, why);
    if (attempt < g_cfg.retries) {
        attempt++;
        LOG("ENVIO reintento %d/%d de '%s' (%s)", attempt, g_cfg.retries, files[file_idx].name, why);
        if (sent_total >= (body_size - body_rem)) sent_total -= (body_size - body_rem);
        state = UP_NEXT;   // begin_attempt se llama desde la tarea
    } else {
        LOG("ENVIO error en '%s': %s (sin mas reintentos)", files[file_idx].name, why);
        fail_count++;
        sent_total += body_rem;   // contar el resto para que el progreso avance
        file_idx++;
        attempt = 0;
        state = UP_NEXT;
    }
}

static void file_done_ok(void) {
    close_pcb();
    ok_count++;
    file_idx++;
    attempt = 0;
    state = UP_NEXT;
}

static err_t pump_send(struct tcp_pcb *tpcb);

static err_t on_recv(void *arg, struct tcp_pcb *tpcb, struct pbuf *p, err_t err) {
    (void)arg;
    if (err != ERR_OK) { if (p) pbuf_free(p); return ERR_OK; }
    if (!p) {                      // el receptor cerro la conexion
        tcp_recved(tpcb, 0);
        if (state == UP_IDLE) return ERR_OK;
        if (g_cfg.send_raw) {
            file_done_ok();        // crudo: cierre tras enviar = entregado
        } else if (resp_seen) {
            if (resp_2xx) file_done_ok();
            else file_failed("respuesta HTTP no 2xx");
        } else {
            file_failed("el receptor cerro sin responder");
        }
        return ERR_OK;
    }
    if (!g_cfg.send_raw && !resp_seen) {
        // Leer la linea de estado: "HTTP/1.1 NNN ..."
        char line[32]; uint16_t n = p->tot_len < sizeof(line) - 1 ? p->tot_len : sizeof(line) - 1;
        pbuf_copy_partial(p, line, n, 0); line[n] = 0;
        int code = 0;
        char *sp = strchr(line, ' ');
        if (sp) code = atoi(sp + 1);
        resp_seen = true;
        resp_2xx = (code >= 200 && code < 300);
        if (!resp_2xx) snprintf(last_error, sizeof(last_error), "%.50s: HTTP %d", files[file_idx].name, code);
    }
    tcp_recved(tpcb, p->tot_len);
    pbuf_free(p);
    return ERR_OK;
}

static err_t on_sent(void *arg, struct tcp_pcb *tpcb, u16_t len) {
    (void)arg; (void)len;
    return pump_send(tpcb);
}

static err_t pump_send(struct tcp_pcb *tpcb) {
    if (cancel_req) { finish(); return ERR_OK; }

    if (state == UP_HEADER) {
        while (hdr_pos < hdr_len) {
            uint32_t space = tcp_sndbuf(tpcb);
            if (space == 0) { tcp_output(tpcb); return ERR_OK; }
            uint32_t n = hdr_len - hdr_pos;
            if (n > space) n = space;
            if (tcp_write(tpcb, header + hdr_pos, n, TCP_WRITE_FLAG_COPY) != ERR_OK) { tcp_output(tpcb); return ERR_OK; }
            hdr_pos += n;
        }
        state = UP_BODY;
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
            sent_total += n;
            if (body_off >= cb && body_rem) {
                body_cl = fat_next_cluster(body_cl);
                body_off = 0;
                if (body_cl == 0xFFFFFFFFu) { file_failed("cadena FAT interrumpida"); return ERR_OK; }
            }
        }
        tcp_output(tpcb);
        if (body_rem == 0) {
            if (g_cfg.send_raw) file_done_ok();   // crudo: cerrar marca fin de archivo
            else state = UP_WAIT;                 // http: esperar respuesta del receptor
        }
    }
    return ERR_OK;
}

static err_t on_connected(void *arg, struct tcp_pcb *tpcb, err_t err) {
    (void)arg;
    if (err != ERR_OK) { file_failed("no se pudo conectar"); return ERR_OK; }
    up_file_t *f = &files[file_idx];
    body_cl = f->cluster;
    body_off = 0;
    body_rem = body_size = f->size;
    resp_seen = false; resp_2xx = false;
    file_deadline = now_ms() + (g_cfg.timeout_ms ? g_cfg.timeout_ms : 8000);

    if (g_cfg.send_raw) {
        LOG("ENVIO -> %s:%u  %s (%lu B, crudo) intento %d", ipaddr_ntoa(&target_ip), target_port,
            f->name, (unsigned long)f->size, attempt + 1);
        hdr_len = hdr_pos = 0;
        if (f->size == 0) { file_done_ok(); return ERR_OK; }
        state = UP_BODY;
    } else {
        // Ruta a partir de g_cfg.http_path: %s->nombre; termina en '/'->+nombre; si no, tal cual
        char path[224];
        if (strstr(g_cfg.http_path, "%s")) {
            snprintf(path, sizeof(path), g_cfg.http_path, f->name);
        } else {
            size_t pl = strlen(g_cfg.http_path);
            if (pl && g_cfg.http_path[pl - 1] == '/') snprintf(path, sizeof(path), "%s%s", g_cfg.http_path, f->name);
            else snprintf(path, sizeof(path), "%s", g_cfg.http_path);
        }
        LOG("ENVIO -> %s:%u  POST %s (%lu B) intento %d", ipaddr_ntoa(&target_ip), target_port,
            path, (unsigned long)f->size, attempt + 1);
        hdr_len = snprintf(header, sizeof(header),
            "POST %s HTTP/1.1\r\nHost: %s:%u\r\nContent-Type: application/octet-stream\r\n"
            "Content-Length: %lu\r\nConnection: close\r\n\r\n",
            path, ipaddr_ntoa(&target_ip), target_port, (unsigned long)f->size);
        hdr_pos = 0;
        state = UP_HEADER;
    }
    return pump_send(tpcb);
}

static void on_err(void *arg, err_t err) {
    (void)arg; (void)err;
    pcb = NULL;   // lwIP ya libero el pcb
    if (state != UP_IDLE) file_failed("error de red");
}

static void begin_attempt(void) {
    resolve_target();
    pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (!pcb) { file_failed("sin memoria para la conexion"); return; }
    tcp_arg(pcb, NULL);
    tcp_sent(pcb, on_sent);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    file_deadline = now_ms() + (g_cfg.timeout_ms ? g_cfg.timeout_ms : 8000);
    state = UP_CONNECT;
    if (tcp_connect(pcb, &target_ip, target_port, on_connected) != ERR_OK) file_failed("tcp_connect fallo");
}

void uploader_start(void) {
    if (state != UP_IDLE) { LOG("ENVIO ya en curso, espera a que termine"); return; }
    if (!fat_mounted()) { LOG("ENVIO: no hay sistema de archivos"); return; }
    if (disk_busy()) { LOG("ENVIO: unidad ocupada (escritura USB); intenta de nuevo en unos segundos"); return; }

    file_count = 0;
    grand_total = 0;
    fat_entry_t e;
    if (!fat_find(SHARE_DIR, &e) || !(e.attr & FAT_ATTR_DIR)) { LOG("ENVIO: no existe /" SHARE_DIR); return; }

    // Recorrido en profundidad de /SHARE_DIR y todas sus subcarpetas, con una
    // pila explicita (no la pila del nucleo, que es pequena). Cada archivo se
    // guarda con su ruta relativa, p. ej. "subcarpeta/archivo.bin", de modo
    // que el inyector conserva la estructura de carpetas al enviar.
    fat_dir_t stack[UP_MAX_DEPTH];
    uint16_t  base_len[UP_MAX_DEPTH];
    char      prefix[UP_NAME_MAX];
    int depth = 0, plen = 0, skipped = 0;
    prefix[0] = 0;
    base_len[0] = 0;
    fat_dir_open(&stack[0], e.cluster);

    while (depth >= 0 && file_count < UP_MAX_FILES) {
        int r = fat_dir_next(&stack[depth], &e);
        if (r != 1) {                       // fin de este directorio: subir un nivel
            plen = base_len[depth];
            prefix[plen] = 0;
            depth--;
            continue;
        }
        size_t nl = strlen(e.name);
        if (e.attr & FAT_ATTR_DIR) {
            if (e.attr & 0x06) continue;    // oculta o de sistema: no entrar
            if (depth + 1 >= UP_MAX_DEPTH) { skipped++; continue; }   // demasiado profundo
            if (plen + (int)nl + 1 >= (int)sizeof(prefix)) { skipped++; continue; }
            depth++;
            base_len[depth] = plen;
            memcpy(prefix + plen, e.name, nl);
            plen += nl;
            prefix[plen++] = '/';
            prefix[plen] = 0;
            fat_dir_open(&stack[depth], e.cluster);
            continue;
        }
        if (e.attr & 0x02) continue;        // archivo oculto
        if (plen + (int)nl >= UP_NAME_MAX) { skipped++; continue; }   // ruta demasiado larga
        memcpy(files[file_count].name, prefix, plen);
        memcpy(files[file_count].name + plen, e.name, nl);
        files[file_count].name[plen + nl] = 0;
        files[file_count].cluster = e.cluster;
        files[file_count].size = e.size;
        grand_total += e.size;
        file_count++;
    }
    if (file_count == 0) { LOG("ENVIO: /" SHARE_DIR " esta vacia"); return; }
    if (skipped) LOG("ENVIO: %d elemento(s) omitidos (ruta larga o mas de %d niveles)", skipped, UP_MAX_DEPTH);

    file_idx = 0;
    attempt = 0;
    ok_count = fail_count = 0;
    sent_total = 0;
    cancel_req = false;
    last_error[0] = 0;
    resolve_target();
    LOG("ENVIO: %d archivo(s) de /" SHARE_DIR " (%lu B) -> %s:%u",
        file_count, (unsigned long)grand_total, ipaddr_ntoa(&target_ip), target_port);
    begin_attempt();
}

void uploader_task(void) {
    if (state == UP_IDLE) return;
    if (state == UP_NEXT) {
        if (cancel_req) { finish(); return; }
        if (file_idx >= file_count) finish();
        else begin_attempt();
        return;
    }
    if (cancel_req) { finish(); return; }
    if (now_ms() > file_deadline) file_failed("tiempo de espera agotado");
}
