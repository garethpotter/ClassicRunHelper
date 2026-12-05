#!/usr/bin/env python3
"""Set the hasBundle Finder flag in a MacBinary file (Rez can't), so the Finder
and Control Panel use the cdev's own icon. Updates the MacBinary II CRC.

  set_bundle_bit.py FILE.bin [MAC NAME]   also set the file's name on the Mac"""
import struct
import sys


def crc16_xmodem(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


path = sys.argv[1]
b = bytearray(open(path, "rb").read())
b[73] |= 0x20                     # high byte of fdFlags: kHasBundle (0x2000)
if len(sys.argv) > 2:
    name = sys.argv[2].encode("mac_roman")
    assert 1 <= len(name) <= 31, name
    b[1] = len(name)
    b[2:65] = name.ljust(63, b"\0")
if b[122] >= 129:                 # MacBinary II header carries a CRC
    struct.pack_into(">H", b, 124, crc16_xmodem(bytes(b[:124])))
open(path, "wb").write(b)
