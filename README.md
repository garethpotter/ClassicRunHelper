# ClassicRunHelper

Push programs from a modern Mac to a 68k Mac running System 6 or 7 over AppleTalk,
run them there, and fetch files (logs, screenshots, output) back. It's meant for
development: build with [Retro68](https://github.com/autc04/Retro68), then send
the build to real hardware and run it with one command.

```sh
python3 host/crh.py push build/MyApp.APPL        # copy it over and launch it
python3 host/crh.py get "MyApp Log" --text       # bring its log back
```

It has two parts:

- **`host/`**: a command-line tool for macOS. It speaks EtherTalk (AppleTalk over
  Ethernet) itself through BPF, so it needs no AppleTalk support from macOS (which
  dropped it in 10.6). It is pure Python 3 standard library.
- **`mac/`**: the receiver for the classic Mac. **ClassicRunHelper** is a control panel
  (cdev) with a built-in INIT that listens in the background on System 6. On
  System 7, **CRH Background**, a background-only application, does the listening and
  the control panel shows its status. **CRH Receiver** is the same receiver as an
  ordinary application, for testing.

[PROTOCOL.md](PROTOCOL.md) describes the wire protocol: NBP for discovery, and
ATP transactions in which the classic Mac pulls files from the host.

## Requirements

- **Modern Mac:** macOS with Python 3.8 or later, and a **wired Ethernet** port on
  the same network as the classic Mac's AppleTalk. Wi-Fi generally doesn't work,
  because access points tend to drop the AppleTalk multicast.
- **BPF access** for sending and receiving raw Ethernet frames. Installing
  [Wireshark](https://www.wireshark.org)'s *ChmodBPF* adds an `access_bpf` group;
  make sure your user is in it. Otherwise, run the tool with `sudo`.
- **Classic Mac:** AppleTalk active in the Chooser, and reachable from Ethernet. A
  LocalTalk-only Mac needs a LocalTalk-to-EtherTalk bridge (developed with an
  AsantéTalk). An Ethernet-equipped Mac using EtherTalk Phase 2 should work directly.
- Tested on a Mac Plus with System 6.0.7, **without MultiFinder**. System 7 support
  is new and not yet tested on hardware; see [Limitations](#limitations).

## Installing the receiver

Build it (see [Building](#building)), or for a quick start copy
`CRH Receiver` to the classic Mac and run it. For everyday use, put
**ClassicRunHelper** in the System Folder and restart (on System 6, use
`ClassicRunHelper-System6.bin`, whose icon suits that system). Its icon appears during
startup (crossed out if listening is switched off). From then on it listens
whenever AppleTalk is active:

- Received files go in the **CRH Files** folder at the root of the startup disk.
  Received applications run from there, so data files pushed alongside them can be
  found.
- Without MultiFinder a launch replaces the current application, so received
  applications are launched **only while the Finder is the current application**.
  While anything else is running, pushes are refused as busy, and the host tool waits
  until you quit back to the Finder.
- The control panel shows the status and has two switches: *Listen over
  AppleTalk* and *Launch received applications*.

![The ClassicRunHelper control panel on a Mac Plus running System 6.0.7](docs/control-panel.png)

### System 7

Install the **ClassicRunHelper** control panel as above (in the Control Panels
folder), and put **CRH Background** (`CRHBackground.bin`) in the **Startup Items**
folder, then restart. CRH Background has no windows or menus; the control panel
shows whether it's running, and its switches work as before. Without the control
panel, CRH Background still runs, with listening and launching on.

- Received applications launch alongside whatever is running, from any application.
- A push is refused as busy while **an application from the CRH Files folder** is
  running, because that file, or a data file beside it, may be the one being
  replaced. Quit it and the waiting push goes ahead. `get`, `ls` and `rm` work at
  any time.
- On System 7, CRH Background launches applications with the *minimum* memory size
  from their `SIZE` resource, so make sure that is big enough. (Without MultiFinder, System 6
  ignores this and hands the application all free memory.)
- CRH Background only runs when the front application gives time to others. An
  application that never calls `WaitNextEvent` stops the receiver until it quits.

## Using the host tool

```sh
python3 host/crh.py push FILE... [--no-launch] [--as NAME] [-w SECONDS]
python3 host/crh.py get NAME... [-o PATH|-] [--text | --macbinary]
python3 host/crh.py ls
python3 host/crh.py rm NAME...
python3 host/crh.py run NAME
python3 host/crh.py ping
python3 host/crh.py macs
```

- **push** copies files over, replacing files with the same name, then launches the
  **last application** in the list. A `FILE` is MacBinary (`Foo.bin`) or a native
  macOS file with its resource fork and Finder info. That includes Retro68's
  `Foo.APPL`, which arrives as `Foo`.
- **get** fetches files. By default it writes a native macOS file with its resource
  fork and type/creator, into the current directory or `-o`.
  - `--text` converts the data fork from Mac Roman with CR line endings to UTF-8 with LF.
  - `-o -` writes the data fork to stdout.
  - `--macbinary` writes a `.bin` file.
- **ls** lists the folder: type, creator, data and resource sizes, date, name.
- **rm** deletes files.
- **run** launches an application that's already in the folder, for example to
  run a build again without sending it. It waits while the Mac is busy, as
  `push` does, then checks that the application is running.
- **ping** shows the receiver's state, free system heap, and the running application.
- **macs** lists every classic Mac running a receiver, with its address and state.

The tool finds the receiver by its AppleTalk name, `<Chooser name>:CRHelper`.
With one classic Mac on the network, that's all there is to it.

### Several classic Macs

Each Mac needs its own name in the Chooser. If two have the same name, the second
one to start can't register it, and its control panel says that another Mac is
already using the name.

Choose a Mac with `-n NAME` (its Chooser name; case doesn't matter), or set
`CRH_NAME` so that every command uses it. When more than one receiver answers and
no name is given, the tool lists them and stops with exit code 5 rather than
guess.

It uses the first active wired Ethernet port. To choose another, use
`-i INTERFACE` or set `CRH_INTERFACE`.

Every command waits up to `-w` seconds (default 600) while the classic Mac is busy or
can't be found. `push` and `run` also wait while an application is running; `get`, `ls` and
`rm` work at any time, but the receiver only answers when the running application
lets it (when it calls `GetNextEvent` or `WaitNextEvent`): a request that gets no
reply is given up after about 6 seconds, so for an application that checks
events less often, give `-r SECONDS` (`--reply-wait`), e.g. `-r 20`. Results go to stdout; progress and status messages go to
stderr. This makes the tool easy to script, or to hand to a coding agent:

| exit code | meaning |
| --------: | ------- |
| 0 | success |
| 1 | error on this side (bad file, network or protocol failure) |
| 2 | no receiver found within `--wait` |
| 3 | the classic Mac stayed busy for the whole `--wait` |
| 4 | the classic Mac reported an error (file not found, disk full, file in use, ...) |
| 5 | several classic Macs answered and none was chosen with `-n` or `CRH_NAME` |

A typical loop for something that needs a data file beside it:

```sh
python3 host/crh.py push "Game ROM" --no-launch      # once; it stays beside the app
python3 host/crh.py push build/Game.APPL             # after each build
python3 host/crh.py get "Game Log" --text -o game-log.txt
```

`sniff` and `lookup` are for troubleshooting: they show the EtherTalk traffic on
the wire and every NBP name on the network.

**AsantéTalk in Phase 1.** The tool speaks EtherTalk Phase 2 only. An AsantéTalk
picks Phase 1 or Phase 2 when it powers on, apparently from what it hears on the
Ethernet. In Phase 1, the Macs behind it still see each other, and can see Macs behind other bridges, but the tool sees nothing. When no receiver is found (and after every `lookup`), the tool listens for Phase 1 traffic and says so if it finds any.
To fix it, switch the bridges off, keep Phase 2 traffic going from the host, and switch them back on one at a time:

```sh
while true; do python3 host/crh.py lookup -t 1 --no-phase1-check; done
```

The `--no-phase1-check` flag matters here: without it, each lookup also sends a
Phase 1 probe.

### Speed

On a Mac Plus behind an AsantéTalk bridge, the network runs at about 19 KB/s,
which is close to what LocalTalk can carry. The receiver keeps two requests in
flight. In practice the classic Mac's disk is often the limit: the receiver flushes
the volume before reporting success, so that a crashing test build can't leave it
damaged.

## Limitations

- Developed and tested on System 6.0.7 without MultiFinder. The System 6 receiver
  uses the `_Launch` call, which replaces the running application; System 6 with
  MultiFinder isn't supported. System 7 uses CRH Background (System 7.0 or later),
  which hasn't been tested on hardware yet.
- Files go in one fixed folder. Names are plain file names (no paths), up to 31
  characters.
- There's no authentication. Anyone on the AppleTalk network can push and run code,
  so use it on a network you trust, and switch listening off in the control panel
  when you don't need it.

## Building

The classic Mac side needs a Retro68 toolchain:

```sh
cd mac
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=<retro68-build>/toolchain/m68k-apple-macos/cmake/retro68.toolchain.cmake
cmake --build build
```

This produces, all as MacBinary:

- `build/ClassicRunHelper.bin`: the control panel with its INIT, with a System 7
  style icon
- `build/ClassicRunHelper-System6.bin`: the same, with a System 6 style icon (the
  two differ only in the icon)
- `build/CRHBackground.bin`: the System 7 background receiver
- `build/CRHReceiver.bin`: the test application

## Licence

MIT; see [LICENSE](LICENSE). This covers everything except the third-party file
listed below.

## Credits

- `mac/src/ShowInitIcon.c`/`.h`: Peter N. Lewis, Jim Walker and François Pottier's
  ShowInitIcon (1995), freely distributed for INIT authors, via Retro68's
  SystemExtension sample. It is not covered by the MIT licence.
- Built with Retro68 by Wolfgang Thaller.
