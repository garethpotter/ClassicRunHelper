#include "crh_core.h"

#include <AppleTalk.h>
#include <Devices.h>
#include <Events.h>
#include <Files.h>
#include <MacMemory.h>
#include <OSUtils.h>
#include <Resources.h>
#include <TextUtils.h>
#include <stdarg.h>

#define kATPMax      578
#define kPacketsMax  8
#define kChunk       (kATPMax * kPacketsMax)
/* READ transactions kept in flight. Measured on the Plus behind an AsantéTalk:
 * 1 -> 15 KB/s, 2 -> 18 KB/s, 3 -> 19.5 KB/s; each costs 4.6 KB of system heap. */
#define kSlots       2
#define kProtoVer    4

/* status codes in response user bytes (positive = busy, try again; negative = OSErr) */
#define kStatusBusyReceiving 1
#define kStatusBusyApp       2
#define kStatusLaunchOff     3      /* LNCH: launching is switched off */
#define kStatusNotApp        4      /* LNCH: the file isn't an application */

#define FOURCC(a, b, c, d) (((long)(a) << 24) | ((long)(b) << 16) | ((long)(c) << 8) | (long)(d))
#define CMD_PING FOURCC('P', 'I', 'N', 'G')
#define CMD_PUSH FOURCC('P', 'U', 'S', 'H')
#define CMD_READ FOURCC('R', 'E', 'A', 'D')
#define CMD_DONE FOURCC('D', 'O', 'N', 'E')
#define CMD_LIST FOURCC('L', 'I', 'S', 'T')
#define CMD_STAT FOURCC('S', 'T', 'A', 'T')
#define CMD_FGET FOURCC('F', 'G', 'E', 'T')
#define CMD_DELE FOURCC('D', 'E', 'L', 'E')
#define CMD_LNCH FOURCC('L', 'N', 'C', 'H')

typedef struct {
    ATPParamBlock pb;
    BDSElement bds[kPacketsMax];
    unsigned char req[12];
    Ptr buf;
    short fork;
    long offset;
    short len;
    Boolean posted;
} PullSlot;

struct CRHState {
    CRHLogProc log;
    void *logRefCon;
    CRHBusyProc busyProc;
    void *busyRefCon;
    short vRefNum;
    long dirID;
    Str63 protectName;
    Str32 objName;

    unsigned char sock;
    Boolean registered;
    NamesTableEntry nte;            /* must not move: lives inside this Ptr block */

    /* listening for requests */
    ATPParamBlock getPB;
    Boolean getPosted;
    unsigned char reqBuf[kATPMax];

    /* sending responses (synchronous) */
    ATPParamBlock rspPB;
    BDSElement rspBDS[kPacketsMax];
    unsigned char rspBuf[64];

    /* current job */
    int state;
    long jobId;
    AddrBlock host;
    Str63 name;
    OSType type, creator;
    unsigned short fdFlags;
    Boolean launchAfter;
    long len[2];
    long got[2];
    short refNum[2];
    Boolean created;
    OSErr jobErr;
    short nextFork;                 /* where the next READ starts */
    long nextOff;
    PullSlot slot[kSlots];

    long lastJobId;                 /* finished job, to re-ack a retransmitted PUSH */
    unsigned long lastRequest;      /* TickCount of the last request served */
    Boolean launchPending;
    Boolean launchOff;              /* set by the caller: launching switched off */
};

/* ------------------------------------------------------------------ helpers */

static void put32(unsigned char *p, long v)
{
    p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}
static void put16(unsigned char *p, short v) { p[0] = v >> 8; p[1] = v; }
static long get32(const unsigned char *p)
{
    return ((long)p[0] << 24) | ((long)p[1] << 16) | ((long)p[2] << 8) | p[3];
}
static short get16(const unsigned char *p) { return (short)((p[0] << 8) | p[1]); }

static void Zero(void *p, long n)
{
    char *c = (char *)p;
    while (n-- > 0) *c++ = 0;
}

/* Tiny formatter: %s (C string), %p (Pascal string), %d (long), %e (OSErr) */
static void Log(CRHState *s, const char *fmt, ...)
{
    char buf[128];
    char *o = buf, *end = buf + sizeof buf - 1;
    va_list ap;

    if (!s->log)
        return;
    va_start(ap, fmt);
    while (*fmt && o < end) {
        if (*fmt != '%') { *o++ = *fmt++; continue; }
        fmt++;
        if (*fmt == 's') {
            const char *a = va_arg(ap, const char *);
            while (*a && o < end) *o++ = *a++;
        } else if (*fmt == 'p') {
            const unsigned char *a = va_arg(ap, const unsigned char *);
            int i;
            for (i = 1; i <= a[0] && o < end; i++) *o++ = a[i];
        } else if (*fmt == 'd' || *fmt == 'e') {
            long v = va_arg(ap, long);
            char tmp[12];
            int n = 0;
            if (*fmt == 'e') v = (short)v;
            if (v < 0) { if (o < end) *o++ = '-'; v = -v; }
            do { tmp[n++] = '0' + v % 10; v /= 10; } while (v && n < 11);
            while (n && o < end) *o++ = tmp[--n];
        }
        fmt++;
    }
    va_end(ap);
    *o = 0;
    s->log(s->logRefCon, buf);
}

/* Copy a Pascal file name out of a request; false if it isn't a plain name. */
static Boolean GetName(const unsigned char *src, short avail, Str63 out)
{
    int i;
    if (avail < 1 || src[0] == 0 || src[0] > 31 || src[0] + 1 > avail)
        return false;
    for (i = 1; i <= src[0]; i++)
        if (src[i] == ':')
            return false;
    BlockMove(src, out, src[0] + 1);
    return true;
}

static Boolean SameName(ConstStr63Param a, ConstStr63Param b)
{
    return a[0] && EqualString(a, b, false, true);
}

/* -------------------------------------------------------------- ATP plumbing */

static void PostGet(CRHState *s)
{
    Zero(&s->getPB, sizeof s->getPB);
    s->getPB.OTH1.atpSocket = s->sock;
    s->getPB.OTH1.reqLength = kATPMax;
    s->getPB.OTH1.reqPointer = s->reqBuf;
    s->getPosted = (PGetRequest(&s->getPB, true) == noErr);
}

/* Send `len` bytes from `data` as up to 8 response packets; `status` goes in
 * the user bytes of the first. */
static OSErr RespondData(CRHState *s, const AddrBlock *to, short tid, long status,
                         const void *data, short len)
{
    ATPParamBlock *pb = &s->rspPB;
    short n = len ? (len + kATPMax - 1) / kATPMax : 1;
    short i;

    for (i = 0; i < n; i++) {
        short this = len - i * kATPMax;
        if (this > kATPMax) this = kATPMax;
        if (this < 0) this = 0;
        s->rspBDS[i].buffSize = this;
        s->rspBDS[i].buffPtr = (Ptr)data + i * kATPMax;
        s->rspBDS[i].dataSize = this;
        s->rspBDS[i].userBytes = i == 0 ? status : 0;
    }
    Zero(pb, sizeof *pb);
    pb->OTH1.atpSocket = s->sock;
    pb->OTH1.atpFlags = atpEOMvalue;
    pb->OTH1.addrBlock = *to;
    pb->OTH1.bdsPointer = s->rspBDS;
    pb->OTH1.u.numOfBuffs = n;
    pb->OTH2.bdsSize = n;
    pb->OTH2.transID = tid;
    return PSendResponse(pb, false);
}

static OSErr Respond(CRHState *s, const AddrBlock *to, short tid, long status,
                     const void *data, short len)
{
    if (len > (short)sizeof s->rspBuf) len = sizeof s->rspBuf;
    if (len) BlockMove(data, s->rspBuf, len);
    return RespondData(s, to, tid, status, s->rspBuf, len);
}

/* ------------------------------------------------------------- receive jobs */

static void CloseForks(CRHState *s)
{
    int i;
    for (i = 0; i < 2; i++) {
        if (s->refNum[i]) {
            FSClose(s->refNum[i]);
            s->refNum[i] = 0;
        }
    }
}

static void SendDone(CRHState *s, OSErr err)
{
    ATPParamBlock pb;
    BDSElement bds[1];
    unsigned char req[10], rsp[8];

    put32(req, s->jobId);
    put16(req + 4, err);
    put32(req + 6, s->got[0] + s->got[1]);
    bds[0].buffSize = sizeof rsp;
    bds[0].buffPtr = rsp;
    bds[0].dataSize = 0;
    bds[0].userBytes = 0;

    Zero(&pb, sizeof pb);
    pb.SREQ.userData = CMD_DONE;
    pb.SREQ.addrBlock = s->host;
    pb.SREQ.reqLength = sizeof req;
    pb.SREQ.reqPointer = req;
    pb.SREQ.bdsPointer = bds;
    pb.SREQ.numOfBuffs = 1;
    pb.SREQ.timeOutVal = 1;
    pb.SREQ.retryCount = 3;
    PSendRequest(&pb, false);
}

/* Called once no READ is in flight. */
static void FinishJob(CRHState *s, OSErr err)
{
    CloseForks(s);

    if (err == noErr) {
        FInfo fi;
        if ((err = HGetFInfo(s->vRefNum, s->dirID, s->name, &fi)) == noErr) {
            fi.fdType = s->type;
            fi.fdCreator = s->creator;
            /* clear "inited" so the Finder gives it a position in the window */
            fi.fdFlags = s->fdFlags & ~0x0100;
            fi.fdLocation.h = fi.fdLocation.v = 0;
            fi.fdFldr = 0;
            err = HSetFInfo(s->vRefNum, s->dirID, s->name, &fi);
        }
        /* a crashing test build must not leave the volume inconsistent */
        FlushVol(NULL, s->vRefNum);
    }
    if (err != noErr && s->created)
        HDelete(s->vRefNum, s->dirID, s->name);

    s->state = kCRHFinishing;
    SendDone(s, err);

    if (err == noErr) {
        Log(s, "Received %p (%d bytes)", s->name, s->got[0] + s->got[1]);
        s->launchPending = s->launchAfter && s->type == 'APPL';
    } else {
        Log(s, "Receiving %p failed, error %e", s->name, err);
    }
    s->state = kCRHIdle;
    s->lastJobId = s->jobId;
    s->jobId = 0;
}

static OSErr BeginJob(CRHState *s, const unsigned char *d, short len, const AddrBlock *from)
{
    OSErr err;

    if (len < 24 || !GetName(d + 23, len - 23, s->name))
        return bdNamErr;

    s->jobId = get32(d);
    s->len[0] = get32(d + 4);
    s->len[1] = get32(d + 8);
    s->type = get32(d + 12);
    s->creator = get32(d + 16);
    s->fdFlags = get16(d + 20);
    s->launchAfter = (d[22] & 1) != 0;
    s->host = *from;
    s->got[0] = s->got[1] = 0;
    s->nextFork = s->len[0] ? 0 : 1;
    s->nextOff = 0;
    s->jobErr = noErr;
    s->created = false;
    s->launchPending = false;

    if (SameName(s->name, s->protectName))
        return fBsyErr;

    err = HDelete(s->vRefNum, s->dirID, s->name);
    if (err != noErr && err != fnfErr)
        return err;
    if ((err = HCreate(s->vRefNum, s->dirID, s->name, s->creator, s->type)) != noErr)
        return err;
    s->created = true;
    if ((err = HOpen(s->vRefNum, s->dirID, s->name, fsRdWrPerm, &s->refNum[0])) != noErr)
        return err;
    if ((err = HOpenRF(s->vRefNum, s->dirID, s->name, fsRdWrPerm, &s->refNum[1])) != noErr)
        return err;
    /* reserve the space now so a full disk fails before any data moves */
    if ((err = SetEOF(s->refNum[0], s->len[0])) != noErr)
        return err;
    if ((err = SetEOF(s->refNum[1], s->len[1])) != noErr)
        return err;

    s->state = kCRHReceiving;
    Log(s, "Receiving %p (%d + %d bytes)", s->name, s->len[0], s->len[1]);
    return noErr;
}

static Boolean MoreToRequest(CRHState *s)
{
    return s->nextOff < s->len[s->nextFork];
}

static OSErr PostSlot(CRHState *s, PullSlot *p)
{
    long remaining = s->len[s->nextFork] - s->nextOff;
    short n = remaining > kChunk ? kChunk : (short)remaining;
    int i;

    p->fork = s->nextFork;
    p->offset = s->nextOff;
    p->len = n;
    s->nextOff += n;
    if (s->nextOff >= s->len[s->nextFork] && s->nextFork == 0) {
        s->nextFork = 1;
        s->nextOff = 0;
    }

    for (i = 0; i < kPacketsMax; i++) {
        p->bds[i].buffSize = kATPMax;
        p->bds[i].buffPtr = p->buf + i * kATPMax;
        p->bds[i].dataSize = 0;
        p->bds[i].userBytes = 0;
    }
    put32(p->req, s->jobId);
    p->req[4] = p->fork;
    p->req[5] = 0;
    put32(p->req + 6, p->offset);
    put16(p->req + 10, n);

    Zero(&p->pb, sizeof p->pb);
    p->pb.SREQ.userData = CMD_READ;
    p->pb.SREQ.addrBlock = s->host;
    p->pb.SREQ.reqLength = 12;
    p->pb.SREQ.reqPointer = p->req;
    p->pb.SREQ.bdsPointer = p->bds;
    p->pb.SREQ.numOfBuffs = (n + kATPMax - 1) / kATPMax;
    p->pb.SREQ.timeOutVal = 2;
    p->pb.SREQ.retryCount = 5;
    if (PSendRequest(&p->pb, true) != noErr)
        return p->pb.SREQ.ioResult ? p->pb.SREQ.ioResult : ioErr;
    p->posted = true;
    return noErr;
}

static OSErr SlotDone(CRHState *s, PullSlot *p)
{
    OSErr err = p->pb.SREQ.ioResult;
    long count = 0;
    int i, n;

    if (err != noErr)
        return err;
    n = p->pb.SREQ.numOfResps;
    if (n == 0 || p->bds[0].userBytes != 0)
        return ioErr;
    for (i = 0; i < n; i++)
        count += p->bds[i].dataSize;
    if (count != p->len)
        return ioErr;
    if ((err = SetFPos(s->refNum[p->fork], fsFromStart, p->offset)) != noErr)
        return err;
    if ((err = FSWrite(s->refNum[p->fork], &count, p->buf)) != noErr)
        return err;
    s->got[p->fork] += count;
    return noErr;
}

static void PumpJob(CRHState *s)
{
    int i;
    Boolean busy = false;

    if (s->state != kCRHReceiving)
        return;
    for (i = 0; i < kSlots; i++) {
        PullSlot *p = &s->slot[i];
        if (p->posted && p->pb.SREQ.ioResult <= 0) {
            OSErr err;
            p->posted = false;
            err = SlotDone(s, p);
            if (s->jobErr == noErr)
                s->jobErr = err;
        }
    }
    for (i = 0; i < kSlots; i++) {
        PullSlot *p = &s->slot[i];
        if (!p->posted && s->jobErr == noErr && MoreToRequest(s))
            s->jobErr = PostSlot(s, p);
        busy |= p->posted;
    }
    if (!busy)
        FinishJob(s, s->jobErr);
}

static void AbortJob(CRHState *s)
{
    int i;
    if (s->state != kCRHReceiving)
        return;
    s->jobErr = userCanceledErr;
    for (i = 0; i < kSlots; i++)
        while (s->slot[i].posted && s->slot[i].pb.SREQ.ioResult > 0)
            ;   /* old ATP can't cancel a request; it times out within ~12 s */
    for (i = 0; i < kSlots; i++)
        s->slot[i].posted = false;
    FinishJob(s, userCanceledErr);
}

/* ------------------------------------------------------- file access (reads) */

static OSErr GetFileInfo(CRHState *s, ConstStr63Param name, short index, Str63 nameOut,
                         HParamBlockRec *pb)
{
    Zero(pb, sizeof *pb);
    if (nameOut) {
        nameOut[0] = 0;
        pb->fileParam.ioNamePtr = nameOut;
    } else {
        pb->fileParam.ioNamePtr = (StringPtr)name;
    }
    pb->fileParam.ioVRefNum = s->vRefNum;
    pb->fileParam.ioFDirIndex = index;
    pb->fileParam.ioDirID = s->dirID;
    return PBHGetFInfoSync(pb);
}

/* LIST: u16 start index (1-based) -> u16 count, u16 next index (0 = end), entries */
static void DoList(CRHState *s, const AddrBlock *from, short tid, short len)
{
    unsigned char *out = (unsigned char *)s->slot[0].buf;
    short index = len >= 2 ? get16(s->reqBuf) : 1;
    short count = 0, pos = 4, next = 0;
    HParamBlockRec pb;
    Str63 name;

    if (index < 1) index = 1;
    for (;; index++) {
        if (GetFileInfo(s, NULL, index, name, &pb) != noErr)
            break;
        if (pos + 20 + name[0] + 1 > kChunk) {
            next = index;
            break;
        }
        put32(out + pos, pb.fileParam.ioFlLgLen);
        put32(out + pos + 4, pb.fileParam.ioFlRLgLen);
        BlockMove(&pb.fileParam.ioFlFndrInfo.fdType, out + pos + 8, 4);
        BlockMove(&pb.fileParam.ioFlFndrInfo.fdCreator, out + pos + 12, 4);
        put32(out + pos + 16, pb.fileParam.ioFlMdDat);
        BlockMove(name, out + pos + 20, name[0] + 1);
        pos += 21 + name[0];
        count++;
    }
    put16(out, count);
    put16(out + 2, next);
    RespondData(s, from, tid, 0, out, pos);
}

/* STAT: name -> data len, rsrc len, type, creator, flags(2), mod date */
static void DoStat(CRHState *s, const AddrBlock *from, short tid, short len)
{
    unsigned char out[22];
    HParamBlockRec pb;
    Str63 name;
    OSErr err;

    if (!GetName(s->reqBuf, len, name)) {
        Respond(s, from, tid, bdNamErr, NULL, 0);
        return;
    }
    if ((err = GetFileInfo(s, name, 0, NULL, &pb)) != noErr) {
        Respond(s, from, tid, err, NULL, 0);
        return;
    }
    put32(out, pb.fileParam.ioFlLgLen);
    put32(out + 4, pb.fileParam.ioFlRLgLen);
    BlockMove(&pb.fileParam.ioFlFndrInfo.fdType, out + 8, 4);
    BlockMove(&pb.fileParam.ioFlFndrInfo.fdCreator, out + 12, 4);
    put16(out + 16, pb.fileParam.ioFlFndrInfo.fdFlags);
    put32(out + 18, pb.fileParam.ioFlMdDat);
    Respond(s, from, tid, 0, out, 22);
}

/* FGET: fork(1), 0, offset(4), length(2), name -> data packets */
static void DoFget(CRHState *s, const AddrBlock *from, short tid, short len)
{
    Ptr buf = s->slot[0].buf;
    Str63 name;
    short ref;
    long offset, count;
    OSErr err;

    if (len < 9 || !GetName(s->reqBuf + 8, len - 8, name)) {
        Respond(s, from, tid, bdNamErr, NULL, 0);
        return;
    }
    offset = get32(s->reqBuf + 2);
    count = get16(s->reqBuf + 6) & 0xFFFF;
    if (count > kChunk) count = kChunk;

    if (s->reqBuf[0] == 0)
        err = HOpen(s->vRefNum, s->dirID, name, fsRdPerm, &ref);
    else
        err = HOpenRF(s->vRefNum, s->dirID, name, fsRdPerm, &ref);
    if (err != noErr) {
        Respond(s, from, tid, err, NULL, 0);
        return;
    }
    err = SetFPos(ref, fsFromStart, offset);
    if (err == noErr) {
        err = FSRead(ref, &count, buf);
        if (err == eofErr) err = noErr;
    } else if (err == eofErr) {
        count = 0;
        err = noErr;
    }
    FSClose(ref);
    if (err != noErr)
        Respond(s, from, tid, err, NULL, 0);
    else
        RespondData(s, from, tid, 0, buf, (short)count);
}

static void DoDelete(CRHState *s, const AddrBlock *from, short tid, short len)
{
    Str63 name;
    OSErr err;

    if (!GetName(s->reqBuf, len, name))
        err = bdNamErr;
    else if (SameName(name, s->protectName))
        err = fBsyErr;
    else if ((err = HDelete(s->vRefNum, s->dirID, name)) == noErr)
        Log(s, "Deleted %p", name);
    Respond(s, from, tid, err, NULL, 0);
}

/* Launch an application that's already in the folder. Busy checks are done
 * by the caller, as for PUSH. */
static void DoLaunch(CRHState *s, const AddrBlock *from, short tid, short len)
{
    Str63 name;
    FInfo fi;
    OSErr err;

    if (!GetName(s->reqBuf, len, name))
        err = bdNamErr;
    else if (s->launchOff)
        err = kStatusLaunchOff;
    else if ((err = HGetFInfo(s->vRefNum, s->dirID, name, &fi)) == noErr) {
        if (fi.fdType != 'APPL') {
            err = kStatusNotApp;
        } else {
            BlockMove(name, s->name, name[0] + 1);
            s->launchPending = true;
            Log(s, "Launching %p", name);
        }
    }
    Respond(s, from, tid, err, NULL, 0);
}

/* ----------------------------------------------------------------- requests */

static void HandleRequest(CRHState *s)
{
    ATPParamBlock *pb = &s->getPB;
    long cmd = pb->OTH1.userData;
    AddrBlock from = pb->OTH1.addrBlock;
    short tid = pb->OTH2.transID;
    short len = pb->OTH1.reqLength;
    unsigned char out[64];
    Str63 app;
    Boolean appBusy;

    s->lastRequest = TickCount();
    app[0] = 0;
    appBusy = s->busyProc && s->busyProc(s->busyRefCon, app);
    if (app[0] > 31) app[0] = 31;

    if (cmd == CMD_PING) {
        put16(out, kProtoVer);
        out[2] = (s->state == kCRHIdle && appBusy) ? kCRHRunningApp : s->state;
        out[3] = 0;
        put32(out + 4, FreeMemSys());
        put32(out + 8, s->jobId);
        put32(out + 12, s->got[0] + s->got[1]);
        put32(out + 16, s->len[0] + s->len[1]);
        put32(out + 20, MaxBlockSys());
        BlockMove(app, out + 24, app[0] + 1);
        Respond(s, &from, tid, 0, out, 25 + app[0]);
        return;
    }

    if (cmd == CMD_PUSH) {
        OSErr err;
        long id = len >= 4 ? get32(s->reqBuf) : 0;
        if (id && ((s->state == kCRHReceiving && id == s->jobId) || id == s->lastJobId)) {
            Respond(s, &from, tid, 0, NULL, 0);           /* duplicate: re-ack */
            return;
        }
        if (s->state != kCRHIdle || s->launchPending) {
            Respond(s, &from, tid, kStatusBusyReceiving, NULL, 0);
            return;
        }
        if (appBusy) {
            Respond(s, &from, tid, kStatusBusyApp, NULL, 0);
            return;
        }
        err = BeginJob(s, s->reqBuf, len, &from);
        Respond(s, &from, tid, err, NULL, 0);
        if (err != noErr) {
            Log(s, "Refused %p: error %e", s->name, err);
            CloseForks(s);
            if (s->created) HDelete(s->vRefNum, s->dirID, s->name);
            s->state = kCRHIdle;
            s->jobId = 0;
        } else {
            PumpJob(s);       /* starts the READs, or finishes an empty file */
        }
        return;
    }

    if (cmd == CMD_LNCH) {
        if (s->state != kCRHIdle || s->launchPending)
            Respond(s, &from, tid, kStatusBusyReceiving, NULL, 0);
        else if (appBusy)
            Respond(s, &from, tid, kStatusBusyApp, NULL, 0);
        else
            DoLaunch(s, &from, tid, len);
        return;
    }

    /* The rest share the transfer buffers, so they wait for a receive to end. */
    if (s->state != kCRHIdle) {
        Respond(s, &from, tid, kStatusBusyReceiving, NULL, 0);
        return;
    }
    if (cmd == CMD_LIST)
        DoList(s, &from, tid, len);
    else if (cmd == CMD_STAT)
        DoStat(s, &from, tid, len);
    else if (cmd == CMD_FGET)
        DoFget(s, &from, tid, len);
    else if (cmd == CMD_DELE)
        DoDelete(s, &from, tid, len);
    else
        Respond(s, &from, tid, paramErr, NULL, 0);
}

/* --------------------------------------------------------------- public API */

OSErr CRH_Start(CRHState **out, short vRefNum, long dirID, ConstStr63Param protectName,
                CRHLogProc log, void *logRefCon)
{
    CRHState *s;
    short ref;
    OSErr err;
    ATPParamBlock apb;
    MPPParamBlock mpb;
    StringHandle chooserName;
    int i;

    *out = NULL;
    s = (CRHState *)NewPtrSysClear(sizeof(CRHState));
    if (!s)
        return memFullErr;
    for (i = 0; i < kSlots; i++) {
        if (!(s->slot[i].buf = NewPtrSys(kChunk))) {
            while (--i >= 0) DisposePtr(s->slot[i].buf);
            DisposePtr((Ptr)s);
            return memFullErr;
        }
    }
    s->log = log;
    s->logRefCon = logRefCon;
    s->vRefNum = vRefNum;
    s->dirID = dirID;
    if (protectName)
        BlockMove(protectName, s->protectName, protectName[0] + 1);

    if ((err = OpenDriver("\p.MPP", &ref)) != noErr) {
        Log(s, "AppleTalk is not available (error %e). Is it active in the Chooser?", err);
        goto fail;
    }
    if ((err = OpenDriver("\p.ATP", &ref)) != noErr) {
        Log(s, "Can't open ATP (error %e)", err);
        goto fail;
    }

    Zero(&apb, sizeof apb);
    if ((err = POpenATPSkt(&apb, false)) != noErr) {
        Log(s, "Can't open an ATP socket (error %e)", err);
        goto fail;
    }
    s->sock = apb.ATP.atpSocket;

    /* System 7's Macintosh Name (Sharing Setup), else the System 6 Chooser name
     * (which System 7 uses for the Owner Name) */
    chooserName = GetString(-16413);
    if (!chooserName || !(*chooserName)[0])
        chooserName = GetString(-16096);
    if (chooserName && (*chooserName)[0]) {
        short n = (*chooserName)[0] > 32 ? 32 : (*chooserName)[0];
        BlockMove(*chooserName + 1, s->objName + 1, n);
        s->objName[0] = n;
    } else {
        BlockMove("\pMacintosh", s->objName, 10);
    }
    NBPSetNTE((Ptr)&s->nte, s->objName, "\pCRHelper", "\p*", s->sock);
    Zero(&mpb, sizeof mpb);
    mpb.NBPinterval = 7;
    mpb.NBPcount = 3;
    mpb.NBPntQElPtr = (Ptr)&s->nte;
    mpb.NBPverifyFlag = true;
    if ((err = PRegisterName(&mpb, false)) != noErr) {
        Log(s, "Can't register %p:CRHelper (error %e)", s->objName, err);
        goto fail_sock;
    }
    s->registered = true;

    PostGet(s);
    Log(s, "Listening as %p:CRHelper", s->objName);
    *out = s;
    return noErr;

fail_sock:
    Zero(&apb, sizeof apb);
    apb.ATP.atpSocket = s->sock;
    PCloseATPSkt(&apb, false);
fail:
    for (i = 0; i < kSlots; i++)
        DisposePtr(s->slot[i].buf);
    DisposePtr((Ptr)s);
    return err;
}

void CRH_Poll(CRHState *s)
{
    if (!s)
        return;
    PumpJob(s);
    if (s->getPosted && s->getPB.ATP.ioResult <= 0) {
        s->getPosted = false;
        if (s->getPB.ATP.ioResult == noErr)
            HandleRequest(s);
        PostGet(s);
    } else if (!s->getPosted) {
        PostGet(s);
    }
}

Boolean CRH_TakeLaunch(CRHState *s, short *vRefNum, long *dirID, Str63 name)
{
    if (!s || !s->launchPending)
        return false;
    s->launchPending = false;
    *vRefNum = s->vRefNum;
    *dirID = s->dirID;
    BlockMove(s->name, name, s->name[0] + 1);
    return true;
}

void CRH_SetBusyProc(CRHState *s, CRHBusyProc proc, void *refCon)
{
    if (s) {
        s->busyProc = proc;
        s->busyRefCon = refCon;
    }
}

void CRH_SetLaunchEnabled(CRHState *s, Boolean enabled)
{
    if (s)
        s->launchOff = !enabled;
}

unsigned long CRH_LastRequest(CRHState *s)
{
    return s ? s->lastRequest : 0;
}

int CRH_State(CRHState *s)
{
    return s ? s->state : kCRHIdle;
}

void CRH_Progress(CRHState *s, long *done, long *total)
{
    *done = s ? s->got[0] + s->got[1] : 0;
    *total = s ? s->len[0] + s->len[1] : 0;
}

void CRH_Stop(CRHState *s)
{
    ATPParamBlock apb;
    MPPParamBlock mpb;
    int i;

    if (!s)
        return;
    AbortJob(s);
    if (s->registered) {
        Zero(&mpb, sizeof mpb);
        mpb.NBPentityPtr = (Ptr)&s->nte.nt.entityData;
        PRemoveName(&mpb, false);
    }
    Zero(&apb, sizeof apb);
    apb.ATP.atpSocket = s->sock;
    PCloseATPSkt(&apb, false);   /* also cancels the pending GetRequest */
    for (i = 0; i < kSlots; i++)
        DisposePtr(s->slot[i].buf);
    DisposePtr((Ptr)s);
}
