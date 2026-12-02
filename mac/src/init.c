/* ClassicRunHelper INIT.
 *
 * Loaded at startup into the system heap (the INIT resource is sysheap+locked
 * and detaches itself, and Retro68 then puts our globals in the system heap
 * too). It hooks jGNEFilter, and from there -- always in application context,
 * never at interrupt time -- starts the receiver once the Finder is up, polls
 * it, and launches received applications.
 *
 * No MultiFinder: _Launch replaces the current application, so received apps
 * are launched only while the Finder is the current application, and pushes
 * are refused while anything else is running.
 */

#include <Retro68Runtime.h>
#include <Files.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <OSUtils.h>
#include <Resources.h>
#include <TextUtils.h>

#include "crh_core.h"
#include "shared.h"
#include "ShowInitIcon.h"

#define LM_JGNEFilter (*(long *)0x29A)
#define LM_CurApName  ((StringPtr)0x910)
#define LM_FinderName ((StringPtr)0x2E0)

/* globals: Retro68 allocates these in the system heap because we live there */
CRHShared *gShared;
CRHState *gCRH;
long gOldFilter;
short gInHook;
struct { StringPtr name; short config; } gLaunchPB;
Str63 gLaunchName;

#pragma parameter __D0 LaunchOld(__A0)
short LaunchOld(void *pb) ONEWORDINLINE(0xA9F2);

void CRH_FilterBody(void);

/* GetNextEvent calls jGNEFilter with A1 -> event record and the result on the
 * stack; we save everything, do our work, then chain to the previous filter. */
__asm__(
    "   .text\n"
    "   .globl CRH_Filter\n"
    "CRH_Filter:\n"
    "   movem.l %d0-%d7/%a0-%a6, -(%sp)\n"
    "   jsr CRH_FilterBody\n"
    "   movem.l (%sp)+, %d0-%d7/%a0-%a6\n"
    "   tst.l gOldFilter\n"
    "   beq.s 1f\n"
    "   move.l gOldFilter, -(%sp)\n"
    "1: rts\n");
void CRH_Filter(void);

static void LogToShared(void *refCon, const char *msg)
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

static Boolean AppBusy(void *refCon, Str63 appName)
{
    StringPtr cur = LM_CurApName;
    short n = cur[0] > 31 ? 31 : cur[0];
    (void)refCon;
    BlockMove(cur, appName, n + 1);
    appName[0] = n;
    return !EqualString(cur, LM_FinderName, false, true);
}

static void Launch(short vRefNum, long dirID, ConstStr63Param name)
{
    WDPBRec wd;
    short i;
    char *z = (char *)&wd;

    for (i = 0; i < (short)sizeof wd; i++) z[i] = 0;
    wd.ioVRefNum = vRefNum;
    wd.ioWDDirID = dirID;
    wd.ioWDProcID = 'CRHr';
    if (PBOpenWDSync(&wd) != noErr)
        return;
    SetVol(NULL, wd.ioVRefNum);         /* the app finds its files next to itself */

    /* everything _Launch reads must outlive this stack frame */
    BlockMove(name, gLaunchName, name[0] + 1);
    gLaunchPB.name = gLaunchName;
    gLaunchPB.config = 0;
    gInHook = 0;
    LaunchOld(&gLaunchPB);              /* only returns on failure */
    gInHook = 1;
    LogToShared(NULL, "Launch failed");
}

void CRH_FilterBody(void)
{
    CRHShared *sh = gShared;
    short vRef;
    long dirID;
    Str63 name, app;

    if (gInHook || !sh)
        return;
    gInHook = 1;

    if (sh->wantListen && !gCRH) {
        sh->startErr = CRH_Start(&gCRH, sh->vRefNum, sh->dirID, NULL, LogToShared, NULL);
        if (sh->startErr == noErr)
            CRH_SetBusyProc(gCRH, AppBusy, NULL);
        else
            sh->wantListen = false;     /* don't retry on every event; the cdev can */
    } else if (!sh->wantListen && gCRH) {
        CRH_Stop(gCRH);
        gCRH = NULL;
        LogToShared(NULL, "Stopped");
    }
    sh->listening = gCRH != NULL;

    if (gCRH) {
        CRH_Poll(gCRH);
        sh->state = CRH_State(gCRH);
        CRH_Progress(gCRH, &sh->done, &sh->total);
        if (CRH_TakeLaunch(gCRH, &vRef, &dirID, name)) {
            if (sh->launchApps && !AppBusy(NULL, app))
                Launch(vRef, dirID, name);
            /* otherwise it's just saved; the log already says so */
        }
    }
    gInHook = 0;
}

static pascal OSErr GestaltProc(OSType selector, long *response)
{
    (void)selector;
    *response = (long)gShared;
    return noErr;
}

/* Find or create "CRH Files" at the root of the startup disk. */
static OSErr FindFolder(short *vRefNum, long *dirID)
{
    SysEnvRec env;
    WDPBRec wd;
    CInfoPBRec ci;
    OSErr err;
    short i;
    char *z;

    SysEnvirons(1, &env);
    z = (char *)&wd;
    for (i = 0; i < (short)sizeof wd; i++) z[i] = 0;
    wd.ioVRefNum = env.sysVRefNum;
    if ((err = PBGetWDInfoSync(&wd)) != noErr)
        return err;
    *vRefNum = wd.ioWDVRefNum;

    z = (char *)&ci;
    for (i = 0; i < (short)sizeof ci; i++) z[i] = 0;
    ci.dirInfo.ioNamePtr = (StringPtr)kCRHFolderName;
    ci.dirInfo.ioVRefNum = *vRefNum;
    ci.dirInfo.ioDrDirID = fsRtDirID;
    err = PBGetCatInfoSync(&ci);
    if (err == noErr && (ci.dirInfo.ioFlAttrib & 0x10)) {
        *dirID = ci.dirInfo.ioDrDirID;
        return noErr;
    }
    return DirCreate(*vRefNum, fsRtDirID, kCRHFolderName, dirID);
}

void _start(void)
{
    Handle self, prefs;
    long gestaltResult;

    RETRO68_RELOCATE();
    Retro68CallConstructors();

    self = Get1Resource('INIT', 128);
    gShared = (CRHShared *)NewPtrSysClear(sizeof(CRHShared));
    if (!self || !gShared) {
        ShowInitIcon(-4063, true);
        return;
    }
    gShared->version = kCRHSharedVersion;
    gShared->wantListen = true;
    gShared->launchApps = true;
    prefs = Get1Resource('CRHp', 128);
    if (prefs && GetHandleSize(prefs) >= (long)sizeof(CRHPrefs)) {
        gShared->wantListen = ((CRHPrefs *)*prefs)->listen;
        gShared->launchApps = ((CRHPrefs *)*prefs)->launchApps;
    }

    if (FindFolder(&gShared->vRefNum, &gShared->dirID) != noErr) {
        LogToShared(NULL, "Can't create the CRH Files folder");
        gShared->wantListen = false;
    } else {
        LogToShared(NULL, "Waiting for the Finder");
    }

    /* Gestalt arrived in System 6.0.4; without it the cdev just can't see us */
    if (GetOSTrapAddress(0xA1AD) != GetToolTrapAddress(0xA89F) &&
        Gestalt(gestaltVersion, &gestaltResult) == noErr)
        NewGestalt(kCRHGestalt, NewSelectorFunctionUPP(GestaltProc));

    gOldFilter = LM_JGNEFilter;
    LM_JGNEFilter = (long)CRH_Filter;

    DetachResource(self);               /* stay resident after INIT 31 closes our file */
    ShowInitIcon(gShared->wantListen ? -4064 : -4063, true);
}
