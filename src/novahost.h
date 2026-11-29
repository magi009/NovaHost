#ifndef NOVAHOST_H
#define NOVAHOST_H

#include <stdint.h>
#include <stdbool.h>
#include "config.h"

// ---------------- flash_disk.c: dispositivo de bloques en flash ----------------
// Unico punto de acceso a la flash de datos. Todo el firmware corre en un solo
// hilo (bucle principal), por lo que USB y HTTP nunca acceden a la vez.
bool disk_init(void);                  // comprueba y, si hace falta, formatea
bool disk_available(void);             // false si el firmware invade la zona de datos
void disk_read_bytes(uint32_t offset, void *dst, uint32_t len);
void disk_write_bytes(uint32_t offset, const void *src, uint32_t len);
void disk_sync(void);                  // graba la cache pendiente en flash
void disk_task(void);                  // graba la cache tras un tiempo sin escrituras
bool disk_busy(void);                  // true durante/justo despues de escrituras USB
uint32_t disk_write_generation(void);  // cambia con cada escritura USB
uint32_t disk_flash_writes(void);      // numero de bloques de 4 KB grabados
void disk_format_now(void);            // formatea (FAT12) y crea /kaihen
bool disk_take_media_changed(void);    // para avisar al host tras un formateo

// ---------------- fat_ro.c: lector FAT12/16 de solo lectura ----------------
#define FAT_NAME_MAX 768   // nombre largo UTF-8 (255 caracteres UCS-2)

typedef struct {
    char name[FAT_NAME_MAX];
    uint8_t attr;
    uint32_t cluster;
    uint32_t size;
    uint16_t wdate;
    uint16_t wtime;
} fat_entry_t;

typedef struct {
    uint32_t cluster;   // 0 = directorio raiz
    uint32_t index;     // entrada dentro del cluster o de la raiz
    uint32_t guard;
} fat_dir_t;

#define FAT_ATTR_DIR 0x10

bool fat_mount(void);
bool fat_mounted(void);
const char *fat_type_name(void);
uint32_t fat_cluster_bytes(void);
uint32_t fat_total_bytes(void);
uint32_t fat_free_bytes(void);
void fat_dir_open(fat_dir_t *d, uint32_t cluster);
int  fat_dir_next(fat_dir_t *d, fat_entry_t *e);   // 1 = entrada, 0 = fin, -1 = error
bool fat_find(const char *path, fat_entry_t *out); // ruta relativa a la raiz, separada por '/'
uint32_t fat_next_cluster(uint32_t cluster);       // 0xFFFFFFFF = fin o error
uint32_t fat_cluster_offset(uint32_t cluster);     // desplazamiento en bytes dentro del disco
bool fat_valid_cluster(uint32_t cluster);

// ---------------- usb_msc.c ----------------
bool usb_msc_mounted(void);   // Windows tiene la unidad montada

// ---------------- http_server.c ----------------
bool http_server_init(void);
uint32_t http_active_connections(void);
uint32_t http_total_requests(void);
bool http_reboot_due(void);

// ---------------- uploader.c (cliente de envio) ----------------
void uploader_start(void);
void uploader_cancel(void);
bool uploader_busy(void);
void uploader_task(void);
void uploader_set_target(const char *ip, uint16_t port);
void uploader_print_target(void);
void uploader_set_mode(bool raw);
bool uploader_mode_raw(void);
const char *uploader_state_str(void);
void uploader_progress(int *idx, int *count, uint64_t *sent, uint64_t *total);
const char *uploader_last_error(void);
int uploader_ok_count(void);
int uploader_fail_count(void);

// ---------------- bootsel.c ----------------
void bootsel_task(void);

// ---------------- main.c ----------------
void novahost_print_status(void);
void novahost_print_listing(void);
int  novahost_wifi_clients(void);
void novahost_activity(void);
const char *novahost_wifi_status(void);   // texto del estado wifi (AP/STA/IP)
uint32_t novahost_ip(void);               // IP actual del Pico (host order)
bool novahost_wifi_up(void);
uint32_t netdiag_last_client_ip(void);   // ultima IP de cliente vista (net_diag)

#endif
