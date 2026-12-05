"""AppleTalk Transaction Protocol (at-least-once) on top of EtherTalkNode."""

import random
import struct
import time

from .ethertalk import DDP_ATP

TREQ, TRESP, TREL = 1, 2, 3
EOM = 0x10
# Seconds to keep retrying a request with no reply (None: just the retries
# given). A receiver may answer only now and then, e.g. while a game runs.
REPLY_WAIT = None
ATP_MAX = 578


def fourcc(s):
    return struct.unpack(">I", s.encode("ascii"))[0]


def fourcc_str(v):
    return struct.pack(">I", v & 0xFFFFFFFF).decode("mac_roman")


class ATPEndpoint:
    """One ATP socket that can both issue requests and answer them.

    `handler(src, user, data)` is called for incoming requests, where src is
    (net, node, sock); it returns a list of (user_bytes, data) response packets,
    or None to ignore the request.
    """

    def __init__(self, node, sock=200, handler=None):
        self.node = node
        self.sock = sock
        self.handler = handler
        self._tid = random.randint(0, 0xFFFF)

    def _send(self, dst, ctl, bitmap_seq, tid, user, data):
        hdr = struct.pack(">BBHI", ctl, bitmap_seq, tid, user & 0xFFFFFFFF)
        self.node.send_ddp(dst[0], dst[1], dst[2], self.sock, DDP_ATP, hdr + data)

    def _take(self, timeout, want_tid=None):
        """Wait for one ATP packet on our socket. Requests are dispatched to the
        handler; a response with want_tid is returned as (seq, ctl, user, data)."""
        d = self.node.receive(lambda p: p.type == DDP_ATP and p.dst_sock == self.sock, timeout)
        if d is None or len(d.data) < 8:
            return None
        ctl, bs, tid, user = struct.unpack_from(">BBHI", d.data, 0)
        data = d.data[8:]
        fn = ctl >> 6
        src = (d.src_net, d.src_node, d.src_sock)
        if fn == TREQ and self.handler:
            resps = self.handler(src, user, data)
            if resps is not None:
                for seq, (ruser, rdata) in enumerate(resps):
                    if bs & (1 << seq):
                        flag = EOM if seq == len(resps) - 1 else 0
                        self._send(src, (TRESP << 6) | flag, seq, tid, ruser, rdata)
            return None
        if fn == TRESP and tid == want_tid:
            return bs, ctl, user, data
        return None

    def service(self, timeout):
        """Answer incoming requests for `timeout` seconds."""
        end = time.monotonic() + timeout
        while (remaining := end - time.monotonic()) > 0:
            self._take(remaining)

    def request(self, dst, user, data=b"", nresp=1, timeout=1.0, retries=5):
        """Send a TReq and return a list of (user, data) responses (up to EOM)."""
        self._tid = (self._tid + 1) & 0xFFFF
        tid = self._tid
        got = {}
        last = nresp - 1
        if REPLY_WAIT:
            retries = max(retries, int(REPLY_WAIT / timeout + 0.999) - 1)
        for _attempt in range(retries + 1):
            missing = sum(1 << i for i in range(last + 1) if i not in got)
            self._send(dst, TREQ << 6, missing, tid, user, data)
            end = time.monotonic() + timeout
            while (remaining := end - time.monotonic()) > 0:
                r = self._take(remaining, want_tid=tid)
                if r is None:
                    continue
                seq, ctl, ruser, rdata = r
                got[seq] = (ruser, rdata)
                if ctl & EOM:
                    last = min(last, seq)
                if all(i in got for i in range(last + 1)):
                    return [got[i] for i in range(last + 1)]
        raise TimeoutError(f"ATP request {fourcc_str(user)} to {dst} timed out")
