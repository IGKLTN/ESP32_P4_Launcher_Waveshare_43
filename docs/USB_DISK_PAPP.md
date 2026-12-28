# USB disk from a PAPP (MSCD)

An app can present a USB mass-storage drive whose volume is a RAM buffer it owns, through
the MSCD interface (`components/papp_abi/include/papp_abi.h`, `papp_mscd()` in the SDK).
`apps/usbdisk_test` is the worked example and the mount/eject/remount bench: a 4 MiB
FAT16 volume with a README.TXT, presented on the board's DevLink USB-C port, state, root
listing and the host event log on screen, present-again without restarting the app.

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
- Ejected means the host stopped the unit: a SCSI START STOP UNIT with start=0, with or
  without the load/eject bit (hosts differ in what their "eject" sends; the USB SD mode, on the same
  backend, still wants the eject bit). It stays ejected
  until the app's `stop()` + `start()`; the host cannot reload it. A mere volume dismount,
  an allow-removal, a cache sync or a vanished host (cable pulled, port reset) is not an
  eject and the medium stays ready. `events()` (interface v2, guard on `hdr.version`)
  returns the last host events in order -- mount, suspend/resume, gone, start/stop with its
  parameters, prevent/allow removal, sync cache -- so an app can tell the cases apart and
  a bench can show what a given OS actually sent. The log survives `stop()`/`start()`.
- Presenting again is `stop()` then `start()` on the same buffer, volume kept or
  reformatted by the app between the two; the app never has to end.
- Format the volume as removable media (FAT BPB media byte 0xF0, drive number 0x00, as
  the test app does): a volume declaring itself a fixed disk (0xF8 / 0x80) may be merely
  dismounted by the host's eject, with no START STOP ever sent.
- While the host has the volume mounted, its filesystem is the host's: read the buffer back
  after an eject or `stop()`, unless a torn snapshot is acceptable.
- Full-speed USB, about 1 MB/s. A 4 MiB volume crosses in seconds; this is for handing a
  computer a small volume, not for bulk storage.
- `read_only` in the config tells the host the drive cannot be written, and enforces it.
- On a launcher or board without MSCD, `papp_mscd()` is NULL.

Validation: the backend host test covers the RAM medium, read-only, dirty/generation and
eject alongside the SD cases:

    gcc -std=c11 -Wall -Wextra -Werror -Itests/host/msc_stubs -Icomponents/lx_usbd -Icomponents/papp_abi/include components/lx_usbd/lx_msc.c tests/host/msc_backend_test.c -o /tmp/p4_msc_test
    /tmp/p4_msc_test

Hardware checklist (USB disk test app): the computer sees the drive with the right capacity
and label; copy / edit / rename / delete files, eject in the OS (both the file manager's
eject and the tray's safe-remove), and the screen says ejected, shows the events the OS
sent and lists what landed in RAM; Present again brings the drive back without restarting
the app, volume kept or reformatted, cycle after cycle; Stop and HOME both end the
presentation and DevLink comes back; a HIDD app still works afterwards; unplug without
ejecting and the app says the host is gone, not ejected.
