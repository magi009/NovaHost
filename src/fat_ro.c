// Lector FAT12/FAT16 de solo lectura con soporte de nombres largos (LFN).
// El firmware nunca escribe en el sistema de archivos salvo al formatear:
// solo Windows (via USB MSC) modifica los archivos.
#include <string.h>
#include <ctype.h>
#include "novahost.h"
#include "log.h"

#define EOC 0xFFFFFFFFu

typedef struct {
    bool mounted;
    uint8_t type;          // 12 o 16
    uint32_t vol;          // byte de inicio del volumen (particion)
    uint32_t spc;
    uint32_t fat_off;      // bytes
    uint32_t fat_size;     // bytes por FAT
    uint32_t root_off;
    uint32_t root_ents;
    uint32_t data_off;
    uint32_t clusters;
} fat_fs_t;

static fat_fs_t fs;

static uint8_t rd8(uint32_t off) { uint8_t v; disk_read_bytes(off, &v, 1); return v; }
static uint16_t rd16(uint32_t off) { uint8_t b[2]; disk_read_bytes(off, b, 2); return b[0] | (b[1] << 8); }
static uint32_t rd32(uint32_t off) { uint8_t b[4]; disk_read_bytes(off, b, 4); return b[0] | (b[1] << 8) | (b[2] << 16) | ((uint32_t)b[3] << 24); }

static bool parse_bpb(uint32_t vol) {
    uint16_t bps = rd16(vol + 11);
    uint8_t spc = rd8(vol + 13);
    uint16_t rsvd = rd16(vol + 14);
    uint8_t nfats = rd8(vol + 16);
    uint16_t rootents = rd16(vol + 17);
    uint32_t tot = rd16(vol + 19);
    uint16_t fatsz = rd16(vol + 22);
    if (tot == 0) tot = rd32(vol + 32);

    if (bps != 512) return false;
    if (spc == 0 || (spc & (spc - 1))) return false;
    if (rsvd == 0 || nfats == 0 || nfats > 4 || fatsz == 0 || rootents == 0) return false;   // FAT32 no soportado
    if (vol + (uint64_t)tot * 512u > DISK_SIZE_BYTES) return false;

    uint32_t root_secs = (rootents * 32u + 511u) / 512u;
    uint32_t data_sec = rsvd + nfats * fatsz + root_secs;
    if (data_sec >= tot) return false;
    uint32_t clusters = (tot - data_sec) / spc;

    fs.vol = vol;
    fs.spc = spc;
    fs.fat_off = vol + rsvd * 512u;
    fs.fat_size = fatsz * 512u;
    fs.root_off = vol + (rsvd + nfats * fatsz) * 512u;
    fs.root_ents = rootents;
    fs.data_off = vol + data_sec * 512u;
    fs.clusters = clusters;
    if (clusters < 4085) fs.type = 12;
    else if (clusters < 65525) fs.type = 16;
    else return false;
    return true;
}

bool fat_mount(void) {
    memset(&fs, 0, sizeof(fs));
    if (!disk_available()) return false;
    if (rd8(510) != 0x55 || rd8(511) != 0xAA) return false;

    uint8_t j = rd8(0);
    bool ok = false;
    if (j == 0xEB || j == 0xE9) ok = parse_bpb(0);
    if (!ok) {
        // Puede tener tabla de particiones MBR: usar la primera particion FAT
        for (int i = 0; i < 4 && !ok; i++) {
            uint32_t pe = 446 + i * 16;
            uint8_t type = rd8(pe + 4);
            uint32_t start = rd32(pe + 8);
            if ((type == 0x01 || type == 0x04 || type == 0x06 || type == 0x0E) && start > 0 &&
                start < DISK_SECTOR_COUNT) {
                ok = parse_bpb(start * 512u);
            }
        }
    }
    fs.mounted = ok;
    if (ok) {
        LOG("sistema de archivos: FAT%u, %lu clusters de %lu B, libre %lu KB",
            fs.type, (unsigned long)fs.clusters, (unsigned long)(fs.spc * 512u),
            (unsigned long)(fat_free_bytes() / 1024));
    }
    return ok;
}

bool fat_mounted(void) { return fs.mounted; }
const char *fat_type_name(void) { return !fs.mounted ? "sin formato" : fs.type == 12 ? "FAT12" : "FAT16"; }
uint32_t fat_cluster_bytes(void) { return fs.spc * 512u; }
uint32_t fat_total_bytes(void) { return fs.mounted ? fs.clusters * fs.spc * 512u : 0; }

bool fat_valid_cluster(uint32_t c) { return fs.mounted && c >= 2 && c < fs.clusters + 2; }

static uint32_t fat_raw(uint32_t c) {
    if (fs.type == 12) {
        uint32_t off = c + c / 2;
        if (off + 1 >= fs.fat_size) return 0xFFF;
        uint16_t v = rd16(fs.fat_off + off);
        return (c & 1) ? (v >> 4) : (v & 0x0FFF);
    }
    if (c * 2 + 1 >= fs.fat_size) return 0xFFFF;
    return rd16(fs.fat_off + c * 2);
}

uint32_t fat_next_cluster(uint32_t c) {
    if (!fat_valid_cluster(c)) return EOC;
    uint32_t v = fat_raw(c);
    if (!fat_valid_cluster(v)) return EOC;   // fin de cadena, libre, defectuoso o invalido
    return v;
}

uint32_t fat_cluster_offset(uint32_t c) {
    return fs.data_off + (c - 2) * fs.spc * 512u;
}

uint32_t fat_free_bytes(void) {
    if (!fs.mounted) return 0;
    uint32_t nfree = 0;
    for (uint32_t c = 2; c < fs.clusters + 2; c++) {
        if (fat_raw(c) == 0) nfree++;
    }
    return nfree * fs.spc * 512u;
}

// ---------------- Directorios ----------------

void fat_dir_open(fat_dir_t *d, uint32_t cluster) {
    d->cluster = cluster;
    d->index = 0;
    d->guard = 0;
}

// Devuelve el desplazamiento de la entrada actual o 0 si no hay mas.
static uint32_t dir_entry_off(fat_dir_t *d) {
    if (d->cluster == 0) {
        if (d->index >= fs.root_ents) return 0;
        return fs.root_off + d->index * 32u;
    }
    uint32_t per = fs.spc * 16u;
    while (d->index >= per) {
        d->cluster = fat_next_cluster(d->cluster);
        d->index -= per;
        if (d->cluster == EOC || ++d->guard > fs.clusters) return 0;
    }
    if (!fat_valid_cluster(d->cluster)) return 0;
    return fat_cluster_offset(d->cluster) + d->index * 32u;
}

static size_t utf8_put(char *out, size_t pos, size_t max, uint32_t cp) {
    char b[4]; size_t n;
    if (cp < 0x80) { b[0] = cp; n = 1; }
    else if (cp < 0x800) { b[0] = 0xC0 | (cp >> 6); b[1] = 0x80 | (cp & 0x3F); n = 2; }
    else if (cp < 0x10000) { b[0] = 0xE0 | (cp >> 12); b[1] = 0x80 | ((cp >> 6) & 0x3F); b[2] = 0x80 | (cp & 0x3F); n = 3; }
    else { b[0] = 0xF0 | (cp >> 18); b[1] = 0x80 | ((cp >> 12) & 0x3F); b[2] = 0x80 | ((cp >> 6) & 0x3F); b[3] = 0x80 | (cp & 0x3F); n = 4; }
    if (pos + n >= max) return pos;
    memcpy(out + pos, b, n);
    return pos + n;
}

static uint8_t sfn_checksum(const uint8_t *name) {
    uint8_t sum = 0;
    for (int i = 0; i < 11; i++) sum = ((sum & 1) << 7) + (sum >> 1) + name[i];
    return sum;
}

static const uint8_t lfn_pos[13] = { 1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30 };

static uint16_t lfn_buf[260];

int fat_dir_next(fat_dir_t *d, fat_entry_t *e) {
    if (!fs.mounted) return -1;
    int lfn_expect = 0;    // siguiente ordinal esperado (descendente)
    uint8_t lfn_sum = 0;
    bool lfn_ok = false;

    for (;;) {
        uint32_t off = dir_entry_off(d);
        if (off == 0) return 0;
        uint8_t r[32];
        disk_read_bytes(off, r, 32);
        d->index++;

        if (r[0] == 0x00) return 0;              // fin del directorio
        if (r[0] == 0xE5) { lfn_ok = false; lfn_expect = 0; continue; }

        if (r[11] == 0x0F) {                     // entrada de nombre largo
            uint8_t ord = r[0];
            int seq = ord & 0x1F;
            if (seq < 1 || seq > 20) { lfn_ok = false; continue; }
            if (ord & 0x40) {
                lfn_ok = true;
                lfn_sum = r[13];
                for (int i = 0; i < 260; i++) lfn_buf[i] = 0;
            } else if (!lfn_ok || seq != lfn_expect || r[13] != lfn_sum) {
                lfn_ok = false;
                continue;
            }
            for (int i = 0; i < 13; i++) {
                lfn_buf[(seq - 1) * 13 + i] = r[lfn_pos[i]] | (r[lfn_pos[i] + 1] << 8);
            }
            lfn_expect = seq - 1;
            continue;
        }

        if (r[11] & 0x08) { lfn_ok = false; continue; }   // etiqueta de volumen
        if (r[0] == '.') { lfn_ok = false; continue; }    // "." y ".."

        size_t p = 0;
        if (lfn_ok && lfn_expect == 0 && sfn_checksum(r) == lfn_sum) {
            for (int i = 0; i < 260 && lfn_buf[i] && lfn_buf[i] != 0xFFFF; i++) {
                uint32_t cp = lfn_buf[i];
                if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < 260 &&
                    lfn_buf[i + 1] >= 0xDC00 && lfn_buf[i + 1] < 0xE000) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lfn_buf[i + 1] - 0xDC00);
                    i++;
                }
                p = utf8_put(e->name, p, FAT_NAME_MAX, cp);
            }
        } else {
            bool lower_base = r[12] & 0x08, lower_ext = r[12] & 0x10;
            for (int i = 0; i < 8 && r[i] != ' '; i++) {
                uint8_t c = (i == 0 && r[0] == 0x05) ? 0xE5 : r[i];
                if (lower_base) c = tolower(c);
                p = utf8_put(e->name, p, FAT_NAME_MAX, c < 0x80 ? c : '_');
            }
            if (r[8] != ' ') {
                p = utf8_put(e->name, p, FAT_NAME_MAX, '.');
                for (int i = 8; i < 11 && r[i] != ' '; i++) {
                    uint8_t c = r[i];
                    if (lower_ext) c = tolower(c);
                    p = utf8_put(e->name, p, FAT_NAME_MAX, c < 0x80 ? c : '_');
                }
            }
        }
        e->name[p] = 0;
        e->attr = r[11];
        e->cluster = r[26] | (r[27] << 8);
        e->size = r[28] | (r[29] << 8) | (r[30] << 16) | ((uint32_t)r[31] << 24);
        e->wtime = r[22] | (r[23] << 8);
        e->wdate = r[24] | (r[25] << 8);
        if (p == 0) { lfn_ok = false; continue; }
        return 1;
    }
}

static bool name_eq(const char *a, const char *b, size_t blen) {
    size_t i = 0;
    for (; i < blen && a[i]; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    }
    return i == blen && a[i] == 0;
}

bool fat_find(const char *path, fat_entry_t *out) {
    if (!fs.mounted) return false;
    // la raiz como directorio
    memset(out, 0, sizeof(*out));
    out->attr = FAT_ATTR_DIR;
    out->cluster = 0;

    const char *p = path;
    while (*p == '/') p++;
    while (*p) {
        const char *end = strchr(p, '/');
        size_t len = end ? (size_t)(end - p) : strlen(p);
        if (len == 0) { p++; continue; }
        if (!(out->attr & FAT_ATTR_DIR)) return false;
        fat_dir_t d;
        fat_dir_open(&d, out->cluster);
        bool found = false;
        int r;
        while ((r = fat_dir_next(&d, out)) == 1) {
            if (name_eq(out->name, p, len)) { found = true; break; }
        }
        if (!found) return false;
        if ((out->attr & FAT_ATTR_DIR) && out->cluster != 0 && !fat_valid_cluster(out->cluster)) return false;
        p += len;
        while (*p == '/') p++;
    }
    return true;
}
