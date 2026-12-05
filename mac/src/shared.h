/* State shared between the INIT (owner), the cdev and, on System 7, CRH
 * Background; found with Gestalt. */
#ifndef CRH_SHARED_H
#define CRH_SHARED_H

#include <MacTypes.h>

#define kCRHGestalt       'CRHr'
#define kCRHSharedVersion 2
#define kCRHFolderName    "\pCRH Files"

/* 'CRHp' 128 in the cdev file */
typedef struct {
    Boolean listen;
    Boolean launchApps;
} CRHPrefs;

/* who does the receiving */
enum {
    kCRHEngineHook = 0,         /* System 6: the INIT's GetNextEvent hook */
    kCRHEngineNone = 1,         /* System 7: waiting for CRH Background */
    kCRHEngineBackground = 2    /* System 7: CRH Background is running */
};

typedef struct {
    short version;
    short engine;           /* kCRHEngine..., written by whoever owns the receiver */
    /* written by the cdev, acted on by the INIT */
    Boolean wantListen;
    Boolean launchApps;
    /* written by the receiver (INIT or CRH Background) */
    Boolean listening;
    char pad;
    short state;            /* kCRHIdle etc. */
    OSErr startErr;         /* why listening failed, or noErr */
    long done, total;       /* progress of the current receive */
    short vRefNum;          /* where files go */
    long dirID;
    Str255 lastMsg;
} CRHShared;

OSErr CRH_FilesFolder(short *vRefNum, long *dirID);

#endif
