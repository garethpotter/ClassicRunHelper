"""Host side of the ClassicRunHelper protocol (see PROTOCOL.md)."""

import os
import random
import struct
import subprocess
import time

from atalk.atp import ATP_MAX
from atalk.atp import fourcc
from atalk.ethertalk import pstr

PING, PUSH, READ, DONE = (fourcc(c) for c in ("PING", "PUSH", "READ", "DONE"))
NBP_TYPE = "CRHelper"
STATES = {0: "idle", 1: "receiving", 2: "finishing", 3: "running"}
BUSY_RECEIVING, BUSY_APP = 1, 2


class Busy(Exception):
    """The receiver can't take a file right now; `info` is its PING reply."""

    def __init__(self, reason, info=None):
        super().__init__(reason)
        self.info = info


def signed32(v):
    return v - (1 << 32) if v & 0x80000000 else v


class MacFile:
    def __init__(self, name, ftype, creator, flags, data, rsrc):
        self.name, self.type, self.creator, self.flags = name, ftype, creator, flags
        self.data, self.rsrc = data, rsrc

    @property
    def is_app(self):
        return self.type == b"APPL"

    def describe(self):
        return (f"{self.name!r} ({self.type.decode('mac_roman')}/{self.creator.decode('mac_roman')}, "
                f"{len(self.data)} + {len(self.rsrc)} bytes)")

    @classmethod
    def from_macbinary(cls, blob):
        if len(blob) < 128 or blob[0] != 0 or blob[74] != 0 or not 1 <= blob[1] <= 63:
            raise ValueError("not a MacBinary file")
        name = blob[2:2 + blob[1]].decode("mac_roman")
        ftype, creator = blob[65:69], blob[69:73]
        flags = (blob[73] << 8) | blob[101]
        dlen, rlen = struct.unpack_from(">II", blob, 83)
        sec2 = struct.unpack_from(">H", blob, 120)[0]
        doff = 128 + ((sec2 + 127) & ~127)
        roff = doff + ((dlen + 127) & ~127)
        if roff + rlen > len(blob) + 127:
            raise ValueError("truncated MacBinary file")
        return cls(name, ftype, creator, flags, blob[doff:doff + dlen], blob[roff:roff + rlen])

    @classmethod
    def from_native(cls, path):
        """A macOS file, with its resource fork and Finder info if it has them."""
        with open(path, "rb") as f:
            data = f.read()
        try:
            with open(os.path.join(path, "..namedfork", "rsrc"), "rb") as f:
                rsrc = f.read()
        except OSError:
            rsrc = b""
        finfo = _xattr(path, "com.apple.FinderInfo")
        ftype, creator, flags = b"????", b"????", 0
        if finfo and len(finfo) >= 10:
            ftype, creator = finfo[0:4], finfo[4:8]
            flags = struct.unpack_from(">H", finfo, 8)[0]
        name = os.path.basename(path)
        if name.endswith(".APPL"):          # Retro68's native output: Foo.APPL
            name = name[:-5]
        return cls(name, ftype, creator, flags, data, rsrc)

    @classmethod
    def load(cls, path):
        with open(path, "rb") as f:
            head = f.read(128)
        if _looks_like_macbinary(head):
            with open(path, "rb") as f:
                return cls.from_macbinary(f.read())
        return cls.from_native(path)


def _looks_like_macbinary(h):
    return (len(h) == 128 and h[0] == 0 and h[74] == 0 and h[82] == 0 and 1 <= h[1] <= 63
            and struct.unpack_from(">I", h, 83)[0] < 0x800000
            and struct.unpack_from(">I", h, 87)[0] < 0x800000)


def _xattr(path, name):
    r = subprocess.run(["xattr", "-px", name, path], capture_output=True, text=True)
    return bytes.fromhex(r.stdout.replace(" ", "").replace("\n", "")) if r.returncode == 0 else None


def ping(ep, dst):
    (_user, data), = ep.request(dst, PING)
    ver = struct.unpack_from(">H", data, 0)[0]
    state, _, free, job, done, total = struct.unpack_from(">BBIIII", data, 2)
    info = {"version": ver, "state": STATES.get(state, state), "sys_free": free,
            "job": job, "done": done, "total": total}
    if ver >= 2 and len(data) >= 25:
        info["sys_max_block"] = struct.unpack_from(">I", data, 20)[0]
        n = data[24]
        info["app"] = data[25:25 + n].decode("mac_roman")
    return info


def push(ep, dst, mf, launch=True, idle_timeout=20.0, progress=None):
    """Send `mf` to the receiver at dst; returns (err, bytes_written, seconds).
    Raises Busy if the receiver can't take it now."""
    job = random.randint(1, 0x7FFFFFFF)
    forks = (mf.data, mf.rsrc)
    total = len(mf.data) + len(mf.rsrc)
    sent = [0]
    result = {}
    last_activity = [time.monotonic()]

    def handler(src, user, data):
        last_activity[0] = time.monotonic()
        if user == READ and len(data) >= 12:
            rjob, fork, _, off, n = struct.unpack(">IBBIH", data[:12])
            if rjob != job or fork > 1:
                return [(1, b"")]
            chunk = forks[fork][off:off + n]
            sent[0] = max(sent[0], (len(mf.data) if fork else 0) + off + len(chunk))
            if progress:
                progress(sent[0], total)
            pkts = [chunk[i:i + ATP_MAX] for i in range(0, len(chunk), ATP_MAX)] or [b""]
            return [(0, p) for p in pkts]
        if user == DONE and len(data) >= 10:
            rjob, err, written = struct.unpack(">IhI", data[:10])
            if rjob == job:
                result.setdefault("done", (err, written))
            return [(0, b"")]
        return None

    ep.handler = handler
    start = time.monotonic()
    req = (struct.pack(">III4s4sHB", job, len(mf.data), len(mf.rsrc), mf.type, mf.creator,
                       mf.flags, 1 if launch else 0) + pstr(mf.name[:31]))
    (status, _), = ep.request(dst, PUSH, req)
    status = signed32(status)
    if status == BUSY_RECEIVING:
        raise Busy("receiving another file")
    if status == BUSY_APP:
        raise Busy("running an application")
    if status:
        raise RuntimeError(f"receiver refused {mf.name!r} (Mac error {status})")
    while "done" not in result:
        if time.monotonic() - last_activity[0] > idle_timeout:
            raise TimeoutError(f"receiver stopped asking for data ({sent[0]}/{total} bytes)")
        ep.service(0.2)
    err, written = result["done"]
    # keep answering briefly in case our DONE reply was lost and it retries
    ep.service(0.5)
    return err, written, time.monotonic() - start


def find_receivers(node, name="="):
    return node.nbp_lookup(name, NBP_TYPE, "*", timeout=2.0)


# ------------------------------------------------------------------ reading files back

LIST, STAT, FGET, DELE = (fourcc(c) for c in ("LIST", "STAT", "FGET", "DELE"))
CHUNK = ATP_MAX * 8
MAC_EPOCH_OFFSET = 2082844800      # seconds from 1904-01-01 to 1970-01-01 (Mac local time)


class MacError(Exception):
    def __init__(self, err, what):
        if err > 0:                     # a receiver status with its own message
            super().__init__(what)
            self.err = err
            return
        super().__init__(f"{what}: Mac error {err}" + {-43: " (file not found)", -37: " (bad name)",
                                                       -47: " (file busy)", -54: " (file locked/open)"}.get(err, ""))
        self.err = err


def _check(status, what):
    status = signed32(status)
    if status == BUSY_RECEIVING:
        raise Busy("receiving a file")
    if status:
        raise MacError(status, what)


def _multi(ep, dst, cmd, data, what):
    resps = ep.request(dst, cmd, data, nresp=8, timeout=2.0)
    _check(resps[0][0], what)
    return b"".join(d for _u, d in resps)


def list_files(ep, dst):
    """Return [(name, type, creator, data_len, rsrc_len, mod_unix_time)] for the receiver's folder."""
    out, index = [], 1
    while True:
        blob = _multi(ep, dst, LIST, struct.pack(">H", index), "list")
        count, nxt = struct.unpack_from(">HH", blob, 0)
        pos = 4
        for _ in range(count):
            dlen, rlen, ftype, creator, mdat = struct.unpack_from(">II4s4sI", blob, pos)
            n = blob[pos + 20]
            name = blob[pos + 21:pos + 21 + n].decode("mac_roman")
            out.append((name, ftype, creator, dlen, rlen, mdat - MAC_EPOCH_OFFSET))
            pos += 21 + n
        if not nxt:
            return out
        index = nxt


def stat_file(ep, dst, name):
    (status, data), = ep.request(dst, STAT, pstr(name))
    _check(status, name)
    dlen, rlen, ftype, creator, flags, mdat = struct.unpack(">II4s4sHI", data[:22])
    return {"data_len": dlen, "rsrc_len": rlen, "type": ftype, "creator": creator,
            "flags": flags, "mtime": mdat - MAC_EPOCH_OFFSET}


def get_file(ep, dst, name, progress=None):
    """Fetch both forks of a file; returns a MacFile."""
    st = stat_file(ep, dst, name)
    forks = []
    total = st["data_len"] + st["rsrc_len"]
    done = 0
    for fork, length in ((0, st["data_len"]), (1, st["rsrc_len"])):
        buf = bytearray()
        while len(buf) < length:
            n = min(CHUNK, length - len(buf))
            req = struct.pack(">BBIH", fork, 0, len(buf), n) + pstr(name)
            piece = _multi(ep, dst, FGET, req, name)
            if not piece:
                break           # file shrank while we were reading it
            buf += piece
            done += len(piece)
            if progress:
                progress(done, total)
        forks.append(bytes(buf))
    return MacFile(name, st["type"], st["creator"], st["flags"], forks[0], forks[1])


def delete_file(ep, dst, name):
    (status, _), = ep.request(dst, DELE, pstr(name))
    _check(status, name)


LNCH = fourcc("LNCH")
LAUNCH_OFF, NOT_APP = 3, 4


def launch(ep, dst, name):
    """Ask the receiver to launch `name`, already in its folder (protocol 4).
    Raises Busy if it can't now, MacError if it won't."""
    (status, _), = ep.request(dst, LNCH, pstr(name))
    status = signed32(status)
    if status == BUSY_RECEIVING:
        raise Busy("receiving a file")
    if status == BUSY_APP:
        raise Busy("running an application")
    if status == LAUNCH_OFF:
        raise MacError(status, f"{name}: launching is switched off in the control panel")
    if status == NOT_APP:
        raise MacError(status, f"{name}: not an application")
    if status == -50:
        raise MacError(status, f"{name}: the receiver is too old to launch on request; update it")
    if status:
        raise MacError(status, name)


def to_macbinary(mf):
    name = mf.name.encode("mac_roman")[:63]
    h = bytearray(128)
    h[1] = len(name)
    h[2:2 + len(name)] = name
    h[65:69], h[69:73] = mf.type, mf.creator
    h[73] = (mf.flags >> 8) & 0xFF
    struct.pack_into(">II", h, 83, len(mf.data), len(mf.rsrc))
    h[101] = mf.flags & 0xFF
    h[122], h[123] = 129, 129          # MacBinary II
    crc = _crc16_xmodem(bytes(h[:124]))
    struct.pack_into(">H", h, 124, crc)

    def pad(b):
        return b + bytes(-len(b) % 128)
    return bytes(h) + pad(mf.data) + pad(mf.rsrc)


def _crc16_xmodem(data):
    crc = 0
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc
