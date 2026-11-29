// Dispositivo de bloques de 2 MB sobre la flash interna, con cache de un
// bloque de borrado (4 KB) para leer-modificar-escribir.
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"

#include "novahost.h"
#include "log.h"

#define BLOCK_SIZE      FLASH_SECTOR_SIZE   // 4096
#define BLOCK_COUNT     (DISK_SIZE_BYTES / BLOCK_SIZE)

#ifndef NOVAHOST_HOST_TEST
extern char __flash_binary_end;
#define FIRMWARE_END_ADDR ((uint32_t)(uintptr_t)&__flash_binary_end)
#else
#define FIRMWARE_END_ADDR ((uint32_t)XIP_BASE + 800u * 1024u)
#endif

static uint8_t cache[BLOCK_SIZE] __attribute__((aligned(4)));
static int32_t cache_block = -1;
static bool cache_dirty;
static uint32_t last_write_ms;
static bool any_write;
static uint32_t write_gen;
static uint32_t flash_writes;
static bool disk_ok;
static bool media_changed;

static inline const uint8_t *flash_ptr(uint32_t off) {
    return (const uint8_t *)(XIP_BASE + DISK_FLASH_OFFSET + off);
}

static inline uint32_t now_ms(void) {
    return to_ms_since_boot(get_absolute_time());
}

typedef struct {
    uint32_t flash_offset;
    const uint8_t *data;
} prog_args_t;

static void __not_in_flash_func(do_erase_program)(void *param) {
    const prog_args_t *a = (const prog_args_t *)param;
    flash_range_erase(a->flash_offset, BLOCK_SIZE);
    flash_range_program(a->flash_offset, a->data, BLOCK_SIZE);
}

static void flush_cache(void) {
    if (cache_block < 0 || !cache_dirty) return;
    uint32_t off = (uint32_t)cache_block * BLOCK_SIZE;
    if (memcmp(cache, flash_ptr(off), BLOCK_SIZE) != 0) {
        // Un solo nucleo en uso: basta con desactivar interrupciones mientras
        // la flash no esta disponible para ejecutar codigo (XIP).
        prog_args_t a = { .flash_offset = DISK_FLASH_OFFSET + off, .data = cache };
        uint32_t irq = save_and_disable_interrupts();
        do_erase_program(&a);
        restore_interrupts(irq);
        flash_writes++;
        if (memcmp(cache, flash_ptr(off), BLOCK_SIZE) != 0) {
            LOG("ERROR flash: verificacion fallida en bloque %ld", (long)cache_block);
        }
    }
    cache_dirty = false;
}

static void load_block(uint32_t block) {
    if ((int32_t)block == cache_block) return;
    flush_cache();
    memcpy(cache, flash_ptr(block * BLOCK_SIZE), BLOCK_SIZE);
    cache_block = (int32_t)block;
    cache_dirty = false;
}

void disk_read_bytes(uint32_t offset, void *dst, uint32_t len) {
    uint8_t *d = (uint8_t *)dst;
    if (offset >= DISK_SIZE_BYTES) { memset(d, 0, len); return; }
    if (len > DISK_SIZE_BYTES - offset) {
        memset(d + (DISK_SIZE_BYTES - offset), 0, len - (DISK_SIZE_BYTES - offset));
        len = DISK_SIZE_BYTES - offset;
    }
    while (len) {
        uint32_t block = offset / BLOCK_SIZE;
        uint32_t in = offset % BLOCK_SIZE;
        uint32_t n = BLOCK_SIZE - in;
        if (n > len) n = len;
        if ((int32_t)block == cache_block) memcpy(d, cache + in, n);
        else memcpy(d, flash_ptr(offset), n);
        d += n; offset += n; len -= n;
    }
}

static void write_raw(uint32_t offset, const void *src, uint32_t len) {
    const uint8_t *s = (const uint8_t *)src;
    if (offset >= DISK_SIZE_BYTES) return;
    if (len > DISK_SIZE_BYTES - offset) len = DISK_SIZE_BYTES - offset;
    while (len) {
        uint32_t block = offset / BLOCK_SIZE;
        uint32_t in = offset % BLOCK_SIZE;
        uint32_t n = BLOCK_SIZE - in;
        if (n > len) n = len;
        if ((int32_t)block != cache_block) {
            if (in == 0 && n == BLOCK_SIZE) {
                // bloque completo: no hace falta leerlo antes
                flush_cache();
                cache_block = (int32_t)block;
            } else {
                load_block(block);
            }
        }
        memcpy(cache + in, s, n);
        cache_dirty = true;
        s += n; offset += n; len -= n;
    }
}

void disk_write_bytes(uint32_t offset, const void *src, uint32_t len) {
    if (!disk_ok) return;
    write_raw(offset, src, len);
    write_gen++;
    last_write_ms = now_ms();
    any_write = true;
}

void disk_sync(void) {
    flush_cache();
}

void disk_task(void) {
    if (cache_dirty && (now_ms() - last_write_ms) >= FLUSH_IDLE_MS) {
        flush_cache();
    }
}

bool disk_busy(void) {
    if (cache_dirty) return true;
    return any_write && (now_ms() - last_write_ms) < WRITE_QUIET_MS;
}

uint32_t disk_write_generation(void) { return write_gen; }
uint32_t disk_flash_writes(void) { return flash_writes; }
bool disk_available(void) { return disk_ok; }

bool disk_take_media_changed(void) {
    bool c = media_changed;
    media_changed = false;
    return c;
}

// ---------------- Formateo FAT12 ----------------
// 4096 sectores de 512 B, 2 sectores por cluster (1 KB):
//   0..3   reservados (sector de arranque)
//   4..9   FAT 1      10..15  FAT 2
//   16..47 raiz (512 entradas)
//   48..   datos (alineado a 4 KB), 2024 clusters -> FAT12
#define F_RESERVED   4u
#define F_NFATS      2u
#define F_FATSZ      6u
#define F_ROOTENT    512u
#define F_SPC        2u
#define F_ROOT_LBA   (F_RESERVED + F_NFATS * F_FATSZ)
#define F_DATA_LBA   (F_ROOT_LBA + (F_ROOTENT * 32u) / 512u)

#define FAT_DATE_2026_01_01  (((2026 - 1980) << 9) | (1 << 5) | 1)

static void put16(uint8_t *p, uint16_t v) { p[0] = v & 0xff; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v & 0xffff); put16(p + 2, v >> 16); }

static void make_dirent(uint8_t *e, const char name11[11], uint8_t attr, uint8_t ntres, uint16_t cluster) {
    memset(e, 0, 32);
    memcpy(e, name11, 11);
    e[11] = attr;
    e[12] = ntres;
    put16(e + 14, 0);                      // hora de creacion
    put16(e + 16, FAT_DATE_2026_01_01);    // fecha de creacion
    put16(e + 18, FAT_DATE_2026_01_01);    // ultimo acceso
    put16(e + 22, 0);                      // hora de modificacion
    put16(e + 24, FAT_DATE_2026_01_01);    // fecha de modificacion
    put16(e + 26, cluster);
}

static void format_fat12(void) {
    uint8_t s[512];

    // Limpiar toda la zona de metadatos y el primer cluster
    memset(s, 0, sizeof(s));
    for (uint32_t lba = 0; lba < F_DATA_LBA + F_SPC; lba++) {
        write_raw(lba * 512u, s, 512);
    }

    // Sector de arranque
    memset(s, 0, sizeof(s));
    s[0] = 0xEB; s[1] = 0x3C; s[2] = 0x90;
    memcpy(s + 3, "MSDOS5.0", 8);
    put16(s + 11, 512);              // bytes por sector
    s[13] = F_SPC;                   // sectores por cluster
    put16(s + 14, F_RESERVED);
    s[16] = F_NFATS;
    put16(s + 17, F_ROOTENT);
    put16(s + 19, DISK_SECTOR_COUNT);
    s[21] = 0xF8;                    // disco fijo
    put16(s + 22, F_FATSZ);
    put16(s + 24, 32);               // sectores por pista (no usado)
    put16(s + 26, 2);                // cabezas (no usado)
    put32(s + 28, 0);                // sectores ocultos
    put32(s + 32, 0);
    s[36] = 0x80;                    // unidad
    s[38] = 0x29;                    // firma extendida
    put32(s + 39, 0x4E480003);       // numero de serie del volumen
    memcpy(s + 43, DISK_LABEL, 11);
    memcpy(s + 54, "FAT12   ", 8);
    s[510] = 0x55; s[511] = 0xAA;
    write_raw(0, s, 512);

    // FATs: entradas 0 y 1 reservadas, cluster 2 (= /kaihen) fin de cadena
    memset(s, 0, sizeof(s));
    s[0] = 0xF8; s[1] = 0xFF; s[2] = 0xFF;
    s[3] = 0xFF; s[4] = 0x0F; s[5] = 0x00;
    for (uint32_t f = 0; f < F_NFATS; f++) {
        write_raw((F_RESERVED + f * F_FATSZ) * 512u, s, 512);
    }

    // Raiz: etiqueta del volumen + carpeta kaihen (0x08 = nombre en minusculas)
    memset(s, 0, sizeof(s));
    make_dirent(s, DISK_LABEL, 0x08, 0, 0);
    make_dirent(s + 32, "KAIHEN     ", FAT_ATTR_DIR, 0x08, 2);
    write_raw(F_ROOT_LBA * 512u, s, 512);

    // Contenido de /kaihen: "." y ".."
    memset(s, 0, sizeof(s));
    make_dirent(s, ".          ", FAT_ATTR_DIR, 0, 2);
    make_dirent(s + 32, "..         ", FAT_ATTR_DIR, 0, 0);
    write_raw(F_DATA_LBA * 512u, s, 512);

    flush_cache();
}

void disk_format_now(void) {
    if (!disk_ok) {
        LOG("ERROR: zona de datos no disponible, no se puede formatear");
        return;
    }
    flush_cache();
    format_fat12();
    write_gen++;
    last_write_ms = now_ms();
    any_write = true;
    media_changed = true;
    if (fat_mount()) LOG("unidad formateada: FAT12, 2 MB, carpeta /" SHARE_DIR " creada");
    else LOG("ERROR: el formateo no produjo un sistema de archivos valido");
}

bool disk_init(void) {
    uint32_t fw_end = FIRMWARE_END_ADDR - (uint32_t)XIP_BASE;
    LOG("firmware: %lu KB; zona de datos: 0x%06lx-0x%06lx (%u KB)",
        (unsigned long)(fw_end / 1024), (unsigned long)DISK_FLASH_OFFSET,
        (unsigned long)(DISK_FLASH_OFFSET + DISK_SIZE_BYTES), DISK_SIZE_BYTES / 1024);
    if (fw_end > DISK_FLASH_OFFSET) {
        LOG("ERROR FATAL: el firmware invade la zona de datos; almacenamiento desactivado");
        disk_ok = false;
        return false;
    }
    disk_ok = true;

    const uint8_t *s0 = flash_ptr(0);
    if (s0[510] != 0x55 || s0[511] != 0xAA) {
        LOG("zona de datos sin formato (primer arranque): formateando...");
        format_fat12();
        LOG("formato FAT12 creado con la carpeta /" SHARE_DIR);
    }
    if (!fat_mount()) {
        LOG("AVISO: la unidad no contiene FAT12/FAT16 legible.");
        LOG("       Formateala desde Windows (FAT) o escribe 'format SI' en la consola.");
        return true;
    }
    return true;
}
