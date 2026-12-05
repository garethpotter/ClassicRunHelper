/* ClassicRunHelper control panel (cdev).
 *
 * Shows the INIT's status and lets the user turn listening and launching on
 * and off. Settings are stored in 'CRHp' 128 in this file (read by the INIT
 * at startup) and applied to the running INIT at once through Gestalt.
 * No globals: the cdev is reloaded each time the Control Panel shows it.
 */

#include <Retro68Runtime.h>
#include <Controls.h>
#include <Dialogs.h>
#include <Gestalt.h>
#include <MacMemory.h>
#include <Resources.h>
#include <TextUtils.h>
#include <ToolUtils.h>

#include "crh_core.h"
#include "shared.h"

enum { iListen = 1, iLaunch = 2, iInfo = 3, iStatus = 4 };

static CRHShared *FindShared(void)
{
    long resp;
    if (GetOSTrapAddress(0xA1AD) == GetToolTrapAddress(0xA89F))
        return NULL;
    if (Gestalt(kCRHGestalt, &resp) != noErr)
        return NULL;
    if (((CRHShared *)resp)->version != kCRHSharedVersion)
        return NULL;                    /* an older INIT still loaded: restart */
    return (CRHShared *)resp;
}

static Handle Item(DialogPtr d, short numItems, short i)
{
    short type;
    Handle h;
    Rect r;
    GetDialogItem(d, numItems + i, &type, &h, &r);
    return h;
}

static void Append(Str255 s, ConstStr255Param t)
{
    short n = t[0];
    if (s[0] + n > 255) n = 255 - s[0];
    BlockMove(t + 1, s + s[0] + 1, n);
    s[0] += n;
}

static void AppendNum(Str255 s, long v)
{
    Str255 t;
    NumToString(v, t);
    Append(s, t);
}

static void BuildStatus(CRHShared *sh, Str255 s)
{
    s[0] = 0;
    if (!sh) {
        Append(s, "\pNot running. Put this file in the System Folder and restart.");
        return;
    }
    if (sh->listening) {
        if (sh->state == kCRHReceiving && sh->total > 0) {
            Append(s, "\pReceiving: ");
            AppendNum(s, sh->done / 1024);
            Append(s, "\p of ");
            AppendNum(s, sh->total / 1024);
            Append(s, "\p KB");
        } else {
            Append(s, "\pListening.");
        }
    } else if (sh->engine == kCRHEngineNone && sh->wantListen) {
        Append(s, "\pNot running: CRH Background isn't open. Put it in the Startup Items folder and restart, or open it.");
    } else if (sh->startErr == nbpDuplicate) {
        StringHandle name = GetString(-16413);   /* the name the receiver used */
        if (!name || !(*name)[0])
            name = GetString(-16096);
        Append(s, "\pAnother Mac is already using the name \"");
        if (name && (*name)[0]) {
            HLock((Handle)name);
            Append(s, *name);
            HUnlock((Handle)name);
        } else {
            Append(s, "\pMacintosh");
        }
        Append(s, "\p\". Give this Mac its own name (Chooser, or Sharing Setup on System 7), then turn listening off and on.");
    } else if (sh->startErr != noErr) {
        Append(s, "\pNot listening: AppleTalk error ");
        AppendNum(s, sh->startErr);
        Append(s, "\p. Is AppleTalk active in the Chooser?");
    } else if (sh->wantListen) {
        Append(s, "\pStarting...");
    } else {
        Append(s, "\pOff.");
    }
    if (sh->lastMsg[0]) {
        Append(s, "\p\rLast: ");
        Append(s, sh->lastMsg);
    }
}

/* SetControlValue redraws, so only touch the box when it changes */
static void SetCheck(DialogPtr d, short numItems, short i, Boolean on)
{
    ControlHandle c = (ControlHandle)Item(d, numItems, i);
    if (GetControlValue(c) != on)
        SetControlValue(c, on);
}

static void Refresh(DialogPtr d, short numItems, Handle storage, Boolean force)
{
    CRHShared *sh = FindShared();
    Str255 s;
    StringPtr last = (StringPtr)*storage;

    BuildStatus(sh, s);
    if (force || !EqualString(s, last, true, true)) {
        BlockMove(s, last, s[0] + 1);
        SetDialogItemText(Item(d, numItems, iStatus), s);
    }
    if (sh) {
        SetCheck(d, numItems, iListen, sh->wantListen || sh->listening);
        SetCheck(d, numItems, iLaunch, sh->launchApps);
    }
}

static void SavePrefs(DialogPtr d, short numItems)
{
    Handle h = Get1Resource('CRHp', 128);
    CRHShared *sh = FindShared();
    CRHPrefs p;

    p.listen = GetControlValue((ControlHandle)Item(d, numItems, iListen));
    p.launchApps = GetControlValue((ControlHandle)Item(d, numItems, iLaunch));
    if (h && GetHandleSize(h) >= (long)sizeof p) {
        *(CRHPrefs *)*h = p;
        ChangedResource(h);
        WriteResource(h);
    }
    if (sh) {
        sh->wantListen = p.listen;
        sh->launchApps = p.launchApps;
        if (p.listen) sh->startErr = noErr;     /* let the receiver try again */
    }
}

static void InitControls(DialogPtr d, short numItems)
{
    Handle h = Get1Resource('CRHp', 128);
    CRHShared *sh = FindShared();
    CRHPrefs p = { true, true };

    if (sh) {
        p.listen = sh->wantListen || sh->listening;
        p.launchApps = sh->launchApps;
    } else if (h && GetHandleSize(h) >= (long)sizeof p) {
        p = *(CRHPrefs *)*h;
    }
    if (sh && sh->engine != kCRHEngineHook)
        SetDialogItemText(Item(d, numItems, iInfo),
            "\pFiles are saved in the \"CRH Files\" folder on the startup disk. "
            "CRH Background does the receiving.");
    SetControlValue((ControlHandle)Item(d, numItems, iListen), p.listen);
    SetControlValue((ControlHandle)Item(d, numItems, iLaunch), p.launchApps);
}

pascal long CRHCdev(short message, short item, short numItems, short cPanelID,
                    EventRecord *event, long cdevValue, DialogPtr dialog)
{
    Handle storage = (Handle)cdevValue;

    RETRO68_RELOCATE();
    (void)cPanelID;
    (void)event;

    switch (message) {
    case macDev:
        return 1;                       /* runs on anything */

    case initDev:
        storage = NewHandleClear(256);  /* last status text shown */
        if (!storage)
            return 0;                   /* cdevMemErr */
        InitControls(dialog, numItems);
        Refresh(dialog, numItems, storage, true);
        return (long)storage;

    case hitDev:
        item -= numItems;
        if (item == iListen || item == iLaunch) {
            ControlHandle c = (ControlHandle)Item(dialog, numItems, item);
            SetControlValue(c, !GetControlValue(c));
            SavePrefs(dialog, numItems);
            Refresh(dialog, numItems, storage, false);
        }
        break;

    case nulDev:
        Refresh(dialog, numItems, storage, false);
        break;

    case closeDev:
        DisposeHandle(storage);
        return 0;
    }
    return cdevValue;
}
