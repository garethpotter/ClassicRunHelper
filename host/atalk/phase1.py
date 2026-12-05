"""Spot EtherTalk Phase 1 traffic, which crh.py doesn't speak.

An AsantéTalk bridge picks Phase 1 or Phase 2 when it powers on, apparently by
what it hears on the Ethernet. If nothing is sending Phase 2 at that moment it
can come up in Phase 1: the classic Macs behind it still see each other, but a
Phase 2 node like ours sees nothing at all. This module lets crh.py notice that
and say so instead of just "not found".

Phase 1 frames are Ethernet II (type 0x809B DDP / 0x80F3 AARP) sent to the
Ethernet broadcast address, carrying a LocalTalk-style header (destination node,
source node, type) before the DDP packet.
"""

import struct
import time

from .bpf import BPFDevice, phase1_filter
from .ethertalk import DDP_NBP, build_ddp, build_nbp_tuple

ETHER_BROADCAST = b"\xff" * 6
ASANTE_OUI = bytes.fromhex("000094")
NBP_LKUP = 2
# The node ID we claim for the one probe. LocalTalk IDs 1-127 are workstations and
# 128-254 servers; a high server number is the least likely to be taken. A clash
# would cost nothing worse than a stray lookup reply to that node.
PROBE_NODE = 0xFD
PROBE_SOCK = 0xFD


def device_name(mac):
    """A human name for a MAC, matching an AsantéTalk's own NBP name where we can."""
    if mac[:3] == ASANTE_OUI:
        return "AsantéTalk " + mac[2:].hex().upper()
    return ":".join(f"{b:02x}" for b in mac)


def _probe_frame(src_mac):
    """A Phase 1 broadcast NBP lookup for =:=@*: any Mac behind a Phase 1 bridge answers."""
    tup = build_nbp_tuple(0, PROBE_NODE, PROBE_SOCK, 0, "=", "=", "*")
    nbp = bytes([(NBP_LKUP << 4) | 1, 0x5A]) + tup
    ddp = build_ddp(0, 0xFF, 2, 0, PROBE_NODE, PROBE_SOCK, DDP_NBP, nbp)
    llap = bytes([0xFF, PROBE_NODE, 0x02])  # to everyone, from us, long DDP header
    return ETHER_BROADCAST + src_mac + struct.pack(">H", 0x809B) + llap + ddp


def find_phase1(ifname, seconds=3.0, probe=True):
    """Listen for `seconds` and return {source MAC: frame count} of Phase 1 senders.
    With `probe`, first send a Phase 1 NBP lookup to provoke replies."""
    dev = phase1_filter_device(ifname)
    seen = {}
    try:
        if probe:
            dev.send(_probe_frame(dev.mac))
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            for f in dev.recv(end - time.monotonic()):
                src = f[6:12]
                if src != dev.mac:
                    seen[src] = seen.get(src, 0) + 1
    finally:
        dev.close()
    return seen


def phase1_filter_device(ifname):
    """A raw device that sees only Phase 1 frames (for sniffing alongside Phase 2)."""
    return BPFDevice(ifname, bpf_filter=phase1_filter())


def phase1_hint(ifname, seconds=3.0, lookup_cmd="python3 crh.py lookup -t 1"):
    """A multi-line explanation if Phase 1 devices are on the network, else None."""
    seen = find_phase1(ifname, seconds)
    if not seen:
        return None
    asante = sorted(device_name(m) for m in seen if m[:3] == ASANTE_OUI)
    others = sorted(device_name(m) for m in seen if m[:3] != ASANTE_OUI)
    who = ", ".join(asante + others)
    lines = [f"note: {who} {'is' if len(seen) == 1 else 'are'} using EtherTalk Phase 1, "
             f"which crh.py can't talk to (it speaks Phase 2 only)."]
    if asante:
        lines += [
            "  An AsantéTalk picks Phase 1 or 2 at power-on from what it hears on the Ethernet.",
            "  Switch the AsantéTalk(s) off, start Phase 2 traffic from this Mac with",
            f"      while true; do {lookup_cmd}; done",
            "  then switch them back on one at a time and stop the loop once they appear.",
        ]
    return "\n".join(lines)
