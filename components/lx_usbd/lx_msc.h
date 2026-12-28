#pragma once
#include "esp_err.h"
#include "sdmmc_cmd.h"
#include <stdbool.h>
#include <stdint.h>
#include "papp_abi.h"  /* papp_mscd_event_t: the host event log the MSCD interface exposes */
/* The TinyUSB MSC backend's medium: the SD card (the isolated USB SD boot) or a RAM
 * buffer an app owns (MSCD). One at a time; prepare replaces nothing, release first. */
esp_err_t lx_msc_prepare(sdmmc_card_t *card);
/* volume stays the caller's and must outlive the presentation (until lx_msc_release).
 * size is a multiple of 512. vendor/product name the SCSI inquiry (8 / 16 chars, padded);
 * NULL keeps "P4" / "RAM Disk". */
esp_err_t lx_msc_prepare_ram(void *volume, uint32_t size, bool read_only,
                             const char *vendor, const char *product);
void lx_msc_release(void);
bool lx_msc_ejected(void);
bool lx_msc_dirty(void);
void lx_msc_clear_dirty(void);
uint32_t lx_msc_generation(void);
bool lx_msc_activity(uint32_t *generation, bool *failed);
void lx_msc_host_disconnected(void);
/* Host lifecycle seen by the USB layer (mount/suspend/resume), for the event log. */
void lx_msc_host_event(uint8_t kind);
uint32_t lx_msc_events(papp_mscd_event_t *out, uint32_t max);

/* components/fatfs/diskio/diskio_sdmmc.c: the card's sectors with the launcher's recovery */
esp_err_t ff_sdmmc_card_read(sdmmc_card_t *card, void *buf, size_t sector, size_t count);
esp_err_t ff_sdmmc_card_write(sdmmc_card_t *card, const void *buf, size_t sector, size_t count);
