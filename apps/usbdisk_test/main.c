/*
 * USB disk test — the MSCD interface, as a mount/eject/remount bench: this app owns a
 * 4 MiB RAM volume, formats it FAT16 with a README.TXT, and presents it on the board's
 * USB device port as a drive. Plug the DevLink USB-C into a computer, copy a file onto
 * the drive, eject it there: the screen shows the state (waiting / mounted / writing /
 * modified / ejected / host gone), the root directory read back from the volume, and the
 * host events the OS actually sent (MSCD v2). Present again re-presents the same volume
 * (kept, or reformatted) without restarting the app; the cycle counter counts
 * presentations. HOME (or the close button, or Stop) ends the presentation and the app.
 *   python apps/usbdisk_test/build.py
 */
#include <stdio.h>
#include <stddef.h>
#include <string.h>
#include "papp/papp.h"
#include "edu_ui.h"

PAPP_MANIFEST(.id = "test.usbdisk", .name = "USB disk test", .version = PAPP_APP_VERSION,
              .main_stack = 16384, .flags = PAPP_MF_HIDDEN);

#define VOLUME_SIZE (4u * 1024u * 1024u)
#define SECTOR 512u

enum { ID_RESCAN = 1, ID_STOP, ID_PRESENT, ID_REFORMAT };

static uint8_t *s_volume;
static bool s_quit, s_rescan, s_present, s_reformat;
static char s_files[12][64];
static int s_nfiles;
static char s_note[96] = "not scanned yet";

static void put16(uint8_t *p, uint16_t v) { p[0] = v; p[1] = v >> 8; }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint16_t get16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | (uint32_t)get16(p + 2) << 16; }

/* A FAT16 superfloppy: 8192 sectors, 1 sector per cluster, 2 FATs of 32 sectors,
 * 512 root entries. Data starts at sector 97, so 8095 clusters: FAT16 range. */
static void format_volume(void)
{
    memset(s_volume, 0, VOLUME_SIZE);
    uint8_t *b = s_volume;
    b[0] = 0xEB; b[1] = 0x3C; b[2] = 0x90;
    memcpy(b + 3, "P4LAUNCH", 8);
    put16(b + 11, SECTOR);                  /* bytes per sector */
    b[13] = 1;                              /* sectors per cluster */
    put16(b + 14, 1);                       /* reserved sectors */
    b[16] = 2;                              /* FATs */
    put16(b + 17, 512);                     /* root entries */
    put16(b + 19, VOLUME_SIZE / SECTOR);    /* total sectors (16-bit) */
    b[21] = 0xF0;                           /* media: removable (0xF8 = fixed disk: a host may
                                               then merely dismount on eject, never stop the unit) */
    put16(b + 22, 32);                      /* sectors per FAT */
    put16(b + 24, 63);                      /* sectors per track */
    put16(b + 26, 255);                     /* heads */
    b[36] = 0x00;                           /* drive number: removable, not first hard disk */
    b[38] = 0x29;                           /* extended boot signature */
    put32(b + 39, 0x50345553);              /* volume id "P4US" */
    memcpy(b + 43, "P4 USB TEST", 11);
    memcpy(b + 54, "FAT16   ", 8);
    b[510] = 0x55; b[511] = 0xAA;

    static const char readme[] =
        "This drive is 4 MiB of RAM inside the P4 Launcher, presented by the\r\n"
        "USB disk test app through the MSCD interface.\r\n"
        "\r\n"
        "Copy a file here, then eject the drive. The app reads the volume back\r\n"
        "and lists what it finds on the board's screen.\r\n"
        "Everything vanishes when the app stops: nothing is written to the SD card.\r\n";
    for (int fat = 0; fat < 2; fat++) {
        uint8_t *f = s_volume + (1 + fat * 32) * SECTOR;
        put16(f + 0, 0xFFF0);               /* cluster 0: media, removable */
        put16(f + 2, 0xFFFF);               /* cluster 1: end marker */
        put16(f + 4, 0xFFFF);               /* cluster 2: README.TXT, one cluster */
    }
    uint8_t *root = s_volume + 65 * SECTOR;
    memcpy(root, "README  TXT", 11);
    root[11] = 0x20;                        /* archive */
    put16(root + 26, 2);                    /* first cluster */
    put32(root + 28, sizeof readme - 1);
    memcpy(s_volume + 97 * SECTOR, readme, sizeof readme - 1);   /* cluster 2 = first data */
}

/* Lists the root directory from the BPB in the volume, so a host reformat to another
 * FAT12/16 layout still lists. FAT32 (no fixed root) is reported, not parsed. */
static void scan_volume(void)
{
    s_nfiles = 0;
    const uint8_t *b = s_volume;
    uint16_t bps = get16(b + 11), reserved = get16(b + 14), root_entries = get16(b + 17);
    uint16_t fat_size = get16(b + 22);
    uint8_t nfats = b[16];
    if (bps != SECTOR || !reserved || !nfats || !fat_size) {
        snprintf(s_note, sizeof s_note, "no FAT12/16 boot sector in the volume");
        return;
    }
    if (!root_entries) {
        snprintf(s_note, sizeof s_note, "FAT32 volume: root listing not done by this test");
        return;
    }
    const uint8_t *root = s_volume + (reserved + nfats * fat_size) * SECTOR;
    for (int i = 0; i < root_entries && s_nfiles < 12; i++) {
        const uint8_t *e = root + i * 32;
        if (e[0] == 0x00) break;
        if (e[0] == 0xE5 || e[11] == 0x0F || (e[11] & 0x08)) continue;   /* deleted, LFN, label */
        char name[13];
        int n = 0;
        for (int k = 0; k < 8 && e[k] != ' '; k++) name[n++] = e[k];
        if (e[8] != ' ') {
            name[n++] = '.';
            for (int k = 8; k < 11 && e[k] != ' '; k++) name[n++] = e[k];
        }
        name[n] = 0;
        snprintf(s_files[s_nfiles++], sizeof s_files[0], "%s%s  %lu bytes", name,
                 e[11] & 0x10 ? "/" : "", (unsigned long)get32(e + 28));
    }
    snprintf(s_note, sizeof s_note, "root directory read back from RAM");
}

static void act(int id, int x)
{
    (void)x;
    if (id == UI_ID_CLOSE || id == ID_STOP) s_quit = true;
    else if (id == ID_RESCAN) s_rescan = true;
    else if (id == ID_PRESENT) s_present = true;
    else if (id == ID_REFORMAT) { s_present = true; s_reformat = true; }
}

static int present(const papp_if_mscd_t *mscd, bool reformat)
{
    mscd->stop();                        /* no-op if not presenting */
    if (reformat) format_volume();
    scan_volume();
    papp_mscd_cfg_t cfg = {
        .manufacturer = "P4 Launcher",
        .product = "RAM Disk",
        .volume = s_volume,
        .size = VOLUME_SIZE,
    };
    int r = mscd->start(&cfg);
    papp_log("usbdisk: present%s -> %d\n", reformat ? " (reformatted)" : "", r);
    return r;
}

static void format_event(const papp_mscd_event_t *e, char *out, size_t n)
{
    switch (e->kind) {
    case PAPP_MSCD_EV_MOUNT:   snprintf(out, n, "#%lu mount", (unsigned long)e->seq); break;
    case PAPP_MSCD_EV_SUSPEND: snprintf(out, n, "#%lu suspend", (unsigned long)e->seq); break;
    case PAPP_MSCD_EV_RESUME:  snprintf(out, n, "#%lu resume", (unsigned long)e->seq); break;
    case PAPP_MSCD_EV_GONE:    snprintf(out, n, "#%lu host gone (not an eject)", (unsigned long)e->seq); break;
    case PAPP_MSCD_EV_START_STOP:
        snprintf(out, n, "#%lu START STOP power=%u start=%u eject=%u",
                 (unsigned long)e->seq, e->a, e->b, e->c);
        break;
    case PAPP_MSCD_EV_PREVENT_ALLOW:
        snprintf(out, n, "#%lu %s medium removal", (unsigned long)e->seq, e->a ? "prevent" : "allow");
        break;
    case PAPP_MSCD_EV_SYNC_CACHE: snprintf(out, n, "#%lu sync cache", (unsigned long)e->seq); break;
    default: snprintf(out, n, "#%lu event %u", (unsigned long)e->seq, e->kind); break;
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    papp_surface_t *s = ui_open();
    if (!s) return 1;
    const papp_if_mscd_t *mscd = papp_mscd();
    bool have_events = mscd && mscd->hdr.version >= 2 &&
                       mscd->hdr.size >= offsetof(papp_if_mscd_t, events) + sizeof(mscd->events) &&
                       mscd->events;
    int start_r = PAPP_E_UNSUPPORTED;
    int cycles = 0;
    if (mscd) {
        s_volume = papp_alloc(VOLUME_SIZE, PAPP_MEM_LARGE, SECTOR);
        if (s_volume) {
            start_r = present(mscd, true);
            if (start_r == PAPP_E_OK) cycles = 1;
        }
    }

    uint32_t seen_generation = mscd ? mscd->generation() : 0;
    int64_t quiet_since = 0;
    bool was_ejected = false;
    while (!papp_exit_requested() && !s_quit) {
        ui_touch(s, act);
        if (s_present && mscd && s_volume) {
            start_r = present(mscd, s_reformat);
            if (start_r == PAPP_E_OK) cycles++;
            seen_generation = mscd->generation();
            was_ejected = false;
            quiet_since = 0;
            s_present = s_reformat = false;
        }
        int state = mscd ? mscd->state() : 0;
        uint32_t generation = mscd ? mscd->generation() : 0;
        bool ejected = state & PAPP_MSCD_EJECTED;
        /* Read back after an eject, and after a write burst goes quiet (a snapshot while
         * mounted can be torn; the next burst rescans). */
        if (generation != seen_generation && !(state & PAPP_MSCD_WRITING)) {
            if (!quiet_since) quiet_since = papp_time_us();
            else if (papp_time_us() - quiet_since > 1500000) s_rescan = true;
        } else {
            quiet_since = 0;
        }
        if (ejected && !was_ejected) s_rescan = true;
        was_ejected = ejected;
        if (s_rescan && s_volume) {
            scan_volume();
            if (mscd) mscd->clear_dirty();
            seen_generation = generation;
            s_rescan = false;
        }

        papp_mscd_event_t events[6];
        uint32_t n_events = have_events ? mscd->events(events, 6) : 0;
        uint32_t shown = n_events < 6 ? n_events : 6;
        bool host_gone = shown && events[shown - 1].kind == PAPP_MSCD_EV_GONE &&
                         !(state & PAPP_MSCD_MOUNTED);

        const char *status;
        uint16_t dot = C_FAINT;
        if (!mscd) status = "MSCD not available: this launcher has no USB RAM drive";
        else if (!s_volume) status = "could not allocate the 4 MiB volume";
        else if (start_r != PAPP_E_OK) status = "start failed (see log)";
        else if (state & PAPP_MSCD_FAILED) { status = "FAILED: stop and start the app again"; dot = C_RED; }
        else if (ejected) { status = "Ejected by the computer: Present again or Stop"; dot = C_GREEN; }
        else if (host_gone) { status = "Host gone (unplugged?): not ejected"; dot = C_ORANGE; }
        else if (state & PAPP_MSCD_WRITING) { status = "Writing..."; dot = C_RED; }
        else if (state & PAPP_MSCD_DIRTY) { status = "Modified by the computer"; dot = C_ORANGE; }
        else if (state & PAPP_MSCD_MOUNTED) { status = "Mounted: copy a file, then eject"; dot = C_GREEN; }
        else status = "Waiting: plug the DevLink USB-C into a computer";

        ui_begin(s);
        ui_bar("USB disk test", NULL, 0, 0, status, dot, false);
        ui_rrect(12, 112, 776, 264, 12, C_PANEL);
        char line[160];
        snprintf(line, sizeof line, "Volume: 4 MiB FAT16 in RAM (\"P4 USB TEST\")   presentation #%d", cycles);
        ui_text_l(ui_small, 26, 134, line, C_TEXT);
        snprintf(line, sizeof line, "State %02x   write generation %lu   %s", state,
                 (unsigned long)generation, s_note);
        ui_text_l(ui_small, 26, 160, line, C_DIM);
        ui_text_l(ui_small, 26, 192, "Root directory:", C_TEXT);
        for (int i = 0; i < s_nfiles && i < 6; i++)
            ui_text_l(ui_small, 46, 218 + i * 24, s_files[i], C_IN);
        if (!s_nfiles) ui_text_l(ui_small, 46, 218, "(empty)", C_FAINT);
        ui_text_l(ui_small, 430, 192, "Host events (what the OS sent):", C_TEXT);
        if (!have_events)
            ui_text_l(ui_small, 450, 218, "(launcher without MSCD v2 events)", C_FAINT);
        for (uint32_t i = 0; i < shown; i++) {
            format_event(&events[i], line, sizeof line);
            ui_text_l(ui_small, 450, 218 + (int)i * 24, line, C_IN);
        }
        ui_button(12, 392, 170, 48, "Present again", C_BLUE, ID_PRESENT);
        ui_button(198, 392, 170, 48, "Reformat + present", C_RAISED, ID_REFORMAT);
        ui_button(384, 392, 130, 48, "Rescan", C_RAISED, ID_RESCAN);
        ui_button(530, 392, 130, 48, "Stop", C_RAISED, ID_STOP);
        ui_text_l(ui_small, 676, 416, "DevLink paused", C_FAINT);
        ui_end(s);
    }

    if (mscd) mscd->stop();
    if (s_volume) papp_free(s_volume);
    papp_disp_surface_destroy(s);
    return 0;
}
