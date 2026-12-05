/* ClassicRunHelper receiver core: NBP registration, ATP server, file pull.
 *
 * Everything lives in one system-heap block and no globals are used, so the
 * same code works in an application and in an INIT. CRH_Poll must be called
 * from application context (event loop or GetNextEvent hook), never at
 * interrupt time: it makes synchronous File Manager and ATP calls.
 */
#ifndef CRH_CORE_H
#define CRH_CORE_H

#include <MacTypes.h>

enum { kCRHIdle = 0, kCRHReceiving = 1, kCRHFinishing = 2, kCRHRunningApp = 3 };

typedef void (*CRHLogProc)(void *refCon, const char *msg);

typedef struct CRHState CRHState;

/* Returns true if the Mac is busy running something that a push must not
 * interrupt; fills in the application's name. */
typedef Boolean (*CRHBusyProc)(void *refCon, Str63 appName);

/* Opens AppleTalk, registers "<Chooser name>:CRHelper@*". Received files are
 * written to (vRefNum, dirID); vRefNum may be a working-directory refnum with
 * dirID 0. `protectName` (may be NULL) is a file the receiver must never
 * overwrite, e.g. the receiving application itself. */
OSErr CRH_Start(CRHState **out, short vRefNum, long dirID, ConstStr63Param protectName,
                CRHLogProc log, void *logRefCon);

void CRH_Poll(CRHState *s);

/* True once a file has arrived that should be launched, or the host has asked
 * to launch one already here; fills in where it is and clears the flag. */
Boolean CRH_TakeLaunch(CRHState *s, short *vRefNum, long *dirID, Str63 name);

/* Install a busy check; pushes are refused while it returns true. */
void CRH_SetBusyProc(CRHState *s, CRHBusyProc proc, void *refCon);

/* Whether received applications may be launched (default yes). A launch
 * request (LNCH) is refused while this is off. */
void CRH_SetLaunchEnabled(CRHState *s, Boolean enabled);

int CRH_State(CRHState *s);

/* TickCount when the last request was served (0 if none), so a caller that
 * sleeps between polls can stay awake while a host is busy with it. */
unsigned long CRH_LastRequest(CRHState *s);

/* Bytes received so far and total for the file being received. */
void CRH_Progress(CRHState *s, long *done, long *total);

void CRH_Stop(CRHState *s);

#endif
