"""Minimal EtherTalk Phase 2 node: AARP, DDP, plus decoders for sniffing."""

import random
import struct
import time

from .bpf import BPFDevice, SNAP_AARP, SNAP_DDP

AT_BROADCAST_MAC = bytes.fromhex("090007FFFFFF")

DDP_RTMP, DDP_NBP, DDP_ATP, DDP_AEP, DDP_RTMPREQ, DDP_ZIP, DDP_ADSP = 1, 2, 3, 4, 5, 6, 7
DDP_TYPE_NAMES = {1: "RTMP", 2: "NBP", 3: "ATP", 4: "AEP", 5: "RTMPReq", 6: "ZIP", 7: "ADSP"}

AARP_REQUEST, AARP_RESPONSE, AARP_PROBE = 1, 2, 3
AARP_NAMES = {1: "request", 2: "response", 3: "probe"}


def mac_str(m):
    return ":".join(f"{b:02x}" for b in m)


def at_str(net, node, sock=None):
    s = f"{net}.{node}"
    return s if sock is None else f"{s}:{sock}"


# ---------------------------------------------------------------- frame codecs

def build_8023(dst_mac, src_mac, snap, payload):
    body = snap + payload
    return dst_mac + src_mac + struct.pack(">H", len(body)) + body


def parse_8023(frame):
    """Return (dst_mac, src_mac, snap, payload) or None."""
    if len(frame) < 22:
        return None
    length = struct.unpack_from(">H", frame, 12)[0]
    body = frame[14:14 + length]
    return frame[0:6], frame[6:12], body[:8], body[8:]


def build_aarp(function, src_mac, src_addr, dst_mac, dst_addr):
    def pa(addr):
        net, node = addr
        return struct.pack(">BHB", 0, net, node)
    return (struct.pack(">HHBBH", 1, 0x809B, 6, 4, function)
            + src_mac + pa(src_addr) + dst_mac + pa(dst_addr))


def parse_aarp(p):
    if len(p) < 28:
        return None
    _hw, _proto, _hl, _pl, fn = struct.unpack_from(">HHBBH", p, 0)
    src_mac = p[8:14]
    _, snet, snode = struct.unpack_from(">BHB", p, 14)
    dst_mac = p[18:24]
    _, dnet, dnode = struct.unpack_from(">BHB", p, 24)
    return fn, src_mac, (snet, snode), dst_mac, (dnet, dnode)


def build_ddp(dst_net, dst_node, dst_sock, src_net, src_node, src_sock, ddp_type, data):
    length = 13 + len(data)
    return struct.pack(">HHHHBBBBB", length & 0x3FF, 0, dst_net, src_net,
                       dst_node, src_node, dst_sock, src_sock, ddp_type) + data


class DDP:
    __slots__ = ("hops", "src_net", "src_node", "src_sock", "dst_net", "dst_node",
                 "dst_sock", "type", "data", "src_mac", "dst_mac")

    @classmethod
    def parse(cls, p, src_mac=None, dst_mac=None):
        if len(p) < 13:
            return None
        lh, _ck, dnet, snet, dnode, snode, dsock, ssock, typ = struct.unpack_from(">HHHHBBBBB", p, 0)
        length = lh & 0x3FF
        d = cls()
        d.hops = (lh >> 10) & 0xF
        d.dst_net, d.src_net, d.dst_node, d.src_node = dnet, snet, dnode, snode
        d.dst_sock, d.src_sock, d.type = dsock, ssock, typ
        d.data = p[13:length]
        d.src_mac, d.dst_mac = src_mac, dst_mac
        return d

    def __repr__(self):
        t = DDP_TYPE_NAMES.get(self.type, str(self.type))
        return (f"DDP {t} {at_str(self.src_net, self.src_node, self.src_sock)} -> "
                f"{at_str(self.dst_net, self.dst_node, self.dst_sock)} [{len(self.data)}B]")


# ---------------------------------------------------------------- NBP helpers

def pstr(s):
    b = s.encode("mac_roman")
    return bytes([len(b)]) + b


def build_nbp_tuple(net, node, sock, enum, obj, typ, zone):
    return struct.pack(">HBBB", net, node, sock, enum) + pstr(obj) + pstr(typ) + pstr(zone)


def parse_nbp(data):
    """Return (function, nbp_id, [(net,node,sock,enum,obj,type,zone), ...])."""
    fn, count = data[0] >> 4, data[0] & 0x0F
    nbp_id = data[1]
    tuples, off = [], 2
    for _ in range(count):
        net, node, sock, enum = struct.unpack_from(">HBBB", data, off)
        off += 5
        names = []
        for _ in range(3):
            n = data[off]
            names.append(data[off + 1:off + 1 + n].decode("mac_roman", "replace"))
            off += 1 + n
        tuples.append((net, node, sock, enum, *names))
    return fn, nbp_id, tuples


NBP_BRRQ, NBP_LKUP, NBP_LKUP_REPLY, NBP_FWDREQ = 1, 2, 3, 4


def describe(frame):
    """One-line human description of an EtherTalk frame, for sniffing."""
    parsed = parse_8023(frame)
    if not parsed:
        return "short frame"
    dst_mac, src_mac, snap, payload = parsed
    head = f"{mac_str(src_mac)} -> {mac_str(dst_mac)}"
    if snap == SNAP_AARP:
        a = parse_aarp(payload)
        if not a:
            return f"{head} AARP (short)"
        fn, smac, saddr, dmac, daddr = a
        return (f"{head} AARP {AARP_NAMES.get(fn, fn)} "
                f"{at_str(*saddr)}@{mac_str(smac)} asks/tells {at_str(*daddr)}")
    if snap == SNAP_DDP:
        d = DDP.parse(payload)
        if not d:
            return f"{head} DDP (short)"
        extra = ""
        try:
            if d.type == DDP_NBP:
                fn, nid, tuples = parse_nbp(d.data)
                extra = f" fn={fn} id={nid} " + "; ".join(
                    f"{t[4]}:{t[5]}@{t[6]} @{at_str(t[0], t[1], t[2])}" for t in tuples)
            elif d.type == DDP_RTMP and len(d.data) >= 4:
                net, idlen = struct.unpack_from(">HB", d.data, 0)
                extra = f" router net={net} node={d.data[4] if idlen == 8 else '?'}"
            elif d.type == DDP_ATP and len(d.data) >= 8:
                ctl, bitmap, tid = struct.unpack_from(">BBH", d.data, 0)
                kind = {1: "TReq", 2: "TResp", 3: "TRel"}.get(ctl >> 6, "?")
                extra = f" {kind} tid={tid} bitmap/seq={bitmap:#04x} ctl={ctl:#04x}"
        except Exception:
            extra = " (undecodable)"
        return f"{head} {d!r}{extra}"
    return f"{head} other SNAP {snap.hex()}"


# ---------------------------------------------------------------- the node

class EtherTalkNode:
    """A single EtherTalk Phase 2 node with one or more DDP sockets."""

    def __init__(self, ifname, verbose=False):
        self.dev = BPFDevice(ifname)
        self.mac = self.dev.mac
        self.net = None
        self.node = None
        self.amt = {}            # (net, node) -> mac   (AARP mapping table)
        self.inbox = []          # DDP packets addressed to us
        self.verbose = verbose
        self._probing = None     # address being probed, and whether it is taken
        self._probe_conflict = False

    # ---- low level

    def _log(self, msg):
        if self.verbose:
            print(f"  [node] {msg}")

    def _send_aarp(self, fn, dst_mac, dst_addr, src_addr=None):
        src_addr = src_addr or (self.net, self.node)
        hw_target = dst_mac if fn == AARP_RESPONSE else bytes(6)
        frame_dst = dst_mac if fn == AARP_RESPONSE else AT_BROADCAST_MAC
        payload = build_aarp(fn, self.mac, src_addr, hw_target, dst_addr)
        self.dev.send(build_8023(frame_dst, self.mac, SNAP_AARP, payload))

    def pump(self, timeout=0.05):
        """Receive frames for up to `timeout` seconds, handling AARP and queueing DDP."""
        deadline = time.monotonic() + timeout
        while True:
            remaining = deadline - time.monotonic()
            for frame in self.dev.recv(max(remaining, 0)):
                self._handle(frame)
            if remaining <= 0:
                return

    def _handle(self, frame):
        parsed = parse_8023(frame)
        if not parsed:
            return
        dst_mac, src_mac, snap, payload = parsed
        if src_mac == self.mac:
            return
        if snap == SNAP_AARP:
            a = parse_aarp(payload)
            if not a:
                return
            fn, smac, saddr, _dmac, daddr = a
            if fn in (AARP_REQUEST, AARP_RESPONSE):
                self.amt[saddr] = smac
            # Another node answering for, probing for, or using the address we want.
            if self._probing and saddr == self._probing:
                self._probe_conflict = True
            mine = (self.net, self.node)
            if self.node is not None and daddr == mine and fn in (AARP_REQUEST, AARP_PROBE):
                self._log(f"AARP {AARP_NAMES[fn]} for us from {at_str(*saddr)}; answering")
                self._send_aarp(AARP_RESPONSE, smac, saddr)
        elif snap == SNAP_DDP:
            d = DDP.parse(payload, src_mac, dst_mac)
            if not d:
                return
            self.amt.setdefault((d.src_net, d.src_node), src_mac)   # glean
            if self.node is None:
                return
            for_us = (d.dst_node == self.node and d.dst_net in (self.net, 0)) or d.dst_node == 0xFF
            if for_us:
                if d.type == DDP_AEP and d.dst_sock == 4 and d.data[:1] == b"\x01":
                    self.send_ddp(d.src_net, d.src_node, d.src_sock, 4, DDP_AEP,
                                  b"\x02" + d.data[1:])
                    return
                self.inbox.append(d)

    # ---- addressing

    def acquire_address(self, net=None, node=None, probes=10):
        """Claim a (net, node) address with AARP probes. Defaults to the startup range."""
        for _attempt in range(50):
            cand_net = net if net is not None else random.randint(0xFF00, 0xFFFE)
            cand_node = node if node is not None else random.randint(1, 253)
            self._probing = (cand_net, cand_node)
            self._probe_conflict = False
            for _ in range(probes):
                self._send_aarp(AARP_PROBE, None, (cand_net, cand_node), src_addr=(cand_net, cand_node))
                self.pump(0.2)
                if self._probe_conflict:
                    break
            self._probing = None
            if not self._probe_conflict:
                self.net, self.node = cand_net, cand_node
                self._log(f"acquired {at_str(self.net, self.node)} on {mac_str(self.mac)}")
                return self.net, self.node
            self._log(f"{at_str(cand_net, cand_node)} is taken, trying again")
            node = None
        raise RuntimeError("could not acquire an AppleTalk address")

    def resolve(self, net, node, timeout=2.0):
        if node == 0xFF:
            return AT_BROADCAST_MAC
        if (net, node) in self.amt:
            return self.amt[(net, node)]
        # Many bridges ignore the network number for LocalTalk nodes; try the node alone too.
        for (n, nd), m in self.amt.items():
            if nd == node and net == 0:
                return m
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            self._send_aarp(AARP_REQUEST, None, (net, node))
            self.pump(0.25)
            if (net, node) in self.amt:
                return self.amt[(net, node)]
        raise TimeoutError(f"AARP: no answer for {at_str(net, node)}")

    def send_ddp(self, dst_net, dst_node, dst_sock, src_sock, ddp_type, data, dst_mac=None):
        dst_mac = dst_mac or self.resolve(dst_net, dst_node)
        payload = build_ddp(dst_net, dst_node, dst_sock, self.net, self.node, src_sock, ddp_type, data)
        self.dev.send(build_8023(dst_mac, self.mac, SNAP_DDP, payload))

    def receive(self, match, timeout):
        """Wait for a DDP packet satisfying match(ddp); return it or None."""
        end = time.monotonic() + timeout
        while True:
            for i, d in enumerate(self.inbox):
                if match(d):
                    return self.inbox.pop(i)
            remaining = end - time.monotonic()
            if remaining <= 0:
                return None
            self.pump(min(remaining, 0.1))

    # ---- NBP

    def nbp_lookup(self, obj="=", typ="=", zone="*", timeout=3.0, reply_sock=0xFD):
        nbp_id = random.randint(0, 255)
        tup = build_nbp_tuple(self.net, self.node, reply_sock, 0, obj, typ, zone)
        pkt = bytes([(NBP_LKUP << 4) | 1, nbp_id]) + tup
        results = {}
        end = time.monotonic() + timeout
        next_send = 0
        while time.monotonic() < end:
            if time.monotonic() >= next_send:
                self.send_ddp(0, 0xFF, 2, reply_sock, DDP_NBP, pkt, dst_mac=AT_BROADCAST_MAC)
                next_send = time.monotonic() + 1.0
            d = self.receive(lambda p: p.type == DDP_NBP and p.dst_sock == reply_sock, 0.1)
            if d:
                fn, rid, tuples = parse_nbp(d.data)
                if fn == NBP_LKUP_REPLY and rid == nbp_id:
                    for t in tuples:
                        results[(t[4], t[5], t[6])] = (t[0], t[1], t[2])
                        self.amt.setdefault((t[0], t[1]), d.src_mac)
        return results

    def close(self):
        self.dev.close()
