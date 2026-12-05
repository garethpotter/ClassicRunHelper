/* CRH Background: the ClassicRunHelper receiver for System 7.
 *
 * A background-only application (no windows or menus). Put it in the Startup
 * Items folder. It uses the settings and status block of the ClassicRunHelper
 * control panel's INIT when that is installed, and otherwise runs with the
 * defaults (listen, launch) and no status display.
 *
 * Unlike the System 6 INIT, it launches received applications alongside
 * whatever is running (launchContinue). A push is refused as busy while an
 * application from the CRH Files folder is running, since that file (or the
 * files beside it) may be the one being replaced.
 */

#include <AppleEvents.h>
#include <Events.h>
#include <Files.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <Processes.h>
#include <Quickdraw.h>
#include <TextUtils.h>

#include "crh_core.h"
#include "shared.h"

static CRHShared *gShared;
static CRHState *gCRH;
static Boolean gQuit;

static void Log(void *refCon, const char *msg)
{
    unsigned char *p = gShared->lastMsg;
    short n = 0;
    (void)refCon;
    while (msg[n] && n < 255) {
        p[n + 1] = msg[n];
        n++;
    }
    p[0] = n;
}

static void LogPair(const char *msg, ConstStr255Param s, long num)
{
    char buf[256];
    Str255 t;
    short n = 0, i;

    while (*msg && n < 200) buf[n++] = *msg++;
    if (s) {
        for (i = 1; i <= s[0] && n < 230; i++) buf[n++] = s[i];
    } else {
        NumToString(num, t);
        for (i = 1; i <= t[0]; i++) buf[n++] = t[i];
    }
    buf[n] = 0;
    Log(NULL, buf);
}

/* Busy while any application from the CRH Files folder is running; reports
 * that application, or else the frontmost one, by name. */
static Boolean AppBusy(void *refCon, Str63 appName)
{
    ProcessSerialNumber psn = { 0, kNoProcess };
    ProcessInfoRec info;
    FSSpec spec;
    Str255 name;
    (void)refCon;

    appName[0] = 0;
    while (GetNextProcess(&psn) == noErr) {
        info.processInfoLength = sizeof info;
        info.processName = name;
        info.processAppSpec = &spec;
        if (GetProcessInformation(&psn, &info) == noErr &&
            spec.vRefNum == gShared->vRefNum && spec.parID == gShared->dirID) {
            BlockMove(name, appName, (name[0] > 31 ? 31 : name[0]) + 1);
            appName[0] = name[0] > 31 ? 31 : name[0];
            return true;
        }
    }
    if (GetFrontProcess(&psn) == noErr) {
        info.processInfoLength = sizeof info;
        info.processName = name;
        info.processAppSpec = NULL;
        if (GetProcessInformation(&psn, &info) == noErr) {
            BlockMove(name, appName, (name[0] > 31 ? 31 : name[0]) + 1);
            appName[0] = name[0] > 31 ? 31 : name[0];
        }
    }
    return false;
}

static void Launch(short vRefNum, long dirID, ConstStr63Param name)
{
    FSSpec spec;
    LaunchParamBlockRec lp;
    OSErr err;
    char *z = (char *)&lp;
    short i;

    err = FSMakeFSSpec(vRefNum, dirID, name, &spec);
    if (err == noErr) {
        for (i = 0; i < (short)sizeof lp; i++) z[i] = 0;
        lp.launchBlockID = extendedBlock;
        lp.launchEPBLength = extendedBlockLen;
        /* minimum partition: leaves room for other apps, and on a 4 MB Mac
         * the preferred size often won't fit anyway */
        lp.launchControlFlags = launchContinue | launchNoFileFlags | launchUseMinimum;
        lp.launchAppSpec = &spec;
        err = LaunchApplication(&lp);
    }
    if (err == noErr)
        LogPair("Launched ", name, 0);
    else if (err == memFullErr || err == memFragErr)
        LogPair("Not enough memory to launch ", name, 0);
    else
        LogPair("Launch failed: error ", NULL, err);
}

/* Start or stop listening as the settings say, poll, and launch arrivals. */
static void Service(void)
{
    CRHShared *sh = gShared;
    short vRef;
    long dirID;
    Str63 name;

    if (sh->wantListen && !gCRH) {
        sh->startErr = CRH_Start(&gCRH, sh->vRefNum, sh->dirID, NULL, Log, NULL);
        if (sh->startErr == noErr)
            CRH_SetBusyProc(gCRH, AppBusy, NULL);
        else
            sh->wantListen = false;     /* don't retry constantly; the cdev can */
    } else if (!sh->wantListen && gCRH) {
        CRH_Stop(gCRH);
        gCRH = NULL;
        Log(NULL, "Stopped");
    }
    sh->listening = gCRH != NULL;

    if (gCRH) {
        CRH_SetLaunchEnabled(gCRH, sh->launchApps);
        CRH_Poll(gCRH);
        sh->state = CRH_State(gCRH);
        CRH_Progress(gCRH, &sh->done, &sh->total);
        if (CRH_TakeLaunch(gCRH, &vRef, &dirID, name) && sh->launchApps)
            Launch(vRef, dirID, name);
    }
}

static pascal OSErr QuitHandler(const AppleEvent *event, AppleEvent *reply, long refCon)
{
    (void)event;
    (void)reply;
    (void)refCon;
    gQuit = true;
    return noErr;
}

int main(void)
{
    long resp;
    EventRecord ev;
    Boolean busy;

    InitGraf(&qd.thePort);

    /* needs the System 7 Process Manager (LaunchApplication, FSSpecs) */
    if (Gestalt(gestaltSystemVersion, &resp) != noErr || resp < 0x0700)
        return 0;

    if (Gestalt(kCRHGestalt, &resp) == noErr &&
        ((CRHShared *)resp)->version == kCRHSharedVersion) {
        gShared = (CRHShared *)resp;
        if (gShared->engine == kCRHEngineBackground)
            return 0;                   /* already running */
    } else {
        /* no control panel (or a different version): run on the defaults */
        gShared = (CRHShared *)NewPtrClear(sizeof(CRHShared));
        if (!gShared)
            return 0;
        gShared->version = kCRHSharedVersion;
        gShared->wantListen = true;
        gShared->launchApps = true;
        if (CRH_FilesFolder(&gShared->vRefNum, &gShared->dirID) != noErr)
            return 0;
    }
    gShared->engine = kCRHEngineBackground;
    gShared->startErr = noErr;
    Log(NULL, "CRH Background started");

    if (Gestalt(gestaltAppleEventsAttr, &resp) == noErr)
        AEInstallEventHandler(kCoreEventClass, kAEQuitApplication,
                              NewAEEventHandlerUPP(QuitHandler), 0, false);

    while (!gQuit) {
        Service();
        /* poll flat out during a transfer or while a host is talking to us
         * (a fetch is many separate requests), gently otherwise */
        busy = gShared->state != kCRHIdle ||
               (gCRH && TickCount() - CRH_LastRequest(gCRH) < 120);
        if (WaitNextEvent(everyEvent, &ev, busy ? 0 : 6, NULL) &&
            ev.what == kHighLevelEvent)
            AEProcessAppleEvent(&ev);
    }

    if (gCRH)
        CRH_Stop(gCRH);
    gShared->listening = false;
    gShared->state = kCRHIdle;
    gShared->engine = kCRHEngineNone;
    Log(NULL, "CRH Background quit");
    return 0;
}
