/* TinyUSB MSC backend, on one of two media: the SD card (the isolated USB SD boot, no mounted
 * filesystem on the device) or a RAM buffer an app owns (the MSCD interface).
 * All callbacks run from the single USB polling task. Writes are synchronous (the card through
 * diskio_sdmmc: its 4-bit -> 1-bit recovery; RAM by memcpy); the only buffer is a DMA-capable
 * bounce buffer for the card, never a write-back cache. */
#include "lx_msc.h"
#include "esp_heap_caps.h"
#include "tusb.h"
#include <string.h>
#include <stdint.h>
#include <limits.h>

#ifndef SCSI_SENSE_DATA_PROTECT
#define SCSI_SENSE_DATA_PROTECT 7
#endif

#define SECTOR 512u
#define BLOCKS 8u
static sdmmc_card_t *s_card;
static uint8_t *s_ram;                  /* the app's volume, when the medium is RAM */
static uint32_t s_sectors;
static bool s_read_only;
static char s_vendor[8], s_product[16];
static uint8_t *s_buf;
static bool s_ejected, s_failed, s_write_pending, s_dirty;
static uint32_t s_write_generation; /* all access is on the USB polling task */

/* The host event log (MSCD v2): what the host actually sent, in order, so an app can tell
 * a clean eject from a mere dismount or a pulled cable -- hosts differ in which SCSI they
 * send for "eject", and the state bits alone cannot say. Kept across prepare/release (a
 * mount/eject/remount bench reads the whole story); seq never resets while the launcher
 * runs. Written on the USB polling task, read from the app's: whole-word copies only. */
#define EVENTS 16
static papp_mscd_event_t s_events[EVENTS];
static uint32_t s_event_total;

static void note_event(uint8_t kind, uint8_t a, uint8_t b, uint8_t c)
{
    papp_mscd_event_t *e = &s_events[s_event_total % EVENTS];
    e->a = a; e->b = b; e->c = c; e->kind = kind;
    e->seq = ++s_event_total;            /* seq last: a reader that sees it sees the rest */
}

void lx_msc_host_event(uint8_t kind) { note_event(kind, 0, 0, 0); }

uint32_t lx_msc_events(papp_mscd_event_t *out, uint32_t max)
{
    uint32_t total = s_event_total;
    if (!out || !max) return total;
    uint32_t n = total < max ? total : max;
    if (n > EVENTS) n = EVENTS;
    for (uint32_t i = 0; i < n; i++) out[i] = s_events[(total - n + i) % EVENTS];
    return total;
}

static void reset_state(void)
{
    s_ejected = s_failed = s_write_pending = s_dirty = false;
    s_write_generation = 0;
}

static void set_inquiry(const char *vendor, const char *product)
{
    memset(s_vendor, ' ', sizeof s_vendor);
    memset(s_product, ' ', sizeof s_product);
    for (size_t i = 0; vendor && vendor[i] && i < sizeof s_vendor; i++) s_vendor[i] = vendor[i];
    for (size_t i = 0; product && product[i] && i < sizeof s_product; i++) s_product[i] = product[i];
}

esp_err_t lx_msc_prepare(sdmmc_card_t *card)
{
    if (!card || card->csd.sector_size != SECTOR || !card->csd.capacity ||
        (uint64_t)card->csd.capacity > UINT32_MAX) return ESP_ERR_NOT_SUPPORTED;
    s_buf = heap_caps_aligned_alloc(128, SECTOR * BLOCKS, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!s_buf) return ESP_ERR_NO_MEM;
    s_card = card;
    s_ram = NULL;
    s_sectors = (uint32_t)card->csd.capacity;
    s_read_only = false;
    set_inquiry("P4", "SD Card");
    reset_state();
    return ESP_OK;
}

esp_err_t lx_msc_prepare_ram(void *volume, uint32_t size, bool read_only,
                             const char *vendor, const char *product)
{
    if (!volume || size < SECTOR || size % SECTOR) return ESP_ERR_INVALID_ARG;
    s_card = NULL;
    s_ram = volume;
    s_sectors = size / SECTOR;
    s_read_only = read_only;
    set_inquiry(vendor ? vendor : "P4", product ? product : "RAM Disk");
    reset_state();
    return ESP_OK;
}

void lx_msc_release(void)
{
    heap_caps_free(s_buf);
    s_buf = NULL;
    s_card = NULL;
    s_ram = NULL;
    s_sectors = 0;
}

bool lx_msc_ejected(void) { return s_ejected; }
bool lx_msc_dirty(void) { return s_dirty; }
void lx_msc_clear_dirty(void) { s_dirty = false; }
uint32_t lx_msc_generation(void) { return s_write_generation; }

/* Observe complete WRITE10 commands, not just individual medium writes. Even
 * if a whole command fits in one USB poll, the generation records activity. */
bool lx_msc_activity(uint32_t *generation, bool *failed)
{
    *generation = s_write_generation;
    *failed = s_failed;
    return s_write_pending;
}

void lx_msc_host_disconnected(void)
{
    /* A lost/reset transport can abandon a command without its completion
     * callback. No medium write is executing here (all transfers are synchronous).
     * This is NOT a successful host eject or a guarantee of data integrity. */
    if (s_write_pending) {
        s_write_pending = false;
        ++s_write_generation;
    }
    /* Once per disappearance: the SD boot polls this while unmounted, and a log flooded
     * with GONE would push the events that matter out of the ring. */
    if (s_event_total && s_events[(s_event_total - 1) % EVENTS].kind != PAPP_MSCD_EV_GONE)
        note_event(PAPP_MSCD_EV_GONE, 0, 0, 0);
}

static bool present(void) { return s_card || s_ram; }

static bool ready(uint8_t lun)
{
    if (lun) return false;
    if (!present() || s_ejected || s_failed) {
        tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3a, 0);
        return false;
    }
    return true;
}

void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor[8], uint8_t product[16], uint8_t rev[4])
{
    (void)lun;
    memcpy(vendor, s_vendor, 8);
    memcpy(product, s_product, 16);
    memcpy(rev, "1.0 ", 4);
}

bool tud_msc_test_unit_ready_cb(uint8_t lun) { return ready(lun); }
bool tud_msc_is_writable_cb(uint8_t lun) { return ready(lun) && !s_read_only; }

void tud_msc_capacity_cb(uint8_t lun, uint32_t *count, uint16_t *size)
{
    *count = ready(lun) ? s_sectors : 0;
    *size = SECTOR;
}

bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power, bool start, bool eject)
{
    if (lun) return false;
    note_event(PAPP_MSCD_EV_START_STOP, power, start, eject);
    /* An app's RAM volume: any stop of the unit ends the presentation, load/eject bit or not
     * (hosts differ in what "eject" sends). The SD card: only a stop with the eject bit. A host
     * may stop a disk just to spin it down (idle, sleep) and use it again afterwards, and an
     * eject restarts the board into the launcher, which mounts the card itself. */
    if (!start && (eject || s_ram)) s_ejected = true;
    /* Don't allow a host to reload an ejected medium; presenting again is the app's
     * stop()+start(), never the host's. */
    return !start || ready(lun);
}

bool tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit, uint8_t control)
{
    (void)control;
    if (lun) return false;
    /* Recorded, not acted on: allowing removal precedes an eject but also a plain dismount,
     * and the medium stays ready until a START STOP actually stops the unit. */
    note_event(PAPP_MSCD_EV_PREVENT_ALLOW, prohibit, 0, 0);
    return true;
}

static int32_t transfer(uint8_t lun, uint32_t lba, uint32_t offset,
                        void *buffer, uint32_t size, bool write)
{
    if (!ready(lun)) return -1;
    if (write && s_read_only) {
        tud_msc_set_sense(lun, SCSI_SENSE_DATA_PROTECT, 0x27, 0);
        return -1;
    }
    uint64_t pos = (uint64_t)lba * SECTOR + offset;
    uint64_t end = (uint64_t)s_sectors * SECTOR;
    if (size > INT32_MAX || pos > end || size > end - pos) {
        tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0);
        return -1;
    }
    if (s_ram) {
        if (write) {
            memcpy(s_ram + pos, buffer, size);
            s_dirty = true;
        } else {
            memcpy(buffer, s_ram + pos, size);
        }
        return size;
    }
    uint8_t *p = buffer;
    uint32_t left = size;
    while (left) {
        size_t sector = pos / SECTOR;
        size_t skip = pos % SECTOR;
        size_t n = left < SECTOR - skip ? left : SECTOR - skip;
        size_t blocks = 1;
        if (!skip && left >= SECTOR) {
            blocks = left / SECTOR;
            if (blocks > BLOCKS) blocks = BLOCKS;
            n = blocks * SECTOR;
        }
        esp_err_t err = ESP_OK;
        if (!write || skip || n != blocks * SECTOR)
            err = ff_sdmmc_card_read(s_card, s_buf, sector, blocks);
        if (err == ESP_OK && write) {
            memcpy(s_buf + skip, p, n);
            err = ff_sdmmc_card_write(s_card, s_buf, sector, blocks);
        } else if (err == ESP_OK) {
            memcpy(p, s_buf + skip, n);
        }
        if (err != ESP_OK) {
            s_failed = true; /* card removed or failed: never reuse stale geometry */
            tud_msc_set_sense(lun, SCSI_SENSE_MEDIUM_ERROR, write ? 0x0c : 0x11, 0);
            return -1;
        }
        pos += n;
        p += n;
        left -= n;
    }
    if (write) s_dirty = true;
    return size;
}

int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset, void *buf, uint32_t size)
{
    return transfer(lun, lba, offset, buf, size, false);
}

int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba, uint32_t offset, uint8_t *buf, uint32_t size)
{
    if (!lun && present() && !s_ejected && !s_failed && !s_read_only) {
        s_write_pending = true;
        ++s_write_generation;
    }
    return transfer(lun, lba, offset, buf, size, true);
}

void tud_msc_write10_complete_cb(uint8_t lun)
{
    /* TinyUSB calls this once the WRITE10 command/status phase completes.
     * Do not clear the flag between the individual data callbacks. */
    if (!lun && s_write_pending) {
        s_write_pending = false;
        ++s_write_generation;
    }
}

int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const cmd[16], void *buf, uint16_t size)
{
    (void)buf; (void)size;
    /* SYNCHRONIZE CACHE(10)/(16): there is no deferred write cache. Recorded: it is the
     * sign of a host flushing before a dismount or eject. */
    if (cmd[0] == 0x35 || cmd[0] == 0x91) {
        if (!lun) note_event(PAPP_MSCD_EV_SYNC_CACHE, 0, 0, 0);
        return ready(lun) ? 0 : -1;
    }
    tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
    return -1;
}
