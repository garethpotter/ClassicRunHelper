"""Raw Ethernet access on macOS via /dev/bpf*, filtered to EtherTalk Phase 2 frames.

Needs read/write access to /dev/bpf* (member of the access_bpf group, or root).
"""

import ctypes
import fcntl
import os
import select
import struct
import subprocess

# ioctl numbers from <net/bpf.h> (64-bit macOS)
BIOCGBLEN = 0x40044266
BIOCSBLEN = 0xC0044266
BIOCSETF = 0x80104267
BIOCPROMISC = 0x20004269
BIOCSETIF = 0x8020426C
BIOCIMMEDIATE = 0x80044270
BIOCSHDRCMPLT = 0x80044275
BIOCSSEESENT = 0x80044277

# BPF instruction classes we use
LD_H_ABS = 0x28
LD_B_ABS = 0x30
JEQ_K = 0x15
JGT_K = 0x25
RET_K = 0x06

SNAP_DDP = bytes.fromhex("AAAA03080007809B")
SNAP_AARP = bytes.fromhex("AAAA0300000080F3")


def _ethertalk_filter():
    """Accept only 802.3 + LLC/SNAP frames carrying DDP (0x809B) or AARP (0x80F3)."""
    # (code, jt, jf, k); jumps are relative to the next instruction
    prog = [
        (LD_H_ABS, 0, 0, 12),       # 0: length/type field
        (JGT_K, 7, 0, 1500),        # 1: > 1500 means Ethernet II -> drop (9)
        (LD_H_ABS, 0, 0, 14),       # 2: LLC DSAP/SSAP
        (JEQ_K, 0, 5, 0xAAAA),      # 3: -> drop
        (LD_B_ABS, 0, 0, 16),       # 4: LLC control
        (JEQ_K, 0, 3, 0x03),        # 5: -> drop
        (LD_H_ABS, 0, 0, 20),       # 6: SNAP protocol type
        (JEQ_K, 2, 0, 0x809B),      # 7: DDP -> accept (10)
        (JEQ_K, 1, 0, 0x80F3),      # 8: AARP -> accept (10)
        (RET_K, 0, 0, 0),           # 9: drop
        (RET_K, 0, 0, 0xFFFF),      # 10: accept
    ]
    return _assemble(prog)


def phase1_filter():
    """Accept only Ethernet II frames of type DDP (0x809B) or AARP (0x80F3): EtherTalk
    Phase 1, which an AsantéTalk may pick at power-on instead of Phase 2."""
    prog = [
        (LD_H_ABS, 0, 0, 12),       # 0: ethertype
        (JEQ_K, 1, 0, 0x809B),      # 1: DDP -> accept (3)
        (JEQ_K, 0, 1, 0x80F3),      # 2: AARP -> accept (3), else drop (4)
        (RET_K, 0, 0, 0xFFFF),      # 3: accept
        (RET_K, 0, 0, 0),           # 4: drop
    ]
    return _assemble(prog)


def _assemble(prog):
    raw = b"".join(struct.pack("=HBBI", *ins) for ins in prog)
    return len(prog), raw


def interface_mac(ifname):
    # ifconfig can report a masked 02:00:00:00:00:00 to some processes; networksetup
    # reports the hardware address.
    out = subprocess.run(["networksetup", "-getmacaddress", ifname],
                         capture_output=True, text=True).stdout
    for word in out.split():
        if word.count(":") == 5:
            mac = bytes.fromhex(word.replace(":", ""))
            if mac != bytes.fromhex("020000000000"):
                return mac
    raise RuntimeError(f"no usable MAC address found for {ifname}: {out.strip()!r}")


def hardware_ports():
    """[(port name, device)] from `networksetup -listallhardwareports`."""
    out = subprocess.run(["networksetup", "-listallhardwareports"],
                         capture_output=True, text=True).stdout
    ports, name = [], None
    for line in out.splitlines():
        if line.startswith("Hardware Port:"):
            name = line.split(":", 1)[1].strip()
        elif line.startswith("Device:") and name:
            ports.append((name, line.split(":", 1)[1].strip()))
            name = None
    return ports


def interface_active(dev):
    r = subprocess.run(["ifconfig", dev], capture_output=True, text=True)
    return r.returncode == 0 and "status: active" in r.stdout


_NOT_ETHERNET = ("wi-fi", "airport", "bluetooth", "thunderbolt", "iphone", "ipad", "bridge", "vpn")


def is_wireless(dev):
    return any(n.lower() in ("wi-fi", "airport") for n, d in hardware_ports() if d == dev)


def choose_interface(requested=None):
    """The interface to use: `requested`, else $CRH_INTERFACE, else the first
    active wired Ethernet port. EtherTalk needs wired Ethernet: Wi-Fi access
    points commonly drop the AppleTalk multicast."""
    requested = requested or os.environ.get("CRH_INTERFACE")
    if requested:
        return requested
    wired = [(n, d) for n, d in hardware_ports()
             if not any(x in n.lower() for x in _NOT_ETHERNET)]
    active = [(n, d) for n, d in wired if interface_active(d)]
    if not active:
        raise RuntimeError("no active wired Ethernet port found; connect one or choose an "
                           "interface with -i (or $CRH_INTERFACE)")
    return active[0][1]


class BPFDevice:
    def __init__(self, ifname, promisc=True, bpf_filter=None):
        self.ifname = ifname
        self.mac = interface_mac(ifname)
        self.fd = self._open()
        fcntl.ioctl(self.fd, BIOCSBLEN, struct.pack("I", 65536))
        fcntl.ioctl(self.fd, BIOCSETIF, struct.pack("16s16x", ifname.encode()))
        fcntl.ioctl(self.fd, BIOCIMMEDIATE, struct.pack("I", 1))
        fcntl.ioctl(self.fd, BIOCSHDRCMPLT, struct.pack("I", 1))
        fcntl.ioctl(self.fd, BIOCSSEESENT, struct.pack("I", 0))
        n, raw = bpf_filter or _ethertalk_filter()
        self._insns = ctypes.create_string_buffer(raw, len(raw))
        fcntl.ioctl(self.fd, BIOCSETF, struct.pack("I4xQ", n, ctypes.addressof(self._insns)))
        if promisc:
            # needed to see the AppleTalk multicast 09:00:07:FF:FF:FF
            fcntl.ioctl(self.fd, BIOCPROMISC)
        self.blen = struct.unpack("I", fcntl.ioctl(self.fd, BIOCGBLEN, struct.pack("I", 0)))[0]

    @staticmethod
    def _open():
        for i in range(256):
            try:
                return os.open(f"/dev/bpf{i}", os.O_RDWR)
            except FileNotFoundError:
                break
            except PermissionError:
                raise RuntimeError(
                    "no permission to open /dev/bpf*. Install Wireshark's ChmodBPF (it adds "
                    "the access_bpf group) and make sure you are in that group, or run with sudo")
            except OSError as e:
                if e.errno == 16:  # EBUSY
                    continue
                raise
        raise RuntimeError("no free /dev/bpf device")

    def close(self):
        os.close(self.fd)

    def send(self, frame):
        if len(frame) < 60:
            frame = frame + bytes(60 - len(frame))
        os.write(self.fd, frame)

    def recv(self, timeout):
        """Return a list of raw frames received within `timeout` seconds (may be empty)."""
        r, _, _ = select.select([self.fd], [], [], max(timeout, 0))
        if not r:
            return []
        buf = os.read(self.fd, self.blen)
        frames = []
        off = 0
        while off + 18 <= len(buf):
            _sec, _usec, caplen, _datalen, hdrlen = struct.unpack_from("=iiIIH", buf, off)
            frames.append(buf[off + hdrlen: off + hdrlen + caplen])
            off += (hdrlen + caplen + 3) & ~3
        return frames
