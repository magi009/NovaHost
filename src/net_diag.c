// Diagnostico de red: registra por USB serie que pide cada cliente Wi-Fi.
//  - nombres consultados al DNS
//  - intentos de conexion TCP a puertos distintos del 80 (no hay nada escuchando)
//  - paquetes UDP a puertos distintos de DNS/DHCP
// Solo observa: nunca consume ni modifica paquetes.
#include <string.h>
#include <stdio.h>
#include "pico/stdlib.h"
#include "lwip/pbuf.h"
#include "lwip/netif.h"

#include "novahost_hooks.h"
#include "log.h"

#define SEEN_MAX     24
#define SEEN_WINDOW  30000u   // no repetir el mismo aviso antes de 30 s

typedef struct { uint32_t key; uint32_t ms; } seen_t;
static seen_t seen[SEEN_MAX];

static uint32_t fnv1a(const void *data, size_t n, uint32_t h) {
    const uint8_t *b = data;
    for (size_t i = 0; i < n; i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}

// true si es la primera vez (en la ventana) que se ve esta clave
static bool first_time(uint32_t key) {
    uint32_t now = to_ms_since_boot(get_absolute_time());
    int oldest = 0;
    for (int i = 0; i < SEEN_MAX; i++) {
        if (seen[i].key == key && seen[i].ms && now - seen[i].ms < SEEN_WINDOW) return false;
        if (seen[i].ms < seen[oldest].ms) oldest = i;
    }
    seen[oldest].key = key;
    seen[oldest].ms = now ? now : 1;
    return true;
}

static void dns_name(const uint8_t *q, size_t len, char *out, size_t outsz) {
    size_t i = 0, o = 0;
    while (i < len && q[i] != 0 && o + 1 < outsz) {
        uint8_t l = q[i++];
        if (l > 63 || i + l > len) break;
        if (o && o + 1 < outsz) out[o++] = '.';
        for (uint8_t k = 0; k < l && o + 1 < outsz; k++) {
            char c = (char)q[i + k];
            out[o++] = (c >= 32 && c < 127) ? c : '?';
        }
        i += l;
    }
    out[o] = 0;
}

static uint32_t last_client;   // IP del ultimo cliente visto (0 si ninguno)

uint32_t netdiag_last_client_ip(void) { return last_client; }

int novahost_ip4_input_hook(struct pbuf *p, struct netif *inp) {
    (void)inp;
    if (!p || p->len < 20) return 0;
    const uint8_t *ip = (const uint8_t *)p->payload;
    if ((ip[0] >> 4) != 4) return 0;
    if (ip[12] == 192 && ip[13] == 168 && ip[14] == 4 && ip[15] != 1 && ip[15] != 255) {
        last_client = ((uint32_t)ip[12] << 24) | (ip[13] << 16) | (ip[14] << 8) | ip[15];
    }
    uint32_t ihl = (ip[0] & 15u) * 4u;
    uint8_t proto = ip[9];
    if (p->len < ihl + 8) return 0;
    const uint8_t *l4 = ip + ihl;
    uint16_t dport = (uint16_t)((l4[2] << 8) | l4[3]);
    char src[16];
    snprintf(src, sizeof(src), "%u.%u.%u.%u", ip[12], ip[13], ip[14], ip[15]);

    if (proto == 6 && p->len >= ihl + 14) {                 // TCP
        uint8_t flags = l4[13];
        bool syn = (flags & 0x02) && !(flags & 0x10);
        bool foreign = !(ip[16] == 192 && ip[17] == 168 && ip[18] == 4 && ip[19] == 1);
        if (syn && foreign) {
            uint32_t key = fnv1a(&dport, 2, fnv1a(ip + 12, 8, 0x46524e00u));
            if (first_time(key)) {
                LOG("RED %s intenta conectar a la IP externa %u.%u.%u.%u:%u (sin Internet: no llegara)",
                    src, ip[16], ip[17], ip[18], ip[19], dport);
            }
        } else if (syn && dport != 80 && dport != 8080) {
            uint32_t key = fnv1a(&dport, 2, fnv1a(ip + 12, 4, 0x54435000u));
            if (first_time(key)) {
                LOG("RED %s intenta conectar por TCP al puerto %u (NovaHost solo escucha en 80 y 8080)", src, dport);
            }
        }
    } else if (proto == 17) {                               // UDP
        if (dport == 53 && p->len >= ihl + 8 + 12 + 1) {
            char name[128];
            dns_name(l4 + 8 + 12, p->len - (ihl + 8 + 12), name, sizeof(name));
            if (name[0] && first_time(fnv1a(name, strlen(name), 0x444e5300u))) {
                LOG("DNS %s pregunta por %s", src, name);
            }
        } else if (dport != 67 && dport != 68) {
            uint32_t key = fnv1a(&dport, 2, fnv1a(ip + 12, 4, 0x55445000u));
            if (first_time(key)) {
                LOG("RED %s envia UDP al puerto %u", src, dport);
            }
        }
    }
    return 0;   // el paquete sigue su curso normal
}
