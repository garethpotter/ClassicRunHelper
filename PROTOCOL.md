# ClassicRunHelper protocol (version 4)

Transport: AppleTalk ATP, at-least-once transactions (no XO). All integers big-endian.
The ATP user bytes of a request carry a four-character command code.

## Discovery

The receiver on the classic Mac registers the NBP name `<Chooser name>:CRHelper@*`
on its ATP responder socket.

## Host → receiver

### `PING`
Request data: none.
Response (1 packet): user bytes = 0, data:

| off | size | field |
|----:|-----:|-------|
| 0 | 2 | protocol version (4) |
| 2 | 1 | state: 0 idle, 1 receiving, 2 finishing, 3 running an application |
| 3 | 1 | 0 |
| 4 | 4 | free bytes in the system heap |
| 8 | 4 | current job id |
| 12 | 4 | bytes received for current job |
| 16 | 4 | total bytes of current job |
| 20 | 4 | largest free block in the system heap (v2) |
| 24 | 1+n | name of the running application when state is 3, else empty (v2) |

Version 1 replies stop after offset 20 and use FreeMem() of the current heap.

### `PUSH`
Starts a job. The receiver then pulls the file from the *source address of this
request* (so the host must answer `READ` requests on the socket it sent `PUSH` from).

| off | size | field |
|----:|-----:|-------|
| 0 | 4 | job id (non-zero) |
| 4 | 4 | data fork length |
| 8 | 4 | resource fork length |
| 12 | 4 | file type |
| 16 | 4 | creator |
| 20 | 2 | Finder flags |
| 22 | 1 | options: bit 0 = launch when done |
| 23 | 1+n | file name (Pascal string, ≤ 31) |

Response user bytes = status:

| value | meaning |
|------:|---------|
| 0 | accepted; the receiver starts sending `READ`s |
| 1 | busy: receiving another file (or about to launch one); try again later |
| 2 | busy: an application is running (System 6: anything but the Finder; System 7: an application from the receiver's folder); try again later |
| < 0 | OSErr: refused (bad name, disk full, file in use, ...) |

A `PUSH` repeating the job id of the current or just-finished job is
re-acknowledged with 0 (a retransmission). Version 1 receivers never answer
busy: a new `PUSH` aborts the job in progress.

## Receiver → host

### `READ`
| off | size | field |
|----:|-----:|-------|
| 0 | 4 | job id |
| 4 | 1 | fork (0 data, 1 resource) |
| 5 | 1 | 0 |
| 6 | 4 | offset |
| 10 | 2 | length (≤ 4624) |

Response: ⌈length/578⌉ packets of 578 bytes (the last may be shorter), EOM on the
last. User bytes of packet 0 = status (0 ok, non-zero = unknown job, receiver aborts).

### `DONE`
| off | size | field |
|----:|-----:|-------|
| 0 | 4 | job id |
| 4 | 2 | OSErr result |
| 6 | 4 | bytes written |

Response: 1 empty packet. If the result is 0 and the launch option was set, the
receiver launches the file after this transaction (whether or not it is answered).
The INIT only launches when its "Launch received applications" setting is on and
the Finder is the current application.

The receiver keeps two `READ`s in flight, so `READ`s for different offsets can
arrive interleaved and must be answered independently.

## Reading files back (host → receiver)

All of these work only inside the receiver's folder and take plain file names (no
colons). They are refused with status 1 (busy) while a file is being received, but
work while an application is running. Response user bytes of the first packet =
status (0, 1 = busy, or a negative OSErr such as -43 file not found).

### `LIST`
Request: u16 start index (1-based). Response (up to 8 packets, concatenated):
u16 count, u16 next index (0 = no more), then `count` entries of: u32 data length,
u32 resource length, type, creator, u32 modification date (Mac seconds since
1904), Pascal-string name.

### `STAT`
Request: Pascal-string name. Response: u32 data length, u32 resource length,
type, creator, u16 Finder flags, u32 modification date.

### `FGET`
Request: u8 fork (0 data, 1 resource), u8 0, u32 offset, u16 length (≤ 4624),
Pascal-string name. Response: up to 8 packets of file data (shorter at end of
fork; empty past it). The file is opened read-only for each request, so a file
an application still has open can be read.

### `DELE`
Request: Pascal-string name. Response: status only.

### `LNCH` (version 4)
Launch an application that is already in the receiver's folder.
Request: Pascal-string name. Response user bytes = status:

| value | meaning |
|------:|---------|
| 0 | accepted; the receiver launches it on its next turn |
| 1, 2 | busy, as for `PUSH` |
| 3 | launching is switched off in the control panel |
| 4 | the file isn't an application (type `APPL`) |
| < 0 | OSErr, e.g. -43 file not found |

A version 3 receiver answers -50 (paramErr). Success means only that the launch
was queued: a launch that then fails (for example, not enough memory) is
reported in the control panel. The host can `PING` to see the application
running.
