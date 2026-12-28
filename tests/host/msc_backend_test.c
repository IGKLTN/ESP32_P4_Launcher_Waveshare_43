#include "lx_msc.h"
#include "tusb.h"
#include <assert.h>
#include <string.h>
#include <stdio.h>
static uint8_t media[16 * 512];
static bool fail;
static int sense;
esp_err_t ff_sdmmc_card_read(sdmmc_card_t *c, void *b, size_t l, size_t n)
{ (void)c; assert(l+n<=16); assert((uintptr_t)b%128==0); if(fail)return ESP_FAIL; memcpy(b,media+l*512,n*512); return ESP_OK; }
esp_err_t ff_sdmmc_card_write(sdmmc_card_t *c,const void *b,size_t l,size_t n)
{ (void)c; assert(l+n<=16); assert((uintptr_t)b%128==0); if(fail)return ESP_FAIL; memcpy(media+l*512,b,n*512); return ESP_OK; }
void tud_msc_set_sense(uint8_t lun,uint8_t key,uint8_t asc,uint8_t ascq)
{ (void)lun; (void)asc; (void)ascq; sense=key; }
int main(void)
{
    sdmmc_card_t card = {.csd={16,512}};
    memset(media,0xa5,sizeof media);
    assert(lx_msc_prepare(&card)==ESP_OK);
    uint32_t seq=0, next=0;
    bool failed;
    assert(!lx_msc_activity(&seq,&failed) && seq==0 && !failed);
    uint8_t src[4096+23], dst[sizeof src];
    for(size_t i=0;i<sizeof src;++i)src[i]=(uint8_t)(i*13);
    /* One WRITE10 split into callbacks. It stays pending until CSW completion. */
    assert(tud_msc_write10_cb(0,1,503,src,512)==512);
    assert(lx_msc_activity(&seq,&failed) && seq!=0 && !failed);
    assert(tud_msc_write10_cb(0,2,503,src+512,sizeof src-512)==sizeof src-512);
    assert(lx_msc_activity(&next,&failed) && next!=seq && !failed);
    seq=next;
    tud_msc_write10_complete_cb(1); /* other LUN cannot clear it */
    assert(lx_msc_activity(&next,&failed) && next==seq);
    tud_msc_write10_complete_cb(0);
    assert(!lx_msc_activity(&next,&failed) && next!=seq && !failed);
    seq=next;
    assert(tud_msc_read10_cb(0,1,503,dst,sizeof dst)==sizeof dst);
    assert(!memcmp(src,dst,sizeof src));
    assert(media[1014]==0xa5 && media[1015+sizeof src]==0xa5);
    assert(tud_msc_write10_cb(0,15,511,src,2)==-1 && sense==SCSI_SENSE_ILLEGAL_REQUEST);
    tud_msc_write10_complete_cb(0);
    assert(tud_msc_read10_cb(0,UINT32_MAX,0,dst,1)==-1);
    uint8_t sync[16]={0x35}; assert(tud_msc_scsi_cb(0,sync,NULL,0)==0);
    /* Lost/reset transport while writing: cancel pending, never claim eject. */
    assert(tud_msc_write10_cb(0,12,0,src,512)==512);
    assert(lx_msc_activity(&seq,&failed));
    lx_msc_host_disconnected();
    assert(!lx_msc_activity(&next,&failed) && next!=seq && !lx_msc_ejected());
    seq=next;
    lx_msc_host_disconnected();
    assert(!lx_msc_activity(&next,&failed) && next==seq);
    /* The card: a stop without the eject bit (spin-down, sleep) is no eject. */
    assert(tud_msc_start_stop_cb(0,0,false,false));
    assert(!lx_msc_ejected()&&tud_msc_test_unit_ready_cb(0));
    assert(tud_msc_start_stop_cb(0,0,false,true));
    assert(lx_msc_ejected()&&!tud_msc_test_unit_ready_cb(0));
    assert(tud_msc_write10_cb(0,0,0,src,512)==-1);
    lx_msc_release();
    assert(lx_msc_prepare(&card)==ESP_OK);
    fail=true;
    assert(tud_msc_read10_cb(0,0,0,dst,512)==-1&&sense==SCSI_SENSE_MEDIUM_ERROR);
    fail=false; assert(!tud_msc_test_unit_ready_cb(0));
    assert(!lx_msc_activity(&seq,&failed) && failed);
    lx_msc_release();
    assert(lx_msc_prepare(&card)==ESP_OK);
    fail=true;
    assert(tud_msc_write10_cb(0,0,0,src,512)==-1);
    assert(lx_msc_activity(&seq,&failed) && failed);
    tud_msc_write10_complete_cb(0);
    assert(!lx_msc_activity(&next,&failed) && failed && next!=seq);
    lx_msc_release();
    /* The RAM medium (MSCD): the app's buffer is the volume, writes mark it dirty. */
    static uint8_t ram[64 * 512];
    memset(ram, 0, sizeof ram);
    assert(lx_msc_prepare_ram(NULL, sizeof ram, false, NULL, NULL) == ESP_ERR_INVALID_ARG);
    assert(lx_msc_prepare_ram(ram, 1000, false, NULL, NULL) == ESP_ERR_INVALID_ARG);
    assert(lx_msc_prepare_ram(ram, sizeof ram, false, "Vendor", "RAM Disk") == ESP_OK);
    uint8_t vendor[8], product[16], rev[4];
    tud_msc_inquiry_cb(0, vendor, product, rev);
    assert(!memcmp(vendor, "Vendor  ", 8) && !memcmp(product, "RAM Disk        ", 16));
    uint32_t count; uint16_t block;
    tud_msc_capacity_cb(0, &count, &block);
    assert(count == 64 && block == 512 && tud_msc_is_writable_cb(0));
    assert(!lx_msc_dirty() && lx_msc_generation() == 0);
    assert(tud_msc_write10_cb(0, 3, 100, src, 1000) == 1000);
    assert(lx_msc_dirty() && lx_msc_generation() != 0);
    assert(!memcmp(ram + 3 * 512 + 100, src, 1000));
    tud_msc_write10_complete_cb(0);
    lx_msc_clear_dirty();
    assert(!lx_msc_dirty());
    memset(dst, 0, sizeof dst);
    assert(tud_msc_read10_cb(0, 3, 100, dst, 1000) == 1000 && !memcmp(dst, src, 1000));
    assert(tud_msc_write10_cb(0, 63, 511, src, 2) == -1 && sense == SCSI_SENSE_ILLEGAL_REQUEST);
    tud_msc_write10_complete_cb(0);
    /* Eject semantics: allowing removal and flushing the cache do not eject; any
     * START STOP with start=0 does, load/eject bit or not. */
    uint8_t sync_cmd[16] = {0x35};
    assert(tud_msc_prevent_allow_medium_removal_cb(0, 1, 0));
    assert(tud_msc_prevent_allow_medium_removal_cb(0, 0, 0));
    assert(tud_msc_scsi_cb(0, sync_cmd, NULL, 0) == 0);
    assert(!lx_msc_ejected() && tud_msc_test_unit_ready_cb(0));
    assert(tud_msc_start_stop_cb(0, 0, false, false));   /* stop, no eject bit */
    assert(lx_msc_ejected() && !tud_msc_test_unit_ready_cb(0));
    assert(!tud_msc_start_stop_cb(0, 0, true, true));    /* host cannot reload it */
    /* The event log tells the story, oldest first, seq monotonic. */
    papp_mscd_event_t ev[16];
    uint32_t total = lx_msc_events(ev, 16);
    assert(total >= 5);
    for (uint32_t i = 1; i < 16 && i < total; i++) assert(ev[i].seq == ev[i-1].seq + 1);
    assert(ev[total > 16 ? 15 : total - 1].kind == PAPP_MSCD_EV_START_STOP);
    bool saw_allow = false, saw_sync = false;
    for (uint32_t i = 0; i < 16 && i < total; i++) {
        if (ev[i].kind == PAPP_MSCD_EV_PREVENT_ALLOW && !ev[i].a) saw_allow = true;
        if (ev[i].kind == PAPP_MSCD_EV_SYNC_CACHE) saw_sync = true;
    }
    assert(saw_allow && saw_sync);
    lx_msc_release();
    /* Presenting again after an eject: a fresh prepare clears the ejected state, and
     * the log survives to show the previous cycle. */
    assert(lx_msc_prepare_ram(ram, sizeof ram, false, NULL, NULL) == ESP_OK);
    assert(!lx_msc_ejected() && tud_msc_test_unit_ready_cb(0));
    assert(lx_msc_events(NULL, 0) == total);
    lx_msc_host_event(PAPP_MSCD_EV_MOUNT);
    lx_msc_host_disconnected();                          /* pulled cable: not an eject */
    assert(!lx_msc_ejected());
    lx_msc_host_disconnected();                          /* repeated polls: one GONE */
    assert(lx_msc_events(NULL, 0) == total + 2);
    lx_msc_release();
    /* Read-only RAM: told to the host, and enforced. */
    assert(lx_msc_prepare_ram(ram, sizeof ram, true, NULL, NULL) == ESP_OK);
    assert(!tud_msc_is_writable_cb(0));
    assert(tud_msc_write10_cb(0, 0, 0, src, 512) == -1 && sense == SCSI_SENSE_DATA_PROTECT);
    assert(!lx_msc_dirty() && lx_msc_generation() == 0);
    assert(tud_msc_read10_cb(0, 3, 100, dst, 1000) == 1000 && !memcmp(dst, src, 1000));
    lx_msc_release();
    puts("MSC backend: partial/multi-sector I/O, bounds, DMA alignment, cache sync, write activity, interrupted transport, eject semantics, event log, re-presentation, I/O error, RAM medium and read-only passed");
}
