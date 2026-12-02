/* State shared between the INIT (owner) and the cdev, found with Gestalt. */
#ifndef CRH_SHARED_H
#define CRH_SHARED_H

#include <MacTypes.h>

#define kCRHGestalt       'CRHr'
#define kCRHSharedVersion 1
#define kCRHFolderName    "\pCRH Files"

/* 'CRHp' 128 in the cdev file */
typedef struct {
    Boolean listen;
    Boolean launchApps;
} CRHPrefs;

typedef struct {
    short version;
    /* written by the cdev, acted on by the INIT */
    Boolean wantListen;
    Boolean launchApps;
    /* written by the INIT */
    Boolean listening;
    char pad;
    short state;            /* kCRHIdle etc. */
    OSErr startErr;         /* why listening failed, or noErr */
    long done, total;       /* progress of the current receive */
    short vRefNum;          /* where files go */
    long dirID;
    Str255 lastMsg;
} CRHShared;

#endif
