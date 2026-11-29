// Callbacks TinyUSB MSC: la flash de datos aparece en Windows como unidad USB.
#include <string.h>
#include "pico/stdlib.h"
#include "tusb.h"

#include "novahost.h"
#include "log.h"

static bool ejected;
static bool usb_mounted;
static uint32_t media_change_until_ms;
static bool pending_unit_attention;

static inline uint32_t now_ms(void) { return to_ms_since_boot(get_absolute_time()); }

bool usb_msc_mounted(void) { return usb_mounted && !ejected && disk_available(); }

void tud_mount_cb(void) {
    usb_mounted = true;
    ejected = false;
    LOG("USB: conectado a un PC (unidad + puerto serie)");
}

void tud_umount_cb(void) {
    usb_mounted = false;
    disk_sync();
    LOG("USB: desconectado");
}

void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    disk_sync();
}

void tud_resume_cb(void) {
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8], uint8_t product_id[16], uint8_t product_rev[4]) {
    (void)lun;
    const char vid[] = "NovaHost";
    const char pid[] = "KaiHEN Storage";
    const char rev[] = "0.32";
    memset(vendor_id, ' ', 8);
    memset(product_id, ' ', 16);
    memset(product_rev, ' ', 4);
    memcpy(vendor_id, vid, strlen(vid));
    memcpy(product_id, pid, strlen(pid));
    memcpy(product_rev, rev, strlen(rev));
}

bool tud_msc_test_unit_ready_cb(uint8_t lun) {
    (void)lun;
    if (disk_take_media_changed()) {
        // Tras formatear: simular "medio retirado" un momento para que
        // Windows descarte su cache y vuelva a leer la unidad.
        media_change_until_ms = now_ms() + 1500;
        pending_unit_attention = true;
    }
    if (!disk_available() || ejected || (int32_t)(media_change_until_ms - now_ms()) > 0) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
        return false;
    }
    if (pending_unit_attention) {
        pending_unit_attention = false;
        tud_msc_set_sense(lun, SCSI_SENSE_UNIT_ATTENTION, 0x28, 0x00);
        return false;
    }
    return true;
}

void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count, uint16_t *block_size) {
    (void)lun;
    *block_count = DISK_SECTOR_COUNT;
    *block_size = DISK_SECTOR_SIZE;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition, bool start, bool load_eject) {
    (void)lun; (void)power_condition;
    if (load_eject) {
        disk_sync();
        if (start) {
            ejected = false;
        } else {
            ejected = true;
            LOG("USB: unidad expulsada por el PC (datos grabados en flash)");
        }
    }
    return true;
}

bool tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit_removal, uint8_t control) {
    (void)lun; (void)prohibit_removal; (void)control;
    return true;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize) {
    (void)lun;
    if (!disk_available() || lba >= DISK_SECTOR_COUNT) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);
        return -1;
    }
    disk_read_bytes(lba * DISK_SECTOR_SIZE + offset, buffer, bufsize);
    return (int32_t)bufsize;
}

bool tud_msc_is_writable_cb(uint8_t lun) {
    (void)lun;
    return disk_available();
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buffer, uint32_t bufsize) {
    (void)lun;
    if (!disk_available() || ejected || lba >= DISK_SECTOR_COUNT) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);
        return -1;
    }
    if (!disk_busy()) {
        LOG("USB: Windows empieza a escribir (sector %lu); HTTP en pausa", (unsigned long)lba);
    }
    disk_write_bytes(lba * DISK_SECTOR_SIZE + offset, buffer, bufsize);
    novahost_activity();
    return (int32_t)bufsize;
}

void tud_msc_write10_complete_cb(uint8_t lun) {
    (void)lun;
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16], void *buffer, uint16_t bufsize) {
    (void)buffer; (void)bufsize;
    switch (scsi_cmd[0]) {
        case 0x35:  // SYNCHRONIZE CACHE (10)
        case 0x91:  // SYNCHRONIZE CACHE (16)
            disk_sync();
            return 0;
        default:
            tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
            return -1;
    }
}
