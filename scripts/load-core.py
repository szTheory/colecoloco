#!/usr/bin/env python3
"""Load a built libretro core and check its version against the .info beside it.

    python3 -I scripts/load-core.py <path to colecoloco_libretro.so or .dll>

SPDX-License-Identifier: Apache-2.0
"""

import ctypes
import re
import sys
from pathlib import Path


class Info(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char_p), ("version", ctypes.c_char_p),
                ("extensions", ctypes.c_char_p),
                ("need_fullpath", ctypes.c_bool),
                ("block_extract", ctypes.c_bool)]


path = Path(sys.argv[1]).resolve()
core = ctypes.CDLL(str(path))
assert core.retro_api_version() == 1
info = Info()
core.retro_get_system_info(ctypes.byref(info))
wanted = re.search(r'^display_version = "(.*)"$',
                   path.with_suffix(".info").read_text(encoding="utf-8"), re.M)[1]
found = info.version.decode()
assert wanted.startswith(found), (wanted, found)
print("loaded", info.name.decode(), found)
