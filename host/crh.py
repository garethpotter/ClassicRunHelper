#!/usr/bin/env python3
"""ClassicRunHelper host tool.

  crh.py sniff  [-t SECONDS]                show EtherTalk traffic
  crh.py lookup [PATTERN]                   NBP lookup, e.g. "=:=@*" (default); also
                                            warns about EtherTalk Phase 1 devices
  crh.py ping                               query the receiver on the classic Mac
  crh.py push FILE... [--no-launch] [-w S]  send files, then launch the last application
  crh.py ls                                 list the receiver's folder
  crh.py get NAME... [-o PATH] [--text|--macbinary]   fetch files
  crh.py rm NAME...                         delete files
  crh.py run NAME                           launch an application already on the Mac
  crh.py macs                               list the classic Macs running a receiver

All commands take -i INTERFACE (default: $CRH_INTERFACE, else the first active
wired Ethernet port; Wi-Fi usually doesn't pass AppleTalk). Commands that talk
to a receiver take -n NAME, the classic Mac's Chooser name (default: $CRH_NAME).
Without a name they refuse to guess when more than one Mac answers.

Exit codes: 0 ok, 1 error, 2 receiver not found, 3 Mac still busy after --wait,
            4 the Mac reported an error, 5 several receivers and no -n.
"""

import argparse
import os
import struct
import subprocess
import sys
import time

import atalk.atp
from atalk.atp import ATPEndpoint
from atalk.bpf import BPFDevice, choose_interface, interface_active, is_wireless
from atalk.ethertalk import EtherTalkNode, describe
from atalk.phase1 import device_name, phase1_filter_device, phase1_hint
from crhproto import (NBP_TYPE, Busy, MacError, MacFile, delete_file, find_receivers, get_file,
                      launch, list_files, ping, push, to_macbinary)



def cmd_sniff(args):
    dev = BPFDevice(args.interface)
    p1 = phase1_filter_device(args.interface)
    print(f"sniffing EtherTalk on {args.interface} for {args.time}s ...")
    end = time.monotonic() + args.time
    count, p1_seen = 0, {}
    try:
        while time.monotonic() < end:
            for f in dev.recv(min(0.1, end - time.monotonic())):
                count += 1
                print(f"{time.strftime('%H:%M:%S')} {describe(f)}")
            for f in p1.recv(0):
                p1_seen[f[6:12]] = p1_seen.get(f[6:12], 0) + 1
    except KeyboardInterrupt:
        pass
    finally:
        p1.close()
    print(f"{count} frames")
    if p1_seen:
        who = ", ".join(f"{device_name(m)} ({n})" for m, n in sorted(p1_seen.items()))
        print(f"also {sum(p1_seen.values())} EtherTalk Phase 1 frames, not shown, from: {who}")
        print(f"crh.py only speaks Phase 2; see `{prog()} lookup` for how to fix that")


def parse_entity(s):
    obj, _, rest = s.partition(":")
    typ, _, zone = rest.partition("@")
    return obj or "=", typ or "=", zone or "*"


def cmd_lookup(args):
    node = EtherTalkNode(args.interface, verbose=args.verbose)
    try:
        node.acquire_address()
        print(f"our address: {node.net}.{node.node}")
        obj, typ, zone = parse_entity(args.pattern)
        results = node.nbp_lookup(obj, typ, zone, timeout=args.time)
        if not results:
            print("no NBP replies")
        for (o, t, z), (net, nd, sock) in sorted(results.items()):
            print(f"{o}:{t}@{z}  ->  {net}.{nd}:{sock}")
    finally:
        node.close()
    # Phase 2 devices can answer while bridged Macs sit unseen in Phase 1, so check
    # unless told not to (the fix-it loop must not send Phase 1 probes at booting bridges)
    if not args.no_phase1_check:
        check_phase1(args)


EXIT_OK, EXIT_ERROR, EXIT_NOT_FOUND, EXIT_BUSY, EXIT_MAC_ERROR, EXIT_AMBIGUOUS = 0, 1, 2, 3, 4, 5


class Fail(Exception):
    def __init__(self, code, msg):
        super().__init__(msg)
        self.code = code


def say(msg):
    """Progress and status messages go to stderr, so stdout carries only results."""
    print(msg, file=sys.stderr, flush=True)


def prog():
    return f"python3 {sys.argv[0]}"


def check_phase1(args):
    """If anything on the network is using EtherTalk Phase 1 (typically an AsantéTalk
    that powered up in the wrong mode), explain on stderr. Never fails the command."""
    try:
        hint = phase1_hint(args.interface, lookup_cmd=f"{prog()} lookup -i {args.interface} -t 1 --no-phase1-check")
    except (OSError, RuntimeError) as e:
        if getattr(args, "verbose", False):
            say(f"(couldn't check for Phase 1 devices: {e})")
        return
    if hint:
        say(hint)


class Session:
    """Our EtherTalk node plus the receiver we talk to."""

    def __init__(self, args):
        self.args = args
        self.node = EtherTalkNode(args.interface, verbose=args.verbose)
        self.node.acquire_address()
        self.ep = ATPEndpoint(self.node)
        self.dst = None
        self.obj = None
        self.checked_phase1 = False

    def find(self):
        found = find_receivers(self.node, self.args.name)
        if not found:
            self.dst = None
            return False
        if len(found) > 1:
            names = ", ".join(repr(o) for (o, _t, _z) in sorted(found))
            raise Fail(EXIT_AMBIGUOUS, f"several receivers found ({names}); choose one with "
                                       f"-n NAME or $CRH_NAME")
        (self.obj, _t, _z), self.dst = next(iter(found.items()))
        # stick to this Mac if we have to look it up again (after it restarts, say)
        self.args.name = self.obj
        return True

    def wait_until_free(self, deadline, allow_running=False):
        """Return the receiver's PING info once it is idle (or, with allow_running,
        merely not receiving); raise Fail on timeout."""
        last = None
        while True:
            if self.dst is None and not self.find():
                status = f"no receiver found ({self.args.name}:{NBP_TYPE}@*)"
                info = None
                if not self.checked_phase1:
                    self.checked_phase1 = True
                    check_phase1(self.args)
            else:
                try:
                    info = ping(self.ep, self.dst)
                except TimeoutError:
                    # registered but not answering: the Mac may be busy with something
                    # that doesn't let the receiver run; look it up afresh next time
                    self.dst = None
                    info = {}
                    status = f"{self.obj} isn't answering (busy?)"
                else:
                    if info["state"] == "idle" or (allow_running and info["state"] == "running"):
                        return info
                    status = describe_busy(info)
            if time.monotonic() >= deadline:
                code = EXIT_NOT_FOUND if info is None else EXIT_BUSY
                raise Fail(code, f"gave up waiting: {status}")
            if status != last:
                say(f"waiting: {status}")
                last = status
            self.node.pump(min(2.0, max(deadline - time.monotonic(), 0)))

    def close(self):
        self.node.close()


def retry_busy(sess, deadline, fn):
    """Run fn(), waiting out 'receiving' busy replies until the deadline."""
    while True:
        try:
            return fn()
        except Busy as b:
            say(f"receiver busy: {b}")
            sess.wait_until_free(deadline, allow_running=True)


def open_session(args):
    sess = Session(args)
    sess.wait_until_free(time.monotonic() + args.wait, allow_running=True)
    return sess


def ostype_str(code):
    """A four-character code for display; unprintable bytes (often NULs) become '.'."""
    return "".join(ch if ch.isprintable() else "." for ch in code.decode("mac_roman"))


def cmd_ls(args):
    sess = open_session(args)
    deadline = time.monotonic() + args.wait
    try:
        files = retry_busy(sess, deadline, lambda: list_files(sess.ep, sess.dst))
        for name, ftype, creator, dlen, rlen, mtime in files:
            when = time.strftime("%Y-%m-%d %H:%M", time.gmtime(mtime))
            print(f"{ostype_str(ftype)} {ostype_str(creator)} {dlen:9} {rlen:9}  {when}  {name}")
    finally:
        sess.close()


def _local_name(mac_name):
    return mac_name.replace("/", ":")


def write_native(path, mf):
    """Write a Mac file as a macOS file, keeping its resource fork and type/creator."""
    with open(path, "wb") as f:
        f.write(mf.data)
    if mf.rsrc:
        with open(os.path.join(path, "..namedfork", "rsrc"), "wb") as f:
            f.write(mf.rsrc)
    if mf.type != b"\0\0\0\0" or mf.creator != b"\0\0\0\0":
        finfo = mf.type + mf.creator + struct.pack(">H", mf.flags & ~0x0100) + bytes(22)
        subprocess.run(["xattr", "-wx", "com.apple.FinderInfo", finfo.hex(), path], check=True)


def cmd_get(args):
    sess = open_session(args)
    deadline = time.monotonic() + args.wait
    tty = sys.stderr.isatty()
    try:
        for name in args.names:
            def progress(done, tot):
                if tty:
                    print(f"\r  {done}/{tot} bytes", end="", file=sys.stderr, flush=True)
            t = time.monotonic()
            try:
                mf = retry_busy(sess, deadline, lambda: get_file(sess.ep, sess.dst, name, progress))
            except MacError as e:
                raise Fail(EXIT_MAC_ERROR, str(e))
            if tty:
                print(file=sys.stderr)
            secs = time.monotonic() - t
            size = len(mf.data) + len(mf.rsrc)

            if args.output == "-":
                data = mf.data
                if args.text:
                    data = data.decode("mac_roman").replace("\r", "\n").encode()
                sys.stdout.buffer.write(data)
                sys.stdout.flush()
            else:
                out = args.output or "."
                path = os.path.join(out, _local_name(name)) if os.path.isdir(out) else out
                if args.macbinary:
                    path = path if path != os.path.join(out, _local_name(name)) else path + ".bin"
                    with open(path, "wb") as f:
                        f.write(to_macbinary(mf))
                elif args.text:
                    with open(path, "w", encoding="utf-8", newline="") as f:
                        f.write(mf.data.decode("mac_roman").replace("\r", "\n"))
                else:
                    write_native(path, mf)
                say(f"{name}: {size} bytes in {secs:.1f}s -> {path}")
    finally:
        sess.close()


def cmd_rm(args):
    sess = open_session(args)
    deadline = time.monotonic() + args.wait
    try:
        for name in args.names:
            try:
                retry_busy(sess, deadline, lambda: delete_file(sess.ep, sess.dst, name))
            except MacError as e:
                raise Fail(EXIT_MAC_ERROR, str(e))
            say(f"deleted {name}")
    finally:
        sess.close()


def cmd_run(args):
    sess = Session(args)
    deadline = time.monotonic() + args.wait
    try:
        sess.wait_until_free(deadline)
        while True:
            try:
                launch(sess.ep, sess.dst, args.name_to_run)
                break
            except Busy as b:
                say(f"receiver busy: {b}")
                sess.wait_until_free(deadline)
            except MacError as e:
                raise Fail(EXIT_MAC_ERROR, str(e))
        say(f"launching {args.name_to_run!r} on {sess.obj}")
        # The launch happens on the Mac's next turn; confirm it if we can. A short
        # test run may already have finished, so not seeing it isn't an error.
        end = time.monotonic() + 10
        while time.monotonic() < end:
            sess.node.pump(1.0)
            try:
                info = ping(sess.ep, sess.dst)
            except TimeoutError:
                continue                # busy starting the app
            if info["state"] == "running" and info.get("app", "").lower() == args.name_to_run.lower():
                say(f"running {info['app']!r}")
                return
        say("not seen running yet (it may have finished already, or failed to start: "
            "see the control panel on the Mac)")
    finally:
        sess.close()


def describe_busy(info):
    if info["state"] == "running":
        return f"Mac is running {info.get('app') or 'an application'}"
    if info["state"] in ("receiving", "finishing"):
        return f"receiving another file ({info['done']}/{info['total']} bytes)"
    return info["state"]


def cmd_ping(args):
    sess = Session(args)
    try:
        if not sess.find():
            check_phase1(args)
            raise Fail(EXIT_NOT_FOUND, f"no receiver found ({args.name}:{NBP_TYPE}@*) - is it running on the Mac?")
        t = time.monotonic()
        info = ping(sess.ep, sess.dst)
        ms = (time.monotonic() - t) * 1000
        say(f"{sess.obj} at {sess.dst[0]}.{sess.dst[1]}:{sess.dst[2]}  ({ms:.0f} ms)")
        for k, v in info.items():
            say(f"  {k}: {v}")
    finally:
        sess.close()


def cmd_macs(args):
    node = EtherTalkNode(args.interface, verbose=args.verbose)
    try:
        node.acquire_address()
        found = find_receivers(node)
        if not found:
            check_phase1(args)
            raise Fail(EXIT_NOT_FOUND, f"no receivers found (=:{NBP_TYPE}@*)")
        ep = ATPEndpoint(node)
        for (obj, _t, _z), dst in sorted(found.items(), key=lambda kv: kv[0][0].lower()):
            try:
                info = ping(ep, dst)
                state = describe_busy(info) if info["state"] != "idle" else "idle"
            except TimeoutError:
                state = "no reply"
            print(f"{obj}\t{dst[0]}.{dst[1]}\t{state}")
    finally:
        node.close()


def cmd_push(args):
    files = [MacFile.load(p) for p in args.files]
    if args.as_name:
        if len(files) != 1:
            raise Fail(EXIT_ERROR, "--as only works with a single file")
        files[0].name = args.as_name
    for mf in files:
        if not 1 <= len(mf.name.encode("mac_roman")) <= 31 or ":" in mf.name:
            raise Fail(EXIT_ERROR, f"bad Mac file name {mf.name!r} (1-31 characters, no colon)")
    # launch the last application in the list, unless told not to
    launch_idx = None
    if not args.no_launch:
        apps = [i for i, mf in enumerate(files) if mf.is_app]
        launch_idx = apps[-1] if apps else None

    sess = Session(args)
    deadline = time.monotonic() + args.wait
    tty = sys.stdout.isatty()
    try:
        sess.wait_until_free(deadline)
        say(f"receiver: {sess.obj} at {sess.dst[0]}.{sess.dst[1]}")
        for i, mf in enumerate(files):
            launch = i == launch_idx
            say(f"sending {mf.describe()}" + (" and launching it" if launch else ""))

            def progress(done, tot):
                if tty:
                    print(f"\r  {done}/{tot} bytes ({100 * done // max(tot, 1)}%)", end="", flush=True)

            while True:
                try:
                    err, written, secs = push(sess.ep, sess.dst, mf, launch=launch, progress=progress)
                    break
                except Busy as b:
                    say(f"receiver busy: {b}")
                    sess.wait_until_free(deadline)
            if tty:
                print()
            if err:
                raise Fail(EXIT_MAC_ERROR, f"Mac reported error {err} writing {mf.name!r}")
            total = len(mf.data) + len(mf.rsrc)
            rate = total / secs / 1024 if secs else 0
            say(f"  {written} bytes in {secs:.1f}s ({rate:.1f} KB/s)")
        say("launched " + repr(files[launch_idx].name) if launch_idx is not None else "done (nothing launched)")
    except TimeoutError as e:
        raise Fail(EXIT_ERROR, str(e))
    finally:
        sess.close()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    s = sub.add_parser("sniff")
    s.add_argument("-t", "--time", type=float, default=20)
    s.set_defaults(func=cmd_sniff)

    lk = sub.add_parser("lookup")
    lk.add_argument("pattern", nargs="?", default="=:=@*")
    lk.add_argument("-t", "--time", type=float, default=4)
    lk.add_argument("-v", "--verbose", action="store_true")
    lk.add_argument("--no-phase1-check", action="store_true",
                    help="skip checking for (and probing) EtherTalk Phase 1 devices")
    lk.set_defaults(func=cmd_lookup)

    p = sub.add_parser("ping", help="query the receiver")
    p.set_defaults(func=cmd_ping)

    pu = sub.add_parser("push", help="send files and launch the last application")
    pu.add_argument("files", nargs="+", metavar="FILE",
                    help="MacBinary (.bin) or native macOS file (e.g. Retro68's Foo.APPL)")
    pu.add_argument("--as", dest="as_name", help="name to save it under on the Mac (single file)")
    pu.add_argument("--no-launch", action="store_true")
    pu.add_argument("-w", "--wait", type=float, default=600,
                    help="seconds to wait while the Mac is busy or the receiver is missing (default 600)")
    pu.set_defaults(func=cmd_push)

    ls = sub.add_parser("ls", help="list the files in the receiver's folder")
    ls.set_defaults(func=cmd_ls)

    g = sub.add_parser("get", help="fetch files from the receiver's folder")
    g.add_argument("names", nargs="+", metavar="NAME")
    g.add_argument("-o", "--output", help="output file or directory ('-' = stdout; default: current directory)")
    fmt = g.add_mutually_exclusive_group()
    fmt.add_argument("--text", action="store_true", help="data fork only, Mac Roman/CR -> UTF-8/LF")
    fmt.add_argument("--macbinary", action="store_true", help="write a MacBinary .bin with both forks")
    g.set_defaults(func=cmd_get)

    rm = sub.add_parser("rm", help="delete files from the receiver's folder")
    rm.add_argument("names", nargs="+", metavar="NAME")
    rm.set_defaults(func=cmd_rm)

    ru = sub.add_parser("run", help="launch an application already in the receiver's folder")
    ru.add_argument("name_to_run", metavar="NAME", help="the application's name on the Mac")
    ru.add_argument("-w", "--wait", type=float, default=600,
                    help="seconds to wait while the Mac is busy or the receiver is missing (default 600)")
    ru.set_defaults(func=cmd_run)

    mc = sub.add_parser("macs", help="list the classic Macs running a receiver, with their state")
    mc.add_argument("-v", "--verbose", action="store_true")
    mc.set_defaults(func=cmd_macs)

    for sp in (ls, g, rm):
        sp.add_argument("-w", "--wait", type=float, default=600,
                        help="seconds to wait while the receiver is busy or missing (default 600)")

    for sp in (s, lk, p, pu, ls, g, rm, mc, ru):
        sp.add_argument("-i", "--interface",
                        help="network interface (default: $CRH_INTERFACE, else the first active wired Ethernet port)")
    for sp in (p, pu, ls, g, rm, ru):
        sp.add_argument("-n", "--name", default=os.environ.get("CRH_NAME") or "=",
                        help="the classic Mac's Chooser name (default: $CRH_NAME, else whichever "
                             "single receiver answers)")
        sp.add_argument("-v", "--verbose", action="store_true")
        sp.add_argument("-r", "--reply-wait", type=float, metavar="SECONDS",
                        help="keep asking this long for a reply (default about 6 s); "
                             "an application running on the Mac may let the receiver "
                             "answer only now and then")

    args = ap.parse_args()
    atalk.atp.REPLY_WAIT = getattr(args, "reply_wait", None)
    try:
        args.interface = choose_interface(args.interface)
        if not interface_active(args.interface):
            say(f"note: {args.interface} is not active (no link)")
        elif is_wireless(args.interface):
            say(f"note: {args.interface} is Wi-Fi; AppleTalk usually only works over wired Ethernet")
        args.func(args)
    except RuntimeError as e:
        print(f"crh: {e}", file=sys.stderr)
        return EXIT_ERROR
    except TimeoutError as e:
        print(f"crh: no reply from the classic Mac ({e})", file=sys.stderr)
        return EXIT_ERROR
    except Fail as f:
        print(f"crh: {f}", file=sys.stderr)
        return f.code
    except KeyboardInterrupt:
        return EXIT_ERROR
    return EXIT_OK


if __name__ == "__main__":
    sys.exit(main())
