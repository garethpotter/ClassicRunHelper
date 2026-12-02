/* CRH Receiver: stand-alone test app for the ClassicRunHelper core.
 * Listens over AppleTalk, saves pushed files next to itself and launches them.
 * Quit with Cmd-Q or the close box. */

#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Events.h>
#include <Files.h>
#include <SegLoad.h>
#include <ToolUtils.h>
#include <string.h>

#include "crh_core.h"

#define kLines     18
#define kLineH     12
#define kLineChars 100

static WindowPtr gWin;
static char gLines[kLines][kLineChars];
static int gCount;

/* System 6 _Launch: A0 -> { StringPtr name; short config; }; file in default dir */
#pragma parameter __D0 LaunchOld(__A0)
short LaunchOld(void *pb) ONEWORDINLINE(0xA9F2);

static void AddLine(void *refCon, const char *msg)
{
    (void)refCon;
    if (gCount == kLines) {
        memmove(gLines[0], gLines[1], sizeof gLines[0] * (kLines - 1));
        gCount--;
    }
    strncpy(gLines[gCount], msg, kLineChars - 1);
    gLines[gCount][kLineChars - 1] = 0;
    gCount++;
    if (gWin) {
        SetPort(gWin);
        InvalRect(&gWin->portRect);
    }
}

static void Draw(void)
{
    int i;
    SetPort(gWin);
    EraseRect(&gWin->portRect);
    TextFont(kFontIDMonaco);
    TextSize(9);
    for (i = 0; i < gCount; i++) {
        MoveTo(6, 12 + i * kLineH);
        DrawText(gLines[i], 0, strlen(gLines[i]));
    }
}

int main(void)
{
    CRHState *crh = NULL;
    Rect r;
    MenuHandle fileMenu;
    short wdRef, appRef;
    Handle appParms;
    Str255 appName;
    Boolean quit = false;

    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    fileMenu = NewMenu(128, "\pFile");
    AppendMenu(fileMenu, "\pQuit/Q");
    InsertMenu(fileMenu, 0);
    DrawMenuBar();

    SetRect(&r, 10, 45, 502, 45 + kLines * kLineH + 6);
    gWin = NewWindow(NULL, &r, "\pCRH Receiver", true, noGrowDocProc, (WindowPtr)-1, true, 0);

    GetVol(NULL, &wdRef);                      /* the folder we were launched from */
    GetAppParms(appName, &appRef, &appParms);

    if (CRH_Start(&crh, wdRef, 0, appName, AddLine, NULL) != noErr)
        AddLine(NULL, "Not listening. Click the close box to quit.");

    while (!quit) {
        EventRecord ev;
        WindowPtr w;
        short vRef;
        long dirID;
        Str63 name;

        SystemTask();
        if (GetNextEvent(everyEvent, &ev)) {
            switch (ev.what) {
            case mouseDown:
                switch (FindWindow(ev.where, &w)) {
                case inMenuBar:
                    if (HiWord(MenuSelect(ev.where)) == 128) quit = true;
                    HiliteMenu(0);
                    break;
                case inDrag:
                    DragWindow(w, ev.where, &qd.screenBits.bounds);
                    break;
                case inGoAway:
                    if (TrackGoAway(w, ev.where)) quit = true;
                    break;
                case inSysWindow:
                    SystemClick(&ev, w);
                    break;
                }
                break;
            case keyDown:
                if ((ev.modifiers & cmdKey) && (ev.message & charCodeMask) == 'q')
                    quit = true;
                break;
            case updateEvt:
                BeginUpdate((WindowPtr)ev.message);
                Draw();
                EndUpdate((WindowPtr)ev.message);
                break;
            }
        }

        CRH_Poll(crh);

        if (CRH_TakeLaunch(crh, &vRef, &dirID, name)) {
            struct { StringPtr name; short config; } lp;
            AddLine(NULL, "Launching...");
            Draw();
            CRH_Stop(crh);
            crh = NULL;
            HSetVol(NULL, vRef, dirID);
            lp.name = name;
            lp.config = 0;
            LaunchOld(&lp);                    /* only returns on failure */
            AddLine(NULL, "Launch failed.");
            quit = false;
            if (CRH_Start(&crh, wdRef, 0, appName, AddLine, NULL) != noErr)
                crh = NULL;
        }
    }

    CRH_Stop(crh);
    return 0;
}
