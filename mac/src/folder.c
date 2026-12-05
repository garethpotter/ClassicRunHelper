/* The "CRH Files" folder, shared by the INIT and CRH Background. */

#include <Files.h>
#include <OSUtils.h>

#include "shared.h"

static void Zero(void *p, short n)
{
    char *z = p;
    while (n-- > 0) *z++ = 0;
}

/* Find or create "CRH Files" at the root of the startup disk. */
OSErr CRH_FilesFolder(short *vRefNum, long *dirID)
{
    SysEnvRec env;
    WDPBRec wd;
    CInfoPBRec ci;
    OSErr err;

    SysEnvirons(1, &env);
    Zero(&wd, sizeof wd);
    wd.ioVRefNum = env.sysVRefNum;
    if ((err = PBGetWDInfoSync(&wd)) != noErr)
        return err;
    *vRefNum = wd.ioWDVRefNum;

    Zero(&ci, sizeof ci);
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
