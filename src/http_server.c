// Servidor HTTP/1.1 minimo sobre lwIP raw (NO_SYS) para compartir /kaihen.
//   /                  panel web (archivos y espacio)
//   /kaihen/<ruta>     descarga de archivo (Range soportado) o listado de carpeta
//   /files/<ruta>      alias de /kaihen/<ruta>
//   /api/status        estado en JSON
//   /api/files[/ruta]  listado en JSON
// Solo lectura: el contenido se gestiona desde Windows por USB.
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <ctype.h>
#include <strings.h>
#include "pico/stdlib.h"
#include "lwip/tcp.h"
#include "lwip/ip_addr.h"

#include "novahost.h"
#include "novaconfig.h"
#include "log.h"
#include "hardware/watchdog.h"

#define HTTP_PORT     80
#define HTTP_PORT_ALT 8080
#define MAX_CONN      6
#define REQ_MAX       1536
#define PAGE_MAX      (48 * 1024)
#define POLL_INTERVAL 4            // x 500 ms

typedef enum { C_FREE = 0, C_RECV, C_SEND } cstate_t;

typedef struct {
    struct tcp_pcb *pcb;
    cstate_t st;
    char req[REQ_MAX + 1];
    uint16_t req_len;
    char *out;
    uint32_t out_len, out_pos;
    bool file;
    uint32_t cl, cl_off, remaining, gen;
    uint32_t sent_total;
    uint8_t idle;
    uint16_t port;   // puerto local (80 u 8080)
} conn_t;

static conn_t conns[MAX_CONN];
static struct tcp_pcb *listen_pcb;
static struct tcp_pcb *listen_pcb_alt;
static uint32_t total_requests;
static uint32_t reboot_pending_ms;   // 0 = sin reinicio pendiente
static uint8_t tmpbuf[TCP_MSS];
static fat_entry_t ent;            // un solo hilo: entradas compartidas
static fat_entry_t ent2;
static char dpath[600];
static char fpath[700];

uint32_t http_total_requests(void) { return total_requests; }

// Devuelve true cuando toca reiniciar (pedido desde el panel) y la respuesta ya salio.
bool http_reboot_due(void) {
    return reboot_pending_ms && to_ms_since_boot(get_absolute_time()) >= reboot_pending_ms;
}
uint32_t http_active_connections(void) {
    uint32_t n = 0;
    for (int i = 0; i < MAX_CONN; i++) if (conns[i].st != C_FREE) n++;
    return n;
}

// ---------------- buffer de texto creciente ----------------
typedef struct { char *p; uint32_t len, cap; bool oom; } sb_t;

static void sb_init(sb_t *b, uint32_t cap) {
    b->p = malloc(cap); b->len = 0; b->cap = b->p ? cap : 0; b->oom = (b->p == NULL);
    if (b->p) b->p[0] = 0;
}
static bool sb_reserve(sb_t *b, uint32_t extra) {
    if (b->oom) return false;
    if (b->len + extra + 1 <= b->cap) return true;
    uint32_t nc = b->cap * 2;
    while (nc < b->len + extra + 1) nc *= 2;
    if (nc > PAGE_MAX) { b->oom = true; return false; }
    char *np = realloc(b->p, nc);
    if (!np) { b->oom = true; return false; }
    b->p = np; b->cap = nc;
    return true;
}
static void sb_putn(sb_t *b, const char *s, uint32_t n) {
    if (!sb_reserve(b, n)) return;
    memcpy(b->p + b->len, s, n); b->len += n; b->p[b->len] = 0;
}
static void sb_puts(sb_t *b, const char *s) { sb_putn(b, s, strlen(s)); }
static void sb_printf(sb_t *b, const char *fmt, ...) {
    char tmp[256];
    va_list ap; va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n > 0) sb_putn(b, tmp, n < (int)sizeof(tmp) ? (uint32_t)n : sizeof(tmp) - 1);
}
static void sb_html(sb_t *b, const char *s) {
    for (; *s; s++) {
        switch (*s) {
            case '&': sb_puts(b, "&amp;"); break;
            case '<': sb_puts(b, "&lt;"); break;
            case '>': sb_puts(b, "&gt;"); break;
            case '"': sb_puts(b, "&quot;"); break;
            case '\'': sb_puts(b, "&#39;"); break;
            default: sb_putn(b, s, 1);
        }
    }
}
static void sb_url(sb_t *b, const char *s, bool keep_slash) {
    static const char hex[] = "0123456789ABCDEF";
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || (keep_slash && c == '/')) {
            sb_putn(b, (const char *)&c, 1);
        } else {
            char e[3] = { '%', hex[c >> 4], hex[c & 15] };
            sb_putn(b, e, 3);
        }
    }
}
static void sb_json(sb_t *b, const char *s) {
    sb_putn(b, "\"", 1);
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { sb_putn(b, "\\", 1); sb_putn(b, (const char *)&c, 1); }
        else if (c < 0x20) sb_printf(b, "\\u%04x", c);
        else sb_putn(b, (const char *)&c, 1);
    }
    sb_putn(b, "\"", 1);
}
static void sb_size(sb_t *b, uint32_t v) {
    if (v < 1024) sb_printf(b, "%lu B", (unsigned long)v);
    else if (v < 1024 * 1024) sb_printf(b, "%lu.%lu KB", (unsigned long)(v / 1024), (unsigned long)((v % 1024) * 10 / 1024));
    else sb_printf(b, "%lu.%02lu MB", (unsigned long)(v / 1048576), (unsigned long)((v % 1048576) * 100 / 1048576));
}

// ---------------- conexion ----------------

static void conn_release(conn_t *c) {
    if (c->out) { free(c->out); c->out = NULL; }
    c->pcb = NULL;
    c->st = C_FREE;
}

static err_t conn_close(conn_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    err_t ret = ERR_OK;
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        if (tcp_close(pcb) != ERR_OK) {
            tcp_abort(pcb);
            ret = ERR_ABRT;
        }
    }
    conn_release(c);
    return ret;
}

static err_t conn_abort(conn_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    if (pcb) {
        tcp_arg(pcb, NULL);
        tcp_recv(pcb, NULL);
        tcp_sent(pcb, NULL);
        tcp_err(pcb, NULL);
        tcp_poll(pcb, NULL, 0);
        tcp_abort(pcb);
    }
    conn_release(c);
    return ERR_ABRT;
}

// Coloca cabecera + cuerpo (copiados) en la cola de salida de la conexion.
static void queue_response(conn_t *c, int code, const char *reason, const char *ctype,
                           const char *extra, const char *body, uint32_t body_len, bool head_only) {
    sb_t h;
    sb_init(&h, 512 + (head_only ? 0 : body_len));
    sb_printf(&h, "HTTP/1.1 %d %s\r\n", code, reason);
    sb_puts(&h, "Server: NovaHost/" NOVAHOST_VERSION "\r\nX-Organization: Nintendo\r\nConnection: close\r\nCache-Control: no-store\r\n");
    if (ctype) sb_printf(&h, "Content-Type: %s\r\n", ctype);
    sb_printf(&h, "Content-Length: %lu\r\n", (unsigned long)body_len);
    if (extra) sb_puts(&h, extra);
    sb_puts(&h, "\r\n");
    if (!head_only && body_len) sb_putn(&h, body, body_len);
    if (h.oom) {
        free(h.p);
        static const char e[] = "HTTP/1.1 500 Internal Server Error\r\nConnection: close\r\nContent-Length: 0\r\n\r\n";
        c->out = malloc(sizeof(e));
        if (c->out) { memcpy(c->out, e, sizeof(e) - 1); c->out_len = sizeof(e) - 1; }
    } else {
        c->out = h.p;
        c->out_len = h.len;
    }
    c->out_pos = 0;
}

static void respond_text(conn_t *c, int code, const char *reason, const char *msg, bool head) {
    sb_t b;
    sb_init(&b, 512);
    sb_puts(&b, "<!doctype html><html lang=es><head><meta charset=utf-8>"
                "<meta name=viewport content=\"width=device-width,initial-scale=1\"><title>NovaHost</title></head>"
                "<body style=\"font-family:sans-serif;background:#10131a;color:#e8ecf4;padding:1em\">");
    sb_printf(&b, "<h2>%d %s</h2><p>", code, reason);
    sb_html(&b, msg);
    sb_puts(&b, "</p><p><a style=\"color:#7fb2ff\" href=\"/\">Volver al panel</a></p></body></html>");
    queue_response(c, code, reason, "text/html; charset=utf-8", NULL, b.p ? b.p : "", b.len, head);
    free(b.p);
}

static void respond_busy(conn_t *c, bool head) {
    static const char body[] =
        "<!doctype html><html lang=es><head><meta charset=utf-8><meta http-equiv=refresh content=3>"
        "<meta name=viewport content=\"width=device-width,initial-scale=1\"><title>NovaHost</title></head>"
        "<body style=\"font-family:sans-serif;background:#10131a;color:#e8ecf4;padding:1em\">"
        "<h2>Unidad ocupada</h2><p>Se estan copiando archivos desde el PC por USB. "
        "Esta pagina se recargara sola en unos segundos.</p></body></html>";
    queue_response(c, 503, "Service Unavailable", "text/html; charset=utf-8", "Retry-After: 3\r\n",
                   body, sizeof(body) - 1, head);
}

static void respond_redirect(conn_t *c, const char *location, int code, bool head) {
    char extra[700];
    snprintf(extra, sizeof(extra), "Location: %s\r\n", location);
    queue_response(c, code, code == 301 ? "Moved Permanently" : "Found", "text/plain", extra, "", 0, head);
}

// ---------------- utilidades de peticion ----------------

static bool url_decode(const char *in, size_t len, char *out, size_t outsz) {
    size_t o = 0;
    for (size_t i = 0; i < len; i++) {
        char ch = in[i];
        if (ch == '%' && i + 2 < len + 0 && isxdigit((unsigned char)in[i + 1]) && isxdigit((unsigned char)in[i + 2])) {
            char hx[3] = { in[i + 1], in[i + 2], 0 };
            ch = (char)strtol(hx, NULL, 16);
            i += 2;
        } else if (ch == '%') {
            return false;
        }
        if (ch == 0 || ch == '\\') return false;
        if (o + 1 >= outsz) return false;
        out[o++] = ch;
    }
    out[o] = 0;
    // rechazar segmentos "." y ".."
    const char *p = out;
    while (*p) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - p);
        if ((n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return false;
        p = e;
    }
    return true;
}

// Busca una cabecera (sin distinguir mayusculas). Devuelve puntero al valor.
static const char *find_header(const char *req, const char *name, size_t *vlen) {
    size_t nl = strlen(name);
    const char *p = strstr(req, "\r\n");
    while (p && p[2] != '\r') {
        p += 2;
        if (strncasecmp(p, name, nl) == 0 && p[nl] == ':') {
            const char *v = p + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            const char *e = strstr(v, "\r\n");
            *vlen = e ? (size_t)(e - v) : strlen(v);
            return v;
        }
        p = strstr(p, "\r\n");
    }
    return NULL;
}

static const char *mime_for(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return "application/octet-stream";
    static const struct { const char *ext, *type; } map[] = {
        { ".html", "text/html; charset=utf-8" }, { ".htm", "text/html; charset=utf-8" },
        { ".txt", "text/plain; charset=utf-8" }, { ".md", "text/plain; charset=utf-8" },
        { ".ini", "text/plain; charset=utf-8" }, { ".log", "text/plain; charset=utf-8" },
        { ".json", "application/json" }, { ".js", "text/javascript" }, { ".css", "text/css" },
        { ".xml", "application/xml" }, { ".png", "image/png" }, { ".jpg", "image/jpeg" },
        { ".jpeg", "image/jpeg" }, { ".gif", "image/gif" }, { ".svg", "image/svg+xml" },
        { ".webp", "image/webp" }, { ".ico", "image/x-icon" }, { ".zip", "application/zip" },
        { ".7z", "application/x-7z-compressed" }, { ".gz", "application/gzip" },
        { ".wasm", "application/wasm" }, { ".pdf", "application/pdf" },
    };
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if (strcasecmp(dot, map[i].ext) == 0) return map[i].type;
    }
    return "application/octet-stream";
}

static void sb_date(sb_t *b, uint16_t d, uint16_t t) {
    if (d == 0) { sb_puts(b, "-"); return; }
    sb_printf(b, "%04u-%02u-%02u %02u:%02u", 1980 + (d >> 9), (d >> 5) & 15, d & 31, t >> 11, (t >> 5) & 63);
}

// ---------------- panel web ----------------

static const char PANEL_CSS[] =
    "body{font-family:system-ui,sans-serif;background:#10131a;color:#e8ecf4;margin:0;padding:12px}"
    "h1{font-size:1.5em;margin:.2em 0}h1 small{color:#8a93a6;font-size:.55em}"
    "h2{font-size:1.1em;margin:1em 0 .4em}a{color:#7fb2ff;text-decoration:none}"
    ".card{background:#1a1f2b;border-radius:10px;padding:10px 14px;margin:8px 0;line-height:1.6}"
    ".bar{background:#2a3142;border-radius:6px;height:12px;overflow:hidden;margin-top:6px}"
    ".bar i{display:block;height:100%;background:#4f8cff}"
    ".warn{background:#4a2a12;color:#ffd7a8}.ok{color:#7ee2a8}.bad{color:#ff9f9f}"
    "table{width:100%;border-collapse:collapse;background:#1a1f2b;border-radius:10px;overflow:hidden}"
    "th,td{padding:8px 10px;text-align:left;border-bottom:1px solid #262c3a;word-break:break-all}"
    "th{color:#8a93a6;font-weight:600}td.n{white-space:nowrap;text-align:right;word-break:normal}"
    ".f{color:#8a93a6;font-size:.9em}";

static void panel_header(sb_t *b) {
    uint32_t up = to_ms_since_boot(get_absolute_time()) / 1000;
    sb_puts(b, "<!doctype html><html lang=es><head><meta charset=utf-8>"
               "<meta name=viewport content=\"width=device-width,initial-scale=1\">"
               "<title>NovaHost</title><style>");
    sb_puts(b, PANEL_CSS);
    sb_puts(b, "</style></head><body><h1>NovaHost <small>v" NOVAHOST_VERSION " &middot; Pico 2 W</small></h1>");
    sb_printf(b, "<div class=card>%s", novahost_wifi_status());
    if (!(g_cfg.wifi_mode == WIFI_MODE_STA)) sb_printf(b, " &middot; Clientes: <b>%d</b>", novahost_wifi_clients());
    sb_printf(b, "<br>USB: %s &middot; Activo: %luh %02lum %02lus</div>",
              usb_msc_mounted() ? "<span class=ok>unidad conectada al PC</span>" : "sin PC",
              (unsigned long)(up / 3600), (unsigned long)(up / 60 % 60), (unsigned long)(up % 60));

    // Destino y envio, con progreso que se actualiza por JS
    ip_addr_t tip;
    char dest[48];
    if (g_cfg.target_ip) { ip_addr_set_ip4_u32(&tip, lwip_htonl(g_cfg.target_ip)); snprintf(dest, sizeof(dest), "%s:%u", ipaddr_ntoa(&tip), g_cfg.target_port); }
    else snprintf(dest, sizeof(dest), "automatico : %u", g_cfg.target_port);
    sb_printf(b, "<div class=card><b>Enviar al host</b> &middot; destino <b>%s</b> &middot; modo %s<br>", dest, g_cfg.send_raw ? "crudo" : "http");
    sb_puts(b, "<button onclick=\"send()\" style=\"background:#4f8cff;color:#fff;border:0;padding:8px 16px;border-radius:8px;margin:6px 6px 0 0;cursor:pointer\">Enviar ahora</button>"
               "<button onclick=\"cancelar()\" style=\"background:#5a2a2a;color:#fff;border:0;padding:8px 16px;border-radius:8px;margin-top:6px;cursor:pointer\">Cancelar</button>"
               "<div class=bar style=\"margin-top:8px\"><i id=pb style=\"width:0%\"></i></div>"
               "<div id=pt class=f>Listo. Tambien se envia con una pulsacion corta de BOOTSEL.</div>"
               "<div id=pe class=bad></div></div>");

    // Configuracion
    sb_puts(b, "<details class=card><summary><b>Configuracion</b></summary>"
               "<form onsubmit=\"return guardar(event)\" style=\"margin-top:8px;line-height:2\">"
               "IP receptor <input id=ip placeholder=auto style=\"width:9em\"> "
               "Puerto <input id=port style=\"width:5em\"><br>"
               "Modo <select id=raw><option value=1>crudo (payload)</option><option value=0>http (POST)</option></select> "
               "Ruta POST <input id=path style=\"width:7em\"><br>"
               "Timeout(ms) <input id=to style=\"width:6em\"> Reintentos <input id=re style=\"width:4em\"><br>"
               "<button style=\"background:#2e7d4f;color:#fff;border:0;padding:6px 14px;border-radius:8px;margin-top:6px;cursor:pointer\">Guardar</button>"
               " <span id=cs class=f></span></form>"
               "<div style=\"margin-top:8px\"><a href=\"/api/reboot\" onclick=\"return confirm('Reiniciar el Pico?')\" "
               "style=\"color:#ff9f9f\">Reiniciar el Pico</a></div></details>");

    // Script de progreso/config
    sb_puts(b,
      "<script>"
      "function g(i){return document.getElementById(i)}"
      "async function poll(){try{let r=await fetch('/api/status');let s=await r.json();"
      "let pct=s.send_total?Math.floor(s.send_sent*100/s.send_total):0;"
      "g('pb').style.width=pct+'%';"
      "if(s.send_state!='inactivo'){g('pt').textContent='Enviando '+(s.send_idx+1)+'/'+s.send_count+' - '+pct+'%'}"
      "else if(s.send_count){g('pt').textContent='Ultimo envio: '+s.send_ok+' ok, '+s.send_fail+' con error'}"
      "g('pe').textContent=s.send_error||'';"
      "}catch(e){}}"
      "setInterval(poll,1000);poll();"
      "async function send(){await fetch('/api/send');poll()}"
      "async function cancelar(){await fetch('/api/cancel');poll()}"
      "async function cfg(){let r=await fetch('/api/config');return r.json()}"
      "async function fill(){let c=await cfg();g('ip').value=c.ip||'';g('port').value=c.port;g('raw').value=c.raw?1:0;g('path').value=c.path;g('to').value=c.timeout;g('re').value=c.retries}"
      "fill();"
      "async function guardar(e){e.preventDefault();let q=new URLSearchParams();"
      "q.set('ip',g('ip').value);q.set('port',g('port').value);q.set('raw',g('raw').value);"
      "q.set('path',g('path').value);q.set('timeout',g('to').value);q.set('retries',g('re').value);"
      "let r=await fetch('/api/config?'+q.toString());let j=await r.json();"
      "g('cs').textContent=j.ok?'guardado':'error';return false}"
      "</script>");
}

static void panel_storage(sb_t *b) {
    if (!fat_mounted()) {
        sb_puts(b, "<div class=\"card warn\">La unidad no tiene un sistema de archivos FAT legible. "
                   "Formateala desde Windows (FAT) o usa el comando <b>format SI</b> en la consola serie.</div>");
        return;
    }
    uint32_t total = fat_total_bytes(), freeb = fat_free_bytes(), used = total - freeb;
    uint32_t pct = total ? (uint32_t)((uint64_t)used * 100 / total) : 0;
    sb_puts(b, "<div class=card><b>Almacenamiento</b> (");
    sb_puts(b, fat_type_name());
    sb_puts(b, ")<br>Usado ");
    sb_size(b, used);
    sb_puts(b, " de ");
    sb_size(b, total);
    sb_puts(b, " &middot; <b>Libre ");
    sb_size(b, freeb);
    sb_printf(b, "</b><div class=bar><i style=\"width:%lu%%\"></i></div></div>", (unsigned long)pct);
}

// rel: ruta dentro de /kaihen ("" o "sub/dir"), sin barras al inicio ni al final
static void build_listing(sb_t *b, const char *rel, uint32_t dir_cluster) {
    sb_puts(b, "<h2>/" SHARE_DIR "/");
    sb_html(b, rel);
    sb_puts(b, "</h2><table><tr><th>Nombre</th><th>Tama&ntilde;o</th><th>Modificado</th><th></th></tr>");
    if (rel[0]) {
        // enlace a la carpeta superior
        const char *slash = strrchr(rel, '/');
        sb_puts(b, "<tr><td><a href=\"/" SHARE_DIR "/");
        if (slash) { char up[600]; size_t n = (size_t)(slash - rel); memcpy(up, rel, n); up[n] = 0; sb_url(b, up, true); sb_puts(b, "/"); }
        sb_puts(b, "\">&uarr; ..</a></td><td></td><td></td><td></td></tr>");
    }
    uint32_t nfiles = 0, ndirs = 0, bytes = 0;
    for (int pass = 0; pass < 2; pass++) {    // primero carpetas, luego archivos
        fat_dir_t d;
        fat_dir_open(&d, dir_cluster);
        while (fat_dir_next(&d, &ent2) == 1) {
            bool isdir = ent2.attr & FAT_ATTR_DIR;
            if (ent2.attr & 0x02) continue;   // ocultos (p. ej. System Volume Information)
            if ((pass == 0) != isdir) continue;
            sb_puts(b, "<tr><td><a href=\"/" SHARE_DIR "/");
            if (rel[0]) { sb_url(b, rel, true); sb_puts(b, "/"); }
            sb_url(b, ent2.name, false);
            if (isdir) sb_puts(b, "/");
            sb_puts(b, "\">");
            if (isdir) sb_puts(b, "&#128193; ");
            sb_html(b, ent2.name);
            sb_puts(b, isdir ? "/" : "");
            sb_puts(b, "</a></td><td class=n>");
            if (!isdir) sb_size(b, ent2.size);
            sb_puts(b, "</td><td class=n>");
            sb_date(b, ent2.wdate, ent2.wtime);
            sb_puts(b, "</td><td class=n>");
            if (!isdir) {
                sb_puts(b, "<a href=\"/" SHARE_DIR "/");
                if (rel[0]) { sb_url(b, rel, true); sb_puts(b, "/"); }
                sb_url(b, ent2.name, false);
                sb_puts(b, "?dl=1\">descargar</a>");
                nfiles++; bytes += ent2.size;
            } else {
                ndirs++;
            }
            sb_puts(b, "</td></tr>");
            if (b->oom) break;
        }
    }
    if (nfiles == 0 && ndirs == 0) {
        sb_puts(b, "<tr><td colspan=4 class=f>Carpeta vac&iacute;a. Copia tus archivos en la carpeta <b>"
                   SHARE_DIR "</b> de la unidad USB NOVAHOST.</td></tr>");
    }
    sb_puts(b, "</table><p class=f>");
    sb_printf(b, "%lu archivo(s), %lu carpeta(s), ", (unsigned long)nfiles, (unsigned long)ndirs);
    sb_size(b, bytes);
    sb_puts(b, " &middot; <a href=\"/api/status\">/api/status</a> &middot; <a href=\"/api/files\">/api/files</a></p>");
    if (b->oom) sb_puts(b, "<p class=bad>Listado recortado (demasiadas entradas).</p>");
}

static void respond_panel(conn_t *c, const char *rel, uint32_t dir_cluster, bool head) {
    sb_t b;
    sb_init(&b, 4096);
    panel_header(&b);
    panel_storage(&b);
    if (fat_mounted()) {
        if (dir_cluster == 0xFFFFFFFFu) {
            sb_puts(&b, "<div class=\"card warn\">No existe la carpeta <b>" SHARE_DIR "</b> en la unidad. "
                        "Creala desde Windows en la raiz de la unidad NOVAHOST.</div>");
        } else {
            build_listing(&b, rel, dir_cluster);
        }
    }
    sb_puts(&b, "</body></html>");
    queue_response(c, 200, "OK", "text/html; charset=utf-8", NULL, b.p ? b.p : "", b.len, head);
    free(b.p);
}

static void respond_status_json(conn_t *c, bool head) {
    sb_t b;
    sb_init(&b, 512);
    bool busy = disk_busy();
    sb_printf(&b, "{\"name\":\"NovaHost\",\"version\":\"" NOVAHOST_VERSION "\",\"ssid\":\"" WIFI_SSID
                  "\",\"ip\":\"" AP_IP_STR "\",\"uptime_s\":%lu,\"wifi_clients\":%d,\"usb_mounted\":%s,"
                  "\"busy\":%s,\"fs\":\"%s\",",
              (unsigned long)(to_ms_since_boot(get_absolute_time()) / 1000), novahost_wifi_clients(),
              usb_msc_mounted() ? "true" : "false", busy ? "true" : "false", fat_type_name());
    if (!busy && fat_mounted()) {
        sb_printf(&b, "\"total_bytes\":%lu,\"free_bytes\":%lu,", (unsigned long)fat_total_bytes(),
                  (unsigned long)fat_free_bytes());
    } else {
        sb_puts(&b, "\"total_bytes\":null,\"free_bytes\":null,");
    }
    sb_printf(&b, "\"http_requests\":%lu,\"flash_block_writes\":%lu,", (unsigned long)total_requests,
              (unsigned long)disk_flash_writes());
    // Progreso de envio
    int idx, cnt; uint64_t s, tot;
    uploader_progress(&idx, &cnt, &s, &tot);
    sb_puts(&b, "\"send_state\":");
    sb_json(&b, uploader_state_str());
    sb_printf(&b, ",\"send_idx\":%d,\"send_count\":%d,\"send_sent\":%lu,\"send_total\":%lu,\"send_ok\":%d,\"send_fail\":%d,",
              idx, cnt, (unsigned long)s, (unsigned long)tot, uploader_ok_count(), uploader_fail_count());
    sb_puts(&b, "\"send_error\":");
    sb_json(&b, uploader_last_error());
    sb_puts(&b, ",\"wifi_status\":");
    sb_json(&b, novahost_wifi_status());
    sb_puts(&b, "}");
    queue_response(c, 200, "OK", "application/json", "Access-Control-Allow-Origin: *\r\n", b.p ? b.p : "", b.len, head);
    free(b.p);
}

// Lee un parametro de la query string (?a=b&c=d) a dst. Devuelve true si existe.
static bool query_get(const char *q, const char *key, char *dst, size_t dstsz) {
    if (!q) return false;
    size_t kl = strlen(key);
    const char *p = q;
    while ((p = strchr(p, key[0] ? key[0] : '?'))) {
        // buscar "key=" delimitado por & o ?
        if ((p == q || p[-1] == '?' || p[-1] == '&') && strncmp(p, key, kl) == 0 && p[kl] == '=') {
            const char *v = p + kl + 1;
            size_t o = 0;
            while (*v && *v != '&' && o + 1 < dstsz) {
                char ch = *v++;
                if (ch == '+') ch = ' ';
                else if (ch == '%' && isxdigit((unsigned char)v[0]) && isxdigit((unsigned char)v[1])) {
                    char hx[3] = { v[0], v[1], 0 }; ch = (char)strtol(hx, NULL, 16); v += 2;
                }
                dst[o++] = ch;
            }
            dst[o] = 0;
            return true;
        }
        p++;
    }
    return false;
}

static void respond_config_json(conn_t *c, const char *query, bool head) {
    // Si vienen parametros, aplicarlos y guardar
    bool changed = false;
    char v[80];
    if (query_get(query, "ip", v, sizeof(v))) {
        if (v[0] == 0 || !strcmp(v, "auto")) { g_cfg.target_ip = 0; changed = true; }
        else { ip_addr_t a; if (ipaddr_aton(v, &a)) { g_cfg.target_ip = lwip_ntohl(ip_addr_get_ip4_u32(&a)); changed = true; } }
    }
    if (query_get(query, "port", v, sizeof(v)) && v[0]) { g_cfg.target_port = (uint16_t)atoi(v); changed = true; }
    if (query_get(query, "raw", v, sizeof(v))) { g_cfg.send_raw = atoi(v) != 0; changed = true; }
    if (query_get(query, "path", v, sizeof(v)) && v[0]) { strncpy(g_cfg.http_path, v, sizeof(g_cfg.http_path) - 1); g_cfg.http_path[sizeof(g_cfg.http_path) - 1] = 0; changed = true; }
    if (query_get(query, "timeout", v, sizeof(v)) && v[0]) { g_cfg.timeout_ms = (uint16_t)atoi(v); changed = true; }
    if (query_get(query, "retries", v, sizeof(v)) && v[0]) { g_cfg.retries = (uint8_t)atoi(v); changed = true; }
    bool saved = true;
    if (changed) saved = config_save();

    sb_t b; sb_init(&b, 256);
    sb_puts(&b, "{\"ok\":");
    sb_puts(&b, saved ? "true" : "false");
    if (g_cfg.target_ip) {
        ip_addr_t a; ip_addr_set_ip4_u32(&a, lwip_htonl(g_cfg.target_ip));
        sb_puts(&b, ",\"ip\":"); sb_json(&b, ipaddr_ntoa(&a));
    } else {
        sb_puts(&b, ",\"ip\":\"\"");
    }
    sb_printf(&b, ",\"port\":%u,\"raw\":%s,", g_cfg.target_port, g_cfg.send_raw ? "true" : "false");
    sb_puts(&b, "\"path\":"); sb_json(&b, g_cfg.http_path);
    sb_printf(&b, ",\"timeout\":%u,\"retries\":%u}", g_cfg.timeout_ms, g_cfg.retries);
    queue_response(c, 200, "OK", "application/json", "Access-Control-Allow-Origin: *\r\n", b.p ? b.p : "", b.len, head);
    free(b.p);
}

static void respond_files_json(conn_t *c, const char *rel, uint32_t dir_cluster, bool head) {
    sb_t b;
    sb_init(&b, 1024);
    sb_puts(&b, "{\"dir\":");
    snprintf(fpath, sizeof(fpath), "/" SHARE_DIR "%s%s", rel[0] ? "/" : "", rel);
    sb_json(&b, fpath);
    sb_puts(&b, ",\"entries\":[");
    fat_dir_t d;
    fat_dir_open(&d, dir_cluster);
    bool first = true;
    while (fat_dir_next(&d, &ent2) == 1) {
        if (ent2.attr & 0x02) continue;
        bool isdir = ent2.attr & FAT_ATTR_DIR;
        if (!first) sb_puts(&b, ",");
        first = false;
        sb_puts(&b, "{\"name\":");
        sb_json(&b, ent2.name);
        sb_printf(&b, ",\"dir\":%s,\"size\":%lu,\"url\":\"/" SHARE_DIR "/", isdir ? "true" : "false",
                  (unsigned long)(isdir ? 0 : ent2.size));
        if (rel[0]) { sb_url(&b, rel, true); sb_puts(&b, "/"); }
        sb_url(&b, ent2.name, false);
        sb_puts(&b, isdir ? "/\"}" : "\"}");
        if (b.oom) break;
    }
    sb_puts(&b, "]}");
    queue_response(c, 200, "OK", "application/json", "Access-Control-Allow-Origin: *\r\n", b.p ? b.p : "", b.len, head);
    free(b.p);
}

// ---------------- archivos ----------------

static void respond_file(conn_t *c, const fat_entry_t *e, const char *range, size_t range_len,
                         bool download, bool head) {
    uint32_t size = e->size;
    uint32_t start = 0, end = size ? size - 1 : 0;
    bool partial = false;

    if (range && size > 0 && range_len > 6 && strncasecmp(range, "bytes=", 6) == 0) {
        char rb[64];
        size_t n = range_len - 6 < sizeof(rb) - 1 ? range_len - 6 : sizeof(rb) - 1;
        memcpy(rb, range + 6, n); rb[n] = 0;
        if (!strchr(rb, ',')) {                      // un solo rango
            char *dash = strchr(rb, '-');
            if (dash) {
                *dash = 0;
                char *a = rb, *z = dash + 1;
                bool ok = true;
                if (*a == 0 && *z) {                 // bytes=-N (ultimos N)
                    uint32_t suf = strtoul(z, NULL, 10);
                    if (suf == 0) ok = false;
                    else { start = suf >= size ? 0 : size - suf; end = size - 1; }
                } else if (*a) {
                    start = strtoul(a, NULL, 10);
                    end = *z ? strtoul(z, NULL, 10) : size - 1;
                    if (end >= size) end = size - 1;
                    if (start > end) ok = false;
                } else ok = false;
                if (!ok || start >= size) {
                    char extra[64];
                    snprintf(extra, sizeof(extra), "Content-Range: bytes */%lu\r\n", (unsigned long)size);
                    queue_response(c, 416, "Range Not Satisfiable", "text/plain", extra, "", 0, head);
                    return;
                }
                partial = true;
            }
        }
    }

    uint32_t len = size ? end - start + 1 : 0;

    // Recorrer la cadena de clusters hasta el inicio pedido
    uint32_t cb = fat_cluster_bytes();
    uint32_t cl = e->cluster, skip = start / cb;
    if (len > 0) {
        if (!fat_valid_cluster(cl)) { respond_text(c, 500, "Internal Server Error", "Archivo danado (cluster invalido).", head); return; }
        for (uint32_t i = 0; i < skip; i++) {
            cl = fat_next_cluster(cl);
            if (cl == 0xFFFFFFFFu) { respond_text(c, 500, "Internal Server Error", "Archivo danado (cadena FAT corta).", head); return; }
        }
    }

    sb_t x;
    sb_init(&x, 512);
    sb_puts(&x, "Accept-Ranges: bytes\r\nAccess-Control-Allow-Origin: *\r\n");
    if (partial) sb_printf(&x, "Content-Range: bytes %lu-%lu/%lu\r\n", (unsigned long)start, (unsigned long)end, (unsigned long)size);
    if (download) {
        sb_puts(&x, "Content-Disposition: attachment; filename=\"");
        for (const char *p = e->name; *p; p++) {
            unsigned char ch = (unsigned char)*p;
            char o = (ch < 0x20 || ch >= 0x7f || ch == '"' || ch == '\\') ? '_' : (char)ch;
            sb_putn(&x, &o, 1);
        }
        sb_puts(&x, "\"; filename*=UTF-8''");
        sb_url(&x, e->name, false);
        sb_puts(&x, "\r\n");
    }

    // Cabeceras (el cuerpo se envia en streaming desde la flash)
    sb_t h;
    sb_init(&h, 512);
    sb_printf(&h, "HTTP/1.1 %d %s\r\nServer: NovaHost/" NOVAHOST_VERSION "\r\nConnection: close\r\n"
                  "Cache-Control: no-cache\r\nContent-Type: %s\r\nContent-Length: %lu\r\n",
              partial ? 206 : 200, partial ? "Partial Content" : "OK", mime_for(e->name), (unsigned long)len);
    if (x.p) sb_puts(&h, x.p);
    sb_puts(&h, "\r\n");
    free(x.p);
    if (h.oom) { free(h.p); respond_text(c, 500, "Internal Server Error", "Sin memoria.", head); return; }
    c->out = h.p; c->out_len = h.len; c->out_pos = 0;

    if (!head && len > 0) {
        c->file = true;
        c->cl = cl;
        c->cl_off = start % cb;
        c->remaining = len;
        c->gen = disk_write_generation();
    }
}

// ---------------- enrutado ----------------

static bool host_is_local(const char *host, size_t len) {
    if (!host) return true;   // HTTP/1.0 sin Host
    size_t ipl = strlen(AP_IP_STR), hl = strlen(AP_HOSTNAME);
    if (len >= ipl && strncmp(host, AP_IP_STR, ipl) == 0 && (len == ipl || host[ipl] == ':')) return true;
    if (len >= hl && strncasecmp(host, AP_HOSTNAME, hl) == 0 &&
        (len == hl || host[hl] == ':' || host[hl] == '.')) return true;
    return false;
}

static void handle_request(conn_t *c) {
    total_requests++;
    char *req = c->req;
    // Cabeceras primero, con la peticion intacta
    size_t host_len = 0, range_len = 0;
    const char *host = find_header(req, "Host", &host_len);
    const char *range = find_header(req, "Range", &range_len);
    char *sp1 = strchr(req, ' ');
    char *sp2 = sp1 ? strchr(sp1 + 1, ' ') : NULL;
    char *eol = strstr(req, "\r\n");
    if (!sp1 || !sp2 || !eol || sp2 > eol) {
        respond_text(c, 400, "Bad Request", "Peticion no valida.", false);
        return;
    }
    *sp1 = 0;
    *sp2 = 0;
    const char *method = req;
    bool head = strcmp(method, "HEAD") == 0;
    char *target = sp1 + 1;
    size_t tlen = (size_t)(sp2 - target);

    char ipbuf[20];
    ipaddr_ntoa_r(&c->pcb->remote_ip, ipbuf, sizeof(ipbuf));
    {
        char shown[96];
        size_t n = tlen < sizeof(shown) - 1 ? tlen : sizeof(shown) - 1;
        memcpy(shown, target, n); shown[n] = 0;
        char hshown[64];
        size_t hn = host ? (host_len < sizeof(hshown) - 1 ? host_len : sizeof(hshown) - 1) : 0;
        if (host) memcpy(hshown, host, hn);
        hshown[hn] = 0;
        LOG("HTTP %s %s %s (Host: %s)", ipbuf, method, shown, hn ? hshown : "-");
    }
    novahost_activity();

    if (!head && strcmp(method, "GET") != 0) {
        queue_response(c, 405, "Method Not Allowed", "text/plain", "Allow: GET, HEAD\r\n", "", 0, false);
        return;
    }

    // Pruebas de conexion (Nintendo Switch y otros): cualquier otro dominio
    // recibe 200 con "X-Organization: Nintendo". Asi la consola da la red por
    // valida y no intenta abrir un navegador de registro (portal cautivo).
    // En el puerto 8080 cualquier dominio recibe la web local (el DNS ya
    // dirige todos los nombres a 192.168.4.1).
    if (c->port != HTTP_PORT_ALT && !host_is_local(host, host_len)) {
        static const char ok_body[] =
            "<!doctype html><html><head><title>Success</title></head><body>Success. "
            "NovaHost: <a href=\"http://" AP_IP_STR "/\">http://" AP_IP_STR "/</a></body></html>";
        queue_response(c, 200, "OK", "text/html", NULL,
                       ok_body, sizeof(ok_body) - 1, head);
        return;
    }

    char *q = strchr(target, '?');
    size_t plen = q ? (size_t)(q - target) : tlen;
    bool download = q && (strstr(q, "?dl=1") || strstr(q, "&dl=1"));
    if (!url_decode(target, plen, dpath, sizeof(dpath)) || dpath[0] != '/') {
        respond_text(c, 400, "Bad Request", "Ruta no valida.", head);
        return;
    }

    if (!strcmp(dpath, "/favicon.ico")) {
        queue_response(c, 204, "No Content", NULL, NULL, "", 0, true);
        return;
    }
    if (!strcmp(dpath, "/api/status")) {
        respond_status_json(c, head);
        return;
    }
    if (!strcmp(dpath, "/api/send") || !strcmp(dpath, "/enviar")) {
        uploader_start();
        static const char body[] = "{\"ok\":true,\"msg\":\"envio iniciado\"}";
        queue_response(c, 200, "OK", "application/json", "Access-Control-Allow-Origin: *\r\n",
                       body, sizeof(body) - 1, head);
        return;
    }
    if (!strcmp(dpath, "/api/cancel")) {
        uploader_cancel();
        static const char body[] = "{\"ok\":true,\"msg\":\"cancelado\"}";
        queue_response(c, 200, "OK", "application/json", "Access-Control-Allow-Origin: *\r\n",
                       body, sizeof(body) - 1, head);
        return;
    }
    if (!strcmp(dpath, "/api/config")) {
        respond_config_json(c, q, head);
        return;
    }
    if (!strcmp(dpath, "/api/reboot")) {
        static const char body[] = "<!doctype html><meta charset=utf-8><body style=\"font-family:sans-serif;"
            "background:#10131a;color:#e8ecf4;padding:1em\">Reiniciando NovaHost... vuelve a conectarte en unos segundos.</body>";
        queue_response(c, 200, "OK", "text/html; charset=utf-8", NULL, body, sizeof(body) - 1, head);
        reboot_pending_ms = to_ms_since_boot(get_absolute_time()) + 400;
        return;
    }

    bool is_panel = !strcmp(dpath, "/") || !strcmp(dpath, "/index.html");
    bool is_api_files = !strncmp(dpath, "/api/files", 10) && (dpath[10] == 0 || dpath[10] == '/');
    const char *rel = NULL;
    if (!strncmp(dpath, "/" SHARE_DIR, strlen("/" SHARE_DIR))) rel = dpath + strlen("/" SHARE_DIR);
    else if (!strncmp(dpath, "/files", 6)) rel = dpath + 6;
    else if (is_api_files) rel = dpath + 10;
    if (rel && *rel != 0 && *rel != '/') rel = NULL;     // p. ej. "/kaihenX"

    bool fallback = false;
    if (!is_panel && !rel) {
        // Cualquier otra ruta se busca dentro de /kaihen: /archivo.bin -> /kaihen/archivo.bin
        rel = dpath;
        fallback = true;
    }
    if (rel && !fallback && !is_api_files && *rel == 0) {   // "/kaihen" -> "/kaihen/"
        respond_redirect(c, "/" SHARE_DIR "/", 301, head);
        return;
    }

    // A partir de aqui se lee el sistema de archivos
    if (disk_busy()) {
        respond_busy(c, head);
        return;
    }

    if (is_panel) {
        uint32_t dc = 0xFFFFFFFFu;
        if (fat_mounted() && fat_find(SHARE_DIR, &ent) && (ent.attr & FAT_ATTR_DIR)) dc = ent.cluster;
        respond_panel(c, "", dc, head);
        return;
    }
    if (!fat_mounted()) {
        respond_text(c, 503, "Service Unavailable", "La unidad no tiene un sistema de archivos FAT legible.", head);
        return;
    }

    while (*rel == '/') rel++;
    bool trailing = plen > 0 && target[plen - 1] == '/';
    char relbuf[600];
    strncpy(relbuf, rel, sizeof(relbuf) - 1); relbuf[sizeof(relbuf) - 1] = 0;
    size_t rl = strlen(relbuf);
    while (rl && relbuf[rl - 1] == '/') relbuf[--rl] = 0;

    snprintf(fpath, sizeof(fpath), SHARE_DIR "/%s", relbuf);
    if (!fat_find(fpath, &ent)) {
        respond_text(c, 404, "Not Found", fallback ? "No existe esa pagina ni un archivo con ese nombre en /" SHARE_DIR "."
                                                  : "Archivo no encontrado en /" SHARE_DIR ".", head);
        return;
    }
    if (ent.attr & FAT_ATTR_DIR) {
        if (is_api_files) { respond_files_json(c, relbuf, ent.cluster, head); return; }
        if (!trailing) {
            sb_t loc; sb_init(&loc, 256);
            sb_puts(&loc, "/" SHARE_DIR "/");
            sb_url(&loc, relbuf, true);
            sb_puts(&loc, "/");
            respond_redirect(c, loc.p ? loc.p : "/", 301, head);
            free(loc.p);
            return;
        }
        respond_panel(c, relbuf, ent.cluster, head);
        return;
    }
    if (is_api_files) {
        respond_text(c, 400, "Bad Request", "No es una carpeta.", head);
        return;
    }
    LOG("HTTP %s enviando %s (%lu B)", ipbuf, ent.name, (unsigned long)ent.size);
    respond_file(c, &ent, range, range_len, download, head);
}

// ---------------- envio ----------------

static err_t send_pending(conn_t *c) {
    struct tcp_pcb *pcb = c->pcb;
    if (!pcb) return ERR_OK;

    if (c->out) {
        while (c->out_pos < c->out_len) {
            uint32_t n = c->out_len - c->out_pos;
            uint32_t space = tcp_sndbuf(pcb);
            if (space == 0) break;
            if (n > space) n = space;
            if (tcp_write(pcb, c->out + c->out_pos, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK) break;
            c->out_pos += n;
        }
        if (c->out_pos >= c->out_len) { free(c->out); c->out = NULL; }
    }

    if (!c->out && c->file && c->remaining) {
        if (disk_write_generation() != c->gen) {
            LOG("HTTP: transferencia cancelada, la unidad cambio desde USB");
            return conn_abort(c);
        }
        uint32_t cb = fat_cluster_bytes();
        while (c->remaining) {
            uint32_t space = tcp_sndbuf(pcb);
            if (space == 0) break;
            if (tcp_sndqueuelen(pcb) >= TCP_SND_QUEUELEN - 2) break;
            uint32_t n = c->remaining;
            if (n > space) n = space;
            if (n > sizeof(tmpbuf)) n = sizeof(tmpbuf);
            if (n > cb - c->cl_off) n = cb - c->cl_off;
            disk_read_bytes(fat_cluster_offset(c->cl) + c->cl_off, tmpbuf, n);
            if (tcp_write(pcb, tmpbuf, (u16_t)n, TCP_WRITE_FLAG_COPY |
                          (c->remaining > n ? TCP_WRITE_FLAG_MORE : 0)) != ERR_OK) break;
            c->remaining -= n;
            c->sent_total += n;
            c->cl_off += n;
            if (c->cl_off >= cb && c->remaining) {
                c->cl = fat_next_cluster(c->cl);
                c->cl_off = 0;
                if (c->cl == 0xFFFFFFFFu) {
                    LOG("HTTP: cadena FAT interrumpida, se corta la transferencia");
                    tcp_output(pcb);
                    return conn_abort(c);
                }
            }
        }
    }

    tcp_output(pcb);

    if (!c->out && (!c->file || c->remaining == 0)) {
        if (c->file) LOG("HTTP: archivo enviado (%lu B)", (unsigned long)c->sent_total);
        return conn_close(c);   // el cierre es ordenado: los datos en cola se envian
    }
    return ERR_OK;
}

// ---------------- callbacks lwIP ----------------

static err_t on_sent(void *arg, struct tcp_pcb *pcb, u16_t len) {
    (void)pcb; (void)len;
    conn_t *c = (conn_t *)arg;
    if (!c) return ERR_OK;
    c->idle = 0;
    return send_pending(c);
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err) {
    conn_t *c = (conn_t *)arg;
    if (!c) {
        if (p) { tcp_recved(pcb, p->tot_len); pbuf_free(p); }
        return ERR_OK;
    }
    if (!p) {                       // el cliente cerro su lado
        if (c->st == C_RECV) return conn_close(c);
        return ERR_OK;              // seguir enviando la respuesta
    }
    if (err != ERR_OK) { pbuf_free(p); return ERR_OK; }

    tcp_recved(pcb, p->tot_len);
    c->idle = 0;
    if (c->st == C_RECV) {
        uint16_t space = REQ_MAX - c->req_len;
        uint16_t n = p->tot_len < space ? p->tot_len : space;
        pbuf_copy_partial(p, c->req + c->req_len, n, 0);
        c->req_len += n;
        c->req[c->req_len] = 0;
        pbuf_free(p);
        if (strstr(c->req, "\r\n\r\n")) {
            c->st = C_SEND;
            handle_request(c);
            return send_pending(c);
        }
        if (c->req_len >= REQ_MAX) {
            c->st = C_SEND;
            respond_text(c, 431, "Request Header Fields Too Large", "Cabeceras demasiado grandes.", false);
            return send_pending(c);
        }
        return ERR_OK;
    }
    pbuf_free(p);
    return ERR_OK;
}

static err_t on_poll(void *arg, struct tcp_pcb *pcb) {
    (void)pcb;
    conn_t *c = (conn_t *)arg;
    if (!c) return ERR_OK;
    c->idle++;
    if (c->st == C_RECV && c->idle > 10) return conn_close(c);   // ~20 s sin peticion
    if (c->st == C_SEND) {
        if (c->idle > 30) return conn_abort(c);                  // ~60 s sin avanzar
        return send_pending(c);
    }
    return ERR_OK;
}

static void on_err(void *arg, err_t err) {
    (void)err;
    conn_t *c = (conn_t *)arg;
    if (c) conn_release(c);     // lwIP ya libero el pcb
}

static err_t on_accept(void *arg, struct tcp_pcb *newpcb, err_t err) {
    (void)arg;
    if (err != ERR_OK || !newpcb) return ERR_VAL;
    conn_t *c = NULL;
    for (int i = 0; i < MAX_CONN; i++) if (conns[i].st == C_FREE) { c = &conns[i]; break; }
    if (!c) {
        LOG("HTTP: demasiadas conexiones, se rechaza una");
        tcp_abort(newpcb);
        return ERR_ABRT;
    }
    memset(c, 0, sizeof(*c) - 0);
    c->pcb = newpcb;
    c->st = C_RECV;
    c->port = newpcb->local_port;
    tcp_setprio(newpcb, TCP_PRIO_MIN);
    tcp_arg(newpcb, c);
    tcp_recv(newpcb, on_recv);
    tcp_sent(newpcb, on_sent);
    tcp_err(newpcb, on_err);
    tcp_poll(newpcb, on_poll, POLL_INTERVAL);
    return ERR_OK;
}

static struct tcp_pcb *listen_on(uint16_t port) {
    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_ANY);
    if (!pcb) return NULL;
    if (tcp_bind(pcb, IP_ANY_TYPE, port) != ERR_OK) { tcp_close(pcb); return NULL; }
    struct tcp_pcb *l = tcp_listen_with_backlog(pcb, 4);
    if (!l) { tcp_close(pcb); return NULL; }
    tcp_accept(l, on_accept);
    LOG("HTTP: servidor escuchando en http://" AP_IP_STR ":%u/", port);
    return l;
}

bool http_server_init(void) {
    listen_pcb = listen_on(HTTP_PORT);
    listen_pcb_alt = listen_on(HTTP_PORT_ALT);
    return listen_pcb != NULL || listen_pcb_alt != NULL;
}
