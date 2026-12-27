# USB disk from a PAPP (MSCD)

An app can present a USB mass-storage drive whose volume is a RAM buffer it owns, through
the MSCD interface (`components/papp_abi/include/papp_abi.h`, `papp_mscd()` in the SDK).
`apps/usbdisk_test` is the worked example: a 4 MiB FAT16 volume with a README.TXT,
presented on the board's DevLink USB-C port, state and root listing on screen.

This is not the USB SD mode (docs/USB_SD_STORAGE.md): no restart, no SD card, the launcher
and the app keep running. The two share the TinyUSB MSC backend (`components/lx_usbd/lx_msc.c`,
medium = card or RAM) and the drive's USB PID 0x82F1.

Contract, in short (the header is the reference):

- The app formats the buffer itself and keeps it valid and untouched from `start()` until
  `stop()` returns. The launcher stops the drive at the end of the app's run however it
  ends, before the app's memory is reclaimed.
- `start()` takes the USB device port from DevLink, exactly as HIDD does; DevLink is away
  until `stop()` or the app's end. One drive at a time, never together with HIDD.
- Writes are synchronous copies into the buffer, no write-back cache. `state()` reports
  mounted / suspended / ejected / dirty / writing / failed; `generation()` changes on every
  host write burst; `clear_dirty()` acknowledges the dirty bit.
- While the host has the volume mounted, its filesystem is the host's: read the buffer back
  after an eject or `stop()`, unless a torn snapshot is acceptable.
- Full-speed USB, about 1 MB/s. A 4 MiB volume crosses in seconds; this is for handing a
  computer a small volume, not for bulk storage.
- `read_only` in the config tells the host the drive cannot be written, and enforces it.
- On a launcher or board without MSCD, `papp_mscd()` is NULL.

Validation: the backend host test covers the RAM medium, read-only, dirty/generation and
eject alongside the SD cases:

    gcc -std=c11 -Wall -Wextra -Werror -Itests/host/msc_stubs -Icomponents/lx_usbd components/lx_usbd/lx_msc.c tests/host/msc_backend_test.c -o /tmp/p4_msc_test
    /tmp/p4_msc_test

Hardware checklist (USB disk test app): the computer sees the drive with the right capacity
and label; copy / edit / rename / delete files, eject in the OS, and the screen lists what
landed in RAM; Stop and HOME both end the presentation and DevLink comes back; a HIDD app
still works afterwards; unplug without ejecting and the app says modified, not ejected.
