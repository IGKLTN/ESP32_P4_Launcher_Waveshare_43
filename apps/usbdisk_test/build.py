#!/usr/bin/env python3
"""USB disk test (hidden): a 4 MiB FAT16 RAM volume presented as a USB drive (MSCD).
    python apps/usbdisk_test/build.py  -> build/apps/usbdisk_test/usbdisk_test.papp
Draws with the education apps' edu_ui (apps/education/common/edu_ui.h), linked in."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "papp-sdk", "tools"))
import papp_build  # noqa: E402

COMMON = os.path.join(ROOT, "apps", "education", "common")
UI_SRC = os.path.join(ROOT, "papp-sdk", "src", "ui", "ui.c")
papp_build.build("usbdisk_test", [os.path.join(HERE, "main.c"), UI_SRC],
                 includes=[COMMON], libc=True)
